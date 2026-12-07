# Script Effects & Triggers Reference

This guide documents all custom Hearts of Iron IV script **Effects** and **Triggers** exposed by `hoi4-plugin` for mod authors.

---

## 1. 64-Bit Scalar Variables (`variable64`)

All scalar 64-bit effects use the standard HOI4 `var = <name> value = <expr>` block syntax (same syntax as vanilla `set_variable`) and operate in full 64-bit fixed-point precision across country, state, character, and `global` scopes.

| Effect | Description |
|---|---|
| `set_variable64` | Assigns a 64-bit value to a variable |
| `add_to_variable64` | Adds a 64-bit value to a variable |
| `modulo_variable64` | Sets a variable to the remainder of dividing by `value` |
| `round_variable64` | Rounds a 64-bit variable to the nearest integer |
| `clamp_variable64` | Raises a 64-bit variable to `value` if it is below `value` |
| `clamp_variable64_max` | Lowers a 64-bit variable to `value` if it is above `value` |
| `sqrt_variable64` | Replaces a 64-bit (or vanilla) variable with its square root (negative clamped to `0`) |
| `pow_variable64` | Raises a 64-bit (or vanilla) variable to the power of `value` |
| `abs_variable64` | Replaces a 64-bit (or vanilla) variable with its absolute value |
| `log_variable64` | Logs the full-precision 64-bit value of a variable |

### 32-Bit / 64-Bit Interoperability
- Vanilla `add_to_variable`, `subtract_from_variable`, `multiply_variable`, `divide_variable`, `clamp_variable`, `round_variable`, `modulo_variable`, `clear_variable`, and `check_variable` transparently read 64-bit targets/operands (including mixed 32-bit vs 64-bit comparisons and shorthand syntax) and automatically promote overflowing 32-bit results to persistent 64-bit storage.
- Vanilla `set_variable = { var = dst value = src }` preserves full fractional precision when copying from a 64-bit variable inside the 32-bit range, and promotes `dst` to persistent 64-bit when `src` (variable or literal) exceeds 32-bit bounds. Setting `dst` back to a plain 32-bit value restores vanilla representation.
- All `*_variable64` effects read vanilla 32-bit and temporary variables cleanly without precision loss.
- **Temporary variables (`temp_variable`)**: All temporary variable effects and trigger-side operations (`set_temp_variable`, `add_to_temp_variable`, `subtract_from_temp_variable`, `multiply_temp_variable`, `divide_temp_variable`, `clamp_temp_variable`, `round_temp_variable`, `modulo_temp_variable`), `check_variable`, `has_variable`, `[?temp_var]` localization/logging, built-in `sqrt_variable64`/`pow_variable64`/`abs_variable64`, and `array64` operands transparently support full 64-bit values, auto-promote overflowing 32-bit temp results, preserve temp-shadows-persistent scoping (including explicit `ROOT.x` access), and are automatically cleaned up when the script block exits.

### Example

```pdx
set_variable64 = { var = my_gdp value = 12345678901.125 }
add_to_variable64 = { var = my_gdp value = 500000000 }
clamp_variable64 = { var = my_gdp value = 0 }
log_variable64 = { var = my_gdp value = 0 }
```

### Trigger Comparison

Use `plugin_check_variable64` to compare 64-bit variables in triggers:

```pdx
if = {
    limit = {
        plugin_check_variable64 = { var = my_gdp value = 1000000000 compare = greater_than_or_equals }
    }
    # ...
}
```

---

## 2. Persistent 64-Bit Arrays (`Array64`)

`Array64` provides **10 explicit effects** and **1 trigger** with journaled persistence. `Array64` arrays are isolated from vanilla arrays and scalar variables of the same name.

### Naming & Limits
- **Name**: `1..20` ASCII characters; must start with lowercase `a-z`, followed only by `a-z`, `0-9`, or `_`.
- **Element addressing**: 0-based index via `<name>^<index>` (e.g., `example^0`).
- **Length query**: `<name>^num` (used inside `check_array64`).
- **Maximum length**: `4096` elements per array.

### Effects & Trigger

| Name | Kind | Description |
|---|---|---|
| `create_array64` | Effect | Creates a new `Array64` with non-negative integer length `value` (elements initialized to `0`); fails if the array already exists |
| `append_array64` | Effect | Appends `value` to the end of the array |
| `insert_array64` | Effect | Inserts `value` at `<name>^<index>` |
| `erase_array64` | Effect | Erases the element at `<name>^<index>` |
| `clear_array64` | Effect | Deletes the entire `Array64` (may be recreated afterward) |
| `resize_array64` | Effect | Resizes the array to non-negative integer length `value` (new elements initialized to `0`) |
| `set_array_element64` | Effect | Writes element `<name>^<index>` in 64-bit precision mode |
| `set_array_element_native` | Effect | Writes element `<name>^<index>` in native precision mode |
| `recover_array64` | Effect | Explicitly recovers an `Array64` from its paired journal sidecar if needed |
| `log_array64` | Effect | Logs element `<name>^<index>` (or array diagnostics) |
| `sort_array64` | Effect | Sorts an `Array64` in place (`value >= 0` ascending, `value < 0` descending) |
| `sum_array64` | Effect | Sums all elements of an `Array64` and stores the 64-bit total into `<name>_sum` |
| `check_array64` | Trigger | Compares `<name>^<index>` or `<name>^num` against `value`; returns `false` on missing/invalid arrays |
| `check_array64_sum` | Trigger | Compares the sum of all elements in an `Array64` against `value` (`compare = ...`) |
| `check_array64_max` | Trigger | Compares the maximum element in an `Array64` against `value` (`compare = ...`) |

