#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <tlhelp32.h>
#include <intrin.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <unordered_map>
#include <vector>

#include "perf_optimizer.h"
#include "perf_allocator.h"
#include "perf_async_log.h"

extern "C" {
#include "../SDK_RVA/common/plugin_log.h"
#include "../SDK_RVA/common/native_memory.h"
#include "../SDK_RVA/hook/inline_hook.h"
#include "../adapter/native_adapter.h"
}

namespace {

enum PerfTopologyKind {
    PERF_TOPO_UNKNOWN = 0,
    PERF_TOPO_HOMOGENEOUS = 1,
    PERF_TOPO_MULTI_CCD = 2,
    PERF_TOPO_X3D_ASYMMETRIC = 3,
    PERF_TOPO_HYBRID_PE = 4,
    PERF_TOPO_MULTI_GROUP = 5
};

enum PerfAffinityPolicy {
    PERF_AFF_AUTO = 0,
    PERF_AFF_ALL = 1,
    PERF_AFF_CCD0 = 2,
    PERF_AFF_CCD1 = 3,
    PERF_AFF_VCACHE = 4,
    PERF_AFF_PCORES = 5
};

struct CoreDesc {
    KAFFINITY mask;
    BYTE efficiencyClass;
};

struct L3DomainDesc {
    KAFFINITY mask;
    DWORD cacheSizeBytes;
    int physicalCores;
    int logicalCores;
    int lowestBit;
};

struct TopologyInfo {
    char brand[64];
    WORD groupCount;
    int physicalCores;
    int logicalCores;
    BYTE minEfficiency;
    BYTE maxEfficiency;
    KAFFINITY origProcessMask;
    KAFFINITY systemMask;
    KAFFINITY pCoreMask;
    int pCorePhysicalCount;
    int vcacheDomainIndex;
    PerfTopologyKind kind;
    std::vector<L3DomainDesc> l3Domains;
};

struct MetricSlot {
    volatile LONG64 count;
    volatile LONG64 totalUs;
    volatile LONG64 maxUs;
    volatile LONG lastThreadId;
};

typedef void (__fastcall* GameStateTickFn)(void* self);
typedef void (__fastcall* FrameCapSleepFn)(void* msPtr);
typedef void (__fastcall* WakeNWorkersFn)(void* pool, int count);
typedef int (__fastcall* SparseGetIdFn)(void* obj);
typedef void* (__fastcall* GenericSubFn)(void* a1, void* a2, void* a3, void* a4);
typedef UINT (WINAPI* TimePeriodFn)(UINT uPeriod);
typedef HRESULT (STDMETHODCALLTYPE* DxgiPresentFn)(IDXGISwapChain* self, UINT syncInterval, UINT flags);
typedef HRESULT (STDMETHODCALLTYPE* DxgiPresent1Fn)(IDXGISwapChain1* self, UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* params);
typedef HRESULT (WINAPI* D3D11CreateDevScFn)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);

TopologyInfo g_topo = {};
bool g_initialized = false;
int g_affinityPolicy = PERF_AFF_AUTO;
KAFFINITY g_activeAffinityMask = 0;
char g_activeAffinityLabel[32] = "all";
bool g_timerActive = false;
bool g_priorityAboveNormal = false;
HMODULE g_winmm = NULL;
TimePeriodFn g_timeBeginPeriod = NULL;
TimePeriodFn g_timeEndPeriod = NULL;

LARGE_INTEGER g_qpcFreq = {};
volatile LONG64 g_wallStartQpc = 0;
volatile LONG g_inFrameFlag = 0;
volatile LONG64 g_inFrameSimUs = 0;

MetricSlot g_hourly = {};
MetricSlot g_daily = {};
MetricSlot g_weekly = {};
MetricSlot g_monthly = {};
MetricSlot g_frame = {};
MetricSlot g_subCountryHr = {};
MetricSlot g_subAiUpd = {};
MetricSlot g_subUiTick = {};
MetricSlot g_subAlertMgr = {};
MetricSlot g_renderSlot = {};

GameStateTickFn g_origHourly = NULL;
GameStateTickFn g_origDaily = NULL;
GameStateTickFn g_origWeekly = NULL;
GameStateTickFn g_origMonthly = NULL;
GenericSubFn g_origSubCountryHr = NULL;
GenericSubFn g_origSubAiUpd = NULL;
GenericSubFn g_origSubUiTick = NULL;
GenericSubFn g_origSubAlertMgr = NULL;
GameStateTickFn g_origIdlerRender = NULL;
GameStateTickFn g_origWorkerSleep = NULL;
WakeNWorkersFn g_origWakeNWorkers = NULL;
GameStateTickFn g_workerWakeOneFn = NULL;
FrameCapSleepFn g_origFrameCapSleep = NULL;
void* g_frameCapSleepRetAddr = NULL;
DxgiPresentFn g_origDxgiPresent = NULL;
DxgiPresent1Fn g_origDxgiPresent1 = NULL;
GameStateTickFn g_origSparseSetClear = NULL;
SparseGetIdFn g_sparseGetIdFn = NULL;

DWORD g_rvaHourly = 0;
DWORD g_rvaDaily = 0;
DWORD g_rvaWeekly = 0;
DWORD g_rvaMonthly = 0;
DWORD g_rvaSubCountryHr = 0;
DWORD g_rvaSubAiUpd = 0;
DWORD g_rvaSubUiTick = 0;
DWORD g_rvaSubAlertMgr = 0;
DWORD g_rvaIdlerRender = 0;
DWORD g_rvaWorkerSleep = 0;
DWORD g_rvaWakeNWorkers = 0;
DWORD g_rvaRenderThreadFlag = 0;
DWORD g_rvaFrameCapSleep = 0;
DWORD g_rvaSparseSetClear = 0;
DWORD g_rvaSpinWaitStart = 0;
DWORD g_rvaSpinWaitEnd = 0;

bool g_wantAllocOnReady = true;
bool g_coexistExternal = false;
char g_coexistName[64] = "none";
volatile LONG g_allocActivatedOnSim = 0;
volatile LONG g_renderPaceFps = 0;
volatile LONG g_workerSpinUs = 0;
volatile LONG g_speed5UncapEnabled = 0;
volatile LONG g_speed5VsyncEnabled = 0;
volatile LONG g_sparseFixEnabled = 0;
volatile LONG g_dxgiHookDone = 0;
volatile LONG g_dxgiHookInstalled = 0;
volatile LONG g_mainUnpinEnabled = 0;
volatile LONG g_mainUnpinApplied = 0;
KAFFINITY g_mainOrigThreadMask = 0;
KAFFINITY g_mainActiveThreadMask = 0;
volatile LONG64 g_workerSpinHits = 0;
volatile LONG64 g_workerSpinMisses = 0;
volatile LONG64 g_uncappedFrames = 0;
volatile LONG64 g_vsyncBypassed = 0;
volatile LONG64 g_sparseO1Hits = 0;
volatile LONG g_hourlyThisFrame = 0;
volatile LONG g_inSimTick = 0;
volatile LONG g_consecutiveSimFrames = 0;
volatile LONG g_consecutiveSkipped = 0;
volatile LONG64 g_lastRenderQpc = 0;
volatile LONG64 g_skippedRenders = 0;

int CountBits(KAFFINITY mask) {
    int count = 0;
    while (mask != 0) {
        mask &= (mask - 1);
        ++count;
    }
    return count;
}

int LowestBitIndex(KAFFINITY mask) {
    int idx = 0;
    if (mask == 0) return 64;
    while ((mask & (KAFFINITY)1) == 0) {
        mask >>= 1;
        ++idx;
    }
    return idx;
}

unsigned long long QpcDeltaUs(LONGLONG delta) {
    if (delta <= 0 || g_qpcFreq.QuadPart <= 0) return 0;
    LONGLONG sec = delta / g_qpcFreq.QuadPart;
    LONGLONG rem = delta % g_qpcFreq.QuadPart;
    return (unsigned long long)sec * 1000000ULL +
           (unsigned long long)((rem * 1000000LL) / g_qpcFreq.QuadPart);
}

void RecordMetric(MetricSlot* slot, unsigned long long us, bool trackInFrame) {
    LONG64 v = (LONG64)us;
    InterlockedIncrement64(&slot->count);
    InterlockedAdd64(&slot->totalUs, v);
    InterlockedExchange(&slot->lastThreadId, (LONG)GetCurrentThreadId());
    for (;;) {
        LONG64 cur = InterlockedCompareExchange64(&slot->maxUs, 0, 0);
        if (v <= cur) break;
        if (InterlockedCompareExchange64(&slot->maxUs, v, cur) == cur) break;
    }
    if (trackInFrame && InterlockedCompareExchange(&g_inFrameFlag, 0, 0) > 0) {
        InterlockedAdd64(&g_inFrameSimUs, v);
    }
}

void __fastcall Hook_HourlyUpdate(void* self) {
    LARGE_INTEGER t0, t1;
    if (g_wantAllocOnReady &&
        InterlockedCompareExchange(&g_allocActivatedOnSim, 1, 0) == 0 &&
        PerfAlloc_IsInstalled() && !PerfAlloc_IsEnabled()) {
        PerfAlloc_SetEnabled(1);
        Plugin_Log("[perf] first simulation tick -> activated O(1) lock-free slab allocator");
    }
    InterlockedIncrement(&g_hourlyThisFrame);
    InterlockedIncrement(&g_inSimTick);
    QueryPerformanceCounter(&t0);
    g_origHourly(self);
    QueryPerformanceCounter(&t1);
    InterlockedDecrement(&g_inSimTick);
    RecordMetric(&g_hourly, QpcDeltaUs(t1.QuadPart - t0.QuadPart), true);
}

void __fastcall Hook_DailyUpdate(void* self) {
    LARGE_INTEGER t0, t1;
    InterlockedIncrement(&g_inSimTick);
    QueryPerformanceCounter(&t0);
    g_origDaily(self);
    QueryPerformanceCounter(&t1);
    InterlockedDecrement(&g_inSimTick);
    RecordMetric(&g_daily, QpcDeltaUs(t1.QuadPart - t0.QuadPart), true);
}

void __fastcall Hook_WeeklyUpdate(void* self) {
    LARGE_INTEGER t0, t1;
    InterlockedIncrement(&g_inSimTick);
    QueryPerformanceCounter(&t0);
    g_origWeekly(self);
    QueryPerformanceCounter(&t1);
    InterlockedDecrement(&g_inSimTick);
    RecordMetric(&g_weekly, QpcDeltaUs(t1.QuadPart - t0.QuadPart), true);
}

void __fastcall Hook_MonthlyUpdate(void* self) {
    LARGE_INTEGER t0, t1;
    InterlockedIncrement(&g_inSimTick);
    QueryPerformanceCounter(&t0);
    g_origMonthly(self);
    QueryPerformanceCounter(&t1);
    InterlockedDecrement(&g_inSimTick);
    RecordMetric(&g_monthly, QpcDeltaUs(t1.QuadPart - t0.QuadPart), true);
}

void* __fastcall Hook_SubCountryHr(void* a1, void* a2, void* a3, void* a4) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    void* r = g_origSubCountryHr(a1, a2, a3, a4);
    QueryPerformanceCounter(&t1);
    RecordMetric(&g_subCountryHr, QpcDeltaUs(t1.QuadPart - t0.QuadPart), false);
    return r;
}

void* __fastcall Hook_SubAiUpd(void* a1, void* a2, void* a3, void* a4) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    void* r = g_origSubAiUpd(a1, a2, a3, a4);
    QueryPerformanceCounter(&t1);
    RecordMetric(&g_subAiUpd, QpcDeltaUs(t1.QuadPart - t0.QuadPart), false);
    return r;
}

void* __fastcall Hook_SubUiTick(void* a1, void* a2, void* a3, void* a4) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    void* r = g_origSubUiTick(a1, a2, a3, a4);
    QueryPerformanceCounter(&t1);
    RecordMetric(&g_subUiTick, QpcDeltaUs(t1.QuadPart - t0.QuadPart), false);
    return r;
}

void* __fastcall Hook_SubAlertMgr(void* a1, void* a2, void* a3, void* a4) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    void* r = g_origSubAlertMgr(a1, a2, a3, a4);
    QueryPerformanceCounter(&t1);
    RecordMetric(&g_subAlertMgr, QpcDeltaUs(t1.QuadPart - t0.QuadPart), false);
    return r;
}

POINT g_lastCursorPt = {0, 0};
ULONGLONG g_lastInputTickMs = 0;

bool HasActiveUserInput(void) {
    ULONGLONG now = GetTickCount64();
    bool active = false;
    POINT pt;
    if (GetCursorPos(&pt)) {
        if (pt.x != g_lastCursorPt.x || pt.y != g_lastCursorPt.y) {
            g_lastCursorPt = pt;
            active = true;
        }
    }
    if (!active) {
        static const int kKeys[] = {
            VK_LBUTTON, VK_RBUTTON, VK_MBUTTON,
            VK_SPACE, VK_ESCAPE,
            'W', 'A', 'S', 'D',
            VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT
        };
        for (size_t i = 0; i < sizeof(kKeys) / sizeof(kKeys[0]); ++i) {
            if ((GetAsyncKeyState(kKeys[i]) & 0x8000) != 0) {
                active = true;
                break;
            }
        }
    }
    if (active) {
        g_lastInputTickMs = now;
        return true;
    }
    return (g_lastInputTickMs != 0 && now - g_lastInputTickMs < 400ULL);
}

