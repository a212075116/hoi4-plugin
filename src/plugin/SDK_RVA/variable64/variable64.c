#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "carrier.h"
#include "console_cmd.h"
#include "effect_reg.h"
#include "trigger_reg.h"
#include "inline_hook.h"
#include "variable64.h"
#include "variable64_name.h"
#include "variable64_name_field.h"
#include "variable64_math.h"

#include "../common/plugin_log.h"
#include "../../adapter/native_adapter.h"

#define NATIVE_STRING_ASSIGN_RVA NativeAdapter_Symbol(NSY_STRING_ASSIGN)

typedef void (__fastcall *Var64GetParamFn)(void* a1, void* out, void* ctx, void* a4, void* a5);
typedef void* (__fastcall *Var64FactoryFn)(void);
typedef void* (__fastcall *Var64LookupFn)(void* scopedVar, void* ctx, void* a3);

#define RVA_VARSET_FACTORY NativeAdapter_Symbol(NSY_VAR_FACTORY)
#define RVA_VAR_LOOKUP     NativeAdapter_Symbol(NSY_VAR_LOOKUP)
#define RVA_VARSET_ENTRYVT NativeAdapter_Symbol(NSY_VAR_ENTRY_VT)
#define RVA_GAME_SET_EXEC  NativeAdapter_Symbol(NSY_VAR_SET_EXEC)
#define VAR64_MARK_OFF     NativeAdapter_Field(NFL_VAR64_MARK)
#define VAR64_SSO_LIMIT    15u
#define RVA_VAR_CONTAINER NativeAdapter_RegistryRva(NS_CONTAINER)
#define VAR64_MARK_SET     0x53343656u
#define VAR64_MARK_ADD     0x53343641u
#define VAR64_MARK_LOG     0x5334364Cu
#define VAR64_MARK_MOD     0x5334364Du
#define VAR64_MARK_RND     0x53343652u
#define VAR64_MARK_CLP     0x53343643u
#define VAR64_MARK_CLH     0x53343648u
#define VAR64_NAME_OFF     NativeAdapter_Field(NFL_VAR64_NAME)
#define VAR64_SUBOBJ_OFF   NativeAdapter_Field(NFL_PARAM_FIRST)
#define VAR64_PARAM_SECOND NativeAdapter_Field(NFL_TRIGGER_RHS)
#define VAR64_PARAM_VALUE  NativeAdapter_Field(NFL_PARAM_VALUE)
#define VAR64_PARAM_TEXT   NativeAdapter_Field(NFL_PARAM_TEXT)
#define VAR64_PARAM_SELECTOR_A NativeAdapter_Field(NFL_PARAM_SELECTOR_A)
#define VAR64_PARAM_SELECTOR   NativeAdapter_Field(NFL_PARAM_SELECTOR)
#define VAR64_PARAM_SELECTOR_B NativeAdapter_Field(NFL_PARAM_SELECTOR_B)
#define VAR64_PARAM_FLAGS      NativeAdapter_Field(NFL_PARAM_FLAGS)
#define VAR64_VARIANT_TAG_OFF  (VAR64_PARAM_SECOND + 0xD0u)
#define RVA_GAMESTATE_GLOBAL   NativeAdapter_Symbol(NSY_GAMESTATE)
#define RVA_APP_GLOBAL         NativeAdapter_Symbol(NSY_APP)
#define RVA_SAVEINFO_INIT      NativeAdapter_Symbol(NSY_SAVEINFO_INIT)
#define RVA_LOAD_SAVEFILE      NativeAdapter_Symbol(NSY_LOAD_SAVEFILE)
#define RVA_STRING_APPEND      NativeAdapter_RegistryRva(NS_TEXT_APPEND)
#define VAR64_SAVEINFO_BYTES   256u
#define VAR64_SAVEINFO_NAME_AT 32u
#define VAR64_APP_LOADER_SLOT  NativeAdapter_Field(NFL_VAR64_APP_LOADER)
#define VAR64_GS_SLOT_PRIMARY  NativeAdapter_Field(NFL_VAR64_GS_PRIMARY)
#define VAR64_GS_SLOT_FALLBACK NativeAdapter_Field(NFL_VAR64_GS_FALLBACK)
#define VAR64_SAVEFILE_SUFFIX  ".hoi4"
#define VAR64_SAVEFILE_MAX     160u

static const char* const kVar64SlotNames[VAR64_SLOT_COUNT] = {
    "a", "b", "c", "d", "e", "f", "g", "h", "i"
};

static long long g_var64Slots[VAR64_SLOT_COUNT];

long long Var64_GetSlot(int slot)
{
    if (slot < 0 || slot >= VAR64_SLOT_COUNT) return 0;
    return g_var64Slots[slot];
}

void Var64_SetSlot(int slot, long long value)
{
    if (slot < 0 || slot >= VAR64_SLOT_COUNT) return;
    g_var64Slots[slot] = value;
}

void Var64_AddSlot(int slot, long long delta)
{
    if (slot < 0 || slot >= VAR64_SLOT_COUNT) return;
    g_var64Slots[slot] += delta;
}

const char* Var64_SlotName(int slot)
{
    if (slot < 0 || slot >= VAR64_SLOT_COUNT) return "?";
    return kVar64SlotNames[slot];
}

static unsigned int Var64_Fnv1a(const char* s)
{
    unsigned int h = 0x811C9DC5u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 0x01000193u;
    }
    return h;
}

static int Var64_LookupInScope(void* scope, const char* name, long long* out)
{
    unsigned char* tbl;
    unsigned char* buckets;
    unsigned char* bucket;
    unsigned char* node;
    unsigned char* namep;
    unsigned long long cap;
    unsigned long long size;
    unsigned int h;
    int mask;
    int count;
    int i;

    if (scope == NULL || name == NULL) return 0;
    tbl = (unsigned char*)scope + 16;
    if (!ConsoleCmd_IsReadable(tbl + 24, 4)) return 0;
    buckets = *(unsigned char**)(tbl + 8);
    mask = *(int*)(tbl + 20);
    if (buckets == NULL) return 0;
    if (mask <= 0 || mask > 0x100000) return 0;
    if (!ConsoleCmd_IsReadable(buckets, 48)) return 0;

    h = Var64_Fnv1a(name);
    bucket = buckets + 48 * (h & (unsigned int)mask);
    if (!ConsoleCmd_IsReadable(bucket, 48)) return 0;
    for (i = 0; i < 255; ++i) {
        node = bucket + 48 * i;
        if (!ConsoleCmd_IsReadable(node, 48)) return 0;
        count = (int)*(unsigned char*)(node + 4);
        if (count <= i) return 0;
        if (*(int*)node != (int)h) continue;
        cap = *(unsigned long long*)(node + 32);
        size = *(unsigned long long*)(node + 24);
        if (size == 0 || size > 250) continue;
        namep = (cap <= 15) ? (node + 8) : *(unsigned char**)(node + 8);
        if (namep == NULL) continue;
        if (!ConsoleCmd_IsReadable(namep, (unsigned long long)size)) continue;
        if ((unsigned long long)strlen(name) != size) continue;
        if (memcmp(namep, name, (size_t)size) != 0) continue;
        if (out != NULL) *out = *(long long*)(node + 40);
        return 1;
    }
    return 0;
}

static unsigned char* Var64_Image(void)
{
    return NativeAdapter_GroupReady(NG_VAR64) ? (unsigned char*)GetModuleHandleA(NULL) : NULL;
}

#define VAR64_MARK_GAP     7u

static Var64FactoryFn g_var64OrigFactory = NULL;

static void* __fastcall Var64_ClearedFactory(void)
{
    void* inst = g_var64OrigFactory != NULL ? g_var64OrigFactory() : NULL;

    if (inst != NULL && VAR64_MARK_OFF != 0 && ConsoleCmd_IsReadable((unsigned char*)inst + VAR64_MARK_OFF, VAR64_MARK_GAP)) {
        memset((unsigned char*)inst + VAR64_MARK_OFF, 0, VAR64_MARK_GAP);
    }
    return inst;
}

static int Var64_InstallFactoryClear(void)
{
    unsigned char* img = Var64_Image();

    if (g_var64OrigFactory != NULL) return 1;
    if (img == NULL || !ConsoleCmd_IsReadable(img + RVA_VARSET_FACTORY, 16)) return 0;
    if (!InlineHook_InstallInto(img + RVA_VARSET_FACTORY, (void*)Var64_ClearedFactory, (void**)&g_var64OrigFactory)) {
        g_var64OrigFactory = NULL;
        return 0;
    }
    return 1;
}

static void* __fastcall Var64_PureGameFactory(void)
{
    unsigned char* img = Var64_Image();
    if (img == NULL) return NULL;
    if (!ConsoleCmd_IsReadable(img + RVA_VARSET_FACTORY, 16)) return NULL;
    return ((Var64FactoryFn)(img + RVA_VARSET_FACTORY))();
}

typedef long long (__fastcall *Var64GameSetExecFn)(void* self, void* ctx);

static Var64GameSetExecFn g_var64OrigGameSetExec = NULL;
static int g_var64GameSyntaxHookReady = 0;

static void* __fastcall Var64_MarkedFactory(unsigned int mark)
{
    void* inst = Var64_PureGameFactory();

    if (inst != NULL && ConsoleCmd_IsReadable((unsigned char*)inst + VAR64_MARK_OFF, 7)) {
        *(unsigned int*)((unsigned char*)inst + VAR64_MARK_OFF) = mark;
    }
    return inst;
}

static void* __fastcall Var64_SetVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_SET);
}

static void* __fastcall Var64_AddToVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_ADD);
}

static void* __fastcall Var64_LogVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_LOG);
}

static void* __fastcall Var64_ModuloVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_MOD);
}

static void* __fastcall Var64_RoundVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_RND);
}

static void* __fastcall Var64_ClampVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_CLP);
}

static void* __fastcall Var64_ClampHighVariable64Factory(void)
{
    return Var64_MarkedFactory(VAR64_MARK_CLH);
}

static int Var64_ReadStoredOperandAt(void* self, void* ctx, unsigned int offset, long long* out);

static int Var64_ResolveGameVariableEx(void* self, void* ctx, long long* outValue,
                                       unsigned char** outAddr, char* nameBuf,
                                       unsigned int nameBufSize, int keepFraction)
{
    unsigned char* img = Var64_Image();
    unsigned char* p = (unsigned char*)self;

    if (img == NULL || p == NULL || nameBuf == NULL || nameBufSize < 40) return 0;
    if (!ConsoleCmd_IsReadable(p + VAR64_SUBOBJ_OFF + VAR64_PARAM_SELECTOR_A, 8)
        || !ConsoleCmd_IsReadable(p + VAR64_SUBOBJ_OFF + VAR64_PARAM_SELECTOR, 8)) return 0;
    if (*(void**)(p + VAR64_SUBOBJ_OFF + VAR64_PARAM_SELECTOR_A) != NULL || *(void**)(p + VAR64_SUBOBJ_OFF + VAR64_PARAM_SELECTOR) != NULL) {
        Plugin_Log("[var64] indexed/compound target unsupported; no split write");
        return 0;
    }
    if (!ConsoleCmd_IsReadable(p + VAR64_NAME_OFF, 32)) return 0;

    if (!Var64_CopyTargetName(p + VAR64_NAME_OFF, nameBuf, nameBufSize, VAR64_NAME_BYTES_ONLY)) return 0;

    if (outValue != NULL) {
        *outValue = 0;
        if (!Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, outValue)) {
            if (NativeAdapter_RegistryReady() && ConsoleCmd_IsReadable(img + NativeAdapter_RegistryRva(NS_PARAM_GET), 16)) {
                ((Var64GetParamFn)(img + NativeAdapter_RegistryRva(NS_PARAM_GET)))((void*)(p + VAR64_PARAM_SECOND), outValue, ctx, 0,
                                                               (void*)(long long)keepFraction);
            }
        }
    }
    if (outAddr != NULL) {
        *outAddr = NULL;
        if (!ConsoleCmd_IsReadable(img + RVA_VAR_LOOKUP, 16)) return 0;
        *outAddr = (unsigned char*)((Var64LookupFn)(img + RVA_VAR_LOOKUP))
                       ((void*)(p + VAR64_SUBOBJ_OFF), ctx, NULL);
        if (*outAddr == NULL || !ConsoleCmd_IsReadable(*outAddr, 8)) return 0;
    }
    return 1;
}

#define VAR64_KNOWN_NAME_LIMIT 128
#define VAR64_KNOWN_NAME_BYTES (VAR64_MAIN_NAME_LIMIT + 1u)

static char g_var64KnownNames[VAR64_KNOWN_NAME_LIMIT][VAR64_KNOWN_NAME_BYTES];
static int g_var64KnownNameCount = 0;

