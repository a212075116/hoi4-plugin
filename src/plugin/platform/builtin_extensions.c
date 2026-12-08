#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "builtin_extensions.h"
#include "plugin_host.h"
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
#include "defines_runtime.h"
#include "perf_optimizer.h"
#endif
#include "../../version.h"

#define BUILTIN_MATH64_CLAMP 900000000000000000LL

typedef struct Math64State {
    const Hoi4HostApiV1* host;
    const Hoi4Var64ApiV1* var64;
    Hoi4PluginHandle self;
    int32_t opsCompleted;
} Math64State;

typedef struct WorldInspectorState {
    const Hoi4HostApiV1* host;
    const Hoi4WorldReadApiV1* world;
    const Hoi4ProfilerApiV1* prof;
    Hoi4PluginHandle self;
} WorldInspectorState;

static Math64State g_math64;
static WorldInspectorState g_worldInspector;

static int64_t DoubleToFixed(double v)
{
    double scaled;
    if (!isfinite(v)) return 0;
    scaled = v * (double)HOI4_FIXED_SCALE;
    if (scaled >= (double)BUILTIN_MATH64_CLAMP) return BUILTIN_MATH64_CLAMP;
    if (scaled <= -(double)BUILTIN_MATH64_CLAMP) return -BUILTIN_MATH64_CLAMP;
    return (int64_t)llround(scaled);
}

static int CompareAsc(const void* a, const void* b)
{
    int64_t va = *(const int64_t*)a;
    int64_t vb = *(const int64_t*)b;
    return (va > vb) - (va < vb);
}

static int CompareDesc(const void* a, const void* b)
{
    int64_t va = *(const int64_t*)a;
    int64_t vb = *(const int64_t*)b;
    return (vb > va) - (vb < va);
}

static void HOI4_CALL EffSqrtVar64(const Hoi4EffectCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int64_t cur = 0;
    double v;
    int64_t res;
    if (!st || !st->var64 || !call || !call->var_container || !call->var_name || !call->var_name[0]) return;
    if (st->var64->read_scalar(call->var_container, call->var_name, &cur) != HOI4_OK) return;
    v = (double)cur / (double)HOI4_FIXED_SCALE;
    res = (v > 0.0) ? DoubleToFixed(sqrt(v)) : 0;
    if (st->var64->write_scalar(st->self, call->var_container, call->var_name, res) == HOI4_OK) {
        ++st->opsCompleted;
    }
}

static void HOI4_CALL EffPowVar64(const Hoi4EffectCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int64_t cur = 0;
    double base, expv, r;
    if (!st || !st->var64 || !call || !call->var_container || !call->var_name || !call->var_name[0]) return;
    if (st->var64->read_scalar(call->var_container, call->var_name, &cur) != HOI4_OK) return;
    base = (double)cur / (double)HOI4_FIXED_SCALE;
    expv = (double)call->param_fixed / (double)HOI4_FIXED_SCALE;
    if (base < 0.0 && floor(expv) != expv) return;
    r = pow(base, expv);
    if (!isfinite(r)) return;
    if (st->var64->write_scalar(st->self, call->var_container, call->var_name, DoubleToFixed(r)) == HOI4_OK) {
        ++st->opsCompleted;
    }
}

static void HOI4_CALL EffAbsVar64(const Hoi4EffectCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int64_t cur = 0;
    int64_t res;
    if (!st || !st->var64 || !call || !call->var_container || !call->var_name || !call->var_name[0]) return;
    if (st->var64->read_scalar(call->var_container, call->var_name, &cur) != HOI4_OK) return;
    res = cur < 0 ? -cur : cur;
    if (st->var64->write_scalar(st->self, call->var_container, call->var_name, res) == HOI4_OK) {
        ++st->opsCompleted;
    }
}

static void HOI4_CALL EffSortArray64(const Hoi4EffectCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int32_t len = 0;
    int32_t i;
    int64_t* buf;
    if (!st || !st->var64 || !call || !call->var_container || !call->var_name || !call->var_name[0]) return;
    if (st->var64->read_array_len(call->var_container, call->var_name, &len) != HOI4_OK || len <= 1 || len > 4096) return;
    buf = (int64_t*)HeapAlloc(GetProcessHeap(), 0, (size_t)len * sizeof(int64_t));
    if (!buf) return;
    for (i = 0; i < len; ++i) {
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &buf[i]) != HOI4_OK) {
            HeapFree(GetProcessHeap(), 0, buf);
            return;
        }
    }
    qsort(buf, (size_t)len, sizeof(int64_t), call->param_fixed < 0 ? CompareDesc : CompareAsc);
    for (i = 0; i < len; ++i) {
        if (st->var64->write_array_elem(st->self, call->var_container, call->var_name, i, buf[i]) != HOI4_OK) {
            HeapFree(GetProcessHeap(), 0, buf);
            return;
        }
    }
    HeapFree(GetProcessHeap(), 0, buf);
    ++st->opsCompleted;
}

