#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "plugin_host.h"
#include "../../version.h"

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
#include "../adapter/native_adapter.h"
#include "../SDK_RVA/common/plugin_log.h"
#include "../SDK_RVA/console/console_cmd.h"
#include "../SDK_RVA/effect/effect_reg.h"
#include "../SDK_RVA/trigger/trigger_reg.h"
#include "../SDK_RVA/gamedate/gamedate.h"
#include "../SDK_RVA/camera/camera_height.h"
#endif

#define PH_NAME_MAX        64
#define PH_DESC_MAX        160
#define PH_REASON_MAX      96
#define PH_DISABLED_MAX    64
#define PH_PATH_MAX        1024
#define PH_CMD_REPLY_MAX   512
#define PH_CMD_ARG_MAX     256

enum {
    PH_PHASE_IDLE = 0,
    PH_PHASE_INIT = 1,
    PH_PHASE_EFFECTS = 2,
    PH_PHASE_TRIGGERS = 3,
    PH_PHASE_CONSOLE = 4,
    PH_PHASE_RUNNING = 5
};

enum {
    PH_SLOT_FREE = 0,
    PH_SLOT_QUEUED = 1,
    PH_SLOT_ACTIVE = 2,
    PH_SLOT_FAILED = 3
};

struct Hoi4PluginOpaque {
    int index;
    int state;
    HMODULE module;
    char fileName[PH_NAME_MAX];
    char id[PH_NAME_MAX];
    char name[PH_NAME_MAX];
    char version[32];
    char author[PH_NAME_MAX];
    char reason[PH_REASON_MAX];
    uint32_t flags;
    void* userData;
    void (HOI4_CALL *onEffectsReady)(Hoi4PluginHandle, void*);
    void (HOI4_CALL *onTriggersReady)(Hoi4PluginHandle, void*);
    void (HOI4_CALL *onConsoleReady)(Hoi4PluginHandle, void*);
    void (HOI4_CALL *onGameReady)(Hoi4PluginHandle, void*);
    void (HOI4_CALL *onShutdown)(Hoi4PluginHandle, void*);
    int commandCount;
    int effectCount;
    int triggerCount;
    volatile LONG mpWarned;
};

typedef struct HostCommandSlot {
    int state;
    int pluginIndex;
    char name[PH_NAME_MAX];
    char alias[PH_NAME_MAX];
    char desc[PH_DESC_MAX];
    int argCount;
    char argNames[HOI4_CMD_MAX_ARGS][32];
    uint32_t flags;
    void* userData;
    Hoi4CommandFn handler;
} HostCommandSlot;

typedef struct HostEffectSlot {
    int state;
    int pluginIndex;
    char name[PH_NAME_MAX];
    char desc[PH_DESC_MAX];
    char locKey[PH_NAME_MAX];
    uint32_t flags;
    void* userData;
    Hoi4EffectFn exec;
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    EffectDef def;
#endif
} HostEffectSlot;

typedef struct HostTriggerSlot {
    int state;
    int pluginIndex;
    uint32_t kind;
    char name[PH_NAME_MAX];
    char desc[PH_DESC_MAX];
    char locKey[PH_NAME_MAX];
    uint32_t flags;
    void* userData;
    Hoi4TriggerBoolFn evalBool;
    Hoi4TriggerValueFn evalValue;
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    TriggerDef def;
#endif
} HostTriggerSlot;

typedef struct DisabledList {
    char entries[PH_DISABLED_MAX][PH_NAME_MAX];
    int count;
} DisabledList;

static SRWLOCK g_hostLock = SRWLOCK_INIT;
static struct Hoi4PluginOpaque g_plugins[PLUGIN_HOST_MAX_PLUGINS];
static int g_pluginCount = 0;
static HostCommandSlot g_commands[PLUGIN_HOST_MAX_COMMANDS];
static HostEffectSlot g_effects[PLUGIN_HOST_MAX_EFFECTS];
static HostTriggerSlot g_triggers[PLUGIN_HOST_MAX_TRIGGERS];
static int g_phase = PH_PHASE_IDLE;
static int g_initialized = 0;
static int g_effectsDone = 0;
static int g_triggersDone = 0;
static int g_consoleDone = 0;
static int g_gameReadyDone = 0;
static char g_gameRootUtf8[PH_PATH_MAX];
static char g_pluginsDirUtf8[PH_PATH_MAX];
static char g_seenFiles[PLUGIN_HOST_MAX_PLUGINS * 2][PH_NAME_MAX];
static int g_seenFileCount = 0;

#ifdef HOI4_PLUGIN_HOST_TEST_MODE
static PluginHostTestBackend g_testBackend;
#endif

static const char* const kBuiltinEffects[] = {
    "set_camera_height", "add_camera_height",
    "set_camera_height_lowerlimit", "set_camera_height_upperlimit",
    "set_game_date", "add_time_for_years", "add_time_for_months",
    "add_time_for_days", "add_time_for_hours",
    "set_variable64", "add_to_variable64", "modulo_variable64",
    "round_variable64", "clamp_variable64", "clamp_variable64_max",
    "log_variable64",
    "create_array64", "append_array64", "insert_array64", "erase_array64",
    "clear_array64", "resize_array64", "set_array_element64",
    "set_array_element_native", "recover_array64", "log_array64"
};

static const char* const kBuiltinTriggers[] = {
    "plugin_trigger_true", "plugin_trigger_false", "plugin_trigger_scope",
    "plugin_value_half", "plugin_check_variable64", "check_array64",
    "hoi4_plugin_host_ready"
};

static const char* const kBuiltinCommands[] = {
    "setcamheight", "sch",
    "setcameraheight_lowerlimit", "schll",
    "setcameraheight_upperlimit", "schul",
    "plugin_camera_read",
    "setgamedate", "sgd",
    "addtimeforyears", "atfy",
    "addtimeformonths", "atfm",
    "addtimefordays", "atfd",
    "addtimeforhours", "atfh",
    "loadgame", "debugconsole", "plugin_script_bindings",
    "achievementcompat", "achcompat",
    "achievementstatus", "achstatus",
    "achievementsource", "achsource",
    "achievementui", "achui",
#if defined(_DEBUG) || defined(HOI4_PLUGIN_ENABLE_DEV_TOOLS)
    "crashme", "crm", "crashme_main", "crmm",
#endif
    "plugins"
};

static void HostLogV(const char* fmt, va_list ap)
{
    char line[1024];
    if (_vsnprintf_s(line, sizeof(line), _TRUNCATE, fmt, ap) < 0) return;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.logLine != NULL) g_testBackend.logLine(line);
#else
    Plugin_Log("%s", line);
#endif
}

static void HostLog(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    HostLogV(fmt, ap);
    va_end(ap);
}

static void HostReport(const char* capability, int available, const char* reason)
{
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.report != NULL) g_testBackend.report(capability, available, reason);
#else
    NativeAdapter_Report(capability, available, reason);
#endif
}

static int HostIsMultiplayer(void)
{
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return g_testBackend.isMultiplayer != NULL ? g_testBackend.isMultiplayer() : 0;
#else
    return NativeAdapter_IsMultiplayer();
#endif
}

static int HostIsCapabilityReady(const char* name)
{
    if (name == NULL || name[0] == 0) return 0;
    if (strcmp(name, "platform") == 0) return 1;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return g_testBackend.isCapabilityReady != NULL ? g_testBackend.isCapabilityReady(name) : 1;
#else
    return NativeAdapter_GroupReadyByName(name);
#endif
}

static int AsciiEqualNoCase(const char* a, const char* b)
{
    size_t i = 0;
    if (a == NULL || b == NULL) return 0;
    for (;;) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return 0;
        if (ca == 0) return 1;
        ++i;
    }
}

static int WideToUtf8(const wchar_t* src, char* dst, size_t dstCap)
{
    int written;
    if (dst == NULL || dstCap == 0) return 0;
    dst[0] = 0;
    if (src == NULL || src[0] == 0) return 0;
    written = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)dstCap, NULL, NULL);
    if (written <= 0) {
        dst[0] = 0;
        return 0;
    }
    return written - 1;
}

static void CopyStrSafe(char* dst, size_t cap, const char* src)
{
    if (dst == NULL || cap == 0) return;
    dst[0] = 0;
    if (src == NULL) return;
    strncpy_s(dst, cap, src, _TRUNCATE);
}

static int IsValidIdentifier(const char* s, size_t maxLen)
{
    size_t i;
    if (s == NULL || s[0] == 0) return 0;
    if (!(s[0] >= 'a' && s[0] <= 'z')) return 0;
    for (i = 0; s[i] != 0; ++i) {
        char c = s[i];
        if (i >= maxLen) return 0;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

static int IsValidScriptName(const char* s)
{
    size_t i;
    if (s == NULL || s[0] == 0) return 0;
    if (!(s[0] == '_' || (s[0] >= 'a' && s[0] <= 'z'))) return 0;
    for (i = 0; s[i] != 0; ++i) {
        char c = s[i];
        if (i >= PH_NAME_MAX - 1) return 0;
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) return 0;
    }
    return 1;
}

static int IsValidCommandName(const char* s)
{
    size_t i;
    if (s == NULL || s[0] == 0) return 0;
    for (i = 0; s[i] != 0; ++i) {
        char c = s[i];
        if (i >= 47) return 0;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
              || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-')) return 0;
    }
    return 1;
}

static int IsPluginHandleValidLocked(Hoi4PluginHandle self, int allowLoading)
{
    int idx;
    if (self == NULL) return -1;
    idx = (int)(self - &g_plugins[0]);
    if (idx < 0 || idx >= g_pluginCount || &g_plugins[idx] != self) return -1;
    if (g_plugins[idx].state == PLUGIN_STATE_LOADED) return idx;
    if (allowLoading && g_plugins[idx].state == PLUGIN_STATE_LOADING) return idx;
    return -1;
}

static void MarkPluginFaulted(int pluginIndex, DWORD code, const char* where)
{
    char idCopy[PH_NAME_MAX];
    char reason[PH_REASON_MAX];
    if (pluginIndex < 0 || pluginIndex >= PLUGIN_HOST_MAX_PLUGINS) return;
    _snprintf_s(reason, sizeof(reason), _TRUNCATE, "EXCEPTION_0x%08lX_%s", (unsigned long)code, where ? where : "CALL");
    AcquireSRWLockExclusive(&g_hostLock);
    g_plugins[pluginIndex].state = PLUGIN_STATE_FAULTED;
    CopyStrSafe(g_plugins[pluginIndex].reason, sizeof(g_plugins[pluginIndex].reason), reason);
    CopyStrSafe(idCopy, sizeof(idCopy),
        g_plugins[pluginIndex].id[0] ? g_plugins[pluginIndex].id : g_plugins[pluginIndex].fileName);
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] plugin faulted id=%s reason=%s", idCopy, reason);
    {
        char cap[128];
        _snprintf_s(cap, sizeof(cap), _TRUNCATE, "platform.subplugin.%s", idCopy);
        HostReport(cap, 0, reason);
    }
}

