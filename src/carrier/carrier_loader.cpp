#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <vector>

#include "carrier.h"
#include "../plugin/SDK_RVA/common/log.h"

static void LogPath(char* out, size_t n) {
    Log_BuildReportPath(out, n, LOADER_LOG_FILE);
}

static const char* const kProxyNames[29] = {
    "D3DAssemble",
    "DebugSetMute",
    "D3DCompile",
    "D3DCompile2",
    "D3DCompileFromFile",
    "D3DCompressShaders",
    "D3DCreateBlob",
    "D3DCreateFunctionLinkingGraph",
    "D3DCreateLinker",
    "D3DDecompressShaders",
    "D3DDisassemble",
    "D3DDisassemble10Effect",
    "D3DDisassemble11Trace",
    "D3DDisassembleRegion",
    "D3DGetBlobPart",
    "D3DGetDebugInfo",
    "D3DGetInputAndOutputSignatureBlob",
    "D3DGetInputSignatureBlob",
    "D3DGetOutputSignatureBlob",
    "D3DGetTraceInstructionOffsets",
    "D3DLoadModule",
    "D3DPreprocess",
    "D3DReadFileToBlob",
    "D3DReflect",
    "D3DReflectLibrary",
    "D3DReturnFailure1",
    "D3DSetBlobPart",
    "D3DStripShader",
    "D3DWriteBlobToFile"
};

static HMODULE g_self = NULL;
static HMODULE volatile g_realProxyModule = NULL;

extern "C" {
void* g_proxyProcs[29] = {};

void* ProxyResolve(unsigned int index) {
    if (index >= 29) return NULL;
    void* cached = InterlockedCompareExchangePointer(&g_proxyProcs[index], NULL, NULL);
    if (cached != NULL) return cached;
    HMODULE real = (HMODULE)InterlockedCompareExchangePointer((PVOID volatile*)&g_realProxyModule, NULL, NULL);
    if (real == NULL) {
        wchar_t sysDir[MAX_PATH];
        wchar_t full[MAX_PATH];
        UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
        if (n == 0 || n + 20 >= MAX_PATH) return NULL;
        _snwprintf_s(full, _countof(full), _TRUNCATE, L"%s\\D3DCOMPILER_47.dll", sysDir);
        HMODULE loaded = LoadLibraryExW(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        if (loaded == NULL) return NULL;
        if (loaded == g_self) {
            FreeLibrary(loaded);
            return NULL;
        }
        HMODULE prior = (HMODULE)InterlockedCompareExchangePointer((PVOID volatile*)&g_realProxyModule, (PVOID)loaded, NULL);
        if (prior != NULL) {
            FreeLibrary(loaded);
            real = prior;
        } else {
            real = loaded;
        }
    }
    for (int i = 0; i < 29; ++i) {
        if (InterlockedCompareExchangePointer(&g_proxyProcs[i], NULL, NULL) == NULL) {
            FARPROC p = GetProcAddress(real, kProxyNames[i]);
            if ((void*)p != NULL) InterlockedExchangePointer(&g_proxyProcs[i], (PVOID)(void*)p);
        }
    }
    return InterlockedCompareExchangePointer(&g_proxyProcs[index], NULL, NULL);
}
}

static void PLog(const char* fmt, ...) {
    char path[MAX_PATH];
    va_list arguments;
    LogPath(path, sizeof(path));
    va_start(arguments, fmt);
    Log_AppendV(path, fmt, arguments);
    va_end(arguments);
}

static BYTE* g_image = NULL;
static unsigned long g_crt_rva = 0;
static unsigned long g_rt_rva = 0;
static int g_rt_enabled = 0;
static int g_workers_override = 0;
static int g_coexist_external_perf = 0;
static char g_coexist_name[64] = "";

struct FuncRange { unsigned long begin, end; };

static const IMAGE_SECTION_HEADER* FindSection(BYTE* image, unsigned long rva,
                                               unsigned long size, bool* writable) {
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)image;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(image + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    unsigned i;
    for (i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        unsigned long vsize = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
        if (rva >= sec->VirtualAddress &&
            (unsigned long long)(rva - sec->VirtualAddress) + (unsigned long long)size <= (unsigned long long)vsize) {
            if (writable) *writable = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
            return sec;
        }
    }
    return NULL;
}

static void ReadFunctions(BYTE* image, std::vector<FuncRange>& out) {
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)image;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(image + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    unsigned i, j;
    for (i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".pdata", 6) != 0) continue;
        {
            unsigned count = sec->Misc.VirtualSize / sizeof(RUNTIME_FUNCTION);
            const RUNTIME_FUNCTION* rf = (const RUNTIME_FUNCTION*)(image + sec->VirtualAddress);
            for (j = 0; j < count; ++j) {
                if (rf[j].BeginAddress != 0) {
                    FuncRange f;
                    f.begin = rf[j].BeginAddress;
                    f.end = rf[j].EndAddress;
                    out.push_back(f);
                }
            }
        }
    }
}