static void Var64_RememberSixtyFourBitNameSrc(const char* name, int src)
{
    size_t n;
    int i;

    if (name == NULL) return;
    n = strlen(name);
    if (n == 0 || n >= VAR64_KNOWN_NAME_BYTES) return;
    for (i = 0; i < g_var64KnownNameCount; ++i) {
        if (strcmp(g_var64KnownNames[i], name) == 0) return;
    }
    if (g_var64KnownNameCount >= VAR64_KNOWN_NAME_LIMIT) return;
    memcpy(g_var64KnownNames[g_var64KnownNameCount], name, n + 1);
    ++g_var64KnownNameCount;
    Plugin_Log("[v64lang] registered [%s] src=%d (total=%d)", name, src, g_var64KnownNameCount);
}

static void Var64_ForgetSixtyFourBitName(const char* name)
{
    int i;

    if (name == NULL) return;
    for (i = 0; i < g_var64KnownNameCount; ++i) {
        if (strcmp(g_var64KnownNames[i], name) == 0) {
            --g_var64KnownNameCount;
            if (i < g_var64KnownNameCount) {
                memcpy(g_var64KnownNames[i], g_var64KnownNames[g_var64KnownNameCount],
                       VAR64_KNOWN_NAME_BYTES);
            }
            Plugin_Log("[v64lang] unregistered 64-bit name [%s]", name);
            return;
        }
    }
}

static char* g_var64HeapName = NULL;

static unsigned char* Var64_ResolveAddressByNameAt(void* self, void* ctx, unsigned int paramOff, const char* name)
{
    unsigned char* img = Var64_Image();
    unsigned char* p = (unsigned char*)self;
    unsigned char* nm;
    unsigned char* addr;
    unsigned char saved[32];
    size_t n;

    if (img == NULL || p == NULL || name == NULL || VAR64_PARAM_TEXT == 0) return NULL;
    n = strlen(name);
    if (n == 0 || n > VAR64_NAME_LIMIT) return NULL;
    nm = p + paramOff + VAR64_PARAM_TEXT;
    if (!ConsoleCmd_IsReadable(nm, 32)) return NULL;
    memcpy(saved, nm, sizeof(saved));
    if (n <= VAR64_SSO_LIMIT) {
        memcpy(nm, name, n + 1);
        *(unsigned long long*)(nm + 24) = (unsigned long long)VAR64_SSO_LIMIT;
    } else {
        if (g_var64HeapName == NULL) {
            g_var64HeapName = (char*)HeapAlloc(GetProcessHeap(), 0, 128);
            if (g_var64HeapName == NULL) return NULL;
        }
        memcpy(g_var64HeapName, name, n + 1);
        *(char**)(nm) = g_var64HeapName;
        *(unsigned long long*)(nm + 24) = (unsigned long long)127;
    }
    *(unsigned long long*)(nm + 16) = (unsigned long long)n;
    addr = NULL;
    if (ConsoleCmd_IsReadable(img + RVA_VAR_LOOKUP, 16)) {
        addr = (unsigned char*)((Var64LookupFn)(img + RVA_VAR_LOOKUP))
                   ((void*)(p + paramOff), ctx, NULL);
    }
    memcpy(nm, saved, sizeof(saved));
    if (addr == NULL || !ConsoleCmd_IsReadable(addr, 8)) return NULL;
    return addr;
}

static unsigned char* Var64_ResolveAddressByName(void* self, void* ctx, const char* name)
{
    return Var64_ResolveAddressByNameAt(self, ctx, VAR64_SUBOBJ_OFF, name);
}

#define RVA_VARCLAMP_EXEC    NativeAdapter_Symbol(NSY_VAR_CLAMP_EXEC)
#define RVA_VAR_CLEAR_EXEC   NativeAdapter_Symbol(NSY_VAR_CLEAR_EXEC)
#define RVA_VAR_ADD_EXEC     NativeAdapter_Symbol(NSY_VAR_ADD_EXEC)
#define RVA_VAR_SUB_EXEC     NativeAdapter_Symbol(NSY_VAR_SUB_EXEC)
#define RVA_VAR_MUL_EXEC     NativeAdapter_Symbol(NSY_VAR_MUL_EXEC)
#define RVA_VAR_DIV_EXEC     NativeAdapter_Symbol(NSY_VAR_DIV_EXEC)
#define RVA_VAR_ROUND_EXEC       NativeAdapter_Symbol(NSY_VAR_ROUND_EXEC)
#define RVA_VAR_MODULO_EXEC      NativeAdapter_Symbol(NSY_VAR_MODULO_EXEC)
#define RVA_VAR_CHECK_EVAL       NativeAdapter_Symbol(NSY_VAR_CHECK_EVAL)
#define RVA_VAR_TEMP_SET_EXEC    NativeAdapter_Symbol(NSY_VAR_TEMP_SET_EXEC)
#define RVA_VAR_TEMP_ADD_EXEC    NativeAdapter_Symbol(NSY_VAR_TEMP_ADD_EXEC)
#define RVA_VAR_TEMP_SUB_EXEC    NativeAdapter_Symbol(NSY_VAR_TEMP_SUB_EXEC)
#define RVA_VAR_TEMP_MUL_EXEC    NativeAdapter_Symbol(NSY_VAR_TEMP_MUL_EXEC)
#define RVA_VAR_TEMP_DIV_EXEC    NativeAdapter_Symbol(NSY_VAR_TEMP_DIV_EXEC)
#define RVA_VAR_TEMP_CLAMP_EXEC  NativeAdapter_Symbol(NSY_VAR_TEMP_CLAMP_EXEC)
#define RVA_VAR_TEMP_ROUND_EXEC  NativeAdapter_Symbol(NSY_VAR_TEMP_ROUND_EXEC)
#define RVA_VAR_TEMP_MODULO_EXEC NativeAdapter_Symbol(NSY_VAR_TEMP_MODULO_EXEC)
#define RVA_VAR_TEMP_SET_EVAL    NativeAdapter_Symbol(NSY_VAR_TEMP_SET_EVAL)
#define RVA_VAR_TEMP_ADD_EVAL    NativeAdapter_Symbol(NSY_VAR_TEMP_ADD_EVAL)
#define RVA_VAR_TEMP_SUB_EVAL    NativeAdapter_Symbol(NSY_VAR_TEMP_SUB_EVAL)
#define RVA_VAR_TEMP_MUL_EVAL    NativeAdapter_Symbol(NSY_VAR_TEMP_MUL_EVAL)
#define RVA_VAR_TEMP_DIV_EVAL    NativeAdapter_Symbol(NSY_VAR_TEMP_DIV_EVAL)
#define RVA_VAR_TEMP_CLAMP_EVAL  NativeAdapter_Symbol(NSY_VAR_TEMP_CLAMP_EVAL)
#define RVA_VAR_TEMP_ROUND_EVAL  NativeAdapter_Symbol(NSY_VAR_TEMP_ROUND_EVAL)
#define RVA_VAR_TEMP_MODULO_EVAL NativeAdapter_Symbol(NSY_VAR_TEMP_MODULO_EVAL)
#define VAR64_MOD_TARGET_OFF     (VAR64_SUBOBJ_OFF + 0x20u)
#define VAR64_MOD_VALUE_OFF      (VAR64_SUBOBJ_OFF + 0xF0u)

static int Var64_IsStored64(void* self, void* ctx, const char* name);
static void Var64_ResetDebtForSet(void* self, void* ctx, const char* name);
static void Var64_ResetDebtInContainer(void* container, const char* name);
static int Var64_ReadParamValue(void* self, void* ctx, unsigned int valueOff, unsigned int flagOff, long long* out);
static long long Var64_ReadTrueRaw(void* self, void* ctx, const char* name, unsigned char* addr);
#include "variable64_text_format.h"

static int Var64_ResolveGameVariable(void* self, void* ctx, long long* outValue,
                                     unsigned char** outAddr, char* nameBuf,
                                     unsigned int nameBufSize)
{
    return Var64_ResolveGameVariableEx(self, ctx, outValue, outAddr, nameBuf, nameBufSize, 1);
}

static void Var64_StoreSplit64At(void* self, void* ctx, unsigned int paramOff, const char* name,
                                 unsigned char* lowAddr, long long rawValue)
{
    long long vInt = rawValue / VAR64_FRAC_SCALE;
    long long vFrac = rawValue % VAR64_FRAC_SCALE;
    unsigned long long u = (unsigned long long)vInt;
    int lo = (int)(unsigned int)(u & 0xFFFFFFFFu);
    int hi = (int)(unsigned int)((u >> 32) & 0xFFFFFFFFu);
    char hiName[48];
    char fracName[48];
    char shown[48];

    if (lowAddr != NULL) *(long long*)lowAddr = (long long)lo * VAR64_SLOT_SCALE;

    if (!Var64_MakeHighPartName(name, hiName, sizeof(hiName))) {
        Plugin_Log("[var64] name too long for high part: [%s]", name);
        return;
    }
    {
        unsigned char* hiAddr = Var64_ResolveAddressByNameAt(self, ctx, paramOff, hiName);
        if (hiAddr != NULL) {
            *(long long*)hiAddr = (long long)hi * VAR64_SLOT_SCALE;
        } else {
            Plugin_Log("[var64] cannot store high part [%s]", hiName);
        }
    }
    if (!Var64_MakeFracPartName(name, fracName, sizeof(fracName))) {
        Plugin_Log("[var64] name too long for frac part: [%s]", name);
        return;
    }
    {
        unsigned char* fracAddr = Var64_ResolveAddressByNameAt(self, ctx, paramOff, fracName);
        if (fracAddr != NULL) {
            *(long long*)fracAddr = (vFrac + VAR64_FRAC_BIAS) * VAR64_SLOT_SCALE;
        } else {
            Plugin_Log("[var64] cannot store frac part [%s]", fracName);
        }
    }
    Var64_FormatPartsToText(vInt, vFrac, shown, sizeof(shown));
    Plugin_Log("[var64] split %s: raw=%lld (%s) int=%lld frac=%lld lo=%d hi=%d",
               name, rawValue, shown, vInt, vFrac, lo, hi);
}

static void Var64_StoreSplit64(void* self, void* ctx, const char* name,
                               unsigned char* lowAddr, long long rawValue)
{
    Var64_StoreSplit64At(self, ctx, VAR64_SUBOBJ_OFF, name, lowAddr, rawValue);
}

static long long Var64_LoadSplit64(void* self, void* ctx, const char* name,
                                   unsigned char* lowAddr, unsigned int* outLo,
                                   unsigned int* outHi)
{
    long long lo = 0;
    long long hi = 0;
    long long frac = 0;
    char hiName[48];
    char fracName[48];

    if (lowAddr != NULL) lo = *(long long*)lowAddr / VAR64_SLOT_SCALE;
    if (Var64_MakeHighPartName(name, hiName, sizeof(hiName))) {
        unsigned char* hiAddr = Var64_ResolveAddressByName(self, ctx, hiName);
        if (hiAddr != NULL) hi = *(long long*)hiAddr / VAR64_SLOT_SCALE;
    }
    if (Var64_MakeFracPartName(name, fracName, sizeof(fracName))) {
        unsigned char* fracAddr = Var64_ResolveAddressByName(self, ctx, fracName);
        if (fracAddr != NULL) frac = *(long long*)fracAddr / VAR64_SLOT_SCALE - VAR64_FRAC_BIAS;
    }
    if (outLo != NULL) *outLo = (unsigned int)(lo & 0xFFFFFFFFLL);
    if (outHi != NULL) *outHi = (unsigned int)(hi & 0xFFFFFFFFLL);
    return ((hi << 32) | (long long)(unsigned int)lo) * VAR64_FRAC_SCALE + frac;
}

static long long __fastcall Var64_DoSetVariable64(void* self, void* ctx)
{
    long long delta = 0;
    unsigned char* addr = NULL;
    char name[40];
    char shown[48];

    if (!Var64_ResolveGameVariable(self, ctx, &delta, &addr, name, sizeof(name))) {
        Plugin_Log("[var64] set_variable64 failed to resolve");
        return 0;
    }
    Var64_StoreSplit64(self, ctx, name, addr, delta);
    Var64_ResetDebtForSet(self, ctx, name);
    Var64_RememberSixtyFourBitNameSrc(name, 1);
    Var64_FormatPartsToText(delta / VAR64_FRAC_SCALE, delta % VAR64_FRAC_SCALE, shown, sizeof(shown));
    Plugin_Log("[var64] set_variable64 %s = %s", name, shown);
    return delta;
}

