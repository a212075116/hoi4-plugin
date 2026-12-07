# Sub-Plugin Platform SDK (ABI v1)

`hoi4-plugin` acts as an extensible host platform for external Windows x64 sub-plugins. External plugins compile against a single self-contained C header ([`include/hoi4_plugin_sdk.h`](../include/hoi4_plugin_sdk.h)) with no dependency on internal host source files or game-version internals, allowing sub-plugins to remain binary-compatible across game updates once the host's `bindings/` profiles are updated.

---

## 1. Deployment & Discovery

Sub-plugins are loaded deterministically (alphabetical filename order) at startup from:

1. `<HOI4_ROOT>\hoi4-plugin\plugins\*.dll` (primary)
2. `<HOI4_ROOT>\hoi4plugins\plugins\*.dll` (fallback; duplicate basenames already seen in primary are skipped)

> **Security Boundary**: Native DLLs are never loaded automatically from Steam Workshop or user `mod/` folders. Mod scripts can verify host availability using `hoi4_plugin_host_ready = yes`.

### Disabling Plugins (`plugins.ini`)

Create `plugins.ini` inside the `plugins\` folder to disable specific plugins by filename or manifest ID without deleting files:

```ini
[disabled]
sample_plugin.dll = 1
my_plugin_id = 1
```

### Inspecting Loaded Plugins

Use the in-game (or external debug console) command:

- `plugins` — lists API version, loaded/disabled/failed counts, and per-plugin registration totals
- `plugins <id_or_filename>` — shows detailed status, version, multiplayer flag, and failure reason if rejected/faulted

---

## 2. Writing a Sub-Plugin

Include only `include/hoi4_plugin_sdk.h` and export `Hoi4SubPlugin_Init`:

```c
#include <stdio.h>
#include <string.h>
#include "hoi4_plugin_sdk.h"

static Hoi4Status HOI4_CALL MyCmd(const Hoi4CommandCall* call, void* user_data)
{
    (void)user_data;
    snprintf(call->reply_buf, call->reply_cap, "hello argc=%d", call->argc);
    return HOI4_OK;
}

HOI4_SUBPLUGIN_EXPORT Hoi4Status HOI4_CALL Hoi4SubPlugin_Init(
    const Hoi4HostApiV1* host,
    Hoi4PluginHandle self,
    Hoi4PluginManifest* out_manifest)
{
    Hoi4CommandDesc cmd;
    if (host->struct_size < sizeof(Hoi4HostApiV1) || host->api_version < HOI4_PLUGIN_API_VERSION)
        return HOI4_ERR_UNSUPPORTED_VERSION;

    out_manifest->struct_size     = sizeof(Hoi4PluginManifest);
    out_manifest->min_api_version = HOI4_PLUGIN_API_VERSION;
    out_manifest->id              = "my_plugin";
    out_manifest->name            = "My Plugin";
    out_manifest->version         = "1.0.0";
    out_manifest->flags           = HOI4_PLUGIN_FLAG_NONE;

    memset(&cmd, 0, sizeof(cmd));
    cmd.struct_size = sizeof(cmd);
    cmd.name        = "my_cmd";
    cmd.description = "Example command";
    cmd.handler     = MyCmd;
    return host->register_command(self, &cmd);
}
```

A complete working reference is provided in [`examples/sample_plugin/sample_plugin.c`](../examples/sample_plugin/sample_plugin.c). Build it independently with:

```bat
msbuild examples\sample_plugin\sample_plugin.vcxproj /p:Configuration=Release /p:Platform=x64
```

---

## 3. Registration Phases & Lifecycle

Every sub-plugin may register **Commands**, **Effects**, and **Triggers** in either of two ways:

1. **Queued during `Hoi4SubPlugin_Init`**: The host validates names/collisions immediately, queues the entries, and commits them automatically when each game subsystem becomes ready. If initialization returns an error, fails manifest validation, or faults, all queued entries from that plugin are rolled back atomically.
2. **Dynamic inside lifecycle callbacks**: Supply optional callbacks on `Hoi4PluginManifest`:
   - `on_effects_ready(self, user_data)` — immediate `register_effect` calls allowed
   - `on_triggers_ready(self, user_data)` — immediate `register_trigger` calls allowed
   - `on_console_ready(self, user_data)` — immediate `register_command` calls allowed
   - `on_game_ready(self, user_data)` — fired once the game state and UI are live; registration windows are closed (`HOI4_ERR_WRONG_PHASE`)

### Naming & Collision Rules
- **Plugin ID**: `[a-z][a-z0-9_]{0,31}`, unique across loaded plugins.
- **Effects / Triggers**: `[a-z_][a-z0-9_]{0,62}`; collisions with built-in game tokens, host built-ins, or other sub-plugins are rejected (`HOI4_ERR_DUPLICATE_NAME`).
- **Commands / Aliases**: `[A-Za-z0-9_.-]{1,47}`, case-insensitively unique across built-in and sub-plugin commands.

### Supported Script Primitives (ABI v1)
- **Commands (`Hoi4CommandDesc`)**: Up to 8 string arguments (`call->argc`, `call->argv`), reply written into `call->reply_buf`.
- **Effects (`Hoi4EffectDesc`)**: Receives pre-resolved `param_float`, exact 64-bit `param_fixed` (`100000` scale), optional `param_text`, and `raw_scope`. Set `HOI4_REG_FLAG_SCOPE_ANY` for any-scope effects.
- **Triggers (`Hoi4TriggerDesc`)**:
  - `HOI4_TRIGGER_BOOL`: Return non-zero for `true`; host handles `= yes` / `= no` inversion automatically.
  - `HOI4_TRIGGER_VALUE`: Return fixed-point `int64_t` (`100000` scale); host handles numeric comparisons (`>`, `<`, `=`) and tooltips.

---

## 4. Service Interfaces (`query_interface`)

Optional versioned host services are obtained via `host->query_interface(name, version)`:

| Interface Name | Version | Struct | Capabilities |
|---|---|---|---|
| `hoi4.camera.v1` | `1` | `Hoi4CameraApiV1` | `read_camera(Hoi4CameraStateV1*)` |
| `hoi4.date.v1` | `1` | `Hoi4DateApiV1` | `read_date`, `set_date_text`, `add_date` (writes blocked in multiplayer) |

---

## 5. Fault Isolation & Multiplayer Safety

- **Fault isolation**: Sub-plugin load, initialization, lifecycle callbacks, and runtime command/effect/trigger executions are isolated by structured exception handling. A crashing sub-plugin is marked `FAULTED`, logged, and disabled for all subsequent calls without terminating the host or game.
- **Multiplayer fail-closed**: Commands and effects are blocked in multiplayer unless the registration sets `HOI4_REG_FLAG_ALLOW_MP` or the plugin manifest declares `HOI4_PLUGIN_FLAG_MP_SAFE`. Date writes through `hoi4.date.v1` are always blocked in multiplayer (`HOI4_ERR_MULTIPLAYER_BLOCKED`).