static const FuncRange* FunctionOf(const std::vector<FuncRange>& funcs, unsigned long rva) {
    size_t lo = 0, hi = funcs.size();
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (funcs[mid].begin <= rva) lo = mid + 1; else hi = mid;
    }
    if (lo == 0) return NULL;
    {
        const FuncRange& f = funcs[lo - 1];
        return (rva < f.end) ? &f : NULL;
    }
}

static unsigned long FunctionStart(const std::vector<FuncRange>& funcs, unsigned long rva) {
    const FuncRange* f = FunctionOf(funcs, rva);
    return f ? f->begin : 0;
}

static bool DecodeIndexTest(const BYTE* code, unsigned long rva, unsigned long* target) {
    if (code[0] == 0x83 && code[1] == 0x3D && code[6] == 0xFF) {
        *target = rva + 7 + *(const int*)(code + 2);
        return true;
    }
    if (code[0] == 0x81 && code[1] == 0x3D &&
        *(const unsigned*)(code + 6) == 0xFFFFFFFFu) {
        *target = rva + 10 + *(const int*)(code + 2);
        return true;
    }
    return false;
}

static bool CmdHasTokenICase(const char* cmd, const char* tok) {
    size_t tlen;
    if (!cmd || !tok || !tok[0]) return false;
    tlen = strlen(tok);
    for (const char* p = cmd; *p; ++p) {
        if (_strnicmp(p, tok, tlen) == 0) {
            bool lOk = (p == cmd || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '"');
            char rc = p[tlen];
            bool rOk = (rc == '\0' || rc == ' ' || rc == '\t' || rc == '"');
            if (lOk && rOk) return true;
        }
    }
    return false;
}

static int CmdReadIntArg(const char* cmd, const char* prefix) {
    size_t plen;
    if (!cmd || !prefix) return 0;
    plen = strlen(prefix);
    for (const char* p = cmd; *p; ++p) {
        if (_strnicmp(p, prefix, plen) == 0) {
            if (p == cmd || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '"') {
                return atoi(p + plen);
            }
        }
    }
    return 0;
}

static void DetectCoreCounts(int* outPhysical, int* outLogical) {
    DWORD needed = 0;
    int phys = 0;
    int logi = 0;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    logi = (int)si.dwNumberOfProcessors;

    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &needed) &&
        GetLastError() == ERROR_INSUFFICIENT_BUFFER && needed > 0) {
        std::vector<BYTE> buf(needed);
        if (GetLogicalProcessorInformationEx(RelationProcessorCore,
            (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &needed)) {
            size_t off = 0;
            while (off + 8 <= needed) {
                const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX* info =
                    (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf.data() + off);
                if (info->Size < 8 || off + info->Size > needed) break;
                if (info->Relationship == RelationProcessorCore) ++phys;
                off += info->Size;
            }
        }
    }
    if (phys <= 0) phys = logi;
    if (outPhysical) *outPhysical = phys;
    if (outLogical) *outLogical = logi;
}