static long long __fastcall Var64_DoAddToVariable64(void* self, void* ctx)
{
    long long delta = 0;
    unsigned char* addr = NULL;
    char name[40];
    long long before;
    long long after;

    if (!Var64_ResolveGameVariable(self, ctx, &delta, &addr, name, sizeof(name))) {
        Plugin_Log("[var64] add_to_variable64 failed to resolve");
        return 0;
    }
    before = Var64_ReadTrueRaw(self, ctx, name, addr);
    if (!Var64_CalculateRaw(before, delta, VAR64_OP_ADD, &after)) after = before;
    Var64_StoreSplit64(self, ctx, name, addr, after);
    Var64_ResetDebtForSet(self, ctx, name);
    Var64_RememberSixtyFourBitNameSrc(name, 2);
    {
        char b[48];
        char d[48];
        char a[48];
        Var64_FormatPartsToText(before / VAR64_FRAC_SCALE, before % VAR64_FRAC_SCALE, b, sizeof(b));
        Var64_FormatPartsToText(delta / VAR64_FRAC_SCALE, delta % VAR64_FRAC_SCALE, d, sizeof(d));
        Var64_FormatPartsToText(after / VAR64_FRAC_SCALE, after % VAR64_FRAC_SCALE, a, sizeof(a));
        Plugin_Log("[var64] add_to_variable64 %s: %s + %s = %s", name, b, d, a);
    }
    return after;
}

static long long Var64_ReadTrueRaw(void* self, void* ctx, const char* name, unsigned char* addr);

static long long __fastcall Var64_DoLogVariable64(void* self, void* ctx)
{
    unsigned char* addr = NULL;
    char name[40];
    unsigned int lo = 0;
    unsigned int hi = 0;
    long long current;
    unsigned long long integer;

    if (!Var64_ResolveGameVariable(self, ctx, NULL, &addr, name, sizeof(name))) {
        Plugin_Log("[var64] log_variable64 failed to resolve");
        return 0;
    }
    current = Var64_ReadTrueRaw(self, ctx, name, addr);
    integer = (unsigned long long)(current / VAR64_FRAC_SCALE);
    lo = (unsigned int)(integer & 0xFFFFFFFFull);
    hi = (unsigned int)(integer >> 32);
    {
        char shown[48];
        Var64_FormatPartsToText(current / VAR64_FRAC_SCALE, current % VAR64_FRAC_SCALE,
                              shown, sizeof(shown));
        Plugin_Log("[var64] log_variable64 %s = %s (lo=%u hi=%u)", name, shown, lo, hi);
    }
    return current;
}

static void Var64_ClearHighPartAfterVanillaSet(void* self, void* ctx)
{
    unsigned char* p = (unsigned char*)self;
    unsigned char* src;
    unsigned long long size;
    unsigned long long cap;
    unsigned char* hiAddr;
    char name[40];
    char hiName[48];
    char fracName[48];
    unsigned long long k;

    if (p == NULL) return;
    if (!ConsoleCmd_IsReadable(p + VAR64_NAME_OFF, 32)) return;
    size = *(unsigned long long*)(p + VAR64_NAME_OFF + 16);
    cap = *(unsigned long long*)(p + VAR64_NAME_OFF + 24);
    if (size == 0 || size > VAR64_MAIN_NAME_LIMIT) return;
    src = (cap <= 15) ? (p + VAR64_NAME_OFF) : *(unsigned char**)(p + VAR64_NAME_OFF);
    if (src == NULL || !ConsoleCmd_IsReadable(src, size)) return;
    for (k = 0; k < size; ++k) name[k] = (char)src[k];
    name[size] = 0;

    if (Var64_MakeHighPartName(name, hiName, sizeof(hiName))) {
        hiAddr = Var64_ResolveAddressByName(self, ctx, hiName);
        if (hiAddr != NULL) *(long long*)hiAddr = 0;
    }
    if (Var64_MakeFracPartName(name, fracName, sizeof(fracName))) {
        unsigned char* fracAddr = Var64_ResolveAddressByName(self, ctx, fracName);
        if (fracAddr != NULL) *(long long*)fracAddr = 0;
    }
    Var64_ForgetSixtyFourBitName(name);
    Plugin_Log("[var64] vanilla set reclaimed name [%s]", name);
}

static long long __fastcall Var64_DoModuloVariable64(void* self, void* ctx)
{
    long long modulusRaw = 0;
    unsigned char* addr = NULL;
    char name[40];
    char shownA[48];
    char shownB[48];
    long long currentRaw;
    long long vInt;
    long long mInt;

    if (!Var64_ResolveGameVariable(self, ctx, &modulusRaw, &addr, name, sizeof(name))) {
        Plugin_Log("[var64] modulo_variable64 failed to resolve");
        return 0;
    }
    currentRaw = Var64_ReadTrueRaw(self, ctx, name, addr);
    vInt = currentRaw / VAR64_FRAC_SCALE;
    mInt = modulusRaw / VAR64_FRAC_SCALE;
    Var64_FormatPartsToText(vInt, 0, shownA, sizeof(shownA));
    Var64_FormatPartsToText(mInt, 0, shownB, sizeof(shownB));
    if (mInt == 0) {
        Plugin_Log("[var64] modulo_variable64 %s: modulus is zero (%s), left unchanged", name, shownA);
        return currentRaw;
    }
    vInt = vInt % mInt;
    Var64_StoreSplit64(self, ctx, name, addr, vInt * VAR64_FRAC_SCALE);
    Var64_ResetDebtForSet(self, ctx, name);
    Var64_RememberSixtyFourBitNameSrc(name, 3);
    Plugin_Log("[var64] modulo_variable64 %s: %s mod %s = %lld", name, shownA, shownB, vInt);
    return vInt * VAR64_FRAC_SCALE;
}

static long long __fastcall Var64_DoRoundVariable64(void* self, void* ctx)
{
    unsigned char* addr = NULL;
    char name[40];
    long long currentRaw;
    long long vInt;
    long long vFrac;

    if (!Var64_ResolveGameVariable(self, ctx, NULL, &addr, name, sizeof(name))) {
        Plugin_Log("[var64] round_variable64 failed to resolve");
        return 0;
    }
    currentRaw = Var64_ReadTrueRaw(self, ctx, name, addr);
    vInt = currentRaw / VAR64_FRAC_SCALE;
    vFrac = currentRaw % VAR64_FRAC_SCALE;
    if (vFrac >= 50000) ++vInt;
    else if (vFrac <= -50000) --vInt;
    Var64_StoreSplit64(self, ctx, name, addr, vInt * VAR64_FRAC_SCALE);
    Var64_ResetDebtForSet(self, ctx, name);
    Var64_RememberSixtyFourBitNameSrc(name, 4);
    Plugin_Log("[var64] round_variable64 %s = %lld", name, vInt);
    return vInt * VAR64_FRAC_SCALE;
}

static long long Var64_ApplyClamp(void* self, void* ctx, int isUpper)
{
    long long boundRaw = 0;
    unsigned char* addr = NULL;
    char name[40];
    char shown[48];
    long long currentRaw;
    long long result;

    if (!Var64_ResolveGameVariable(self, ctx, &boundRaw, &addr, name, sizeof(name))) {
        Plugin_Log("[var64] clamp failed to resolve");
        return 0;
    }
    currentRaw = Var64_ReadTrueRaw(self, ctx, name, addr);
    result = currentRaw;
    if (isUpper) {
        if (result > boundRaw) result = boundRaw;
    } else {
        if (result < boundRaw) result = boundRaw;
    }
    Var64_StoreSplit64(self, ctx, name, addr, result);
    Var64_ResetDebtForSet(self, ctx, name);
    Var64_RememberSixtyFourBitNameSrc(name, 5);
    Var64_FormatPartsToText(result / VAR64_FRAC_SCALE, result % VAR64_FRAC_SCALE, shown, sizeof(shown));
    Plugin_Log("[var64] clamp%s %s = %s", isUpper ? "-max" : "-min", name, shown);
    return result;
}

static long long __fastcall Var64_DoClampVariable64(void* self, void* ctx)
{
    return Var64_ApplyClamp(self, ctx, 0);
}

static long long __fastcall Var64_DoClampHighVariable64(void* self, void* ctx)
{
    return Var64_ApplyClamp(self, ctx, 1);
}

static Var64GameSetExecFn g_var64OrigAddExec = NULL;
static Var64GameSetExecFn g_var64OrigSubExec = NULL;
static Var64GameSetExecFn g_var64OrigMulExec = NULL;
static Var64GameSetExecFn g_var64OrigDivExec = NULL;

static int Var64_HasFracComponent(void* self, void* ctx, const char* name)
{
    char fracName[48];
    unsigned char* addr;
    long long slot;

    if (!Var64_MakeFracPartName(name, fracName, sizeof(fracName))) return 0;
    addr = Var64_ResolveAddressByName(self, ctx, fracName);
    if (addr == NULL) return 0;
    if (!ConsoleCmd_IsReadable(addr, 8)) return 0;
    slot = *(long long*)addr;
    if (slot < 100000LL * VAR64_SLOT_SCALE) return 0;
    if (slot >= 200000LL * VAR64_SLOT_SCALE) return 0;
    return 1;
}

static void Var64_NormalizeFraction(long long* outInt, long long* outFrac)
{
    while (*outFrac >= VAR64_FRAC_SCALE) {
        *outFrac -= VAR64_FRAC_SCALE;
        ++(*outInt);
    }
    while (*outFrac < 0) {
        *outFrac += VAR64_FRAC_SCALE;
        --(*outInt);
    }
}

static int Var64_ReadNameAt(void* self, unsigned int paramOff, char* nameBuf, unsigned int nameBufSize)
{
    unsigned char* p = (unsigned char*)self;

    if (p == NULL || nameBuf == NULL || nameBufSize < 40 || VAR64_PARAM_TEXT == 0) return 0;
    if (!ConsoleCmd_IsReadable(p + paramOff + VAR64_PARAM_SELECTOR_A, 8)
        || !ConsoleCmd_IsReadable(p + paramOff + VAR64_PARAM_SELECTOR, 8)
        || *(void**)(p + paramOff + VAR64_PARAM_SELECTOR_A) != NULL
        || *(void**)(p + paramOff + VAR64_PARAM_SELECTOR) != NULL) return 0;
    if (!ConsoleCmd_IsReadable(p + paramOff + VAR64_PARAM_TEXT, 32)) return 0;
    if (!Var64_CopyTargetName(p + paramOff + VAR64_PARAM_TEXT, nameBuf, nameBufSize, VAR64_NAME_WITH_TERMINATOR)) return 0;
    return 1;
}

static int Var64_ReadNameOnly(void* self, char* nameBuf, unsigned int nameBufSize)
{
    return Var64_ReadNameAt(self, VAR64_SUBOBJ_OFF, nameBuf, nameBufSize);
}

typedef void* (__fastcall *Var64ContainerFn)(void*, void*, int*, int*, void**, void**, void**, void**, void**, void**);

static void* Var64_ContainerAt(void* self, void* ctx, unsigned int offset)
{
    unsigned char* img = Var64_Image();
    int a = 0, b = 0;
    void* extra[6] = {0};
    if (img == NULL || self == NULL || ctx == NULL) return NULL;
    if (!ConsoleCmd_IsReadable(img + RVA_VAR_CONTAINER, 16)) return NULL;
    return ((Var64ContainerFn)(img + RVA_VAR_CONTAINER))((unsigned char*)self + offset, ctx,
            &a, &b, &extra[0], &extra[1], &extra[2], &extra[3], &extra[4], &extra[5]);
}

static void* Var64_Container(void* self, void* ctx)
{
    return Var64_ContainerAt(self, ctx, VAR64_SUBOBJ_OFF);
}

static int Var64_ReadStoredIn(void* container, const char* name, long long* outRaw)
{
    long long lo, hi, frac;
    char highName[48], fracName[48];
    if (!Var64_MakeHighPartName(name, highName, sizeof(highName))
        || !Var64_MakeFracPartName(name, fracName, sizeof(fracName))) return 0;
    if (container == NULL
        || !Var64_LookupInScope(container, fracName, &frac)
        || frac <= 0 || frac >= 200000LL * VAR64_SLOT_SCALE
        || frac % VAR64_SLOT_SCALE != 0
        || !Var64_LookupInScope(container, highName, &hi)
        || !Var64_LookupInScope(container, name, &lo)) return 0;
    return Var64_DecodeStoredParts(lo, hi, frac, outRaw);
}
static int Var64_IsStored64(void* self, void* ctx, const char* name)
{
    return Var64_ReadStoredIn(Var64_Container(self, ctx), name, NULL);
}

extern int as_native_put(void* c, const char* key, long long raw);
extern int as_native_erase(void* c, const char* key);

static void* Var64_TempContainer(void)
{
    unsigned char* img = Var64_Image();
    typedef void* (__fastcall *TempFn)(void);
    if (img == NULL || !NativeAdapter_RegistryReady()) return NULL;
    if (!ConsoleCmd_IsReadable(img + NativeAdapter_RegistryRva(NS_TEMPORARY), 16)) return NULL;
    return ((TempFn)(img + NativeAdapter_RegistryRva(NS_TEMPORARY)))();
}