### Example

```pdx
create_array64 = { var = ledger value = 0 }
append_array64 = { var = ledger value = 12345678901.125 }
set_array_element_native = { var = ledger^0 value = 2.5 }
set_array_element64 = { var = ledger^0 value = 12345678901.125 }
if = {
    limit = { check_array64 = { var = ledger^num value = 1 } }
    log_array64 = { var = ledger^0 value = 0 }
}
```

### Status Reporting & Save Backup Rules
- **Status slot**: When the target scope resolves, each `Array64` effect writes its status code to `__v64sys_status` (or `global.__v64sys_status` for global scope). `0` indicates success; any non-zero value indicates failure.
- **Journal sidecar**: Persistence sidecars are stored at `<HOI4_ROOT>\reports\array64_journal\<container_id>\<name>.a64j`. When backing up a save that uses `Array64`, back up the save file and the `reports\array64_journal\` directory together while paused.

---

## 3. Camera Height Effects

All camera effects work in any scope (`Effect_ScopeAny`) and clamp values to safe bounds (lower limit >= `35`, upper limit <= initial game camera ceiling).

| Effect | Parameter | Description |
|---|---|---|
| `set_camera_height` | `float` | Sets the target map camera height |
| `add_camera_height` | `float` | Adds a positive or negative delta to the current camera height |
| `set_camera_height_lowerlimit` | `int` | Smoothly updates the minimum zoom-in camera height limit |
| `set_camera_height_upperlimit` | `int` | Smoothly updates the maximum zoom-out camera height limit |

```pdx
set_camera_height = 600
add_camera_height = -150
set_camera_height_lowerlimit = 50
set_camera_height_upperlimit = 2400
```

---

## 4. Game Date Effects

All date effects work in any scope and automatically refresh the in-game date display.

| Effect | Parameter | Description |
|---|---|---|
| `set_game_date` | `YYYY.M.D` or `YYYY.M.D.H` | Sets the absolute in-game calendar date |
| `add_time_for_years` | `int` | Advances or rewinds the date by N years |
| `add_time_for_months` | `int` | Advances or rewinds the date by N months |
| `add_time_for_days` | `int` | Advances or rewinds the date by N days |
| `add_time_for_hours` | `int` | Advances or rewinds the date by N hours |

```pdx
set_game_date = 1939.9.1.12
add_time_for_days = 7
```

---

## 5. Additional Built-In Triggers

| Trigger | Kind | Description |
|---|---|---|
| `plugin_trigger_true` | Boolean | Always evaluates to `true` (respects `= no` inversion) |
| `plugin_trigger_false` | Boolean | Always evaluates to `false` (respects `= no` inversion) |
| `plugin_trigger_scope` | Boolean | Returns `true` when evaluated inside a valid scope |
| `plugin_value_half` | Value | Fixed-point value comparison trigger returning `0.5` |
| `plugin_check_variable64` | Variable | Scoped 64-bit variable comparison trigger |
| `hoi4_plugin_host_ready` | Boolean | Always evaluates to `true` when the `hoi4-plugin` host platform is active |
| `game_is_paused` | Boolean | Evaluates to `true` when the game simulation is currently paused |
| `country_military_factories` | Value | Compares the current player country's total military factories |
| `country_political_power` | Value | Compares the current player country's current political power |
| `check_define` | Variable | Compares a live game define (`var = Group__Key[^idx]`) against a literal or variable |

---

## 6. Live Runtime Defines (`set_define`, `add_to_define`, `reset_define`, `check_define`)

All 4,490 game defines from `common/defines/*.lua` are automatically indexed at startup (covering fixed-point, integer, float, boolean, string, and numeric vector/color elements). Modifications take effect immediately for live simulation defines, **persist automatically inside `.hoi4` save files** (manual saves and autosaves), and automatically restore on save reload or reset back to defaults on starting a new game.

| Script Element | Syntax | Description |
|---|---|---|
| `set_define` | `{ var = Group__Key[^idx] value = expr }` | Sets a define live (supports literals, 32/64-bit variables, and temp variables) |
| `add_to_define` | `{ var = Group__Key[^idx] value = expr }` | Adds a delta to a numeric define live |
| `reset_define` | `{ var = Group__Key[^idx] value = 0 }` | Resets one define (or `var = all` for all defines) back to startup defaults and clears from save |
| `check_define` | `{ var = Group__Key[^idx] value = expr compare = ... }` | Trigger comparing a define's live value against an expression or variable |

> **Non-hot-effective defines**: Defines that are startup-only (`COLD_STARTUP`), graphics/map/audio cached (`COLD_CACHE`), or never referenced by simulation logic (`UNUSED`) are automatically flagged on write and exported to `<HOI4_ROOT>\reports\cold_defines.txt` and `cold_defines.json`.

```pdx
set_define = { var = NMilitary__MAX_ARMY_EXPERIENCE value = 999 }
add_to_define = { var = NProduction__BASE_FACTORY_SPEED_MIL value = 1.5 }
if = {
    limit = { check_define = { var = NMilitary__MAX_ARMY_EXPERIENCE value = 900 compare = greater_than } }
    set_define = { var = NAI__NAVAL_STRIKE_FORCE_OBJECTIVE_IMPORTANCE^0 value = 9.5 }
}
```