static int DetectExternalPerfPlugin(const char* exePath, const char* cmd, char* outName, size_t outCap) {
    char dir[MAX_PATH];
    char pathBuf[MAX_PATH];
    const char* slash;
    size_t dirLen;
    if (outName && outCap > 0) outName[0] = '\0';
    if (CmdHasTokenICase(cmd, "-no_perf_coexist") || CmdHasTokenICase(cmd, "-perf_coexist=off")) {
        return 0;
    }
    if (CmdHasTokenICase(cmd, "-perf_coexist") || CmdHasTokenICase(cmd, "-perf_coexist=on")) {
        if (outName && outCap > 0) _snprintf_s(outName, outCap, _TRUNCATE, "forced");
        return 1;
    }
    if (GetModuleHandleA("hoi4_perf_accel.dll") != NULL) {
        if (outName && outCap > 0) _snprintf_s(outName, outCap, _TRUNCATE, "hoi4_perf_accel.dll");
        return 1;
    }
    if (!exePath || !exePath[0]) return 0;
    slash = strrchr(exePath, '\\');
    if (!slash) return 0;
    dirLen = (size_t)(slash - exePath);
    if (dirLen == 0 || dirLen + 48 >= MAX_PATH) return 0;
    memcpy(dir, exePath, dirLen);
    dir[dirLen] = '\0';

    _snprintf_s(pathBuf, sizeof(pathBuf), _TRUNCATE, "%s\\version.dll", dir);
    if (GetFileAttributesA(pathBuf) == INVALID_FILE_ATTRIBUTES) return 0;
    _snprintf_s(pathBuf, sizeof(pathBuf), _TRUNCATE, "%s\\plugins\\hoi4_perf_accel.dll", dir);
    if (GetFileAttributesA(pathBuf) == INVALID_FILE_ATTRIBUTES) return 0;
    _snprintf_s(pathBuf, sizeof(pathBuf), _TRUNCATE, "%s\\plugins\\hoi4_perf_accel.ini", dir);
    if (GetFileAttributesA(pathBuf) != INVALID_FILE_ATTRIBUTES) {
        if (GetPrivateProfileIntA("general", "enabled", 1, pathBuf) == 0) {
            return 0;
        }
    }
    if (outName && outCap > 0) _snprintf_s(outName, outCap, _TRUNCATE, "hoi4_perf_accel.dll");
    return 1;
}