static int Var64_IsOutOfInt32Range(long long raw)
{
    long long vInt = raw / VAR64_FRAC_SCALE;
    return vInt < VAR64_INT32_MIN || vInt > VAR64_INT32_MAX;
}

static int Var64_IsVariantParam0(void* self)
{
    unsigned char* p = (unsigned char*)self;
    if (p == NULL || !ConsoleCmd_IsReadable(p + VAR64_VARIANT_TAG_OFF, 1)) return 0;
    return *(unsigned char*)(p + VAR64_VARIANT_TAG_OFF) == 0;
}

static int Var64_WriteTempSplit64(void* temp, const char* name, long long rawValue)
{
    long long vInt;
    long long vFrac;
    unsigned long long u;
    int lo;
    int hi;
    char hiName[48];
    char fracName[48];

    if (temp == NULL || name == NULL || name[0] == 0) return 0;
    if (!NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_MakeHighPartName(name, hiName, sizeof(hiName))) return 0;
    if (!Var64_MakeFracPartName(name, fracName, sizeof(fracName))) return 0;
    if (rawValue > VAR64_TRUE_CLAMP) rawValue = VAR64_TRUE_CLAMP;
    if (rawValue < -VAR64_TRUE_CLAMP) rawValue = -VAR64_TRUE_CLAMP;

    vInt = rawValue / VAR64_FRAC_SCALE;
    vFrac = rawValue % VAR64_FRAC_SCALE;
    u = (unsigned long long)vInt;
    lo = (int)(unsigned int)(u & 0xFFFFFFFFu);
    hi = (int)(unsigned int)((u >> 32) & 0xFFFFFFFFu);

    if (!as_native_put(temp, name, (long long)lo * VAR64_SLOT_SCALE)) return 0;
    if (!as_native_put(temp, hiName, (long long)hi * VAR64_SLOT_SCALE)) return 0;
    if (!as_native_put(temp, fracName, (vFrac + VAR64_FRAC_BIAS) * VAR64_SLOT_SCALE)) return 0;
    return 1;
}

static void Var64_ClearTempSplit64(void* temp, const char* name)
{
    char hiName[48];
    char fracName[48];
    if (temp == NULL || name == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return;
    if (Var64_MakeHighPartName(name, hiName, sizeof(hiName)) && Var64_LookupInScope(temp, hiName, NULL)) {
        if (!as_native_erase(temp, hiName)) as_native_put(temp, hiName, 0);
    }
    if (Var64_MakeFracPartName(name, fracName, sizeof(fracName)) && Var64_LookupInScope(temp, fracName, NULL)) {
        if (!as_native_erase(temp, fracName)) as_native_put(temp, fracName, 0);
    }
}

int Var64_ReadStoredContainerRaw(void* container, const char* name, long long* out)
{
    if (out == NULL) return 0;
    return Var64_ReadStoredIn(container, name, out);
}

int Var64_ReadContainerAnyRaw(void* container, const char* name, long long* out)
{
    if (container == NULL || name == NULL || name[0] == 0 || out == NULL) return 0;
    if (Var64_ReadStoredIn(container, name, out)) return 1;
    if (Var64_LookupInScope(container, name, out)) return 1;
    return 0;
}

int Var64_WriteContainerRaw(void* container, const char* name, long long rawValue)
{
    long long vInt;
    long long vFrac;
    unsigned long long u;
    int lo;
    int hi;
    char hiName[48];
    char fracName[48];

    if (container == NULL || name == NULL || name[0] == 0) return 0;
    if (!NativeAdapter_GroupReady(NG_VAR64) || !NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_MakeHighPartName(name, hiName, sizeof(hiName))) return 0;
    if (!Var64_MakeFracPartName(name, fracName, sizeof(fracName))) return 0;
    if (rawValue > VAR64_TRUE_CLAMP) rawValue = VAR64_TRUE_CLAMP;
    if (rawValue < -VAR64_TRUE_CLAMP) rawValue = -VAR64_TRUE_CLAMP;

    vInt = rawValue / VAR64_FRAC_SCALE;
    vFrac = rawValue % VAR64_FRAC_SCALE;
    u = (unsigned long long)vInt;
    lo = (int)(unsigned int)(u & 0xFFFFFFFFu);
    hi = (int)(unsigned int)((u >> 32) & 0xFFFFFFFFu);

    if (!as_native_put(container, name, (long long)lo * VAR64_SLOT_SCALE)) return 0;
    if (!as_native_put(container, hiName, (long long)hi * VAR64_SLOT_SCALE)) return 0;
    if (!as_native_put(container, fracName, (vFrac + VAR64_FRAC_BIAS) * VAR64_SLOT_SCALE)) return 0;
    Var64_ResetDebtInContainer(container, name);
    Var64_RememberSixtyFourBitNameSrc(name, 7);
    return 1;
}

#include "variable64_debt.inc"

static int Var64_ReadOperandLiteralAt(void* self, unsigned int paramOff, long long* out)
{
    unsigned char* pd = (unsigned char*)self + paramOff;

    if (out == NULL) return 0;
    *out = 0;
    if (VAR64_PARAM_VALUE == 0 || !ConsoleCmd_IsReadable(pd, 10) || !ConsoleCmd_IsReadable(pd + VAR64_PARAM_VALUE, 8)) return 0;
    if (*(unsigned char*)(pd + 9) == 0) return 0;
    *out = *(long long*)(pd + VAR64_PARAM_VALUE);
    return 1;
}

static int Var64_ReadOperandLiteral(void* self, long long* out)
{
    return Var64_ReadOperandLiteralAt(self, VAR64_PARAM_SECOND, out);
}

static int Var64_ReadOperandNameAt(void* self, unsigned int paramOff,
                                   char* out, unsigned int outSize)
{
    unsigned char* pd = (unsigned char*)self + paramOff;
    unsigned long long size;
    unsigned long long cap;
    unsigned char* src;

    if (out == NULL || outSize < 8) return 0;
    out[0] = 0;
    if (VAR64_PARAM_TEXT == 0 || !ConsoleCmd_IsReadable(pd, 16) || !ConsoleCmd_IsReadable(pd + VAR64_PARAM_TEXT, 32)
        || !ConsoleCmd_IsReadable(pd + VAR64_PARAM_SELECTOR_A, 8) || !ConsoleCmd_IsReadable(pd + VAR64_PARAM_SELECTOR, 8)
        || *(void**)(pd + VAR64_PARAM_SELECTOR_A) != NULL || *(void**)(pd + VAR64_PARAM_SELECTOR) != NULL) return 0;
    if (VAR64_PARAM_SELECTOR_B != 0
        && (!ConsoleCmd_IsReadable(pd + VAR64_PARAM_SELECTOR_B, 8)
            || *(void**)(pd + VAR64_PARAM_SELECTOR_B) != NULL)) return 0;
    if (!pd[8] || pd[9] || pd[10] || pd[11]) return 0;
    size = *(unsigned long long*)(pd + VAR64_PARAM_TEXT + 16);
    cap = *(unsigned long long*)(pd + VAR64_PARAM_TEXT + 24);
    if (size == 0 || size >= outSize) return 0;
    src = (cap <= 15) ? (pd + VAR64_PARAM_TEXT) : *(unsigned char**)(pd + VAR64_PARAM_TEXT);
    if (src == NULL || !ConsoleCmd_IsReadable(src, size + 1)) return 0;
    memcpy(out, src, (size_t)size);
    out[size] = 0;
    return 1;
}

static int Var64_ReadOperandName(void* self, char* out, unsigned int outSize)
{
    return Var64_ReadOperandNameAt(self, VAR64_PARAM_SECOND, out, outSize);
}

static int Var64_ReadStoredOperandAt(void* self, void* ctx, unsigned int offset, long long* out)
{
    unsigned char* pd;
    char name[40];
    unsigned int flagsOff = VAR64_PARAM_FLAGS;
    int explicitTemp;
    int hasScopePrefix;
    void* temp;

    if (self == NULL || ctx == NULL) return 0;
    pd = (unsigned char*)self + offset;
    if (!ConsoleCmd_IsReadable(pd, 208)) return 0;
    if (!Var64_ReadOperandNameAt(self, offset, name, sizeof(name))) return 0;
    explicitTemp = pd[14] != 0;
    hasScopePrefix = (flagsOff != 0 && *(int*)(pd + flagsOff) != 0);
    if (explicitTemp || !hasScopePrefix) {
        temp = Var64_TempContainer();
        if (temp != NULL) {
            if (Var64_ReadStoredIn(temp, name, out)) return 1;
            if (explicitTemp || Var64_LookupInScope(temp, name, NULL)) return 0;
        } else if (explicitTemp) {
            return 0;
        }
    }
    return Var64_ReadStoredIn(Var64_ContainerAt(self, ctx, offset), name, out);
}

static long long Var64_ReadTrueRaw(void* self, void* ctx, const char* name, unsigned char* addr)
{
    Var64DebtRecord* d;
    long long slot;

    if (addr == NULL) return 0;
    if (self != NULL && ctx != NULL && Var64_IsStored64(self, ctx, name)) {
        return Var64_LoadSplit64(self, ctx, name, addr, NULL, NULL);
    }
    slot = *(long long*)addr;
    d = Var64_FindDebt(self, ctx, name);
    if (d == NULL) return slot;
    return slot + d->debtInt * VAR64_FRAC_SCALE + d->debtFrac;
}

static void Var64_WriteTrueRaw(void* self, void* ctx, const char* name,
                              unsigned char* addr, long long trueRaw)
{
    long long vInt;
    Var64DebtRecord* d;

    if (addr == NULL) return;
    if (trueRaw > VAR64_TRUE_CLAMP) trueRaw = VAR64_TRUE_CLAMP;
    if (trueRaw < -VAR64_TRUE_CLAMP) trueRaw = -VAR64_TRUE_CLAMP;

    if (Var64_IsStored64(self, ctx, name)) {
        if (self != NULL && ctx != NULL) {
            Var64_StoreSplit64(self, ctx, name, addr, trueRaw);
            Var64_ResetDebtForSet(self, ctx, name);
        } else {
            *(long long*)addr = trueRaw;
        }
        return;
    }

    vInt = trueRaw / VAR64_FRAC_SCALE;
    d = Var64_FindDebt(self, ctx, name);
    if (vInt >= VAR64_INT32_MIN && vInt <= VAR64_INT32_MAX) {
        if (d != NULL) {
            Var64_ClearDebt(d);
            Plugin_Log("[var64] debt %s cleared, stored in native 32-bit slot", name);
        }
        *(long long*)addr = trueRaw;
        return;
    }

    if (d != NULL) Var64_ClearDebt(d);
    if (self != NULL && ctx != NULL) {
        Var64_StoreSplit64(self, ctx, name, addr, trueRaw);
        Var64_RememberSixtyFourBitNameSrc(name, 6);
        Plugin_Log("[var64] %s auto-promoted to persistent 64-bit (int=%lld)", name, vInt);
    } else {
        *(long long*)addr = trueRaw;
    }
}

static int Var64_TryDebtArithmetic(void* self, void* ctx, int op, const char* opName)
{
    unsigned char* img = Var64_Image();
    char name[40], operandName[40], shown[48];
    unsigned char* addr;
    long long operandRaw = 0, currentRaw = 0, result = 0;
    int namedOperand;
    int storedOperand;
    int targetIs64;
    int hasDebt;

    if (img == NULL || self == NULL || ctx == NULL) return 0;
    if (!Var64_IsVariantParam0(self)) return 0;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) return 0;
    targetIs64 = Var64_IsStored64(self, ctx, name);
    hasDebt = Var64_FindDebt(self, ctx, name) != NULL;
    namedOperand = Var64_ReadOperandName(self, operandName, sizeof(operandName));
    storedOperand = namedOperand && Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &operandRaw);

    if (!targetIs64 && !hasDebt && !storedOperand) {
        void* container = Var64_Container(self, ctx);
        long long resInt;
        if (container == NULL) return 0;
        if (!Var64_LookupInScope(container, name, &currentRaw)) currentRaw = 0;
        if (!Var64_ReadOperandLiteral(self, &operandRaw)) {
            if (!Var64_ReadParamValue(self, ctx, VAR64_PARAM_SECOND, VAR64_PARAM_SECOND + 8u, &operandRaw)) return 0;
        }
        if (!Var64_CalculateRaw(currentRaw, operandRaw, op, &result)) return 0;
        resInt = result / VAR64_FRAC_SCALE;
        if (resInt >= VAR64_INT32_MIN && resInt <= VAR64_INT32_MAX && !Var64_IsOutOfInt32Range(operandRaw)) return 0;
        addr = ((Var64LookupFn)(img + RVA_VAR_LOOKUP))((unsigned char*)self + VAR64_SUBOBJ_OFF, ctx, NULL);
        if (addr == NULL) return 0;
        Var64_WriteTrueRaw(self, ctx, name, addr, result);
        Var64_FormatPartsToText(result / VAR64_FRAC_SCALE, result % VAR64_FRAC_SCALE, shown, sizeof(shown));
        Plugin_Log("[var64] %s %s overflow-promoted = %s", opName, name, shown);
        return 1;
    }

    if (!storedOperand && !Var64_ReadOperandLiteral(self, &operandRaw)) {
        if (!Var64_ResolveGameVariableEx(self, ctx, &operandRaw, NULL, operandName, sizeof(operandName), 0)) return 1;
    }
    addr = ((Var64LookupFn)(img + RVA_VAR_LOOKUP))((unsigned char*)self + VAR64_SUBOBJ_OFF, ctx, NULL);
    if (addr == NULL) return 1;
    currentRaw = Var64_ReadTrueRaw(self, ctx, name, addr);
    if (!Var64_CalculateRaw(currentRaw, operandRaw, op, &result)) {
        Plugin_Log("[var64] %s %s: divide by zero, left unchanged", opName, name);
        return 1;
    }
    Var64_WriteTrueRaw(self, ctx, name, addr, result);
    Var64_FormatPartsToText(result / VAR64_FRAC_SCALE, result % VAR64_FRAC_SCALE, shown, sizeof(shown));
    Plugin_Log("[var64] %s %s = %s", opName, name, shown);
    return 1;
}