static void HOI4_CALL EffSumArray64(const Hoi4EffectCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int32_t len = 0;
    int32_t i;
    int64_t acc = 0;
    char outName[48];
    if (!st || !st->var64 || !call || !call->var_container || !call->var_name || !call->var_name[0]) return;
    if (st->var64->read_array_len(call->var_container, call->var_name, &len) != HOI4_OK || len < 0 || len > 4096) return;
    for (i = 0; i < len; ++i) {
        int64_t elem = 0;
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &elem) != HOI4_OK) return;
        acc += elem;
    }
    if (_snprintf_s(outName, sizeof(outName), _TRUNCATE, "%s_sum", call->var_name) <= 0) return;
    if (st->var64->write_scalar(st->self, call->var_container, outName, acc) == HOI4_OK) {
        ++st->opsCompleted;
    }
}

static int32_t HOI4_CALL TrgArray64Sum(const Hoi4VarTriggerCall* call, int64_t* outLeft, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int32_t len = 0;
    int32_t i;
    int64_t acc = 0;
    if (!st || !st->var64 || !call || !outLeft || !call->var_container || !call->var_name || !call->var_name[0]) return 0;
    if (st->var64->read_array_len(call->var_container, call->var_name, &len) != HOI4_OK || len < 0 || len > 4096) return 0;
    for (i = 0; i < len; ++i) {
        int64_t elem = 0;
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &elem) != HOI4_OK) return 0;
        acc += elem;
    }
    *outLeft = acc;
    return 1;
}

static int32_t HOI4_CALL TrgArray64Max(const Hoi4VarTriggerCall* call, int64_t* outLeft, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int32_t len = 0;
    int32_t i;
    int64_t best = 0;
    if (!st || !st->var64 || !call || !outLeft || !call->var_container || !call->var_name || !call->var_name[0]) return 0;
    if (st->var64->read_array_len(call->var_container, call->var_name, &len) != HOI4_OK || len <= 0 || len > 4096) return 0;
    for (i = 0; i < len; ++i) {
        int64_t elem = 0;
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &elem) != HOI4_OK) return 0;
        if (i == 0 || elem > best) best = elem;
    }
    *outLeft = best;
    return 1;
}

static Hoi4Status HOI4_CALL CmdMath64Info(const Hoi4CommandCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    if (!st || !call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE,
        "math64 ok ops=%d var64_iface=%d effects=sqrt/pow/abs/sort/sum triggers=check_array64_sum/max",
        st->opsCompleted, st->var64 != NULL ? 1 : 0);
    return HOI4_OK;
}

static Hoi4Status RegisterMathEffect(const char* name, const char* desc, const char* loc, Hoi4EffectFn fn)
{
    Hoi4EffectDesc d;
    memset(&d, 0, sizeof(d));
    d.struct_size = sizeof(d);
    d.name = name;
    d.description = desc;
    d.loc_key = loc;
    d.flags = HOI4_REG_FLAG_SCOPE_ANY;
    d.user_data = &g_math64;
    d.exec = fn;
    d.kind = HOI4_EFFECT_VAR_VALUE;
    return g_math64.host->register_effect(g_math64.self, &d);
}

static Hoi4Status RegisterMathTrigger(const char* name, const char* desc, const char* loc, Hoi4TriggerVarFn fn)
{
    Hoi4TriggerDesc d;
    memset(&d, 0, sizeof(d));
    d.struct_size = sizeof(d);
    d.kind = HOI4_TRIGGER_VAR_VALUE;
    d.name = name;
    d.description = desc;
    d.loc_key = loc;
    d.user_data = &g_math64;
    d.eval_var = fn;
    return g_math64.host->register_trigger(g_math64.self, &d);
}

