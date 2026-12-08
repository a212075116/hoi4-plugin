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
#include "../SDK_RVA/variable64/variable64.h"
#include "../SDK_RVA/variable64/array64_api.h"
#include "world_read.h"
#include "defines_runtime.h"
#include "perf_optimizer.h"
#include "builtin_extensions.h"
#endif

#define PH_NAME_MAX        64
#define PH_VAR_NAME_MAX    128
#define PH_DESC_MAX        160
#define PH_REASON_MAX      96
#define PH_DISABLED_MAX    128
#define PH_PROF_ZONES_MAX  128
#define PH_PATH_MAX        1024
#define PH_CMD_REPLY_MAX   2048
#define PH_CMD_ARG_MAX     256
#define PH_EFF_MAGIC       0x48454646u
#define PH_TRG_MAGIC       0x48545247u

#define PH_EFF_DESC_MIN_SIZE offsetof(Hoi4EffectDesc, kind)
#define PH_TRG_DESC_MIN_SIZE offsetof(Hoi4TriggerDesc, eval_var)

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
    int slotIndex;
    int pluginIndex;
    char name[PH_NAME_MAX];
    char alias[PH_NAME_MAX];
    char desc[PH_DESC_MAX];
    int argCount;
    char argNames[HOI4_CMD_MAX_ARGS][32];
    uint32_t flags;
    void* userData;
    Hoi4CommandFn handler;
    uint64_t profCalls;
    uint64_t profTotalUs;
    uint64_t profMaxUs;
} HostCommandSlot;

typedef struct HostEffectSlot {
    uint32_t magic;
    int state;
    int slotIndex;
    int pluginIndex;
    uint32_t kind;
    char name[PH_NAME_MAX];
    char desc[PH_DESC_MAX];
    char locKey[PH_NAME_MAX];
    uint32_t flags;
    void* userData;
    Hoi4EffectFn exec;
    uint64_t profCalls;
    uint64_t profTotalUs;
    uint64_t profMaxUs;
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    EffectDef def;
    void* blockVt[26];
#endif
} HostEffectSlot;

typedef struct HostTriggerSlot {
    uint32_t magic;
    int state;
    int slotIndex;
    int pluginIndex;
    uint32_t kind;
    char name[PH_NAME_MAX];
    char desc[PH_DESC_MAX];
    char locKey[PH_NAME_MAX];
    uint32_t flags;
    void* userData;
    Hoi4TriggerBoolFn evalBool;
    Hoi4TriggerValueFn evalValue;
    Hoi4TriggerVarFn evalVar;
    uint64_t profCalls;
    uint64_t profTotalUs;
    uint64_t profMaxUs;
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    TriggerDef def;
#endif
} HostTriggerSlot;

typedef struct ProfZoneSlot {
    int used;
    char pluginId[36];
    char name[PH_NAME_MAX];
    uint64_t calls;
    uint64_t totalUs;
    uint64_t maxUs;
} ProfZoneSlot;

typedef struct DisabledList {
    char entries[PH_DISABLED_MAX][PH_NAME_MAX];
    int count;
} DisabledList;

static SRWLOCK g_hostLock = SRWLOCK_INIT;
static SRWLOCK g_profLock = SRWLOCK_INIT;
static volatile LONGLONG g_qpf = 0;
static uint64_t g_frameCount = 0;
static uint64_t g_frameTotalUs = 0;
static uint64_t g_frameLastUs = 0;
static uint64_t g_frameMaxUs = 0;
static uint64_t g_frameSpikes33 = 0;
static uint64_t g_frameSpikes100 = 0;
static ProfZoneSlot g_profZones[PH_PROF_ZONES_MAX];
static struct Hoi4PluginOpaque* g_plugins[PLUGIN_HOST_MAX_PLUGINS];
static int g_pluginCount = 0;
static HostCommandSlot* g_commands[PLUGIN_HOST_MAX_COMMANDS];
static int g_commandHighWater = 0;
static HostEffectSlot* g_effects[PLUGIN_HOST_MAX_EFFECTS];
static int g_effectHighWater = 0;
static HostTriggerSlot* g_triggers[PLUGIN_HOST_MAX_TRIGGERS];
static int g_triggerHighWater = 0;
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
#else
extern const CmdHandlerFn g_cmdTrampolineTable[PLUGIN_HOST_MAX_COMMANDS];
extern void* (__fastcall *const g_effFacTrampolineTable[PLUGIN_HOST_MAX_EFFECTS])(void);
extern void* (__fastcall *const g_trgFacTrampolineTable[PLUGIN_HOST_MAX_TRIGGERS])(void);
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
    "plugins", "prof"
};

static uint64_t ProfTicksToUs(LONGLONG ticks)
{
    LONGLONG freq = g_qpf;
    if (ticks <= 0) return 0;
    if (freq <= 0) {
        LARGE_INTEGER f;
        if (!QueryPerformanceFrequency(&f) || f.QuadPart <= 0) return 0;
        g_qpf = f.QuadPart;
        freq = f.QuadPart;
    }
    return (uint64_t)(ticks / freq) * 1000000ULL + (uint64_t)((ticks % freq) * 1000000LL / freq);
}

static LONGLONG ProfNowTicks(void)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

void PluginHost_RecordFrameSample(unsigned long long elapsedUs)
{
    AcquireSRWLockExclusive(&g_profLock);
    ++g_frameCount;
    g_frameLastUs = (uint64_t)elapsedUs;
    g_frameTotalUs += (uint64_t)elapsedUs;
    if ((uint64_t)elapsedUs > g_frameMaxUs) g_frameMaxUs = (uint64_t)elapsedUs;
    if (elapsedUs > 33333ULL) ++g_frameSpikes33;
    if (elapsedUs > 100000ULL) ++g_frameSpikes100;
    ReleaseSRWLockExclusive(&g_profLock);
}

static void ProfAddSlotTiming(uint64_t* calls, uint64_t* totalUs, uint64_t* maxUs, uint64_t dt)
{
    AcquireSRWLockExclusive(&g_profLock);
    ++(*calls);
    *totalUs += dt;
    if (dt > *maxUs) *maxUs = dt;
    ReleaseSRWLockExclusive(&g_profLock);
}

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
    if (strcmp(name, "defines") == 0) return Defines_IsReady();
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

