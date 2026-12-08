#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PerfAsyncLogStats {
    int installed;
    int enabled;
    uint32_t activeLogs;
    uint64_t bufferedWrites;
    uint64_t bufferedBytes;
    uint64_t flushedBatches;
    uint64_t elidedFlushes;
} PerfAsyncLogStats;

int  PerfAsyncLog_Initialize(int startEnabled);
void PerfAsyncLog_Shutdown(void);
void PerfAsyncLog_SetEnabled(int enabled);
int  PerfAsyncLog_IsEnabled(void);
int  PerfAsyncLog_IsInstalled(void);
void PerfAsyncLog_FlushAll(void);
void PerfAsyncLog_ResetCounters(void);
void PerfAsyncLog_GetStats(PerfAsyncLogStats* outStats);

#ifdef __cplusplus
}
#endif
