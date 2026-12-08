#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>

#include "perf_allocator.h"

extern "C" {
#include "../SDK_RVA/common/plugin_log.h"
}

namespace {

constexpr size_t kSpanSize = 65536u;
constexpr uintptr_t kSpanMask = ~(uintptr_t)(kSpanSize - 1u);
constexpr size_t kSpanHeaderSize = 64u;
constexpr size_t kNumClasses = 19u;
constexpr size_t kMaxSlabSize = 8192u;
constexpr uint32_t kSpanMagic = 0x534C4142u;

constexpr uint8_t kStateActive = 0u;
constexpr uint8_t kStatePartial = 1u;
constexpr uint8_t kStateFull = 2u;
constexpr uint8_t kStatePooled = 3u;

static const uint16_t kClassSizes[kNumClasses] = {
    16, 32, 48, 64, 80, 96, 112, 128,
    160, 192, 256, 384, 512, 768, 1024, 1536, 2048, 4096, 8192
};

static const uint8_t kSmallLookup[17] = {
    0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 8, 9, 9, 10, 10, 10, 10
};

struct ThreadHeap;

struct alignas(64) SpanHeader {
    uint32_t magic;
    uint16_t sizeClass;
    uint16_t blockSize;
    uint16_t capacity;
    uint16_t bumpIndex;
    uint32_t ownerTid;
    int32_t localUsed;
    uint8_t listState;
    uint8_t pad[3];
    void* localFree;
    ThreadHeap* ownerHeap;
    SpanHeader* nextSpan;
    SpanHeader* prevSpan;
};

static_assert(sizeof(SpanHeader) <= kSpanHeaderSize, "SpanHeader exceeds 64 bytes");

struct ThreadHeap {
    uint32_t tid;
    uint32_t abandoned;
    SpanHeader* activeSpan[kNumClasses];
    SpanHeader* partialHead[kNumClasses];
    SpanHeader* fullHead[kNumClasses];
    void* volatile remoteFree[kNumClasses];
    uint64_t allocCount;
    uint64_t freeCount;
    uint64_t remoteDrainCount;
    ThreadHeap* nextAll;
    ThreadHeap* nextAbandoned;
};

typedef LPVOID (WINAPI* HeapAllocFn)(HANDLE, DWORD, SIZE_T);
typedef BOOL   (WINAPI* HeapFreeFn)(HANDLE, DWORD, LPVOID);
typedef LPVOID (WINAPI* HeapReAllocFn)(HANDLE, DWORD, LPVOID, SIZE_T);
typedef SIZE_T (WINAPI* HeapSizeFn)(HANDLE, DWORD, LPCVOID);

HANDLE g_procHeap = NULL;
uintptr_t g_arenaBase = 0;
size_t g_arenaSize = 0;
volatile LONG64 g_arenaBump = 0;

DWORD g_tlsIndex = TLS_OUT_OF_INDEXES;
DWORD g_flsIndex = FLS_OUT_OF_INDEXES;

SRWLOCK g_globalLock = SRWLOCK_INIT;
SpanHeader* g_freeSpanPool = NULL;
uint64_t g_committedSpans = 0;
uint64_t g_pooledSpans = 0;
ThreadHeap* g_allHeaps = NULL;
ThreadHeap* g_abandonedHeaps = NULL;
uint64_t g_threadHeapCount = 0;

volatile LONG g_installed = 0;
volatile LONG g_enabled = 0;

HeapAllocFn g_realHeapAlloc = NULL;
HeapFreeFn g_realHeapFree = NULL;
HeapReAllocFn g_realHeapReAlloc = NULL;
HeapSizeFn g_realHeapSize = NULL;

__forceinline bool IsSlabPtr(const void* p) {
    return ((uintptr_t)p - g_arenaBase) < g_arenaSize;
}

__forceinline size_t SizeToClass(size_t sz) {
    if (sz <= 256u) {
        return kSmallLookup[(sz + 15u) >> 4];
    }
    if (sz <= 384u) return 11u;
    if (sz <= 512u) return 12u;
    if (sz <= 768u) return 13u;
    if (sz <= 1024u) return 14u;
    if (sz <= 1536u) return 15u;
    if (sz <= 2048u) return 16u;
    if (sz <= 4096u) return 17u;
    return 18u;
}

SpanHeader* AcquireFreshSpan(void) {
    SpanHeader* sp = NULL;
    AcquireSRWLockExclusive(&g_globalLock);
    if (g_freeSpanPool != NULL) {
        sp = g_freeSpanPool;
        g_freeSpanPool = sp->nextSpan;
        --g_pooledSpans;
    }
    ReleaseSRWLockExclusive(&g_globalLock);
    if (sp != NULL) {
        sp->nextSpan = NULL;
        sp->prevSpan = NULL;
        return sp;
    }

    LONG64 off = InterlockedAdd64(&g_arenaBump, (LONG64)kSpanSize) - (LONG64)kSpanSize;
    if (off < 0 || (size_t)off + kSpanSize > g_arenaSize) {
        return NULL;
    }
    void* mem = VirtualAlloc((void*)(g_arenaBase + (uintptr_t)off), kSpanSize, MEM_COMMIT, PAGE_READWRITE);
    if (mem == NULL) return NULL;
    AcquireSRWLockExclusive(&g_globalLock);
    ++g_committedSpans;
    ReleaseSRWLockExclusive(&g_globalLock);
    return (SpanHeader*)mem;
}

void ReleaseSpanToPool(SpanHeader* sp) {
    sp->magic = 0;
    sp->ownerTid = 0;
    sp->ownerHeap = NULL;
    sp->localFree = NULL;
    sp->localUsed = 0;
    sp->listState = kStatePooled;
    sp->prevSpan = NULL;
    AcquireSRWLockExclusive(&g_globalLock);
    sp->nextSpan = g_freeSpanPool;
    g_freeSpanPool = sp;
    ++g_pooledSpans;
    ReleaseSRWLockExclusive(&g_globalLock);
}

void InitSpanForClass(SpanHeader* sp, size_t sc, ThreadHeap* th) {
    uint16_t bsz = kClassSizes[sc];
    sp->magic = kSpanMagic;
    sp->sizeClass = (uint16_t)sc;
    sp->blockSize = bsz;
    sp->capacity = (uint16_t)((kSpanSize - kSpanHeaderSize) / bsz);
    sp->bumpIndex = 0;
    sp->ownerTid = th->tid;
    sp->localUsed = 0;
    sp->listState = kStateActive;
    sp->pad[0] = 0;
    sp->pad[1] = 0;
    sp->pad[2] = 0;
    sp->localFree = NULL;
    sp->ownerHeap = th;
    sp->nextSpan = NULL;
    sp->prevSpan = NULL;
}

void ListRemove(SpanHeader** head, SpanHeader* sp) {
    if (sp->prevSpan != NULL) {
        sp->prevSpan->nextSpan = sp->nextSpan;
    } else if (*head == sp) {
        *head = sp->nextSpan;
    }
    if (sp->nextSpan != NULL) {
        sp->nextSpan->prevSpan = sp->prevSpan;
    }
    sp->nextSpan = NULL;
    sp->prevSpan = NULL;
}

void ListPushFront(SpanHeader** head, SpanHeader* sp) {
    sp->prevSpan = NULL;
    sp->nextSpan = *head;
    if (*head != NULL) {
        (*head)->prevSpan = sp;
    }
    *head = sp;
}

void ReturnBlockToOwnedSpan(ThreadHeap* th, SpanHeader* sp, void* ptr) {
    size_t sc = sp->sizeClass;
    *(void**)ptr = sp->localFree;
    sp->localFree = ptr;
    --sp->localUsed;

    if (sp->listState == kStateActive) {
        return;
    }
    if (sp->listState == kStateFull) {
        ListRemove(&th->fullHead[sc], sp);
        if (sp->localUsed == 0) {
            ReleaseSpanToPool(sp);
        } else {
            sp->listState = kStatePartial;
            ListPushFront(&th->partialHead[sc], sp);
        }
        return;
    }
    if (sp->listState == kStatePartial && sp->localUsed == 0) {
        ListRemove(&th->partialHead[sc], sp);
        ReleaseSpanToPool(sp);
    }
}

void DrainRemoteClass(ThreadHeap* th, size_t sc) {
    void* list = InterlockedExchangePointer(&th->remoteFree[sc], NULL);
    while (list != NULL) {
        void* next = *(void**)list;
        SpanHeader* sp = (SpanHeader*)((uintptr_t)list & kSpanMask);
        ++th->remoteDrainCount;
        ReturnBlockToOwnedSpan(th, sp, list);
        list = next;
    }
}

void WINAPI OnThreadExitFls(PVOID lpFlsData) {
    ThreadHeap* th = (ThreadHeap*)lpFlsData;
    if (th == NULL) return;
    for (size_t sc = 0; sc < kNumClasses; ++sc) {
        DrainRemoteClass(th, sc);
        SpanHeader* active = th->activeSpan[sc];
        if (active != NULL) {
            if (active->localUsed == 0) {
                ReleaseSpanToPool(active);
                th->activeSpan[sc] = NULL;
            } else {
                active->ownerTid = 0;
            }
        }
        for (SpanHeader* s = th->partialHead[sc]; s != NULL; s = s->nextSpan) {
            s->ownerTid = 0;
        }
        for (SpanHeader* s = th->fullHead[sc]; s != NULL; s = s->nextSpan) {
            s->ownerTid = 0;
        }
    }
    th->tid = 0;
    th->abandoned = 1;
    AcquireSRWLockExclusive(&g_globalLock);
    th->nextAbandoned = g_abandonedHeaps;
    g_abandonedHeaps = th;
    ReleaseSRWLockExclusive(&g_globalLock);
}

ThreadHeap* GetOrCreateThreadHeap(void) {
    ThreadHeap* th = (ThreadHeap*)TlsGetValue(g_tlsIndex);
    if (th != NULL) return th;

    uint32_t tid = (uint32_t)GetCurrentThreadId();
    AcquireSRWLockExclusive(&g_globalLock);
    if (g_abandonedHeaps != NULL) {
        th = g_abandonedHeaps;
        g_abandonedHeaps = th->nextAbandoned;
        th->nextAbandoned = NULL;
    }
    ReleaseSRWLockExclusive(&g_globalLock);

    if (th != NULL) {
        th->tid = tid;
        th->abandoned = 0;
        for (size_t sc = 0; sc < kNumClasses; ++sc) {
            if (th->activeSpan[sc] != NULL) th->activeSpan[sc]->ownerTid = tid;
            for (SpanHeader* s = th->partialHead[sc]; s != NULL; s = s->nextSpan) {
                s->ownerTid = tid;
            }
            for (SpanHeader* s = th->fullHead[sc]; s != NULL; s = s->nextSpan) {
                s->ownerTid = tid;
            }
        }
    } else {
        th = (ThreadHeap*)g_realHeapAlloc(g_procHeap, HEAP_ZERO_MEMORY, sizeof(ThreadHeap));
        if (th == NULL) return NULL;
        th->tid = tid;
        AcquireSRWLockExclusive(&g_globalLock);
        th->nextAll = g_allHeaps;
        g_allHeaps = th;
        ++g_threadHeapCount;
        ReleaseSRWLockExclusive(&g_globalLock);
    }

    TlsSetValue(g_tlsIndex, th);
    if (g_flsIndex != FLS_OUT_OF_INDEXES) {
        FlsSetValue(g_flsIndex, th);
    }
    return th;
}

__forceinline void* FastAllocFromSpan(SpanHeader* sp) {
    if (sp->localFree != NULL) {
        void* p = sp->localFree;
        sp->localFree = *(void**)p;
        ++sp->localUsed;
        return p;
    }
    if (sp->bumpIndex < sp->capacity) {
        void* p = (unsigned char*)sp + kSpanHeaderSize + (size_t)sp->bumpIndex * (size_t)sp->blockSize;
        ++sp->bumpIndex;
        ++sp->localUsed;
        return p;
    }
    return NULL;
}

void* SlabAlloc(size_t sz, bool zeroMem) {
    ThreadHeap* th = GetOrCreateThreadHeap();
    if (th == NULL) return NULL;
    size_t sc = SizeToClass(sz);
    SpanHeader* sp = th->activeSpan[sc];
    void* p = NULL;

    if (sp != NULL) {
        p = FastAllocFromSpan(sp);
    }

    if (p == NULL) {
        if (th->remoteFree[sc] != NULL) {
            DrainRemoteClass(th, sc);
            if (th->activeSpan[sc] != NULL) {
                p = FastAllocFromSpan(th->activeSpan[sc]);
            }
        }
    }

    if (p == NULL) {
        if (sp != NULL) {
            sp->listState = kStateFull;
            ListPushFront(&th->fullHead[sc], sp);
            th->activeSpan[sc] = NULL;
        }
        SpanHeader* next = th->partialHead[sc];
        if (next != NULL) {
            ListRemove(&th->partialHead[sc], next);
            next->listState = kStateActive;
            th->activeSpan[sc] = next;
            p = FastAllocFromSpan(next);
        }
    }

    if (p == NULL) {
        SpanHeader* fresh = AcquireFreshSpan();
        if (fresh == NULL) return NULL;
        InitSpanForClass(fresh, sc, th);
        th->activeSpan[sc] = fresh;
        p = FastAllocFromSpan(fresh);
    }

    if (p != NULL) {
        ++th->allocCount;
        if (zeroMem) {
            memset(p, 0, kClassSizes[sc]);
        }
    }
    return p;
}

void SlabFree(void* ptr) {
    SpanHeader* sp = (SpanHeader*)((uintptr_t)ptr & kSpanMask);
    uint32_t curTid = (uint32_t)GetCurrentThreadId();
    if (sp->ownerTid == curTid) {
        ThreadHeap* th = (ThreadHeap*)TlsGetValue(g_tlsIndex);
        if (th != NULL) {
            ++th->freeCount;
            ReturnBlockToOwnedSpan(th, sp, ptr);
            return;
        }
    }

    ThreadHeap* owner = sp->ownerHeap;
    size_t sc = sp->sizeClass;
    for (;;) {
        void* head = owner->remoteFree[sc];
        *(void**)ptr = head;
        if (InterlockedCompareExchangePointer(&owner->remoteFree[sc], ptr, head) == head) {
            break;
        }
    }
}

LPVOID WINAPI Hook_HeapAlloc(HANDLE hHeap, DWORD dwFlags, SIZE_T dwBytes) {
    if (g_enabled && hHeap == g_procHeap && dwBytes <= kMaxSlabSize &&
        (dwFlags & ~(DWORD)HEAP_ZERO_MEMORY) == 0) {
        void* p = SlabAlloc(dwBytes, (dwFlags & HEAP_ZERO_MEMORY) != 0);
        if (p != NULL) return p;
    }
    return g_realHeapAlloc(hHeap, dwFlags, dwBytes);
}

BOOL WINAPI Hook_HeapFree(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem) {
    if (lpMem != NULL && IsSlabPtr(lpMem)) {
        SlabFree(lpMem);
        return TRUE;
    }
    return g_realHeapFree(hHeap, dwFlags, lpMem);
}

SIZE_T WINAPI Hook_HeapSize(HANDLE hHeap, DWORD dwFlags, LPCVOID lpMem) {
    if (lpMem != NULL && IsSlabPtr(lpMem)) {
        const SpanHeader* sp = (const SpanHeader*)((uintptr_t)lpMem & kSpanMask);
        return (SIZE_T)sp->blockSize;
    }
    return g_realHeapSize(hHeap, dwFlags, lpMem);
}

LPVOID WINAPI Hook_HeapReAlloc(HANDLE hHeap, DWORD dwFlags, LPVOID lpMem, SIZE_T dwBytes) {
    if (lpMem != NULL && IsSlabPtr(lpMem)) {
        SpanHeader* sp = (SpanHeader*)((uintptr_t)lpMem & kSpanMask);
        size_t oldSize = sp->blockSize;
        if (dwBytes <= oldSize) {
            return lpMem;
        }
        if ((dwFlags & HEAP_REALLOC_IN_PLACE_ONLY) != 0) {
            return NULL;
        }
        LPVOID newMem = NULL;
        bool zeroMem = (dwFlags & HEAP_ZERO_MEMORY) != 0;
        if (g_enabled && hHeap == g_procHeap && dwBytes <= kMaxSlabSize &&
            (dwFlags & ~(DWORD)HEAP_ZERO_MEMORY) == 0) {
            newMem = SlabAlloc(dwBytes, false);
        }
        if (newMem == NULL) {
            newMem = g_realHeapAlloc(hHeap, dwFlags & ~(DWORD)HEAP_REALLOC_IN_PLACE_ONLY, dwBytes);
        }
        if (newMem == NULL) return NULL;
        memcpy(newMem, lpMem, oldSize);
        if (zeroMem && dwBytes > oldSize) {
            memset((unsigned char*)newMem + oldSize, 0, dwBytes - oldSize);
        }
        SlabFree(lpMem);
        return newMem;
    }
    return g_realHeapReAlloc(hHeap, dwFlags, lpMem, dwBytes);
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
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    void* prev = InterlockedExchangePointer(slot, newFn);
    DWORD dummy = 0;
    VirtualProtect(slot, sizeof(void*), oldProt, &dummy);
    if (outOrig) *outOrig = prev;
    return prev != NULL;
}

}