void __fastcall Hook_WorkerSleep(void* workerSlot) {
    LONG spinUs = InterlockedCompareExchange(&g_workerSpinUs, 0, 0);
    if (spinUs > 0 && workerSlot != NULL &&
        (InterlockedCompareExchange(&g_inSimTick, 0, 0) > 0 ||
         InterlockedCompareExchange(&g_consecutiveSimFrames, 0, 0) >= 2)) {
        volatile unsigned char* statePtr = (volatile unsigned char*)workerSlot + 0x98;
        if (*statePtr != 2) {
            LARGE_INTEGER t0, t1;
            QueryPerformanceCounter(&t0);
            LONGLONG limitTicks = (g_qpcFreq.QuadPart * (LONGLONG)spinUs) / 1000000LL;
            bool woke = false;
            for (;;) {
                for (int k = 0; k < 16; ++k) {
                    if (*statePtr == 2) {
                        woke = true;
                        break;
                    }
                    _mm_pause();
                }
                if (woke) break;
                QueryPerformanceCounter(&t1);
                if (t1.QuadPart - t0.QuadPart >= limitTicks) break;
            }
            if (woke) {
                InterlockedIncrement64(&g_workerSpinHits);
            } else {
                InterlockedIncrement64(&g_workerSpinMisses);
            }
        }
    }
    g_origWorkerSleep(workerSlot);
}

void __fastcall Hook_WakeNWorkers(void* pool, int count) {
    if (pool == NULL || count <= 0 || g_workerWakeOneFn == NULL) return;
    if (InterlockedCompareExchange(&g_workerSpinUs, 0, 0) <= 0) {
        g_origWakeNWorkers(pool, count);
        return;
    }
    unsigned char* arr = *(unsigned char**)pool;
    int total = *(int*)((unsigned char*)pool + 0x18);
    if (arr == NULL || total <= 0) return;
    int want = count > total ? total : count;
    int woke = 0;
    for (int i = 0; i < total && woke < want; ++i) {
        unsigned char* w = arr + (size_t)i * 0xA0u;
        if (*(volatile unsigned char*)(w + 0x98) == 1) {
            g_workerWakeOneFn(w);
            ++woke;
        }
    }
    for (int i = 0; i < total && woke < want; ++i) {
        unsigned char* w = arr + (size_t)i * 0xA0u;
        if (*(volatile unsigned char*)(w + 0x98) == 0) {
            g_workerWakeOneFn(w);
            ++woke;
        }
    }
}

void __fastcall Hook_SparseSetClear(void* selfPtr) {
    if (InterlockedCompareExchange(&g_sparseFixEnabled, 0, 0) == 0 || selfPtr == NULL || g_sparseGetIdFn == NULL) {
        g_origSparseSetClear(selfPtr);
        return;
    }
    unsigned char* self = (unsigned char*)selfPtr;
    int count = *(int*)(self + 0x2C);
    if (count > 0) {
        int myId = (*(int*)self != 0) ? g_sparseGetIdFn(self) : 0;
        unsigned char** items = *(unsigned char***)(self + 0x20);
        LONG64 o1 = 0;
        for (int i = 0; i < count; ++i) {
            unsigned char* rdi = items[i];
            if (myId < 0 || myId >= *(int*)(rdi + 0xEC)) continue;
            int* idxMap = *(int**)(rdi + 0xE0);
            int pos = idxMap[myId];
            if (pos == -1) continue;
            idxMap[myId] = -1;

            unsigned char** vec = *(unsigned char***)(rdi + 0xC8);
            int sz = *(int*)(rdi + 0xD4);
            if (pos >= 0 && pos < sz && vec[pos] == self) {
                --sz;
                vec[pos] = vec[sz];
                *(int*)(rdi + 0xD4) = sz;
                if (pos < sz) {
                    unsigned char* moved = vec[pos];
                    int movedId = (*(int*)moved != 0) ? g_sparseGetIdFn(moved) : 0;
                    idxMap[movedId] = pos;
                }
                ++o1;
            } else {
                int outSz = sz;
                int j = 0;
                while (j < outSz) {
                    if (vec[j] == self) {
                        --outSz;
                        vec[j] = vec[outSz];
                    } else {
                        ++j;
                    }
                }
                if (outSz < sz) {
                    *(int*)(rdi + 0xD4) = outSz;
                }
                if (pos >= 0 && pos < outSz) {
                    unsigned char* moved = vec[pos];
                    int movedId = (*(int*)moved != 0) ? g_sparseGetIdFn(moved) : 0;
                    idxMap[movedId] = pos;
                }
            }
        }
        if (o1 > 0) InterlockedAdd64(&g_sparseO1Hits, o1);
    }
    *(int*)(self + 0x2C) = 0;
    *(int*)(self + 0x14) = 0;
}

void __fastcall Hook_FrameCapSleep(void* msPtr) {
    if (_ReturnAddress() == g_frameCapSleepRetAddr &&
        InterlockedCompareExchange(&g_speed5UncapEnabled, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_consecutiveSimFrames, 0, 0) >= 2) {
        InterlockedIncrement64(&g_uncappedFrames);
        return;
    }
    g_origFrameCapSleep(msPtr);
}

HRESULT STDMETHODCALLTYPE Hook_DxgiPresent(IDXGISwapChain* self, UINT syncInterval, UINT flags) {
    if (syncInterval > 0 &&
        (flags & DXGI_PRESENT_TEST) == 0 &&
        InterlockedCompareExchange(&g_speed5VsyncEnabled, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_consecutiveSimFrames, 0, 0) >= 2) {
        InterlockedIncrement64(&g_vsyncBypassed);
        syncInterval = 0;
    }
    return g_origDxgiPresent(self, syncInterval, flags);
}

HRESULT STDMETHODCALLTYPE Hook_DxgiPresent1(IDXGISwapChain1* self, UINT syncInterval, UINT flags, const DXGI_PRESENT_PARAMETERS* params) {
    if (syncInterval > 0 &&
        (flags & DXGI_PRESENT_TEST) == 0 &&
        InterlockedCompareExchange(&g_speed5VsyncEnabled, 0, 0) != 0 &&
        InterlockedCompareExchange(&g_consecutiveSimFrames, 0, 0) >= 2) {
        InterlockedIncrement64(&g_vsyncBypassed);
        syncInterval = 0;
    }
    return g_origDxgiPresent1(self, syncInterval, flags, params);
}

void TryInstallDxgiVsyncHook(bool finalAttempt) {
    if (InterlockedCompareExchange(&g_dxgiHookDone, 0, 0) != 0) return;
    HMODULE hD3d11 = GetModuleHandleA("d3d11.dll");
    HMODULE hDxgi = GetModuleHandleA("dxgi.dll");
    if (hD3d11 == NULL || hDxgi == NULL) {
        if (finalAttempt) InterlockedExchange(&g_dxgiHookDone, 1);
        return;
    }
    if (InterlockedCompareExchange(&g_dxgiHookDone, 1, 0) != 0) return;

    D3D11CreateDevScFn createFn = (D3D11CreateDevScFn)(void*)GetProcAddress(hD3d11, "D3D11CreateDeviceAndSwapChain");
    if (createFn == NULL || !InlineHook_Init()) return;

    HWND dummyHwnd = CreateWindowExA(0, "STATIC", "", WS_POPUP, 0, 0, 8, 8, NULL, NULL, NULL, NULL);
    if (dummyHwnd == NULL) return;

    DXGI_SWAP_CHAIN_DESC sd;
    memset(&sd, 0, sizeof(sd));
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 8;
    sd.BufferDesc.Height = 8;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = dummyHwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = NULL;
    ID3D11Device* dev = NULL;
    ID3D11DeviceContext* ctx = NULL;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = createFn(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        hr = createFn(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    }

    void* presentAddr = NULL;
    void* present1Addr = NULL;
    if (SUCCEEDED(hr) && sc != NULL) {
        void** vt = *(void***)sc;
        presentAddr = vt[8];
        static const GUID kIidSwapChain1 = {0x790A45F7u, 0x0D42u, 0x4876u, {0x98u, 0x3Au, 0x0Au, 0x55u, 0xCFu, 0xE6u, 0xF4u, 0xAAu}};
        IDXGISwapChain1* sc1 = NULL;
        if (SUCCEEDED(sc->QueryInterface(kIidSwapChain1, (void**)&sc1)) && sc1 != NULL) {
            void** vt1 = *(void***)sc1;
            present1Addr = vt1[22];
            sc1->Release();
        }
    }
    if (ctx != NULL) ctx->Release();
    if (dev != NULL) dev->Release();
    if (sc != NULL) sc->Release();
    DestroyWindow(dummyHwnd);

    int ok = 0;
    if (presentAddr != NULL && InlineHook_InstallInto(presentAddr, (void*)Hook_DxgiPresent, (void**)&g_origDxgiPresent)) {
        ok = 1;
    }
    if (present1Addr != NULL && present1Addr != presentAddr) {
        if (InlineHook_InstallInto(present1Addr, (void*)Hook_DxgiPresent1, (void**)&g_origDxgiPresent1)) {
            ok = 1;
        }
    }
    if (ok) {
        InterlockedExchange(&g_dxgiHookInstalled, 1);
        Plugin_Log("[perf] DXGI Speed-5 VSync bypass hook installed (present=%p present1=%p)", presentAddr, present1Addr);
    }
}

KAFFINITY ComputeAsymmetricRescueMask(void) {
    KAFFINITY base = g_activeAffinityMask ? g_activeAffinityMask : g_topo.origProcessMask;
    if (base == 0 || g_topo.kind == PERF_TOPO_MULTI_GROUP) return 0;
    if (g_topo.kind == PERF_TOPO_X3D_ASYMMETRIC &&
        g_topo.vcacheDomainIndex >= 0 &&
        (size_t)g_topo.vcacheDomainIndex < g_topo.l3Domains.size()) {
        KAFFINITY m = g_topo.l3Domains[(size_t)g_topo.vcacheDomainIndex].mask & base;
        if (CountBits(m) >= 4) return m;
    }
    if (g_topo.kind == PERF_TOPO_HYBRID_PE && g_topo.pCorePhysicalCount >= 4) {
        KAFFINITY m = g_topo.pCoreMask & base;
        if (CountBits(m) >= 4) return m;
    }
    return 0;
}

void ApplyMainThreadUnpinOnCurrentThread(bool enable) {
    if (enable) {
        KAFFINITY rescueMask = ComputeAsymmetricRescueMask();
        if (rescueMask == 0) return;
        DWORD_PTR prev = SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)rescueMask);
        if (prev == 0) return;
        if (g_mainOrigThreadMask == 0) g_mainOrigThreadMask = (KAFFINITY)prev;
        if (((KAFFINITY)prev & rescueMask) != 0) {
            SetThreadAffinityMask(GetCurrentThread(), prev);
            g_mainActiveThreadMask = (KAFFINITY)prev;
            return;
        }
        g_mainActiveThreadMask = rescueMask;
    } else if (g_mainOrigThreadMask != 0 && g_mainActiveThreadMask != g_mainOrigThreadMask) {
        if (SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)g_mainOrigThreadMask) != 0) {
            g_mainActiveThreadMask = g_mainOrigThreadMask;
        }
    }
}

void __fastcall Hook_IdlerRender(void* self) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    LONG paceFps = InterlockedCompareExchange(&g_renderPaceFps, 0, 0);
    if (paceFps > 0 &&
        InterlockedCompareExchange(&g_inSimTick, 0, 0) == 0 &&
        InterlockedCompareExchange(&g_consecutiveSimFrames, 0, 0) >= 3 &&
        InterlockedCompareExchange(&g_hourlyThisFrame, 0, 0) > 0 &&
        !NativeAdapter_IsMultiplayer() &&
        !HasActiveUserInput()) {
        LONG64 lastQpc = InterlockedCompareExchange64(&g_lastRenderQpc, 0, 0);
        unsigned long long sinceUs = QpcDeltaUs(t0.QuadPart - lastQpc);
        unsigned long long budgetUs = 1000000ULL / (unsigned long long)paceFps;
        LONG skipStreak = InterlockedCompareExchange(&g_consecutiveSkipped, 0, 0);
        if (lastQpc > 0 && sinceUs < budgetUs && skipStreak < 6) {
            InterlockedIncrement(&g_consecutiveSkipped);
            InterlockedIncrement64(&g_skippedRenders);
            return;
        }
    }
    InterlockedExchange(&g_consecutiveSkipped, 0);
    InterlockedExchange64(&g_lastRenderQpc, t0.QuadPart);
    g_origIdlerRender(self);
    QueryPerformanceCounter(&t1);
    RecordMetric(&g_renderSlot, QpcDeltaUs(t1.QuadPart - t0.QuadPart), false);
}