static Hoi4Status HOI4_CALL BuiltinMath64Init(const Hoi4HostApiV1* host, Hoi4PluginHandle self, Hoi4PluginManifest* out)
{
    Hoi4CommandDesc cmd;
    Hoi4Status rc;

    if (!host || !out) return HOI4_ERR_INVALID_ARG;
    if (!host->is_capability_ready("array64")) return HOI4_ERR_UNAVAILABLE;

    memset(&g_math64, 0, sizeof(g_math64));
    g_math64.host = host;
    g_math64.self = self;
    g_math64.var64 = (const Hoi4Var64ApiV1*)host->query_interface(HOI4_IFACE_VAR64_V1, 1u);
    if (!g_math64.var64) return HOI4_ERR_UNAVAILABLE;

    out->struct_size = sizeof(Hoi4PluginManifest);
    out->min_api_version = HOI4_PLUGIN_API_VERSION;
    out->id = "math64";
    out->name = "Built-In 64-Bit Math & Array64 Extensions";
    out->version = HOI4_PLUGIN_VER_STR;
    out->author = "hoi4-plugin";
    out->flags = HOI4_PLUGIN_FLAG_NONE;
    out->user_data = &g_math64;

    rc = RegisterMathEffect("sqrt_variable64", "Replaces a 64-bit variable with its square root.", "EFFECT_SQRT_VARIABLE64", EffSqrtVar64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterMathEffect("pow_variable64", "Raises a 64-bit variable to the power of value.", "EFFECT_POW_VARIABLE64", EffPowVar64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterMathEffect("abs_variable64", "Replaces a 64-bit variable with its absolute value.", "EFFECT_ABS_VARIABLE64", EffAbsVar64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterMathEffect("sort_array64", "Sorts a persistent Array64 in place (value>=0 ascending, <0 descending).", "EFFECT_SORT_ARRAY64", EffSortArray64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterMathEffect("sum_array64", "Writes the sum of a persistent Array64 into <name>_sum.", "EFFECT_SUM_ARRAY64", EffSumArray64);
    if (rc != HOI4_OK) return rc;

    rc = RegisterMathTrigger("check_array64_sum", "Compares the sum of a persistent Array64 against value.", "TRIGGER_CHECK_ARRAY64_SUM", TrgArray64Sum);
    if (rc != HOI4_OK) return rc;
    rc = RegisterMathTrigger("check_array64_max", "Compares the maximum element of a persistent Array64 against value.", "TRIGGER_CHECK_ARRAY64_MAX", TrgArray64Max);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "math64_info";
    cmd.description = "Show built-in math64 status and completed operation count";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_math64;
    cmd.handler = CmdMath64Info;
    return host->register_command(self, &cmd);
}

static Hoi4Status HOI4_CALL CmdWorldInspect(const Hoi4CommandCall* call, void* ud)
{
    WorldInspectorState* st = (WorldInspectorState*)ud;
    Hoi4WorldSummaryV1 ws;
    Hoi4CountrySnapshotV1 cs;
    Hoi4FrameStatsV1 fs;
    uint32_t targetId = 0;

    if (!st || !st->world || !call || !call->reply_buf || call->reply_cap == 0) {
        return HOI4_ERR_INVALID_ARG;
    }

    memset(&ws, 0, sizeof(ws));
    ws.struct_size = sizeof(ws);
    if (st->world->read_world_summary(&ws) != HOI4_OK) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "world_inspect: world summary unavailable");
        return HOI4_ERR_UNAVAILABLE;
    }

    if (call->argc > 0 && call->argv != NULL && call->argv[0] != NULL && call->argv[0][0] != 0) {
        if (st->world->find_country_by_tag(call->argv[0], &targetId) != HOI4_OK) {
            _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "world_inspect: tag not found: %s", call->argv[0]);
            return HOI4_ERR_NOT_FOUND;
        }
    }

    memset(&cs, 0, sizeof(cs));
    cs.struct_size = sizeof(cs);
    if (st->world->read_country(targetId, &cs) != HOI4_OK) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "world_inspect: country unavailable id=%u", (unsigned)targetId);
        return HOI4_ERR_UNAVAILABLE;
    }

    memset(&fs, 0, sizeof(fs));
    fs.struct_size = sizeof(fs);
    if (st->prof != NULL) {
        st->prof->read_frame_stats(&fs);
    }

    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE,
        "world %s(id=%u) date=%d.%d.%d.%d paused=%d provs=%u states=%u countries=%u | "
        "pp=%.2f cp=%.2f stab=%.2f war=%.2f xp=%.1f/%.1f/%.1f civ=%d/%d mil=%d/%d div=%u flt=%u lines=%u frames=%llu",
        cs.tag[0] ? cs.tag : "?",
        (unsigned)cs.country_id,
        ws.year, ws.month, ws.day, ws.hour,
        ws.is_paused,
        (unsigned)ws.province_count,
        (unsigned)ws.state_count,
        (unsigned)ws.country_count,
        (double)cs.political_power_fixed / (double)HOI4_FIXED_SCALE,
        (double)cs.command_power_fixed / (double)HOI4_FIXED_SCALE,
        (double)cs.stability_fixed / (double)HOI4_FIXED_SCALE,
        (double)cs.war_support_fixed / (double)HOI4_FIXED_SCALE,
        (double)cs.army_xp_fixed / (double)HOI4_FIXED_SCALE,
        (double)cs.navy_xp_fixed / (double)HOI4_FIXED_SCALE,
        (double)cs.air_xp_fixed / (double)HOI4_FIXED_SCALE,
        cs.available_civilian_factories, cs.civilian_factories,
        cs.available_military_factories, cs.military_factories,
        (unsigned)cs.army_count, (unsigned)cs.fleet_count, (unsigned)cs.production_line_count,
        (unsigned long long)fs.frame_count);
    return HOI4_OK;
}

static int32_t HOI4_CALL TrgGamePaused(const Hoi4TriggerCall* call, void* ud)
{
    WorldInspectorState* st = (WorldInspectorState*)ud;
    Hoi4WorldSummaryV1 ws;
    (void)call;
    if (!st || !st->world) return 0;
    memset(&ws, 0, sizeof(ws));
    ws.struct_size = sizeof(ws);
    if (st->world->read_world_summary(&ws) != HOI4_OK) return 0;
    return ws.is_paused ? 1 : 0;
}

static int64_t HOI4_CALL TrgCountryMilFactories(const Hoi4TriggerCall* call, void* ud)
{
    WorldInspectorState* st = (WorldInspectorState*)ud;
    Hoi4CountrySnapshotV1 cs;
    (void)call;
    if (!st || !st->world) return 0;
    memset(&cs, 0, sizeof(cs));
    cs.struct_size = sizeof(cs);
    if (st->world->read_country(0, &cs) != HOI4_OK) return 0;
    return (int64_t)cs.military_factories * HOI4_FIXED_SCALE;
}

static int64_t HOI4_CALL TrgCountryPoliticalPower(const Hoi4TriggerCall* call, void* ud)
{
    WorldInspectorState* st = (WorldInspectorState*)ud;
    Hoi4CountrySnapshotV1 cs;
    (void)call;
    if (!st || !st->world) return 0;
    memset(&cs, 0, sizeof(cs));
    cs.struct_size = sizeof(cs);
    if (st->world->read_country(0, &cs) != HOI4_OK) return 0;
    return cs.political_power_fixed;
}

