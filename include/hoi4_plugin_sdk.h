#ifndef HOI4_PLUGIN_SDK_H
#define HOI4_PLUGIN_SDK_H

/*
 * HOI4 Plugin Platform Public C SDK (ABI v1)
 *
 * Self-contained single-header ABI for external sub-plugins loaded by
 * hoi4_mod_plugin.dll. Sub-plugins include only this header and never depend
 * on internal game binary layouts or host compiler runtime details.
 *
 * License: GNU General Public License v3.0 (GPL-3.0)
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#define HOI4_CALL __cdecl
#define HOI4_SUBPLUGIN_EXPORT __declspec(dllexport)
#else
#define HOI4_CALL
#define HOI4_SUBPLUGIN_EXPORT
#endif

#define HOI4_PLUGIN_API_VERSION        1u
#define HOI4_SUBPLUGIN_ENTRY_NAME      "Hoi4SubPlugin_Init"
#define HOI4_FIXED_SCALE               100000LL
#define HOI4_CMD_MAX_ARGS              8u

/* Service interface names for Hoi4HostApiV1::query_interface */
#define HOI4_IFACE_CAMERA_V1           "hoi4.camera.v1"
#define HOI4_IFACE_DATE_V1             "hoi4.date.v1"
#define HOI4_IFACE_VAR64_V1            "hoi4.var64.v1"
#define HOI4_IFACE_WORLD_READ_V1       "hoi4.world_read.v1"
#define HOI4_IFACE_PROFILER_V1         "hoi4.profiler.v1"
#define HOI4_IFACE_DEFINES_V1          "hoi4.defines.v1"

/* Status codes */
typedef int32_t Hoi4Status;
enum {
    HOI4_OK                      =  0,
    HOI4_ERR_INVALID_ARG         = -1,
    HOI4_ERR_UNSUPPORTED_VERSION = -2,
    HOI4_ERR_WRONG_PHASE         = -3,
    HOI4_ERR_UNAVAILABLE         = -4,
    HOI4_ERR_DUPLICATE_NAME      = -5,
    HOI4_ERR_CAPACITY_FULL       = -6,
    HOI4_ERR_INVALID_NAME        = -7,
    HOI4_ERR_MULTIPLAYER_BLOCKED = -8,
    HOI4_ERR_INTERNAL            = -9,
    HOI4_ERR_NOT_FOUND           = -10
};

/* Log severity levels */
enum {
    HOI4_LOG_DEBUG = 0,
    HOI4_LOG_INFO  = 1,
    HOI4_LOG_WARN  = 2,
    HOI4_LOG_ERROR = 3
};

/* Plugin manifest flags */
enum {
    HOI4_PLUGIN_FLAG_NONE    = 0u,
    HOI4_PLUGIN_FLAG_MP_SAFE = (1u << 0)
};

/* Registration flags for commands, effects, and triggers */
enum {
    HOI4_REG_FLAG_NONE      = 0u,
    HOI4_REG_FLAG_ALLOW_MP  = (1u << 0),
    HOI4_REG_FLAG_SCOPE_ANY = (1u << 1)
};

/* Effect syntax kinds */
enum {
    HOI4_EFFECT_SCALAR    = 0u, /* my_effect = 2.5  or  my_effect = text */
    HOI4_EFFECT_VAR_VALUE = 1u  /* my_effect = { var = name[^idx] value = expr } */
};

/* Trigger template kinds */
enum {
    HOI4_TRIGGER_BOOL      = 0u, /* my_trigger = yes / no */
    HOI4_TRIGGER_VALUE     = 1u, /* my_trigger > 2.5 */
    HOI4_TRIGGER_VAR_VALUE = 2u  /* my_trigger = { var = name[^idx|^num] value = expr compare = ... } */
};

/* Comparison operators for HOI4_TRIGGER_VAR_VALUE */
enum {
    HOI4_CMP_UNKNOWN = 0,
    HOI4_CMP_GT      = 1,
    HOI4_CMP_LT      = 2,
    HOI4_CMP_NE      = 3,
    HOI4_CMP_LE      = 4,
    HOI4_CMP_EQ      = 5,
    HOI4_CMP_GE      = 6
};

/* Date add units for Hoi4DateApiV1::add_date */
enum {
    HOI4_DATE_UNIT_YEAR  = 0,
    HOI4_DATE_UNIT_MONTH = 1,
    HOI4_DATE_UNIT_DAY   = 2,
    HOI4_DATE_UNIT_HOUR  = 3
};

typedef struct Hoi4PluginOpaque* Hoi4PluginHandle;
typedef struct Hoi4VarContainerOpaque* Hoi4VarContainer;