static int MapCompareToken(int token)
{
    switch (token) {
        case 467:   return HOI4_CMP_GT;
        case 468:   return HOI4_CMP_LT;
        case 14578: return HOI4_CMP_NE;
        case 14579: return HOI4_CMP_LE;
        case 14580: return HOI4_CMP_EQ;
        case 14581: return HOI4_CMP_GE;
        default:    return HOI4_CMP_UNKNOWN;
    }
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

static int PluginIsActiveState(int state)
{
    return state == PLUGIN_STATE_LOADED || state == PLUGIN_STATE_BUILTIN;
}

static int IsPluginHandleValidLocked(Hoi4PluginHandle self, int allowLoading)
{
    int idx;
    if (self == NULL) return -1;
    idx = self->index;
    if (idx < 0 || idx >= g_pluginCount || g_plugins[idx] != self) return -1;
    if (PluginIsActiveState(self->state)) return idx;
    if (allowLoading && self->state == PLUGIN_STATE_LOADING) return idx;
    return -1;
}

static void MarkPluginFaulted(int pluginIndex, DWORD code, const char* where)
{
    char idCopy[PH_NAME_MAX];
    char reason[PH_REASON_MAX];
    if (pluginIndex < 0 || pluginIndex >= PLUGIN_HOST_MAX_PLUGINS) return;
    _snprintf_s(reason, sizeof(reason), _TRUNCATE, "EXCEPTION_0x%08lX_%s", (unsigned long)code, where ? where : "CALL");
    AcquireSRWLockExclusive(&g_hostLock);
    if (pluginIndex >= g_pluginCount || g_plugins[pluginIndex] == NULL) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return;
    }
    g_plugins[pluginIndex]->state = PLUGIN_STATE_FAULTED;
    CopyStrSafe(g_plugins[pluginIndex]->reason, sizeof(g_plugins[pluginIndex]->reason), reason);
    CopyStrSafe(idCopy, sizeof(idCopy),
        g_plugins[pluginIndex]->id[0] ? g_plugins[pluginIndex]->id : g_plugins[pluginIndex]->fileName);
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
    for (s = 0; s < g_commandHighWater; ++s) {
        HostCommandSlot* slot = g_commands[s];
        if (slot == NULL || slot->state == PH_SLOT_FREE || slot->state == PH_SLOT_FAILED) continue;
        if (AsciiEqualNoCase(slot->name, name)) return 1;
        if (slot->alias[0] != 0 && AsciiEqualNoCase(slot->alias, name)) return 1;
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
    for (s = 0; s < g_effectHighWater; ++s) {
        HostEffectSlot* slot = g_effects[s];
        if (slot == NULL || slot->state == PH_SLOT_FREE || slot->state == PH_SLOT_FAILED) continue;
        if (strcmp(slot->name, name) == 0) return 1;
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
    for (s = 0; s < g_triggerHighWater; ++s) {
        HostTriggerSlot* slot = g_triggers[s];
        if (slot == NULL || slot->state == PH_SLOT_FREE || slot->state == PH_SLOT_FAILED) continue;
        if (strcmp(slot->name, name) == 0) return 1;
    }
    return 0;
}

static int PluginAllowedInCurrentSessionLocked(int pluginIndex, uint32_t regFlags, int isMp)
{
    if (pluginIndex < 0 || pluginIndex >= g_pluginCount || g_plugins[pluginIndex] == NULL) return 0;
    if (!PluginIsActiveState(g_plugins[pluginIndex]->state)) return 0;
    if (isMp == 1) {
        if ((regFlags & HOI4_REG_FLAG_ALLOW_MP) == 0 && (g_plugins[pluginIndex]->flags & HOI4_PLUGIN_FLAG_MP_SAFE) == 0) {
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
    if (g_commands[slotIndex] != NULL && g_commands[slotIndex]->state == PH_SLOT_ACTIVE) {
        HostCommandSlot* slot = g_commands[slotIndex];
        pluginIndex = slot->pluginIndex;
        flags = slot->flags;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex] != NULL) {
            if (PluginIsActiveState(g_plugins[pluginIndex]->state)) {
                if (!PluginAllowedInCurrentSessionLocked(pluginIndex, flags, isMp)) {
                    ReleaseSRWLockShared(&g_hostLock);
                    CopyStrSafe(replyBuf, replyCap, "Command disabled in multiplayer.");
                    return 0;
                }
                handler = slot->handler;
                userData = slot->userData;
            } else if (g_plugins[pluginIndex]->state == PLUGIN_STATE_FAULTED) {
                ReleaseSRWLockShared(&g_hostLock);
                CopyStrSafe(replyBuf, replyCap, "Plugin faulted and disabled.");
                return 0;
            }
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

    {
        LONGLONG t0 = ProfNowTicks();
        __try {
            st = handler(&call, userData);
        } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
            MarkPluginFaulted(pluginIndex, excCode, "CMD");
            CopyStrSafe(replyBuf, replyCap, "Plugin faulted during command execution.");
            return 0;
        }
        if (g_commands[slotIndex] != NULL) {
            ProfAddSlotTiming(&g_commands[slotIndex]->profCalls, &g_commands[slotIndex]->profTotalUs,
                &g_commands[slotIndex]->profMaxUs, ProfTicksToUs(ProfNowTicks() - t0));
        }
    }

    if (replyBuf != NULL && replyCap > 0) replyBuf[replyCap - 1] = 0;
    if (outOk != NULL) *outOk = (st == HOI4_OK) ? 1 : 0;
    if (replyBuf != NULL && replyCap > 0 && replyBuf[0] == 0) {
        CopyStrSafe(replyBuf, replyCap, st == HOI4_OK ? "ok" : "command failed");
    }
    return 1;
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
long long __fastcall PluginHost_DispatchCmdTramp(CmdResult* out, CmdArgs* args, int slotIndex)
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

static void DispatchEffExecCore(int slotIndex, void* self, void* scope,
                                int isBlock, void* container, const char* varName,
                                int hasVarIdx, int varIdx, int isVarCount, long long fixedVal)
{
    Hoi4EffectFn exec = NULL;
    void* userData = NULL;
    int pluginIndex = -1;
    uint32_t flags = 0;
    uint32_t kind = HOI4_EFFECT_SCALAR;
    int isMp;
    char textBuf[128];
    int hasText = 0;
    Hoi4EffectCall call;
    DWORD excCode = 0;

    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return;
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    if (!isBlock) Effect_FlushPendingTooltip();
#endif

    isMp = HostIsMultiplayer();
    AcquireSRWLockShared(&g_hostLock);
    if (g_effects[slotIndex] != NULL && g_effects[slotIndex]->state == PH_SLOT_ACTIVE) {
        HostEffectSlot* slot = g_effects[slotIndex];
        pluginIndex = slot->pluginIndex;
        flags = slot->flags;
        kind = slot->kind;
        if (PluginAllowedInCurrentSessionLocked(pluginIndex, flags, isMp)) {
            exec = slot->exec;
            userData = slot->userData;
        } else if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex] != NULL
                   && PluginIsActiveState(g_plugins[pluginIndex]->state) && isMp == 1) {
            if (InterlockedCompareExchange(&g_plugins[pluginIndex]->mpWarned, 1, 0) == 0) {
                char idCopy[PH_NAME_MAX];
                CopyStrSafe(idCopy, sizeof(idCopy), g_plugins[pluginIndex]->id);
                ReleaseSRWLockShared(&g_hostLock);
                HostLog("[platform] effect blocked in multiplayer for plugin=%s", idCopy);
                return;
            }
        }
    }
    ReleaseSRWLockShared(&g_hostLock);

    if (exec == NULL) return;

    textBuf[0] = 0;
    if (!isBlock) {
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
        if (g_testBackend.effectParamFixed != NULL) g_testBackend.effectParamFixed(self, scope, &fixedVal);
        if (g_testBackend.effectParamText != NULL && g_testBackend.effectParamText(self, textBuf, (int)sizeof(textBuf)) > 0) hasText = 1;
#else
        Effect_ParamFixed(self, scope, &fixedVal);
        if (NativeAdapter_GroupReady(NG_GAMEDATE) && GameDate_ReadParamText(self, textBuf, (int)sizeof(textBuf)) > 0) hasText = 1;
#endif
    }

    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.raw_scope = scope;
    call.param_fixed = (int64_t)fixedVal;
    call.param_float = (float)((double)fixedVal / (double)HOI4_FIXED_SCALE);
    call.has_param_text = hasText;
    call.param_text = textBuf;
    call.is_multiplayer = isMp;
    call.kind = kind;
    call.var_name = (varName != NULL) ? varName : "";
    call.var_container = (Hoi4VarContainer)container;
    call.has_var_index = hasVarIdx;
    call.var_index = varIdx;
    call.is_var_count = isVarCount;

    {
        LONGLONG t0 = ProfNowTicks();
        __try {
            exec(&call, userData);
        } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
            MarkPluginFaulted(pluginIndex, excCode, "EFF");
            return;
        }
        if (g_effects[slotIndex] != NULL) {
            ProfAddSlotTiming(&g_effects[slotIndex]->profCalls, &g_effects[slotIndex]->profTotalUs,
                &g_effects[slotIndex]->profMaxUs, ProfTicksToUs(ProfNowTicks() - t0));
        }
    }
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static HostEffectSlot* EffectSlotFromScalarSelf(void* self)
{
    void* vt;
    HostEffectSlot* slot;
    if (self == NULL || !ConsoleCmd_IsReadable(self, sizeof(void*))) return NULL;
    vt = *(void**)self;
    if (vt == NULL) return NULL;
    slot = CONTAINING_RECORD(vt, HostEffectSlot, def.vt);
    if (!ConsoleCmd_IsReadable(slot, sizeof(HostEffectSlot))) return NULL;
    if (slot->magic != PH_EFF_MAGIC || slot->slotIndex < 0 || slot->slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return NULL;
    return slot;
}

static HostEffectSlot* EffectSlotFromBlockSelf(void* self)
{
    void* vt;
    HostEffectSlot* slot;
    if (self == NULL || !ConsoleCmd_IsReadable(self, sizeof(void*))) return NULL;
    vt = *(void**)self;
    if (vt == NULL) return NULL;
    slot = CONTAINING_RECORD((void**)vt - 1, HostEffectSlot, blockVt);
    if (!ConsoleCmd_IsReadable(slot, sizeof(HostEffectSlot))) return NULL;
    if (slot->magic != PH_EFF_MAGIC || slot->slotIndex < 0 || slot->slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return NULL;
    return slot;
}

static void __fastcall SharedScalarEffExec(void* self, void* scope)
{
    HostEffectSlot* slot = EffectSlotFromScalarSelf(self);
    if (slot == NULL) return;
    DispatchEffExecCore(slot->slotIndex, self, scope, 0, NULL, "", 0, 0, 0, 0);
}

static void* __fastcall SharedScalarEffTooltip(void* self, void* out, void* ctx)
{
    HostEffectSlot* slot = EffectSlotFromScalarSelf(self);
    if (slot == NULL) return out;
    return Effect_BuildTooltip(self, out, ctx, slot->locKey);
}

static void __fastcall SharedBlockEffExec(void* self, void* scope)
{
    HostEffectSlot* slot = EffectSlotFromBlockSelf(self);
    void* container = NULL;
    char varName[PH_VAR_NAME_MAX];
    int varIndex = 0, hasIdx = 0, isCount = 0;
    long long rhs = 0;
    TriggerScopeView view;

    if (slot == NULL) return;
    varName[0] = 0;
    if (!Array64_DecodeBlockTarget(self, scope, NativeAdapter_Field(NFL_PARAM_FIRST),
            &container, varName, sizeof(varName), &varIndex, &hasIdx, &isCount)) {
        return;
    }
    if (Trigger_ScopeView(scope, &view)) {
        Trigger_ReadRawParameter(self, &view, NativeAdapter_Field(NFL_TRIGGER_RHS), &rhs);
    }
    DispatchEffExecCore(slot->slotIndex, self, scope, 1, container, varName, hasIdx, varIndex, isCount, rhs);
}

static void* __fastcall SharedBlockEffTooltip(void* self, void* out, void* ctx)
{
    typedef void* (__fastcall *AppendFn)(void*, const char*, size_t);
    HostEffectSlot* slot = EffectSlotFromBlockSelf(self);
    char text[320], name[PH_VAR_NAME_MAX], value[48];
    unsigned char* img = (unsigned char*)GetModuleHandleA(NULL);
    unsigned char* d;
    unsigned char* p;
    unsigned int firstOff = NativeAdapter_Field(NFL_PARAM_FIRST);
    unsigned int secondOff = NativeAdapter_Field(NFL_TRIGGER_RHS);
    unsigned int textOff = NativeAdapter_Field(NFL_PARAM_TEXT);
    unsigned int valOff = NativeAdapter_Field(NFL_PARAM_VALUE);

    (void)ctx;
    if (slot == NULL || out == NULL || img == NULL || !NativeAdapter_RegistryReady()) return out;
    CopyStrSafe(name, sizeof(name), "?");
    CopyStrSafe(value, sizeof(value), "runtime");
    if (self != NULL && firstOff != 0 && textOff != 0) {
        d = (unsigned char*)self + firstOff;
        if (ConsoleCmd_IsReadable(d, 208)) {
            unsigned long long n = *(unsigned long long*)(d + textOff + 16);
            unsigned long long cap = *(unsigned long long*)(d + textOff + 24);
            const char* s = cap <= 15 ? (const char*)(d + textOff) : *(const char**)(d + textOff);
            if (n > 0 && n < sizeof(name) && ConsoleCmd_IsReadable(s, (size_t)n)) {
                memcpy(name, s, (size_t)n);
                name[n] = 0;
            }
        }
    }
    if (self != NULL && secondOff != 0 && valOff != 0) {
        p = (unsigned char*)self + secondOff;
        if (ConsoleCmd_IsReadable(p, 208) && p[9]) {
            Trigger_FormatRaw(*(long long*)(p + valOff), value, sizeof(value));
        }
    }
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%s: %s = %s\n", slot->name, name, value);
    memset(out, 0, 32);
    *(unsigned long long*)((unsigned char*)out + 24) = 15;
    ((AppendFn)(img + NativeAdapter_RegistryRva(NS_TEXT_APPEND)))(out, text, strlen(text));
    return out;
}

void* __fastcall PluginHost_DispatchEffFactory(int slotIndex)
{
    HostEffectSlot* slot;
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_EFFECTS) return NULL;
    slot = g_effects[slotIndex];
    if (slot == NULL) return NULL;
    if (slot->kind == HOI4_EFFECT_VAR_VALUE) {
        typedef void* (__fastcall *VarFactoryFn)(void);
        unsigned char* img = (unsigned char*)GetModuleHandleA(NULL);
        void* inst;
        if (img == NULL || !NativeAdapter_GroupReady(NG_VAR64)) return NULL;
        inst = ((VarFactoryFn)(img + NativeAdapter_Symbol(NSY_VAR_FACTORY)))();
        if (inst != NULL) *(void**)inst = slot->blockVt + 1;
        return inst;
    }
    return Effect_NewInstance(slot->def.vt);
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
    if (g_triggers[slotIndex] != NULL && g_triggers[slotIndex]->state == PH_SLOT_ACTIVE
        && g_triggers[slotIndex]->kind == HOI4_TRIGGER_BOOL) {
        HostTriggerSlot* slot = g_triggers[slotIndex];
        pluginIndex = slot->pluginIndex;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex] != NULL
            && PluginIsActiveState(g_plugins[pluginIndex]->state)) {
            fn = slot->evalBool;
            userData = slot->userData;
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

    {
        LONGLONG t0 = ProfNowTicks();
        __try {
            res = fn(&call, userData);
        } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
            MarkPluginFaulted(pluginIndex, excCode, "TRG_BOOL");
            return 0;
        }
        if (g_triggers[slotIndex] != NULL) {
            ProfAddSlotTiming(&g_triggers[slotIndex]->profCalls, &g_triggers[slotIndex]->profTotalUs,
                &g_triggers[slotIndex]->profMaxUs, ProfTicksToUs(ProfNowTicks() - t0));
        }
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
    if (g_triggers[slotIndex] != NULL && g_triggers[slotIndex]->state == PH_SLOT_ACTIVE
        && g_triggers[slotIndex]->kind == HOI4_TRIGGER_VALUE) {
        HostTriggerSlot* slot = g_triggers[slotIndex];
        pluginIndex = slot->pluginIndex;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex] != NULL
            && PluginIsActiveState(g_plugins[pluginIndex]->state)) {
            fn = slot->evalValue;
            userData = slot->userData;
        }
    }
    ReleaseSRWLockShared(&g_hostLock);
    if (fn == NULL) return 0;

    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.raw_scope = rawScope;
    call.scope_mask = mask;
    call.is_multiplayer = isMp;

    {
        LONGLONG t0 = ProfNowTicks();
        __try {
            res = fn(&call, userData);
        } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
            MarkPluginFaulted(pluginIndex, excCode, "TRG_VAL");
            return 0;
        }
        if (g_triggers[slotIndex] != NULL) {
            ProfAddSlotTiming(&g_triggers[slotIndex]->profCalls, &g_triggers[slotIndex]->profTotalUs,
                &g_triggers[slotIndex]->profMaxUs, ProfTicksToUs(ProfNowTicks() - t0));
        }
    }
    return (long long)res;
}