static int IsDisabledInList(const DisabledList* list, const char* key)
{
    int i;
    if (list == NULL || key == NULL || key[0] == 0) return 0;
    for (i = 0; i < list->count; ++i) {
        if (AsciiEqualNoCase(list->entries[i], key)) return 1;
    }
    return 0;
}

static char* TrimSpaces(char* s)
{
    char* end;
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n')) --end;
    *end = 0;
    return s;
}

static void ParseDisabledIni(const wchar_t* dirPath, DisabledList* out)
{
    wchar_t iniPath[PH_PATH_MAX];
    HANDLE file;
    DWORD fileSize, bytesRead = 0;
    char* buf;
    char* line;
    char* next = NULL;
    int inDisabled = 0;

    if (out == NULL) return;
    out->count = 0;
    if (dirPath == NULL || dirPath[0] == 0) return;
    if (_snwprintf_s(iniPath, _countof(iniPath), _TRUNCATE, L"%s\\plugins.ini", dirPath) < 0) return;

    file = CreateFileW(iniPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    fileSize = GetFileSize(file, NULL);
    if (fileSize == INVALID_FILE_SIZE || fileSize == 0 || fileSize > 65536) {
        CloseHandle(file);
        return;
    }
    buf = (char*)HeapAlloc(GetProcessHeap(), 0, (size_t)fileSize + 1);
    if (buf == NULL) {
        CloseHandle(file);
        return;
    }
    if (!ReadFile(file, buf, fileSize, &bytesRead, NULL)) {
        HeapFree(GetProcessHeap(), 0, buf);
        CloseHandle(file);
        return;
    }
    CloseHandle(file);
    buf[bytesRead] = 0;

    line = strtok_s(buf, "\n", &next);
    while (line != NULL) {
        char* t = TrimSpaces(line);
        if (t[0] == 0 || t[0] == ';' || t[0] == '#') {
            line = strtok_s(NULL, "\n", &next);
            continue;
        }
        if (t[0] == '[') {
            char* close = strchr(t, ']');
            if (close != NULL) {
                *close = 0;
                inDisabled = AsciiEqualNoCase(TrimSpaces(t + 1), "disabled");
            }
        } else if (inDisabled && out->count < PH_DISABLED_MAX) {
            char* eq = strchr(t, '=');
            if (eq != NULL) {
                char* key;
                char* val;
                *eq = 0;
                key = TrimSpaces(t);
                val = TrimSpaces(eq + 1);
                if (key[0] != 0 && (strcmp(val, "1") == 0 || AsciiEqualNoCase(val, "true") || AsciiEqualNoCase(val, "yes"))) {
                    CopyStrSafe(out->entries[out->count], sizeof(out->entries[out->count]), key);
                    ++out->count;
                }
            }
        }
        line = strtok_s(NULL, "\n", &next);
    }
    HeapFree(GetProcessHeap(), 0, buf);
}

static int CommandNameExistsLocked(const char* name)
{
    size_t i;
    int s;
    for (i = 0; i < sizeof(kBuiltinCommands) / sizeof(kBuiltinCommands[0]); ++i) {
        if (AsciiEqualNoCase(kBuiltinCommands[i], name)) return 1;
    }
    for (s = 0; s < PLUGIN_HOST_MAX_COMMANDS; ++s) {
        if (g_commands[s].state == PH_SLOT_FREE || g_commands[s].state == PH_SLOT_FAILED) continue;
        if (AsciiEqualNoCase(g_commands[s].name, name)) return 1;
        if (g_commands[s].alias[0] != 0 && AsciiEqualNoCase(g_commands[s].alias, name)) return 1;
    }
    return 0;
}

static int EffectNameExistsLocked(const char* name)
{
    size_t i;
    int s;
    for (i = 0; i < sizeof(kBuiltinEffects) / sizeof(kBuiltinEffects[0]); ++i) {
        if (strcmp(kBuiltinEffects[i], name) == 0) return 1;
    }
    for (s = 0; s < PLUGIN_HOST_MAX_EFFECTS; ++s) {
        if (g_effects[s].state == PH_SLOT_FREE || g_effects[s].state == PH_SLOT_FAILED) continue;
        if (strcmp(g_effects[s].name, name) == 0) return 1;
    }
    return 0;
}

static int TriggerNameExistsLocked(const char* name)
{
    size_t i;
    int s;
    for (i = 0; i < sizeof(kBuiltinTriggers) / sizeof(kBuiltinTriggers[0]); ++i) {
        if (strcmp(kBuiltinTriggers[i], name) == 0) return 1;
    }
    for (s = 0; s < PLUGIN_HOST_MAX_TRIGGERS; ++s) {
        if (g_triggers[s].state == PH_SLOT_FREE || g_triggers[s].state == PH_SLOT_FAILED) continue;
        if (strcmp(g_triggers[s].name, name) == 0) return 1;
    }
    return 0;
}

static int PluginAllowedInCurrentSessionLocked(int pluginIndex, uint32_t regFlags, int isMp)
{
    if (pluginIndex < 0 || pluginIndex >= g_pluginCount) return 0;
    if (g_plugins[pluginIndex].state != PLUGIN_STATE_LOADED) return 0;
    if (isMp == 1) {
        if ((regFlags & HOI4_REG_FLAG_ALLOW_MP) == 0 && (g_plugins[pluginIndex].flags & HOI4_PLUGIN_FLAG_MP_SAFE) == 0) {
            return 0;
        }
    }
    return 1;
}

static int DispatchCmdInternal(int slotIndex, int argc, const char* const* argv, char* replyBuf, size_t replyCap, int* outOk)
{
    Hoi4CommandFn handler = NULL;
    void* userData = NULL;
    int pluginIndex = -1;
    uint32_t flags = 0;
    int isMp;
    Hoi4CommandCall call;
    Hoi4Status st = HOI4_ERR_INTERNAL;
    DWORD excCode = 0;

    if (replyBuf != NULL && replyCap > 0) replyBuf[0] = 0;
    if (outOk != NULL) *outOk = 0;
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_COMMANDS) return 0;

    isMp = HostIsMultiplayer();
    AcquireSRWLockShared(&g_hostLock);
    if (g_commands[slotIndex].state == PH_SLOT_ACTIVE) {
        pluginIndex = g_commands[slotIndex].pluginIndex;
        flags = g_commands[slotIndex].flags;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex].state == PLUGIN_STATE_LOADED) {
            if (!PluginAllowedInCurrentSessionLocked(pluginIndex, flags, isMp)) {
                ReleaseSRWLockShared(&g_hostLock);
                CopyStrSafe(replyBuf, replyCap, "Command disabled in multiplayer.");
                return 0;
            }
            handler = g_commands[slotIndex].handler;
            userData = g_commands[slotIndex].userData;
        } else if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex].state == PLUGIN_STATE_FAULTED) {
            ReleaseSRWLockShared(&g_hostLock);
            CopyStrSafe(replyBuf, replyCap, "Plugin faulted and disabled.");
            return 0;
        }
    }
    ReleaseSRWLockShared(&g_hostLock);

    if (handler == NULL) {
        CopyStrSafe(replyBuf, replyCap, "Command unavailable.");
        return 0;
    }

    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.argc = argc;
    call.argv = argv;
    call.is_multiplayer = isMp;
    call.reply_buf = replyBuf;
    call.reply_cap = replyCap;

    __try {
        st = handler(&call, userData);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        MarkPluginFaulted(pluginIndex, excCode, "CMD");
        CopyStrSafe(replyBuf, replyCap, "Plugin faulted during command execution.");
        return 0;
    }

    if (replyBuf != NULL && replyCap > 0) replyBuf[replyCap - 1] = 0;
    if (outOk != NULL) *outOk = (st == HOI4_OK) ? 1 : 0;
    if (replyBuf != NULL && replyCap > 0 && replyBuf[0] == 0) {
        CopyStrSafe(replyBuf, replyCap, st == HOI4_OK ? "ok" : "command failed");
    }
    return 1;
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static long long DispatchCmdNative(int slotIndex, CmdResult* out, CmdArgs* args)
{
    char argStorage[HOI4_CMD_MAX_ARGS][PH_CMD_ARG_MAX];
    const char* argv[HOI4_CMD_MAX_ARGS];
    char reply[PH_CMD_REPLY_MAX];
    int argc = 0;
    int i;
    int ok = 0;

    if (out == NULL) return 0;
    ConsoleCmd_InitResult(out);
    if (args != NULL && args->count > 0) {
        int limit = args->count;
        if (limit > (int)HOI4_CMD_MAX_ARGS) limit = (int)HOI4_CMD_MAX_ARGS;
        for (i = 0; i < limit; ++i) {
            argStorage[i][0] = 0;
            if (!ConsoleCmd_GetArg(args, i, argStorage[i], sizeof(argStorage[i]))) break;
            argv[argc++] = argStorage[i];
        }
    }
    reply[0] = 0;
    DispatchCmdInternal(slotIndex, argc, argc > 0 ? argv : NULL, reply, sizeof(reply), &ok);
    out->ok = ok ? 1 : 0;
    ConsoleCmd_SetMessage(out, reply);
    return (long long)out;
}
#endif