typedef struct Hoi4CommandCall {
    uint32_t struct_size;
    int32_t argc;
    const char* const* argv;
    int32_t is_multiplayer;
    char* reply_buf;
    size_t reply_cap;
} Hoi4CommandCall;

typedef Hoi4Status (HOI4_CALL *Hoi4CommandFn)(const Hoi4CommandCall* call, void* user_data);

typedef struct Hoi4CommandDesc {
    uint32_t struct_size;
    const char* name;
    const char* alias;
    const char* description;
    uint32_t arg_count;
    const char* arg_names[HOI4_CMD_MAX_ARGS];
    uint32_t flags;
    void* user_data;
    Hoi4CommandFn handler;
} Hoi4CommandDesc;

typedef struct Hoi4EffectCall {
    uint32_t struct_size;
    void* raw_scope;
    float param_float;
    int32_t has_param_text;
    int64_t param_fixed;
    const char* param_text;
    int32_t is_multiplayer;
    uint32_t kind;
    const char* var_name;
    Hoi4VarContainer var_container;
    int32_t has_var_index;
    int32_t var_index;
    int32_t is_var_count;
    int32_t reserved;
} Hoi4EffectCall;

typedef void (HOI4_CALL *Hoi4EffectFn)(const Hoi4EffectCall* call, void* user_data);

typedef struct Hoi4EffectDesc {
    uint32_t struct_size;
    const char* name;
    const char* description;
    const char* loc_key;
    uint32_t flags;
    void* user_data;
    Hoi4EffectFn exec;
    uint32_t kind;
    uint32_t reserved;
} Hoi4EffectDesc;

typedef struct Hoi4TriggerCall {
    uint32_t struct_size;
    void* raw_scope;
    uint32_t scope_mask;
    int32_t is_multiplayer;
} Hoi4TriggerCall;

typedef struct Hoi4VarTriggerCall {
    uint32_t struct_size;
    void* raw_scope;
    uint32_t scope_mask;
    int32_t is_multiplayer;
    const char* var_name;
    Hoi4VarContainer var_container;
    int32_t has_var_index;
    int32_t var_index;
    int32_t is_var_count;
    int32_t compare_op;
    int64_t rhs_fixed;
} Hoi4VarTriggerCall;

typedef int32_t (HOI4_CALL *Hoi4TriggerBoolFn)(const Hoi4TriggerCall* call, void* user_data);
typedef int64_t (HOI4_CALL *Hoi4TriggerValueFn)(const Hoi4TriggerCall* call, void* user_data);
typedef int32_t (HOI4_CALL *Hoi4TriggerVarFn)(const Hoi4VarTriggerCall* call, int64_t* out_left_fixed, void* user_data);

typedef struct Hoi4TriggerDesc {
    uint32_t struct_size;
    uint32_t kind;
    const char* name;
    const char* description;
    const char* loc_key;
    uint32_t flags;
    void* user_data;
    Hoi4TriggerBoolFn eval_bool;
    Hoi4TriggerValueFn eval_value;
    Hoi4TriggerVarFn eval_var;
} Hoi4TriggerDesc;

typedef struct Hoi4PluginManifest {
    uint32_t struct_size;
    uint32_t min_api_version;
    const char* id;
    const char* name;
    const char* version;
    const char* author;
    uint32_t flags;
    uint32_t reserved;
    void* user_data;
    void (HOI4_CALL *on_effects_ready)(Hoi4PluginHandle self, void* user_data);
    void (HOI4_CALL *on_triggers_ready)(Hoi4PluginHandle self, void* user_data);
    void (HOI4_CALL *on_console_ready)(Hoi4PluginHandle self, void* user_data);
    void (HOI4_CALL *on_game_ready)(Hoi4PluginHandle self, void* user_data);
    void (HOI4_CALL *on_shutdown)(Hoi4PluginHandle self, void* user_data);
} Hoi4PluginManifest;

typedef struct Hoi4HostApiV1 {
    uint32_t struct_size;
    uint32_t api_version;
    const char* host_version;
    const char* game_sha256;
    const char* game_root_utf8;
    const char* plugins_dir_utf8;
    int32_t (HOI4_CALL *is_capability_ready)(const char* capability_name);
    int32_t (HOI4_CALL *is_multiplayer)(void);
    void (HOI4_CALL *log_message)(Hoi4PluginHandle self, int32_t level, const char* message);
    Hoi4Status (HOI4_CALL *register_command)(Hoi4PluginHandle self, const Hoi4CommandDesc* desc);
    Hoi4Status (HOI4_CALL *register_effect)(Hoi4PluginHandle self, const Hoi4EffectDesc* desc);
    Hoi4Status (HOI4_CALL *register_trigger)(Hoi4PluginHandle self, const Hoi4TriggerDesc* desc);
    const void* (HOI4_CALL *query_interface)(const char* interface_name, uint32_t version);
} Hoi4HostApiV1;