static int DispatchTrgVar(int slotIndex, void* rawScope, unsigned int mask,
                          void* container, const char* varName,
                          int hasIdx, int varIdx, int isCount,
                          int compareToken, long long rhsFixed, long long* outLeft)
{
    Hoi4TriggerVarFn fn = NULL;
    void* userData = NULL;
    int pluginIndex = -1;
    int isMp;
    Hoi4VarTriggerCall call;
    int64_t left = 0;
    int32_t ok = 0;
    DWORD excCode = 0;

    if (outLeft != NULL) *outLeft = 0;
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_TRIGGERS || outLeft == NULL) return 0;
    isMp = HostIsMultiplayer();
    AcquireSRWLockShared(&g_hostLock);
    if (g_triggers[slotIndex] != NULL && g_triggers[slotIndex]->state == PH_SLOT_ACTIVE
        && g_triggers[slotIndex]->kind == HOI4_TRIGGER_VAR_VALUE) {
        HostTriggerSlot* slot = g_triggers[slotIndex];
        pluginIndex = slot->pluginIndex;
        if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex] != NULL
            && PluginIsActiveState(g_plugins[pluginIndex]->state)) {
            fn = slot->evalVar;
            userData = slot->userData;
        }
    }
    ReleaseSRWLockShared(&g_hostLock);
    if (fn == NULL) return 0;

    memset(&call, 0, sizeof(call));
    call.struct_size = sizeof(call);
    call.raw_scope = rawScope;
    call.scope_mask = mask;
    call.is_multiplayer = isMp;
    call.var_name = varName != NULL ? varName : "";
    call.var_container = (Hoi4VarContainer)container;
    call.has_var_index = hasIdx;
    call.var_index = varIdx;
    call.is_var_count = isCount;
    call.compare_op = MapCompareToken(compareToken);
    call.rhs_fixed = (int64_t)rhsFixed;

    {
        LONGLONG t0 = ProfNowTicks();
        __try {
            ok = fn(&call, &left, userData);
        } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
            MarkPluginFaulted(pluginIndex, excCode, "TRG_VAR");
            return 0;
        }
        if (g_triggers[slotIndex] != NULL) {
            ProfAddSlotTiming(&g_triggers[slotIndex]->profCalls, &g_triggers[slotIndex]->profTotalUs,
                &g_triggers[slotIndex]->profMaxUs, ProfTicksToUs(ProfNowTicks() - t0));
        }
    }
    if (!ok) return 0;
    *outLeft = (long long)left;
    return 1;
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
static HostTriggerSlot* TriggerSlotFromSelf(void* self)
{
    void* vt;
    HostTriggerSlot* slot;
    if (self == NULL || !ConsoleCmd_IsReadable(self, sizeof(void*))) return NULL;
    vt = *(void**)self;
    if (vt == NULL) return NULL;
    slot = CONTAINING_RECORD((void**)vt - 1, HostTriggerSlot, def.vtStorage);
    if (!ConsoleCmd_IsReadable(slot, sizeof(HostTriggerSlot))) return NULL;
    if (slot->magic != PH_TRG_MAGIC || slot->slotIndex < 0 || slot->slotIndex >= PLUGIN_HOST_MAX_TRIGGERS) return NULL;
    return slot;
}

static int __fastcall SharedTrgPred(void* self, void* scope)
{
    HostTriggerSlot* slot = TriggerSlotFromSelf(self);
    return slot != NULL ? DispatchTrgBool(slot->slotIndex, self, scope) : 0;
}

static long long __fastcall SharedTrgVal(void* self, const TriggerScopeView* sv)
{
    HostTriggerSlot* slot = TriggerSlotFromSelf(self);
    return slot != NULL ? DispatchTrgValue(slot->slotIndex, sv ? sv->nativeContext : NULL, sv ? sv->mask : 0u) : 0;
}

static long long* __fastcall SharedTrgValGetter(void* self, long long* out, void* ctx)
{
    TriggerScopeView sv;
    *out = Trigger_ScopeView(ctx, &sv) ? SharedTrgVal(self, &sv) : 0;
    return out;
}

static int __fastcall SharedTrgVarOperandReader(void* self, const TriggerScopeView* sv, unsigned int offset, long long* out)
{
    HostTriggerSlot* slot;
    void* container = NULL;
    char varName[PH_VAR_NAME_MAX];
    int varIdx = 0, hasIdx = 0, isCount = 0;
    long long rhs = 0;
    int token = 0;
    unsigned int firstOff = NativeAdapter_Field(NFL_PARAM_FIRST);
    unsigned int secondOff = NativeAdapter_Field(NFL_TRIGGER_RHS);
    unsigned int cmpOff = NativeAdapter_Field(NFL_TRIGGER_COMPARE);

    if (offset != firstOff) return Trigger_ReadRawParameter(self, sv, offset, out);
    slot = TriggerSlotFromSelf(self);
    if (slot == NULL || sv == NULL || out == NULL) return 0;
    varName[0] = 0;
    if (!Array64_DecodeBlockTarget(self, sv->nativeContext, firstOff,
            &container, varName, sizeof(varName), &varIdx, &hasIdx, &isCount)) return 0;
    Trigger_ReadRawParameter(self, sv, secondOff, &rhs);
    if (cmpOff != 0 && ConsoleCmd_IsReadable((unsigned char*)self + cmpOff, 4)) {
        token = *(int*)((unsigned char*)self + cmpOff);
    }
    return DispatchTrgVar(slot->slotIndex, sv->nativeContext, sv->mask,
        container, varName, hasIdx, varIdx, isCount, token, rhs, out);
}

static unsigned char __fastcall SharedTrgEval(void* self, void* scope)
{
    HostTriggerSlot* slot = TriggerSlotFromSelf(self);
    if (slot == NULL) return 0;
    if (slot->kind == HOI4_TRIGGER_VALUE) {
        return Trigger_EvaluateValue(self, scope, SharedTrgVal);
    }
    if (slot->kind == HOI4_TRIGGER_VAR_VALUE) {
        TriggerScopeView view;
        long long lhs = 0, rhs = 0;
        unsigned int firstOff = NativeAdapter_Field(NFL_PARAM_FIRST);
        unsigned int secondOff = NativeAdapter_Field(NFL_TRIGGER_RHS);
        unsigned int cmpOff = NativeAdapter_Field(NFL_TRIGGER_COMPARE);
        if (!Trigger_ScopeView(scope, &view)) return 0;
        if (!SharedTrgVarOperandReader(self, &view, secondOff, &rhs)) return 0;
        if (!SharedTrgVarOperandReader(self, &view, firstOff, &lhs)) return 0;
        if (cmpOff == 0 || !ConsoleCmd_IsReadable((unsigned char*)self + cmpOff, 4)) return 0;
        return (unsigned char)Trigger_CompareRaw(lhs, rhs, *(int*)((unsigned char*)self + cmpOff));
    }
    return Trigger_EvaluateBool(self, scope, SharedTrgPred);
}

static void* __fastcall SharedTrgTooltip(void* self, void* out, void* ctx, unsigned char inv, int indent)
{
    HostTriggerSlot* slot = TriggerSlotFromSelf(self);
    if (slot == NULL) return out;
    if (slot->kind == HOI4_TRIGGER_VALUE || slot->kind == HOI4_TRIGGER_VAR_VALUE) {
        return Trigger_TypedTooltip(&slot->def, self, out, ctx, inv, indent);
    }
    (void)indent;
    return Trigger_BuildTooltip(self, out, ctx, inv, slot->locKey);
}

void* __fastcall PluginHost_DispatchTrgFactory(int slotIndex)
{
    HostTriggerSlot* slot;
    if (slotIndex < 0 || slotIndex >= PLUGIN_HOST_MAX_TRIGGERS) return NULL;
    slot = g_triggers[slotIndex];
    if (slot == NULL) return NULL;
    if (slot->kind == HOI4_TRIGGER_VALUE || slot->kind == HOI4_TRIGGER_VAR_VALUE) {
        return Trigger_NewTypedInstance(&slot->def);
    }
    return Trigger_NewInstance(slot->def.vtStorage + 1);
}
#endif

static int CommitEffectSlot(int slotIndex)
{
    int ok = 0;
    HostEffectSlot* slot = g_effects[slotIndex];
    if (slot == NULL) return 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.registerEffect != NULL) {
        ok = g_testBackend.registerEffect((int)slot->kind, slot->name, slot->desc, slot->locKey,
            (void*)slot->exec, (void*)(uintptr_t)(slotIndex + 1), (void*)(uintptr_t)(slotIndex + 1),
            (slot->flags & HOI4_REG_FLAG_SCOPE_ANY) ? 1 : 0);
    } else {
        ok = 1;
    }
#else
    memset(&slot->def, 0, sizeof(slot->def));
    slot->def.name = slot->name;
    slot->def.desc = slot->desc;
    slot->def.locKey = slot->locKey;
    slot->def.factory = g_effFacTrampolineTable[slotIndex];
    if (slot->kind == HOI4_EFFECT_VAR_VALUE) {
        unsigned char* img = (unsigned char*)GetModuleHandleA(NULL);
        unsigned int execSlot = EFF_VT_EXEC / 8;
        unsigned int tipSlot = EFF_VT_TOOLTIP / 8;
        int k;
        if (img != NULL && NativeAdapter_GroupReady(NG_VAR64) && NativeAdapter_GroupReady(NG_ARRAY64)
            && execSlot < 25 && tipSlot < 25) {
            unsigned int setVtRva = NativeAdapter_Symbol(NSY_A64_SET_VT);
            unsigned int entryVtRva = NativeAdapter_Symbol(NSY_VAR_ENTRY_VT);
            slot->blockVt[0] = *(void**)(img + setVtRva - 8);
            for (k = 0; k < 25; ++k) {
                slot->blockVt[k + 1] = *(void**)(img + setVtRva + (size_t)k * 8);
            }
            slot->blockVt[1 + execSlot] = (void*)SharedBlockEffExec;
            slot->blockVt[1 + tipSlot] = (void*)SharedBlockEffTooltip;
            slot->def.exec = SharedBlockEffExec;
            slot->def.tooltip = SharedBlockEffTooltip;
            slot->def.entryParser = *(void**)(img + entryVtRva);
            ok = Effect_RegistryRegisterChecked(&slot->def);
        }
    } else {
        slot->def.exec = SharedScalarEffExec;
        slot->def.tooltip = SharedScalarEffTooltip;
        if (slot->flags & HOI4_REG_FLAG_SCOPE_ANY) slot->def.supportedScopes = Effect_ScopeAny;
        ok = Effect_RegistryRegisterChecked(&slot->def);
    }
#endif
    AcquireSRWLockExclusive(&g_hostLock);
    slot->state = ok ? PH_SLOT_ACTIVE : PH_SLOT_FAILED;
    if (ok && slot->pluginIndex >= 0 && slot->pluginIndex < g_pluginCount && g_plugins[slot->pluginIndex] != NULL) {
        ++g_plugins[slot->pluginIndex]->effectCount;
    }
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] effect %s (kind=%u) -> %s", slot->name, slot->kind, ok ? "OK" : "FAILED");
    return ok;
}

