#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include <vector>

#include "perf_async_log.h"

extern "C" {
#include "../SDK_RVA/common/plugin_log.h"
}

namespace {

typedef BOOL (WINAPI* WriteFileFn)(HANDLE, LPCVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef BOOL (WINAPI* FlushFileBuffersFn)(HANDLE);
typedef BOOL (WINAPI* CloseHandleFn)(HANDLE);
typedef BOOL (WINAPI* ReadFileFn)(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED);
typedef DWORD (WINAPI* SetFilePointerFn)(HANDLE, LONG, PLONG, DWORD);
typedef BOOL (WINAPI* SetFilePointerExFn)(HANDLE, LARGE_INTEGER, PLARGE_INTEGER, DWORD);

static const size_t kMaxLogSlots = 32;
static const size_t kPassCacheMask = 255;
static const size_t kMaxSingleWrite = 262144;
static const size_t kMaxPendingBytes = 4 * 1024 * 1024;
static const size_t kWakeBatchBytes = 65536;
static const DWORD kFlushIntervalMs = 50;

struct LogSlot {
    HANDLE handle;
    bool flushing;
    std::vector<char> pending;
};

WriteFileFn g_realWriteFile = NULL;
FlushFileBuffersFn g_realFlushFileBuffers = NULL;
CloseHandleFn g_realCloseHandle = NULL;
ReadFileFn g_realReadFile = NULL;
SetFilePointerFn g_realSetFilePointer = NULL;
SetFilePointerExFn g_realSetFilePointerEx = NULL;

CRITICAL_SECTION g_logCs;
CONDITION_VARIABLE g_wakeCv;
CONDITION_VARIABLE g_doneCv;
bool g_csReady = false;

LogSlot g_slots[kMaxLogSlots];
volatile LONG g_activeSlotCount = 0;
volatile LONG64 g_passKeys[kPassCacheMask + 1];

HANDLE g_flusherThread = NULL;
volatile LONG g_installed = 0;
volatile LONG g_enabled = 0;
volatile LONG g_shutdown = 0;

volatile LONG64 g_bufferedWrites = 0;
volatile LONG64 g_bufferedBytes = 0;
volatile LONG64 g_flushedBatches = 0;
volatile LONG64 g_elidedFlushes = 0;

size_t HashHandle(HANDLE h) {
    uint64_t x = (uint64_t)(uintptr_t)h;
    x ^= x >> 16;
    x *= 0x45D9F3BULL;
    x ^= x >> 16;
    return (size_t)x & kPassCacheMask;
}

bool IsPassCached(HANDLE h) {
    size_t idx = HashHandle(h);
    return InterlockedCompareExchange64(&g_passKeys[idx], 0, 0) == (LONG64)(uintptr_t)h;
}

void MarkPassCached(HANDLE h) {
    size_t idx = HashHandle(h);
    InterlockedExchange64(&g_passKeys[idx], (LONG64)(uintptr_t)h);
}

void EvictPassCached(HANDLE h) {
    size_t idx = HashHandle(h);
    LONG64 v = (LONG64)(uintptr_t)h;
    InterlockedCompareExchange64(&g_passKeys[idx], 0, v);
}

int FindLogSlotLocked(HANDLE h) {
    for (size_t i = 0; i < kMaxLogSlots; ++i) {
        if (g_slots[i].handle == h) return (int)i;
    }
    return -1;
}

bool ContainsAsciiICaseW(const wchar_t* hay, const wchar_t* needle) {
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = wcslen(needle);
    for (const wchar_t* p = hay; *p; ++p) {
        if (_wcsnicmp(p, needle, nlen) == 0) return true;
    }
    return false;
}

bool EndsWithICaseW(const wchar_t* s, const wchar_t* suffix) {
    if (!s || !suffix) return false;
    size_t slen = wcslen(s);
    size_t suflen = wcslen(suffix);
    if (slen < suflen) return false;
    return _wcsicmp(s + (slen - suflen), suffix) == 0;
}

bool ShouldBufferLogHandle(HANDLE h) {
    if (h == NULL || h == INVALID_HANDLE_VALUE) return false;
    if (GetFileType(h) != FILE_TYPE_DISK) return false;
    wchar_t path[512];
    DWORD len = GetFinalPathNameByHandleW(h, path, (DWORD)(sizeof(path) / sizeof(path[0])), FILE_NAME_NORMALIZED);
    if (len == 0 || len >= (DWORD)(sizeof(path) / sizeof(path[0]))) return false;
    if (!EndsWithICaseW(path, L".log")) return false;
    if (!ContainsAsciiICaseW(path, L"\\logs\\")) return false;
    if (ContainsAsciiICaseW(path, L"exceptions.log")) return false;
    if (ContainsAsciiICaseW(path, L"crash")) return false;
    if (ContainsAsciiICaseW(path, L"hoi4_plugin")) return false;
    return true;
}

void WriteBufferRaw(HANDLE h, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD chunk = (len - off > 0x40000000u) ? 0x40000000u : (DWORD)(len - off);
        DWORD written = 0;
        if (!g_realWriteFile(h, data + off, chunk, &written, NULL) || written == 0) {
            break;
        }
        off += (size_t)written;
    }
    InterlockedIncrement64(&g_flushedBatches);
}

void FlushSlotSync(HANDLE h, bool removeSlot) {
    if (!g_csReady || h == NULL || h == INVALID_HANDLE_VALUE) return;
    if (InterlockedCompareExchange(&g_activeSlotCount, 0, 0) <= 0) return;

    EnterCriticalSection(&g_logCs);
    int idx = FindLogSlotLocked(h);
    if (idx < 0) {
        LeaveCriticalSection(&g_logCs);
        return;
    }
    while (g_slots[idx].flushing) {
        SleepConditionVariableCS(&g_doneCv, &g_logCs, INFINITE);
        idx = FindLogSlotLocked(h);
        if (idx < 0) {
            LeaveCriticalSection(&g_logCs);
            return;
        }
    }
    std::vector<char> batch;
    if (!g_slots[idx].pending.empty()) {
        batch.swap(g_slots[idx].pending);
        g_slots[idx].flushing = true;
    }
    if (removeSlot && batch.empty()) {
        g_slots[idx].handle = NULL;
        g_slots[idx].pending.clear();
        InterlockedDecrement(&g_activeSlotCount);
        LeaveCriticalSection(&g_logCs);
        return;
    }
    LeaveCriticalSection(&g_logCs);

    if (!batch.empty()) {
        WriteBufferRaw(h, batch.data(), batch.size());
        EnterCriticalSection(&g_logCs);
        idx = FindLogSlotLocked(h);
        if (idx >= 0) {
            g_slots[idx].flushing = false;
            if (removeSlot) {
                if (!g_slots[idx].pending.empty()) {
                    std::vector<char> tail;
                    tail.swap(g_slots[idx].pending);
                    g_slots[idx].flushing = true;
                    LeaveCriticalSection(&g_logCs);
                    WriteBufferRaw(h, tail.data(), tail.size());
                    EnterCriticalSection(&g_logCs);
                    idx = FindLogSlotLocked(h);
                    if (idx >= 0) g_slots[idx].flushing = false;
                }
                if (idx >= 0) {
                    g_slots[idx].handle = NULL;
                    g_slots[idx].pending.clear();
                    InterlockedDecrement(&g_activeSlotCount);
                }
            }
        }
        WakeAllConditionVariable(&g_doneCv);
        LeaveCriticalSection(&g_logCs);
    }
}

void FlushAllSlotsInternal(void) {
    if (!g_csReady) return;
    for (;;) {
        HANDLE h = NULL;
        std::vector<char> batch;
        EnterCriticalSection(&g_logCs);
        bool anyBusy = false;
        for (size_t i = 0; i < kMaxLogSlots; ++i) {
            if (g_slots[i].handle == NULL) continue;
            if (g_slots[i].flushing) {
                anyBusy = true;
                continue;
            }
            if (!g_slots[i].pending.empty()) {
                h = g_slots[i].handle;
                batch.swap(g_slots[i].pending);
                g_slots[i].flushing = true;
                break;
            }
        }
        if (h == NULL) {
            if (!anyBusy) {
                LeaveCriticalSection(&g_logCs);
                break;
            }
            SleepConditionVariableCS(&g_doneCv, &g_logCs, 50);
            LeaveCriticalSection(&g_logCs);
            continue;
        }
        LeaveCriticalSection(&g_logCs);

        WriteBufferRaw(h, batch.data(), batch.size());

        EnterCriticalSection(&g_logCs);
        int idx = FindLogSlotLocked(h);
        if (idx >= 0) g_slots[idx].flushing = false;
        WakeAllConditionVariable(&g_doneCv);
        LeaveCriticalSection(&g_logCs);
    }
}

DWORD WINAPI FlusherThreadProc(LPVOID param) {
    (void)param;
    for (;;) {
        EnterCriticalSection(&g_logCs);
        if (InterlockedCompareExchange(&g_shutdown, 0, 0) != 0) {
            LeaveCriticalSection(&g_logCs);
            break;
        }
        SleepConditionVariableCS(&g_wakeCv, &g_logCs, kFlushIntervalMs);
        LeaveCriticalSection(&g_logCs);

        FlushAllSlotsInternal();
    }
    FlushAllSlotsInternal();
    return 0;
}

BOOL WINAPI Hook_WriteFile(HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite,
                           LPDWORD lpNumberOfBytesWritten, LPOVERLAPPED lpOverlapped) {
    if (!g_realWriteFile) return FALSE;
    if (InterlockedCompareExchange(&g_enabled, 0, 0) == 0 ||
        hFile == NULL || hFile == INVALID_HANDLE_VALUE ||
        lpBuffer == NULL || nNumberOfBytesToWrite == 0 ||
        lpOverlapped != NULL || nNumberOfBytesToWrite > kMaxSingleWrite) {
        if (InterlockedCompareExchange(&g_activeSlotCount, 0, 0) > 0 && hFile != NULL && hFile != INVALID_HANDLE_VALUE) {
            FlushSlotSync(hFile, false);
        }
        return g_realWriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
    }

    if (IsPassCached(hFile)) {
        return g_realWriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
    }

    EnterCriticalSection(&g_logCs);
    int idx = FindLogSlotLocked(hFile);
    if (idx < 0) {
        LeaveCriticalSection(&g_logCs);
        bool isLog = ShouldBufferLogHandle(hFile);
        if (!isLog) {
            MarkPassCached(hFile);
            return g_realWriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
        }
        EnterCriticalSection(&g_logCs);
        idx = FindLogSlotLocked(hFile);
        if (idx < 0) {
            for (size_t i = 0; i < kMaxLogSlots; ++i) {
                if (g_slots[i].handle == NULL && !g_slots[i].flushing) {
                    g_slots[i].handle = hFile;
                    g_slots[i].pending.reserve(8192);
                    InterlockedIncrement(&g_activeSlotCount);
                    idx = (int)i;
                    break;
                }
            }
        }
        if (idx < 0) {
            LeaveCriticalSection(&g_logCs);
            return g_realWriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
        }
    }

    if (g_slots[idx].pending.size() + (size_t)nNumberOfBytesToWrite <= kMaxPendingBytes) {
        const char* bytes = (const char*)lpBuffer;
        g_slots[idx].pending.insert(g_slots[idx].pending.end(), bytes, bytes + nNumberOfBytesToWrite);
        bool wakeNow = (g_slots[idx].pending.size() >= kWakeBatchBytes);
        LeaveCriticalSection(&g_logCs);
        if (wakeNow) WakeConditionVariable(&g_wakeCv);
        InterlockedIncrement64(&g_bufferedWrites);
        InterlockedAdd64(&g_bufferedBytes, (LONG64)nNumberOfBytesToWrite);
        if (lpNumberOfBytesWritten != NULL) *lpNumberOfBytesWritten = nNumberOfBytesToWrite;
        return TRUE;
    }

    LeaveCriticalSection(&g_logCs);
    FlushSlotSync(hFile, false);
    return g_realWriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
}

BOOL WINAPI Hook_FlushFileBuffers(HANDLE hFile) {
    if (!g_realFlushFileBuffers) return FALSE;
    if (InterlockedCompareExchange(&g_enabled, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_activeSlotCount, 0, 0) > 0 &&
        hFile != NULL && hFile != INVALID_HANDLE_VALUE &&
        !IsPassCached(hFile)) {
        EnterCriticalSection(&g_logCs);
        int idx = FindLogSlotLocked(hFile);
        if (idx >= 0) {
            bool wakeNow = !g_slots[idx].pending.empty();
            LeaveCriticalSection(&g_logCs);
            if (wakeNow) WakeConditionVariable(&g_wakeCv);
            InterlockedIncrement64(&g_elidedFlushes);
            return TRUE;
        }
        LeaveCriticalSection(&g_logCs);
    }
    return g_realFlushFileBuffers(hFile);
}

BOOL WINAPI Hook_CloseHandle(HANDLE hObject) {
    if (!g_realCloseHandle) return FALSE;
    if (hObject != NULL && hObject != INVALID_HANDLE_VALUE) {
        EvictPassCached(hObject);
        if (InterlockedCompareExchange(&g_activeSlotCount, 0, 0) > 0) {
            FlushSlotSync(hObject, true);
        }
    }
    return g_realCloseHandle(hObject);
}

BOOL WINAPI Hook_ReadFile(HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead,
                          LPDWORD lpNumberOfBytesRead, LPOVERLAPPED lpOverlapped) {
    if (!g_realReadFile) return FALSE;
    if (InterlockedCompareExchange(&g_activeSlotCount, 0, 0) > 0 &&
        hFile != NULL && hFile != INVALID_HANDLE_VALUE && !IsPassCached(hFile)) {
        FlushSlotSync(hFile, false);
    }
    return g_realReadFile(hFile, lpBuffer, nNumberOfBytesToRead, lpNumberOfBytesRead, lpOverlapped);
}

DWORD WINAPI Hook_SetFilePointer(HANDLE hFile, LONG lDistanceToMove, PLONG lpDistanceToMoveHigh, DWORD dwMoveMethod) {
    if (!g_realSetFilePointer) return INVALID_SET_FILE_POINTER;
    if (InterlockedCompareExchange(&g_activeSlotCount, 0, 0) > 0 &&
        hFile != NULL && hFile != INVALID_HANDLE_VALUE && !IsPassCached(hFile)) {
        FlushSlotSync(hFile, false);
    }
    return g_realSetFilePointer(hFile, lDistanceToMove, lpDistanceToMoveHigh, dwMoveMethod);
}

BOOL WINAPI Hook_SetFilePointerEx(HANDLE hFile, LARGE_INTEGER liDistanceToMove,
                                  PLARGE_INTEGER lpNewFilePointer, DWORD dwMoveMethod) {
    if (!g_realSetFilePointerEx) return FALSE;
    if (InterlockedCompareExchange(&g_activeSlotCount, 0, 0) > 0 &&
        hFile != NULL && hFile != INVALID_HANDLE_VALUE && !IsPassCached(hFile)) {
        FlushSlotSync(hFile, false);
    }
    return g_realSetFilePointerEx(hFile, liDistanceToMove, lpNewFilePointer, dwMoveMethod);
}

void** FindKernel32IatSlot(HMODULE mod, const char* funcName) {
    const BYTE* base = (const BYTE*)mod;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0) return NULL;

