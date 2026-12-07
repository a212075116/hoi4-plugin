#pragma once

#include <stddef.h>
#include "../../../include/hoi4_plugin_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGIN_HOST_MAX_PLUGINS   256
#define PLUGIN_HOST_MAX_COMMANDS  4096
#define PLUGIN_HOST_MAX_EFFECTS   4096
#define PLUGIN_HOST_MAX_TRIGGERS  4096

enum {
    PLUGIN_STATE_EMPTY    = 0,
    PLUGIN_STATE_LOADING  = 1,
    PLUGIN_STATE_LOADED   = 2,
    PLUGIN_STATE_DISABLED = 3,
    PLUGIN_STATE_REJECTED = 4,
    PLUGIN_STATE_FAULTED  = 5,
    PLUGIN_STATE_BUILTIN  = 6
};

void PluginHost_Initialize(void);
int  PluginHost_RegisterBuiltin(const char* label, Hoi4SubPluginInitFn initFn);
int  PluginHost_RegisterEffectsStep(void);
int  PluginHost_RegisterTriggersStep(void);
int  PluginHost_RegisterConsole(void);
void PluginHost_NotifyGameReady(void);
void PluginHost_RecordFrameSample(unsigned long long elapsedUs);
int  PluginHost_LoadedCount(void);
int  PluginHost_DiscoveredCount(void);

#ifdef HOI4_PLUGIN_HOST_TEST_MODE
typedef struct PluginHostTestBlockInfo {
    void* container;
    const char* varName;
    int hasIndex;
    int index;
    int isCount;
    long long rhsFixed;
    int compareToken;
} PluginHostTestBlockInfo;

typedef struct PluginHostTestBackend {
    const char* gameSha256;
    int (*isCapabilityReady)(const char* name);
    int (*isMultiplayer)(void);
    int (*registerCommand)(const char* name, const char* alias, const char* desc, int argc, void* handler);
    int (*registerEffect)(int kind, const char* name, const char* desc, const char* locKey, void* execFn, void* factoryFn, void* tooltipFn, int scopeAny);
    int (*registerTrigger)(int kind, const char* name, const char* desc, const char* locKey, void* evalFn, void* factoryFn, void* tooltipFn, void* valueGetterFn);
    int (*readCamera)(Hoi4CameraStateV1* out);
    int (*readDate)(Hoi4GameDateV1* out);
    int (*setDateText)(const char* text);
    int (*addDate)(int unit, int delta);
    int (*effectParamFixed)(void* self, void* scope, long long* outFixed);
    int (*effectParamText)(void* self, char* dst, int dstCap);
    int (*readScalar)(void* container, const char* name, long long* outRaw);
    int (*writeScalar)(void* container, const char* name, long long raw);
    int (*readArrayLen)(void* container, const char* name, int* outLen);
    int (*readArrayElem)(void* container, const char* name, int index, long long* outRaw);
    int (*runArrayOp)(void* container, const char* name, int op, int index, int indexed, long long rhs);
    Hoi4Status (*readWorldSummary)(Hoi4WorldSummaryV1* out);
    Hoi4Status (*readCountry)(uint32_t countryId, Hoi4CountrySnapshotV1* out);
    Hoi4Status (*findCountryByTag)(const char* tag, uint32_t* outId);
    void (*report)(const char* capability, int available, const char* reason);
    void (*logLine)(const char* line);
} PluginHostTestBackend;

void PluginHost_TestReset(const PluginHostTestBackend* backend, const char* gameRootUtf8);
int  PluginHost_TestLoadDirW(const wchar_t* dirPath);
int  PluginHost_TestInvokeCommand(int slotIndex, int argc, const char* const* argv, char* outMsg, size_t outCap, int* outOk);
void PluginHost_TestInvokeEffect(int slotIndex, void* self, void* scope);
void PluginHost_TestInvokeBlockEffect(int slotIndex, const PluginHostTestBlockInfo* info, void* scope);
int  PluginHost_TestInvokeTriggerBool(int slotIndex, void* self, void* scope);
long long PluginHost_TestInvokeTriggerValue(int slotIndex, void* self, void* scope, unsigned int mask);
int  PluginHost_TestInvokeTriggerVar(int slotIndex, const PluginHostTestBlockInfo* info, void* scope, unsigned int mask, long long* outLeft);
int  PluginHost_TestGetPluginState(int pluginIndex, char* idOut, size_t idCap, char* reasonOut, size_t reasonCap);
void PluginHost_TestFormatPluginsCommand(const char* arg, char* out, size_t outCap);
void PluginHost_TestFormatProfCommand(const char* arg, char* out, size_t outCap);
const Hoi4HostApiV1* PluginHost_TestGetHostApi(void);
#endif

#ifdef __cplusplus
}
#endif