static int CommitTriggerSlot(int slotIndex)
{
    int ok = 0;
    HostTriggerSlot* slot = g_triggers[slotIndex];
    if (slot == NULL) return 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.registerTrigger != NULL) {
        void* fn = slot->kind == HOI4_TRIGGER_VALUE ? (void*)slot->evalValue
            : (slot->kind == HOI4_TRIGGER_VAR_VALUE ? (void*)slot->evalVar : (void*)slot->evalBool);
        ok = g_testBackend.registerTrigger((int)slot->kind, slot->name, slot->desc, slot->locKey,
            fn, (void*)(uintptr_t)(slotIndex + 1), (void*)(uintptr_t)(slotIndex + 1),
            slot->kind == HOI4_TRIGGER_VALUE ? (void*)slot->evalValue : NULL);
    } else {
        ok = 1;
    }
#else
    memset(&slot->def, 0, sizeof(slot->def));
    slot->def.name = slot->name;
    slot->def.desc = slot->desc;
    slot->def.locKey = slot->locKey;
    slot->def.eval = SharedTrgEval;
    slot->def.factory = g_trgFacTrampolineTable[slotIndex];
    slot->def.tooltip = SharedTrgTooltip;
    if (slot->kind == HOI4_TRIGGER_VALUE) {
        slot->def.parameterTemplate = TRG_TEMPLATE_VALUE;
        slot->def.valueGetter = (void*)SharedTrgValGetter;
        ok = Trigger_RegistryRegister(&slot->def);
    } else if (slot->kind == HOI4_TRIGGER_VAR_VALUE) {
        if (NativeAdapter_GroupReady(NG_ARRAY64)) {
            slot->def.parameterTemplate = TRG_TEMPLATE_VARIABLE;
            slot->def.operandReader = SharedTrgVarOperandReader;
            ok = Trigger_RegistryRegister(&slot->def);
        }
    } else {
        slot->def.parameterTemplate = TRG_TEMPLATE_BOOL;
        ok = Trigger_RegistryRegister(&slot->def);
    }
#endif
    AcquireSRWLockExclusive(&g_hostLock);
    slot->state = ok ? PH_SLOT_ACTIVE : PH_SLOT_FAILED;
    if (ok && slot->pluginIndex >= 0 && slot->pluginIndex < g_pluginCount && g_plugins[slot->pluginIndex] != NULL) {
        ++g_plugins[slot->pluginIndex]->triggerCount;
    }
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] trigger %s (kind=%u) -> %s", slot->name, slot->kind, ok ? "OK" : "FAILED");
    return ok;
}

static int CommitCommandSlot(int slotIndex)
{
    int ok = 0;
    HostCommandSlot* slot = g_commands[slotIndex];
    if (slot == NULL) return 0;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.registerCommand != NULL) {
        ok = g_testBackend.registerCommand(slot->name, slot->alias[0] ? slot->alias : NULL,
            slot->desc, slot->argCount, (void*)slot->handler);
    } else {
        ok = 1;
    }
#else
    {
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
        def.handler = g_cmdTrampolineTable[slotIndex];
        ok = ConsoleCmd_RegisterAll(&def, 1) == 1;
    }
#endif
    AcquireSRWLockExclusive(&g_hostLock);
    slot->state = ok ? PH_SLOT_ACTIVE : PH_SLOT_FAILED;
    if (ok && slot->pluginIndex >= 0 && slot->pluginIndex < g_pluginCount && g_plugins[slot->pluginIndex] != NULL) {
        ++g_plugins[slot->pluginIndex]->commandCount;
    }
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] command %s -> %s", slot->name, ok ? "OK" : "FAILED");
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
            CopyStrSafe(tag, sizeof(tag), g_plugins[idx]->id[0] ? g_plugins[idx]->id : g_plugins[idx]->fileName);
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
    HostCommandSlot* slot;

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
        if (g_commands[i] == NULL || g_commands[i]->state == PH_SLOT_FREE) {
            slotIdx = (int)i;
            break;
        }
    }
    if (slotIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    if (g_commands[slotIdx] == NULL) {
        g_commands[slotIdx] = (HostCommandSlot*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HostCommandSlot));
        if (g_commands[slotIdx] == NULL) {
            ReleaseSRWLockExclusive(&g_hostLock);
            return HOI4_ERR_INTERNAL;
        }
    }
    slot = g_commands[slotIdx];
    memset(slot, 0, sizeof(*slot));
    slot->state = PH_SLOT_QUEUED;
    slot->slotIndex = slotIdx;
    slot->pluginIndex = pluginIdx;
    CopyStrSafe(slot->name, sizeof(slot->name), desc->name);
    if (desc->alias != NULL) CopyStrSafe(slot->alias, sizeof(slot->alias), desc->alias);
    CopyStrSafe(slot->desc, sizeof(slot->desc), desc->description);
    slot->argCount = (int)desc->arg_count;
    for (i = 0; i < desc->arg_count; ++i) {
        CopyStrSafe(slot->argNames[i], sizeof(slot->argNames[i]),
            (desc->arg_names[i] != NULL && desc->arg_names[i][0] != 0) ? desc->arg_names[i] : "<arg>");
    }
    slot->flags = desc->flags;
    slot->userData = desc->user_data;
    slot->handler = desc->handler;
    if (slotIdx + 1 > g_commandHighWater) g_commandHighWater = slotIdx + 1;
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
    uint32_t kind = HOI4_EFFECT_SCALAR;
    HostEffectSlot* slot;

    if (desc == NULL || desc->struct_size < PH_EFF_DESC_MIN_SIZE || desc->struct_size > sizeof(Hoi4EffectDesc)) {
        return HOI4_ERR_INVALID_ARG;
    }
    if (desc->struct_size >= sizeof(Hoi4EffectDesc)) kind = desc->kind;
    if (kind != HOI4_EFFECT_SCALAR && kind != HOI4_EFFECT_VAR_VALUE) return HOI4_ERR_INVALID_ARG;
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
        if (g_effects[i] == NULL || g_effects[i]->state == PH_SLOT_FREE) {
            slotIdx = i;
            break;
        }
    }
    if (slotIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    if (g_effects[slotIdx] == NULL) {
        g_effects[slotIdx] = (HostEffectSlot*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HostEffectSlot));
        if (g_effects[slotIdx] == NULL) {
            ReleaseSRWLockExclusive(&g_hostLock);
            return HOI4_ERR_INTERNAL;
        }
    }
    slot = g_effects[slotIdx];
    memset(slot, 0, sizeof(*slot));
    slot->magic = PH_EFF_MAGIC;
    slot->state = PH_SLOT_QUEUED;
    slot->slotIndex = slotIdx;
    slot->pluginIndex = pluginIdx;
    slot->kind = kind;
    CopyStrSafe(slot->name, sizeof(slot->name), desc->name);
    CopyStrSafe(slot->desc, sizeof(slot->desc), desc->description);
    CopyStrSafe(slot->locKey, sizeof(slot->locKey),
        (desc->loc_key != NULL && desc->loc_key[0] != 0) ? desc->loc_key : desc->name);
    slot->flags = desc->flags;
    slot->userData = desc->user_data;
    slot->exec = desc->exec;
    if (slotIdx + 1 > g_effectHighWater) g_effectHighWater = slotIdx + 1;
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
    Hoi4TriggerVarFn evalVar = NULL;
    HostTriggerSlot* slot;

    if (desc == NULL || desc->struct_size < PH_TRG_DESC_MIN_SIZE || desc->struct_size > sizeof(Hoi4TriggerDesc)) {
        return HOI4_ERR_INVALID_ARG;
    }
    if (desc->struct_size >= sizeof(Hoi4TriggerDesc)) evalVar = desc->eval_var;
    if (!IsValidScriptName(desc->name) || desc->description == NULL || desc->description[0] == 0) {
        return HOI4_ERR_INVALID_NAME;
    }
    if (desc->kind == HOI4_TRIGGER_BOOL) {
        if (desc->eval_bool == NULL) return HOI4_ERR_INVALID_ARG;
    } else if (desc->kind == HOI4_TRIGGER_VALUE) {
        if (desc->eval_value == NULL) return HOI4_ERR_INVALID_ARG;
    } else if (desc->kind == HOI4_TRIGGER_VAR_VALUE) {
        if (evalVar == NULL) return HOI4_ERR_INVALID_ARG;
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
        if (g_triggers[i] == NULL || g_triggers[i]->state == PH_SLOT_FREE) {
            slotIdx = i;
            break;
        }
    }
    if (slotIdx < 0) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    if (g_triggers[slotIdx] == NULL) {
        g_triggers[slotIdx] = (HostTriggerSlot*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HostTriggerSlot));
        if (g_triggers[slotIdx] == NULL) {
            ReleaseSRWLockExclusive(&g_hostLock);
            return HOI4_ERR_INTERNAL;
        }
    }
    slot = g_triggers[slotIdx];
    memset(slot, 0, sizeof(*slot));
    slot->magic = PH_TRG_MAGIC;
    slot->state = PH_SLOT_QUEUED;
    slot->slotIndex = slotIdx;
    slot->pluginIndex = pluginIdx;
    slot->kind = desc->kind;
    CopyStrSafe(slot->name, sizeof(slot->name), desc->name);
    CopyStrSafe(slot->desc, sizeof(slot->desc), desc->description);
    CopyStrSafe(slot->locKey, sizeof(slot->locKey),
        (desc->loc_key != NULL && desc->loc_key[0] != 0) ? desc->loc_key : desc->name);
    slot->flags = desc->flags;
    slot->userData = desc->user_data;
    slot->evalBool = desc->eval_bool;
    slot->evalValue = desc->eval_value;
    slot->evalVar = evalVar;
    if (slotIdx + 1 > g_triggerHighWater) g_triggerHighWater = slotIdx + 1;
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

static Hoi4Status ValidateWriteCaller(Hoi4PluginHandle self)
{
    int idx;
    AcquireSRWLockShared(&g_hostLock);
    idx = IsPluginHandleValidLocked(self, 0);
    ReleaseSRWLockShared(&g_hostLock);
    if (idx < 0) return HOI4_ERR_INVALID_ARG;
    if (HostIsMultiplayer() != 0) return HOI4_ERR_MULTIPLAYER_BLOCKED;
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL Svc_SetDateText(Hoi4PluginHandle self, const char* text)
{
    Hoi4Status st;
    if (text == NULL || text[0] == 0) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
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
    Hoi4Status st;
    if (unit < HOI4_DATE_UNIT_YEAR || unit > HOI4_DATE_UNIT_HOUR) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.addDate == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.addDate(unit, delta) ? HOI4_OK : HOI4_ERR_INTERNAL;
#else
    if (!NativeAdapter_GroupReady(NG_GAMEDATE)) return HOI4_ERR_UNAVAILABLE;
    return GameDate_Add(unit, delta) ? HOI4_OK : HOI4_ERR_INTERNAL;
#endif
}

static Hoi4Status HOI4_CALL Svc_Var64ReadScalar(Hoi4VarContainer container, const char* name, int64_t* outFixed)
{
    long long raw = 0;
    if (container == NULL || name == NULL || name[0] == 0 || outFixed == NULL) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readScalar == NULL) return HOI4_ERR_UNAVAILABLE;
    if (!g_testBackend.readScalar(container, name, &raw)) return HOI4_ERR_NOT_FOUND;
    *outFixed = (int64_t)raw;
    return HOI4_OK;
#else
    if (!NativeAdapter_GroupReady(NG_VAR64)) return HOI4_ERR_UNAVAILABLE;
    if (!Var64_ReadContainerAnyRaw(container, name, &raw)) return HOI4_ERR_NOT_FOUND;
    *outFixed = (int64_t)raw;
    return HOI4_OK;
#endif
}