static void EarlyPerfBootstrap(HMODULE main_module) {
    char exePath[MAX_PATH];
    const char* exeName;
    const char* cmd;
    int physCores = 0;
    int logiCores = 0;
    BYTE* base = (BYTE*)main_module;
    const IMAGE_DOS_HEADER* dos;
    const IMAGE_NT_HEADERS* nt;
    const IMAGE_SECTION_HEADER* sec;
    const IMAGE_SECTION_HEADER* textSec = NULL;
    const IMAGE_SECTION_HEADER* rdataSec = NULL;
    unsigned i;

    if (!base) return;
    if (GetModuleFileNameA(NULL, exePath, MAX_PATH) == 0) return;
    exeName = strrchr(exePath, '\\');
    exeName = exeName ? exeName + 1 : exePath;
    if (_stricmp(exeName, "hoi4.exe") != 0) return;

    dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return;

    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".text", 5) == 0) textSec = sec;
        if (memcmp(sec->Name, ".rdata", 6) == 0) rdataSec = sec;
    }
    if (!textSec || !rdataSec) return;

    cmd = GetCommandLineA();
    g_coexist_external_perf = DetectExternalPerfPlugin(exePath, cmd, g_coexist_name, sizeof(g_coexist_name));
    DetectCoreCounts(&physCores, &logiCores);

    if (!g_coexist_external_perf &&
        CmdHasTokenICase(cmd, "-perf_render_thread") &&
        !CmdHasTokenICase(cmd, "-no_perf") && !CmdHasTokenICase(cmd, "--no_perf") &&
        !CmdHasTokenICase(cmd, "-no_render_thread") && physCores >= 4) {
        unsigned long rdStart = rdataSec->VirtualAddress;
        unsigned long rdSize = rdataSec->Misc.VirtualSize ? rdataSec->Misc.VirtualSize : rdataSec->SizeOfRawData;
        const BYTE* rd = base + rdStart;
        const char* needle = "render_thread";
        size_t nlen = 13;
        unsigned long strRva = 0;
        for (unsigned long p = 1; p + nlen + 1 < rdSize; ++p) {
            if (rd[p - 1] == 0 && rd[p] == 'r' && rd[p + nlen] == 0 && memcmp(rd + p, needle, nlen) == 0) {
                strRva = rdStart + p;
                break;
            }
        }
        if (strRva != 0) {
            unsigned long txStart = textSec->VirtualAddress;
            unsigned long txSize = textSec->Misc.VirtualSize ? textSec->Misc.VirtualSize : textSec->SizeOfRawData;
            const BYTE* tx = base + txStart;
            for (unsigned long p = 0; p + 44 < txSize; ++p) {
                if ((tx[p] == 0x48 || tx[p] == 0x4C) && tx[p + 1] == 0x8D && (tx[p + 2] & 0xC7) == 0x05) {
                    int disp = 0;
                    memcpy(&disp, tx + p + 3, 4);
                    if (txStart + p + 7 + (unsigned long)disp == strRva) {
                        for (unsigned long k = 7; k <= 36; ++k) {
                            if (tx[p + k] == 0xC6 && tx[p + k + 1] == 0x05 && tx[p + k + 6] == 0x01) {
                                int gdisp = 0;
                                memcpy(&gdisp, tx + p + k + 2, 4);
                                unsigned long grva = txStart + p + k + 7 + (unsigned long)gdisp;
                                bool writable = false;
                                if (FindSection(base, grva, 1, &writable) != NULL && writable) {
                                    base[grva] = 1;
                                    g_rt_rva = grva;
                                    g_rt_enabled = 1;
                                }
                                break;
                            }
                        }
                        if (g_rt_enabled) break;
                    }
                }
            }
        }
    }

    {
        int wantWorkers = CmdReadIntArg(cmd, "-perf_workers=");
        if (wantWorkers <= 0 &&
            !g_coexist_external_perf &&
            !CmdHasTokenICase(cmd, "-no_perf") && !CmdHasTokenICase(cmd, "--no_perf") &&
            !CmdHasTokenICase(cmd, "-no_perf_workers") &&
            logiCores > physCores && physCores >= 8) {
            wantWorkers = physCores;
        }
        if (wantWorkers >= 4 && wantWorkers <= 64) {
            static const BYTE kSig[] = {0xB9, 0x04, 0x00, 0x00, 0x00, 0x3B, 0xC1, 0x0F, 0x42, 0xC1};
            unsigned long txStart = textSec->VirtualAddress;
            unsigned long txSize = textSec->Misc.VirtualSize ? textSec->Misc.VirtualSize : textSec->SizeOfRawData;
            BYTE* tx = base + txStart;
            unsigned long hit = 0;
            int matches = 0;
            for (unsigned long p = 9; p + sizeof(kSig) < txSize; ++p) {
                if (memcmp(tx + p, kSig, sizeof(kSig)) == 0 &&
                    tx[p - 9] == 0x48 && tx[p - 8] == 0x83 && tx[p - 7] == 0xEC && tx[p - 6] == 0x28 && tx[p - 5] == 0xE8) {
                    hit = p - 9;
                    ++matches;
                }
            }
            if (matches == 1) {
                DWORD oldProt = 0;
                BYTE* fn = tx + hit;
                if (VirtualProtect(fn, 8, PAGE_EXECUTE_READWRITE, &oldProt)) {
                    unsigned int v = (unsigned int)wantWorkers;
                    fn[0] = 0xB8;
                    memcpy(fn + 1, &v, 4);
                    fn[5] = 0xC3;
                    DWORD dummy = 0;
                    VirtualProtect(fn, 8, oldProt, &dummy);
                    FlushInstructionCache(GetCurrentProcess(), fn, 8);
                    g_workers_override = wantWorkers;
                }
            }
        }
    }
}

