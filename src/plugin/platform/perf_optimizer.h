#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int  Perf_Initialize(void);
void Perf_OnGameReady(void);
void Perf_Shutdown(void);
int  Perf_IsReady(void);

void Perf_FrameEnter(void);
void Perf_FrameExit(unsigned long long elapsedUs);
void Perf_ResetStats(void);

int  Perf_SetAffinityMode(const char* mode, char* outBuf, size_t outCap);
int  Perf_SetTimerMode(int enabled, char* outBuf, size_t outCap);
int  Perf_SetPriorityMode(const char* mode, char* outBuf, size_t outCap);
int  Perf_SetAllocMode(int enabled, char* outBuf, size_t outCap);
int  Perf_SetRenderPace(int targetFps, char* outBuf, size_t outCap);
int  Perf_SetWorkerSpin(int spinUs, char* outBuf, size_t outCap);
int  Perf_SetSpeed5Uncap(int enabled, char* outBuf, size_t outCap);
int  Perf_SetSpeed5Vsync(int enabled, char* outBuf, size_t outCap);
int  Perf_SetAsyncLog(int enabled, char* outBuf, size_t outCap);
int  Perf_SetMainUnpin(int enabled, char* outBuf, size_t outCap);
int  Perf_RunSampleProfile(int seconds, char* outBuf, size_t outCap);

void Perf_FormatStatus(char* outBuf, size_t outCap);
void Perf_FormatReport(char* outBuf, size_t outCap);

#ifdef __cplusplus
}
#endif