    const IMAGE_IMPORT_DESCRIPTOR* imp = (const IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress);
    for (; imp->Name != 0; ++imp) {
        const char* dll = (const char*)(base + imp->Name);
        if (_stricmp(dll, "KERNEL32.dll") != 0) continue;
        const IMAGE_THUNK_DATA64* oft = (const IMAGE_THUNK_DATA64*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA64* ft = (IMAGE_THUNK_DATA64*)(base + imp->FirstThunk);
        for (; oft->u1.AddressOfData != 0; ++oft, ++ft) {
            if (IMAGE_SNAP_BY_ORDINAL64(oft->u1.Ordinal)) continue;
            const IMAGE_IMPORT_BY_NAME* ibn = (const IMAGE_IMPORT_BY_NAME*)(base + oft->u1.AddressOfData);
            if (strcmp((const char*)ibn->Name, funcName) == 0) {
                return (void**)&ft->u1.Function;
            }
        }
    }
    return NULL;
}

bool PatchIatSlot(void** slot, void* newFn, void** outOrig) {
    DWORD oldProt = 0;
    if (!slot || !newFn) return false;
    void* orig = *slot;
    if (orig == NULL) return false;
    if (outOrig) *outOrig = orig;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    void* prev = InterlockedExchangePointer(slot, newFn);
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    if (outOrig && prev != NULL) *outOrig = prev;
    return prev != NULL;
}

}