void ReadCpuBrand(char* out, size_t cap) {
    int regs[4] = {0, 0, 0, 0};
    char raw[49];
    memset(raw, 0, sizeof(raw));
    __cpuid(regs, (int)0x80000000);
    if ((unsigned int)regs[0] >= 0x80000004U) {
        __cpuid((int*)(raw + 0), (int)0x80000002);
        __cpuid((int*)(raw + 16), (int)0x80000003);
        __cpuid((int*)(raw + 32), (int)0x80000004);
    }
    const char* p = raw;
    while (*p == ' ') ++p;
    if (*p == '\0') {
        strcpy_s(out, cap, "Unknown x64 CPU");
        return;
    }
    strcpy_s(out, cap, p);
    size_t len = strlen(out);
    while (len > 0 && out[len - 1] == ' ') {
        out[--len] = '\0';
    }
}

bool QueryTopologyRelation(LOGICAL_PROCESSOR_RELATIONSHIP rel, std::vector<BYTE>& outBuf) {
    DWORD needed = 0;
    outBuf.clear();
    if (GetLogicalProcessorInformationEx(rel, NULL, &needed)) {
        return false;
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0) {
        return false;
    }
    outBuf.resize(needed);
    if (!GetLogicalProcessorInformationEx(rel, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)outBuf.data(), &needed)) {
        outBuf.clear();
        return false;
    }
    outBuf.resize(needed);
    return true;
}

const char* TopologyKindName(PerfTopologyKind kind) {
    switch (kind) {
    case PERF_TOPO_HOMOGENEOUS: return "homogeneous-single-domain";
    case PERF_TOPO_MULTI_CCD: return "multi-ccd-symmetric";
    case PERF_TOPO_X3D_ASYMMETRIC: return "multi-ccd-asymmetric-l3";
    case PERF_TOPO_HYBRID_PE: return "hybrid-p-e-cores";
    case PERF_TOPO_MULTI_GROUP: return "multi-processor-group";
    default: return "unknown";
    }
}

void DetectTopology(void) {
    std::vector<BYTE> buf;
    std::vector<CoreDesc> cores;
    DWORD_PTR procMask = 0;
    DWORD_PTR sysMask = 0;

    memset(g_topo.brand, 0, sizeof(g_topo.brand));
    ReadCpuBrand(g_topo.brand, sizeof(g_topo.brand));
    g_topo.groupCount = 1;
    g_topo.physicalCores = 0;
    g_topo.logicalCores = 0;
    g_topo.minEfficiency = 255;
    g_topo.maxEfficiency = 0;
    g_topo.pCoreMask = 0;
    g_topo.pCorePhysicalCount = 0;
    g_topo.vcacheDomainIndex = -1;
    g_topo.kind = PERF_TOPO_UNKNOWN;
    g_topo.l3Domains.clear();

    if (GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask)) {
        g_topo.origProcessMask = (KAFFINITY)procMask;
        g_topo.systemMask = (KAFFINITY)sysMask;
    }

    if (QueryTopologyRelation(RelationGroup, buf)) {
        size_t off = 0;
        while (off + 8 <= buf.size()) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX* info =
                (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf.data() + off);
            if (info->Size < 8 || off + info->Size > buf.size()) break;
            if (info->Relationship == RelationGroup && info->Group.ActiveGroupCount > 0) {
                g_topo.groupCount = info->Group.ActiveGroupCount;
            }
            off += info->Size;
        }
    }

    if (QueryTopologyRelation(RelationProcessorCore, buf)) {
        size_t off = 0;
        while (off + 8 <= buf.size()) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX* info =
                (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf.data() + off);
            if (info->Size < 8 || off + info->Size > buf.size()) break;
            if (info->Relationship == RelationProcessorCore && info->Processor.GroupCount >= 1) {
                ++g_topo.physicalCores;
                for (WORD g = 0; g < info->Processor.GroupCount; ++g) {
                    g_topo.logicalCores += CountBits(info->Processor.GroupMask[g].Mask);
                }
                if (info->Processor.GroupCount == 1 && info->Processor.GroupMask[0].Group == 0) {
                    CoreDesc cd;
                    cd.mask = info->Processor.GroupMask[0].Mask;
                    cd.efficiencyClass = info->Processor.EfficiencyClass;
                    cores.push_back(cd);
                    if (cd.efficiencyClass < g_topo.minEfficiency) g_topo.minEfficiency = cd.efficiencyClass;
                    if (cd.efficiencyClass > g_topo.maxEfficiency) g_topo.maxEfficiency = cd.efficiencyClass;
                }
            }
            off += info->Size;
        }
    }

    if (g_topo.minEfficiency <= g_topo.maxEfficiency && !cores.empty()) {
        for (size_t i = 0; i < cores.size(); ++i) {
            if (cores[i].efficiencyClass == g_topo.maxEfficiency) {
                g_topo.pCoreMask |= cores[i].mask;
                ++g_topo.pCorePhysicalCount;
            }
        }
    }

    if (QueryTopologyRelation(RelationCache, buf)) {
        size_t off = 0;
        while (off + 8 <= buf.size()) {
            const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX* info =
                (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*)(buf.data() + off);
            if (info->Size < 8 || off + info->Size > buf.size()) break;
            if (info->Relationship == RelationCache &&
                info->Cache.Level == 3 &&
                (info->Cache.Type == CacheUnified || info->Cache.Type == CacheData) &&
                info->Cache.GroupMask.Group == 0 &&
                info->Cache.GroupMask.Mask != 0) {
                KAFFINITY m = info->Cache.GroupMask.Mask;
                bool dup = false;
                for (size_t k = 0; k < g_topo.l3Domains.size(); ++k) {
                    if (g_topo.l3Domains[k].mask == m) {
                        if (info->Cache.CacheSize > g_topo.l3Domains[k].cacheSizeBytes) {
                            g_topo.l3Domains[k].cacheSizeBytes = info->Cache.CacheSize;
                        }
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    L3DomainDesc d;
                    d.mask = m;
                    d.cacheSizeBytes = info->Cache.CacheSize;
                    d.logicalCores = CountBits(m);
                    d.physicalCores = 0;
                    d.lowestBit = LowestBitIndex(m);
                    for (size_t c = 0; c < cores.size(); ++c) {
                        if ((cores[c].mask & m) != 0) ++d.physicalCores;
                    }
                    g_topo.l3Domains.push_back(d);
                }
            }
            off += info->Size;
        }
    }

    std::sort(g_topo.l3Domains.begin(), g_topo.l3Domains.end(),
              [](const L3DomainDesc& a, const L3DomainDesc& b) {
                  return a.lowestBit < b.lowestBit;
              });

    if (g_topo.groupCount > 1) {
        g_topo.kind = PERF_TOPO_MULTI_GROUP;
        return;
    }

    if (g_topo.l3Domains.size() >= 2) {
        DWORD minL3 = g_topo.l3Domains[0].cacheSizeBytes;
        DWORD maxL3 = g_topo.l3Domains[0].cacheSizeBytes;
        int bestIdx = 0;
        for (size_t i = 1; i < g_topo.l3Domains.size(); ++i) {
            if (g_topo.l3Domains[i].cacheSizeBytes < minL3) minL3 = g_topo.l3Domains[i].cacheSizeBytes;
            if (g_topo.l3Domains[i].cacheSizeBytes > maxL3) {
                maxL3 = g_topo.l3Domains[i].cacheSizeBytes;
                bestIdx = (int)i;
            }
        }
        g_topo.vcacheDomainIndex = bestIdx;
        if (maxL3 > minL3) {
            g_topo.kind = PERF_TOPO_X3D_ASYMMETRIC;
        } else {
            g_topo.kind = PERF_TOPO_MULTI_CCD;
        }
        return;
    }

    if (g_topo.maxEfficiency > g_topo.minEfficiency && g_topo.pCorePhysicalCount >= 4) {
        g_topo.kind = PERF_TOPO_HYBRID_PE;
        return;
    }

    g_topo.kind = PERF_TOPO_HOMOGENEOUS;
}

int ResolveAffinityMask(int policy, KAFFINITY* outMask, const char** outLabel) {
    KAFFINITY base = g_topo.origProcessMask;
    if (base == 0) return 0;

    if (policy == PERF_AFF_ALL || g_topo.kind == PERF_TOPO_MULTI_GROUP) {
        *outMask = base;
        *outLabel = "all";
        return 1;
    }

    if (policy == PERF_AFF_AUTO) {
        if (g_topo.kind == PERF_TOPO_X3D_ASYMMETRIC &&
            g_topo.vcacheDomainIndex >= 0 &&
            (size_t)g_topo.vcacheDomainIndex < g_topo.l3Domains.size()) {
            const L3DomainDesc& dom = g_topo.l3Domains[(size_t)g_topo.vcacheDomainIndex];
            KAFFINITY m = dom.mask & base;
            if (dom.physicalCores >= 4 && CountBits(m) >= 4) {
                *outMask = m;
                *outLabel = "auto:vcache-ccd";
                return 1;
            }
        }
        if (g_topo.kind == PERF_TOPO_MULTI_CCD && !g_topo.l3Domains.empty()) {
            const L3DomainDesc& dom = g_topo.l3Domains[0];
            KAFFINITY m = dom.mask & base;
            if (dom.physicalCores >= 4 && CountBits(m) >= 4) {
                *outMask = m;
                *outLabel = "auto:ccd0";
                return 1;
            }
        }
        if (g_topo.kind == PERF_TOPO_HYBRID_PE && g_topo.pCorePhysicalCount >= 4) {
            KAFFINITY m = g_topo.pCoreMask & base;
            if (CountBits(m) >= 4) {
                *outMask = m;
                *outLabel = "auto:pcores";
                return 1;
            }
        }
        *outMask = base;
        *outLabel = "auto:passthrough";
        return 1;
    }

    if (policy == PERF_AFF_CCD0) {
        if (g_topo.l3Domains.empty()) return 0;
        KAFFINITY m = g_topo.l3Domains[0].mask & base;
        if (CountBits(m) < 2) return 0;
        *outMask = m;
        *outLabel = "ccd0";
        return 1;
    }

    if (policy == PERF_AFF_CCD1) {
        if (g_topo.l3Domains.size() < 2) return 0;
        KAFFINITY m = g_topo.l3Domains[1].mask & base;
        if (CountBits(m) < 2) return 0;
        *outMask = m;
        *outLabel = "ccd1";
        return 1;
    }

    if (policy == PERF_AFF_VCACHE) {
        if (g_topo.vcacheDomainIndex < 0 || (size_t)g_topo.vcacheDomainIndex >= g_topo.l3Domains.size()) return 0;
        KAFFINITY m = g_topo.l3Domains[(size_t)g_topo.vcacheDomainIndex].mask & base;
        if (CountBits(m) < 2) return 0;
        *outMask = m;
        *outLabel = "vcache";
        return 1;
    }

    if (policy == PERF_AFF_PCORES) {
        if (g_topo.maxEfficiency <= g_topo.minEfficiency) return 0;
        KAFFINITY m = g_topo.pCoreMask & base;
        if (CountBits(m) < 2) return 0;
        *outMask = m;
        *outLabel = "pcores";
        return 1;
    }

    return 0;
}

int ApplyAffinityPolicy(int policy) {
    KAFFINITY mask = 0;
    const char* label = "all";
    if (!ResolveAffinityMask(policy, &mask, &label)) return 0;
    if (mask == 0) return 0;
    if (!SetProcessAffinityMask(GetCurrentProcess(), (DWORD_PTR)mask)) {
        return 0;
    }
    g_affinityPolicy = policy;
    g_activeAffinityMask = mask;
    strcpy_s(g_activeAffinityLabel, sizeof(g_activeAffinityLabel), label);
    return 1;
}

void EnsureWinmmLoaded(void) {
    if (g_winmm != NULL) return;
    g_winmm = LoadLibraryW(L"winmm.dll");
    if (g_winmm != NULL) {
        g_timeBeginPeriod = (TimePeriodFn)(void*)GetProcAddress(g_winmm, "timeBeginPeriod");
        g_timeEndPeriod = (TimePeriodFn)(void*)GetProcAddress(g_winmm, "timeEndPeriod");
    }
}

int ApplyTimerState(bool enable) {
    EnsureWinmmLoaded();
    if (g_timeBeginPeriod == NULL || g_timeEndPeriod == NULL) return 0;
    if (enable && !g_timerActive) {
        if (g_timeBeginPeriod(1) == 0) {
            g_timerActive = true;
            return 1;
        }
        return 0;
    }
    if (!enable && g_timerActive) {
        g_timeEndPeriod(1);
        g_timerActive = false;
        return 1;
    }
    return 1;
}

int ApplyPriorityState(bool aboveNormal) {
    DWORD cls = aboveNormal ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS;
    if (!SetPriorityClass(GetCurrentProcess(), cls)) return 0;
    g_priorityAboveNormal = aboveNormal;
    return 1;
}