static Hoi4Status HOI4_CALL BuiltinWorldInspectorInit(const Hoi4HostApiV1* host, Hoi4PluginHandle self, Hoi4PluginManifest* out)
{
    Hoi4CommandDesc cmd;
    Hoi4TriggerDesc t;
    Hoi4Status rc;

    if (!host || !out) return HOI4_ERR_INVALID_ARG;
    if (!host->is_capability_ready("world_read")) return HOI4_ERR_UNAVAILABLE;

    memset(&g_worldInspector, 0, sizeof(g_worldInspector));
    g_worldInspector.host = host;
    g_worldInspector.self = self;
    g_worldInspector.world = (const Hoi4WorldReadApiV1*)host->query_interface(HOI4_IFACE_WORLD_READ_V1, 1u);
    g_worldInspector.prof = (const Hoi4ProfilerApiV1*)host->query_interface(HOI4_IFACE_PROFILER_V1, 1u);
    if (!g_worldInspector.world) return HOI4_ERR_UNAVAILABLE;

    out->struct_size = sizeof(Hoi4PluginManifest);
    out->min_api_version = HOI4_PLUGIN_API_VERSION;
    out->id = "world_inspector";
    out->name = "Built-In World State Read Extensions";
    out->version = HOI4_PLUGIN_VER_STR;
    out->author = "hoi4-plugin";
    out->flags = HOI4_PLUGIN_FLAG_MP_SAFE;
    out->user_data = &g_worldInspector;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "world_inspect";
    cmd.alias = "winspect";
    cmd.description = "Inspect live player or target TAG country stats";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "[TAG]";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_worldInspector;
    cmd.handler = CmdWorldInspect;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&t, 0, sizeof(t));
    t.struct_size = sizeof(t);
    t.kind = HOI4_TRIGGER_BOOL;
    t.name = "game_is_paused";
    t.description = "Checks whether the game simulation is currently paused.";
    t.loc_key = "TRIGGER_GAME_IS_PAUSED";
    t.flags = HOI4_REG_FLAG_ALLOW_MP;
    t.user_data = &g_worldInspector;
    t.eval_bool = TrgGamePaused;
    rc = host->register_trigger(self, &t);
    if (rc != HOI4_OK) return rc;

    memset(&t, 0, sizeof(t));
    t.struct_size = sizeof(t);
    t.kind = HOI4_TRIGGER_VALUE;
    t.name = "country_military_factories";
    t.description = "Compares the current player country's military factory count.";
    t.loc_key = "TRIGGER_COUNTRY_MILITARY_FACTORIES";
    t.flags = HOI4_REG_FLAG_ALLOW_MP;
    t.user_data = &g_worldInspector;
    t.eval_value = TrgCountryMilFactories;
    rc = host->register_trigger(self, &t);
    if (rc != HOI4_OK) return rc;

    memset(&t, 0, sizeof(t));
    t.struct_size = sizeof(t);
    t.kind = HOI4_TRIGGER_VALUE;
    t.name = "country_political_power";
    t.description = "Compares the current player country's political power.";
    t.loc_key = "TRIGGER_COUNTRY_POLITICAL_POWER";
    t.flags = HOI4_REG_FLAG_ALLOW_MP;
    t.user_data = &g_worldInspector;
    t.eval_value = TrgCountryPoliticalPower;
    return host->register_trigger(self, &t);
}

#ifndef HOI4_PLUGIN_HOST_TEST_MODE
typedef struct DefinesExtState {
    const Hoi4HostApiV1* host;
    Hoi4PluginHandle self;
    const Hoi4DefinesApiV1* defs;
} DefinesExtState;

static DefinesExtState g_definesExt;

