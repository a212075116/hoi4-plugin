#pragma once

#include "../../../include/hoi4_plugin_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

Hoi4Status WorldRead_ReadSummary(Hoi4WorldSummaryV1* outSummary);
Hoi4Status WorldRead_FindCountryByTag(const char* tag, uint32_t* outCountryId);
Hoi4Status WorldRead_ReadCountry(uint32_t countryId, Hoi4CountrySnapshotV1* outCountry);

#ifdef __cplusplus
}
#endif
