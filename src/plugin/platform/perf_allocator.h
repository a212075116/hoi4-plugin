#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PerfAllocStats {
    int installed;
    int enabled;
    uint64_t arenaBytes;
    uint64_t committedSpans;
    uint64_t pooledSpans;
    uint64_t threadHeaps;
    uint64_t slabAllocs;
    uint64_t slabFrees;
    uint64_t remoteFrees;
    uint64_t fallbackAllocs;
} PerfAllocStats;

int  PerfAlloc_Initialize(int startEnabled);
void PerfAlloc_SetEnabled(int enabled);
int  PerfAlloc_IsInstalled(void);
int  PerfAlloc_IsEnabled(void);
void PerfAlloc_GetStats(PerfAllocStats* outStats);
void PerfAlloc_ResetCounters(void);

#ifdef __cplusplus
}
#endif
