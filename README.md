# hoi4-plugin

**English** | [简体中文](README_CN.md)

Windows x64 native extension plugin for **Hearts of Iron IV** (GPL-3.0), providing 64-bit script variables and persistent arrays, custom Effect/Trigger registration, camera height and game date controls, achievement compatibility, and an out-of-process debug console.

## Features

- **Cross-PC Engine Performance Optimizer & Live Profiler**: Zero-gameplay-change runtime optimizations enabled safely across Intel, AMD (single/dual-CCD & X3D), desktop, and laptop hardware — physical-core worker alignment, adaptive worker micro-spin, lock-free per-thread slab allocator, Speed-5 frame-cap & DXGI VSync bypass (keeping normal caps and VSync on pause, menus, and Speed 1–4), async background log buffering, asymmetric P-Core / V-Cache main-thread rescue, late-game O(1) sparse-set fast-path, optional Speed-5 hands-off render pacing (`perf_render_pace`), and live tick/callstack profiling (`perf_status`, `perf_report`, `perf_sample`). Automatically detects third-party `HOI4-Perf-Accelerator` (`plugins\hoi4_perf_accel.dll`) and yields overlapping perf hooks while keeping all Mod platform features and async log buffering active; pass `-no_perf` to disable all optimizations or `-no_perf_coexist` to override auto-yield.
- **Sub-Plugin Platform & Single-Header C SDK (`include/hoi4_plugin_sdk.h`)**: Hosts up to 256 external Windows x64 sub-plugins and 4096 custom commands / effects / triggers over a stable C ABI (`Hoi4HostApiV1`), supporting both scalar and `{ var = ... value = ... }` block syntax, fault isolation, `plugins.ini` toggling, live frame/hotspot profiling (`prof`), and 6 versioned service interfaces (`hoi4.camera.v1`, `hoi4.date.v1`, `hoi4.var64.v1`, `hoi4.world_read.v1`, `hoi4.profiler.v1`, `hoi4.defines.v1`).
- **Live Runtime Defines Editor & Save Persistence**: Automatically indexes all `common/defines/*.lua` entries (4,490 defines) with console commands (`defines_status`, `search_defines`, `get_define`, `set_define`, `add_define`, `reset_define`, `reset_all_defines`, `export_cold_defines`), Mod script Effects/Trigger (`set_define`, `add_to_define`, `reset_define`, `check_define`), and `hoi4.defines.v1`; automatically classifies and exports non-hot-effective/unused defines to `reports/cold_defines.txt` (`.json`), and persists all runtime overrides inside `.hoi4` save files with automatic reload restoration and new-game reset.
- **64-Bit Script Numerics (`variable64` & `Array64`)**: 64-bit scalar variable effects and journaled persistent arrays (`10` effects + `1` trigger) avoiding 32-bit overflow in script calculations.
- **Custom Effect & Trigger Registration API**: C macros and registration interfaces for adding custom HOI4 script effects, boolean/value/variable triggers, and tooltips.
- **Camera Height & Game Date Controls**: Script effects and console commands for smooth camera height / limit adjustment and in-game calendar manipulation.
- **External Debug Console (`hoi4_debug_console.exe`)**: Standalone native dark Win32 window grouped under **Hearts of Iron IV** on the Windows taskbar with HOI4's own icon (not Windows Terminal / `conhost`), supporting `-out_console` auto-launch, colorized live log streaming, command execution, read-only Tab completion, and `<command> -help_this` read-only command inspection (command execution disabled in multiplayer).
- **Achievement Compatibility**: Preserves vanilla achievement condition checks while providing status/UI diagnostic commands.
- **Fail-Closed Version Profiles (`bindings/`)**: Version-locked binding profiles keyed by `hoi4.exe` SHA-256; unrecognized or unapproved game builds safely disable affected modules rather than running with mismatched profiles.

## Directory Layout