static void CrtProbeLocate(HMODULE main_module) {
    const IMAGE_DOS_HEADER* dos;
    const IMAGE_NT_HEADERS* nt;
    const IMAGE_SECTION_HEADER* text = NULL;
    const IMAGE_SECTION_HEADER* sec;
    std::vector<FuncRange> funcs;
    unsigned long begin, end, rva;
    std::vector<unsigned long> aborts, getters, found;
    size_t i;
    static const BYTE kFastFail[] = {0xB9, 0x07, 0x00, 0x00, 0x00, 0xCD, 0x29};

    g_image = (BYTE*)main_module;
    if (g_image == NULL) return;
    dos = (const IMAGE_DOS_HEADER*)g_image;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    nt = (const IMAGE_NT_HEADERS*)(g_image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    if (nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return;

    ReadFunctions(g_image, funcs);
    if (funcs.empty()) return;

    sec = IMAGE_FIRST_SECTION(nt);
    for (i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".text", 5) == 0) text = sec;
    }
    if (text == NULL) return;
    begin = text->VirtualAddress;
    end = begin + (text->Misc.VirtualSize ? text->Misc.VirtualSize : text->SizeOfRawData);

    for (rva = begin; rva + sizeof(kFastFail) < end; ++rva) {
        unsigned long entry;
        bool known = false;
        if (memcmp(g_image + rva, kFastFail, sizeof(kFastFail)) != 0) continue;
        entry = FunctionStart(funcs, rva);
        if (entry == 0) continue;
        for (i = 0; i < aborts.size(); ++i) if (aborts[i] == entry) known = true;
        if (!known) aborts.push_back(entry);
    }
    if (aborts.empty()) return;

    for (rva = begin; rva + 5 < end; ++rva) {
        unsigned long target, back;
        bool to_abort = false, guarded = false;
        if (g_image[rva] != 0xE8) continue;
        target = rva + 5 + *(const int*)(g_image + rva + 1);
        for (i = 0; i < aborts.size(); ++i) if (aborts[i] == target) to_abort = true;
        if (!to_abort) continue;
        for (back = 1; back <= 0x20 && rva >= back; ++back) {
            const BYTE* p = g_image + rva - back;
            if (p[0] == 0x48 && p[1] == 0x85 && p[2] == 0xC0) { guarded = true; break; }
        }
        if (!guarded) continue;
        for (back = 1; back <= 0x20 && rva >= back; ++back) {
            const BYTE* p = g_image + rva - back;
            unsigned long call, entry;
            bool to_abort2 = false, known = false;
            if (p[0] != 0xE8) continue;
            call = rva - back + 5 + *(const int*)(p + 1);
            entry = FunctionStart(funcs, call);
            if (entry == 0 || entry != call) continue;
            for (i = 0; i < aborts.size(); ++i) if (aborts[i] == entry) to_abort2 = true;
            if (to_abort2) continue;
            for (i = 0; i < getters.size(); ++i) if (getters[i] == entry) known = true;
            if (!known) getters.push_back(entry);
            break;
        }
    }
    if (getters.empty()) return;

    for (i = 0; i < getters.size(); ++i) {
        unsigned long entry = getters[i];
        const FuncRange* f = FunctionOf(funcs, entry);
        unsigned long target = 0, test_at = 0, test_len, k, r2;
        const BYTE* after;
        const BYTE* next;
        unsigned long after_len;
        bool read_back = false, writable = false, known = false;
        DWORD value;

        if (f == NULL || f->end <= f->begin + 16) continue;
        for (k = 0; k + 10 < 0x40 && entry + k + 10 < f->end; ++k) {
            if (DecodeIndexTest(g_image + entry + k, entry + k, &target)) { test_at = entry + k; break; }
        }
        if (test_at == 0) continue;
        test_len = (g_image[test_at] == 0x83) ? 7 : 10;
        after = g_image + test_at + test_len;
        if (after[0] != 0x75 && after[0] != 0x0F) continue;
        after_len = (after[0] == 0x0F) ? 6 : 2;
        next = g_image + test_at + test_len + after_len;
        if (next[0] != 0xEB && next[0] != 0xE9) {
            unsigned long set_len = 0;
            if ((next[0] == 0x31 || next[0] == 0x33) && next[1] == 0xC0) set_len = 2;
            else if (next[0] == 0xB8 && next[1] == 0 && next[2] == 0 && next[3] == 0 && next[4] == 0) set_len = 5;
            if (set_len == 0) continue;
            if (next[set_len] != 0xEB && next[set_len] != 0xE9) continue;
        }
        for (r2 = test_at + test_len; r2 + 6 < f->end; ++r2) {
            const BYTE* q = g_image + r2;
            if (q[0] == 0x8B && (q[1] & 0xC7) == 0x05) {
                if (r2 + 6 + *(const int*)(q + 2) == target) read_back = true;
            }
        }
        if (!read_back) continue;
        if (FindSection(g_image, target, sizeof(DWORD), &writable) == NULL || !writable) continue;
        value = *(const DWORD*)(g_image + target);
        if (value != 0xFFFFFFFFu && value > 0x4000u) continue;
        for (k = 0; k < found.size(); ++k) if (found[k] == target) known = true;
        if (!known) found.push_back(target);
    }

    if (found.size() != 1) return;
    g_crt_rva = found[0];
}