DWORD ResolveUnwindRoot(const BYTE* base, const RUNTIME_FUNCTION* rf) {
    const RUNTIME_FUNCTION* cur = rf;
    for (int depth = 0; depth < 8 && cur != NULL; ++depth) {
        DWORD unwindRva = cur->UnwindInfoAddress & ~1UL;
        const BYTE* ui = base + unwindRva;
        BYTE verFlags = ui[0];
        if ((verFlags & 0x20) == 0) {
            return cur->BeginAddress;
        }
        BYTE countOfCodes = ui[2];
        size_t alignedCodes = ((size_t)countOfCodes + 1) & ~((size_t)1);
        cur = (const RUNTIME_FUNCTION*)(ui + 4 + alignedCodes * 2);
    }
    return rf ? rf->BeginAddress : 0;
}

DWORD FindFunctionStartByPdata(const BYTE* base, const IMAGE_NT_HEADERS64* nt, DWORD rva) {
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (dir.VirtualAddress == 0 || dir.Size < sizeof(RUNTIME_FUNCTION)) return 0;
    const RUNTIME_FUNCTION* table = (const RUNTIME_FUNCTION*)(base + dir.VirtualAddress);
    size_t count = dir.Size / sizeof(RUNTIME_FUNCTION);
    size_t lo = 0;
    size_t hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (rva < table[mid].BeginAddress) {
            hi = mid;
        } else if (rva >= table[mid].EndAddress) {
            lo = mid + 1;
        } else {
            return ResolveUnwindRoot(base, &table[mid]);
        }
    }
    return 0;
}

void ResolveSpinWaitRange(const BYTE* base, const IMAGE_NT_HEADERS64* nt) {
    if (!base || !nt || g_rvaSpinWaitStart != 0) return;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const IMAGE_SECTION_HEADER* textSec = NULL;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".text", 5) == 0) {
            textSec = sec;
            break;
        }
    }
    if (!textSec) return;
    DWORD txStart = textSec->VirtualAddress;
    DWORD txSize = textSec->Misc.VirtualSize ? textSec->Misc.VirtualSize : textSec->SizeOfRawData;
    const BYTE* tx = base + txStart;
    for (DWORD p = 0; p + 12 < txSize; ++p) {
        if (tx[p] == 0x83 && tx[p + 1] == 0xFA && tx[p + 2] == 0x1E && tx[p + 3] == 0x73 &&
            tx[p + 5] == 0x81 && tx[p + 6] == 0xF9 && tx[p + 7] == 0x00 && tx[p + 8] == 0x02 &&
            tx[p + 9] == 0x00 && tx[p + 10] == 0x00) {
            const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
            if (dir.VirtualAddress == 0 || dir.Size < sizeof(RUNTIME_FUNCTION)) break;
            const RUNTIME_FUNCTION* table = (const RUNTIME_FUNCTION*)(base + dir.VirtualAddress);
            size_t count = dir.Size / sizeof(RUNTIME_FUNCTION);
            DWORD hit = txStart + p;
            size_t lo = 0, hi = count;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (hit < table[mid].BeginAddress) hi = mid;
                else if (hit >= table[mid].EndAddress) lo = mid + 1;
                else {
                    g_rvaSpinWaitStart = table[mid].BeginAddress;
                    g_rvaSpinWaitEnd = table[mid].EndAddress;
                    break;
                }
            }
            break;
        }
    }
}

DWORD FindUniqueFuncByRdataString(const BYTE* base, const IMAGE_NT_HEADERS64* nt, const char* needle) {
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    const IMAGE_SECTION_HEADER* textSec = NULL;
    const IMAGE_SECTION_HEADER* rdataSec = NULL;
    size_t needleLen = strlen(needle);

    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (memcmp(sec->Name, ".text", 5) == 0) textSec = sec;
        if (memcmp(sec->Name, ".rdata", 6) == 0) rdataSec = sec;
    }
    if (!textSec || !rdataSec) return 0;

    DWORD rdataStart = rdataSec->VirtualAddress;
    DWORD rdataSize = rdataSec->Misc.VirtualSize ? rdataSec->Misc.VirtualSize : rdataSec->SizeOfRawData;
    const BYTE* rdata = base + rdataStart;
    DWORD strRva = 0;
    for (DWORD i = 1; i + needleLen + 1 < rdataSize; ++i) {
        if (rdata[i - 1] == 0 && rdata[i] == (BYTE)needle[0] &&
            rdata[i + needleLen] == 0 &&
            memcmp(rdata + i, needle, needleLen) == 0) {
            strRva = rdataStart + i;
            break;
        }
    }
    if (strRva == 0) return 0;

    DWORD textStart = textSec->VirtualAddress;
    DWORD textSize = textSec->Misc.VirtualSize ? textSec->Misc.VirtualSize : textSec->SizeOfRawData;
    const BYTE* text = base + textStart;
    DWORD foundFunc = 0;
    int matchCount = 0;
    for (DWORD i = 0; i + 7 <= textSize; ++i) {
        BYTE b0 = text[i];
        if ((b0 == 0x48 || b0 == 0x4C) && text[i + 1] == 0x8D && (text[i + 2] & 0xC7) == 0x05) {
            int32_t disp = 0;
            memcpy(&disp, text + i + 3, 4);
            DWORD target = textStart + i + 7 + (DWORD)disp;
            if (target == strRva) {
                DWORD fn = FindFunctionStartByPdata(base, nt, textStart + i);
                if (fn != 0 && fn != foundFunc) {
                    foundFunc = fn;
                    ++matchCount;
                }
            }
        }
    }
    return (matchCount == 1) ? foundFunc : 0;
}

void InstallTickHooks(void) {
    HMODULE mod = GetModuleHandleA(NULL);
    if (!mod) return;
    const BYTE* base = (const BYTE*)mod;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64) return;

    g_rvaHourly = FindUniqueFuncByRdataString(base, nt, "gamestate.hourly");
    g_rvaDaily = FindUniqueFuncByRdataString(base, nt, "gamestate.daily");
    g_rvaWeekly = FindUniqueFuncByRdataString(base, nt, "gamestate.weekly");
    g_rvaMonthly = FindUniqueFuncByRdataString(base, nt, "gamestate.monthly");
    g_rvaSubCountryHr = FindUniqueFuncByRdataString(base, nt, "preHourlyUpdate");
    g_rvaSubAiUpd = FindUniqueFuncByRdataString(base, nt, "ai_update");
    g_rvaSubUiTick = FindUniqueFuncByRdataString(base, nt, "interface.tick");
    g_rvaSubAlertMgr = FindUniqueFuncByRdataString(base, nt, "alert_manager_update");

    if (!InlineHook_Init()) return;

    int installed = 0;
    if (g_rvaHourly != 0 && InlineHook_InstallInto((void*)(base + g_rvaHourly), (void*)Hook_HourlyUpdate, (void**)&g_origHourly)) {
        ++installed;
    } else {
        g_rvaHourly = 0;
    }
    if (g_rvaDaily != 0 && InlineHook_InstallInto((void*)(base + g_rvaDaily), (void*)Hook_DailyUpdate, (void**)&g_origDaily)) {
        ++installed;
    } else {
        g_rvaDaily = 0;
    }
    if (g_rvaWeekly != 0 && InlineHook_InstallInto((void*)(base + g_rvaWeekly), (void*)Hook_WeeklyUpdate, (void**)&g_origWeekly)) {
        ++installed;
    } else {
        g_rvaWeekly = 0;
    }
    if (g_rvaMonthly != 0 && InlineHook_InstallInto((void*)(base + g_rvaMonthly), (void*)Hook_MonthlyUpdate, (void**)&g_origMonthly)) {
        ++installed;
    } else {
        g_rvaMonthly = 0;
    }
    if (g_rvaSubCountryHr != 0 && !InlineHook_InstallInto((void*)(base + g_rvaSubCountryHr), (void*)Hook_SubCountryHr, (void**)&g_origSubCountryHr)) {
        g_rvaSubCountryHr = 0;
    }
    if (g_rvaSubAiUpd != 0 && !InlineHook_InstallInto((void*)(base + g_rvaSubAiUpd), (void*)Hook_SubAiUpd, (void**)&g_origSubAiUpd)) {
        g_rvaSubAiUpd = 0;
    }
    if (g_rvaSubUiTick != 0 && !InlineHook_InstallInto((void*)(base + g_rvaSubUiTick), (void*)Hook_SubUiTick, (void**)&g_origSubUiTick)) {
        g_rvaSubUiTick = 0;
    }
    if (g_rvaSubAlertMgr != 0 && !InlineHook_InstallInto((void*)(base + g_rvaSubAlertMgr), (void*)Hook_SubAlertMgr, (void**)&g_origSubAlertMgr)) {
        g_rvaSubAlertMgr = 0;
    }

    if (NativeAdapter_GroupReady(NG_WORLD_READ)) {
        DWORD vtRva = NativeAdapter_Symbol(NSY_WORLD_IDLER_VT);
        if (vtRva != 0) {
            uintptr_t fnPtr = *(const uintptr_t*)(base + vtRva + 28u * sizeof(void*));
            uintptr_t baseAddr = (uintptr_t)base;
            if (fnPtr > baseAddr && fnPtr < baseAddr + 0x10000000ULL) {
                const BYTE* code = (const BYTE*)fnPtr;
                if (code[0] == 0x48 && code[1] == 0x8B && code[2] == 0xC4) {
                    if (InlineHook_InstallInto((void*)fnPtr, (void*)Hook_IdlerRender, (void**)&g_origIdlerRender)) {
                        g_rvaIdlerRender = (DWORD)(fnPtr - baseAddr);
                    }
                }
            }
        }
    }

    {
        const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
        const IMAGE_SECTION_HEADER* textSec = NULL;
        const IMAGE_SECTION_HEADER* rdataSec = NULL;
        for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
            if (memcmp(sec->Name, ".text", 5) == 0) textSec = sec;
            if (memcmp(sec->Name, ".rdata", 6) == 0) rdataSec = sec;
        }
        if (textSec != NULL) {
            DWORD txStart = textSec->VirtualAddress;
            DWORD txSize = textSec->Misc.VirtualSize ? textSec->Misc.VirtualSize : textSec->SizeOfRawData;
            const BYTE* tx = base + txStart;
            static const BYTE kSleepSig[] = {0x80, 0xBB, 0x98, 0x00, 0x00, 0x00, 0x02, 0x74, 0x26};
            static const BYTE kSleepSet1[] = {0xC6, 0x83, 0x98, 0x00, 0x00, 0x00, 0x01};
            for (DWORD p = 0; p + 32 < txSize; ++p) {
                if (memcmp(tx + p, kSleepSig, sizeof(kSleepSig)) == 0 &&
                    memcmp(tx + p + 14, kSleepSet1, sizeof(kSleepSet1)) == 0) {
                    DWORD fn = FindFunctionStartByPdata(base, nt, txStart + p);
                    if (fn != 0 && InlineHook_InstallInto((void*)(base + fn), (void*)Hook_WorkerSleep, (void**)&g_origWorkerSleep)) {
                        g_rvaWorkerSleep = fn;
                    }
                    break;
                }
            }
            static const BYTE kWakeScan[] = {0x49, 0x8D, 0x81, 0x98, 0x00, 0x00, 0x00};
            for (DWORD p = 0; p + 100 < txSize; ++p) {
                if (memcmp(tx + p, kWakeScan, sizeof(kWakeScan)) == 0) {
                    DWORD fn = FindFunctionStartByPdata(base, nt, txStart + p);
                    if (fn != 0 && fn + 0x20 < txStart + txSize && base[fn + 0x16] == 0x3B && base[fn + 0x17] == 0xD0) {
                        for (DWORD k = 0x30; k < 0xD0; ++k) {
                            if (base[fn + k] == 0xE8 && base[fn + k - 3] == 0x49 && base[fn + k - 2] == 0x03 && base[fn + k - 1] == 0xC9) {
                                int32_t rel = 0;
                                memcpy(&rel, base + fn + k + 1, 4);
                                DWORD wakeOneRva = fn + k + 5 + (DWORD)rel;
                                g_workerWakeOneFn = (GameStateTickFn)(base + wakeOneRva);
                                if (InlineHook_InstallInto((void*)(base + fn), (void*)Hook_WakeNWorkers, (void**)&g_origWakeNWorkers)) {
                                    g_rvaWakeNWorkers = fn;
                                }
                                break;
                            }
                        }
                        break;
                    }
                }
            }
            static const BYTE kSparseSig[] = {
                0x48, 0x8B, 0x87, 0xC8, 0x00, 0x00, 0x00,
                0x48, 0x63, 0x8F, 0xD4, 0x00, 0x00, 0x00,
                0x48, 0x8D, 0x14, 0xC8, 0x48, 0x3B, 0xC2
            };
            for (DWORD p = 0x74u; p + sizeof(kSparseSig) < txSize; ++p) {
                if (memcmp(tx + p, kSparseSig, sizeof(kSparseSig)) == 0) {
                    DWORD fn = txStart + p - 0x74u;
                    if (fn + 0x50u < txStart + txSize &&
                        base[fn] == 0x40 && base[fn + 1] == 0x53 &&
                        base[fn + 2] == 0x55 && base[fn + 3] == 0x41 &&
                        base[fn + 4] == 0x57 && base[fn + 0x45] == 0xE8) {
                        int32_t rel = 0;
                        memcpy(&rel, base + fn + 0x46, 4);
                        DWORD getIdRva = fn + 0x4Au + (DWORD)rel;
                        g_sparseGetIdFn = (SparseGetIdFn)(base + getIdRva);
                        if (InlineHook_InstallInto((void*)(base + fn), (void*)Hook_SparseSetClear, (void**)&g_origSparseSetClear)) {
                            g_rvaSparseSetClear = fn;
                        }
                    }
                    break;
                }
            }
            static const BYTE kUofSig[] = {0x66, 0x0F, 0x6E, 0x80, 0xDC, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0xE6, 0xC0};
            for (DWORD p = 0; p + 0x78u < txSize; ++p) {
                if (memcmp(tx + p, kUofSig, sizeof(kUofSig)) == 0) {
                    for (DWORD k = 0x44u; k <= 0x6Cu; ++k) {
                        if (tx[p + k] == 0x48 && tx[p + k + 1] == 0x8D && tx[p + k + 2] == 0x4C &&
                            tx[p + k + 3] == 0x24 && tx[p + k + 5] == 0xE8) {
                            DWORD callSiteRva = txStart + p + k + 5u;
                            int32_t rel = 0;
                            memcpy(&rel, tx + p + k + 6u, 4);
                            DWORD sleepFnRva = callSiteRva + 5u + (DWORD)rel;
                            g_frameCapSleepRetAddr = (void*)(base + callSiteRva + 5u);
                            if (InlineHook_InstallInto((void*)(base + sleepFnRva), (void*)Hook_FrameCapSleep, (void**)&g_origFrameCapSleep)) {
                                g_rvaFrameCapSleep = sleepFnRva;
                            }
                            break;
                        }
                    }
                    break;
                }
            }
            if (rdataSec != NULL) {
                DWORD rdStart = rdataSec->VirtualAddress;
                DWORD rdSize = rdataSec->Misc.VirtualSize ? rdataSec->Misc.VirtualSize : rdataSec->SizeOfRawData;
                const BYTE* rd = base + rdStart;
                DWORD strRva = 0;
                for (DWORD p = 1; p + 14 < rdSize; ++p) {
                    if (rd[p - 1] == 0 && rd[p] == 'r' && rd[p + 13] == 0 && memcmp(rd + p, "render_thread", 13) == 0) {
                        strRva = rdStart + p;
                        break;
                    }
                }
                if (strRva != 0) {
                    for (DWORD p = 0; p + 44 < txSize; ++p) {
                        if ((tx[p] == 0x48 || tx[p] == 0x4C) && tx[p + 1] == 0x8D && (tx[p + 2] & 0xC7) == 0x05) {
                            int32_t disp = 0;
                            memcpy(&disp, tx + p + 3, 4);
                            if (txStart + p + 7 + (DWORD)disp == strRva) {
                                for (DWORD k = 7; k <= 36; ++k) {
                                    if (tx[p + k] == 0xC6 && tx[p + k + 1] == 0x05 && tx[p + k + 6] == 0x01) {
                                        int32_t gdisp = 0;
                                        memcpy(&gdisp, tx + p + k + 2, 4);
                                        g_rvaRenderThreadFlag = txStart + p + k + 7 + (DWORD)gdisp;
                                        break;
                                    }
                                }
                                if (g_rvaRenderThreadFlag != 0) break;
                            }
                        }
                    }
                }
            }
        }
    }

    Plugin_Log("[perf] tick hooks=%d/4 sub=%d%d%d%d render=0x%lX wsleep=0x%lX waken=0x%lX fcsleep=0x%lX sparse=0x%lX rtFlag=0x%lX",
               installed, g_rvaSubCountryHr ? 1 : 0, g_rvaSubAiUpd ? 1 : 0,
               g_rvaSubUiTick ? 1 : 0, g_rvaSubAlertMgr ? 1 : 0,
               (unsigned long)g_rvaIdlerRender, (unsigned long)g_rvaWorkerSleep,
               (unsigned long)g_rvaWakeNWorkers, (unsigned long)g_rvaFrameCapSleep,
               (unsigned long)g_rvaSparseSetClear, (unsigned long)g_rvaRenderThreadFlag);
}