static Hoi4Status HOI4_CALL Svc_Var64WriteScalar(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int64_t valueFixed)
{
    Hoi4Status st;
    if (container == NULL || name == NULL || name[0] == 0) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.writeScalar == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.writeScalar(container, name, (long long)valueFixed) ? HOI4_OK : HOI4_ERR_INTERNAL;
#else
    if (!NativeAdapter_GroupReady(NG_VAR64) || !NativeAdapter_GroupReady(NG_ARRAY64)) return HOI4_ERR_UNAVAILABLE;
    return Var64_WriteContainerRaw(container, name, (long long)valueFixed) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
#endif
}

static Hoi4Status HOI4_CALL Svc_Var64ReadArrayLen(Hoi4VarContainer container, const char* name, int32_t* outLen)
{
    int len = 0;
    if (container == NULL || name == NULL || name[0] == 0 || outLen == NULL) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readArrayLen == NULL) return HOI4_ERR_UNAVAILABLE;
    if (!g_testBackend.readArrayLen(container, name, &len)) return HOI4_ERR_NOT_FOUND;
    *outLen = (int32_t)len;
    return HOI4_OK;
#else
    if (!NativeAdapter_GroupReady(NG_ARRAY64)) return HOI4_ERR_UNAVAILABLE;
    if (!Array64_ApiReadLen(container, name, &len)) return HOI4_ERR_NOT_FOUND;
    *outLen = (int32_t)len;
    return HOI4_OK;
#endif
}

static Hoi4Status HOI4_CALL Svc_Var64ReadArrayElem(Hoi4VarContainer container, const char* name, int32_t index, int64_t* outFixed)
{
    long long raw = 0;
    if (container == NULL || name == NULL || name[0] == 0 || index < 0 || outFixed == NULL) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readArrayElem == NULL) return HOI4_ERR_UNAVAILABLE;
    if (!g_testBackend.readArrayElem(container, name, index, &raw)) return HOI4_ERR_NOT_FOUND;
    *outFixed = (int64_t)raw;
    return HOI4_OK;
#else
    if (!NativeAdapter_GroupReady(NG_ARRAY64)) return HOI4_ERR_UNAVAILABLE;
    if (!Array64_ApiReadElem(container, name, index, &raw)) return HOI4_ERR_NOT_FOUND;
    *outFixed = (int64_t)raw;
    return HOI4_OK;
#endif
}

static Hoi4Status RunArrayServiceOp(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name,
                                    int op, int index, int indexed, long long rhs)
{
    Hoi4Status st;
    int rc;
    if (container == NULL || name == NULL || name[0] == 0) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.runArrayOp == NULL) return HOI4_ERR_UNAVAILABLE;
    rc = g_testBackend.runArrayOp(container, name, op, index, indexed, rhs);
    return rc == 0 ? HOI4_OK : HOI4_ERR_INTERNAL;
#else
    if (!NativeAdapter_GroupReady(NG_ARRAY64)) return HOI4_ERR_UNAVAILABLE;
    rc = Array64_ApiRunOp(container, name, op, index, indexed, rhs, 0);
    return rc == 0 ? HOI4_OK : HOI4_ERR_INTERNAL;
#endif
}

static Hoi4Status HOI4_CALL Svc_Var64WriteArrayElem(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int32_t index, int64_t valueFixed)
{
    if (index < 0) return HOI4_ERR_INVALID_ARG;
    return RunArrayServiceOp(self, container, name, 6, index, 1, (long long)valueFixed);
}

static Hoi4Status HOI4_CALL Svc_Var64CreateArray(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int32_t initialLen)
{
    if (initialLen < 0 || initialLen > 4096) return HOI4_ERR_INVALID_ARG;
    return RunArrayServiceOp(self, container, name, 0, 0, 0, (long long)initialLen * HOI4_FIXED_SCALE);
}

static Hoi4Status HOI4_CALL Svc_Var64AppendArray(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int64_t valueFixed)
{
    return RunArrayServiceOp(self, container, name, 1, 0, 0, (long long)valueFixed);
}

static Hoi4Status HOI4_CALL Svc_Var64ResizeArray(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int32_t newLen)
{
    if (newLen < 0 || newLen > 4096) return HOI4_ERR_INVALID_ARG;
    return RunArrayServiceOp(self, container, name, 5, 0, 0, (long long)newLen * HOI4_FIXED_SCALE);
}