static Hoi4Status HOI4_CALL CmdDefinesStatus(const Hoi4CommandCall* call, void* ud)
{
    Hoi4DefineStatsV1 st;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    memset(&st, 0, sizeof(st));
    st.struct_size = sizeof(st);
    if (!Defines_GetStats(&st)) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "defines_status: defines runtime unavailable");
        return HOI4_ERR_UNAVAILABLE;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE,
        "defines total=%u writable=%u hot=%u cold_startup=%u cold_cache=%u unused(0-xref)=%u modified=%u | cold report: reports\\cold_defines.txt",
        (unsigned)st.total_count, (unsigned)st.writable_count, (unsigned)st.hot_count,
        (unsigned)st.cold_startup_count, (unsigned)st.cold_cache_count,
        (unsigned)st.unused_count, (unsigned)st.modified_count);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdSearchDefines(const Hoi4CommandCall* call, void* ud)
{
    const char* kw = NULL;
    const char* grp = NULL;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc >= 1 && call->argv != NULL) kw = call->argv[0];
    if (call->argc >= 2 && call->argv != NULL) grp = call->argv[1];
    if (kw == NULL || kw[0] == 0) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE,
            "Usage: search_defines <keyword> [group|unused|startup|cache]");
        return HOI4_ERR_INVALID_ARG;
    }
    Defines_Search(kw, grp, 0, call->reply_buf, call->reply_cap, 20);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdGetDefine(const Hoi4CommandCall* call, void* ud)
{
    Hoi4DefineInfoV1 info;
    char cur[160], def[160];
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || call->argv == NULL || call->argv[0] == NULL || call->argv[0][0] == 0) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: get_define <Group.Key | Key | Group.Key[idx]>");
        return HOI4_ERR_INVALID_ARG;
    }
    memset(&info, 0, sizeof(info));
    info.struct_size = sizeof(info);
    if (!Defines_Describe(call->argv[0], -1, &info, cur, sizeof(cur), def, sizeof(def))) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "%s", cur[0] ? cur : "Define not found.");
        return HOI4_ERR_NOT_FOUND;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE,
        "%s = %s (default=%s, type=%s, hotness=%s, xrefs=%u, modified=%d) | %s",
        info.name, cur, def, Defines_TypeName(info.type), Defines_HotnessName(info.hotness),
        (unsigned)info.xref_count, info.modified, info.reason);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdSetDefine(const Hoi4CommandCall* call, void* ud)
{
    char diag[256];
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 2 || call->argv == NULL || call->argv[0] == NULL || call->argv[1] == NULL) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: set_define <Group.Key[idx]> <value>");
        return HOI4_ERR_INVALID_ARG;
    }
    diag[0] = 0;
    if (!Defines_WriteText(call->argv[0], -1, call->argv[1], diag, sizeof(diag))) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "set_define failed: %s", diag[0] ? diag : "error");
        return HOI4_ERR_INVALID_ARG;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "%s", diag);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdAddDefine(const Hoi4CommandCall* call, void* ud)
{
    char diag[256];
    char* endp = NULL;
    double dv;
    int64_t deltaFixed;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 2 || call->argv == NULL || call->argv[0] == NULL || call->argv[1] == NULL) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: add_define <Group.Key[idx]> <delta>");
        return HOI4_ERR_INVALID_ARG;
    }
    dv = strtod(call->argv[1], &endp);
    if (!endp || endp == call->argv[1] || *endp != 0) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "add_define: invalid delta '%s'", call->argv[1]);
        return HOI4_ERR_INVALID_ARG;
    }
    deltaFixed = (int64_t)(dv >= 0.0 ? (dv * (double)HOI4_FIXED_SCALE + 0.5) : (dv * (double)HOI4_FIXED_SCALE - 0.5));
    diag[0] = 0;
    if (!Defines_AddFixed(call->argv[0], -1, deltaFixed, NULL, diag, sizeof(diag))) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "add_define failed: %s", diag[0] ? diag : "error");
        return HOI4_ERR_INVALID_ARG;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "%s", diag);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdResetDefine(const Hoi4CommandCall* call, void* ud)
{
    char diag[256];
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || call->argv == NULL || call->argv[0] == NULL || call->argv[0][0] == 0) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: reset_define <Group.Key[idx]>");
        return HOI4_ERR_INVALID_ARG;
    }
    diag[0] = 0;
    if (!Defines_Reset(call->argv[0], -1, diag, sizeof(diag))) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "reset_define failed: %s", diag[0] ? diag : "not found");
        return HOI4_ERR_NOT_FOUND;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "%s", diag);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdResetAllDefines(const Hoi4CommandCall* call, void* ud)
{
    int count = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (!Defines_ResetAll(&count)) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "reset_all_defines failed");
        return HOI4_ERR_INTERNAL;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Reset %d modified define(s) back to defaults and cleared from save.", count);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdExportColdDefines(const Hoi4CommandCall* call, void* ud)
{
    uint32_t coldCount = 0;
    char actualPath[MAX_PATH];
    const char* arg = NULL;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc >= 1 && call->argv != NULL) arg = call->argv[0];
    if (arg != NULL && (_stricmp(arg, "unused") == 0 || _stricmp(arg, "startup") == 0 || _stricmp(arg, "cache") == 0)) {
        Defines_Search("", arg, 1, call->reply_buf, call->reply_cap, 20);
        return HOI4_OK;
    }
    actualPath[0] = 0;
    if (!Defines_ExportColdReport(arg, &coldCount, actualPath, sizeof(actualPath))) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "export_cold_defines failed");
        return HOI4_ERR_INTERNAL;
    }
    _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE,
        "Exported %u non-hot defines (COLD_STARTUP + COLD_CACHE + UNUSED) to %s (and .json). Run 'export_cold_defines unused|startup|cache' to preview.",
        (unsigned)coldCount, actualPath);
    return HOI4_OK;
}

static void HOI4_CALL EffSetDefine(const Hoi4EffectCall* call, void* ud)
{
    DefinesExtState* st = (DefinesExtState*)ud;
    int32_t idx;
    if (!st || !st->defs || !call || !call->var_name || !call->var_name[0]) return;
    idx = call->has_var_index ? call->var_index : -1;
    st->defs->write_fixed(st->self, call->var_name, idx, call->param_fixed);
}

static void HOI4_CALL EffAddToDefine(const Hoi4EffectCall* call, void* ud)
{
    DefinesExtState* st = (DefinesExtState*)ud;
    int32_t idx;
    if (!st || !st->defs || !call || !call->var_name || !call->var_name[0]) return;
    idx = call->has_var_index ? call->var_index : -1;
    st->defs->add_fixed(st->self, call->var_name, idx, call->param_fixed, NULL);
}

