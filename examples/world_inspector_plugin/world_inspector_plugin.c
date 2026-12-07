/*
 * Official World Read & Profiler sub-plugin (ABI v1).
 *
 * Demonstrates:
 *  - Consuming "hoi4.world_read.v1" (read-only game state & country metrics)
 *  - Consuming "hoi4.profiler.v1" (frame stats + custom zone recording)
 *  - Exposing live engine state as HOI4 script Triggers with zero reverse engineering
 *
 * Zero dependency on internal host source files or game binary layouts.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "../../include/hoi4_plugin_sdk.h"

typedef struct InspectorState {
    const Hoi4HostApiV1* host;
    const Hoi4WorldReadApiV1* world;
    const Hoi4ProfilerApiV1* prof;
    Hoi4PluginHandle self;
} InspectorState;

static InspectorState g_insp;

static Hoi4Status HOI4_CALL CmdWorldInspect(const Hoi4CommandCall* call, void* ud)
{
    InspectorState* st = (InspectorState*)ud;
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
        snprintf(call->reply_buf, call->reply_cap, "world_inspect: world summary unavailable");
        return HOI4_ERR_UNAVAILABLE;
    }

    if (call->argc > 0 && call->argv != NULL && call->argv[0] != NULL && call->argv[0][0] != 0) {
        if (st->world->find_country_by_tag(call->argv[0], &targetId) != HOI4_OK) {
            snprintf(call->reply_buf, call->reply_cap, "world_inspect: tag not found: %s", call->argv[0]);
            return HOI4_ERR_NOT_FOUND;
        }
    }

    memset(&cs, 0, sizeof(cs));
    cs.struct_size = sizeof(cs);
    if (st->world->read_country(targetId, &cs) != HOI4_OK) {
        snprintf(call->reply_buf, call->reply_cap, "world_inspect: country unavailable id=%u", (unsigned)targetId);
        return HOI4_ERR_UNAVAILABLE;
    }

    memset(&fs, 0, sizeof(fs));
    fs.struct_size = sizeof(fs);
    if (st->prof != NULL) {
        st->prof->record_zone(st->self, "world_inspect_read", 42ULL);
        st->prof->read_frame_stats(&fs);
    }

    snprintf(call->reply_buf, call->reply_cap,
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
    InspectorState* st = (InspectorState*)ud;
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
    InspectorState* st = (InspectorState*)ud;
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
    InspectorState* st = (InspectorState*)ud;
    Hoi4CountrySnapshotV1 cs;
    (void)call;
    if (!st || !st->world) return 0;
    memset(&cs, 0, sizeof(cs));
    cs.struct_size = sizeof(cs);
    if (st->world->read_country(0, &cs) != HOI4_OK) return 0;
    return cs.political_power_fixed;
}

HOI4_SUBPLUGIN_EXPORT Hoi4Status HOI4_CALL Hoi4SubPlugin_Init(
    const Hoi4HostApiV1* host,
    Hoi4PluginHandle self,
    Hoi4PluginManifest* out_manifest)
{
    Hoi4CommandDesc cmd;
    Hoi4TriggerDesc t;
    Hoi4Status rc;

    if (!host || !out_manifest) return HOI4_ERR_INVALID_ARG;
    if (host->struct_size < sizeof(Hoi4HostApiV1) || host->api_version < HOI4_PLUGIN_API_VERSION) {
        return HOI4_ERR_UNSUPPORTED_VERSION;
    }

    memset(&g_insp, 0, sizeof(g_insp));
    g_insp.host = host;
    g_insp.self = self;
    g_insp.world = (const Hoi4WorldReadApiV1*)host->query_interface(HOI4_IFACE_WORLD_READ_V1, 1u);
    g_insp.prof = (const Hoi4ProfilerApiV1*)host->query_interface(HOI4_IFACE_PROFILER_V1, 1u);
    if (!g_insp.world || g_insp.world->struct_size < sizeof(Hoi4WorldReadApiV1)) {
        return HOI4_ERR_UNAVAILABLE;
    }

    out_manifest->struct_size = sizeof(Hoi4PluginManifest);
    out_manifest->min_api_version = HOI4_PLUGIN_API_VERSION;
    out_manifest->id = "world_inspector";
    out_manifest->name = "World State & Profiler Inspector";
    out_manifest->version = "1.0.0";
    out_manifest->author = "hoi4-plugin";
    out_manifest->flags = HOI4_PLUGIN_FLAG_MP_SAFE;
    out_manifest->user_data = &g_insp;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name = "world_inspect";
    cmd.alias = "winspect";
    cmd.description = "Inspect live player or target TAG country stats via hoi4.world_read.v1";
    cmd.arg_count = 1;
    cmd.arg_names[0] = "[TAG]";
    cmd.flags = HOI4_REG_FLAG_ALLOW_MP;
    cmd.user_data = &g_insp;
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
    t.user_data = &g_insp;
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
    t.user_data = &g_insp;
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
    t.user_data = &g_insp;
    t.eval_value = TrgCountryPoliticalPower;
    rc = host->register_trigger(self, &t);
    if (rc != HOI4_OK) return rc;

    host->log_message(self, HOI4_LOG_INFO, "world_inspector initialized");
    return HOI4_OK;
}