static bool CrtReady(void) {
    if (g_crt_rva == 0 || g_image == NULL) return false;
    return *(const DWORD*)(g_image + g_crt_rva) != 0xFFFFFFFFu;
}

enum StartHow {
    ST_ATTACH = 0, ST_THREAD_ATTACH, ST_MSGLOOP, ST_GIVEUP, ST_NOWAKEUP, ST_FALLBACK
};

static ULONGLONG g_attach_tick = 0;
static volatile LONG g_armed = 0;
static volatile LONG g_started = 0;
static unsigned long g_start_ms = 0;
static StartHow g_start_how = ST_ATTACH;

static const unsigned long kNoProbeSafeMs = 700;

static const unsigned long kDelayMs = 700;

static const unsigned long kGiveUpMs = 30000;

static unsigned long ProcessUptimeMs(void) { return (unsigned long)(GetTickCount64() - g_attach_tick); }

static bool SafeToStart(void) {
    if (g_crt_rva != 0) return CrtReady();
    return ProcessUptimeMs() >= kNoProbeSafeMs;
}

static bool ClaimStart(void) { return InterlockedCompareExchange(&g_started, 1, 0) == 0; }

static DWORD WINAPI Worker(void* param);

static void StartInline(StartHow how) {
    g_start_how = how;
    g_start_ms = ProcessUptimeMs();
    Worker((void*)(uintptr_t)how);
}

static void StartThread(StartHow how) {
    HANDLE t;
    g_start_how = how;
    g_start_ms = ProcessUptimeMs();
    t = CreateThread(NULL, 0, Worker, (void*)(uintptr_t)how, 0, NULL);
    if (t != NULL) { CloseHandle(t); return; }

    StartInline(how);
}

static UINT_PTR g_timer = 0;
static UINT_PTR (WINAPI* g_set_timer)(HWND, UINT_PTR, UINT, TIMERPROC) = NULL;
static BOOL (WINAPI* g_kill_timer)(HWND, UINT_PTR) = NULL;