static Hoi4Status HOI4_CALL Svc_Var64ClearArray(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name)
{
    return RunArrayServiceOp(self, container, name, 4, 0, 0, 0);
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

static const Hoi4Var64ApiV1 g_var64ApiV1 = {
    sizeof(Hoi4Var64ApiV1),
    Svc_Var64ReadScalar,
    Svc_Var64WriteScalar,
    Svc_Var64ReadArrayLen,
    Svc_Var64ReadArrayElem,
    Svc_Var64WriteArrayElem,
    Svc_Var64CreateArray,
    Svc_Var64AppendArray,
    Svc_Var64ResizeArray,
    Svc_Var64ClearArray
};

static Hoi4Status HOI4_CALL Svc_WorldReadSummary(Hoi4WorldSummaryV1* outSummary)
{
    if (outSummary == NULL || outSummary->struct_size != sizeof(Hoi4WorldSummaryV1)) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readWorldSummary == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.readWorldSummary(outSummary);
#else
    return WorldRead_ReadSummary(outSummary);
#endif
}

static Hoi4Status HOI4_CALL Svc_WorldReadCountry(uint32_t countryId, Hoi4CountrySnapshotV1* outCountry)
{
    if (outCountry == NULL || outCountry->struct_size != sizeof(Hoi4CountrySnapshotV1)) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.readCountry == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.readCountry(countryId, outCountry);
#else
    return WorldRead_ReadCountry(countryId, outCountry);
#endif
}

static Hoi4Status HOI4_CALL Svc_WorldFindCountryByTag(const char* tag, uint32_t* outCountryId)
{
    if (tag == NULL || tag[0] == 0 || outCountryId == NULL) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    if (g_testBackend.findCountryByTag == NULL) return HOI4_ERR_UNAVAILABLE;
    return g_testBackend.findCountryByTag(tag, outCountryId);
#else
    return WorldRead_FindCountryByTag(tag, outCountryId);
#endif
}

static Hoi4Status HOI4_CALL Svc_ProfReadFrameStats(Hoi4FrameStatsV1* outStats)
{
    if (outStats == NULL || outStats->struct_size != sizeof(Hoi4FrameStatsV1)) return HOI4_ERR_INVALID_ARG;
    memset(outStats, 0, sizeof(*outStats));
    outStats->struct_size = sizeof(*outStats);
    AcquireSRWLockShared(&g_profLock);
    outStats->frame_count = g_frameCount;
    outStats->last_frame_us = g_frameLastUs;
    outStats->avg_frame_us = g_frameCount > 0 ? (g_frameTotalUs / g_frameCount) : 0;
    outStats->max_frame_us = g_frameMaxUs;
    outStats->spikes_over_33ms = g_frameSpikes33;
    outStats->spikes_over_100ms = g_frameSpikes100;
    ReleaseSRWLockShared(&g_profLock);
    return HOI4_OK;
}

static int CompareProfDesc(const void* a, const void* b)
{
    const Hoi4ProfEntryV1* ea = (const Hoi4ProfEntryV1*)a;
    const Hoi4ProfEntryV1* eb = (const Hoi4ProfEntryV1*)b;
    if (eb->total_us != ea->total_us) return eb->total_us > ea->total_us ? 1 : -1;
    if (eb->calls != ea->calls) return eb->calls > ea->calls ? 1 : -1;
    return strcmp(ea->name, eb->name);
}

static void CollectProfTop(Hoi4ProfEntryV1* out, uint32_t maxOut, uint32_t* outCount)
{
    Hoi4ProfEntryV1 buf[64];
    uint32_t n = 0;
    uint32_t cap = maxOut < 64u ? maxOut : 64u;
    int i;

    if (outCount != NULL) *outCount = 0;
    if (out == NULL || cap == 0) return;

    AcquireSRWLockShared(&g_hostLock);
    AcquireSRWLockShared(&g_profLock);
    for (i = 0; i < g_commandHighWater; ++i) {
        HostCommandSlot* s = g_commands[i];
        if (s == NULL || s->state != PH_SLOT_ACTIVE || s->profCalls == 0) continue;
        if (n < 64u) {
            Hoi4ProfEntryV1* e = &buf[n++];
            memset(e, 0, sizeof(*e));
            e->struct_size = sizeof(*e);
            e->kind = HOI4_PROF_KIND_COMMAND;
            if (s->pluginIndex >= 0 && s->pluginIndex < g_pluginCount && g_plugins[s->pluginIndex] != NULL) {
                CopyStrSafe(e->plugin_id, sizeof(e->plugin_id), g_plugins[s->pluginIndex]->id);
            }
            CopyStrSafe(e->name, sizeof(e->name), s->name);
            e->calls = s->profCalls;
            e->total_us = s->profTotalUs;
            e->max_us = s->profMaxUs;
        }
    }
    for (i = 0; i < g_effectHighWater; ++i) {
        HostEffectSlot* s = g_effects[i];
        if (s == NULL || s->state != PH_SLOT_ACTIVE || s->profCalls == 0) continue;
        if (n < 64u) {
            Hoi4ProfEntryV1* e = &buf[n++];
            memset(e, 0, sizeof(*e));
            e->struct_size = sizeof(*e);
            e->kind = HOI4_PROF_KIND_EFFECT;
            if (s->pluginIndex >= 0 && s->pluginIndex < g_pluginCount && g_plugins[s->pluginIndex] != NULL) {
                CopyStrSafe(e->plugin_id, sizeof(e->plugin_id), g_plugins[s->pluginIndex]->id);
            }
            CopyStrSafe(e->name, sizeof(e->name), s->name);
            e->calls = s->profCalls;
            e->total_us = s->profTotalUs;
            e->max_us = s->profMaxUs;
        }
    }
    for (i = 0; i < g_triggerHighWater; ++i) {
        HostTriggerSlot* s = g_triggers[i];
        if (s == NULL || s->state != PH_SLOT_ACTIVE || s->profCalls == 0) continue;
        if (n < 64u) {
            Hoi4ProfEntryV1* e = &buf[n++];
            memset(e, 0, sizeof(*e));
            e->struct_size = sizeof(*e);
            e->kind = HOI4_PROF_KIND_TRIGGER;
            if (s->pluginIndex >= 0 && s->pluginIndex < g_pluginCount && g_plugins[s->pluginIndex] != NULL) {
                CopyStrSafe(e->plugin_id, sizeof(e->plugin_id), g_plugins[s->pluginIndex]->id);
            }
            CopyStrSafe(e->name, sizeof(e->name), s->name);
            e->calls = s->profCalls;
            e->total_us = s->profTotalUs;
            e->max_us = s->profMaxUs;
        }
    }
    for (i = 0; i < PH_PROF_ZONES_MAX; ++i) {
        if (!g_profZones[i].used || g_profZones[i].calls == 0) continue;
        if (n < 64u) {
            Hoi4ProfEntryV1* e = &buf[n++];
            memset(e, 0, sizeof(*e));
            e->struct_size = sizeof(*e);
            e->kind = HOI4_PROF_KIND_ZONE;
            CopyStrSafe(e->plugin_id, sizeof(e->plugin_id), g_profZones[i].pluginId);
            CopyStrSafe(e->name, sizeof(e->name), g_profZones[i].name);
            e->calls = g_profZones[i].calls;
            e->total_us = g_profZones[i].totalUs;
            e->max_us = g_profZones[i].maxUs;
        }
    }
    ReleaseSRWLockShared(&g_profLock);
    ReleaseSRWLockShared(&g_hostLock);

    if (n > 1u) qsort(buf, n, sizeof(buf[0]), CompareProfDesc);
    if (n > cap) n = cap;
    if (n > 0u) memcpy(out, buf, (size_t)n * sizeof(buf[0]));
    if (outCount != NULL) *outCount = n;
}

static Hoi4Status HOI4_CALL Svc_ProfReadTopEntries(Hoi4ProfEntryV1* outEntries, uint32_t maxEntries, uint32_t* outCount)
{
    if (outEntries == NULL || maxEntries == 0 || outCount == NULL) return HOI4_ERR_INVALID_ARG;
    CollectProfTop(outEntries, maxEntries, outCount);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL Svc_ProfRecordZone(Hoi4PluginHandle self, const char* zoneName, uint64_t durationUs)
{
    char pid[36];
    int idx;
    int i, freeSlot = -1;

    if (zoneName == NULL || zoneName[0] == 0) return HOI4_ERR_INVALID_ARG;
    AcquireSRWLockShared(&g_hostLock);
    idx = IsPluginHandleValidLocked(self, 0);
    if (idx < 0) {
        ReleaseSRWLockShared(&g_hostLock);
        return HOI4_ERR_INVALID_ARG;
    }
    CopyStrSafe(pid, sizeof(pid), g_plugins[idx]->id);
    ReleaseSRWLockShared(&g_hostLock);

    AcquireSRWLockExclusive(&g_profLock);
    for (i = 0; i < PH_PROF_ZONES_MAX; ++i) {
        if (g_profZones[i].used && strcmp(g_profZones[i].pluginId, pid) == 0
            && strcmp(g_profZones[i].name, zoneName) == 0) {
            ++g_profZones[i].calls;
            g_profZones[i].totalUs += durationUs;
            if (durationUs > g_profZones[i].maxUs) g_profZones[i].maxUs = durationUs;
            ReleaseSRWLockExclusive(&g_profLock);
            return HOI4_OK;
        }
        if (!g_profZones[i].used && freeSlot < 0) freeSlot = i;
    }
    if (freeSlot < 0) {
        ReleaseSRWLockExclusive(&g_profLock);
        return HOI4_ERR_CAPACITY_FULL;
    }
    g_profZones[freeSlot].used = 1;
    CopyStrSafe(g_profZones[freeSlot].pluginId, sizeof(g_profZones[freeSlot].pluginId), pid);
    CopyStrSafe(g_profZones[freeSlot].name, sizeof(g_profZones[freeSlot].name), zoneName);
    g_profZones[freeSlot].calls = 1;
    g_profZones[freeSlot].totalUs = durationUs;
    g_profZones[freeSlot].maxUs = durationUs;
    ReleaseSRWLockExclusive(&g_profLock);
    return HOI4_OK;
}

static void ResetProfilerCounters(void)
{
    int i;
    AcquireSRWLockShared(&g_hostLock);
    AcquireSRWLockExclusive(&g_profLock);
    g_frameCount = 0;
    g_frameTotalUs = 0;
    g_frameLastUs = 0;
    g_frameMaxUs = 0;
    g_frameSpikes33 = 0;
    g_frameSpikes100 = 0;
    for (i = 0; i < g_commandHighWater; ++i) {
        if (g_commands[i] != NULL) { g_commands[i]->profCalls = 0; g_commands[i]->profTotalUs = 0; g_commands[i]->profMaxUs = 0; }
    }
    for (i = 0; i < g_effectHighWater; ++i) {
        if (g_effects[i] != NULL) { g_effects[i]->profCalls = 0; g_effects[i]->profTotalUs = 0; g_effects[i]->profMaxUs = 0; }
    }
    for (i = 0; i < g_triggerHighWater; ++i) {
        if (g_triggers[i] != NULL) { g_triggers[i]->profCalls = 0; g_triggers[i]->profTotalUs = 0; g_triggers[i]->profMaxUs = 0; }
    }
    memset(g_profZones, 0, sizeof(g_profZones));
    ReleaseSRWLockExclusive(&g_profLock);
    ReleaseSRWLockShared(&g_hostLock);
}

static Hoi4Status HOI4_CALL Svc_ProfReset(Hoi4PluginHandle self)
{
    int idx;
    AcquireSRWLockShared(&g_hostLock);
    idx = IsPluginHandleValidLocked(self, 0);
    ReleaseSRWLockShared(&g_hostLock);
    if (idx < 0) return HOI4_ERR_INVALID_ARG;
    ResetProfilerCounters();
    return HOI4_OK;
}

static const Hoi4WorldReadApiV1 g_worldReadApiV1 = {
    sizeof(Hoi4WorldReadApiV1),
    Svc_WorldReadSummary,
    Svc_WorldReadCountry,
    Svc_WorldFindCountryByTag
};

static const Hoi4ProfilerApiV1 g_profilerApiV1 = {
    sizeof(Hoi4ProfilerApiV1),
    Svc_ProfReadFrameStats,
    Svc_ProfReadTopEntries,
    Svc_ProfRecordZone,
    Svc_ProfReset
};

static Hoi4Status HOI4_CALL Svc_DefinesGetStats(Hoi4DefineStatsV1* outStats)
{
    if (outStats == NULL || outStats->struct_size != sizeof(Hoi4DefineStatsV1)) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    return Defines_GetStats(outStats) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesDescribe(const char* name, int32_t index, Hoi4DefineInfoV1* outInfo)
{
    if (name == NULL || name[0] == 0 || outInfo == NULL || outInfo->struct_size != sizeof(Hoi4DefineInfoV1)) {
        return HOI4_ERR_INVALID_ARG;
    }
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_Describe(name, (int)index, outInfo, NULL, 0, NULL, 0) ? HOI4_OK : HOI4_ERR_NOT_FOUND;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesReadFixed(const char* name, int32_t index, int64_t* outFixed)
{
    if (name == NULL || name[0] == 0 || outFixed == NULL) return HOI4_ERR_INVALID_ARG;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_ReadFixed(name, (int)index, outFixed) ? HOI4_OK : HOI4_ERR_NOT_FOUND;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesWriteFixed(Hoi4PluginHandle self, const char* name, int32_t index, int64_t valueFixed)
{
    Hoi4Status st;
    if (name == NULL || name[0] == 0) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_WriteFixed(name, (int)index, valueFixed, NULL, 0) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesAddFixed(Hoi4PluginHandle self, const char* name, int32_t index, int64_t deltaFixed, int64_t* outNewFixed)
{
    Hoi4Status st;
    if (name == NULL || name[0] == 0) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_AddFixed(name, (int)index, deltaFixed, outNewFixed, NULL, 0) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesReset(Hoi4PluginHandle self, const char* name, int32_t index)
{
    Hoi4Status st;
    if (name == NULL || name[0] == 0) return HOI4_ERR_INVALID_ARG;
    st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_Reset(name, (int)index, NULL, 0) ? HOI4_OK : HOI4_ERR_NOT_FOUND;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesResetAll(Hoi4PluginHandle self)
{
    Hoi4Status st = ValidateWriteCaller(self);
    if (st != HOI4_OK) return st;
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_ResetAll(NULL) ? HOI4_OK : HOI4_ERR_INTERNAL;
#endif
}

static Hoi4Status HOI4_CALL Svc_DefinesExportColdReport(const char* filePath, uint32_t* outColdCount)
{
#ifdef HOI4_PLUGIN_HOST_TEST_MODE
    (void)filePath; (void)outColdCount;
    return HOI4_ERR_UNAVAILABLE;
#else
    if (!Defines_IsReady()) return HOI4_ERR_UNAVAILABLE;
    return Defines_ExportColdReport(filePath, outColdCount, NULL, 0) ? HOI4_OK : HOI4_ERR_INTERNAL;
#endif
}

static const Hoi4DefinesApiV1 g_definesApiV1 = {
    sizeof(Hoi4DefinesApiV1),
    Svc_DefinesGetStats,
    Svc_DefinesDescribe,
    Svc_DefinesReadFixed,
    Svc_DefinesWriteFixed,
    Svc_DefinesAddFixed,
    Svc_DefinesReset,
    Svc_DefinesResetAll,
    Svc_DefinesExportColdReport
};

static const void* HOI4_CALL Api_QueryInterface(const char* name, uint32_t version)
{
    if (name == NULL || version != 1u) return NULL;
    if (strcmp(name, HOI4_IFACE_CAMERA_V1) == 0) return &g_cameraApiV1;
    if (strcmp(name, HOI4_IFACE_DATE_V1) == 0) return &g_dateApiV1;
    if (strcmp(name, HOI4_IFACE_VAR64_V1) == 0) return &g_var64ApiV1;
    if (strcmp(name, HOI4_IFACE_WORLD_READ_V1) == 0) return &g_worldReadApiV1;
    if (strcmp(name, HOI4_IFACE_PROFILER_V1) == 0) return &g_profilerApiV1;
    if (strcmp(name, HOI4_IFACE_DEFINES_V1) == 0) return &g_definesApiV1;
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
    for (i = 0; i < g_commandHighWater; ++i) {
        if (g_commands[i] != NULL && g_commands[i]->pluginIndex == pluginIdx && g_commands[i]->state == PH_SLOT_QUEUED) {
            memset(g_commands[i], 0, sizeof(*g_commands[i]));
        }
    }
    for (i = 0; i < g_effectHighWater; ++i) {
        if (g_effects[i] != NULL && g_effects[i]->pluginIndex == pluginIdx && g_effects[i]->state == PH_SLOT_QUEUED) {
            memset(g_effects[i], 0, sizeof(*g_effects[i]));
        }
    }
    for (i = 0; i < g_triggerHighWater; ++i) {
        if (g_triggers[i] != NULL && g_triggers[i]->pluginIndex == pluginIdx && g_triggers[i]->state == PH_SLOT_QUEUED) {
            memset(g_triggers[i], 0, sizeof(*g_triggers[i]));
        }
    }
}

static int HasDuplicatePluginIdLocked(int skipIdx, const char* id)
{
    int i;
    for (i = 0; i < g_pluginCount; ++i) {
        if (i == skipIdx || g_plugins[i] == NULL) continue;
        if (PluginIsActiveState(g_plugins[i]->state) && strcmp(g_plugins[i]->id, id) == 0) return 1;
    }
    return 0;
}

int PluginHost_RegisterBuiltin(const char* label, Hoi4SubPluginInitFn initFn)
{
    struct Hoi4PluginOpaque* p;
    int pluginIdx;
    Hoi4PluginManifest manifest;
    Hoi4Status st = HOI4_ERR_INTERNAL;
    DWORD excCode = 0;
    int hadException = 0;

    if (label == NULL || initFn == NULL) return 0;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_pluginCount >= PLUGIN_HOST_MAX_PLUGINS) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 0;
    }
    p = (struct Hoi4PluginOpaque*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct Hoi4PluginOpaque));
    if (p == NULL) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 0;
    }
    pluginIdx = g_pluginCount++;
    g_plugins[pluginIdx] = p;
    p->index = pluginIdx;
    p->state = PLUGIN_STATE_LOADING;
    CopyStrSafe(p->fileName, sizeof(p->fileName), label);
    ReleaseSRWLockExclusive(&g_hostLock);

    memset(&manifest, 0, sizeof(manifest));
    manifest.struct_size = sizeof(manifest);
    __try {
        st = initFn(&g_hostApi, p, &manifest);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        hadException = 1;
    }
    if (hadException) {
        AcquireSRWLockExclusive(&g_hostLock);
        RollbackPluginSlotsLocked(pluginIdx);
        ReleaseSRWLockExclusive(&g_hostLock);
        MarkPluginFaulted(pluginIdx, excCode, "BUILTIN_INIT");
        return 0;
    }
    if (st != HOI4_OK || manifest.struct_size != sizeof(Hoi4PluginManifest) || !IsValidIdentifier(manifest.id, 32)) {
        AcquireSRWLockExclusive(&g_hostLock);
        RollbackPluginSlotsLocked(pluginIdx);
        p->state = PLUGIN_STATE_DISABLED;
        CopyStrSafe(p->reason, sizeof(p->reason), st == HOI4_ERR_UNAVAILABLE ? "CAPABILITY_UNAVAILABLE" : "BUILTIN_INIT_SKIPPED");
        ReleaseSRWLockExclusive(&g_hostLock);
        HostLog("[platform] builtin %s skipped status=%d", label, (int)st);
        return 0;
    }

    AcquireSRWLockExclusive(&g_hostLock);
    if (HasDuplicatePluginIdLocked(pluginIdx, manifest.id)) {
        RollbackPluginSlotsLocked(pluginIdx);
        p->state = PLUGIN_STATE_REJECTED;
        CopyStrSafe(p->reason, sizeof(p->reason), "DUPLICATE_PLUGIN_ID");
        ReleaseSRWLockExclusive(&g_hostLock);
        return 0;
    }
    p->state = PLUGIN_STATE_BUILTIN;
    CopyStrSafe(p->id, sizeof(p->id), manifest.id);
    CopyStrSafe(p->name, sizeof(p->name), (manifest.name != NULL && manifest.name[0] != 0) ? manifest.name : manifest.id);
    CopyStrSafe(p->version, sizeof(p->version), (manifest.version != NULL && manifest.version[0] != 0) ? manifest.version : HOI4_PLUGIN_VER_STR);
    CopyStrSafe(p->author, sizeof(p->author), manifest.author != NULL ? manifest.author : "hoi4-plugin");
    CopyStrSafe(p->reason, sizeof(p->reason), "BUILTIN");
    p->flags = manifest.flags;
    p->userData = manifest.user_data;
    p->onEffectsReady = manifest.on_effects_ready;
    p->onTriggersReady = manifest.on_triggers_ready;
    p->onConsoleReady = manifest.on_console_ready;
    p->onGameReady = manifest.on_game_ready;
    p->onShutdown = manifest.on_shutdown;
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] builtin ready id=%s ver=%s", p->id, p->version);
    return 1;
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
    struct Hoi4PluginOpaque* p;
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
    p = (struct Hoi4PluginOpaque*)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(struct Hoi4PluginOpaque));
    if (p == NULL) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return;
    }
    pluginIdx = g_pluginCount++;
    g_plugins[pluginIdx] = p;
    p->index = pluginIdx;
    CopyStrSafe(p->fileName, sizeof(p->fileName), fileNameUtf8);
    if (IsDisabledInList(disabled, fileNameUtf8)) {
        p->state = PLUGIN_STATE_DISABLED;
        CopyStrSafe(p->reason, sizeof(p->reason), "DISABLED_IN_INI");
        ReleaseSRWLockExclusive(&g_hostLock);
        HostLog("[platform] plugin disabled by plugins.ini: %s", fileNameUtf8);
        return;
    }
    p->state = PLUGIN_STATE_LOADING;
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
        p->state = PLUGIN_STATE_REJECTED;
        CopyStrSafe(p->reason, sizeof(p->reason), buf);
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
        st = initFn(&g_hostApi, p, &manifest);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        hadException = 1;
    }
    if (hadException) {
        AcquireSRWLockExclusive(&g_hostLock);
        RollbackPluginSlotsLocked(pluginIdx);
        p->module = mod;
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
        p->state = PLUGIN_STATE_DISABLED;
        CopyStrSafe(p->id, sizeof(p->id), idCopy);
        CopyStrSafe(p->reason, sizeof(p->reason), "DISABLED_IN_INI");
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
        p->state = PLUGIN_STATE_REJECTED;
        CopyStrSafe(p->reason, sizeof(p->reason), "DUPLICATE_PLUGIN_ID");
        ReleaseSRWLockExclusive(&g_hostLock);
        FreeLibrary(mod);
        HostLog("[platform] duplicate plugin id rejected: %s (%s)", idCopy, fileNameUtf8);
        return;
    }
    p->module = mod;
    p->state = PLUGIN_STATE_LOADED;
    CopyStrSafe(p->id, sizeof(p->id), manifest.id);
    CopyStrSafe(p->name, sizeof(p->name),
        (manifest.name != NULL && manifest.name[0] != 0) ? manifest.name : manifest.id);
    CopyStrSafe(p->version, sizeof(p->version),
        (manifest.version != NULL && manifest.version[0] != 0) ? manifest.version : "0.0.0");
    CopyStrSafe(p->author, sizeof(p->author),
        manifest.author != NULL ? manifest.author : "");
    CopyStrSafe(p->reason, sizeof(p->reason), "LOADED");
    p->flags = manifest.flags;
    p->userData = manifest.user_data;
    p->onEffectsReady = manifest.on_effects_ready;
    p->onTriggersReady = manifest.on_triggers_ready;
    p->onConsoleReady = manifest.on_console_ready;
    p->onGameReady = manifest.on_game_ready;
    p->onShutdown = manifest.on_shutdown;
    ReleaseSRWLockExclusive(&g_hostLock);
    HostLog("[platform] loaded plugin id=%s ver=%s file=%s mp_safe=%d",
        p->id, p->version, fileNameUtf8,
        (manifest.flags & HOI4_PLUGIN_FLAG_MP_SAFE) ? 1 : 0);
    return;

reject_unload:
    AcquireSRWLockExclusive(&g_hostLock);
    RollbackPluginSlotsLocked(pluginIdx);
    p->state = PLUGIN_STATE_REJECTED;
    CopyStrSafe(p->reason, sizeof(p->reason), rejectReason);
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
    wchar_t (*names)[PH_NAME_MAX];
    int maxNames = PLUGIN_HOST_MAX_PLUGINS * 2;
    int count = 0;
    int i;
    DisabledList disabled;

    if (dirPath == NULL || dirPath[0] == 0) return 0;
    if (GetFileAttributesW(dirPath) == INVALID_FILE_ATTRIBUTES) return 0;

    ParseDisabledIni(dirPath, &disabled);
    if (_snwprintf_s(pattern, _countof(pattern), _TRUNCATE, L"%s\\*.dll", dirPath) < 0) return 0;

    find = FindFirstFileW(pattern, &fd);
    if (find == INVALID_HANDLE_VALUE) return 0;
    names = (wchar_t (*)[PH_NAME_MAX])HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (size_t)maxNames * sizeof(names[0]));
    if (names == NULL) {
        FindClose(find);
        return 0;
    }
    do {
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        if (count < maxNames) {
            if (wcsncpy_s(names[count], PH_NAME_MAX, fd.cFileName, _TRUNCATE) == 0) ++count;
        }
    } while (FindNextFileW(find, &fd));
    FindClose(find);

    if (count > 1) qsort(names, (size_t)count, sizeof(names[0]), CompareWideNames);
    for (i = 0; i < count; ++i) {
        LoadSinglePlugin(dirPath, names[i], &disabled);
    }
    HeapFree(GetProcessHeap(), 0, names);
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
    int builtinCount = 0;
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
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    Defines_Initialize();
    Perf_Initialize();
    BuiltinExtensions_RegisterAll();