/* Optional service interface: hoi4.camera.v1 */
typedef struct Hoi4CameraStateV1 {
    uint32_t struct_size;
    float height;
    int32_t minimum;
    int32_t maximum;
    char status[64];
} Hoi4CameraStateV1;

typedef struct Hoi4CameraApiV1 {
    uint32_t struct_size;
    Hoi4Status (HOI4_CALL *read_camera)(Hoi4CameraStateV1* out_state);
} Hoi4CameraApiV1;

/* Optional service interface: hoi4.date.v1 */
typedef struct Hoi4GameDateV1 {
    uint32_t struct_size;
    int32_t year;
    int32_t month;
    int32_t day;
    int32_t hour;
    int32_t raw_hours;
} Hoi4GameDateV1;

typedef struct Hoi4DateApiV1 {
    uint32_t struct_size;
    Hoi4Status (HOI4_CALL *read_date)(Hoi4GameDateV1* out_date);
    Hoi4Status (HOI4_CALL *set_date_text)(Hoi4PluginHandle self, const char* text);
    Hoi4Status (HOI4_CALL *add_date)(Hoi4PluginHandle self, int32_t unit, int32_t delta);
} Hoi4DateApiV1;

/* Optional service interface: hoi4.var64.v1 */
typedef struct Hoi4Var64ApiV1 {
    uint32_t struct_size;
    Hoi4Status (HOI4_CALL *read_scalar)(Hoi4VarContainer container, const char* name, int64_t* out_fixed);
    Hoi4Status (HOI4_CALL *write_scalar)(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int64_t value_fixed);
    Hoi4Status (HOI4_CALL *read_array_len)(Hoi4VarContainer container, const char* name, int32_t* out_len);
    Hoi4Status (HOI4_CALL *read_array_elem)(Hoi4VarContainer container, const char* name, int32_t index, int64_t* out_fixed);
    Hoi4Status (HOI4_CALL *write_array_elem)(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int32_t index, int64_t value_fixed);
    Hoi4Status (HOI4_CALL *create_array)(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int32_t initial_len);
    Hoi4Status (HOI4_CALL *append_array)(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int64_t value_fixed);
    Hoi4Status (HOI4_CALL *resize_array)(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name, int32_t new_len);
    Hoi4Status (HOI4_CALL *clear_array)(Hoi4PluginHandle self, Hoi4VarContainer container, const char* name);
} Hoi4Var64ApiV1;

/* Optional service interface: hoi4.world_read.v1 (strictly read-only) */
typedef struct Hoi4WorldSummaryV1 {
    uint32_t struct_size;
    int32_t in_game;
    int32_t is_paused;
    int32_t is_multiplayer;
    uint32_t player_country_id;
    char player_tag[8];
    int32_t year;
    int32_t month;
    int32_t day;
    int32_t hour;
    int32_t raw_hours;
    uint32_t province_count;
    uint32_t state_count;
    uint32_t country_count;
} Hoi4WorldSummaryV1;

typedef struct Hoi4CountrySnapshotV1 {
    uint32_t struct_size;
    uint32_t country_id;
    char tag[8];
    int64_t political_power_fixed;
    int64_t command_power_fixed;
    int64_t stability_fixed;
    int64_t war_support_fixed;
    int64_t army_xp_fixed;
    int64_t navy_xp_fixed;
    int64_t air_xp_fixed;
    int32_t civilian_factories;
    int32_t available_civilian_factories;
    int32_t military_factories;
    int32_t available_military_factories;
    uint32_t army_count;
    uint32_t fleet_count;
    uint32_t production_line_count;
    uint32_t reserved;
} Hoi4CountrySnapshotV1;

typedef struct Hoi4WorldReadApiV1 {
    uint32_t struct_size;
    Hoi4Status (HOI4_CALL *read_world_summary)(Hoi4WorldSummaryV1* out_summary);
    Hoi4Status (HOI4_CALL *read_country)(uint32_t country_id, Hoi4CountrySnapshotV1* out_country);
    Hoi4Status (HOI4_CALL *find_country_by_tag)(const char* tag, uint32_t* out_country_id);
} Hoi4WorldReadApiV1;

/* Optional service interface: hoi4.profiler.v1 */
enum {
    HOI4_PROF_KIND_COMMAND = 0u,
    HOI4_PROF_KIND_EFFECT  = 1u,
    HOI4_PROF_KIND_TRIGGER = 2u,
    HOI4_PROF_KIND_ZONE    = 3u
};