extern "C" {

int PerfAsyncLog_Initialize(int startEnabled) {
    if (InterlockedCompareExchange(&g_installed, 0, 0) != 0) {
        PerfAsyncLog_SetEnabled(startEnabled);
        return 1;
    }

    HMODULE mainMod = GetModuleHandleA(NULL);
    if (mainMod == NULL) return 0;

    void** slotWrite = FindKernel32IatSlot(mainMod, "WriteFile");
    void** slotFlush = FindKernel32IatSlot(mainMod, "FlushFileBuffers");
    void** slotClose = FindKernel32IatSlot(mainMod, "CloseHandle");
    void** slotRead = FindKernel32IatSlot(mainMod, "ReadFile");
    void** slotSeek = FindKernel32IatSlot(mainMod, "SetFilePointer");
    void** slotSeekEx = FindKernel32IatSlot(mainMod, "SetFilePointerEx");
    if (!slotWrite || !slotClose) {
        Plugin_Log("[perf_async_log] missing WriteFile/CloseHandle IAT slots");
        return 0;
    }

    InitializeCriticalSectionAndSpinCount(&g_logCs, 4000);
    InitializeConditionVariable(&g_wakeCv);
    InitializeConditionVariable(&g_doneCv);
    g_csReady = true;
    memset((void*)g_passKeys, 0, sizeof(g_passKeys));
    for (size_t i = 0; i < kMaxLogSlots; ++i) {
        g_slots[i].handle = NULL;
        g_slots[i].flushing = false;
    }

    InterlockedExchange(&g_shutdown, 0);
    InterlockedExchange(&g_enabled, startEnabled ? 1 : 0);

    g_flusherThread = CreateThread(NULL, 0, FlusherThreadProc, NULL, 0, NULL);
    if (g_flusherThread == NULL) {
        InterlockedExchange(&g_enabled, 0);
        return 0;
    }

    PatchIatSlot(slotWrite, (void*)Hook_WriteFile, (void**)&g_realWriteFile);
    PatchIatSlot(slotClose, (void*)Hook_CloseHandle, (void**)&g_realCloseHandle);
    if (slotFlush) PatchIatSlot(slotFlush, (void*)Hook_FlushFileBuffers, (void**)&g_realFlushFileBuffers);
    if (slotRead) PatchIatSlot(slotRead, (void*)Hook_ReadFile, (void**)&g_realReadFile);
    if (slotSeek) PatchIatSlot(slotSeek, (void*)Hook_SetFilePointer, (void**)&g_realSetFilePointer);
    if (slotSeekEx) PatchIatSlot(slotSeekEx, (void*)Hook_SetFilePointerEx, (void**)&g_realSetFilePointerEx);

    InterlockedExchange(&g_installed, 1);
    Plugin_Log("[perf_async_log] installed IAT log buffer (enabled=%d flush=%lums)",
               startEnabled ? 1 : 0, (unsigned long)kFlushIntervalMs);
    return 1;
}

void PerfAsyncLog_Shutdown(void) {
    if (InterlockedCompareExchange(&g_installed, 0, 0) == 0) return;
    InterlockedExchange(&g_enabled, 0);
    InterlockedExchange(&g_shutdown, 1);
    if (g_csReady) {
        WakeAllConditionVariable(&g_wakeCv);
    }
    if (g_flusherThread != NULL) {
        WaitForSingleObject(g_flusherThread, 2000);
        CloseHandle(g_flusherThread);
        g_flusherThread = NULL;
    }
    FlushAllSlotsInternal();
}

void PerfAsyncLog_SetEnabled(int enabled) {
    InterlockedExchange(&g_enabled, enabled ? 1 : 0);
    if (!enabled) {
        FlushAllSlotsInternal();
    }
}

int PerfAsyncLog_IsEnabled(void) {
    return InterlockedCompareExchange(&g_enabled, 0, 0) != 0 ? 1 : 0;
}

int PerfAsyncLog_IsInstalled(void) {
    return InterlockedCompareExchange(&g_installed, 0, 0) != 0 ? 1 : 0;
}

void PerfAsyncLog_FlushAll(void) {
    FlushAllSlotsInternal();
}

void PerfAsyncLog_ResetCounters(void) {
    InterlockedExchange64(&g_bufferedWrites, 0);
    InterlockedExchange64(&g_bufferedBytes, 0);
    InterlockedExchange64(&g_flushedBatches, 0);
    InterlockedExchange64(&g_elidedFlushes, 0);
}

void PerfAsyncLog_GetStats(PerfAsyncLogStats* outStats) {
    if (!outStats) return;
    outStats->installed = PerfAsyncLog_IsInstalled();
    outStats->enabled = PerfAsyncLog_IsEnabled();
    outStats->activeLogs = (uint32_t)InterlockedCompareExchange(&g_activeSlotCount, 0, 0);
    outStats->bufferedWrites = (uint64_t)InterlockedCompareExchange64(&g_bufferedWrites, 0, 0);
    outStats->bufferedBytes = (uint64_t)InterlockedCompareExchange64(&g_bufferedBytes, 0, 0);
    outStats->flushedBatches = (uint64_t)InterlockedCompareExchange64(&g_flushedBatches, 0, 0);
    outStats->elidedFlushes = (uint64_t)InterlockedCompareExchange64(&g_elidedFlushes, 0, 0);
}

}