bool HasArgICase(const char* cmdLine, const char* token) {
    if (!cmdLine || !token || !token[0]) return false;
    size_t tlen = strlen(token);
    for (const char* p = cmdLine; *p; ++p) {
        if (_strnicmp(p, token, tlen) == 0) {
            bool leftOk = (p == cmdLine || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '"');
            char rc = p[tlen];
            bool rightOk = (rc == '\0' || rc == ' ' || rc == '\t' || rc == '"');
            if (leftOk && rightOk) return true;
        }
    }
    return false;
}

bool ExtractArgValue(const char* cmdLine, const char* prefix, char* out, size_t outCap) {
    if (!cmdLine || !prefix || !out || outCap == 0) return false;
    size_t plen = strlen(prefix);
    for (const char* p = cmdLine; *p; ++p) {
        if (_strnicmp(p, prefix, plen) == 0) {
            bool leftOk = (p == cmdLine || p[-1] == ' ' || p[-1] == '\t' || p[-1] == '"');
            if (!leftOk) continue;
            const char* v = p + plen;
            size_t n = 0;
            while (v[n] && v[n] != ' ' && v[n] != '\t' && v[n] != '"' && n + 1 < outCap) {
                out[n] = v[n];
                ++n;
            }
            out[n] = '\0';
            return n > 0;
        }
    }
    return false;
}

int ParseAffinityName(const char* mode) {
    if (!mode || !mode[0]) return -1;
    if (_stricmp(mode, "auto") == 0) return PERF_AFF_AUTO;
    if (_stricmp(mode, "all") == 0 || _stricmp(mode, "off") == 0) return PERF_AFF_ALL;
    if (_stricmp(mode, "ccd0") == 0) return PERF_AFF_CCD0;
    if (_stricmp(mode, "ccd1") == 0) return PERF_AFF_CCD1;
    if (_stricmp(mode, "vcache") == 0) return PERF_AFF_VCACHE;
    if (_stricmp(mode, "pcores") == 0) return PERF_AFF_PCORES;
    return -1;
}

bool DetectExternalPerfPlugin(const char* cmd, char* outName, size_t outCap) {
    char exePath[MAX_PATH];
    char dir[MAX_PATH];
    char pathBuf[MAX_PATH];
    const char* slash;
    size_t dirLen;
    if (outName && outCap > 0) strcpy_s(outName, outCap, "none");
    if (HasArgICase(cmd, "-no_perf_coexist") || HasArgICase(cmd, "-perf_coexist=off")) {
        return false;
    }
    if (HasArgICase(cmd, "-perf_coexist") || HasArgICase(cmd, "-perf_coexist=on")) {
        if (outName && outCap > 0) strcpy_s(outName, outCap, "forced");
        return true;
    }
    if (GetModuleHandleA("hoi4_perf_accel.dll") != NULL) {
        if (outName && outCap > 0) strcpy_s(outName, outCap, "hoi4_perf_accel.dll");
        return true;
    }
    if (GetModuleFileNameA(NULL, exePath, MAX_PATH) == 0) return false;
    slash = strrchr(exePath, '\\');
    if (!slash) return false;
    dirLen = (size_t)(slash - exePath);
    if (dirLen == 0 || dirLen + 48 >= MAX_PATH) return false;
    memcpy(dir, exePath, dirLen);
    dir[dirLen] = '\0';

    _snprintf_s(pathBuf, sizeof(pathBuf), _TRUNCATE, "%s\\version.dll", dir);
    if (GetFileAttributesA(pathBuf) == INVALID_FILE_ATTRIBUTES) return false;
    _snprintf_s(pathBuf, sizeof(pathBuf), _TRUNCATE, "%s\\plugins\\hoi4_perf_accel.dll", dir);
    if (GetFileAttributesA(pathBuf) == INVALID_FILE_ATTRIBUTES) return false;
    _snprintf_s(pathBuf, sizeof(pathBuf), _TRUNCATE, "%s\\plugins\\hoi4_perf_accel.ini", dir);
    if (GetFileAttributesA(pathBuf) != INVALID_FILE_ATTRIBUTES) {
        if (GetPrivateProfileIntA("general", "enabled", 1, pathBuf) == 0) {
            return false;
        }
    }
    if (outName && outCap > 0) strcpy_s(outName, outCap, "hoi4_perf_accel.dll");
    return true;
}

void ResetSlot(MetricSlot* s) {
    InterlockedExchange64(&s->count, 0);
    InterlockedExchange64(&s->totalUs, 0);
    InterlockedExchange64(&s->maxUs, 0);
}

}

