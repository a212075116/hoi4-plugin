#pragma once

#include <stddef.h>
#include <stdint.h>
#include "../../../include/hoi4_plugin_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

int  Defines_Initialize(void);
int  Defines_IsReady(void);
void Defines_TickSync(void);

int  Defines_GetStats(Hoi4DefineStatsV1* outStats);
int  Defines_Describe(const char* name, int index, Hoi4DefineInfoV1* outInfo, char* outFormatted, size_t outFormattedCap, char* outDefault, size_t outDefaultCap);
int  Defines_ReadFixed(const char* name, int index, int64_t* outFixed);
int  Defines_WriteFixed(const char* name, int index, int64_t valueFixed, char* outDiag, size_t outDiagCap);
int  Defines_WriteText(const char* name, int index, const char* valueText, char* outDiag, size_t outDiagCap);
int  Defines_AddFixed(const char* name, int index, int64_t deltaFixed, int64_t* outNewFixed, char* outDiag, size_t outDiagCap);
int  Defines_Reset(const char* name, int index, char* outDiag, size_t outDiagCap);
int  Defines_ResetAll(int* outResetCount);

int  Defines_Search(const char* keyword, const char* groupFilter, int onlyCold, char* outBuf, size_t outCap, int maxRows);
int  Defines_ExportColdReport(const char* optionalPath, uint32_t* outColdCount, char* outActualPath, size_t outActualCap);

const char* Defines_TypeName(uint32_t type);
const char* Defines_HotnessName(uint32_t hotness);

#ifdef __cplusplus
}
#endif