static void DispatchEffExec(int slotIndex, void* self, void* scope)
{
    Hoi4EffectFn exec = NULL;
    void* userData = NULL;
    int pluginIndex = -1;
    uint32_t flags = 0;
    int isMp;
    long long fixed = 0;
    char textBuf[128];
    int hasText = 0;
    Hoi4EffectCall call;
    DWORD excCode = 0;

    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return;
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    Effect_FlushPendingTooltip();
#endif

    isMp = HostIsMultiplayer();
    AcquireSRWLockShared(&g_hostLock);
    if (g_effects[slotIndex].state == PH_SLOT_ACTIVE) {
        pluginIndex = g_effects[slotIndex].pluginIndex;
        flags = g_effects[slotIndex].flags;
        if (PluginAllowedInCurrentSessionLocked(pluginIndex, flags, isMp)) {
            exec = g_effects[slotIndex].exec;
            userData = g_effects[slotIndex].userData;
        } else if (pluginIndex >= 0 && pluginIndex < g_pluginCount
                   && g_plugins[pluginIndex].state == PLUGIN_STATE_LOADED && isMp == 1) {
            if (InterlockedCompareExchange(&g_plugins[pluginIndex].mpWarned, 1, 0) == 0) {
                char idCopy[PH_NAME_MAX];
                CopyStrSafe(idCopy, sizeof(idCopy), g_plugins[pluginIndex].id);
                ReleaseSRWLockShared(&g_hostLock);
                HostLog("[platform] effect blocked in multiplayer for plugin=%s", idCopy);
                return;
            }
        }
    }
    ReleaseSRWLockShared(&g_hostLock);

    if (exec == NULL) return;

    textBuf[0] = 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.effectParamFixed != NULL) g_testBackend.effectParamFixed(self, scope, &fixed);
    if (g_testBackend.effectParamText != NULL && g_testBackend.effectParamText(self, textBuf, (int)sizeof(textBuf)) > 0) hasText = 1;
#else
    Effect_ParamFixed(self, scope, &fixed);
    if (NativeAdapter_GroupReady(NG_GAMEDATE) && GameDate_ReadParamText(self, textBuf, (int)sizeof(textBuf)) > 0) hasText = 1;
#endif

    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.raw_scope = scope;
    call.param_fixed = (int64_t)fixed;
    call.param_float = (float)((double)fixed / (double)HOI4_FIXED_SCALE);
    call.has_param_text = hasText;
    call.param_text = textBuf;
    call.is_multiplayer = isMp;

    __try {
        exec(&call, userData);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        MarkPluginFaulted(pluginIndex, excCode, "EFF");
    }
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static void* DispatchEffFactory(int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return NULL;
    return Effect_NewInstance(g_effects[slotIndex].def.vt);
}

static void* DispatchEffTooltip(int slotIndex, void* self, void* out, void* ctx)
{
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return out;
    return Effect_BuildTooltip(self, out, ctx, g_effects[slotIndex].locKey);
}
#endif

static int DispatchTrgBool(int slotIndex, void* self, void* scope)
{
    Hoi4TriggerBoolFn fn = NULL;
    void* userData = NULL;
    int pluginIndex = -1;
    int isMp;
    unsigned int mask = 0;
    Hoi4TriggerCall call;
    int32_t res = 0;
    DWORD excCode = 0;
    (void)self;

    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_TRIGGERS) return 0;
    isMp = HostIsMultiplayer();
    AcquireSRWLockShared(&g_hostLock);
    if (g_triggers[slotIndex].state == PH_SLOT_ACTIVE && g_triggers[slotIndex].kind == HOI4_TRIGGER_BOOL) {
        pluginIndex = g_triggers[slotIndex].pluginIndex;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex].state == PLUGIN_STATE_LOADED) {
            fn = g_triggers[slotIndex].evalBool;
            userData = g_triggers[slotIndex].userData;
        }
    }
    ReleaseSRWLockShared(&g_hostLock);
    if (fn == NULL) return 0;

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    {
        TriggerScopeView view;
        if (Trigger_ScopeView(scope, &view)) mask = view.mask;
    }
#endif
    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.raw_scope = scope;
    call.scope_mask = mask;
    call.is_multiplayer = isMp;

    __try {
        res = fn(&call, userData);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        MarkPluginFaulted(pluginIndex, excCode, "TRG_BOOL");
        return 0;
    }
    return res != 0 ? 1 : 0;
}

static long long DispatchTrgValue(int slotIndex, void* rawScope, unsigned int mask)
{
    Hoi4TriggerValueFn fn = NULL;
    void* userData = NULL;
    int pluginIndex = -1;
    int isMp;
    Hoi4TriggerCall call;
    int64_t res = 0;
    DWORD excCode = 0;

    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_TRIGGERS) return 0;
    isMp = HostIsMultiplayer();
    AcquireSRWLockShared(&g_hostLock);
    if (g_triggers[slotIndex].state == PH_SLOT_ACTIVE && g_triggers[slotIndex].kind == HOI4_TRIGGER_VALUE) {
        pluginIndex = g_triggers[slotIndex].pluginIndex;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex].state == PLUGIN_STATE_LOADED) {
            fn = g_triggers[slotIndex].evalValue;
            userData = g_triggers[slotIndex].userData;
        }
    }
    ReleaseSRWLockShared(&g_hostLock);
    if (fn == NULL) return 0;

    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.raw_scope = rawScope;
    call.scope_mask = mask;
    call.is_multiplayer = isMp;

    __try {
        res = fn(&call, userData);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        MarkPluginFaulted(pluginIndex, excCode, "TRG_VAL");
        return 0;
    }
    return (long long)res;
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static void* DispatchTrgFactory(int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_TRIGGERS) return NULL;
    if (g_triggers[slotIndex].kind == HOI4_TRIGGER_VALUE) {
        return Trigger_NewTypedInstance(&g_triggers[slotIndex].def);
    }
    return Trigger_NewInstance(g_triggers[slotIndex].def.vtStorage + 1);
}

static void* DispatchTrgTooltip(int slotIndex, void* self, void* out, void* ctx, unsigned char inv, int indent)
{
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_TRIGGERS) return out;
    if (g_triggers[slotIndex].kind == HOI4_TRIGGER_VALUE) {
        return Trigger_TypedTooltip(&g_triggers[slotIndex].def, self, out, ctx, inv, indent);
    }
    (void)indent;
    return Trigger_BuildTooltip(self, out, ctx, inv, g_triggers[slotIndex].locKey);
}
#endif

#define PH_REP64(M) \
    M(0)  M(1)  M(2)  M(3)  M(4)  M(5)  M(6)  M(7)  \
    M(8)  M(9)  M(10) M(11) M(12) M(13) M(14) M(15) \
    M(16) M(17) M(18) M(19) M(20) M(21) M(22) M(23) \
    M(24) M(25) M(26) M(27) M(28) M(29) M(30) M(31) \
    M(32) M(33) M(34) M(35) M(36) M(37) M(38) M(39) \
    M(40) M(41) M(42) M(43) M(44) M(45) M(46) M(47) \
    M(48) M(49) M(50) M(51) M(52) M(53) M(54) M(55) \
    M(56) M(57) M(58) M(59) M(60) M(61) M(62) M(63)
#define PH_LIST64(M) \
    M(0),  M(1),  M(2),  M(3),  M(4),  M(5),  M(6),  M(7),  \
    M(8),  M(9),  M(10), M(11), M(12), M(13), M(14), M(15), \
    M(16), M(17), M(18), M(19), M(20), M(21), M(22), M(23), \
    M(24), M(25), M(26), M(27), M(28), M(29), M(30), M(31), \
    M(32), M(33), M(34), M(35), M(36), M(37), M(38), M(39), \
    M(40), M(41), M(42), M(43), M(44), M(45), M(46), M(47), \
    M(48), M(49), M(50), M(51), M(52), M(53), M(54), M(55), \
    M(56), M(57), M(58), M(59), M(60), M(61), M(62), M(63)

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
#define PH_DEF_CMD(N) static long long __fastcall CmdTramp_##N(CmdResult* o, CmdArgs* a) { return DispatchCmdNative(N, o, a); }
PH_REP64(PH_DEF_CMD)
#define PH_REF_CMD(N) CmdTramp_##N
static const CmdHandlerFn kCmdTrampolines[PLUGIN_HOST_MAX_COMMANDS] = { PH_LIST64(PH_REF_CMD) };

#define PH_DEF_EFF(N) \
    static void __fastcall EffExecTramp_##N(void* s, void* c) { DispatchEffExec(N, s, c); } \
    static void* __fastcall EffFacTramp_##N(void) { return DispatchEffFactory(N); } \
    static void* __fastcall EffTipTramp_##N(void* s, void* o, void* c) { return DispatchEffTooltip(N, s, o, c); }
PH_REP64(PH_DEF_EFF)
#define PH_REF_EFF_EXEC(N) EffExecTramp_##N
#define PH_REF_EFF_FAC(N)  EffFacTramp_##N
#define PH_REF_EFF_TIP(N)  EffTipTramp_##N
static const EffectExecFn kEffExecTramps[PLUGIN_HOST_MAX_EFFECTS] = { PH_LIST64(PH_REF_EFF_EXEC) };
static void* (*const kEffFacTramps[PLUGIN_HOST_MAX_EFFECTS])(void) = { PH_LIST64(PH_REF_EFF_FAC) };
static void* (*const kEffTipTramps[PLUGIN_HOST_MAX_EFFECTS])(void*, void*, void*) = { PH_LIST64(PH_REF_EFF_TIP) };

#define PH_DEF_TRG(N) \
    static int __fastcall TrgPredTramp_##N(void* s, void* c) { return DispatchTrgBool(N, s, c); } \
    static long long __fastcall TrgValTramp_##N(void* s, const TriggerScopeView* sv) { (void)s; return DispatchTrgValue(N, sv ? sv->nativeContext : NULL, sv ? sv->mask : 0u); } \
    static long long* __fastcall TrgValGetTramp_##N(void* s, long long* out, void* c) { TriggerScopeView sv; *out = Trigger_ScopeView(c, &sv) ? TrgValTramp_##N(s, &sv) : 0; return out; } \
    static unsigned char __fastcall TrgEvalTramp_##N(void* s, void* c) { return g_triggers[N].kind == HOI4_TRIGGER_VALUE ? Trigger_EvaluateValue(s, c, TrgValTramp_##N) : Trigger_EvaluateBool(s, c, TrgPredTramp_##N); } \
    static void* __fastcall TrgFacTramp_##N(void) { return DispatchTrgFactory(N); } \
    static void* __fastcall TrgTipTramp_##N(void* s, void* o, void* c, unsigned char inv, int ind) { return DispatchTrgTooltip(N, s, o, c, inv, ind); }
