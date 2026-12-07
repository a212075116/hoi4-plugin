#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "builtin_extensions.h"
#include "plugin_host.h"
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

void BuiltinExtensions_RegisterAll(void)
{
    PluginHost_RegisterBuiltin("builtin:math64", BuiltinMath64Init);
    PluginHost_RegisterBuiltin("builtin:world_inspector", BuiltinWorldInspectorInit);
}