extern "C" {

int Perf_Initialize(void) {
    if (g_initialized) return 1;
    QueryPerformanceFrequency(&g_qpcFreq);
    DetectTopology();

    const char* cmd = GetCommandLineA();
    bool noPerf = HasArgICase(cmd, "-no_perf") || HasArgICase(cmd, "--no_perf");
    g_coexistExternal = DetectExternalPerfPlugin(cmd, g_coexistName, sizeof(g_coexistName));
    bool yieldOverlap = g_coexistExternal;
    bool explicitAffinity = false;
    int wantPolicy = PERF_AFF_ALL;
    bool wantTimer = !noPerf && !yieldOverlap;
    bool wantPriority = false;
    bool wantAlloc = !noPerf && !yieldOverlap && !HasArgICase(cmd, "-no_perf_alloc");
    int wantRenderPace = 0;
    bool safeForAutoSpin = (g_topo.physicalCores >= 6) &&
                           (g_topo.logicalCores == g_topo.physicalCores ||
                            g_topo.physicalCores >= 8);
    int wantWorkerSpin = (noPerf || yieldOverlap || !safeForAutoSpin || HasArgICase(cmd, "-no_perf_workers")) ? 0 : 150;
    bool wantSpeed5Uncap = !noPerf && !yieldOverlap && !HasArgICase(cmd, "-no_speed5_uncap");
    bool wantSpeed5Vsync = !noPerf && !yieldOverlap && !HasArgICase(cmd, "-no_speed5_vsync");
    bool wantAsyncLog = !noPerf && !HasArgICase(cmd, "-no_async_log");
    bool wantSparseFix = !noPerf && !yieldOverlap && !HasArgICase(cmd, "-no_sparse_fix");
    bool wantMainUnpin = !noPerf && !yieldOverlap && !HasArgICase(cmd, "-no_main_unpin");

    char val[32];
    if (ExtractArgValue(cmd, "-perf_affinity=", val, sizeof(val))) {
        int parsed = ParseAffinityName(val);
        if (parsed >= 0) {
            wantPolicy = parsed;
            explicitAffinity = true;
        }
    }
    if (ExtractArgValue(cmd, "-perf_timer=", val, sizeof(val))) {
        wantTimer = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }
    if (ExtractArgValue(cmd, "-perf_priority=", val, sizeof(val))) {
        wantPriority = (_stricmp(val, "above_normal") == 0 || _stricmp(val, "high") == 0);
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_alloc=", val, sizeof(val))) {
        wantAlloc = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_render_pace=", val, sizeof(val))) {
        int parsedFps = atoi(val);
        if (parsedFps == 0 || (parsedFps >= 5 && parsedFps <= 60)) wantRenderPace = parsedFps;
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_worker_spin=", val, sizeof(val))) {
        int parsedSpin = atoi(val);
        if (parsedSpin >= 0 && parsedSpin <= 2000) wantWorkerSpin = parsedSpin;
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_speed5_uncap=", val, sizeof(val))) {
        wantSpeed5Uncap = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_speed5_vsync=", val, sizeof(val))) {
        wantSpeed5Vsync = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }
    if (ExtractArgValue(cmd, "-perf_async_log=", val, sizeof(val))) {
        wantAsyncLog = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_sparse_fix=", val, sizeof(val))) {
        wantSparseFix = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }
    if (!yieldOverlap && ExtractArgValue(cmd, "-perf_main_unpin=", val, sizeof(val))) {
        wantMainUnpin = (_stricmp(val, "on") == 0 || _stricmp(val, "1") == 0);
    }

    g_wantAllocOnReady = wantAlloc;
    InterlockedExchange(&g_renderPaceFps, (LONG)wantRenderPace);
    InterlockedExchange(&g_workerSpinUs, (LONG)wantWorkerSpin);
    InterlockedExchange(&g_speed5UncapEnabled, wantSpeed5Uncap ? 1 : 0);
    InterlockedExchange(&g_speed5VsyncEnabled, wantSpeed5Vsync ? 1 : 0);
    InterlockedExchange(&g_sparseFixEnabled, wantSparseFix ? 1 : 0);
    InterlockedExchange(&g_mainUnpinEnabled, wantMainUnpin ? 1 : 0);
    if (!yieldOverlap || explicitAffinity) {
        ApplyAffinityPolicy(wantPolicy);
    } else {
        g_activeAffinityMask = g_topo.origProcessMask;
        strcpy_s(g_activeAffinityLabel, sizeof(g_activeAffinityLabel), "yielded");
    }
    if (wantTimer) ApplyTimerState(true);
    if (wantPriority) ApplyPriorityState(true);
    if (!yieldOverlap) {
        PerfAlloc_Initialize(0);
    }
    PerfAsyncLog_Initialize(wantAsyncLog ? 1 : 0);
    atexit(Perf_Shutdown);

    if (!yieldOverlap) {
        InstallTickHooks();
        TryInstallDxgiVsyncHook(false);
    } else {
        InterlockedExchange(&g_dxgiHookDone, 1);
        Plugin_Log("[perf] coexist=ON external='%s' (yielded heap/threadpool/sparse/vsync/frame hooks; keeping AsyncLog + read-only profiler)", g_coexistName);
    }
    Perf_ResetStats();
    g_initialized = true;

    Plugin_Log("[perf] cpu='%s' topo=%s groups=%u phys=%d log=%d l3_domains=%zu eff=%u..%u affinity=%s mask=0x%llX(%dT) timer1ms=%d prio=%s",
               g_topo.brand, TopologyKindName(g_topo.kind), (unsigned)g_topo.groupCount,
               g_topo.physicalCores, g_topo.logicalCores, g_topo.l3Domains.size(),
               (unsigned)g_topo.minEfficiency, (unsigned)g_topo.maxEfficiency,
               g_activeAffinityLabel, (unsigned long long)g_activeAffinityMask,
               CountBits(g_activeAffinityMask), g_timerActive ? 1 : 0,
               g_priorityAboveNormal ? "above_normal" : "normal");
    return 1;
}

void Perf_OnGameReady(void) {
    if (!g_initialized) return;
}

void Perf_Shutdown(void) {
    PerfAsyncLog_Shutdown();
    if (g_timerActive && g_timeEndPeriod != NULL) {
        g_timeEndPeriod(1);
        g_timerActive = false;
    }
}

int Perf_IsReady(void) {
    return g_initialized ? 1 : 0;
}

void Perf_FrameEnter(void) {
    LONG d = InterlockedIncrement(&g_inFrameFlag);
    if (d == 1) {
        InterlockedExchange(&g_hourlyThisFrame, 0);
        if (InterlockedCompareExchange(&g_dxgiHookDone, 0, 0) == 0) {
            TryInstallDxgiVsyncHook(true);
        }
        LONG wantUnpin = InterlockedCompareExchange(&g_mainUnpinEnabled, 0, 0);
        LONG curApplied = InterlockedCompareExchange(&g_mainUnpinApplied, 0, 0);
        if (wantUnpin != curApplied) {
            ApplyMainThreadUnpinOnCurrentThread(wantUnpin != 0);
            InterlockedExchange(&g_mainUnpinApplied, wantUnpin);
            Plugin_Log("[perf] main thread affinity -> %s (orig=0x%llX active=0x%llX)",
                       wantUnpin ? "unpinned/optimal" : "restored",
                       (unsigned long long)g_mainOrigThreadMask,
                       (unsigned long long)g_mainActiveThreadMask);
        }
    }
}

void Perf_FrameExit(unsigned long long elapsedUs) {
    LONG remaining = InterlockedDecrement(&g_inFrameFlag);
    if (remaining <= 0) {
        if (InterlockedCompareExchange(&g_hourlyThisFrame, 0, 0) > 0) {
            InterlockedIncrement(&g_consecutiveSimFrames);
        } else {
            InterlockedExchange(&g_consecutiveSimFrames, 0);
            InterlockedExchange(&g_consecutiveSkipped, 0);
        }
        RecordMetric(&g_frame, elapsedUs, false);
    }
}

void Perf_ResetStats(void) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    InterlockedExchange64(&g_wallStartQpc, now.QuadPart);
    InterlockedExchange64(&g_inFrameSimUs, 0);
    InterlockedExchange64(&g_skippedRenders, 0);
    InterlockedExchange64(&g_workerSpinHits, 0);
    InterlockedExchange64(&g_workerSpinMisses, 0);
    InterlockedExchange64(&g_uncappedFrames, 0);
    InterlockedExchange64(&g_vsyncBypassed, 0);
    InterlockedExchange64(&g_sparseO1Hits, 0);
    NativeMemory_ResetCallCount();
    PerfAsyncLog_ResetCounters();
    ResetSlot(&g_hourly);
    ResetSlot(&g_daily);
    ResetSlot(&g_weekly);
    ResetSlot(&g_monthly);
    ResetSlot(&g_frame);
    ResetSlot(&g_subCountryHr);
    ResetSlot(&g_subAiUpd);
    ResetSlot(&g_subUiTick);
    ResetSlot(&g_subAlertMgr);
    ResetSlot(&g_renderSlot);
    PerfAlloc_ResetCounters();
}

int Perf_SetAffinityMode(const char* mode, char* outBuf, size_t outCap) {
    int parsed = ParseAffinityName(mode);
    if (parsed < 0) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Invalid affinity mode '%s'. Use: auto|all|ccd0|ccd1|vcache|pcores", mode ? mode : "");
        return 0;
    }
    if (!ApplyAffinityPolicy(parsed)) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Affinity mode '%s' is not applicable on this CPU (%s).", mode, TopologyKindName(g_topo.kind));
        return 0;
    }
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Affinity -> %s (mask=0x%llX, %d logical CPUs).",
                g_activeAffinityLabel, (unsigned long long)g_activeAffinityMask, CountBits(g_activeAffinityMask));
    return 1;
}

int Perf_SetTimerMode(int enabled, char* outBuf, size_t outCap) {
    if (!ApplyTimerState(enabled != 0)) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Failed to update Windows 1ms timer resolution.");
        return 0;
    }
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Windows 1ms timer -> %s.", g_timerActive ? "ON" : "OFF");
    return 1;
}

int Perf_SetPriorityMode(const char* mode, char* outBuf, size_t outCap) {
    bool wantAbove = false;
    if (!mode || !mode[0]) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Use: normal | above_normal");
        return 0;
    }
    if (_stricmp(mode, "above_normal") == 0) {
        wantAbove = true;
    } else if (_stricmp(mode, "normal") == 0) {
        wantAbove = false;
    } else {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Invalid priority '%s'. Use: normal | above_normal", mode);
        return 0;
    }
    if (!ApplyPriorityState(wantAbove)) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "SetPriorityClass failed (err=%lu).", (unsigned long)GetLastError());
        return 0;
    }
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Process priority -> %s.", g_priorityAboveNormal ? "above_normal" : "normal");
    return 1;
}

int Perf_SetAllocMode(int enabled, char* outBuf, size_t outCap) {
    if (!PerfAlloc_IsInstalled()) {
        if (g_coexistExternal) {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Slab allocator yielded to external perf plugin (%s). Pass -no_perf_coexist to override.", g_coexistName);
        } else {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Lock-free slab allocator is not installed.");
        }
        return 0;
    }
    PerfAlloc_SetEnabled(enabled ? 1 : 0);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Lock-free slab allocator -> %s.", PerfAlloc_IsEnabled() ? "ON" : "OFF");
    return 1;
}

int Perf_SetRenderPace(int targetFps, char* outBuf, size_t outCap) {
    if (g_rvaIdlerRender == 0) {
        if (g_coexistExternal) {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Render pacing yielded to external perf plugin (%s). Pass -no_perf_coexist to override.", g_coexistName);
        } else {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Render hook unavailable on this build.");
        }
        return 0;
    }
    if (targetFps != 0 && (targetFps < 5 || targetFps > 60)) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Invalid FPS '%d'. Use 0 (off) or 5..60 (e.g. 15 or 20).", targetFps);
        return 0;
    }
    InterlockedExchange(&g_renderPaceFps, (LONG)targetFps);
    InterlockedExchange(&g_consecutiveSkipped, 0);
    if (targetFps == 0) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 render pacing -> OFF (render every frame).");
    } else {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 render pacing -> %d FPS target (auto full FPS on pause/speed 1-4/input).", targetFps);
    }
    return 1;
}

struct SampleCtx {
    DWORD targetTid;
    int durationMs;
    volatile LONG running;
    int totalSamples;
    std::unordered_map<uint64_t, uint32_t> counts;
};

SampleCtx g_sampler = {};
SRWLOCK g_samplerLock = SRWLOCK_INIT;
char g_lastSampleReport[4096] = "No sample profile captured yet. Run: perf_sample 8";

uint64_t CanonicalizeSampleKey(uint64_t rip, HMODULE mainMod, uintptr_t mainBase, DWORD mainSize,
                               const IMAGE_NT_HEADERS64* mainNt) {
    (void)mainMod;
    if (rip >= mainBase && rip < mainBase + mainSize && mainNt != NULL) {
        DWORD rva = (DWORD)(rip - mainBase);
        DWORD fn = FindFunctionStartByPdata((const BYTE*)mainBase, mainNt, rva);
        return (uint64_t)mainBase + (uint64_t)(fn ? fn : rva);
    }
    return rip & ~0xFULL;
}

void FormatAddrShort(uint64_t addr, char* out, size_t cap) {
    HMODULE mod = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(uintptr_t)addr, &mod) && mod != NULL) {
        char full[MAX_PATH];
        const char* name = "unknown";
        if (GetModuleFileNameA(mod, full, MAX_PATH) > 0) {
            const char* slash = strrchr(full, '\\');
            name = slash ? slash + 1 : full;
        }
        _snprintf_s(out, cap, _TRUNCATE, "%s+0x%llX", name, (unsigned long long)((uintptr_t)addr - (uintptr_t)mod));
        return;
    }
    _snprintf_s(out, cap, _TRUNCATE, "0x%llX", (unsigned long long)addr);
}

int UnwindStackFrames(const CONTEXT* startCtx, uint64_t* outFrames, int maxFrames) {
    CONTEXT ctx = *startCtx;
    int n = 0;
    while (n < maxFrames && ctx.Rip >= 0x10000ULL && ctx.Rip <= 0x00007FFFFFFEFFFFULL) {
        outFrames[n++] = (uint64_t)ctx.Rip;
        DWORD64 imgBase = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(ctx.Rip, &imgBase, NULL);
        if (rf != NULL) {
            PVOID handlerData = NULL;
            DWORD64 establisherFrame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, imgBase, ctx.Rip, rf, &ctx, &handlerData, &establisherFrame, NULL);
        } else {
            if (ctx.Rsp < 0x10000ULL || ctx.Rsp > 0x00007FFFFFFEFFF0ULL) break;
            ctx.Rip = *(DWORD64*)ctx.Rsp;
            ctx.Rsp += 8;
        }
    }
    return n;
}

struct ChainKey {
    uint64_t f0;
    uint64_t f1;
    uint64_t f2;
    uint64_t f3;
    bool operator==(const ChainKey& o) const {
        return f0 == o.f0 && f1 == o.f1 && f2 == o.f2 && f3 == o.f3;
    }
};

struct ChainKeyHash {
    size_t operator()(const ChainKey& k) const {
        uint64_t h = k.f0 ^ (k.f1 * 0x9E3779B97F4A7C15ULL) ^ (k.f2 * 0xBF58476D1CE4E5B9ULL) ^ (k.f3 * 0x94D049BB133111EBULL);
        return (size_t)(h ^ (h >> 32));
    }
};