PH_REP64(PH_DEF_TRG)
#define PH_REF_TRG_EVAL(N) TrgEvalTramp_##N
#define PH_REF_TRG_FAC(N)  TrgFacTramp_##N
#define PH_REF_TRG_TIP(N)  TrgTipTramp_##N
#define PH_REF_TRG_VG(N)   TrgValGetTramp_##N
static const TriggerEvalFn kTrgEvalTramps[PLUGIN_HOST_MAX_TRIGGERS] = { PH_LIST64(PH_REF_TRG_EVAL) };
static void* (__fastcall *const kTrgFacTramps[PLUGIN_HOST_MAX_TRIGGERS])(void) = { PH_LIST64(PH_REF_TRG_FAC) };
static const TriggerTooltipFn kTrgTipTramps[PLUGIN_HOST_MAX_TRIGGERS] = { PH_LIST64(PH_REF_TRG_TIP) };
static void* const kTrgValGetTramps[PLUGIN_HOST_MAX_TRIGGERS] = { PH_LIST64(PH_REF_TRG_VG) };
#endif

static int CommitEffectSlot(int slotIndex)
{
    int ok = 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    HostEffectSlot* slot = &g_effects[slotIndex];
    if (g_testBackend.registerEffect != NULL) {
        ok = g_testBackend.registerEffect(slot->name, slot->desc, slot->locKey,
            (void*)slot->exec, (void*)(uintptr_t)(slotIndex + 1), (void*)(uintptr_t)(slotIndex + 1),
            (slot->flags & HOI4_REG_FLAG_SCOPE_ANY) ? 1 : 0);
    } else {
        ok = 1;
    }
#else
    HostEffectSlot* slot = &g_effects[slotIndex];
    memset(&slot->def, 0, sizeof(slot->def));
    slot->def.name = slot->name;
    slot->def.desc = slot->desc;
    slot->def.locKey = slot->locKey;
    slot->def.exec = kEffExecTramps[slotIndex];
    slot->def.factory = kEffFacTramps[slotIndex];
    slot->def.tooltip = kEffTipTramps[slotIndex];
    if (slot->flags & HOI4_REG_FLAG_SCOPE_ANY) slot->def.supportedScopes = Effect_ScopeAny;
    ok = Effect_RegistryRegisterChecked(&slot->def);
#endif
    AcquireSRWLockExclusive(&g_hostLock);
    g_effects[slotIndex].state = ok ? PH_SLOT_ACTIVE : PH_SLOT_FAILED;
    if (ok && g_effects[slotIndex].pluginIndex >= 0 && g_effects[slotIndex].pluginIndex < g_pluginCount) {
        ++g_plugins[g_effects[slotIndex].pluginIndex].effectCount;
    }
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] effect %s -> %s", g_effects[slotIndex].name, ok ? "OK" : "FAILED");
    return ok;
}

static int CommitTriggerSlot(int slotIndex)
{
    int ok = 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    HostTriggerSlot* slot = &g_triggers[slotIndex];
    if (g_testBackend.registerTrigger != NULL) {
        ok = g_testBackend.registerTrigger((int)slot->kind, slot->name, slot->desc, slot->locKey,
            slot->kind == HOI4_TRIGGER_VALUE ? (void*)slot->evalValue : (void*)slot->evalBool,
            (void*)(uintptr_t)(slotIndex + 1), (void*)(uintptr_t)(slotIndex + 1),
            slot->kind == HOI4_TRIGGER_VALUE ? (void*)slot->evalValue : NULL);
    } else {
        ok = 1;
    }
#else
    HostTriggerSlot* slot = &g_triggers[slotIndex];
    memset(&slot->def, 0, sizeof(slot->def));
    slot->def.name = slot->name;
    slot->def.desc = slot->desc;
    slot->def.locKey = slot->locKey;
    slot->def.eval = kTrgEvalTramps[slotIndex];
    slot->def.factory = kTrgFacTramps[slotIndex];
    slot->def.tooltip = kTrgTipTramps[slotIndex];
    if (slot->kind == HOI4_TRIGGER_VALUE) {
        slot->def.parameterTemplate = TRG_TEMPLATE_VALUE;
        slot->def.valueGetter = kTrgValGetTramps[slotIndex];
    } else {
        slot->def.parameterTemplate = TRG_TEMPLATE_BOOL;
    }
    ok = Trigger_RegistryRegister(&slot->def);
#endif
    AcquireSRWLockExclusive(&g_hostLock);
    g_triggers[slotIndex].state = ok ? PH_SLOT_ACTIVE : PH_SLOT_FAILED;
    if (ok && g_triggers[slotIndex].pluginIndex >= 0 && g_triggers[slotIndex].pluginIndex < g_pluginCount) {
        ++g_plugins[g_triggers[slotIndex].pluginIndex].triggerCount;
    }
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] trigger %s (kind=%u) -> %s", g_triggers[slotIndex].name, g_triggers[slotIndex].kind, ok ? "OK" : "FAILED");
    return ok;
}

static int CommitCommandSlot(int slotIndex)
{
    int ok = 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    HostCommandSlot* slot = &g_commands[slotIndex];
    if (g_testBackend.registerCommand != NULL) {
        ok = g_testBackend.registerCommand(slot->name, slot->alias[0] ? slot->alias : NULL,
            slot->desc, slot->argCount, (void*)slot->handler);
    } else {
        ok = 1;
    }
#else
    HostCommandSlot* slot = &g_commands[slotIndex];
    CmdDef def;
    int i;
    memset(&def, 0, sizeof(def));
    def.name = slot->name;
    def.alias = slot->alias[0] ? slot->alias : NULL;
    def.description = slot->desc;
    def.argCount = slot->argCount;
    for (i = 0; i < slot->argCount && i < (int)HOI4_CMD_MAX_ARGS; ++i) {
        def.argNames[i] = slot->argNames[i][0] ? slot->argNames[i] : "<arg>";
    }
    def.handler = kCmdTrampolines[slotIndex];
    ok = ConsoleCmd_RegisterAll(&def, 1) == 1;
#endif
    AcquireSRWLockExclusive(&g_hostLock);
    g_commands[slotIndex].state = ok ? PH_SLOT_ACTIVE : PH_SLOT_FAILED;
    if (ok && g_commands[slotIndex].pluginIndex >= 0 && g_commands[slotIndex].pluginIndex < g_pluginCount) {
        ++g_plugins[g_commands[slotIndex].pluginIndex].commandCount;
    }
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] command %s -> %s", g_commands[slotIndex].name, ok ? "OK" : "FAILED");
    return ok;
}

static int32_t HOI4_CALL Api_IsCapabilityReady(const char* name)
{
    return HostIsCapabilityReady(name);
}

static int32_t HOI4_CALL Api_IsMultiplayer(void)
{
    return HostIsMultiplayer();
}

static void HOI4_CALL Api_LogMessage(Hoi4PluginHandle self, int32_t level, const char* message)
{
    const char* lvl = "INFO";
    char tag[PH_NAME_MAX];
    if (message == NULL) return;
    if (level <= HOI4_LOG_DEBUG) lvl = "DBG";
    else if (level == HOI4_LOG_WARN) lvl = "WARN";
    else if (level >= HOI4_LOG_ERROR) lvl = "ERR";
    CopyStrSafe(tag, sizeof(tag), "subplugin");
    AcquireSRWLockShared(&g_hostLock);
    {
        int idx = IsPluginHandleValidLocked(self, 1);
        if (idx >= 0) {
            CopyStrSafe(tag, sizeof(tag), g_plugins[idx].id[0] ? g_plugins[idx].id : g_plugins[idx].fileName);
        }
    }
    ReleaseSRWLockShared(&g_hostLock);
    HostLog("[sub:%s][%s] %s", tag, lvl, message);
}