static void ArmDeferredStart(void);

static VOID CALLBACK OnTimer(HWND, UINT, UINT_PTR, DWORD) {
    if (g_started != 0) {
        if (g_timer != 0 && g_kill_timer) g_kill_timer(NULL, g_timer);
        return;
    }
    if (SafeToStart()) {
        if (ClaimStart()) {
            if (g_timer != 0 && g_kill_timer) g_kill_timer(NULL, g_timer);
            StartThread(ST_MSGLOOP);
        }
        return;
    }
    if (ProcessUptimeMs() >= kGiveUpMs) {
        if (ClaimStart()) StartInline(ST_GIVEUP);
    }
}

static bool ArmTimer(unsigned long after_ms) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == NULL) user32 = LoadLibraryW(L"user32.dll");
    if (user32 == NULL) return false;
    g_set_timer = (UINT_PTR (WINAPI*)(HWND, UINT_PTR, UINT, TIMERPROC))
        (void*)GetProcAddress(user32, "SetTimer");
    g_kill_timer = (BOOL (WINAPI*)(HWND, UINT_PTR))
        (void*)GetProcAddress(user32, "KillTimer");
    if (g_set_timer == NULL) return false;
    g_timer = g_set_timer(NULL, 0, (UINT)after_ms, OnTimer);
    return g_timer != 0;
}

static void ArmDeferredStart(void) {
    if (SafeToStart()) {
        if (ClaimStart()) StartThread(ST_ATTACH);
        return;
    }
    InterlockedExchange(&g_armed, 1);
    if (!ArmTimer(kNoProbeSafeMs)) {
        if (ClaimStart()) StartThread(ST_NOWAKEUP);
    }
}

static const char* kPluginNames[] = {
    "hoi4_mod_plugin.dll",
    "mod_plugin.dll",
    "plugin.dll",
    NULL
};