static int Var64_TryArithmetic(void* self, void* ctx, int op, const char* opName)
{
    long long operandRaw = 0;
    unsigned char* addr = NULL;
    char name[40];
    char shown[48];
    long long currentRaw;
    long long vInt;
    long long vFrac;
    long long oInt;
    long long oFrac;
    long long rInt;
    long long rFrac;

    if (self == NULL || ctx == NULL) return 0;
    if (!Var64_IsVariantParam0(self)) return 0;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) return 0;
    if (!Var64_IsStored64(self, ctx, name)) return 0;
    if (!Var64_ResolveGameVariableEx(self, ctx, &operandRaw, &addr, name, sizeof(name), 0)) return 0;

    currentRaw = Var64_LoadSplit64(self, ctx, name, addr, NULL, NULL);
    vInt = currentRaw / VAR64_FRAC_SCALE;
    vFrac = currentRaw % VAR64_FRAC_SCALE;
    oInt = operandRaw / VAR64_FRAC_SCALE;
    oFrac = operandRaw % VAR64_FRAC_SCALE;
    rInt = 0;
    rFrac = 0;

    if (Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &operandRaw)) {
        oInt = operandRaw / VAR64_FRAC_SCALE;
        oFrac = operandRaw % VAR64_FRAC_SCALE;
    }
    if (op == VAR64_OP_ADD) {
        rInt = vInt + oInt;
        rFrac = vFrac + oFrac;
    } else if (op == VAR64_OP_SUB) {
        rInt = vInt - oInt;
        rFrac = vFrac - oFrac;
    } else if (op == VAR64_OP_MUL) {
        unsigned long long a = (unsigned long long)(currentRaw < 0 ? -currentRaw : currentRaw);
        unsigned long long b = (unsigned long long)(operandRaw < 0 ? -operandRaw : operandRaw);
        int neg = ((currentRaw < 0) != (operandRaw < 0)) ? 1 : 0;
        unsigned long long hi = 0;
        unsigned long long lo = _umul128(a, b, &hi);
        unsigned long long q;
        unsigned long long rem;
        if (hi != 0) {
            Plugin_Log("[var64] %s %s: multiply overflow, clamped", opName, name);
            return 0;
        }
        q = lo / (unsigned long long)VAR64_FRAC_SCALE;
        rem = q % (unsigned long long)VAR64_FRAC_SCALE;
        rInt = (long long)(q / (unsigned long long)VAR64_FRAC_SCALE);
        rFrac = (long long)rem;
        if (neg) {
            rInt = -rInt;
            rFrac = -rFrac;
        }
    } else {
        unsigned long long a = (unsigned long long)(currentRaw < 0 ? -currentRaw : currentRaw);
        unsigned long long b = (unsigned long long)(operandRaw < 0 ? -operandRaw : operandRaw);
        int neg = ((currentRaw < 0) != (operandRaw < 0)) ? 1 : 0;
        unsigned long long hi = 0;
        unsigned long long lo;
        unsigned long long q;
        unsigned long long rem;
        if (b == 0) {
            Plugin_Log("[var64] %s %s: divide by zero, left unchanged", opName, name);
            return 1;
        }
        lo = _umul128(a, (unsigned long long)VAR64_FRAC_SCALE, &hi);
        if (hi != 0) {
            Plugin_Log("[var64] %s %s: divide overflow, clamped", opName, name);
            return 0;
        }
        q = lo / b;
        rem = q % (unsigned long long)VAR64_FRAC_SCALE;
        rInt = (long long)(q / (unsigned long long)VAR64_FRAC_SCALE);
        rFrac = (long long)rem;
        if (neg) {
            rInt = -rInt;
            rFrac = -rFrac;
        }
    }

    Var64_NormalizeFraction(&rInt, &rFrac);
    Var64_StoreSplit64(self, ctx, name, addr, rInt * VAR64_FRAC_SCALE + rFrac);
    Var64_FormatPartsToText(rInt, rFrac, shown, sizeof(shown));
    Plugin_Log("[var64] %s %s -> %s", opName, name, shown);
    return 1;
}

static long long __fastcall Var64_AddDetour(void* self, void* ctx)
{
    if (Var64_TryDebtArithmetic(self, ctx, VAR64_OP_ADD, "add_to_variable")) return 0;
    if (Var64_TryArithmetic(self, ctx, VAR64_OP_ADD, "add_to_variable")) return 0;
    if (g_var64OrigAddExec != NULL) return g_var64OrigAddExec(self, ctx);
    return 0;
}

static long long __fastcall Var64_SubDetour(void* self, void* ctx)
{
    if (Var64_TryDebtArithmetic(self, ctx, VAR64_OP_SUB, "subtract_from_variable")) return 0;
    if (Var64_TryArithmetic(self, ctx, VAR64_OP_SUB, "subtract_from_variable")) return 0;
    if (g_var64OrigSubExec != NULL) return g_var64OrigSubExec(self, ctx);
    return 0;
}

static long long __fastcall Var64_MulDetour(void* self, void* ctx)
{
    if (Var64_TryDebtArithmetic(self, ctx, VAR64_OP_MUL, "multiply_variable")) return 0;
    if (Var64_TryArithmetic(self, ctx, VAR64_OP_MUL, "multiply_variable")) return 0;
    if (g_var64OrigMulExec != NULL) return g_var64OrigMulExec(self, ctx);
    return 0;
}

static long long __fastcall Var64_DivDetour(void* self, void* ctx)
{
    if (Var64_TryDebtArithmetic(self, ctx, VAR64_OP_DIV, "divide_variable")) return 0;
    if (Var64_TryArithmetic(self, ctx, VAR64_OP_DIV, "divide_variable")) return 0;
    if (g_var64OrigDivExec != NULL) return g_var64OrigDivExec(self, ctx);
    return 0;
}

static Var64GameSetExecFn g_var64OrigClampExec = NULL;
static Var64GameSetExecFn g_var64OrigClearExec = NULL;
static Var64GameSetExecFn g_var64OrigRoundExec = NULL;
static Var64GameSetExecFn g_var64OrigModuloExec = NULL;
typedef unsigned char (__fastcall *Var64CheckEvalFn)(void* self, void* ctx);
static Var64CheckEvalFn g_var64OrigCheckExec = NULL;
static Var64GameSetExecFn g_var64OrigTempSetExec = NULL;
static Var64GameSetExecFn g_var64OrigTempAddExec = NULL;
static Var64GameSetExecFn g_var64OrigTempSubExec = NULL;
static Var64GameSetExecFn g_var64OrigTempMulExec = NULL;
static Var64GameSetExecFn g_var64OrigTempDivExec = NULL;
static Var64GameSetExecFn g_var64OrigTempClampExec = NULL;
static Var64GameSetExecFn g_var64OrigTempRoundExec = NULL;
static Var64GameSetExecFn g_var64OrigTempModuloExec = NULL;
static Var64CheckEvalFn g_var64OrigTempSetEval = NULL;
static Var64CheckEvalFn g_var64OrigTempAddEval = NULL;
static Var64CheckEvalFn g_var64OrigTempSubEval = NULL;
static Var64CheckEvalFn g_var64OrigTempMulEval = NULL;
static Var64CheckEvalFn g_var64OrigTempDivEval = NULL;
static Var64CheckEvalFn g_var64OrigTempClampEval = NULL;
static Var64CheckEvalFn g_var64OrigTempRoundEval = NULL;
static Var64CheckEvalFn g_var64OrigTempModuloEval = NULL;

static long long __fastcall Var64_RoundDetour(void* self, void* ctx)
{
    unsigned char* img = Var64_Image();
    char name[40];
    unsigned char* addr;
    long long curRaw;
    long long vInt;
    long long vFrac;

    if (img == NULL || self == NULL || ctx == NULL) goto vanilla;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) goto vanilla;
    if (!Var64_IsStored64(self, ctx, name) && Var64_FindDebt(self, ctx, name) == NULL) goto vanilla;
    addr = ((Var64LookupFn)(img + RVA_VAR_LOOKUP))((unsigned char*)self + VAR64_SUBOBJ_OFF, ctx, NULL);
    if (addr == NULL || !ConsoleCmd_IsReadable(addr, 8)) goto vanilla;

    curRaw = Var64_ReadTrueRaw(self, ctx, name, addr);
    vInt = curRaw / VAR64_FRAC_SCALE;
    vFrac = curRaw % VAR64_FRAC_SCALE;
    if (vFrac >= 50000) ++vInt;
    else if (vFrac <= -50000) --vInt;
    Var64_StoreSplit64(self, ctx, name, addr, vInt * VAR64_FRAC_SCALE);
    Var64_ResetDebtForSet(self, ctx, name);
    Var64_RememberSixtyFourBitNameSrc(name, 4);
    Plugin_Log("[var64] round_variable %s = %lld", name, vInt);
    return 0;

vanilla:
    if (g_var64OrigRoundExec != NULL) return g_var64OrigRoundExec(self, ctx);
    return 0;
}

static long long __fastcall Var64_ModuloDetour(void* self, void* ctx)
{
    unsigned char* img = Var64_Image();
    char name[40];
    void* container;
    unsigned char* addr;
    long long curRaw = 0;
    long long modRaw = 0;
    long long vInt;
    long long mInt;
    long long resRaw;
    int targetIs64;
    int modIs64;
    int modBigLit;

    if (img == NULL || self == NULL || ctx == NULL) goto vanilla;
    if (!Var64_ReadNameAt(self, VAR64_MOD_TARGET_OFF, name, sizeof(name))) goto vanilla;
    container = Var64_ContainerAt(self, ctx, VAR64_MOD_TARGET_OFF);
    if (container == NULL) goto vanilla;
    targetIs64 = Var64_ReadStoredIn(container, name, &curRaw);
    modIs64 = Var64_ReadStoredOperandAt(self, ctx, VAR64_MOD_VALUE_OFF, &modRaw);
    modBigLit = !modIs64 && Var64_ReadOperandLiteralAt(self, VAR64_MOD_VALUE_OFF, &modRaw)
        && Var64_IsOutOfInt32Range(modRaw);
    if (!targetIs64 && !modIs64 && !modBigLit) goto vanilla;

    addr = ((Var64LookupFn)(img + RVA_VAR_LOOKUP))((unsigned char*)self + VAR64_MOD_TARGET_OFF, ctx, NULL);
    if (addr == NULL || !ConsoleCmd_IsReadable(addr, 8)) goto vanilla;
    if (!targetIs64) curRaw = *(long long*)addr;
    if (!modIs64 && !modBigLit) {
        if (!Var64_ReadParamValue(self, ctx, VAR64_MOD_VALUE_OFF, VAR64_MOD_VALUE_OFF + 8u, &modRaw)) goto vanilla;
    }

    vInt = curRaw / VAR64_FRAC_SCALE;
    mInt = modRaw / VAR64_FRAC_SCALE;
    if (mInt == 0) {
        Plugin_Log("[var64] modulo_variable %s: modulus is zero, left unchanged", name);
        return 0;
    }
    vInt = vInt % mInt;
    resRaw = vInt * VAR64_FRAC_SCALE;
    if (targetIs64 || vInt < VAR64_INT32_MIN || vInt > VAR64_INT32_MAX) {
        Var64_StoreSplit64At(self, ctx, VAR64_MOD_TARGET_OFF, name, addr, resRaw);
        Var64_ResetDebtInContainer(container, name);
        Var64_RememberSixtyFourBitNameSrc(name, 3);
    } else {
        *(long long*)addr = resRaw;
        Var64_ResetDebtInContainer(container, name);
    }
    Plugin_Log("[var64] modulo_variable %s = %lld", name, vInt);
    return 0;

vanilla:
    if (g_var64OrigModuloExec != NULL) return g_var64OrigModuloExec(self, ctx);
    return 0;
}