static Hoi4Status HOI4_CALL Api_RegisterCommand(Hoi4PluginHandle self, const Hoi4CommandDesc* desc)
{
    int pluginIdx;
    int slotIdx = -1;
    int phaseNow;
    uint32_t i;

    if (desc == NULL || desc->struct_size != sizeof(Hoi4CommandDesc)) return HOI4_ERR_INVALID_ARG;
    if (!IsValidCommandName(desc->name) || desc->handler == NULL || desc->description == NULL || desc->description[0] == 0) {
        return HOI4_ERR_INVALID_NAME;
    }
    if (desc->alias != NULL && desc->alias[0] != 0) {
        if (!IsValidCommandName(desc->alias) || AsciiEqualNoCase(desc->name, desc->alias)) return HOI4_ERR_INVALID_NAME;
    }
    if (desc->arg_count > HOI4_CMD_MAX_ARGS) return HOI4_ERR_INVALID_ARG;

    AcquireSRWLockExclusive(&g_hostLock);
    pluginIdx = IsPluginHandleValidLocked(self, 1);
    phaseNow = g_phase;
    if (pluginIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_INVALID_ARG;
    }
    if (g_consoleDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_WRONG_PHASE;
    }
    if (CommandNameExistsLocked(desc->name)
        || (desc->alias != NULL && desc->alias[0] != 0 && CommandNameExistsLocked(desc->alias))) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_DUPLICATE_NAME;
    }
    for (i = 0; i < PLUGIN_HOST_MAX_COMMANDS; ++i) {
        if (g_commands[i].state == PH_SLOT_FREE) {
            slotIdx = (int)i;
            break;
        }
    }
    if (slotIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    memset(&g_commands[slotIdx], 0, sizeof(g_commands[slotIdx]));
    g_commands[slotIdx].state = PH_SLOT_QUEUED;
    g_commands[slotIdx].pluginIndex = pluginIdx;
    CopyStrSafe(g_commands[slotIdx].name, sizeof(g_commands[slotIdx].name), desc->name);
    if (desc->alias != NULL) CopyStrSafe(g_commands[slotIdx].alias, sizeof(g_commands[slotIdx].alias), desc->alias);
    CopyStrSafe(g_commands[slotIdx].desc, sizeof(g_commands[slotIdx].desc), desc->description);
    g_commands[slotIdx].argCount = (int)desc->arg_count;
    for (i = 0; i < desc->arg_count; ++i) {
        CopyStrSafe(g_commands[slotIdx].argNames[i], sizeof(g_commands[slotIdx].argNames[i]),
            (desc->arg_names[i] != NULL && desc->arg_names[i][0] != 0) ? desc->arg_names[i] : "<arg>");
    }
    g_commands[slotIdx].flags = desc->flags;
    g_commands[slotIdx].userData = desc->user_data;
    g_commands[slotIdx].handler = desc->handler;
    ReleaseSRWLockExclusive(&g_hostLock);

    if (phaseNow == PH_PHASE_CONSOLE) {
        return CommitCommandSlot(slotIdx) ? HOI4_OK : HOI4_ERR_INTERNAL;
    }
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL Api_RegisterEffect(Hoi4PluginHandle self, const Hoi4EffectDesc* desc)
{
    int pluginIdx;
    int slotIdx = -1;
    int phaseNow;
    int i;

    if (desc == NULL || desc->struct_size != sizeof(Hoi4EffectDesc)) return HOI4_ERR_INVALID_ARG;
    if (!IsValidScriptName(desc->name) || desc->exec == NULL || desc->description == NULL || desc->description[0] == 0) {
        return HOI4_ERR_INVALID_NAME;
    }

    AcquireSRWLockExclusive(&g_hostLock);
    pluginIdx = IsPluginHandleValidLocked(self, 1);
    phaseNow = g_phase;
    if (pluginIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_INVALID_ARG;
    }
    if (g_effectsDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_WRONG_PHASE;
    }
    if (EffectNameExistsLocked(desc->name)) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_DUPLICATE_NAME;
    }
    for (i = 0; i < PLUGIN_HOST_MAX_EFFECTS; ++i) {
        if (g_effects[i].state == PH_SLOT_FREE) {
            slotIdx = i;
            break;
        }
    }
    if (slotIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    memset(&g_effects[slotIdx], 0, sizeof(g_effects[slotIdx]));
    g_effects[slotIdx].state = PH_SLOT_QUEUED;
    g_effects[slotIdx].pluginIndex = pluginIdx;
    CopyStrSafe(g_effects[slotIdx].name, sizeof(g_effects[slotIdx].name), desc->name);
    CopyStrSafe(g_effects[slotIdx].desc, sizeof(g_effects[slotIdx].desc), desc->description);
    CopyStrSafe(g_effects[slotIdx].locKey, sizeof(g_effects[slotIdx].locKey),
        (desc->loc_key != NULL && desc->loc_key[0] != 0) ? desc->loc_key : desc->name);
    g_effects[slotIdx].flags = desc->flags;
    g_effects[slotIdx].userData = desc->user_data;
    g_effects[slotIdx].exec = desc->exec;
    ReleaseSRWLockExclusive(&g_hostLock);

    if (phaseNow == PH_PHASE_EFFECTS) {
        return CommitEffectSlot(slotIdx) ? HOI4_OK : HOI4_ERR_INTERNAL;
    }
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL Api_RegisterTrigger(Hoi4PluginHandle self, const Hoi4TriggerDesc* desc)
{
    int pluginIdx;
    int slotIdx = -1;
    int phaseNow;
    int i;

    if (desc == NULL || desc->struct_size != sizeof(Hoi4TriggerDesc)) return HOI4_ERR_INVALID_ARG;
    if (!IsValidScriptName(desc->name) || desc->description == NULL || desc->description[0] == 0) {
        return HOI4_ERR_INVALID_NAME;
    }
    if (desc->kind == HOI4_TRIGGER_BOOL) {
        if (desc->eval_bool == NULL) return HOI4_ERR_INVALID_ARG;
    } else if (desc->kind == HOI4_TRIGGER_VALUE) {
        if (desc->eval_value == NULL) return HOI4_ERR_INVALID_ARG;
    } else {
        return HOI4_ERR_INVALID_ARG;
    }

    AcquireSRWLockExclusive(&g_hostLock);
    pluginIdx = IsPluginHandleValidLocked(self, 1);
    phaseNow = g_phase;
    if (pluginIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_INVALID_ARG;
    }
    if (g_triggersDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_WRONG_PHASE;
    }
    if (TriggerNameExistsLocked(desc->name)) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_DUPLICATE_NAME;
    }
    for (i = 0; i < PLUGIN_HOST_MAX_TRIGGERS; ++i) {
        if (g_triggers[i].state == PH_SLOT_FREE) {
            slotIdx = i;
            break;
        }
    }
    if (slotIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    memset(&g_triggers[slotIdx], 0, sizeof(g_triggers[slotIdx]));
    g_triggers[slotIdx].state = PH_SLOT_QUEUED;
    g_triggers[slotIdx].pluginIndex = pluginIdx;
    g_triggers[slotIdx].kind = desc->kind;
    CopyStrSafe(g_triggers[slotIdx].name, sizeof(g_triggers[slotIdx].name), desc->name);
    CopyStrSafe(g_triggers[slotIdx].desc, sizeof(g_triggers[slotIdx].desc), desc->description);
    CopyStrSafe(g_triggers[slotIdx].locKey, sizeof(g_triggers[slotIdx].locKey),
        (desc->loc_key != NULL && desc->loc_key[0] != 0) ? desc->loc_key : desc->name);
    g_triggers[slotIdx].flags = desc->flags;
    g_triggers[slotIdx].userData = desc->user_data;
    g_triggers[slotIdx].evalBool = desc->eval_bool;
    g_triggers[slotIdx].evalValue = desc->eval_value;
    ReleaseSRWLockExclusive(&g_hostLock);

    if (phaseNow == PH_PHASE_TRIGGERS) {
        return CommitTriggerSlot(slotIdx) ? HOI4_OK : HOI4_ERR_INTERNAL;
    }
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL Svc_ReadCamera(Hoi4CameraStateV1* outState)
{
    if (outState == NULL || outState->struct_size != sizeof(Hoi4CameraStateV1)) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readCamera == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.readCamera(outState) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
#else
    {
        NativeCameraSnapshot snap;
        memset(&snap, 0, sizeof(snap));
        snap.size = sizeof(snap);
        snap.version = 1;
        if (!Hoi4Plugin_ReadCameraV1(&snap)) {
            CopyStrSafe(outState->status, sizeof(outState->status), snap.status);
            return HOI4_ERR_UNAVAILABLE;
        }
        outState->height = snap.height;
        outState->minimum = snap.minimum;
        outState->maximum = snap.maximum;
        CopyStrSafe(outState->status, sizeof(outState->status), snap.status);
        return HOI4_OK;
    }
#endif
}

static Hoi4Status HOI4_CALL Svc_ReadDate(Hoi4GameDateV1* outDate)
{
    if (outDate == NULL || outDate->struct_size != sizeof(Hoi4GameDateV1)) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readDate == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.readDate(outDate) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
#else
    {
        int raw, y = 0, m = 0, d = 0, h = 0;
        if (!NativeAdapter_GroupReady(NG_GAMEDATE)) return HOI4_ERR_UNAVAILABLE;
        raw = GameDate_GetRaw();
        if (raw < 0 || !GameDate_DecodeRaw(raw, &y, &m, &d, &h)) return HOI4_ERR_UNAVAILABLE;
        outDate->year = y;
        outDate->month = m;
        outDate->day = d;
        outDate->hour = h;
        outDate->raw_hours = raw;
        return HOI4_OK;
    }
#endif
}

static Hoi4Status HOI4_CALL Svc_SetDateText(Hoi4PluginHandle self, const char* text)
{
    int idx;
    if (text == NULL || text[0] == 0) return HOI4_ERR_INVALID_ARG;
    AcquireSRWLockShared(&g_hostLock);
    idx = IsPluginHandleValidLocked(self, 0);
    ReleaseSRWLockShared(&g_hostLock);
    if (idx < 0) return HOI4_ERR_INVALID_ARG;
    if (HostIsMultiplayer() != 0) return HOI4_ERR_MULTIPLAYER_BLOCKED;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.setDateText == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.setDateText(text) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
#else
    if (!NativeAdapter_GroupReady(NG_GAMEDATE)) return HOI4_ERR_UNAVAILABLE;
    return GameDate_SetFromText(text) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
#endif
}

static Hoi4Status HOI4_CALL Svc_AddDate(Hoi4PluginHandle self, int32_t unit, int32_t delta)
{
    int idx;
    if (unit < HOI4_DATE_UNIT_YEAR || unit > HOI4_DATE_UNIT_HOUR) return HOI4_ERR_INVALID_ARG;
    AcquireSRWLockShared(&g_hostLock);
    idx = IsPluginHandleValidLocked(self, 0);
    ReleaseSRWLockShared(&g_hostLock);
    if (idx < 0) return HOI4_ERR_INVALID_ARG;
    if (HostIsMultiplayer() != 0) return HOI4_ERR_MULTIPLAYER_BLOCKED;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.addDate == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.addDate(unit, delta) ? HOI4_OK : HOI4_ERR_INTERNAL;
#else
    if (!NativeAdapter_GroupReady(NG_GAMEDATE)) return HOI4_ERR_UNAVAILABLE;
    return GameDate_Add(unit, delta) ? HOI4_OK : HOI4_ERR_INTERNAL;
#endif
}

static const Hoi4CameraApiV1 g_cameraApiV1 = {
    sizeof(Hoi4CameraApiV1),
    Svc_ReadCamera
};

static const Hoi4DateApiV1 g_dateApiV1 = {
    sizeof(Hoi4DateApiV1),
    Svc_ReadDate,
    Svc_SetDateText,
    Svc_AddDate
};

static const void* HOI4_CALL Api_QueryInterface(const char* name, uint32_t version)
{
    if (name == NULL || version != 1u) return NULL;
    if (strcmp(name, HOI4_IFACE_CAMERA_V1) == 0) return &g_cameraApiV1;
    if (strcmp(name, HOI4_IFACE_DATE_V1) == 0) return &g_dateApiV1;
    return NULL;
}

static Hoi4HostApiV1 g_hostApi = {
    sizeof(Hoi4HostApiV1),
    HOI4_PLUGIN_API_VERSION,
    HOI4_PLUGIN_VER_STR,
    "",
    g_gameRootUtf8,
    g_pluginsDirUtf8,
    Api_IsCapabilityReady,
    Api_IsMultiplayer,
    Api_LogMessage,
    Api_RegisterCommand,
    Api_RegisterEffect,
    Api_RegisterTrigger,
    Api_QueryInterface
};

static void RollbackPluginSlotsLocked(int pluginIdx)
{
    int i;
    for (i = 0; i < PLUGIN_HOST_MAX_COMMANDS; ++i) {
        if (g_commands[i].pluginIndex == pluginIdx && g_commands[i].state == PH_SLOT_QUEUED) {
            memset(&g_commands[i], 0, sizeof(g_commands[i]));
        }
    }
    for (i = 0; i < PLUGIN_HOST_MAX_EFFECTS; ++i) {
        if (g_effects[i].pluginIndex == pluginIdx && g_effects[i].state == PH_SLOT_QUEUED) {
            memset(&g_effects[i], 0, sizeof(g_effects[i]));
        }
    }
    for (i = 0; i < PLUGIN_HOST_MAX_TRIGGERS; ++i) {
        if (g_triggers[i].pluginIndex == pluginIdx && g_triggers[i].state == PH_SLOT_QUEUED) {
            memset(&g_triggers[i], 0, sizeof(g_triggers[i]));
        }
    }
}

static int HasDuplicatePluginIdLocked(int skipIdx, const char* id)
{
    int i;
    for (i = 0; i < g_pluginCount; ++i) {
        if (i == skipIdx) continue;
        if (g_plugins[i].state == PLUGIN_STATE_LOADED && strcmp(g_plugins[i].id, id) == 0) return 1;
    }
    return 0;
}

static int AlreadySeenFileLocked(const char* baseName)
{
    int i;
    for (i = 0; i < g_seenFileCount; ++i) {
        if (AsciiEqualNoCase(g_seenFiles[i], baseName)) return 1;
    }
    return 0;
}

static void RecordSeenFileLocked(const char* baseName)
{
    if (g_seenFileCount < (int)(sizeof(g_seenFiles) / sizeof(g_seenFiles[0]))) {
        CopyStrSafe(g_seenFiles[g_seenFileCount], sizeof(g_seenFiles[g_seenFileCount]), baseName);
        ++g_seenFileCount;
    }
}

static void LoadSinglePlugin(const wchar_t* dirPath, const wchar_t* fileNameW, const DisabledList* disabled)
{
    char fileNameUtf8[PH_NAME_MAX];
    wchar_t fullPath[PH_PATH_MAX];
    int pluginIdx;
    HMODULE mod = NULL;
    Hoi4SubPluginInitFn initFn = NULL;
    Hoi4PluginManifest manifest;
    Hoi4Status st = HOI4_ERR_INTERNAL;
    DWORD excCode = 0;
    int hadException = 0;
    const char* rejectReason = NULL;

    if (WideToUtf8(fileNameW, fileNameUtf8, sizeof(fileNameUtf8)) <= 0) return;

    AcquireSRWLockExclusive(&g_hostLock);
    if (AlreadySeenFileLocked(fileNameUtf8)) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return;
    }
    RecordSeenFileLocked(fileNameUtf8);
    if (g_pluginCount >= PLUGIN_HOST_MAX_PLUGINS) {
        ReleaseSRWLockExclusive(&g_hostLock);
        HostLog("[platform] plugin limit reached, skipping %s", fileNameUtf8);
        return;
    }
    pluginIdx = g_pluginCount++;
    memset(&g_plugins[pluginIdx], 0, sizeof(g_plugins[pluginIdx]));
    g_plugins[pluginIdx].index = pluginIdx;
    CopyStrSafe(g_plugins[pluginIdx].fileName, sizeof(g_plugins[pluginIdx].fileName), fileNameUtf8);
    if (IsDisabledInList(disabled, fileNameUtf8)) {
        g_plugins[pluginIdx].state = PLUGIN_STATE_DISABLED;
        CopyStrSafe(g_plugins[pluginIdx].reason, sizeof(g_plugins[pluginIdx].reason), "DISABLED_IN_INI");
        ReleaseSRWLockExclusive(&g_hostLock);
        HostLog("[platform] plugin disabled by plugins.ini: %s", fileNameUtf8);
        return;
    }
    g_plugins[pluginIdx].state = PLUGIN_STATE_LOADING;
    ReleaseSRWLockExclusive(&g_hostLock);

    if (_snwprintf_s(fullPath, _countof(fullPath), _TRUNCATE, L"%s\\%s", dirPath, fileNameW) < 0) {
        rejectReason = "PATH_TOO_LONG";
        goto reject_unload;
    }

    __try {
        mod = LoadLibraryW(fullPath);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        hadException = 1;
        mod = NULL;
    }
    if (hadException) {
        MarkPluginFaulted(pluginIdx, excCode, "LOAD");
        return;
    }
    if (mod == NULL) {
        char buf[PH_REASON_MAX];
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "LOAD_FAILED_ERR_%lu", (unsigned long)GetLastError());
        AcquireSRWLockExclusive(&g_hostLock);
        g_plugins[pluginIdx].state = PLUGIN_STATE_REJECTED;
        CopyStrSafe(g_plugins[pluginIdx].reason, sizeof(g_plugins[pluginIdx].reason), buf);
        ReleaseSRWLockExclusive(&g_hostLock);
        HostLog("[platform] load failed file=%s reason=%s", fileNameUtf8, buf);
        return;
    }

    initFn = (Hoi4SubPluginInitFn)GetProcAddress(mod, HOI4_SUBPLUGIN_ENTRY_NAME);
    if (initFn == NULL) {
        rejectReason = "ENTRY_MISSING";
        goto reject_unload;
    }

    memset(&manifest, 0, sizeof(manifest));
    manifest.struct_size = sizeof(manifest);
    __try {
        st = initFn(&g_hostApi, &g_plugins[pluginIdx], &manifest);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        hadException = 1;
    }
    if (hadException) {
        AcquireSRWLockExclusive(&g_hostLock);
        RollbackPluginSlotsLocked(pluginIdx);
        g_plugins[pluginIdx].module = mod;
        ReleaseSRWLockExclusive(&g_hostLock);
        MarkPluginFaulted(pluginIdx, excCode, "INIT");
        return;
    }
    if (st != HOI4_OK) {
        rejectReason = "INIT_RETURNED_ERROR";
        goto reject_unload;
    }
    if (manifest.struct_size != sizeof(Hoi4PluginManifest)) {
        rejectReason = "MANIFEST_SIZE_MISMATCH";
        goto reject_unload;
    }
    if (manifest.min_api_version == 0 || manifest.min_api_version > HOI4_PLUGIN_API_VERSION) {
        rejectReason = "UNSUPPORTED_API_VERSION";
        goto reject_unload;
    }
    if (!IsValidIdentifier(manifest.id, 32)) {
        rejectReason = "INVALID_PLUGIN_ID";
        goto reject_unload;
    }
    if (IsDisabledInList(disabled, manifest.id)) {
        char idCopy[PH_NAME_MAX];
        CopyStrSafe(idCopy, sizeof(idCopy), manifest.id);
        AcquireSRWLockExclusive(&g_hostLock);
        RollbackPluginSlotsLocked(pluginIdx);
        g_plugins[pluginIdx].state = PLUGIN_STATE_DISABLED;
        CopyStrSafe(g_plugins[pluginIdx].id, sizeof(g_plugins[pluginIdx].id), idCopy);
        CopyStrSafe(g_plugins[pluginIdx].reason, sizeof(g_plugins[pluginIdx].reason), "DISABLED_IN_INI");
        ReleaseSRWLockExclusive(&g_hostLock);
        FreeLibrary(mod);
        HostLog("[platform] plugin disabled by id in plugins.ini: %s (%s)", idCopy, fileNameUtf8);
        return;
    }

    AcquireSRWLockExclusive(&g_hostLock);
    if (HasDuplicatePluginIdLocked(pluginIdx, manifest.id)) {
        char idCopy[PH_NAME_MAX];
        CopyStrSafe(idCopy, sizeof(idCopy), manifest.id);
        RollbackPluginSlotsLocked(pluginIdx);
        g_plugins[pluginIdx].state = PLUGIN_STATE_REJECTED;
        CopyStrSafe(g_plugins[pluginIdx].reason, sizeof(g_plugins[pluginIdx].reason), "DUPLICATE_PLUGIN_ID");
        ReleaseSRWLockExclusive(&g_hostLock);
        FreeLibrary(mod);
        HostLog("[platform] duplicate plugin id rejected: %s (%s)", idCopy, fileNameUtf8);
        return;
    }
    g_plugins[pluginIdx].module = mod;
    g_plugins[pluginIdx].state = PLUGIN_STATE_LOADED;
    CopyStrSafe(g_plugins[pluginIdx].id, sizeof(g_plugins[pluginIdx].id), manifest.id);
    CopyStrSafe(g_plugins[pluginIdx].name, sizeof(g_plugins[pluginIdx].name),
        (manifest.name != NULL && manifest.name[0] != 0) ? manifest.name : manifest.id);
    CopyStrSafe(g_plugins[pluginIdx].version, sizeof(g_plugins[pluginIdx].version),
        (manifest.version != NULL && manifest.version[0] != 0) ? manifest.version : "0.0.0");
    CopyStrSafe(g_plugins[pluginIdx].author, sizeof(g_plugins[pluginIdx].author),
        manifest.author != NULL ? manifest.author : "");
    CopyStrSafe(g_plugins[pluginIdx].reason, sizeof(g_plugins[pluginIdx].reason), "LOADED");
    g_plugins[pluginIdx].flags = manifest.flags;
    g_plugins[pluginIdx].userData = manifest.user_data;
    g_plugins[pluginIdx].onEffectsReady = manifest.on_effects_ready;
    g_plugins[pluginIdx].onTriggersReady = manifest.on_triggers_ready;
    g_plugins[pluginIdx].onConsoleReady = manifest.on_console_ready;
    g_plugins[pluginIdx].onGameReady = manifest.on_game_ready;
    g_plugins[pluginIdx].onShutdown = manifest.on_shutdown;
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] loaded plugin id=%s ver=%s file=%s mp_safe=%d",
        g_plugins[pluginIdx].id, g_plugins[pluginIdx].version, fileNameUtf8,
        (manifest.flags & HOI4_PLUGIN_FLAG_MP_SAFE) ? 1 : 0);
    return;

