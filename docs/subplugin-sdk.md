# Sub-Plugin Platform SDK (ABI v1)

`hoi4-plugin` acts as an extensible host platform for external Windows x64 sub-plugins. External plugins compile against a single self-contained C header ([`include/hoi4_plugin_sdk.h`](../include/hoi4_plugin_sdk.h)) with no dependency on internal host source files or game binary layouts, allowing sub-plugins to remain binary-compatible across game updates once the host's `bindings/` profiles are updated.

- **Platform capacity**: up to **256** sub-plugins, **4096** custom console commands, **4096** custom script Effects, and **4096** custom script Triggers (backed by static read-only code trampolines with zero runtime executable-memory generation).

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

### Inspecting Plugins & Profiling

Use the built-in in-game (or external debug console) commands:

- `plugins` / `plugins <id_or_filename>` — lists platform API version, slot capacity, loaded/disabled/failed counts, and per-plugin registration totals
- `prof` / `prof reset` — prints live game frame timing (`frames`, `avg`, `max`, `spikes >33ms / >100ms`) and Top-N sub-plugin/zone latency hotspots

---

## 2. Official Example Sub-Plugins

Three self-contained reference projects live under `examples/` (prebuilt DLLs are staged in `dist/examples/`):

| Example Project | Demonstrated Capabilities |
|---|---|
| [`examples/sample_plugin/`](../examples/sample_plugin/sample_plugin.c) | Scalar Effect, Bool & Value Triggers, Console Command + alias, `hoi4.date.v1`, `on_game_ready` |
| [`examples/math64_plugin/`](../examples/math64_plugin/math64_plugin.c) | Block-syntax Effects (`sqrt_variable64`, `pow_variable64`, `abs_variable64`, `sort_array64`, `sum_array64`), Block-syntax Triggers (`check_array64_sum`, `check_array64_max`), and `hoi4.var64.v1` |
| [`examples/world_inspector_plugin/`](../examples/world_inspector_plugin/world_inspector_plugin.c) | Read-only game state command (`world_inspect [TAG]`), live game-state Triggers (`game_is_paused`, `country_military_factories`, `country_political_power`), `hoi4.world_read.v1`, and `hoi4.profiler.v1` |

Build any example independently with MSBuild:

```bat
msbuild examples\math64_plugin\math64_plugin.vcxproj /p:Configuration=Release /p:Platform=x64
```

---

## 3. Registration Phases & Script Primitives

Sub-plugins export `Hoi4SubPlugin_Init(host, self, out_manifest)` and may register **Commands**, **Effects**, and **Triggers** either queued inside `Hoi4SubPlugin_Init` (with atomic rollback if initialization fails) or dynamically inside `on_effects_ready`, `on_triggers_ready`, and `on_console_ready`. Registration closes once `on_game_ready` fires (`HOI4_ERR_WRONG_PHASE`).

### Supported Effect Kinds (`Hoi4EffectDesc.kind`)
- `HOI4_EFFECT_SCALAR`: Single scalar or text value (`my_effect = 2.5` or `my_effect = text`), providing `param_float`, exact 64-bit `param_fixed` (`100000` scale), and optional `param_text`.
- `HOI4_EFFECT_VAR_VALUE`: Block syntax (`my_effect = { var = name[^idx] value = expr }`), providing pre-resolved `var_name`, scope-resolved `var_container` (supporting `ROOT`/`PREV`/`FROM`/`global`), optional array index/count flags, and 64-bit `param_fixed`.

### Supported Trigger Kinds (`Hoi4TriggerDesc.kind`)
- `HOI4_TRIGGER_BOOL`: Boolean predicate (`my_trigger = yes / no`; host handles inversion).
- `HOI4_TRIGGER_VALUE`: Numeric comparison (`my_trigger > 2.5`; return `int64_t` in `100000` fixed-point scale).
- `HOI4_TRIGGER_VAR_VALUE`: Block comparison (`my_trigger = { var = name[^idx|^num] value = expr compare = ... }`; return left-hand `int64_t` in `eval_var`, host handles all 6 comparison operators and tooltips).

### Naming & Collision Rules
- **Plugin ID**: `[a-z][a-z0-9_]{0,31}`, unique across loaded plugins.
- **Effects / Triggers**: `[a-z_][a-z0-9_]{0,62}`; collisions with game keywords, host built-ins, or other sub-plugins are rejected (`HOI4_ERR_DUPLICATE_NAME`).
- **Commands / Aliases**: `[A-Za-z0-9_.-]{1,47}`, case-insensitively unique.

---

## 4. Versioned Host Service Interfaces (`query_interface`)

Obtain optional host services via `host->query_interface(name, 1u)`:

| Interface Name | Struct | Capabilities |
|---|---|---|
| `hoi4.camera.v1` | `Hoi4CameraApiV1` | `read_camera` — current map camera height and active limits |
| `hoi4.date.v1` | `Hoi4DateApiV1` | `read_date`, `set_date_text`, `add_date` (writes blocked in multiplayer) |
| `hoi4.var64.v1` | `Hoi4Var64ApiV1` | `read_scalar`, `write_scalar`, `read_array_len`, `read_array_elem`, `write_array_elem`, `create_array`, `append_array`, `resize_array`, `clear_array` (writes use journaled persistence and are blocked in multiplayer) |
| `hoi4.world_read.v1` | `Hoi4WorldReadApiV1` | Strictly read-only `read_world_summary` (pause, date, player tag, map counts), `read_country` (PP, CP, stability, war support, army/navy/air XP, civilian/military factories, divisions, fleets, production lines), and `find_country_by_tag` |
| `hoi4.profiler.v1` | `Hoi4ProfilerApiV1` | `read_frame_stats`, `read_top_entries`, `record_zone`, `reset` |

---

## 5. Fault Isolation & Multiplayer Safety

- **Fault isolation**: Sub-plugin load, init, lifecycle callbacks, and runtime executions run under structured exception handling. A crashing sub-plugin is marked `FAULTED`, logged, and disabled for all subsequent calls without crashing the host or game.
- **Multiplayer fail-closed**: Commands and effects are blocked in multiplayer unless the registration sets `HOI4_REG_FLAG_ALLOW_MP` or the manifest declares `HOI4_PLUGIN_FLAG_MP_SAFE`. All state-writing service calls (`hoi4.date.v1` writes and `hoi4.var64.v1` writes) return `HOI4_ERR_MULTIPLAYER_BLOCKED` in multiplayer.
