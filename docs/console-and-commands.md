# External Debug Console & In-Game Commands Reference

## 1. External Debug Console (`hoi4_debug_console.exe`)

`hoi4_debug_console.exe` runs as a separate native dark Win32 window grouped directly under **Hearts of Iron IV** on the Windows taskbar (with HOI4's own icon and shared `AppUserModelID`, independent of Windows Terminal / `conhost.exe`), offering colorized live log tailing, command history, read-only Tab completion, and `<command> -help_this` inspection.

> **Multiplayer Boundary**: External console command execution is automatically disabled in multiplayer games.

### Launching
- **Auto-open on game start**: add `-out_console` (or `--out_console`, `-plugin-console`, `-debug`) to HOI4 launch options (e.g., Steam Launch Options); pass `-no_out_console` or `-no-plugin-console` to suppress auto-open
- From inside the game console: run `debugconsole`
- Or launch `hoi4_debug_console.exe` directly from `<HOI4_ROOT>\`

### Command-Line Options

| Flag | Description |
|---|---|
| `--pid <GAME_PID>` | Attach to a specific `hoi4.exe` process (required if multiple instances exist) |
| `--command "<cmd>"` | Execute a single game command non-interactively and print the result |
| `--interactive-command "<cmd>"` | Execute a single command on the interactive lane |
| `--complete <PREFIX>` | Query read-only Tab completion candidates matching `<PREFIX>` |
| `--logs-ms <1..60000>` | Stream plugin logs for the specified duration (milliseconds) and exit |
| `--log-dir <DIR>` | Override the log directory scanned by the console client (reads `game.log`, `error.log`, `plugin.log` or `mod_loader.log`, and `hoi4plugin_function_log.log`) |
| `--read-only` | Connect in read-only mode (disables command submission) |
| `--session-stdio` | Line-oriented interactive stdio session mode |
| `--terminal` | Use the classic text-terminal interface inside an existing shell instead of the native GUI window |
| `--self-test` | Run offline client protocol/logic self-tests |
| `--completion-self-test` | Run offline completion & profile-binding self-tests |
| `--status-color-self-test` | Run console status color formatting self-tests |

### Interactive Slash Commands & Command Help (`-help_this`)

| Command | Action |
|---|---|
| `<command> -help_this` | Inspect any game, plugin, or `/local` command (canonical name, aliases, parameters, description) without executing it; also works via `--command "<cmd> -help_this"` and `--session-stdio` |
| `/help` | Show interactive console help |
| `/filter <all\|game\|error\|plugin\|function>` | Filter displayed log lines by log source channel |
| `/clear` | Clear the console viewport |
| `/reconnect` | Reconnect pipes to the game process |
| `/quit` | Exit the external console cleanly (does not close the game) |

---

## 2. In-Game Console Commands

All commands below are registered into the standard HOI4 console (and accessible through `hoi4_debug_console.exe` in singleplayer).

### Camera Controls

| Command | Alias | Arguments | Description |
|---|---|---|---|
| `setcamheight` | `sch` | `<height>` | Set target map camera height (float, clamped to active `[min, max]`) |
| `setcameraheight_lowerlimit` | `schll` | `<value>` | Smoothly set camera lower height limit (`>= 35`) |
| `setcameraheight_upperlimit` | `schul` | `<value>` | Smoothly set camera upper height limit (`<=` initial game ceiling) |
| `plugin_camera_read` | — | *(none)* | Print current camera height and limits via validated bindings |

### Game Date Controls

| Command | Alias | Arguments | Description |
|---|---|---|---|
| `setgamedate` | `sgd` | `<y.m.d.h>` | Set absolute in-game date (e.g., `sgd 1939.9.1.12`) |
| `addtimeforyears` | `atfy` | `<n>` | Add (or subtract) `n` years |
| `addtimeformonths` | `atfm` | `<n>` | Add (or subtract) `n` months |
| `addtimefordays` | `atfd` | `<n>` | Add (or subtract) `n` days |
| `addtimeforhours` | `atfh` | `<n>` | Add (or subtract) `n` hours |

### Save Loading

| Command | Alias | Arguments | Description |
|---|---|---|---|
| `loadgame` | — | `<savefile>` | Load a save file by name (`.hoi4` suffix optional) |

### Console, Bindings & Achievement Diagnostics

| Command | Alias | Arguments | Description |
|---|---|---|---|
| `debugconsole` | — | *(none)* | Launch the external `hoi4_debug_console.exe` window |
| `plugins` | — | `[id]` | List built-in extensions and loaded external sub-plugins (4096-slot platform), or inspect one by ID |
| `prof` | — | `[reset]` | Show live game frame timing and hotspot profiler stats, or reset counters |
| `world_inspect` | `winspect` | `[TAG]` | Print live world summary and economic/military metrics for the player or any country TAG |
| `math64_info` | — | *(none)* | Print built-in 64-bit math/array extension status and completed operation count |
| `defines_status` | `dstatus` | *(none)* | Show live defines statistics (total, writable, hot, cold startup/cache, unused, modified) |
| `search_defines` | `dsearch` | `<keyword> [group\|unused\|startup\|cache]` | Search all game defines with live values and hot/cold classification |
| `get_define` | `dget` | `<Group.Key[idx]>` | Inspect live value, startup default, type, hot/cold status, and modification state |
| `set_define` | `dset` | `<Group.Key[idx]> <value>` | Modify a define live at runtime (persists automatically in `.hoi4` saves; warns on non-hot defines) |
| `add_define` | `dadd` | `<Group.Key[idx]> <delta>` | Add a numeric delta to a define live at runtime (persists in `.hoi4` saves) |
| `reset_define` | `dreset` | `<Group.Key[idx]>` | Restore one define back to its original `00_defines.lua` default |
| `reset_all_defines` | `dresetall` | *(none)* | Restore all modified defines to defaults and clear them from the current save |
| `export_cold_defines` | `dcold` | `[unused\|startup\|cache\|path]` | Export all non-hot defines to `reports/cold_defines.txt` (`.json`) or preview by category |
| `plugin_script_bindings` | — | *(none)* | Report validation status of the script registration subsystem |
| `achievementcompat` | `achcompat` | *(none)* | Print achievement compatibility status and completion counters |
| `achievementstatus` | `achstatus` | *(none)* | Read current achievement eligibility state (read-only) |
| `achievementsource` | `achsource` | *(none)* | Read achievement definition source status |
| `achievementui` | `achui` | *(none)* | Read achievement frontend UI status |

### Crash Reporter Diagnostics (Dev Builds Only)

> Disabled in default `Release` builds; only registered in `Debug` or when compiled with `HOI4_PLUGIN_ENABLE_DEV_TOOLS`.

| Command | Alias | Arguments | Description |
|---|---|---|---|
| `crashme` | `crm` | *(none)* | Deliberately trigger a worker-thread fault to test crash handling |
| `crashme_main` | `crmm` | *(none)* | Deliberately trigger a calling-thread fault to test crash handling |