static unsigned char __fastcall Var64_CheckVarDetour(void* self, void* ctx)
{
    long long dummy = 0;
    if (self != NULL && ctx != NULL) {
        if (Var64_ReadStoredOperandAt(self, ctx, VAR64_SUBOBJ_OFF, &dummy)
            || Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &dummy)) {
            return Trigger_EvaluateVariable(self, ctx);
        }
    }
    if (g_var64OrigCheckExec != NULL) return g_var64OrigCheckExec(self, ctx);
    return 0;
}

static long long __fastcall Var64_ClearDetour(void* self, void* ctx)
{
    char name[40];
    Var64DebtRecord* debt;
    if (Var64_ReadNameOnly(self, name, sizeof(name))) {
        debt = Var64_FindDebt(self, ctx, name);
        if (Var64_IsStored64(self, ctx, name) || debt != NULL) {
            Var64_ClearHighPartAfterVanillaSet(self, ctx);
            if (debt != NULL) Var64_ClearDebt(debt);
            Plugin_Log("[var64] clear_variable %s cleared split parts and debt", name);
        }
    }
    if (g_var64OrigClearExec != NULL) return g_var64OrigClearExec(self, ctx);
    return 0;
}

static int Var64_ReadParamValue(void* self, void* ctx, unsigned int valueOff,
                               unsigned int flagOff, long long* out)
{
    unsigned char* img = Var64_Image();
    unsigned char* p = (unsigned char*)self;

    if (out == NULL || img == NULL || p == NULL) return 0;
    *out = 0;
    if (!ConsoleCmd_IsReadable(p + flagOff, 1)) return 0;
    if (*(unsigned char*)(p + flagOff) == 0) return 0;
    if (!NativeAdapter_RegistryReady() || !ConsoleCmd_IsReadable(img + NativeAdapter_RegistryRva(NS_PARAM_GET), 16)) return 0;
    ((Var64GetParamFn)(img + NativeAdapter_RegistryRva(NS_PARAM_GET)))((void*)(p + valueOff), out, ctx, 0, (void*)0);
    return 1;
}

static long long __fastcall Var64_ClampDetour(void* self, void* ctx)
{
    unsigned char* img = Var64_Image();
    char name[40];
    unsigned char* addr;
    long long curRaw;
    long long minRaw = 0;
    long long maxRaw = 0;
    int haveMin;
    int haveMax;
    int minIs64 = 0;
    int maxIs64 = 0;
    char shown[48];

    if (img == NULL || self == NULL || ctx == NULL) goto vanilla;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) goto vanilla;

    haveMin = Var64_ReadParamValue(self, ctx, VAR64_PARAM_SECOND, 304u, &minRaw);
    haveMax = Var64_ReadParamValue(self, ctx, 504u, 512u, &maxRaw);
    if (haveMin) minIs64 = Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &minRaw);
    if (haveMax) maxIs64 = Var64_ReadStoredOperandAt(self, ctx, 504u, &maxRaw);

    if (!Var64_IsStored64(self, ctx, name) && Var64_FindDebt(self, ctx, name) == NULL
        && !minIs64 && !maxIs64
        && !(haveMin && Var64_IsOutOfInt32Range(minRaw))
        && !(haveMax && Var64_IsOutOfInt32Range(maxRaw))) goto vanilla;

    addr = ((Var64LookupFn)(img + RVA_VAR_LOOKUP))((void*)((unsigned char*)self + VAR64_SUBOBJ_OFF), ctx, NULL);
    if (addr == NULL) goto vanilla;

    curRaw = Var64_ReadTrueRaw(self, ctx, name, addr);
    if (haveMax && curRaw > maxRaw) curRaw = maxRaw;
    if (haveMin && curRaw < minRaw) curRaw = minRaw;
    Var64_WriteTrueRaw(self, ctx, name, addr, curRaw);
    Var64_FormatPartsToText(curRaw / VAR64_FRAC_SCALE, curRaw % VAR64_FRAC_SCALE,
                            shown, sizeof(shown));
    Plugin_Log("[var64] clamp_variable %s = %s (min=%d max=%d)", name, shown, haveMin, haveMax);
    return 0;

vanilla:
    if (g_var64OrigClampExec != NULL) return g_var64OrigClampExec(self, ctx);
    return 0;
}

static long long __fastcall Var64_GameSyntaxDetour(void* self, void* ctx)
{
    unsigned int mark = 0;
    long long result;
    char previousName[40];
    int was64;
    int haveName;
    long long rhs64 = 0;

    if (self != NULL && ConsoleCmd_IsReadable((unsigned char*)self + VAR64_MARK_OFF, 7)) {
        mark = *(unsigned int*)((unsigned char*)self + VAR64_MARK_OFF);
    }
    if (mark == VAR64_MARK_SET) return Var64_DoSetVariable64(self, ctx);
    if (mark == VAR64_MARK_ADD) return Var64_DoAddToVariable64(self, ctx);
    if (mark == VAR64_MARK_LOG) return Var64_DoLogVariable64(self, ctx);
    if (mark == VAR64_MARK_MOD) return Var64_DoModuloVariable64(self, ctx);
    if (mark == VAR64_MARK_RND) return Var64_DoRoundVariable64(self, ctx);
    if (mark == VAR64_MARK_CLP) return Var64_DoClampVariable64(self, ctx);
    if (mark == VAR64_MARK_CLH) return Var64_DoClampHighVariable64(self, ctx);
    if (g_var64OrigGameSetExec == NULL) return 0;
    haveName = Var64_ReadNameOnly(self, previousName, sizeof(previousName));
    was64 = haveName && Var64_IsStored64(self, ctx, previousName);
    if (haveName && Var64_IsVariantParam0(self)
        && (Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &rhs64)
            || (Var64_ReadOperandLiteral(self, &rhs64) && Var64_IsOutOfInt32Range(rhs64)))) {
        unsigned char* img = Var64_Image();
        unsigned char* addr = (img != NULL && ConsoleCmd_IsReadable(img + RVA_VAR_LOOKUP, 16))
            ? ((Var64LookupFn)(img + RVA_VAR_LOOKUP))((unsigned char*)self + VAR64_SUBOBJ_OFF, ctx, NULL)
            : NULL;
        if (addr != NULL && ConsoleCmd_IsReadable(addr, 8)) {
            long long vInt = rhs64 / VAR64_FRAC_SCALE;
            if (vInt >= VAR64_INT32_MIN && vInt <= VAR64_INT32_MAX) {
                *(long long*)addr = rhs64;
                if (was64) Var64_ClearHighPartAfterVanillaSet(self, ctx);
                Var64_ResetDebtForSet(self, ctx, previousName);
                Plugin_Log("[var64] vanilla set %s copied 64-bit operand in 32-bit range", previousName);
            } else {
                Var64_StoreSplit64(self, ctx, previousName, addr, rhs64);
                Var64_ResetDebtForSet(self, ctx, previousName);
                Var64_RememberSixtyFourBitNameSrc(previousName, 1);
                Plugin_Log("[var64] vanilla set %s promoted from 64-bit operand", previousName);
            }
            return 0;
        }
    }
    result = g_var64OrigGameSetExec(self, ctx);
    if (was64) Var64_ClearHighPartAfterVanillaSet(self, ctx);
    if (haveName) Var64_ResetDebtForSet(self, ctx, previousName);
    return result;
}

static int Var64_TryTempSetPre(void* self, void* ctx, char* nameBuf, unsigned int nameBufSize, int* outWas64)
{
    void* temp;
    long long rhs64 = 0;
    int from64;
    int bigLit;

    if (outWas64 != NULL) *outWas64 = 0;
    if (nameBuf != NULL && nameBufSize > 0) nameBuf[0] = 0;
    if (self == NULL || ctx == NULL || nameBuf == NULL) return 0;
    temp = Var64_TempContainer();
    if (temp == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_ReadNameOnly(self, nameBuf, nameBufSize)) return 0;
    if (outWas64 != NULL) *outWas64 = Var64_ReadStoredIn(temp, nameBuf, NULL);
    if (!Var64_IsVariantParam0(self)) return 0;
    from64 = Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &rhs64);
    bigLit = !from64 && Var64_ReadOperandLiteral(self, &rhs64) && Var64_IsOutOfInt32Range(rhs64);
    if (!from64 && !bigLit) return 0;
    if (!Var64_IsOutOfInt32Range(rhs64)) {
        if (!as_native_put(temp, nameBuf, rhs64)) return 0;
        if (outWas64 != NULL && *outWas64) Var64_ClearTempSplit64(temp, nameBuf);
        Plugin_Log("[var64] temp set %s stored 64-bit operand in 32-bit range", nameBuf);
    } else {
        if (!Var64_WriteTempSplit64(temp, nameBuf, rhs64)) return 0;
        Plugin_Log("[var64] temp set %s promoted to 64-bit", nameBuf);
    }
    return 1;
}

static void Var64_TempSetPost(const char* name, int was64)
{
    void* temp;
    long long afterRaw = 0;
    if (name == NULL || name[0] == 0) return;
    temp = Var64_TempContainer();
    if (temp == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return;
    if (was64) Var64_ClearTempSplit64(temp, name);
    if (Var64_LookupInScope(temp, name, &afterRaw) && Var64_IsOutOfInt32Range(afterRaw)) {
        Var64_WriteTempSplit64(temp, name, afterRaw);
        Plugin_Log("[var64] temp set %s post-promoted to 64-bit", name);
    }
}

static int Var64_TryTempArithmetic(void* self, void* ctx, int op, const char* opName)
{
    void* temp;
    char name[40];
    char shown[48];
    long long currentRaw = 0;
    long long operandRaw = 0;
    long long result = 0;
    int targetIs64;
    int storedOperand;

    if (self == NULL || ctx == NULL) return 0;
    temp = Var64_TempContainer();
    if (temp == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_IsVariantParam0(self)) return 0;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) return 0;

    targetIs64 = Var64_ReadStoredIn(temp, name, &currentRaw);
    storedOperand = Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &operandRaw);
    if (!storedOperand && !Var64_ReadOperandLiteral(self, &operandRaw)) {
        if (!Var64_ReadParamValue(self, ctx, VAR64_PARAM_SECOND, VAR64_PARAM_SECOND + 8u, &operandRaw)) {
            return targetIs64 ? 1 : 0;
        }
    }

    if (!targetIs64) {
        if (!Var64_LookupInScope(temp, name, &currentRaw)) currentRaw = 0;
        if (!Var64_CalculateRaw(currentRaw, operandRaw, op, &result)) {
            return storedOperand ? 1 : 0;
        }
        if (!storedOperand && !Var64_IsOutOfInt32Range(operandRaw) && !Var64_IsOutOfInt32Range(result)) {
            return 0;
        }
        if (!Var64_IsOutOfInt32Range(result)) {
            if (!as_native_put(temp, name, result)) return 0;
        } else {
            if (!Var64_WriteTempSplit64(temp, name, result)) return 0;
        }
        Var64_FormatPartsToText(result / VAR64_FRAC_SCALE, result % VAR64_FRAC_SCALE, shown, sizeof(shown));
        Plugin_Log("[var64] %s %s = %s", opName, name, shown);
        return 1;
    }

    if (!Var64_CalculateRaw(currentRaw, operandRaw, op, &result)) {
        Plugin_Log("[var64] %s %s: divide by zero, left unchanged", opName, name);
        return 1;
    }
    Var64_WriteTempSplit64(temp, name, result);
    Var64_FormatPartsToText(result / VAR64_FRAC_SCALE, result % VAR64_FRAC_SCALE, shown, sizeof(shown));
    Plugin_Log("[var64] %s %s = %s", opName, name, shown);
    return 1;
}