reject_unload:
    AcquireSRWLockExclusive(&g_hostLock);
    RollbackPluginSlotsLocked(pluginIdx);
    g_plugins[pluginIdx].state = PLUGIN_STATE_REJECTED;
    CopyStrSafe(g_plugins[pluginIdx].reason, sizeof(g_plugins[pluginIdx].reason), rejectReason);
    ReleaseSRWLockExclusive(&g_hostLock);
    if (mod != NULL) FreeLibrary(mod);
    HostLog("[platform] rejected plugin file=%s reason=%s", fileNameUtf8, rejectReason);
    {
        char cap[128];
        _snprintf_s(cap, sizeof(cap), _TRUNCATE, "platform.subplugin.%s", fileNameUtf8);
        HostReport(cap, 0, rejectReason);
    }
}

static int CompareWideNames(const void* a, const void* b)
{
    const wchar_t* sa = (const wchar_t*)a;
    const wchar_t* sb = (const wchar_t*)b;
    return _wcsicmp(sa, sb);
}

static int ScanPluginDirectoryW(const wchar_t* dirPath)
{
    wchar_t pattern[PH_PATH_MAX];
    WIN32_FIND_DATAW fd;
    HANDLE find;
    wchar_t names[PLUGIN_HOST_MAX_PLUGINS * 2][PH_NAME_MAX];
    int count = 0;
    int i;
    DisabledList disabled;

    if (dirPath == NULL || dirPath[0] == 0) return 0;
    if (GetFileAttributesW(dirPath) == INVALID_FILE_ATTRIBUTES) return 0;

    ParseDisabledIni(dirPath, &disabled);
    if (_snwprintf_s(pattern, _countof(pattern), _TRUNCATE, L"%s\\*.dll", dirPath) < 0) return 0;

    find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        if (count < (int)(sizeof(names) / sizeof(names[0]))) {
            if (wcsncpy_s(names[count], PH_NAME_MAX, fd.cFileName, _TRUNCATE) == 0) ++count;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);

    if (count > 1) qsort(names, (size_t)count, sizeof(names[0]), CompareWideNames);
    for (i = 0; i < count; ++i) {
        LoadSinglePlugin(dirPath, names[i], &disabled);
    }
    return count;
}

