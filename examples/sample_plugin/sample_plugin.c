/*
 * Official sample sub-plugin for the HOI4 Plugin Platform (ABI v1).
 *
 * Notice this file includes ONLY <hoi4_plugin_sdk.h> and standard C headers.
 * It has zero dependency on internal HOI4 binary layouts or host source files.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "../../include/hoi4_plugin_sdk.h"

typedef struct SampleState {
    const Hoi4HostApiV1* host;
    Hoi4PluginHandle self;
    int64_t counter_fixed;
    int32_t exec_count;
    int32_t game_ready_notified;
} SampleState;

static SampleState g_state;

static Hoi4Status HOI4_CALL CmdSamplePing(const Hoi4CommandCall* call, void* user_data)
{
    SampleState* st = (SampleState*)user_data;
    const char* tag = (call != NULL && call->argc > 0 && call->argv != NULL && call->argv[0] != NULL)
        ? call->argv[0]
        : "pong";
    const Hoi4DateApiV1* date_api = NULL;
    Hoi4GameDateV1 dt;
    char date_buf[48];
    double counter_val;

    if (st == NULL || call == NULL || call->reply_buf == NULL || call->reply_cap == 0) {
        return HOI4_ERR_INVALID_ARG;
    }

    snprintf(date_buf, sizeof(date_buf), "date=unavailable");
    date_api = (const Hoi4DateApiV1*)st->host->query_interface(HOI4_IFACE_DATE_V1, 1u);
    if (date_api != NULL && date_api->struct_size >= sizeof(Hoi4DateApiV1)) {
        memset(&dt, 0, sizeof(dt));
        dt.struct_size = sizeof(dt);
        if (date_api->read_date(&dt) == HOI4_OK) {
            snprintf(date_buf, sizeof(date_buf), "date=%d.%d.%d.%d",
                dt.year, dt.month, dt.day, dt.hour);
        }
    }

    counter_val = (double)st->counter_fixed / (double)HOI4_FIXED_SCALE;
    snprintf(call->reply_buf, call->reply_cap,
        "sample_ping ok tag=%s %s counter=%.3f execs=%d ready=%d",
        tag, date_buf, counter_val, st->exec_count, st->game_ready_notified);
    return HOI4_OK;
}

static void HOI4_CALL EffAddCounter(const Hoi4EffectCall* call, void* user_data)
{
    SampleState* st = (SampleState*)user_data;
    char msg[160];
    if (st == NULL || call == NULL) return;
    st->counter_fixed += call->param_fixed;
    ++st->exec_count;
    snprintf(msg, sizeof(msg),
        "sample_add_counter delta=%.3f total=%.3f execs=%d",
        (double)call->param_fixed / (double)HOI4_FIXED_SCALE,
        (double)st->counter_fixed / (double)HOI4_FIXED_SCALE,
        st->exec_count);
    st->host->log_message(st->self, HOI4_LOG_INFO, msg);
}

static int32_t HOI4_CALL TrgCounterPositive(const Hoi4TriggerCall* call, void* user_data)
{
    SampleState* st = (SampleState*)user_data;
    (void)call;
    return (st != NULL && st->counter_fixed > 0) ? 1 : 0;
}

static int64_t HOI4_CALL TrgCounterValue(const Hoi4TriggerCall* call, void* user_data)
{
    SampleState* st = (SampleState*)user_data;
    (void)call;
    return st != NULL ? st->counter_fixed : 0;
}

static void HOI4_CALL OnGameReady(Hoi4PluginHandle self, void* user_data)
{
    SampleState* st = (SampleState*)user_data;
    if (st == NULL) return;
    st->game_ready_notified = 1;
    st->host->log_message(self, HOI4_LOG_INFO, "sample_plugin received on_game_ready");
}

HOI4_SUBPLUGIN_EXPORT Hoi4Status HOI4_CALL Hoi4SubPlugin_Init(
    const Hoi4HostApiV1* host,
    Hoi4PluginHandle self,
    Hoi4PluginManifest* out_manifest)
{
    Hoi4CommandDesc cmd;
    Hoi4EffectDesc eff;
    Hoi4TriggerDesc trg_bool;
    Hoi4TriggerDesc trg_val;
    Hoi4Status rc;

    if (host == NULL || out_manifest == NULL) return HOI4_ERR_INVALID_ARG;
    if (host->struct_size < sizeof(Hoi4HostApiV1) || host->api_version < HOI4_PLUGIN_API_VERSION) {
        return HOI4_ERR_UNSUPPORTED_VERSION;
    }

    memset(&g_state, 0, sizeof(g_state));
    g_state.host = host;
    g_state.self = self;

    out_manifest->struct_size = sizeof(Hoi4PluginManifest);
    out_manifest->min_api_version = HOI4_PLUGIN_API_VERSION;
    out_manifest->id = "sample_plugin";
    out_manifest->name = "Official Sample Sub-Plugin";
    out_manifest->version = "1.0.0";
    out_manifest->author = "hoi4-plugin";
    out_manifest->flags = HOI4_PLUGIN_FLAG_NONE;
    out_manifest->user_data = &g_state;
    out_manifest->on_game_ready = OnGameReady;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "sample_ping";
    cmd.alias = "sping";
    cmd.description = "Sample sub-plugin ping command showing args and date query";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "[tag]";
    cmd.flags = HOI4_REG_FLAG_NONE;
    cmd.user_data = &g_state;
    cmd.handler = CmdSamplePing;
    rc = host->register_command(self, &cmd);
    if (rc != HOI4_OK) return rc;

    memset(&eff, 0, sizeof(eff));
    eff.struct_size = sizeof(eff);
    eff.name = "sample_add_counter";
    eff.description = "Adds a fixed-point delta to the sample sub-plugin counter";
    eff.loc_key = "EFFECT_SAMPLE_ADD_COUNTER";
    eff.flags = HOI4_REG_FLAG_SCOPE_ANY;
    eff.user_data = &g_state;
    eff.exec = EffAddCounter;
    rc = host->register_effect(self, &eff);
    if (rc != HOI4_OK) return rc;

    memset(&trg_bool, 0, sizeof(trg_bool));
    trg_bool.struct_size = sizeof(trg_bool);
    trg_bool.kind = HOI4_TRIGGER_BOOL;
    trg_bool.name = "sample_counter_positive";
    trg_bool.description = "Checks whether the sample sub-plugin counter is positive";
    trg_bool.loc_key = "TRIGGER_SAMPLE_COUNTER_POSITIVE";
    trg_bool.user_data = &g_state;
    trg_bool.eval_bool = TrgCounterPositive;
    rc = host->register_trigger(self, &trg_bool);
    if (rc != HOI4_OK) return rc;

    memset(&trg_val, 0, sizeof(trg_val));
    trg_val.struct_size = sizeof(trg_val);
    trg_val.kind = HOI4_TRIGGER_VALUE;
    trg_val.name = "sample_counter_value";
    trg_val.description = "Compares the sample sub-plugin counter value";
    trg_val.loc_key = "TRIGGER_SAMPLE_COUNTER_VALUE";
    trg_val.user_data = &g_state;
    trg_val.eval_value = TrgCounterValue;
    rc = host->register_trigger(self, &trg_val);
    if (rc != HOI4_OK) return rc;

    host->log_message(self, HOI4_LOG_INFO, "sample_plugin initialized");
    return HOI4_OK;
}