static int Var64_TryTempClamp(void* self, void* ctx)
{
    void* temp;
    char name[40];
    char shown[48];
    long long curRaw = 0;
    long long minRaw = 0;
    long long maxRaw = 0;
    int haveMin;
    int haveMax;
    int minIs64 = 0;
    int maxIs64 = 0;
    int targetIs64;

    if (self == NULL || ctx == NULL) return 0;
    temp = Var64_TempContainer();
    if (temp == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) return 0;

    haveMin = Var64_ReadParamValue(self, ctx, VAR64_PARAM_SECOND, 304u, &minRaw);
    haveMax = Var64_ReadParamValue(self, ctx, 504u, 512u, &maxRaw);
    if (haveMin) minIs64 = Var64_ReadStoredOperandAt(self, ctx, VAR64_PARAM_SECOND, &minRaw);
    if (haveMax) maxIs64 = Var64_ReadStoredOperandAt(self, ctx, 504u, &maxRaw);

    targetIs64 = Var64_ReadStoredIn(temp, name, &curRaw);
    if (!targetIs64 && !minIs64 && !maxIs64
        && !(haveMin && Var64_IsOutOfInt32Range(minRaw))
        && !(haveMax && Var64_IsOutOfInt32Range(maxRaw))) return 0;

    if (!targetIs64 && !Var64_LookupInScope(temp, name, &curRaw)) curRaw = 0;
    if (haveMax && curRaw > maxRaw) curRaw = maxRaw;
    if (haveMin && curRaw < minRaw) curRaw = minRaw;
    if (targetIs64 || Var64_IsOutOfInt32Range(curRaw)) {
        if (!Var64_WriteTempSplit64(temp, name, curRaw)) return 0;
    } else {
        if (!as_native_put(temp, name, curRaw)) return 0;
    }
    Var64_FormatPartsToText(curRaw / VAR64_FRAC_SCALE, curRaw % VAR64_FRAC_SCALE, shown, sizeof(shown));
    Plugin_Log("[var64] clamp_temp_variable %s = %s (min=%d max=%d)", name, shown, haveMin, haveMax);
    return 1;
}

static int Var64_TryTempRound(void* self, void* ctx)
{
    void* temp;
    char name[40];
    long long curRaw = 0;
    long long vInt;
    long long vFrac;

    if (self == NULL || ctx == NULL) return 0;
    temp = Var64_TempContainer();
    if (temp == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_ReadNameOnly(self, name, sizeof(name))) return 0;
    if (!Var64_ReadStoredIn(temp, name, &curRaw)) return 0;

    vInt = curRaw / VAR64_FRAC_SCALE;
    vFrac = curRaw % VAR64_FRAC_SCALE;
    if (vFrac >= 50000) ++vInt;
    else if (vFrac <= -50000) --vInt;
    if (!Var64_WriteTempSplit64(temp, name, vInt * VAR64_FRAC_SCALE)) return 0;
    Plugin_Log("[var64] round_temp_variable %s = %lld", name, vInt);
    return 1;
}

static int Var64_TryTempModulo(void* self, void* ctx)
{
    void* temp;
    char name[40];
    long long curRaw = 0;
    long long modRaw = 0;
    long long vInt;
    long long mInt;
    long long resRaw;
    int targetIs64;
    int modIs64;
    int modBigLit;

    if (self == NULL || ctx == NULL) return 0;
    temp = Var64_TempContainer();
    if (temp == NULL || !NativeAdapter_GroupReady(NG_ARRAY64)) return 0;
    if (!Var64_ReadNameAt(self, VAR64_MOD_TARGET_OFF, name, sizeof(name))) return 0;

    targetIs64 = Var64_ReadStoredIn(temp, name, &curRaw);
    modIs64 = Var64_ReadStoredOperandAt(self, ctx, VAR64_MOD_VALUE_OFF, &modRaw);
    modBigLit = !modIs64 && Var64_ReadOperandLiteralAt(self, VAR64_MOD_VALUE_OFF, &modRaw)
        && Var64_IsOutOfInt32Range(modRaw);
    if (!targetIs64 && !modIs64 && !modBigLit) return 0;

    if (!targetIs64 && !Var64_LookupInScope(temp, name, &curRaw)) curRaw = 0;
    if (!modIs64 && !modBigLit) {
        if (!Var64_ReadParamValue(self, ctx, VAR64_MOD_VALUE_OFF, VAR64_MOD_VALUE_OFF + 8u, &modRaw)) return 0;
    }

    vInt = curRaw / VAR64_FRAC_SCALE;
    mInt = modRaw / VAR64_FRAC_SCALE;
    if (mInt == 0) {
        Plugin_Log("[var64] modulo_temp_variable %s: modulus is zero, left unchanged", name);
        return 1;
    }
    vInt = vInt % mInt;
    resRaw = vInt * VAR64_FRAC_SCALE;
    if (targetIs64 || Var64_IsOutOfInt32Range(resRaw)) {
        if (!Var64_WriteTempSplit64(temp, name, resRaw)) return 0;
    } else {
        if (!as_native_put(temp, name, resRaw)) return 0;
    }
    Plugin_Log("[var64] modulo_temp_variable %s = %lld", name, vInt);
    return 1;
}

static long long __fastcall Var64_TempSetEffectDetour(void* self, void* ctx)
{
    char name[40];
    int was64 = 0;
    long long res = 0;
    if (Var64_TryTempSetPre(self, ctx, name, sizeof(name), &was64)) return 0;
    if (g_var64OrigTempSetExec != NULL) res = g_var64OrigTempSetExec(self, ctx);
    Var64_TempSetPost(name, was64);
    return res;
}

static unsigned char __fastcall Var64_TempSetTriggerDetour(void* self, void* ctx)
{
    char name[40];
    int was64 = 0;
    unsigned char res = 1;
    if (Var64_TryTempSetPre(self, ctx, name, sizeof(name), &was64)) return 1;
    if (g_var64OrigTempSetEval != NULL) res = g_var64OrigTempSetEval(self, ctx);
    Var64_TempSetPost(name, was64);
    return res;
}

static long long __fastcall Var64_TempAddEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_ADD, "add_to_temp_variable")) return 0;
    return g_var64OrigTempAddExec != NULL ? g_var64OrigTempAddExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempAddTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_ADD, "add_to_temp_variable")) return 1;
    return g_var64OrigTempAddEval != NULL ? g_var64OrigTempAddEval(self, ctx) : 0;
}

static long long __fastcall Var64_TempSubEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_SUB, "subtract_from_temp_variable")) return 0;
    return g_var64OrigTempSubExec != NULL ? g_var64OrigTempSubExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempSubTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_SUB, "subtract_from_temp_variable")) return 1;
    return g_var64OrigTempSubEval != NULL ? g_var64OrigTempSubEval(self, ctx) : 0;
}

static long long __fastcall Var64_TempMulEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_MUL, "multiply_temp_variable")) return 0;
    return g_var64OrigTempMulExec != NULL ? g_var64OrigTempMulExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempMulTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_MUL, "multiply_temp_variable")) return 1;
    return g_var64OrigTempMulEval != NULL ? g_var64OrigTempMulEval(self, ctx) : 0;
}

static long long __fastcall Var64_TempDivEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_DIV, "divide_temp_variable")) return 0;
    return g_var64OrigTempDivExec != NULL ? g_var64OrigTempDivExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempDivTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempArithmetic(self, ctx, VAR64_OP_DIV, "divide_temp_variable")) return 1;
    return g_var64OrigTempDivEval != NULL ? g_var64OrigTempDivEval(self, ctx) : 0;
}

static long long __fastcall Var64_TempClampEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempClamp(self, ctx)) return 0;
    return g_var64OrigTempClampExec != NULL ? g_var64OrigTempClampExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempClampTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempClamp(self, ctx)) return 1;
    return g_var64OrigTempClampEval != NULL ? g_var64OrigTempClampEval(self, ctx) : 0;
}

static long long __fastcall Var64_TempRoundEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempRound(self, ctx)) return 0;
    return g_var64OrigTempRoundExec != NULL ? g_var64OrigTempRoundExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempRoundTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempRound(self, ctx)) return 1;
    return g_var64OrigTempRoundEval != NULL ? g_var64OrigTempRoundEval(self, ctx) : 0;
}

static long long __fastcall Var64_TempModuloEffectDetour(void* self, void* ctx)
{
    if (Var64_TryTempModulo(self, ctx)) return 0;
    return g_var64OrigTempModuloExec != NULL ? g_var64OrigTempModuloExec(self, ctx) : 0;
}

static unsigned char __fastcall Var64_TempModuloTriggerDetour(void* self, void* ctx)
{
    if (Var64_TryTempModulo(self, ctx)) return 1;
    return g_var64OrigTempModuloEval != NULL ? g_var64OrigTempModuloEval(self, ctx) : 0;
}

static void Var64_InstallGameSyntaxHook(void)
{
    unsigned char* img = Var64_Image();
    void* orig;

    if (g_var64GameSyntaxHookReady) return;
    if (img == NULL) return;
    if (!ConsoleCmd_IsReadable(img + RVA_GAME_SET_EXEC, 16)) return;
    if (!Var64_InstallFactoryClear()) {
        Plugin_Log("[var64] factory mark-gap clear install failed; gamesyntax hook not installed");
        return;
    }
    orig = (void*)g_var64OrigGameSetExec;
    if (!InlineHook_InstallInto(img + RVA_GAME_SET_EXEC, (void*)Var64_GameSyntaxDetour, (void**)&g_var64OrigGameSetExec)) {
        g_var64OrigGameSetExec = (Var64GameSetExecFn)orig;
        Plugin_Log("[var64] gamesyntax hook install failed");
        return;
    }
    g_var64GameSyntaxHookReady = 1;
    Plugin_Log("[var64] gamesyntax hook installed, orig=%p", (void*)g_var64OrigGameSetExec);
}

static void __fastcall ExecVar64GameSyntax(void* self, void* scope)
{
    Var64_GameSyntaxDetour(self, scope);
}

typedef void (__fastcall *Var64SaveInfoInitFn)(void* self);
typedef void (__fastcall *Var64LoadSaveFileFn)(void* loader, void* saveInfo, void* slot);
typedef void* (__fastcall *Var64LoaderGetterFn)(void* app);
typedef void** (__fastcall *Var64StringAppendFn)(void** dst, const void* src, size_t len);

static int Var64_WriteSaveFileName(CmdString* field, const char* fileName)
{
    unsigned char* img;
    size_t n;

    if (field == NULL || fileName == NULL) return 0;
    n = strlen(fileName);
    if (n == 0 || n > 120) return 0;
    if (n <= CMD_SSO_MAX) {
        memcpy(field->u.buf, fileName, n);
        field->u.buf[n] = 0;
        field->size = n;
        field->cap = 15;
        return 1;
    }
    img = Var64_Image();
    if (img == NULL) return 0;
    if (!ConsoleCmd_IsReadable(img + NATIVE_STRING_ASSIGN_RVA, 16)) return 0;
    ((NativeStringAssignFn)(img + NATIVE_STRING_ASSIGN_RVA))((void**)field, fileName, n);
    return 1;
}

static long long __fastcall Handler_LoadGameSaveFile(CmdResult* out, CmdArgs* args)
{
    unsigned char saveInfo[VAR64_SAVEINFO_BYTES];
    unsigned char* img;
    void* gs;
    void* app;
    void* vtable;
    void* loader;
    void* slot;
    char fileName[VAR64_SAVEFILE_MAX];
    char msg[160];
    size_t n;

    if (out == NULL) return 0;
    ConsoleCmd_InitResult(out);

    if (!ConsoleCmd_GetArg(args, 0, fileName, sizeof(fileName))) {
        ConsoleCmd_SetMessage(out, "loadgame <savefile>  e.g. loadgame zz_reload_test");
        return (long long)out;
    }

    n = strlen(fileName);
    if (n < 5 || _stricmp(fileName + n - 5, VAR64_SAVEFILE_SUFFIX) != 0) {
        if (n + 6 > sizeof(fileName)) {
            ConsoleCmd_SetMessage(out, "savefile name too long");
            return (long long)out;
        }
        memcpy(fileName + n, VAR64_SAVEFILE_SUFFIX, 6);
    }

    img = Var64_Image();
    if (img == NULL) { ConsoleCmd_SetMessage(out, "no module base"); return (long long)out; }
    if (!ConsoleCmd_IsReadable(img + RVA_GAMESTATE_GLOBAL, 8)
        || !ConsoleCmd_IsReadable(img + RVA_APP_GLOBAL, 8)
        || !ConsoleCmd_IsReadable(img + RVA_SAVEINFO_INIT, 16)
        || !ConsoleCmd_IsReadable(img + RVA_LOAD_SAVEFILE, 16)) {
        ConsoleCmd_SetMessage(out, "game addresses unreadable");
        return (long long)out;
    }

    gs  = *(void**)(img + RVA_GAMESTATE_GLOBAL);
    app = *(void**)(img + RVA_APP_GLOBAL);
    if (gs == NULL || app == NULL || !ConsoleCmd_IsReadable(app, 16)) {
        ConsoleCmd_SetMessage(out, "gamestate or application not ready");
        return (long long)out;
    }

    memset(saveInfo, 0, sizeof(saveInfo));
    ((Var64SaveInfoInitFn)(img + RVA_SAVEINFO_INIT))(saveInfo);
    if (!Var64_WriteSaveFileName((CmdString*)(saveInfo + VAR64_SAVEINFO_NAME_AT), fileName)) {
        ConsoleCmd_SetMessage(out, "cannot set savefile name");
        return (long long)out;
    }

    vtable = *(void**)app;
    loader = ((Var64LoaderGetterFn)(*(void**)((char*)vtable + VAR64_APP_LOADER_SLOT)))(app);
    if (loader == NULL) {
        ConsoleCmd_SetMessage(out, "save loader not available");
        return (long long)out;
    }

    slot = (char*)gs + VAR64_GS_SLOT_FALLBACK;
    if (*(int*)((char*)gs + VAR64_GS_SLOT_PRIMARY) > 0) slot = (char*)gs + VAR64_GS_SLOT_PRIMARY;

    Plugin_Log("[saveload] loadgame [%s] gs=%p app=%p loader=%p slot=%p",
               fileName, gs, app, loader, slot);
    ((Var64LoadSaveFileFn)(img + RVA_LOAD_SAVEFILE))(loader, saveInfo, slot);
    Plugin_Log("[saveload] loadgame returned for [%s]", fileName);

    _snprintf_s(msg, sizeof(msg), _TRUNCATE, "Loaded %s", fileName);
    ConsoleCmd_SetMessage(out, msg);
    out->ok = 1;
    return (long long)out;
}