static void RefreshHostIdentity(void)
{
    wchar_t exePath[PH_PATH_MAX];
    wchar_t* slash;
    DWORD n;

#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    g_hostApi.game_sha256 = g_testBackend.gameSha256 != NULL ? g_testBackend.gameSha256 : "";
    return;
#else
    g_hostApi.game_sha256 = NativeAdapter_ImageSha256();
    n = GetModuleFileNameW(NULL, exePath, _countof(exePath));
    if (n > 0 && n < _countof(exePath)) {
        slash = wcsrchr(exePath, L'\\');
        if (slash == NULL) slash = wcsrchr(exePath, L'/');
        if (slash != NULL) *slash = 0;
        WideToUtf8(exePath, g_gameRootUtf8, sizeof(g_gameRootUtf8));
    }
#endif
}

void PluginHost_Initialize(void)
{
    wchar_t exePath[PH_PATH_MAX];
    wchar_t dirA[PH_PATH_MAX];
    wchar_t dirB[PH_PATH_MAX];
    wchar_t* slash;
    DWORD n;
    int loaded = 0;
    int failed = 0;
    int i;
    char summary[96];

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_initialized) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return;
    }
    g_initialized = 1;
    g_phase = PH_PHASE_INIT;
    ReleaseSRWLockExclusive(&g_hostLock);

    RefreshHostIdentity();

    dirA[0] = 0;
    dirB[0] = 0;
    n = GetModuleFileNameW(NULL, exePath, _countof(exePath));
    if (n > 0 && n < _countof(exePath)) {
        slash = wcsrchr(exePath, L'\\');
        if (slash == NULL) slash = wcsrchr(exePath, L'/');
        if (slash != NULL) *slash = 0;
        _snwprintf_s(dirA, _countof(dirA), _TRUNCATE, L"%s\\hoi4-plugin\\plugins", exePath);
        _snwprintf_s(dirB, _countof(dirB), _TRUNCATE, L"%s\\hoi4plugins\\plugins", exePath);
        if (GetFileAttributesW(dirA) != INVALID_FILE_ATTRIBUTES) {
            WideToUtf8(dirA, g_pluginsDirUtf8, sizeof(g_pluginsDirUtf8));
        } else if (GetFileAttributesW(dirB) != INVALID_FILE_ATTRIBUTES) {
            WideToUtf8(dirB, g_pluginsDirUtf8, sizeof(g_pluginsDirUtf8));
        } else {
            WideToUtf8(dirA, g_pluginsDirUtf8, sizeof(g_pluginsDirUtf8));
        }
        ScanPluginDirectoryW(dirA);
        ScanPluginDirectoryW(dirB);
    }

    AcquireSRWLockShared(&g_hostLock);
    for (i = 0; i < g_pluginCount; ++i) {
        if (g_plugins[i].state == PLUGIN_STATE_LOADED) ++loaded;
        else if (g_plugins[i].state == PLUGIN_STATE_REJECTED || g_plugins[i].state == PLUGIN_STATE_FAULTED) ++failed;
    }
    ReleaseSRWLockShared(&g_hostLock);

    if (loaded == 0 && failed == 0) {
        CopyStrSafe(summary, sizeof(summary), "READY_NO_PLUGINS");
    } else {
        _snprintf_s(summary, sizeof(summary), _TRUNCATE, "LOADED_%d_FAILED_%d", loaded, failed);
    }
    HostReport("platform.subplugins", 1, summary);
    HostLog("[platform] init complete: discovered=%d loaded=%d failed=%d dir=%s",
        g_pluginCount, loaded, failed, g_pluginsDirUtf8);
}

static void InvokeLifecycleCallback(int pluginIdx, void (HOI4_CALL *cb)(Hoi4PluginHandle, void*), void* userData, const char* tag)
{
    DWORD excCode = 0;
    if (cb == NULL) return;
    __try {
        cb(&g_plugins[pluginIdx], userData);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        MarkPluginFaulted(pluginIdx, excCode, tag);
    }
}

int PluginHost_RegisterEffectsStep(void)
{
    int i;
    int queued[PLUGIN_HOST_MAX_EFFECTS];
    int queuedCount = 0;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_effectsDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 1;
    }
    g_phase = PH_PHASE_EFFECTS;
    for (i = 0; i < PLUGIN_HOST_MAX_EFFECTS; ++i) {
        if (g_effects[i].state == PH_SLOT_QUEUED) queued[queuedCount++] = i;
    }
    ReleaseSRWLockExclusive(&g_hostLock);

    for (i = 0; i < queuedCount; ++i) CommitEffectSlot(queued[i]);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i].state == PLUGIN_STATE_LOADED) {
            cb = g_plugins[i].onEffectsReady;
            ud = g_plugins[i].userData;
        }
        ReleaseSRWLockShared(&g_hostLock);
        InvokeLifecycleCallback(i, cb, ud, "ON_EFF");
    }

    AcquireSRWLockExclusive(&g_hostLock);
    g_effectsDone = 1;
    if (g_phase == PH_PHASE_EFFECTS) g_phase = PH_PHASE_IDLE;
    ReleaseSRWLockExclusive(&g_hostLock);
    return 1;
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static int __fastcall PredicateHostReady(void* self, void* scope)
{
    (void)self;
    (void)scope;
    return 1;
}

TRG_BOOL_DEF(ph_host_ready, "hoi4_plugin_host_ready",
             "Returns true when the HOI4 plugin host platform is active.",
             "HOI4_PLUGIN_HOST_READY", PredicateHostReady)
#endif

int PluginHost_RegisterTriggersStep(void)
{
    int i;
    int queued[PLUGIN_HOST_MAX_TRIGGERS];
    int queuedCount = 0;
    int hostReadyOk = 1;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_triggersDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 1;
    }
    g_phase = PH_PHASE_TRIGGERS;
    for (i = 0; i < PLUGIN_HOST_MAX_TRIGGERS; ++i) {
        if (g_triggers[i].state == PH_SLOT_QUEUED) queued[queuedCount++] = i;
    }
    ReleaseSRWLockExclusive(&g_hostLock);

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    ph_host_ready_fill();
    hostReadyOk = Trigger_RegistryRegister(&ph_host_ready_def);
    if (!hostReadyOk) return 0;
#else
    if (g_testBackend.registerTrigger != NULL) {
        hostReadyOk = g_testBackend.registerTrigger(HOI4_TRIGGER_BOOL, "hoi4_plugin_host_ready",
            "Host ready trigger.", "HOI4_PLUGIN_HOST_READY", NULL, NULL, NULL, NULL);
        if (!hostReadyOk) return 0;
    }
#endif

    for (i = 0; i < queuedCount; ++i) CommitTriggerSlot(queued[i]);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i].state == PLUGIN_STATE_LOADED) {
            cb = g_plugins[i].onTriggersReady;
            ud = g_plugins[i].userData;
        }
        ReleaseSRWLockShared(&g_hostLock);
        InvokeLifecycleCallback(i, cb, ud, "ON_TRG");
    }

    AcquireSRWLockExclusive(&g_hostLock);
    g_triggersDone = 1;
    if (g_phase == PH_PHASE_TRIGGERS) g_phase = PH_PHASE_IDLE;
    ReleaseSRWLockExclusive(&g_hostLock);
    return 1;
}

static const char* StateLabel(int state)
{
    switch (state) {
        case PLUGIN_STATE_LOADED:   return "OK";
        case PLUGIN_STATE_DISABLED: return "DISABLED";
        case PLUGIN_STATE_REJECTED: return "REJECTED";
        case PLUGIN_STATE_FAULTED:  return "FAULTED";
        default:                    return "UNKNOWN";
    }
}

