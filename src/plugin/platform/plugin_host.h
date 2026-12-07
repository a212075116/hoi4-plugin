#pragma once

#include <stddef.h>
#include "../../../include/hoi4_plugin_sdk.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGIN_HOST_MAX_PLUGINS   32
#define PLUGIN_HOST_MAX_COMMANDS  64
#define PLUGIN_HOST_MAX_EFFECTS   64
#define PLUGIN_HOST_MAX_TRIGGERS  64

enum {
    PLUGIN_STATE_EMPTY    = 0,
    PLUGIN_STATE_LOADING  = 1,
    PLUGIN_STATE_LOADED   = 2,
    PLUGIN_STATE_DISABLED = 3,
    PLUGIN_STATE_REJECTED = 4,
    PLUGIN_STATE_FAULTED  = 5
};

void PluginHost_Initialize(void);
int  PluginHost_RegisterEffectsStep(void);
int  PluginHost_RegisterTriggersStep(void);
int  PluginHost_RegisterConsole(void);
void PluginHost_NotifyGameReady(void);
int  PluginHost_LoadedCount(void);
int  PluginHost_DiscoveredCount(void);

#ifdef HOI4_PLUGIN_HOST_TEST_MODE
typedef struct PluginHostTestBackend {
    const char* gameSha256;
    int (*isCapabilityReady)(const char* name);
    int (*isMultiplayer)(void);
    int (*registerCommand)(const char* name, const char* alias, const char* desc, int argc, void* handler);
    int (*registerEffect)(const char* name, const char* desc, const char* locKey, void* execFn, void* factoryFn, void* tooltipFn, int scopeAny);
    int (*registerTrigger)(int kind, const char* name, const char* desc, const char* locKey, void* evalFn, void* factoryFn, void* tooltipFn, void* valueGetterFn);
    int (*readCamera)(Hoi4CameraStateV1* out);
    int (*readDate)(Hoi4GameDateV1* out);
    int (*setDateText)(const char* text);
    int (*addDate)(int unit, int delta);
    int (*effectParamFixed)(void* self, void* scope, long long* outFixed);
    int (*effectParamText)(void* self, char* dst, int dstCap);
    void (*report)(const char* capability, int available, const char* reason);
    void (*logLine)(const char* line);
} PluginHostTestBackend;

void PluginHost_TestReset(const PluginHostTestBackend* backend, const char* gameRootUtf8);
int  PluginHost_TestLoadDirW(const wchar_t* dirPath);
int  PluginHost_TestInvokeCommand(int slotIndex, int argc, const char* const* argv, char* outMsg, size_t outCap, int* outOk);
void PluginHost_TestInvokeEffect(int slotIndex, void* self, void* scope);
int  PluginHost_TestInvokeTriggerBool(int slotIndex, void* self, void* scope);
long long PluginHost_TestInvokeTriggerValue(int slotIndex, void* self, void* scope, unsigned int mask);
int  PluginHost_TestGetPluginState(int pluginIndex, char* idOut, size_t idCap, char* reasonOut, size_t reasonCap);
void PluginHost_TestFormatPluginsCommand(const char* arg, char* out, size_t outCap);
const Hoi4HostApiV1* PluginHost_TestGetHostApi(void);
#endif

#ifdef __cplusplus
}
#endif