static void HOI4_CALL EffResetDefine(const Hoi4EffectCall* call, void* ud)
{
    DefinesExtState* st = (DefinesExtState*)ud;
    int32_t idx;
    if (!st || !st->defs || !call || !call->var_name || !call->var_name[0]) return;
    if (_stricmp(call->var_name, "all") == 0) {
        st->defs->reset_all(st->self);
        return;
    }
    idx = call->has_var_index ? call->var_index : -1;
    st->defs->reset(st->self, call->var_name, idx);
}

static int32_t HOI4_CALL TrgCheckDefine(const Hoi4VarTriggerCall* call, int64_t* outVal, void* ud)
{
    DefinesExtState* st = (DefinesExtState*)ud;
    int32_t idx;
    if (!st || !st->defs || !call || !call->var_name || !call->var_name[0] || !outVal) return 0;
    idx = call->has_var_index ? call->var_index : -1;
    return st->defs->read_fixed(call->var_name, idx, outVal) == HOI4_OK ? 1 : 0;
}

static Hoi4Status HOI4_CALL BuiltinDefinesInit(const Hoi4HostApiV1* host, Hoi4PluginHandle self, Hoi4PluginManifest* out)
{
    Hoi4CommandDesc cmd;
    Hoi4EffectDesc e;
    Hoi4TriggerDesc t;
    Hoi4Status rc;

    if (!host || !out) return HOI4_ERR_INVALID_ARG;
    if (!host->is_capability_ready("defines")) return HOI4_ERR_UNAVAILABLE;

    memset(&g_definesExt, 0, sizeof(g_definesExt));
    g_definesExt.host = host;
    g_definesExt.self = self;
    g_definesExt.defs = (const Hoi4DefinesApiV1*)host->query_interface(HOI4_IFACE_DEFINES_V1, 1u);
    if (!g_definesExt.defs) return HOI4_ERR_UNAVAILABLE;

    out->struct_size = sizeof(Hoi4PluginManifest);
    out->min_api_version = HOI4_PLUGIN_API_VERSION;
    out->id = "defines";
    out->name = "Built-In Live Defines Editor & Save Persistence";
    out->version = HOI4_PLUGIN_VER_STR;
    out->author = "hoi4-plugin";
    out->flags = 0u;
    out->user_data = &g_definesExt;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "defines_status";
    cmd.alias = "dstatus";
    cmd.description = "Show live defines count (hot/cold/unused/modified) and cold report path";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdDefinesStatus;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "search_defines";
    cmd.alias = "dsearch";
    cmd.description = "Search all game defines by keyword and optional group/cold filter";
    cmd.arg_count = 2;
    cmd.arg_names[0] = "<keyword>";
    cmd.arg_names[1] = "[group|unused|startup|cache]";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdSearchDefines;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "get_define";
    cmd.alias = "dget";
    cmd.description = "Inspect current value, default, type, hotness, and xrefs of any define";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<Group.Key[idx]>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdGetDefine;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "set_define";
    cmd.alias = "dset";
    cmd.description = "Modify any define live at runtime (auto-saved inside .hoi4 save files)";
    cmd.arg_count = 2;
    cmd.arg_names[0] = "<Group.Key[idx]>";
    cmd.arg_names[1] = "<value>";
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdSetDefine;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "add_define";
    cmd.alias = "dadd";
    cmd.description = "Add a numeric delta to any define live at runtime (auto-saved in .hoi4)";
    cmd.arg_count = 2;
    cmd.arg_names[0] = "<Group.Key[idx]>";
    cmd.arg_names[1] = "<delta>";
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdAddDefine;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "reset_define";
    cmd.alias = "dreset";
    cmd.description = "Restore one define back to its original 00_defines.lua default";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<Group.Key[idx]>";
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdResetDefine;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "reset_all_defines";
    cmd.alias = "dresetall";
    cmd.description = "Restore all modified defines to startup defaults and clear from save";
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdResetAllDefines;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "export_cold_defines";
    cmd.alias = "dcold";
    cmd.description = "Export all non-hot defines to reports/cold_defines.txt (.json) or preview unused|startup|cache";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "[unused|startup|cache|path]";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_definesExt;
    cmd.handler = CmdExportColdDefines;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&e, 0, sizeof(e));
    e.struct_size = sizeof(e);
    e.kind = HOI4_EFFECT_VAR_VALUE;
    e.name = "set_define";
    e.description = "Set a game define live (var = Group__Key[^idx] value = expr).";
    e.loc_key = "EFFECT_SET_DEFINE";
    e.user_data = &g_definesExt;
    e.exec = EffSetDefine;
    rc = host->register_effect(self, &e);
    if (rc != HOI4_OK) return rc;

    memset(&e, 0, sizeof(e));
    e.struct_size = sizeof(e);
    e.kind = HOI4_EFFECT_VAR_VALUE;
    e.name = "add_to_define";
    e.description = "Add to a numeric game define live (var = Group__Key[^idx] value = expr).";
    e.loc_key = "EFFECT_ADD_TO_DEFINE";
    e.user_data = &g_definesExt;
    e.exec = EffAddToDefine;
    rc = host->register_effect(self, &e);
    if (rc != HOI4_OK) return rc;

    memset(&e, 0, sizeof(e));
    e.struct_size = sizeof(e);
    e.kind = HOI4_EFFECT_VAR_VALUE;
    e.name = "reset_define";
    e.description = "Reset a game define to default (var = Group__Key[^idx] or all).";
    e.loc_key = "EFFECT_RESET_DEFINE";
    e.user_data = &g_definesExt;
    e.exec = EffResetDefine;
    rc = host->register_effect(self, &e);
    if (rc != HOI4_OK) return rc;

    memset(&t, 0, sizeof(t));
    t.struct_size = sizeof(t);
    t.kind = HOI4_TRIGGER_VAR_VALUE;
    t.name = "check_define";
    t.description = "Compare a game define value against an expression or variable.";
    t.loc_key = "TRIGGER_CHECK_DEFINE";
    t.flags = HOI4_REG_FLAG_ALLOW_MP;
    t.user_data = &g_definesExt;
    t.eval_var = TrgCheckDefine;
    return host->register_trigger(self, &t);
}
static Hoi4Status HOI4_CALL CmdPerfStatus(const Hoi4CommandCall* call, void* ud)
{
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    Perf_FormatStatus(call->reply_buf, call->reply_cap);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdPerfReport(const Hoi4CommandCall* call, void* ud)
{
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc >= 1 && call->argv && call->argv[0] && _stricmp(call->argv[0], "reset") == 0) {
        Perf_ResetStats();
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Perf tick counters reset.");
        return HOI4_OK;
    }
    Perf_FormatReport(call->reply_buf, call->reply_cap);
    return HOI4_OK;
}

