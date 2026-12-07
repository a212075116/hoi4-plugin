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
    HOI4_ERR_INTERNAL            = -9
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

/* Trigger template kinds */
enum {
    HOI4_TRIGGER_BOOL  = 0u,
    HOI4_TRIGGER_VALUE = 1u
};

/* Date add units for Hoi4DateApiV1::add_date */
enum {
    HOI4_DATE_UNIT_YEAR  = 0,
    HOI4_DATE_UNIT_MONTH = 1,
    HOI4_DATE_UNIT_DAY   = 2,
    HOI4_DATE_UNIT_HOUR  = 3
};

typedef struct Hoi4PluginOpaque* Hoi4PluginHandle;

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
} Hoi4EffectDesc;

typedef struct Hoi4TriggerCall {
    uint32_t struct_size;
    void* raw_scope;
    uint32_t scope_mask;
    int32_t is_multiplayer;
} Hoi4TriggerCall;

typedef int32_t (HOI4_CALL *Hoi4TriggerBoolFn)(const Hoi4TriggerCall* call, void* user_data);
typedef int64_t (HOI4_CALL *Hoi4TriggerValueFn)(const Hoi4TriggerCall* call, void* user_data);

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