static const CmdDef kVar64CommandDefs[] = {
    { "loadgame", "Loads a save file by name (scriptable save loading).",
      NULL, 1, { "savefile", NULL }, Handler_LoadGameSaveFile }
};

int Var64_RegisterLoadGameCommand(void)
{
    return ConsoleCmd_RegisterAll(kVar64CommandDefs,
        (int)(sizeof(kVar64CommandDefs) / sizeof(kVar64CommandDefs[0])));
}

#include "variable64_language.inc"

int Var64_LanguageBridgeReady(void)
{
    return g_var64OrigVarTextHandler != NULL;
}

int Var64_SyntaxHooksReady(void)
{
    return g_var64GameSyntaxHookReady && g_var64OrigGameSetExec != NULL
        && g_var64OrigAddExec != NULL && g_var64OrigSubExec != NULL
        && g_var64OrigMulExec != NULL && g_var64OrigDivExec != NULL
        && g_var64OrigClampExec != NULL && g_var64OrigClearExec != NULL
        && g_var64OrigRoundExec != NULL && g_var64OrigModuloExec != NULL
        && g_var64OrigCheckExec != NULL
        && g_var64OrigTempSetExec != NULL && g_var64OrigTempAddExec != NULL
        && g_var64OrigTempSubExec != NULL && g_var64OrigTempMulExec != NULL
        && g_var64OrigTempDivExec != NULL && g_var64OrigTempClampExec != NULL
        && g_var64OrigTempRoundExec != NULL && g_var64OrigTempModuloExec != NULL
        && g_var64OrigTempSetEval != NULL && g_var64OrigTempAddEval != NULL
        && g_var64OrigTempSubEval != NULL && g_var64OrigTempMulEval != NULL
        && g_var64OrigTempDivEval != NULL && g_var64OrigTempClampEval != NULL
        && g_var64OrigTempRoundEval != NULL && g_var64OrigTempModuloEval != NULL;
}

EFF_DEF(gamesetvar64, "set_variable64",
        "Sets a 64-bit script variable. Same syntax as set_variable.",
        "EFFECT_SET_VARIABLE64", &ExecVar64GameSyntax)

EFF_DEF(gameaddvar64, "add_to_variable64",
        "Adds to a 64-bit script variable. Same syntax as set_variable.",
        "EFFECT_ADD_TO_VARIABLE64", &ExecVar64GameSyntax)

EFF_DEF(gamelogvar64, "log_variable64",
        "Logs a 64-bit script variable in full precision. Same syntax as set_variable.",
        "EFFECT_LOG_VARIABLE64", &ExecVar64GameSyntax)

EFF_DEF(gamemodvar64, "modulo_variable64",
        "Sets a 64-bit script variable to the remainder of its division by the value.",
        "EFFECT_MODULO_VARIABLE64", &ExecVar64GameSyntax)

EFF_DEF(gamerndvar64, "round_variable64",
        "Rounds a 64-bit script variable to the nearest integer.",
        "EFFECT_ROUND_VARIABLE64", &ExecVar64GameSyntax)

EFF_DEF(gameclpvar64, "clamp_variable64",
        "Raises a 64-bit script variable to value if it is below it.",
        "EFFECT_CLAMP_VARIABLE64", &ExecVar64GameSyntax)

EFF_DEF(gameclhvar64, "clamp_variable64_max",
        "Lowers a 64-bit script variable to value if it is above it.",
        "EFFECT_CLAMP_VARIABLE64_MAX", &ExecVar64GameSyntax)

typedef struct {
    EffectDef* definition;
    void (*fill)(void);
    Var64FactoryFn factory;
} Var64EffectBinding;

static const Var64EffectBinding g_var64EffectBindings[] = {
    { &gamesetvar64_def, gamesetvar64_fill, Var64_SetVariable64Factory },
    { &gameaddvar64_def, gameaddvar64_fill, Var64_AddToVariable64Factory },
    { &gamelogvar64_def, gamelogvar64_fill, Var64_LogVariable64Factory },
    { &gamemodvar64_def, gamemodvar64_fill, Var64_ModuloVariable64Factory },
    { &gamerndvar64_def, gamerndvar64_fill, Var64_RoundVariable64Factory },
    { &gameclpvar64_def, gameclpvar64_fill, Var64_ClampVariable64Factory },
    { &gameclhvar64_def, gameclhvar64_fill, Var64_ClampHighVariable64Factory }
};

typedef char var64_effect_count_valid[(sizeof(g_var64EffectBindings) / sizeof(g_var64EffectBindings[0]) == VAR64_EFFECT_COUNT) ? 1 : -1];

static void Var64_InstallArithmeticHooks(void)
{
    unsigned char* img = Var64_Image();
    const struct {
        unsigned int rva;
        void* detour;
        void** original;
    } bindings[] = {
        { RVA_VAR_ADD_EXEC, (void*)Var64_AddDetour, (void**)&g_var64OrigAddExec },
        { RVA_VAR_SUB_EXEC, (void*)Var64_SubDetour, (void**)&g_var64OrigSubExec },
        { RVA_VAR_MUL_EXEC, (void*)Var64_MulDetour, (void**)&g_var64OrigMulExec },
        { RVA_VAR_DIV_EXEC, (void*)Var64_DivDetour, (void**)&g_var64OrigDivExec },
        { RVA_VARCLAMP_EXEC, (void*)Var64_ClampDetour, (void**)&g_var64OrigClampExec },
        { RVA_VAR_CLEAR_EXEC, (void*)Var64_ClearDetour, (void**)&g_var64OrigClearExec },
        { RVA_VAR_ROUND_EXEC, (void*)Var64_RoundDetour, (void**)&g_var64OrigRoundExec },
        { RVA_VAR_MODULO_EXEC, (void*)Var64_ModuloDetour, (void**)&g_var64OrigModuloExec },
        { RVA_VAR_CHECK_EVAL, (void*)Var64_CheckVarDetour, (void**)&g_var64OrigCheckExec },
        { RVA_VAR_TEMP_SET_EXEC, (void*)Var64_TempSetEffectDetour, (void**)&g_var64OrigTempSetExec },
        { RVA_VAR_TEMP_ADD_EXEC, (void*)Var64_TempAddEffectDetour, (void**)&g_var64OrigTempAddExec },
        { RVA_VAR_TEMP_SUB_EXEC, (void*)Var64_TempSubEffectDetour, (void**)&g_var64OrigTempSubExec },
        { RVA_VAR_TEMP_MUL_EXEC, (void*)Var64_TempMulEffectDetour, (void**)&g_var64OrigTempMulExec },
        { RVA_VAR_TEMP_DIV_EXEC, (void*)Var64_TempDivEffectDetour, (void**)&g_var64OrigTempDivExec },
        { RVA_VAR_TEMP_CLAMP_EXEC, (void*)Var64_TempClampEffectDetour, (void**)&g_var64OrigTempClampExec },
        { RVA_VAR_TEMP_ROUND_EXEC, (void*)Var64_TempRoundEffectDetour, (void**)&g_var64OrigTempRoundExec },
        { RVA_VAR_TEMP_MODULO_EXEC, (void*)Var64_TempModuloEffectDetour, (void**)&g_var64OrigTempModuloExec },
        { RVA_VAR_TEMP_SET_EVAL, (void*)Var64_TempSetTriggerDetour, (void**)&g_var64OrigTempSetEval },
        { RVA_VAR_TEMP_ADD_EVAL, (void*)Var64_TempAddTriggerDetour, (void**)&g_var64OrigTempAddEval },
        { RVA_VAR_TEMP_SUB_EVAL, (void*)Var64_TempSubTriggerDetour, (void**)&g_var64OrigTempSubEval },
        { RVA_VAR_TEMP_MUL_EVAL, (void*)Var64_TempMulTriggerDetour, (void**)&g_var64OrigTempMulEval },
        { RVA_VAR_TEMP_DIV_EVAL, (void*)Var64_TempDivTriggerDetour, (void**)&g_var64OrigTempDivEval },
        { RVA_VAR_TEMP_CLAMP_EVAL, (void*)Var64_TempClampTriggerDetour, (void**)&g_var64OrigTempClampEval },
        { RVA_VAR_TEMP_ROUND_EVAL, (void*)Var64_TempRoundTriggerDetour, (void**)&g_var64OrigTempRoundEval },
        { RVA_VAR_TEMP_MODULO_EVAL, (void*)Var64_TempModuloTriggerDetour, (void**)&g_var64OrigTempModuloEval }
    };
    int i;

    if (img == NULL) return;
    for (i = 0; i < (int)(sizeof(bindings) / sizeof(bindings[0])); ++i) {
        if (*bindings[i].original == NULL && ConsoleCmd_IsReadable(img + bindings[i].rva, 16)) {
            if (!InlineHook_InstallInto(img + bindings[i].rva, bindings[i].detour, bindings[i].original))
                *bindings[i].original = NULL;
        }
    }
    Plugin_Log("[var64] clear=%p round=%p modulo=%p check=%p tempEff=%p/%p tempTrg=%p/%p",
               (void*)g_var64OrigClearExec, (void*)g_var64OrigRoundExec,
               (void*)g_var64OrigModuloExec, (void*)g_var64OrigCheckExec,
               (void*)g_var64OrigTempSetExec, (void*)g_var64OrigTempModuloExec,
               (void*)g_var64OrigTempSetEval, (void*)g_var64OrigTempModuloEval);
    Plugin_Log("[var64] arith hook: add=%p sub=%p mul=%p div=%p clamp=%p",
               (void*)g_var64OrigAddExec, (void*)g_var64OrigSubExec,
               (void*)g_var64OrigMulExec, (void*)g_var64OrigDivExec,
               (void*)g_var64OrigClampExec);
}

int Var64_RegisterEffects(void)
{
    unsigned char* img;
    int n, i;
    EffectDef* definitions[VAR64_EFFECT_COUNT];

    for (i = 0; i < VAR64_EFFECT_COUNT; ++i) g_var64EffectBindings[i].fill();
    for (i = 0; i < VAR64_EFFECT_COUNT; ++i) {
        definitions[i] = g_var64EffectBindings[i].definition;
        definitions[i]->factory = g_var64EffectBindings[i].factory;
    }
    n = Effect_RegistryRegisterAll(definitions, VAR64_EFFECT_COUNT);

    img = Var64_Image();
    if (img != NULL) {
        for (i = 0; i < VAR64_EFFECT_COUNT; ++i) {
            if (definitions[i]->state == EFF_STATE_OK) {
                definitions[i]->entryVt[0] = *(void**)(img + RVA_VARSET_ENTRYVT);
            }
        }
        Plugin_Log("[var64] entryVt set=%p add=%p log=%p mod=%p rnd=%p clp=%p",
                   gamesetvar64_def.entryVt[0], gameaddvar64_def.entryVt[0],
                   gamelogvar64_def.entryVt[0], gamemodvar64_def.entryVt[0],
                   gamerndvar64_def.entryVt[0], gameclpvar64_def.entryVt[0]);
    }

    Var64_InstallGameSyntaxHook();
    Var64_InstallArithmeticHooks();

    Plugin_Log("[eff] var64 effects registered: %d/%d", n, VAR64_EFFECT_COUNT);
    return n;
}