typedef struct Hoi4FrameStatsV1 {
    uint32_t struct_size;
    uint32_t reserved;
    uint64_t frame_count;
    uint64_t last_frame_us;
    uint64_t avg_frame_us;
    uint64_t max_frame_us;
    uint64_t spikes_over_33ms;
    uint64_t spikes_over_100ms;
} Hoi4FrameStatsV1;

typedef struct Hoi4ProfEntryV1 {
    uint32_t struct_size;
    uint32_t kind;
    char plugin_id[36];
    char name[64];
    uint64_t calls;
    uint64_t total_us;
    uint64_t max_us;
} Hoi4ProfEntryV1;

typedef struct Hoi4ProfilerApiV1 {
    uint32_t struct_size;
    Hoi4Status (HOI4_CALL *read_frame_stats)(Hoi4FrameStatsV1* out_stats);
    Hoi4Status (HOI4_CALL *read_top_entries)(Hoi4ProfEntryV1* out_entries, uint32_t max_entries, uint32_t* out_count);
    Hoi4Status (HOI4_CALL *record_zone)(Hoi4PluginHandle self, const char* zone_name, uint64_t duration_us);
    Hoi4Status (HOI4_CALL *reset)(Hoi4PluginHandle self);
} Hoi4ProfilerApiV1;

/* Optional service interface: hoi4.defines.v1 */
enum {
    HOI4_DEFINE_UNKNOWN       = 0u,
    HOI4_DEFINE_FIXED100K     = 1u,
    HOI4_DEFINE_INT32         = 2u,
    HOI4_DEFINE_FLOAT         = 3u,
    HOI4_DEFINE_FIXED32K      = 4u,
    HOI4_DEFINE_BOOL          = 5u,
    HOI4_DEFINE_STRING        = 6u,
    HOI4_DEFINE_GAMEDATE      = 7u,
    HOI4_DEFINE_VEC_FIXED100K = 8u,
    HOI4_DEFINE_VEC_FLOAT     = 9u,
    HOI4_DEFINE_VEC_INT32     = 10u,
    HOI4_DEFINE_FLOAT3        = 11u,
    HOI4_DEFINE_FLOAT2        = 12u,
    HOI4_DEFINE_COMPLEX       = 13u
};

enum {
    HOI4_DEFINE_HOT           = 0u,
    HOI4_DEFINE_COLD_STARTUP  = 1u,
    HOI4_DEFINE_COLD_CACHE    = 2u,
    HOI4_DEFINE_UNUSED        = 3u
};

typedef struct Hoi4DefineStatsV1 {
    uint32_t struct_size;
    uint32_t total_count;
    uint32_t writable_count;
    uint32_t hot_count;
    uint32_t cold_startup_count;
    uint32_t cold_cache_count;
    uint32_t unused_count;
    uint32_t modified_count;
} Hoi4DefineStatsV1;

typedef struct Hoi4DefineInfoV1 {
    uint32_t struct_size;
    uint32_t type;
    uint32_t hotness;
    uint32_t xref_count;
    int32_t element_count;
    int32_t modified;
    int64_t current_fixed;
    int64_t default_fixed;
    char name[128];
    char reason[96];
} Hoi4DefineInfoV1;

typedef struct Hoi4DefinesApiV1 {
    uint32_t struct_size;
    Hoi4Status (HOI4_CALL *get_stats)(Hoi4DefineStatsV1* out_stats);
    Hoi4Status (HOI4_CALL *describe)(const char* name, int32_t index, Hoi4DefineInfoV1* out_info);
    Hoi4Status (HOI4_CALL *read_fixed)(const char* name, int32_t index, int64_t* out_fixed);
    Hoi4Status (HOI4_CALL *write_fixed)(Hoi4PluginHandle self, const char* name, int32_t index, int64_t value_fixed);
    Hoi4Status (HOI4_CALL *add_fixed)(Hoi4PluginHandle self, const char* name, int32_t index, int64_t delta_fixed, int64_t* out_new_fixed);
    Hoi4Status (HOI4_CALL *reset)(Hoi4PluginHandle self, const char* name, int32_t index);
    Hoi4Status (HOI4_CALL *reset_all)(Hoi4PluginHandle self);
    Hoi4Status (HOI4_CALL *export_cold_report)(const char* file_path, uint32_t* out_cold_count);
} Hoi4DefinesApiV1;

/* Required entry point exported by every sub-plugin DLL */
typedef Hoi4Status (HOI4_CALL *Hoi4SubPluginInitFn)(
    const Hoi4HostApiV1* host,
    Hoi4PluginHandle self,
    Hoi4PluginManifest* out_manifest
);

#ifdef __cplusplus
}
#endif

#endif /* HOI4_PLUGIN_SDK_H */