#endif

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
        if (g_plugins[i] == NULL) continue;
        if (g_plugins[i]->state == PLUGIN_STATE_BUILTIN) ++builtinCount;
        else if (g_plugins[i]->state == PLUGIN_STATE_LOADED) ++loaded;
        else if (g_plugins[i]->state == PLUGIN_STATE_REJECTED || g_plugins[i]->state == PLUGIN_STATE_FAULTED) ++failed;
    }
    ReleaseSRWLockShared(&g_hostLock);

    if (loaded == 0 && failed == 0) {
        _snprintf_s(summary, sizeof(summary), _TRUNCATE, "READY_BUILTIN_%d_EXTERNAL_0", builtinCount);
    } else {
        _snprintf_s(summary, sizeof(summary), _TRUNCATE, "BUILTIN_%d_LOADED_%d_FAILED_%d", builtinCount, loaded, failed);
    }
    HostReport("platform.subplugins", 1, summary);
    HostLog("[platform] init complete: discovered=%d builtin=%d loaded=%d failed=%d dir=%s",
        g_pluginCount, builtinCount, loaded, failed, g_pluginsDirUtf8);
}

static void InvokeLifecycleCallback(int pluginIdx, void (HOI4_CALL *cb)(Hoi4PluginHandle, void*), void* userData, const char* tag)
{
    DWORD excCode = 0;
    if (cb == NULL || pluginIdx < 0 || pluginIdx >= g_pluginCount || g_plugins[pluginIdx] == NULL) return;
    __try {
        cb(g_plugins[pluginIdx], userData);
    } __except (excCode = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        MarkPluginFaulted(pluginIdx, excCode, tag);
    }
}