DWORD WINAPI SamplerThreadProc(LPVOID param) {
    (void)param;
    DWORD tid = g_sampler.targetTid;
    int durMs = g_sampler.durationMs;
    HANDLE hThread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (hThread == NULL) {
        AcquireSRWLockExclusive(&g_samplerLock);
        _snprintf_s(g_lastSampleReport, sizeof(g_lastSampleReport), _TRUNCATE, "OpenThread(%lu) failed.", (unsigned long)tid);
        ReleaseSRWLockExclusive(&g_samplerLock);
        InterlockedExchange(&g_sampler.running, 0);
        return 0;
    }

    HMODULE mainMod = GetModuleHandleA(NULL);
    uintptr_t mainBase = (uintptr_t)mainMod;
    DWORD mainSize = 0;
    const IMAGE_NT_HEADERS64* mainNt = NULL;
    if (mainMod != NULL) {
        const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)mainBase;
        if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
            mainNt = (const IMAGE_NT_HEADERS64*)(mainBase + dos->e_lfanew);
            if (mainNt->Signature == IMAGE_NT_SIGNATURE) {
                mainSize = mainNt->OptionalHeader.SizeOfImage;
            }
        }
    }

    HMODULE ntdllMod = GetModuleHandleA("ntdll.dll");
    uintptr_t ntdllBase = (uintptr_t)ntdllMod;
    DWORD ntdllSize = 0;
    if (ntdllMod != NULL) {
        const IMAGE_DOS_HEADER* ndos = (const IMAGE_DOS_HEADER*)ntdllBase;
        if (ndos->e_magic == IMAGE_DOS_SIGNATURE) {
            const IMAGE_NT_HEADERS64* nnt = (const IMAGE_NT_HEADERS64*)(ntdllBase + ndos->e_lfanew);
            if (nnt->Signature == IMAGE_NT_SIGNATURE) ntdllSize = nnt->OptionalHeader.SizeOfImage;
        }
    }

    std::unordered_map<uint64_t, uint32_t> localCounts;
    std::unordered_map<uint64_t, uint32_t> inclCounts;
    std::unordered_map<ChainKey, uint32_t, ChainKeyHash> ntdllChains;
    int total = 0;

    ULONGLONG tEnd = GetTickCount64() + (ULONGLONG)durMs;
    while (GetTickCount64() < tEnd) {
        if (SuspendThread(hThread) != (DWORD)-1) {
            CONTEXT ctx;
            memset(&ctx, 0, sizeof(ctx));
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            uint64_t frames[10];
            int nframes = 0;
            if (GetThreadContext(hThread, &ctx)) {
                nframes = UnwindStackFrames(&ctx, frames, 10);
            }
            ResumeThread(hThread);
            if (nframes > 0) {
                uint64_t key0 = CanonicalizeSampleKey(frames[0], mainMod, mainBase, mainSize, mainNt);
                ++localCounts[key0];
                ++total;
                uint64_t seen[10];
                int seenCnt = 0;
                for (int fi = 0; fi < nframes; ++fi) {
                    if (frames[fi] >= mainBase && frames[fi] < mainBase + mainSize) {
                        uint64_t fk = CanonicalizeSampleKey(frames[fi], mainMod, mainBase, mainSize, mainNt);
                        bool dup = false;
                        for (int sj = 0; sj < seenCnt; ++sj) {
                            if (seen[sj] == fk) { dup = true; break; }
                        }
                        if (!dup) {
                            seen[seenCnt++] = fk;
                            ++inclCounts[fk];
                        }
                    }
                }
                if (g_rvaSpinWaitStart == 0 && mainNt != NULL) {
                    ResolveSpinWaitRange((const BYTE*)mainBase, mainNt);
                }
                bool isNtdll = (ntdllSize > 0 && frames[0] >= ntdllBase && frames[0] < ntdllBase + ntdllSize);
                bool isSpin = (g_rvaSpinWaitStart != 0 && frames[0] >= mainBase && frames[0] < mainBase + mainSize &&
                               ((frames[0] - mainBase) >= (uint64_t)g_rvaSpinWaitStart &&
                                (frames[0] - mainBase) < (uint64_t)g_rvaSpinWaitEnd));
                if (isNtdll || isSpin) {
                    ChainKey ck = {0, 0, 0, 0};
                    ck.f0 = key0;
                    int dst = 1;
                    for (int fi = 1; fi < nframes && dst < 4; ++fi) {
                        uint64_t fk = CanonicalizeSampleKey(frames[fi], mainMod, mainBase, mainSize, mainNt);
                        if (dst == 1) ck.f1 = fk;
                        else if (dst == 2) ck.f2 = fk;
                        else if (dst == 3) ck.f3 = fk;
                        ++dst;
                    }
                    ++ntdllChains[ck];
                }
            }
        }
        Sleep(1);
    }
    CloseHandle(hThread);

    std::vector<std::pair<uint64_t, uint32_t>> sorted(localCounts.begin(), localCounts.end());
    std::sort(sorted.begin(), sorted.end(), [](const std::pair<uint64_t, uint32_t>& a, const std::pair<uint64_t, uint32_t>& b) {
        return a.second > b.second;
    });

    char buf[4096];
    int pos = _snprintf_s(buf, sizeof(buf), _TRUNCATE,
                          "Main Self (%d ms, tid=%lu, samples=%d):\n",
                          durMs, (unsigned long)tid, total);
    size_t limit = sorted.size() < 8 ? sorted.size() : 8;
    for (size_t i = 0; i < limit && (size_t)pos + 96 < sizeof(buf); ++i) {
        char sym[80];
        FormatAddrShort(sorted[i].first, sym, sizeof(sym));
        double pct = total > 0 ? (double)sorted[i].second * 100.0 / (double)total : 0.0;
        pos += _snprintf_s(buf + pos, sizeof(buf) - (size_t)pos, _TRUNCATE,
                           "  %2zu. %5.1f%% (%4u) %s\n", i + 1, pct, (unsigned)sorted[i].second, sym);
    }

    std::vector<std::pair<ChainKey, uint32_t>> csorted(ntdllChains.begin(), ntdllChains.end());
    std::sort(csorted.begin(), csorted.end(), [](const std::pair<ChainKey, uint32_t>& a, const std::pair<ChainKey, uint32_t>& b) {
        return a.second > b.second;
    });
    pos += _snprintf_s(buf + pos, sizeof(buf) - (size_t)pos, _TRUNCATE, "Syscall/Spin Callstacks:\n");
    size_t climit = csorted.size() < 12 ? csorted.size() : 12;
    for (size_t i = 0; i < climit && (size_t)pos + 160 < sizeof(buf); ++i) {
        char s0[48], s1[48], s2[48], s3[48];
        FormatAddrShort(csorted[i].first.f0, s0, sizeof(s0));
        FormatAddrShort(csorted[i].first.f1, s1, sizeof(s1));
        FormatAddrShort(csorted[i].first.f2, s2, sizeof(s2));
        FormatAddrShort(csorted[i].first.f3, s3, sizeof(s3));
        double pct = total > 0 ? (double)csorted[i].second * 100.0 / (double)total : 0.0;
        pos += _snprintf_s(buf + pos, sizeof(buf) - (size_t)pos, _TRUNCATE,
                           "  %2zu. %5.1f%% %s <- %s <- %s <- %s\n",
                           i + 1, pct, s0, s1, s2, s3);
    }

    std::vector<std::pair<uint64_t, uint32_t>> isorted(inclCounts.begin(), inclCounts.end());
    std::sort(isorted.begin(), isorted.end(), [](const std::pair<uint64_t, uint32_t>& a, const std::pair<uint64_t, uint32_t>& b) {
        return a.second > b.second;
    });
    pos += _snprintf_s(buf + pos, sizeof(buf) - (size_t)pos, _TRUNCATE, "Top Inclusive hoi4.exe Functions:\n");
    size_t ilimit = isorted.size() < 14 ? isorted.size() : 14;
    for (size_t i = 0; i < ilimit && (size_t)pos + 96 < sizeof(buf); ++i) {
        char sym[80];
        FormatAddrShort(isorted[i].first, sym, sizeof(sym));
        double pct = total > 0 ? (double)isorted[i].second * 100.0 / (double)total : 0.0;
        pos += _snprintf_s(buf + pos, sizeof(buf) - (size_t)pos, _TRUNCATE,
                           "  %2zu. %5.1f%% (%4u) %s\n", i + 1, pct, (unsigned)isorted[i].second, sym);
    }

    AcquireSRWLockExclusive(&g_samplerLock);
    strcpy_s(g_lastSampleReport, sizeof(g_lastSampleReport), buf);
    ReleaseSRWLockExclusive(&g_samplerLock);
    Plugin_Log("[perf_sample]\n%s", buf);
    InterlockedExchange(&g_sampler.running, 0);
    return 0;
}

int Perf_SetWorkerSpin(int spinUs, char* outBuf, size_t outCap) {
    if (g_rvaWorkerSleep == 0) {
        if (g_coexistExternal) {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Worker micro-spin yielded to external perf plugin (%s). Pass -no_perf_coexist to override.", g_coexistName);
        } else {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "WorkerSleep hook unavailable on this HOI4 build.");
        }
        return 0;
    }
    if (spinUs < 0 || spinUs > 2000) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Invalid spin microseconds '%d'. Use 0 (off) or 1..2000.", spinUs);
        return 0;
    }
    InterlockedExchange(&g_workerSpinUs, (LONG)spinUs);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Adaptive worker micro-spin -> %d us (0=off, active during sim only).", spinUs);
    return 1;
}

int Perf_SetSpeed5Uncap(int enabled, char* outBuf, size_t outCap) {
    if (g_rvaFrameCapSleep == 0) {
        if (g_coexistExternal) {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 frame-cap bypass yielded to external perf plugin (%s). Pass -no_perf_coexist to override.", g_coexistName);
        } else {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 frame-cap hook unavailable on this HOI4 build.");
        }
        return 0;
    }
    InterlockedExchange(&g_speed5UncapEnabled, enabled ? 1 : 0);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 frame-cap unlimiter -> %s (pause/menus keep normal cap).", enabled ? "ON" : "OFF");
    return 1;
}

int Perf_SetSpeed5Vsync(int enabled, char* outBuf, size_t outCap) {
    if (InterlockedCompareExchange(&g_dxgiHookInstalled, 0, 0) == 0) {
        if (g_coexistExternal) {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 VSync bypass yielded to external perf plugin (%s). Pass -no_perf_coexist to override.", g_coexistName);
        } else {
            _snprintf_s(outBuf, outCap, _TRUNCATE, "DXGI Speed-5 VSync hook unavailable (non-DX11 renderer).");
        }
        return 0;
    }
    InterlockedExchange(&g_speed5VsyncEnabled, enabled ? 1 : 0);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Speed-5 DXGI VSync bypass -> %s (pause/menus/speed 1-4 keep normal VSync).", enabled ? "ON" : "OFF");
    return 1;
}

int Perf_SetAsyncLog(int enabled, char* outBuf, size_t outCap) {
    if (!PerfAsyncLog_IsInstalled()) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Async log buffer is not installed.");
        return 0;
    }
    PerfAsyncLog_SetEnabled(enabled ? 1 : 0);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Async log file buffer -> %s.", PerfAsyncLog_IsEnabled() ? "ON" : "OFF");
    return 1;
}

int Perf_SetMainUnpin(int enabled, char* outBuf, size_t outCap) {
    InterlockedExchange(&g_mainUnpinEnabled, enabled ? 1 : 0);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Main-thread core unpin -> %s (applies on next frame).", enabled ? "ON" : "OFF");
    return 1;
}

int Perf_RunSampleProfile(int seconds, char* outBuf, size_t outCap) {
    if (seconds == 0) {
        AcquireSRWLockShared(&g_samplerLock);
        _snprintf_s(outBuf, outCap, _TRUNCATE, "%s", g_lastSampleReport);
        ReleaseSRWLockShared(&g_samplerLock);
        return 1;
    }
    if (seconds < 1 || seconds > 30) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Usage: perf_sample [0=read last | 1..30 seconds]");
        return 0;
    }
    if (InterlockedCompareExchange(&g_sampler.running, 1, 0) != 0) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Sample profiler is already running.");
        return 0;
    }
    LONG tid = InterlockedCompareExchange(&g_frame.lastThreadId, 0, 0);
    if (tid == 0) tid = (LONG)GetCurrentThreadId();
    g_sampler.targetTid = (DWORD)tid;
    g_sampler.durationMs = seconds * 1000;
    HANDLE t = CreateThread(NULL, 0, SamplerThreadProc, NULL, 0, NULL);
    if (t == NULL) {
        InterlockedExchange(&g_sampler.running, 0);
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Failed to create sampler thread.");
        return 0;
    }
    CloseHandle(t);
    _snprintf_s(outBuf, outCap, _TRUNCATE, "Started %ds main-thread RIP sample profile (tid=%ld). Read with: perf_sample 0", seconds, (long)tid);
    return 1;
}