extern "C" {

int PerfAlloc_Initialize(int startEnabled) {
    if (InterlockedCompareExchange(&g_installed, 0, 0) != 0) {
        InterlockedExchange(&g_enabled, startEnabled ? 1 : 0);
        return 1;
    }

    HMODULE mainMod = GetModuleHandleA(NULL);
    if (mainMod == NULL) return 0;

    void** slotAlloc = FindKernel32IatSlot(mainMod, "HeapAlloc");
    void** slotFree = FindKernel32IatSlot(mainMod, "HeapFree");
    void** slotReAlloc = FindKernel32IatSlot(mainMod, "HeapReAlloc");
    void** slotSize = FindKernel32IatSlot(mainMod, "HeapSize");
    if (!slotAlloc || !slotFree || !slotReAlloc || !slotSize) {
        Plugin_Log("[perf_alloc] missing kernel32 IAT heap slots");
        return 0;
    }

    g_procHeap = GetProcessHeap();
    if (g_procHeap == NULL) return 0;

    g_tlsIndex = TlsAlloc();
    if (g_tlsIndex == TLS_OUT_OF_INDEXES) return 0;
    g_flsIndex = FlsAlloc(OnThreadExitFls);

    static const size_t kTrySizes[] = {
        4ULL * 1024 * 1024 * 1024,
        2ULL * 1024 * 1024 * 1024,
        1ULL * 1024 * 1024 * 1024
    };
    void* arena = NULL;
    for (size_t i = 0; i < sizeof(kTrySizes) / sizeof(kTrySizes[0]); ++i) {
        arena = VirtualAlloc(NULL, kTrySizes[i], MEM_RESERVE, PAGE_NOACCESS);
        if (arena != NULL) {
            g_arenaBase = (uintptr_t)arena;
            g_arenaSize = kTrySizes[i];
            break;
        }
    }
    if (arena == NULL) {
        Plugin_Log("[perf_alloc] VirtualAlloc reserve failed");
        return 0;
    }

    g_realHeapAlloc = (HeapAllocFn)(*slotAlloc);
    g_realHeapFree = (HeapFreeFn)(*slotFree);
    g_realHeapReAlloc = (HeapReAllocFn)(*slotReAlloc);
    g_realHeapSize = (HeapSizeFn)(*slotSize);

    InterlockedExchange(&g_enabled, 0);
    if (!PatchIatSlot(slotFree, (void*)Hook_HeapFree, (void**)&g_realHeapFree) ||
        !PatchIatSlot(slotReAlloc, (void*)Hook_HeapReAlloc, (void**)&g_realHeapReAlloc) ||
        !PatchIatSlot(slotSize, (void*)Hook_HeapSize, (void**)&g_realHeapSize) ||
        !PatchIatSlot(slotAlloc, (void*)Hook_HeapAlloc, (void**)&g_realHeapAlloc)) {
        Plugin_Log("[perf_alloc] IAT patch failed");
        return 0;
    }

    InterlockedExchange(&g_installed, 1);
    InterlockedExchange(&g_enabled, startEnabled ? 1 : 0);
    Plugin_Log("[perf_alloc] installed O(1) lock-free slab allocator arena=%llu MB maxBlock=%zu enabled=%d",
               (unsigned long long)(g_arenaSize / (1024ULL * 1024ULL)), kMaxSlabSize, startEnabled ? 1 : 0);
    return 1;
}

void PerfAlloc_SetEnabled(int enabled) {
    if (InterlockedCompareExchange(&g_installed, 0, 0) != 0) {
        InterlockedExchange(&g_enabled, enabled ? 1 : 0);
    }
}

int PerfAlloc_IsInstalled(void) {
    return InterlockedCompareExchange(&g_installed, 0, 0) != 0 ? 1 : 0;
}

int PerfAlloc_IsEnabled(void) {
    return (InterlockedCompareExchange(&g_installed, 0, 0) != 0 &&
            InterlockedCompareExchange(&g_enabled, 0, 0) != 0) ? 1 : 0;
}

void PerfAlloc_GetStats(PerfAllocStats* outStats) {
    if (!outStats) return;
    memset(outStats, 0, sizeof(*outStats));
    outStats->installed = PerfAlloc_IsInstalled();
    outStats->enabled = PerfAlloc_IsEnabled();
    outStats->arenaBytes = g_arenaSize;

    AcquireSRWLockShared(&g_globalLock);
    outStats->committedSpans = g_committedSpans;
    outStats->pooledSpans = g_pooledSpans;
    outStats->threadHeaps = g_threadHeapCount;
    for (ThreadHeap* h = g_allHeaps; h != NULL; h = h->nextAll) {
        outStats->slabAllocs += h->allocCount;
        outStats->slabFrees += h->freeCount;
        outStats->remoteFrees += h->remoteDrainCount;
    }
    ReleaseSRWLockShared(&g_globalLock);
}

void PerfAlloc_ResetCounters(void) {
    AcquireSRWLockShared(&g_globalLock);
    for (ThreadHeap* h = g_allHeaps; h != NULL; h = h->nextAll) {
        h->allocCount = 0;
        h->freeCount = 0;
        h->remoteDrainCount = 0;
    }
    ReleaseSRWLockShared(&g_globalLock);
}

}