| Path | Description |
|---|---|
| `src/carrier/` | Loader DLL (`D3DCOMPILER_47.dll`) that dynamically proxies system `D3DCOMPILER_47.dll` (29 exports, no game-file renaming) and loads the plugin |
| `src/plugin/` | Main plugin DLL (`hoi4_mod_plugin.dll`) and C/C++ extension modules |
| `src/debug_console/` | Standalone external debug console (`hoi4_debug_console.exe`) |
| `include/` | Public single-header C SDK (`hoi4_plugin_sdk.h`, ABI v1) for external sub-plugins |
| `examples/sample_plugin/` | Minimal self-contained external sub-plugin template (`sample_plugin.dll`) |
| `bindings/` | Per-version SHA-256 binding profiles (`.profile`, `.registry`, `.symbols`) |
| `dist/` | Ready-to-deploy `Release\|x64` static-CRT (`/MT`) binaries (`D3DCOMPILER_47.dll`, `hoi4_mod_plugin.dll`, `hoi4_debug_console.exe`) and `bindings/` (gitignored; included in release archives or built locally) |
| `docs/` | User, modder, and C API interface documentation |
| `Directory.Build.props` | Unified MSBuild settings (Windows SDK `10.0`, static `/MT`, hardening flags) |
| `hoi4-plugin.sln` | Visual Studio 2022 (`v143`, x64) solution file |
| `LICENSE` | GNU General Public License v3.0 |

## Supported Game Versions

| HOI4 Version | `hoi4.exe` SHA-256 | Profile Status |
|---|---|---|
| **1.19.3** | `7dc947be34970da1e1c787bcddbe7f62b610ff258aebf8f06aa8b348f3a031d5` | Enabled & verified (`approve.*=1`) |
| **1.20.1.0** | `b6eac19f0ebf966a2bf2025c0fd1baa187468e4078ad15bcfbb712a26f65e432` | Enabled & verified (`approve.*=1`) |
| **1.20.2.0** | `7c0be4eabf7dff4b9f0196850587325668f383180ae27a6d50623ce307683ecf` | Enabled & verified (`approve.*=1`) |

> Game updates require matching SHA-256 profiles under `<HOI4_ROOT>\hoi4-plugin\bindings\` (or `<HOI4_ROOT>\hoi4plugins\bindings\`).

## Installation (Pre-Built Release)

1. Exit Hearts of Iron IV completely (never overwrite DLLs while the game is running).
2. Download `hoi4-plugin-v<version>-win64.zip` from [GitHub Releases](https://github.com/a212075116/hoi4-plugin/releases/latest) and extract it directly into `<HOI4_ROOT>\` (alongside `hoi4.exe`; no original game files need to be renamed or modified).
   - If installing from a local `dist\` build instead, copy `dist\D3DCOMPILER_47.dll`, `dist\hoi4_mod_plugin.dll`, and `dist\hoi4_debug_console.exe` into `<HOI4_ROOT>\`, and copy `dist\bindings\` into `<HOI4_ROOT>\hoi4-plugin\bindings\` (the plugin checks `hoi4-plugin\bindings\` first, then falls back to `hoi4plugins\bindings\`).
3. Launch the game normally (add `-out_console` to Steam or shortcut launch options to auto-open the external debug console on startup). Runtime module status is written to `<HOI4_ROOT>\hoi4plugin_function_log.log` and loader logs to `<HOI4_ROOT>\reports\mod_loader.log`.

## Building from Source

Requirements: Visual Studio 2022 (`v143` toolset with MASM), Windows 10/11 SDK (`10.0`), x64. All targets link statically (`/MT`) with no external VC++ Redistributable dependency.

```bat
msbuild hoi4-plugin.sln /p:Configuration=Release /p:Platform=x64
```

Compiled binaries are emitted to `build\Release\` (`D3DCOMPILER_47.dll`, `hoi4_mod_plugin.dll`, `hoi4_debug_console.exe`).

## Interface Documentation

- [Sub-Plugin Platform SDK](docs/subplugin-sdk.md) — Building, deploying, and managing external sub-plugins with `include/hoi4_plugin_sdk.h`
- [Script Effects & Triggers](docs/script-effects-and-triggers.md) — `variable64`, `Array64`, camera effects, game date effects, and custom triggers for HOI4 mod scripts
- [Console & Commands](docs/console-and-commands.md) — External debug console CLI usage and all in-game console commands
- [Native Extension API](docs/native-extension-api.md) — C/C++ registration interfaces for adding new commands, effects, triggers, and version profiles

## Scope & Safety Boundaries

- **Singleplayer focus**: External console commands are disabled in multiplayer sessions.
- **Vanilla achievement rules preserved**: Achievement compatibility does not unlock or grant achievements automatically; vanilla achievement conditions still apply.
- **No hot-unloading**: Once initialized, plugin services live for the lifetime of the game process.

## License & Third-Party Notices

- This project is licensed under the **GNU General Public License v3.0 (GPL-3.0)** — see [LICENSE](LICENSE).
- Bundles **MinHook** (`src/plugin/SDK_RVA/minihook/`), licensed under the BSD 2-Clause License (see `src/plugin/SDK_RVA/minihook/LICENSE.txt`).
