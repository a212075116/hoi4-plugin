/*
 * Official 64-bit Math & Array64 utility sub-plugin (ABI v1).
 *
 * Demonstrates:
 *  - Block-parameter Effects:  my_effect  = { var = <name> value = <expr> }
 *  - Block-parameter Triggers: my_trigger = { var = <name> value = <expr> compare = <op> }
 *  - Consuming the host "hoi4.var64.v1" service interface via query_interface
 *
 * Zero dependency on internal host source files or game binary layouts.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "../../include/hoi4_plugin_sdk.h"

#define MATH64_MAX_CLAMP 900000000000000000LL

typedef struct Math64State {
    const Hoi4HostApiV1* host;
    const Hoi4Var64ApiV1* var64;
    Hoi4PluginHandle self;
    int32_t ops_completed;
} Math64State;

static Math64State g_math;

static int64_t DoubleToFixed(double v)
{
    double scaled;
    if (!isfinite(v)) return 0;
    scaled = v * (double)HOI4_FIXED_SCALE;
    if (scaled >= (double)MATH64_MAX_CLAMP) return MATH64_MAX_CLAMP;
    if (scaled <= -(double)MATH64_MAX_CLAMP) return -MATH64_MAX_CLAMP;
    return (int64_t)llround(scaled);
}

static int CmpAsc(const void* a, const void* b)
{
    int64_t va = *(const int64_t*)a;
    int64_t vb = *(const int64_t*)b;
    return (va > vb) - (va < vb);
}

static int CmpDesc(const void* a, const void* b)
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
        ++st->ops_completed;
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
        ++st->ops_completed;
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
        ++st->ops_completed;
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
    buf = (int64_t*)malloc((size_t)len * sizeof(int64_t));
    if (!buf) return;
    for (i = 0; i < len; ++i) {
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &buf[i]) != HOI4_OK) {
            free(buf);
            return;
        }
    }
    qsort(buf, (size_t)len, sizeof(int64_t), call->param_fixed < 0 ? CmpDesc : CmpAsc);
    for (i = 0; i < len; ++i) {
        if (st->var64->write_array_elem(st->self, call->var_container, call->var_name, i, buf[i]) != HOI4_OK) {
            free(buf);
            return;
        }
    }
    free(buf);
    ++st->ops_completed;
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
    if (snprintf(outName, sizeof(outName), "%s_sum", call->var_name) <= 0) return;
    if (st->var64->write_scalar(st->self, call->var_container, outName, acc) == HOI4_OK) {
        ++st->ops_completed;
    }
}

static int32_t HOI4_CALL TrgArray64Sum(const Hoi4VarTriggerCall* call, int64_t* out_left, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int32_t len = 0;
    int32_t i;
    int64_t acc = 0;
    if (!st || !st->var64 || !call || !out_left || !call->var_container || !call->var_name || !call->var_name[0]) return 0;
    if (st->var64->read_array_len(call->var_container, call->var_name, &len) != HOI4_OK || len < 0 || len > 4096) return 0;
    for (i = 0; i < len; ++i) {
        int64_t elem = 0;
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &elem) != HOI4_OK) return 0;
        acc += elem;
    }
    *out_left = acc;
    return 1;
}

static int32_t HOI4_CALL TrgArray64Max(const Hoi4VarTriggerCall* call, int64_t* out_left, void* ud)
{
    Math64State* st = (Math64State*)ud;
    int32_t len = 0;
    int32_t i;
    int64_t best = 0;
    if (!st || !st->var64 || !call || !out_left || !call->var_container || !call->var_name || !call->var_name[0]) return 0;
    if (st->var64->read_array_len(call->var_container, call->var_name, &len) != HOI4_OK || len <= 0 || len > 4096) return 0;
    for (i = 0; i < len; ++i) {
        int64_t elem = 0;
        if (st->var64->read_array_elem(call->var_container, call->var_name, i, &elem) != HOI4_OK) return 0;
        if (i == 0 || elem > best) best = elem;
    }
    *out_left = best;
    return 1;
}

static Hoi4Status HOI4_CALL CmdMath64Info(const Hoi4CommandCall* call, void* ud)
{
    Math64State* st = (Math64State*)ud;
    if (!st || !call || !call->reply_buf || call->reply_cap == 0) return HOI4_ERR_INVALID_ARG;
    snprintf(call->reply_buf, call->reply_cap,
        "math64_plugin ok ops=%d var64_iface=%d effects=sqrt/pow/abs/sort/sum triggers=check_array64_sum/max",
        st->ops_completed, st->var64 != NULL ? 1 : 0);
    return HOI4_OK;
}

static Hoi4Status RegisterBlockEffect(const char* name, const char* desc, const char* loc, Hoi4EffectFn fn)
{
    Hoi4EffectDesc d;
    memset(&d, 0, sizeof(d));
    d.struct_size = sizeof(d);
    d.name = name;
    d.description = desc;
    d.loc_key = loc;
    d.flags = HOI4_REG_FLAG_SCOPE_ANY;
    d.user_data = &g_math;
    d.exec = fn;
    d.kind = HOI4_EFFECT_VAR_VALUE;
    return g_math.host->register_effect(g_math.self, &d);
}

static Hoi4Status RegisterVarTrigger(const char* name, const char* desc, const char* loc, Hoi4TriggerVarFn fn)
{
    Hoi4TriggerDesc d;
    memset(&d, 0, sizeof(d));
    d.struct_size = sizeof(d);
    d.kind = HOI4_TRIGGER_VAR_VALUE;
    d.name = name;
    d.description = desc;
    d.loc_key = loc;
    d.user_data = &g_math;
    d.eval_var = fn;
    return g_math.host->register_trigger(g_math.self, &d);
}

HOI4_SUBPLUGIN_EXPORT Hoi4Status HOI4_CALL Hoi4SubPlugin_Init(
    const Hoi4HostApiV1* host,
    Hoi4PluginHandle self,
    Hoi4PluginManifest* out_manifest)
{
    Hoi4CommandDesc cmd;
    Hoi4Status rc;

    if (!host || !out_manifest) return HOI4_ERR_INVALID_ARG;
    if (host->struct_size < sizeof(Hoi4HostApiV1) || host->api_version < HOI4_PLUGIN_API_VERSION) {
        return HOI4_ERR_UNSUPPORTED_VERSION;
    }

    memset(&g_math, 0, sizeof(g_math));
    g_math.host = host;
    g_math.self = self;
    g_math.var64 = (const Hoi4Var64ApiV1*)host->query_interface(HOI4_IFACE_VAR64_V1, 1u);
    if (!g_math.var64 || g_math.var64->struct_size < sizeof(Hoi4Var64ApiV1)) {
        return HOI4_ERR_UNAVAILABLE;
    }

    out_manifest->struct_size = sizeof(Hoi4PluginManifest);
    out_manifest->min_api_version = HOI4_PLUGIN_API_VERSION;
    out_manifest->id = "math64_plugin";
    out_manifest->name = "64-Bit Math & Array64 Extension";
    out_manifest->version = "1.0.0";
    out_manifest->author = "hoi4-plugin";
    out_manifest->flags = HOI4_PLUGIN_FLAG_NONE;
    out_manifest->user_data = &g_math;

    rc = RegisterBlockEffect("sqrt_variable64", "Replaces a 64-bit variable with its square root.", "EFFECT_SQRT_VARIABLE64", EffSqrtVar64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterBlockEffect("pow_variable64", "Raises a 64-bit variable to the power of value.", "EFFECT_POW_VARIABLE64", EffPowVar64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterBlockEffect("abs_variable64", "Replaces a 64-bit variable with its absolute value.", "EFFECT_ABS_VARIABLE64", EffAbsVar64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterBlockEffect("sort_array64", "Sorts a persistent Array64 in place (value>=0 ascending, <0 descending).", "EFFECT_SORT_ARRAY64", EffSortArray64);
    if (rc != HOI4_OK) return rc;
    rc = RegisterBlockEffect("sum_array64", "Writes the sum of a persistent Array64 into <name>_sum.", "EFFECT_SUM_ARRAY64", EffSumArray64);
    if (rc != HOI4_OK) return rc;

    rc = RegisterVarTrigger("check_array64_sum", "Compares the sum of a persistent Array64 against value.", "TRIGGER_CHECK_ARRAY64_SUM", TrgArray64Sum);
    if (rc != HOI4_OK) return rc;
    rc = RegisterVarTrigger("check_array64_max", "Compares the maximum element of a persistent Array64 against value.", "TRIGGER_CHECK_ARRAY64_MAX", TrgArray64Max);
    if (rc != HOI4_OK) return rc;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "math64_info";
    cmd.description = "Show math64_plugin status and completed operation count";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_math;
    cmd.handler = CmdMath64Info;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    host->log_message(self, HOI4_LOG_INFO, "math64_plugin initialized");
    return HOI4_OK;
}