static Hoi4Status HOI4_CALL CmdPerfAffinity(const Hoi4CommandCall* call, void* ud)
{
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_affinity <auto|all|ccd0|ccd1|vcache|pcores>");
        return HOI4_ERR_INVALID_ARG;
    }
    return Perf_SetAffinityMode(call->argv[0], call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL CmdPerfTimer(const Hoi4CommandCall* call, void* ud)
{
    int enable = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_timer <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    if (_stricmp(call->argv[0], "on") == 0 || _stricmp(call->argv[0], "1") == 0) {
        enable = 1;
    } else if (_stricmp(call->argv[0], "off") == 0 || _stricmp(call->argv[0], "0") == 0) {
        enable = 0;
    } else {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_timer <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    return Perf_SetTimerMode(enable, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL CmdPerfPriority(const Hoi4CommandCall* call, void* ud)
{
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_priority <normal|above_normal>");
        return HOI4_ERR_INVALID_ARG;
    }
    return Perf_SetPriorityMode(call->argv[0], call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL CmdPerfAlloc(const Hoi4CommandCall* call, void* ud)
{
    int enable = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_alloc <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    if (_stricmp(call->argv[0], "on") == 0 || _stricmp(call->argv[0], "1") == 0) {
        enable = 1;
    } else if (_stricmp(call->argv[0], "off") == 0 || _stricmp(call->argv[0], "0") == 0) {
        enable = 0;
    } else {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_alloc <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    return Perf_SetAllocMode(enable, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
}

static Hoi4Status HOI4_CALL CmdPerfRenderPace(const Hoi4CommandCall* call, void* ud)
{
    int fps;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_render_pace <0|5..60> (0=off, e.g. 15 or 20)");
        return HOI4_ERR_INVALID_ARG;
    }
    fps = atoi(call->argv[0]);
    return Perf_SetRenderPace(fps, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL CmdPerfWorkerSpin(const Hoi4CommandCall* call, void* ud)
{
    int us;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_worker_spin <0|50..2000> (microseconds, 0=off)");
        return HOI4_ERR_INVALID_ARG;
    }
    us = atoi(call->argv[0]);
    return Perf_SetWorkerSpin(us, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL CmdPerfSpeed5Uncap(const Hoi4CommandCall* call, void* ud)
{
    int en = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_speed5_uncap <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    if (_stricmp(call->argv[0], "on") == 0 || _stricmp(call->argv[0], "1") == 0) en = 1;
    else if (_stricmp(call->argv[0], "off") == 0 || _stricmp(call->argv[0], "0") == 0) en = 0;
    else { _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_speed5_uncap <on|off>"); return HOI4_ERR_INVALID_ARG; }
    return Perf_SetSpeed5Uncap(en, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
}

static Hoi4Status HOI4_CALL CmdPerfSpeed5Vsync(const Hoi4CommandCall* call, void* ud)
{
    int en = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_speed5_vsync <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    if (_stricmp(call->argv[0], "on") == 0 || _stricmp(call->argv[0], "1") == 0) en = 1;
    else if (_stricmp(call->argv[0], "off") == 0 || _stricmp(call->argv[0], "0") == 0) en = 0;
    else { _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_speed5_vsync <on|off>"); return HOI4_ERR_INVALID_ARG; }
    return Perf_SetSpeed5Vsync(en, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
}

static Hoi4Status HOI4_CALL CmdPerfAsyncLog(const Hoi4CommandCall* call, void* ud)
{
    int en = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_async_log <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    if (_stricmp(call->argv[0], "on") == 0 || _stricmp(call->argv[0], "1") == 0) en = 1;
    else if (_stricmp(call->argv[0], "off") == 0 || _stricmp(call->argv[0], "0") == 0) en = 0;
    else { _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_async_log <on|off>"); return HOI4_ERR_INVALID_ARG; }
    return Perf_SetAsyncLog(en, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_UNAVAILABLE;
}

static Hoi4Status HOI4_CALL CmdPerfMainUnpin(const Hoi4CommandCall* call, void* ud)
{
    int en = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc < 1 || !call->argv || !call->argv[0]) {
        _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_main_unpin <on|off>");
        return HOI4_ERR_INVALID_ARG;
    }
    if (_stricmp(call->argv[0], "on") == 0 || _stricmp(call->argv[0], "1") == 0) en = 1;
    else if (_stricmp(call->argv[0], "off") == 0 || _stricmp(call->argv[0], "0") == 0) en = 0;
    else { _snprintf_s(call->reply_buf, call->reply_cap, _TRUNCATE, "Usage: perf_main_unpin <on|off>"); return HOI4_ERR_INVALID_ARG; }
    return Perf_SetMainUnpin(en, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL CmdPerfSample(const Hoi4CommandCall* call, void* ud)
{
    int sec = 0;
    (void)ud;
    if (!call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    if (call->argc >= 1 && call->argv && call->argv[0]) {
        sec = atoi(call->argv[0]);
    }
    return Perf_RunSampleProfile(sec, call->reply_buf, call->reply_cap) ? HOI4_OK : HOI4_ERR_INVALID_ARG;
}

static Hoi4Status HOI4_CALL BuiltinPerfInit(const Hoi4HostApiV1* host, Hoi4PluginHandle self, Hoi4PluginManifest* out)
{
    Hoi4CommandDesc cmd;
    Hoi4Status rc;

    if (!host || !out) return HOI4_ERR_INVALID_ARG;
    out->struct_size = sizeof(Hoi4PluginManifest);
    out->min_api_version = HOI4_PLUGIN_API_VERSION;
    out->id = "perf";
    out->name = "Built-In Performance Profiler & Cross-CPU Scheduler";
    out->version = HOI4_PLUGIN_VER_STR;
    out->author = "hoi4-plugin";
    out->flags = 0u;
    out->user_data = NULL;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_status";
    cmd.alias = "pstat";
    cmd.description = "Show detected CPU topology, active affinity mask, timer resolution, and tick hooks";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfStatus;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_report";
    cmd.alias = "prep";
    cmd.description = "Show Hourly/Daily/Weekly/Monthly tick timing breakdown and days/sec throughput (pass reset to clear)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "[reset]";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfReport;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_affinity";
    cmd.alias = "paff";
    cmd.description = "Switch CPU affinity policy live (auto|all|ccd0|ccd1|vcache|pcores) for A/B testing";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<auto|all|ccd0|ccd1|vcache|pcores>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfAffinity;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_timer";
    cmd.alias = "ptimer";
    cmd.description = "Toggle Windows 1ms timer resolution (on|off) live";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<on|off>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfTimer;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_priority";
    cmd.alias = "pprio";
    cmd.description = "Switch process priority class (normal|above_normal) live";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<normal|above_normal>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfPriority;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_alloc";
    cmd.alias = "palloc";
    cmd.description = "Toggle lock-free per-thread slab allocator (on|off) live for A/B testing";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<on|off>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfAlloc;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_render_pace";
    cmd.alias = "prpace";
    cmd.description = "Pace 3D render FPS during unpaused Speed-5 only (0=off, 5..60, auto full FPS on pause/speed 1-4/input)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<0|5..60>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfRenderPace;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_worker_spin";
    cmd.alias = "pwspin";
    cmd.description = "Set adaptive worker thread micro-spin in us (0=off, 50..2000) to eliminate kernel wake stalls";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<0|50..2000>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfWorkerSpin;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_speed5_uncap";
    cmd.alias = "puncap";
    cmd.description = "Toggle Speed-5 max_refresh_rate sleep unlimiter (on|off; pause/menus keep normal cap)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<on|off>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfSpeed5Uncap;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_speed5_vsync";
    cmd.alias = "pvsync";
    cmd.description = "Toggle Speed-5 DXGI VSync bypass (on|off; rescues 60Hz+VSync monitors; pause/1-4 keep VSync)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<on|off>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfSpeed5Vsync;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_async_log";
    cmd.alias = "palog";
    cmd.description = "Toggle async background buffering for game log file writes (on|off; prevents heavy-mod log I/O stalls)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<on|off>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfAsyncLog;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_main_unpin";
    cmd.alias = "punpin";
    cmd.description = "Rescue main thread off E-cores or non-V-Cache CCD on asymmetric CPUs (on|off)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "<on|off>";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfMainUnpin;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "perf_sample";
    cmd.alias = "psamp";
    cmd.description = "Run a 1000Hz main-thread callstack hotspot profiler (1..30s) or print last report (0)";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "[0|1..30]";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.handler = CmdPerfSample;
    return host->register_command(self, &cmd);
}
#endif

void BuiltinExtensions_RegisterAll(void)
{
    PluginHost_RegisterBuiltin("builtin:math64", BuiltinMath64Init);
    PluginHost_RegisterBuiltin("builtin:world_inspector", BuiltinWorldInspectorInit);
#ifndef HOI4_PLUGIN_HOST_TEST_MODE
    PluginHost_RegisterBuiltin("builtin:defines", BuiltinDefinesInit);
    PluginHost_RegisterBuiltin("builtin:perf", BuiltinPerfInit);
#endif
}
