# Native C/C++ Extension API

This reference covers the public C interfaces provided by `src/plugin/SDK_RVA/` for adding new console commands, script effects, and script triggers to `hoi4-plugin`.

> **Language & Build Conventions**: Plugin modules under `src/plugin/SDK_RVA/` are written in C; the carrier (`src/carrier/`) and external console (`src/debug_console/`) are C++17. Own source files use ASCII encoding.

---

## 1. Console Command Registration (`console_cmd.h`)

Include `SDK_RVA/console/console_cmd.h`.

### Key Types & Functions

```c
typedef long long (__fastcall *CmdHandlerFn)(CmdResult* out, CmdArgs* args);

typedef struct {
    const char*  name;
    const char*  description;
    const char*  alias;               /* optional short alias, or NULL */
    int          argCount;            /* 0..8 */
    const char*  argNames[8];
    CmdHandlerFn handler;
} CmdDef;

int  ConsoleCmd_RegisterAll(const CmdDef* defs, int n);
void ConsoleCmd_InitResult(CmdResult* out);
void ConsoleCmd_SetMessage(CmdResult* out, const char* s);
int  ConsoleCmd_GetArg(CmdArgs* args, int i, char* dst, size_t dstn);
int  ConsoleCmd_IsReadable(const void* p, size_t n);
```

### Example

```c
static long long __fastcall Handler_Hello(CmdResult* out, CmdArgs* args)
{
    char arg[64];
    ConsoleCmd_InitResult(out);
    if (!ConsoleCmd_GetArg(args, 0, arg, sizeof(arg))) {
        ConsoleCmd_SetMessage(out, "Usage: hello <name>");
        return (long long)out;
    }
    ConsoleCmd_SetMessage(out, "Hello ok");
    out->ok = 1;
    return (long long)out;
}

static const CmdDef kMyCmds[] = {
    { "hello", "Print a greeting", "hi", 1, { "<name>" }, &Handler_Hello }
};

int MyModule_RegisterCommands(void)
{
    return ConsoleCmd_RegisterAll(kMyCmds, 1);
}
```

- Keep output messages concise; `ConsoleCmd_SetMessage` safely bounds message length.
- Always check `NativeAdapter_GroupReady(NG_CONSOLE)` (and any module-specific group) before running handlers.

---

## 2. Script Effect Registration (`effect_reg.h`)

Include `SDK_RVA/effect/effect_reg.h`.

### Key Macros & Functions

```c
typedef void (__fastcall *EffectExecFn)(void* self, void* scope);

EFF_DEF(sym, name, desc, locKey, execFn)

int   Effect_RegistryReady(void);
int   Effect_RegistryRegister(EffectDef* def);
int   Effect_RegistryRegisterAll(EffectDef** defs, int count);
int   Effect_RegistryRegisteredCount(void);
float Effect_ParamFloat(void* self, void* ctx);
void  Effect_FlushPendingTooltip(void);
unsigned int __fastcall Effect_ScopeAny(void* self);
```

### Example

```c
static void __fastcall ExecMyEffect(void* self, void* scope)
{
    float v;
    Effect_FlushPendingTooltip();
    v = Effect_ParamFloat(self, scope);
    /* apply effect using v */
}

EFF_DEF(myeff, "my_custom_effect", "Example custom effect",
        "EFFECT_MY_CUSTOM", &ExecMyEffect)

int MyModule_RegisterEffects(void)
{
    EffectDef* list[1];
    myeff_fill();
    myeff_def.supportedScopes = Effect_ScopeAny;
    list[0] = &myeff_def;
    return Effect_RegistryRegisterAll(list, 1);
}
```

- Define localization entries for `locKey` in your HOI4 mod's `localisation/` files for clean in-game tooltips.

---

## 3. Script Trigger Registration (`trigger_reg.h`)

Include `SDK_RVA/trigger/trigger_reg.h`.

### Three Trigger Templates

| Macro | Purpose | Callback Signature |
|---|---|---|
| `TRG_BOOL_DEF(sym, name, desc, locKey, fn)` | Boolean trigger (`= yes` / `= no`) | `int __fastcall fn(void* self, void* scope)` |
| `TRG_VALUE_DEF(sym, name, desc, locKey, fn)` | Numeric comparison trigger (`>`, `<`, `=`, etc.) | `long long __fastcall fn(void* self, const TriggerScopeView* scope)` (fixed-point scale `100000`) |
| `TRG_VARIABLE_DEF(sym, name, desc, locKey)` | Scoped 64-bit variable comparison (`var = ... value = ...`) | Uses built-in `Trigger_EvaluateVariable` |

### Core Helpers

```c
int Trigger_RegistryReady(void);
int Trigger_RegistryRegister(TriggerDef* def);
int Trigger_RegistryRegisterAll(TriggerDef** defs, int count);
int Trigger_ScopeView(void* context, TriggerScopeView* out);
int Trigger_CompareRaw(long long left, long long right, int token);
int Trigger_FormatRaw(long long raw, char* out, size_t capacity);
```

### Example

```c
static long long __fastcall ValueQuarter(void* self, const TriggerScopeView* scope)
{
    (void)self;
    (void)scope;
    return 25000LL; /* 0.25 in 100000 fixed-point scale */
}

TRG_VALUE_DEF(my_quarter, "plugin_value_quarter", "Fixed-point 0.25 comparison.",
              "PLUGIN_VALUE_QUARTER", ValueQuarter)
```

---

## 4. Binding Profiles & Fail-Closed Startup (`native_adapter.h`)

At startup, the plugin hashes the running `hoi4.exe` (SHA-256) and loads three version-specific profile files from `<HOI4_ROOT>\hoi4-plugin\bindings\` (falling back to `<HOI4_ROOT>\hoi4plugins\bindings\`):

| File | Role | Gate Flag |
|---|---|---|
| `<SHA256>.profile` | Camera read bindings | `runtime_read=1` |
| `<SHA256>.registry` | Script effect/trigger registry bindings | `runtime_registration=1` |
| `<SHA256>.symbols` | Per-group feature bindings (`core`, `console`, `bridge`, `gamedate`, `script`, `var64`, `array64`, `achievement`, `camera_write`, `imports`, `diag`) | `approve.<group>=1` |

- Any missing, mismatched, or unapproved (`=0`) group fails closed cleanly without crashing the game, and logs its exact status to `<HOI4_ROOT>\hoi4plugin_function_log.log`.
- New modules should gate execution on `NativeAdapter_GroupReady(NG_*)` before calling dependent APIs.