void Perf_FormatStatus(char* outBuf, size_t outCap) {
    int pos = 0;
    pos += _snprintf_s(outBuf + pos, outCap - (size_t)pos, _TRUNCATE,
                       "CPU: %s\nTopology: %s (groups=%u, %dC/%dT, L3 domains=%zu, eff=%u..%u)\n",
                       g_topo.brand, TopologyKindName(g_topo.kind), (unsigned)g_topo.groupCount,
                       g_topo.physicalCores, g_topo.logicalCores, g_topo.l3Domains.size(),
                       (unsigned)g_topo.minEfficiency, (unsigned)g_topo.maxEfficiency);
    for (size_t i = 0; i < g_topo.l3Domains.size() && (size_t)pos + 96 < outCap; ++i) {
        const L3DomainDesc& d = g_topo.l3Domains[i];
        pos += _snprintf_s(outBuf + pos, outCap - (size_t)pos, _TRUNCATE,
                           "  L3[%zu]: %u MB, %dC/%dT, mask=0x%llX%s\n",
                           i, (unsigned)(d.cacheSizeBytes / (1024U * 1024U)),
                           d.physicalCores, d.logicalCores, (unsigned long long)d.mask,
                           ((int)i == g_topo.vcacheDomainIndex && g_topo.kind == PERF_TOPO_X3D_ASYMMETRIC) ? " [V-Cache]" : "");
    }
    if (g_topo.maxEfficiency > g_topo.minEfficiency && (size_t)pos + 80 < outCap) {
        pos += _snprintf_s(outBuf + pos, outCap - (size_t)pos, _TRUNCATE,
                           "  P-Cores: %d physical, mask=0x%llX\n",
                           g_topo.pCorePhysicalCount, (unsigned long long)g_topo.pCoreMask);
    }
    PerfAllocStats ast;
    PerfAlloc_GetStats(&ast);
    PerfAsyncLogStats lst;
    PerfAsyncLog_GetStats(&lst);
    int rtVal = -1;
    if (g_rvaRenderThreadFlag != 0) {
        const BYTE* img = (const BYTE*)GetModuleHandleA(NULL);
        if (img != NULL) rtVal = (int)img[g_rvaRenderThreadFlag];
    }
    _snprintf_s(outBuf + pos, outCap - (size_t)pos, _TRUNCATE,
                "Coexist: %s (%s)\n"
                "Active Affinity: %s (mask=0x%llX, %d/%dT) | MainThreadMask: 0x%llX (was 0x%llX, rescue=%ld)\n"
                "Timer 1ms: %s | Priority: %s | RenderThread: %d | Speed5Uncap: %ld | Speed5VSync: %ld | RPace: %ld | WSpin: %ldus\n"
                "SlabAlloc: %s (installed=%d, spans=%llu [%llu MB], pooled=%llu, heaps=%llu, allocs=%llu, frees=%llu, remote=%llu)\n"
                "AsyncLog: %s (installed=%d, logs=%u, writes=%llu, bytes=%llu, batches=%llu, elided_flush=%llu)\n"
                "Hooks: hr=%s dy=%s wk=%s mo=%s | render=%s wsleep=%s waken=%s fcsleep=%s vsync=%s sparse=%s",
                g_coexistExternal ? "ACTIVE (yielded overlapping hooks)" : "OFF", g_coexistName,
                g_activeAffinityLabel, (unsigned long long)g_activeAffinityMask,
                CountBits(g_activeAffinityMask), CountBits(g_topo.origProcessMask),
                (unsigned long long)g_mainActiveThreadMask, (unsigned long long)g_mainOrigThreadMask,
                (long)InterlockedCompareExchange(&g_mainUnpinEnabled, 0, 0),
                g_timerActive ? "ON" : "OFF",
                g_priorityAboveNormal ? "above_normal" : "normal",
                rtVal,
                (long)InterlockedCompareExchange(&g_speed5UncapEnabled, 0, 0),
                (long)InterlockedCompareExchange(&g_speed5VsyncEnabled, 0, 0),
                (long)InterlockedCompareExchange(&g_renderPaceFps, 0, 0),
                (long)InterlockedCompareExchange(&g_workerSpinUs, 0, 0),
                ast.enabled ? "ON" : "OFF", ast.installed,
                (unsigned long long)ast.committedSpans, (unsigned long long)((ast.committedSpans * 64ULL) / 1024ULL),
                (unsigned long long)ast.pooledSpans, (unsigned long long)ast.threadHeaps,
                (unsigned long long)ast.slabAllocs, (unsigned long long)ast.slabFrees, (unsigned long long)ast.remoteFrees,
                lst.enabled ? "ON" : "OFF", lst.installed, (unsigned)lst.activeLogs,
                (unsigned long long)lst.bufferedWrites, (unsigned long long)lst.bufferedBytes,
                (unsigned long long)lst.flushedBatches, (unsigned long long)lst.elidedFlushes,
                g_rvaHourly ? "OK" : "OFF", g_rvaDaily ? "OK" : "OFF",
                g_rvaWeekly ? "OK" : "OFF", g_rvaMonthly ? "OK" : "OFF",
                g_rvaIdlerRender ? "OK" : "OFF", g_rvaWorkerSleep ? "OK" : "OFF",
                g_rvaWakeNWorkers ? "OK" : "OFF", g_rvaFrameCapSleep ? "OK" : "OFF",
                InterlockedCompareExchange(&g_dxgiHookInstalled, 0, 0) ? "OK" : "OFF",
                g_rvaSparseSetClear ? "OK" : "OFF");
}

void Perf_FormatReport(char* outBuf, size_t outCap) {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    LONG64 startQpc = InterlockedCompareExchange64(&g_wallStartQpc, 0, 0);
    unsigned long long wallUs = QpcDeltaUs(now.QuadPart - startQpc);
    double wallMs = (double)wallUs / 1000.0;
    double wallSec = (double)wallUs / 1000000.0;

    LONG64 hCnt = InterlockedCompareExchange64(&g_hourly.count, 0, 0);
    LONG64 hUs = InterlockedCompareExchange64(&g_hourly.totalUs, 0, 0);
    LONG64 hMax = InterlockedCompareExchange64(&g_hourly.maxUs, 0, 0);
    LONG hTid = InterlockedCompareExchange(&g_hourly.lastThreadId, 0, 0);

    LONG64 dCnt = InterlockedCompareExchange64(&g_daily.count, 0, 0);
    LONG64 dUs = InterlockedCompareExchange64(&g_daily.totalUs, 0, 0);
    LONG64 dMax = InterlockedCompareExchange64(&g_daily.maxUs, 0, 0);

    LONG64 wCnt = InterlockedCompareExchange64(&g_weekly.count, 0, 0);
    LONG64 wUs = InterlockedCompareExchange64(&g_weekly.totalUs, 0, 0);
    LONG64 wMax = InterlockedCompareExchange64(&g_weekly.maxUs, 0, 0);

    LONG64 mCnt = InterlockedCompareExchange64(&g_monthly.count, 0, 0);
    LONG64 mUs = InterlockedCompareExchange64(&g_monthly.totalUs, 0, 0);
    LONG64 mMax = InterlockedCompareExchange64(&g_monthly.maxUs, 0, 0);

    LONG64 fCnt = InterlockedCompareExchange64(&g_frame.count, 0, 0);
    LONG64 fUs = InterlockedCompareExchange64(&g_frame.totalUs, 0, 0);
    LONG64 fMax = InterlockedCompareExchange64(&g_frame.maxUs, 0, 0);
    LONG fTid = InterlockedCompareExchange(&g_frame.lastThreadId, 0, 0);

    LONG64 inFrameSimUs = InterlockedCompareExchange64(&g_inFrameSimUs, 0, 0);
    LONG64 simTotalUs = hUs + dUs + wUs + mUs;
    LONG64 pureFrameUs = (fUs > inFrameSimUs) ? (fUs - inFrameSimUs) : 0;
    double denom = wallUs > 0 ? (double)wallUs : 1.0;

    double hoursPerSec = wallSec > 0.0 ? (double)hCnt / wallSec : 0.0;
    double daysPerSec = wallSec > 0.0 ? (double)dCnt / wallSec : 0.0;
    double msPerDay = dCnt > 0 ? wallMs / (double)dCnt : 0.0;
    double fps = wallSec > 0.0 ? (double)fCnt / wallSec : 0.0;

    LONG64 cHrUs = InterlockedCompareExchange64(&g_subCountryHr.totalUs, 0, 0);
    LONG64 aiUs = InterlockedCompareExchange64(&g_subAiUpd.totalUs, 0, 0);
    LONG64 uiUs = InterlockedCompareExchange64(&g_subUiTick.totalUs, 0, 0);
    LONG64 alUs = InterlockedCompareExchange64(&g_subAlertMgr.totalUs, 0, 0);
    LONG64 rnCnt = InterlockedCompareExchange64(&g_renderSlot.count, 0, 0);
    LONG64 rnUs = InterlockedCompareExchange64(&g_renderSlot.totalUs, 0, 0);
    LONG rnTid = InterlockedCompareExchange(&g_renderSlot.lastThreadId, 0, 0);
    LONG64 rnSkip = InterlockedCompareExchange64(&g_skippedRenders, 0, 0);
    LONG64 wSpinHit = InterlockedCompareExchange64(&g_workerSpinHits, 0, 0);
    LONG64 wSpinMiss = InterlockedCompareExchange64(&g_workerSpinMisses, 0, 0);
    LONG64 uncapped = InterlockedCompareExchange64(&g_uncappedFrames, 0, 0);
    LONG64 vsyncSkip = InterlockedCompareExchange64(&g_vsyncBypassed, 0, 0);
    LONG64 sparseO1 = InterlockedCompareExchange64(&g_sparseO1Hits, 0, 0);
    long long isReadCnt = NativeMemory_GetCallCount();
    PerfAllocStats ast;
    PerfAlloc_GetStats(&ast);
    PerfAsyncLogStats lst;
    PerfAsyncLog_GetStats(&lst);

    _snprintf_s(outBuf, outCap, _TRUNCATE,
                "Wall: %.1f ms (%.2f s) | Aff:%s T1ms:%s Slab:%s ALog:%s WSpin:%ldus Uncap:%ld VSyncByp:%ld SparseO1:%ld Rescue:%ld\n"
                "Throughput: %.2f days/s (%.2f ms/day) | %.1f hrs/s | %.1f FPS (drawn=%.1f)\n"
                "Hourly : cnt=%lld avg=%.3f ms max=%.2f ms total=%.1f ms (%.1f%%)\n"
                "Daily  : cnt=%lld avg=%.3f ms max=%.2f ms total=%.1f ms (%.1f%%)\n"
                "Weekly : cnt=%lld avg=%.3f ms max=%.2f ms total=%.1f ms (%.1f%%)\n"
                "Monthly: cnt=%lld avg=%.3f ms max=%.2f ms total=%.1f ms (%.1f%%)\n"
                "Sub    : CtryHr=%.1f ms (%.1f%%) | AI=%.1f ms (%.1f%%) | UiTick=%.1f ms (%.1f%%) | Alerts=%.1f ms (%.1f%%)\n"
                "Render : drawn=%lld skipped=%lld avg=%.3f ms total=%.1f ms (%.1f%%) | WSpin=%lld/%lld | Uncap=%lld | VSync=%lld | SparseO1=%lld | IsRead=%lld\n"
                "Alloc  : allocs=%llu frees=%llu remote=%llu spans=%llu (%llu MB) | ALog: writes=%llu batches=%llu flush=%llu\n"
                "SimSum : total=%.1f ms (%.1f%% of wall) | InFrameSim=%.1f ms | Threads: sim=%ld frame=%ld render=%ld\n"
                "Frame  : cnt=%lld avg=%.3f ms max=%.2f ms total=%.1f ms (%.1f%%) | NonSimFrame=%.1f ms (%.1f%%)",
                wallMs, wallSec, g_activeAffinityLabel, g_timerActive ? "ON" : "OFF", ast.enabled ? "ON" : "OFF",
                lst.enabled ? "ON" : "OFF",
                (long)InterlockedCompareExchange(&g_workerSpinUs, 0, 0),
                (long)InterlockedCompareExchange(&g_speed5UncapEnabled, 0, 0),
                (long)InterlockedCompareExchange(&g_speed5VsyncEnabled, 0, 0),
                (long)InterlockedCompareExchange(&g_sparseFixEnabled, 0, 0),
                (long)InterlockedCompareExchange(&g_mainUnpinEnabled, 0, 0),
                daysPerSec, msPerDay, hoursPerSec, fps, wallSec > 0.0 ? (double)rnCnt / wallSec : 0.0,
                (long long)hCnt, hCnt > 0 ? (double)hUs / (double)hCnt / 1000.0 : 0.0, (double)hMax / 1000.0, (double)hUs / 1000.0, (double)hUs * 100.0 / denom,
                (long long)dCnt, dCnt > 0 ? (double)dUs / (double)dCnt / 1000.0 : 0.0, (double)dMax / 1000.0, (double)dUs / 1000.0, (double)dUs * 100.0 / denom,
                (long long)wCnt, wCnt > 0 ? (double)wUs / (double)wCnt / 1000.0 : 0.0, (double)wMax / 1000.0, (double)wUs / 1000.0, (double)wUs * 100.0 / denom,
                (long long)mCnt, mCnt > 0 ? (double)mUs / (double)mCnt / 1000.0 : 0.0, (double)mMax / 1000.0, (double)mUs / 1000.0, (double)mUs * 100.0 / denom,
                (double)cHrUs / 1000.0, (double)cHrUs * 100.0 / denom,
                (double)aiUs / 1000.0, (double)aiUs * 100.0 / denom,
                (double)uiUs / 1000.0, (double)uiUs * 100.0 / denom,
                (double)alUs / 1000.0, (double)alUs * 100.0 / denom,
                (long long)rnCnt, (long long)rnSkip, rnCnt > 0 ? (double)rnUs / (double)rnCnt / 1000.0 : 0.0, (double)rnUs / 1000.0, (double)rnUs * 100.0 / denom,
                (long long)wSpinHit, (long long)wSpinMiss, (long long)uncapped, (long long)vsyncSkip, (long long)sparseO1, isReadCnt,
                (unsigned long long)ast.slabAllocs, (unsigned long long)ast.slabFrees, (unsigned long long)ast.remoteFrees,
                (unsigned long long)ast.committedSpans, (unsigned long long)((ast.committedSpans * 64ULL) / 1024ULL),
                (unsigned long long)lst.bufferedWrites, (unsigned long long)lst.flushedBatches, (unsigned long long)lst.elidedFlushes,
                (double)simTotalUs / 1000.0, (double)simTotalUs * 100.0 / denom, (double)inFrameSimUs / 1000.0, (long)hTid, (long)fTid, (long)rnTid,
                (long long)fCnt, fCnt > 0 ? (double)fUs / (double)fCnt / 1000.0 : 0.0, (double)fMax / 1000.0, (double)fUs / 1000.0, (double)fUs * 100.0 / denom,
                (double)pureFrameUs / 1000.0, (double)pureFrameUs * 100.0 / denom);
}

}