static bool FileExistsA(const char* p) {
    DWORD a = GetFileAttributesA(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool TryLoadPlugin(const char* dir, const char* where) {
    char dllPath[MAX_PATH];
    int i;
    for (i = 0; kPluginNames[i] != NULL; ++i) {
        HMODULE m;
        _snprintf_s(dllPath, sizeof(dllPath), _TRUNCATE, "%s\\%s", dir, kPluginNames[i]);
        if (!FileExistsA(dllPath)) continue;
        PLog("[carrier] %s found plugin %s", where, kPluginNames[i]);
        m = LoadLibraryA(dllPath);
        if (m != NULL) {
            PLog("[case2] plugin loaded: %s", dllPath);
            PLog("         base=%p   name=%s", (void*)m, kPluginNames[i]);
            return true;
        }
        PLog("[carrier] load failed: %s  err=%lu", dllPath, GetLastError());
    }
    return false;
}

static void ScanAndLoad(void) {
    char dir[MAX_PATH];
    char* p;
    int loaded = 0;

    if (GetModuleFileNameA(NULL, dir, MAX_PATH) == 0) {
        PLog("[carrier] no main module path, err=%lu", GetLastError());
        return;
    }
    p = strrchr(dir, '\\');
    if (p == NULL) {
        PLog("[carrier] bad main module path: %s", dir);
        return;
    }
    *p = '\0';

    PLog("[carrier] game root = %s", dir);
    if (TryLoadPlugin(dir, "gameroot")) ++loaded;
    PLog("[carrier] done: %d plugin(s) loaded", loaded);
}

static DWORD WINAPI Worker(void* param) {
    StartHow how = (StartHow)(uintptr_t)param;
    char exePath[MAX_PATH];
    const char* exeName;
    unsigned long uptime;
    HANDLE mutex;
    bool holding = false;

    PLog("==================================================");
    PLog("[case1] game-root " CARRIER_LIBRARY ".dll loaded by game");
    PLog("         pid=%lu  self=%p", GetCurrentProcessId(), (void*)g_self);
    GetModuleFileNameA(NULL, exePath, MAX_PATH);
    exeName = strrchr(exePath, '\\');
    exeName = exeName ? exeName + 1 : exePath;
    PLog("         main=%p (%s)", (void*)GetModuleHandleA(NULL), exeName);
    {

        char selfPath[MAX_PATH];
        GetModuleFileNameA(g_self, selfPath, MAX_PATH);
        PLog("         carrier path = %s", selfPath);
    }
    PLog("==================================================");

    if (g_crt_rva != 0) {
        PLog("crt   : per-thread data flag at %s+0x%lx, %s", exeName, g_crt_rva,
             CrtReady() ? "ready" : "never became ready");
    } else {
        PLog("crt   : no per-thread data flag found in %s; time only", exeName);
    }
    switch (how) {
    case ST_ATTACH:        PLog("start : the game's CRT was already up at attach"); break;
    case ST_THREAD_ATTACH: PLog("start : a thread attached after the CRT was up (%lu ms)", g_start_ms); break;
    case ST_MSGLOOP:       PLog("start : the message loop started (%lu ms)", g_start_ms); break;
    case ST_GIVEUP:        PLog("start : the CRT stayed unready for %lu ms; loading inline", g_start_ms); break;
    case ST_NOWAKEUP:      PLog("start : no user32 for a deferred start; thread started at attach"); break;
    default:               PLog("start : fallback"); break;
    }

    if (_stricmp(exeName, "hoi4.exe") != 0) {
        PLog("host is not hoi4.exe; nothing to do");
        return 0;
    }

    if (g_coexist_external_perf) {
        PLog("[carrier] external perf plugin detected (%s); yielded early worker/render patches", g_coexist_name);
    }
    if (g_rt_enabled) {
        PLog("[carrier] early render_thread=1 applied at %s+0x%lx", exeName, g_rt_rva);
    }
    if (g_workers_override > 0) {
        PLog("[carrier] early perf_workers=%d applied", g_workers_override);
    }
    uptime = ProcessUptimeMs();
    if (uptime < kDelayMs) {
        PLog("waiting %lu ms before loading (the process is %lu ms old)", kDelayMs - uptime, uptime);
        Sleep(kDelayMs - uptime);
    }

    {
        char mutexName[64];
        _snprintf_s(mutexName, sizeof(mutexName), _TRUNCATE,
                    "Local\\hoi4_mod_loader_%lu", GetCurrentProcessId());
        mutex = CreateMutexA(NULL, FALSE, mutexName);
    }
    if (mutex != NULL) {
        DWORD wait = WaitForSingleObject(mutex, 60000);
        holding = (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED);
        if (!holding) {
            PLog("[carrier] another carrier holds lock; skipping duplicate load");
            CloseHandle(mutex);
            return 0;
        }
    }

    ScanAndLoad();

    if (mutex != NULL) {
        if (holding) ReleaseMutex(mutex);
        CloseHandle(mutex);
    }
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = instance;
        g_attach_tick = GetTickCount64();
#ifdef CARRIER_EARLY_THREAD

        CrtProbeLocate(GetModuleHandleW(NULL));
        {
            HANDLE t = CreateThread(NULL, 0, Worker, (void*)(uintptr_t)ST_ATTACH, 0, NULL);
            if (t != NULL) CloseHandle(t);
        }
        return TRUE;
    }
#else

        CrtProbeLocate(GetModuleHandleW(NULL));
        EarlyPerfBootstrap(GetModuleHandleW(NULL));
        ArmDeferredStart();
    } else if (reason == DLL_THREAD_ATTACH) {

        if (g_armed != 0 && g_started == 0 && SafeToStart() && ClaimStart()) {
            StartThread(ST_THREAD_ATTACH);
        }
    }
#endif
    return TRUE;
}