static void FormatPluginsOutput(const char* arg, char* out, size_t outCap)
{
    int i;
    int loaded = 0, disabled = 0, failed = 0;
    size_t pos = 0;
    int wrote;

    if (out == NULL || outCap == 0) return;
    out[0] = 0;

    AcquireSRWLockShared(&g_hostLock);
    if (arg != NULL && arg[0] != 0) {
        for (i = 0; i < g_pluginCount; ++i) {
            if (AsciiEqualNoCase(g_plugins[i].id, arg) || AsciiEqualNoCase(g_plugins[i].fileName, arg)) {
                _snprintf_s(out, outCap, _TRUNCATE,
                    "plugin %s (%s) v%s state=%s reason=%s mp_safe=%d cmd=%d eff=%d trg=%d",
                    g_plugins[i].id[0] ? g_plugins[i].id : "-",
                    g_plugins[i].fileName,
                    g_plugins[i].version[0] ? g_plugins[i].version : "-",
                    StateLabel(g_plugins[i].state),
                    g_plugins[i].reason,
                    (g_plugins[i].flags & HOI4_PLUGIN_FLAG_MP_SAFE) ? 1 : 0,
                    g_plugins[i].commandCount,
                    g_plugins[i].effectCount,
                    g_plugins[i].triggerCount);
                ReleaseSRWLockShared(&g_hostLock);
                return;
            }
        }
        _snprintf_s(out, outCap, _TRUNCATE, "plugin not found: %s", arg);
        ReleaseSRWLockShared(&g_hostLock);
        return;
    }

    for (i = 0; i < g_pluginCount; ++i) {
        if (g_plugins[i].state == PLUGIN_STATE_LOADED) ++loaded;
        else if (g_plugins[i].state == PLUGIN_STATE_DISABLED) ++disabled;
        else ++failed;
    }
    wrote = _snprintf_s(out, outCap, _TRUNCATE,
        "plugins: api=v%u loaded=%d disabled=%d failed=%d",
        HOI4_PLUGIN_API_VERSION, loaded, disabled, failed);
    if (wrote > 0) pos = (size_t)wrote;
    for (i = 0; i < g_pluginCount && pos + 8 < outCap; ++i) {
        wrote = _snprintf_s(out + pos, outCap - pos, _TRUNCATE,
            " | %s v%s [%s cmd=%d eff=%d trg=%d]",
            g_plugins[i].id[0] ? g_plugins[i].id : g_plugins[i].fileName,
            g_plugins[i].version[0] ? g_plugins[i].version : "-",
            StateLabel(g_plugins[i].state),
            g_plugins[i].commandCount,
            g_plugins[i].effectCount,
            g_plugins[i].triggerCount);
        if (wrote <= 0) break;
        pos += (size_t)wrote;
    }
    ReleaseSRWLockShared(&g_hostLock);
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static long long __fastcall Handler_Plugins(CmdResult* out, CmdArgs* args)
{
    char arg[PH_NAME_MAX];
    char msg[1024];
    if (out == NULL) return 0;
    ConsoleCmd_InitResult(out);
    arg[0] = 0;
    if (args != NULL && args->count > 0) ConsoleCmd_GetArg(args, 0, arg, sizeof(arg));
    FormatPluginsOutput(arg[0] ? arg : NULL, msg, sizeof(msg));
    ConsoleCmd_SetMessage(out, msg);
    out->ok = 1;
    return (long long)out;
}
#endif

int PluginHost_RegisterConsole(void)
{
    int i;
    int queued[PLUGIN_HOST_MAX_COMMANDS];
    int queuedCount = 0;
    int builtinOk = 1;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_consoleDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 1;
    }
    g_phase = PH_PHASE_CONSOLE;
    for (i = 0; i < PLUGIN_HOST_MAX_COMMANDS; ++i) {
        if (g_commands[i].state == PH_SLOT_QUEUED) queued[queuedCount++] = i;
    }
    ReleaseSRWLockExclusive(&g_hostLock);

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    {
        static const CmdDef kDef = {
            "plugins",
            "List loaded sub-plugins or inspect one plugin by id",
            NULL,
            1,
            { "[id]" },
            &Handler_Plugins
        };
        builtinOk = ConsoleCmd_RegisterAll(&kDef, 1) == 1;
    }
#else
    if (g_testBackend.registerCommand != NULL) {
        builtinOk = g_testBackend.registerCommand("plugins", NULL, "List loaded sub-plugins", 1, NULL);
    }
#endif

    for (i = 0; i < queuedCount; ++i) CommitCommandSlot(queued[i]);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i].state == PLUGIN_STATE_LOADED) {
            cb = g_plugins[i].onConsoleReady;
            ud = g_plugins[i].userData;
        }
        ReleaseSRWLockShared(&g_hostLock);
        InvokeLifecycleCallback(i, cb, ud, "ON_CMD");
    }

    AcquireSRWLockExclusive(&g_hostLock);
    g_consoleDone = 1;
    if (g_phase == PH_PHASE_CONSOLE) g_phase = PH_PHASE_IDLE;
    ReleaseSRWLockExclusive(&g_hostLock);
    HostReport("commands.plugins", builtinOk, builtinOk ? "REGISTERED" : "REGISTRATION_FAILED");
    return builtinOk;
}

void PluginHost_NotifyGameReady(void)
{
    int i;
    AcquireSRWLockExclusive(&g_hostLock);
    if (g_gameReadyDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return;
    }
    g_gameReadyDone = 1;
    g_phase = PH_PHASE_RUNNING;
    ReleaseSRWLockExclusive(&g_hostLock);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i].state == PLUGIN_STATE_LOADED) {
            cb = g_plugins[i].onGameReady;
            ud = g_plugins[i].userData;
        }
        ReleaseSRWLockShared(&g_hostLock);
        InvokeLifecycleCallback(i, cb, ud, "ON_GAME");
    }
}

int PluginHost_LoadedCount(void)
{
    int i, n = 0;
    AcquireSRWLockShared(&g_hostLock);
    for (i = 0; i < g_pluginCount; ++i) {
        if (g_plugins[i].state == PLUGIN_STATE_LOADED) ++n;
    }
    ReleaseSRWLockShared(&g_hostLock);
    return n;
}

int PluginHost_DiscoveredCount(void)
{
    int n;
    AcquireSRWLockShared(&g_hostLock);
    n = g_pluginCount;
    ReleaseSRWLockShared(&g_hostLock);
    return n;
}

#ifdef HOI4_PLUGIN_HOST_TEST_MODE
void PluginHost_TestReset(const PluginHostTestBackend* backend, const char* gameRootUtf8)
{
    int i;
    AcquireSRWLockExclusive(&g_hostLock);
    for (i = 0; i < g_pluginCount; ++i) {
        if (g_plugins[i].module != NULL && g_plugins[i].state != PLUGIN_STATE_FAULTED) {
            FreeLibrary(g_plugins[i].module);
        }
    }
    memset(g_plugins, 0, sizeof(g_plugins));
    memset(g_commands, 0, sizeof(g_commands));
    memset(g_effects, 0, sizeof(g_effects));
    memset(g_triggers, 0, sizeof(g_triggers));
    memset(g_seenFiles, 0, sizeof(g_seenFiles));
    g_pluginCount = 0;
    g_seenFileCount = 0;
    g_phase = PH_PHASE_INIT;
    g_initialized = 1;
    g_effectsDone = 0;
    g_triggersDone = 0;
    g_consoleDone = 0;
    g_gameReadyDone = 0;
    memset(&g_testBackend, 0, sizeof(g_testBackend));
    if (backend != NULL) g_testBackend = *backend;
    CopyStrSafe(g_gameRootUtf8, sizeof(g_gameRootUtf8), gameRootUtf8 ? gameRootUtf8 : "");
    g_pluginsDirUtf8[0] = 0;
    g_hostApi.game_sha256 = g_testBackend.gameSha256 != NULL ? g_testBackend.gameSha256 : "";
    ReleaseSRWLockExclusive(&g_hostLock);
}

int PluginHost_TestLoadDirW(const wchar_t* dirPath)
{
    if (dirPath != NULL) WideToUtf8(dirPath, g_pluginsDirUtf8, sizeof(g_pluginsDirUtf8));
    return ScanPluginDirectoryW(dirPath);
}

int PluginHost_TestInvokeCommand(int slotIndex, int argc, const char* const* argv, char* outMsg, size_t outCap, int* outOk)
{
    return DispatchCmdInternal(slotIndex, argc, argv, outMsg, outCap, outOk);
}

void PluginHost_TestInvokeEffect(int slotIndex, void* self, void* scope)
{
    DispatchEffExec(slotIndex, self, scope);
}

int PluginHost_TestInvokeTriggerBool(int slotIndex, void* self, void* scope)
{
    return DispatchTrgBool(slotIndex, self, scope);
}

long long PluginHost_TestInvokeTriggerValue(int slotIndex, void* self, void* scope, unsigned int mask)
{
    (void)self;
    return DispatchTrgValue(slotIndex, scope, mask);
}

int PluginHost_TestGetPluginState(int pluginIndex, char* idOut, size_t idCap, char* reasonOut, size_t reasonCap)
{
    int state = PLUGIN_STATE_EMPTY;
    AcquireSRWLockShared(&g_hostLock);
    if (pluginIndex >= 0 && pluginIndex < g_pluginCount) {
        state = g_plugins[pluginIndex].state;
        CopyStrSafe(idOut, idCap, g_plugins[pluginIndex].id[0] ? g_plugins[pluginIndex].id : g_plugins[pluginIndex].fileName);
        CopyStrSafe(reasonOut, reasonCap, g_plugins[pluginIndex].reason);
    }
    ReleaseSRWLockShared(&g_hostLock);
    return state;
}

void PluginHost_TestFormatPluginsCommand(const char* arg, char* out, size_t outCap)
{
    FormatPluginsOutput(arg, out, outCap);
}

const Hoi4HostApiV1* PluginHost_TestGetHostApi(void)
{
    return &g_hostApi;
}
#endif