int PluginHost_RegisterEffectsStep(void)
{
    int i;
    int* queued = NULL;
    int queuedCount = 0;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_effectsDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 1;
    }
    g_phase = PH_PHASE_EFFECTS;
    if (g_effectHighWater > 0) {
        queued = (int*)HeapAlloc(GetProcessHeap(), 0, (size_t)g_effectHighWater * sizeof(int));
        if (queued != NULL) {
            for (i = 0; i < g_effectHighWater; ++i) {
                if (g_effects[i] != NULL && g_effects[i]->state == PH_SLOT_QUEUED) queued[queuedCount++] = i;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_hostLock);

    for (i = 0; i < queuedCount; ++i) CommitEffectSlot(queued[i]);
    if (queued != NULL) HeapFree(GetProcessHeap(), 0, queued);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i] != NULL && PluginIsActiveState(g_plugins[i]->state)) {
            cb = g_plugins[i]->onEffectsReady;
            ud = g_plugins[i]->userData;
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
    int* queued = NULL;
    int queuedCount = 0;
    int hostReadyOk = 1;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_triggersDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 1;
    }
    g_phase = PH_PHASE_TRIGGERS;
    if (g_triggerHighWater > 0) {
        queued = (int*)HeapAlloc(GetProcessHeap(), 0, (size_t)g_triggerHighWater * sizeof(int));
        if (queued != NULL) {
            for (i = 0; i < g_triggerHighWater; ++i) {
                if (g_triggers[i] != NULL && g_triggers[i]->state == PH_SLOT_QUEUED) queued[queuedCount++] = i;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_hostLock);

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    ph_host_ready_fill();
    hostReadyOk = Trigger_RegistryRegister(&ph_host_ready_def);
    if (!hostReadyOk) {
        if (queued != NULL) HeapFree(GetProcessHeap(), 0, queued);
        return 0;
    }
#else
    if (g_testBackend.registerTrigger != NULL) {
        hostReadyOk = g_testBackend.registerTrigger(HOI4_TRIGGER_BOOL, "hoi4_plugin_host_ready",
            "Host ready trigger.", "HOI4_PLUGIN_HOST_READY", NULL, NULL, NULL, NULL);
        if (!hostReadyOk) {
            if (queued != NULL) HeapFree(GetProcessHeap(), 0, queued);
            return 0;
        }
    }
#endif

    for (i = 0; i < queuedCount; ++i) CommitTriggerSlot(queued[i]);
    if (queued != NULL) HeapFree(GetProcessHeap(), 0, queued);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i] != NULL && PluginIsActiveState(g_plugins[i]->state)) {
            cb = g_plugins[i]->onTriggersReady;
            ud = g_plugins[i]->userData;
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
        case PLUGIN_STATE_BUILTIN:  return "BUILTIN";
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
    int builtinCount = 0, loaded = 0, disabled = 0, failed = 0;
    size_t pos = 0;
    int wrote;

    if (out == NULL || outCap == 0) return;
    out[0] = 0;

    AcquireSRWLockShared(&g_hostLock);
    if (arg != NULL && arg[0] != 0) {
        for (i = 0; i < g_pluginCount; ++i) {
            struct Hoi4PluginOpaque* p = g_plugins[i];
            if (p == NULL) continue;
            if (AsciiEqualNoCase(p->id, arg) || AsciiEqualNoCase(p->fileName, arg)) {
                _snprintf_s(out, outCap, _TRUNCATE,
                    "plugin %s (%s) v%s state=%s reason=%s mp_safe=%d cmd=%d eff=%d trg=%d",
                    p->id[0] ? p->id : "-",
                    p->fileName,
                    p->version[0] ? p->version : "-",
                    StateLabel(p->state),
                    p->reason,
                    (p->flags & HOI4_PLUGIN_FLAG_MP_SAFE) ? 1 : 0,
                    p->commandCount,
                    p->effectCount,
                    p->triggerCount);
                ReleaseSRWLockShared(&g_hostLock);
                return;
            }
        }
        _snprintf_s(out, outCap, _TRUNCATE, "plugin not found: %s", arg);
        ReleaseSRWLockShared(&g_hostLock);
        return;
    }

    for (i = 0; i < g_pluginCount; ++i) {
        if (g_plugins[i] == NULL) continue;
        if (g_plugins[i]->state == PLUGIN_STATE_BUILTIN) ++builtinCount;
        else if (g_plugins[i]->state == PLUGIN_STATE_LOADED) ++loaded;
        else if (g_plugins[i]->state == PLUGIN_STATE_DISABLED) ++disabled;
        else ++failed;
    }
    wrote = _snprintf_s(out, outCap, _TRUNCATE,
        "plugins: api=v%u cap=%d builtin=%d loaded=%d disabled=%d failed=%d",
        HOI4_PLUGIN_API_VERSION, PLUGIN_HOST_MAX_EFFECTS, builtinCount, loaded, disabled, failed);
    if (wrote > 0) pos = (size_t)wrote;
    for (i = 0; i < g_pluginCount && pos + 8 < outCap; ++i) {
        struct Hoi4PluginOpaque* p = g_plugins[i];
        if (p == NULL) continue;
        wrote = _snprintf_s(out + pos, outCap - pos, _TRUNCATE,
            " | %s v%s [%s cmd=%d eff=%d trg=%d]",
            p->id[0] ? p->id : p->fileName,
            p->version[0] ? p->version : "-",
            StateLabel(p->state),
            p->commandCount,
            p->effectCount,
            p->triggerCount);
        if (wrote <= 0) break;
        pos += (size_t)wrote;
    }
    ReleaseSRWLockShared(&g_hostLock);
}

static const char* ProfKindTag(uint32_t kind)
{
    switch (kind) {
        case HOI4_PROF_KIND_COMMAND: return "cmd";
        case HOI4_PROF_KIND_EFFECT:  return "eff";
        case HOI4_PROF_KIND_TRIGGER: return "trg";
        default:                     return "zone";
    }
}

static void FormatProfOutput(const char* arg, char* out, size_t outCap)
{
    Hoi4FrameStatsV1 fs;
    Hoi4ProfEntryV1 top[6];
    uint32_t count = 0;
    uint32_t i;
    size_t pos = 0;
    int wrote;

    if (out == NULL || outCap == 0) return;
    out[0] = 0;
    if (arg != NULL && AsciiEqualNoCase(arg, "reset")) {
        ResetProfilerCounters();
        CopyStrSafe(out, outCap, "prof: counters reset");
        return;
    }

    memset(&fs, 0, sizeof(fs));
    fs.struct_size = sizeof(fs);
    Svc_ProfReadFrameStats(&fs);
    CollectProfTop(top, 6u, &count);

    wrote = _snprintf_s(out, outCap, _TRUNCATE,
        "prof: frames=%llu avg=%.2fms max=%.2fms last=%.2fms spikes33=%llu spikes100=%llu top=%u",
        (unsigned long long)fs.frame_count,
        (double)fs.avg_frame_us / 1000.0,
        (double)fs.max_frame_us / 1000.0,
        (double)fs.last_frame_us / 1000.0,
        (unsigned long long)fs.spikes_over_33ms,
        (unsigned long long)fs.spikes_over_100ms,
        (unsigned)count);
    if (wrote > 0) pos = (size_t)wrote;
    for (i = 0; i < count && pos + 8 < outCap; ++i) {
        wrote = _snprintf_s(out + pos, outCap - pos, _TRUNCATE,
            " | %s.%s[%s] n=%llu tot=%lluus max=%lluus",
            top[i].plugin_id[0] ? top[i].plugin_id : "host",
            top[i].name,
            ProfKindTag(top[i].kind),
            (unsigned long long)top[i].calls,
            (unsigned long long)top[i].total_us,
            (unsigned long long)top[i].max_us);
        if (wrote <= 0) break;
        pos += (size_t)wrote;
    }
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

static long long __fastcall Handler_Prof(CmdResult* out, CmdArgs* args)
{
    char arg[PH_NAME_MAX];
    char msg[1024];
    if (out == NULL) return 0;
    ConsoleCmd_InitResult(out);
    arg[0] = 0;
    if (args != NULL && args->count > 0) ConsoleCmd_GetArg(args, 0, arg, sizeof(arg));
    FormatProfOutput(arg[0] ? arg : NULL, msg, sizeof(msg));
    ConsoleCmd_SetMessage(out, msg);
    out->ok = 1;
    return (long long)out;
}
#endif

int PluginHost_RegisterConsole(void)
{
    int i;
    int* queued = NULL;
    int queuedCount = 0;
    int builtinOk = 1;

    AcquireSRWLockExclusive(&g_hostLock);
    if (g_consoleDone) {
        ReleaseSRWLockExclusive(&g_hostLock);
        return 1;
    }
    g_phase = PH_PHASE_CONSOLE;
    if (g_commandHighWater > 0) {
        queued = (int*)HeapAlloc(GetProcessHeap(), 0, (size_t)g_commandHighWater * sizeof(int));
        if (queued != NULL) {
            for (i = 0; i < g_commandHighWater; ++i) {
                if (g_commands[i] != NULL && g_commands[i]->state == PH_SLOT_QUEUED) queued[queuedCount++] = i;
            }
        }
    }
    ReleaseSRWLockExclusive(&g_hostLock);

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    {
        static const CmdDef kDefs[2] = {
            {
                "plugins",
                "List loaded sub-plugins or inspect one plugin by id",
                NULL,
                1,
                { "[id]" },
                &Handler_Plugins
            },
            {
                "prof",
                "Show live frame timing and plugin hotspot profiler stats (or 'prof reset')",
                NULL,
                1,
                { "[reset]" },
                &Handler_Prof
            }
        };
        builtinOk = ConsoleCmd_RegisterAll(kDefs, 2) == 2;
    }
#else
    if (g_testBackend.registerCommand != NULL) {
        builtinOk = g_testBackend.registerCommand("plugins", NULL, "List loaded sub-plugins", 1, NULL)
            && g_testBackend.registerCommand("prof", NULL, "Profiler stats", 1, NULL);
    }
#endif

    for (i = 0; i < queuedCount; ++i) CommitCommandSlot(queued[i]);
    if (queued != NULL) HeapFree(GetProcessHeap(), 0, queued);

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i] != NULL && PluginIsActiveState(g_plugins[i]->state)) {
            cb = g_plugins[i]->onConsoleReady;
            ud = g_plugins[i]->userData;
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

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    Perf_OnGameReady();
#endif

    for (i = 0; i < PLUGIN_HOST_MAX_PLUGINS; ++i) {
        void (HOI4_CALL *cb)(Hoi4PluginHandle, void*) = NULL;
        void* ud = NULL;
        AcquireSRWLockShared(&g_hostLock);
        if (i < g_pluginCount && g_plugins[i] != NULL && PluginIsActiveState(g_plugins[i]->state)) {
            cb = g_plugins[i]->onGameReady;
            ud = g_plugins[i]->userData;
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
        if (g_plugins[i] != NULL && PluginIsActiveState(g_plugins[i]->state)) ++n;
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
        if (g_plugins[i] != NULL) {
            if (g_plugins[i]->module != NULL && g_plugins[i]->state != PLUGIN_STATE_FAULTED) {
                FreeLibrary(g_plugins[i]->module);
            }
            HeapFree(GetProcessHeap(), 0, g_plugins[i]);
            g_plugins[i] = NULL;
        }
    }
    for (i = 0; i < g_commandHighWater; ++i) {
        if (g_commands[i] != NULL) { HeapFree(GetProcessHeap(), 0, g_commands[i]); g_commands[i] = NULL; }
    }
    for (i = 0; i < g_effectHighWater; ++i) {
        if (g_effects[i] != NULL) { HeapFree(GetProcessHeap(), 0, g_effects[i]); g_effects[i] = NULL; }
    }
    for (i = 0; i < g_triggerHighWater; ++i) {
        if (g_triggers[i] != NULL) { HeapFree(GetProcessHeap(), 0, g_triggers[i]); g_triggers[i] = NULL; }
    }
    memset(g_seenFiles, 0, sizeof(g_seenFiles));
    g_pluginCount = 0;
    g_commandHighWater = 0;
    g_effectHighWater = 0;
    g_triggerHighWater = 0;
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
    ResetProfilerCounters();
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
    DispatchEffExecCore(slotIndex, self, scope, 0, NULL, "", 0, 0, 0, 0);
}

void PluginHost_TestInvokeBlockEffect(int slotIndex, const PluginHostTestBlockInfo* info, void* scope)
{
    if (info == NULL) return;
    DispatchEffExecCore(slotIndex, NULL, scope, 1, info->container, info->varName,
        info->hasIndex, info->index, info->isCount, info->rhsFixed);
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

int PluginHost_TestInvokeTriggerVar(int slotIndex, const PluginHostTestBlockInfo* info, void* scope, unsigned int mask, long long* outLeft)
{
    if (info == NULL) return 0;
    return DispatchTrgVar(slotIndex, scope, mask, info->container, info->varName,
        info->hasIndex, info->index, info->isCount, info->compareToken, info->rhsFixed, outLeft);
}

int PluginHost_TestGetPluginState(int pluginIndex, char* idOut, size_t idCap, char* reasonOut, size_t reasonCap)
{
    int state = PLUGIN_STATE_EMPTY;
    AcquireSRWLockShared(&g_hostLock);
    if (pluginIndex >= 0 && pluginIndex < g_pluginCount && g_plugins[pluginIndex] != NULL) {
        state = g_plugins[pluginIndex]->state;
        CopyStrSafe(idOut, idCap, g_plugins[pluginIndex]->id[0] ? g_plugins[pluginIndex]->id : g_plugins[pluginIndex]->fileName);
        CopyStrSafe(reasonOut, reasonCap, g_plugins[pluginIndex]->reason);
    }
    ReleaseSRWLockShared(&g_hostLock);
    return state;
}

void PluginHost_TestFormatPluginsCommand(const char* arg, char* out, size_t outCap)
{
    FormatPluginsOutput(arg, out, outCap);
}

void PluginHost_TestFormatProfCommand(const char* arg, char* out, size_t outCap)
{
    FormatProfOutput(arg, out, outCap);
}

const Hoi4HostApiV1* PluginHost_TestGetHostApi(void)
{
    return &g_hostApi;
}
#endif
