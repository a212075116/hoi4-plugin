#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

#include "world_read.h"
#include "../adapter/native_adapter.h"
#include "../SDK_RVA/common/native_memory.h"
#include "../SDK_RVA/common/native_string.h"
#include "../SDK_RVA/gamedate/gamedate.h"

static unsigned char* WrImage(void)
{
    return (unsigned char*)GetModuleHandleA(NULL);
}

static int WrReadPtr(const void* addr, void** outPtr)
{
    if (outPtr == NULL) return 0;
    *outPtr = NULL;
    if (addr == NULL || !NativeMemory_IsReadable(addr, sizeof(void*))) return 0;
    __try {
        *outPtr = *(void* const*)addr;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *outPtr = NULL;
        return 0;
    }
}

static int WrReadBytes(const void* addr, void* dst, size_t n)
{
    if (addr == NULL || dst == NULL || n == 0 || !NativeMemory_IsReadable(addr, n)) return 0;
    __try {
        memcpy(dst, addr, n);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static int WrCheckObjectVt(const void* obj, int vtSymbol)
{
    unsigned char* img = WrImage();
    unsigned int rva = NativeAdapter_Symbol(vtSymbol);
    void* vt = NULL;
    if (img == NULL || obj == NULL || rva == 0) return 0;
    if (!WrReadPtr(obj, &vt)) return 0;
    return vt == (void*)(img + rva);
}

static int WrReadTagAt(const unsigned char* gs, uint32_t countryId, char outTag[8])
{
    void* names = NULL;
    unsigned int tagCount = 0;
    NativeString ns;
    const char* src;

    outTag[0] = 0;
    if (gs == NULL || countryId == 0) return 0;
    if (!WrReadPtr(gs + 0x358, &names) || names == NULL) return 0;
    if (!WrReadBytes(gs + 0x364, &tagCount, 4) || tagCount == 0 || tagCount > 8192u) return 0;
    if (countryId >= tagCount) return 0;
    if (!WrReadBytes((const unsigned char*)names + (size_t)countryId * sizeof(NativeString), &ns, sizeof(ns))) return 0;
    if (ns.size == 0 || ns.size > 7 || ns.cap < ns.size) return 0;
    src = NativeString_Data(&ns);
    if (!WrReadBytes(src, outTag, (size_t)ns.size)) {
        outTag[0] = 0;
        return 0;
    }
    outTag[ns.size] = 0;
    return 1;
}

static int WrReadPlayerId(const unsigned char* gs, uint32_t* outId)
{
    int first = 0, second = 0, val = 0;
    unsigned int primaryOff = NativeAdapter_Field(NFL_WORLD_GS_PRIMARY);
    unsigned int fallbackOff = NativeAdapter_Field(NFL_WORLD_GS_FALLBACK);
    if (outId != NULL) *outId = 0;
    if (gs == NULL || outId == NULL || primaryOff == 0 || fallbackOff == 0) return 0;
    if (!WrReadBytes(gs + primaryOff, &first, 4) || !WrReadBytes(gs + fallbackOff, &second, 4)) return 0;
    val = first > 0 ? first : second;
    if (val <= 0 || val > 8192) return 0;
    *outId = (uint32_t)val;
    return 1;
}

static int WrReadPaused(int* outInGame, int* outPaused)
{
    typedef unsigned char (__fastcall *PausedFn)(void*);
    unsigned char* img = WrImage();
    unsigned int appRva = NativeAdapter_Symbol(NSY_APP);
    unsigned int pauseRva = NativeAdapter_Symbol(NSY_WORLD_PAUSED);
    void* app = NULL;

    if (outInGame != NULL) *outInGame = 0;
    if (outPaused != NULL) *outPaused = 0;
    if (img == NULL || appRva == 0 || pauseRva == 0) return 0;
    if (!WrReadPtr(img + appRva, &app) || app == NULL) return 0;
    if (!WrCheckObjectVt(app, NSY_WORLD_IDLER_VT)) return 1;
    if (outInGame != NULL) *outInGame = 1;
    __try {
        unsigned char p = ((PausedFn)(img + pauseRva))(app);
        if (outPaused != NULL) *outPaused = p ? 1 : 0;
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static int WrReadFactories(const unsigned char* prod, unsigned int baseOff, int32_t* outTotal, int32_t* outAvail)
{
    long long raw = 0;
    int a = 0, b = 0, alloc = 0, other = 0;
    long long base, tot, avail;

    if (outTotal != NULL) *outTotal = 0;
    if (outAvail != NULL) *outAvail = 0;
    if (prod == NULL || baseOff == 0) return 0;
    if (!WrReadBytes(prod + baseOff, &raw, 8)) return 0;
    if (!WrReadBytes(prod + baseOff + 0x20, &other, 4)) return 0;
    if (!WrReadBytes(prod + baseOff + 0x38, &alloc, 4)) return 0;
    if (!WrReadBytes(prod + baseOff + 0x40, &b, 4)) return 0;
    if (!WrReadBytes(prod + baseOff + 0x48, &a, 4)) return 0;
    if (raw < 0 || raw > 100000000000LL || a < 0 || b < 0 || alloc < 0 || other < 0) return 0;
    base = raw / 100000LL;
    if ((long long)a + b > base || (long long)alloc + other > base) return 0;
    tot = base - a - b;
    avail = base - alloc - other;
    if (outTotal != NULL) *outTotal = (int32_t)tot;
    if (outAvail != NULL) *outAvail = (int32_t)avail;
    return 1;
}

Hoi4Status WorldRead_ReadSummary(Hoi4WorldSummaryV1* outSummary)
{
    unsigned char* img = WrImage();
    unsigned char* gs = NULL;
    unsigned int gsRva;
    int inGame = 0, paused = 0;
    uint32_t playerId = 0;
    uint32_t provs = 0, states = 0, countries = 0;
    int raw = -1, y = 0, m = 0, d = 0, h = 0;

    if (outSummary == NULL || outSummary->struct_size != sizeof(Hoi4WorldSummaryV1)) return HOI4_ERR_INVALID_ARG;
    if (!NativeAdapter_GroupReady(NG_WORLD_READ) || img == NULL) return HOI4_ERR_UNAVAILABLE;

    memset(outSummary, 0, sizeof(*outSummary));
    outSummary->struct_size = sizeof(*outSummary);
    outSummary->is_multiplayer = NativeAdapter_IsMultiplayer();

    gsRva = NativeAdapter_Symbol(NSY_GAMESTATE);
    if (gsRva == 0 || !WrReadPtr(img + gsRva, (void**)&gs) || gs == NULL) return HOI4_ERR_UNAVAILABLE;

    WrReadPaused(&inGame, &paused);
    outSummary->in_game = inGame;
    outSummary->is_paused = paused;

    if (WrReadPlayerId(gs, &playerId)) {
        outSummary->player_country_id = playerId;
        WrReadTagAt(gs, playerId, outSummary->player_tag);
    }
    raw = GameDate_GetRaw();
    if (raw >= 0 && GameDate_DecodeRaw(raw, &y, &m, &d, &h)) {
        outSummary->year = y;
        outSummary->month = m;
        outSummary->day = d;
        outSummary->hour = h;
        outSummary->raw_hours = raw;
    }
    if (WrReadBytes(gs + 0x2bc, &provs, 4) && provs <= 200000u) outSummary->province_count = provs;
    if (WrReadBytes(gs + 0x2d4, &states, 4) && states <= 50000u) outSummary->state_count = states;
    if (WrReadBytes(gs + 0x31c, &countries, 4) && countries <= 8192u) outSummary->country_count = countries;
    return HOI4_OK;
}

Hoi4Status WorldRead_FindCountryByTag(const char* tag, uint32_t* outCountryId)
{
    unsigned char* img = WrImage();
    unsigned char* gs = NULL;
    unsigned int gsRva;
    unsigned int tagCount = 0;
    uint32_t i;
    char cur[8];

    if (outCountryId != NULL) *outCountryId = 0;
    if (tag == NULL || tag[0] == 0 || outCountryId == NULL) return HOI4_ERR_INVALID_ARG;
    if (!NativeAdapter_GroupReady(NG_WORLD_READ) || img == NULL) return HOI4_ERR_UNAVAILABLE;

    gsRva = NativeAdapter_Symbol(NSY_GAMESTATE);
    if (gsRva == 0 || !WrReadPtr(img + gsRva, (void**)&gs) || gs == NULL) return HOI4_ERR_UNAVAILABLE;
    if (!WrReadBytes(gs + 0x364, &tagCount, 4) || tagCount == 0 || tagCount > 8192u) return HOI4_ERR_UNAVAILABLE;

    for (i = 1; i < tagCount; ++i) {
        if (WrReadTagAt(gs, i, cur) && _stricmp(cur, tag) == 0) {
            *outCountryId = i;
            return HOI4_OK;
        }
    }
    return HOI4_ERR_NOT_FOUND;
}

Hoi4Status WorldRead_ReadCountry(uint32_t countryId, Hoi4CountrySnapshotV1* outCountry)
{
    typedef void* (__fastcall *CountryByIdFn)(unsigned int*);
    typedef void* (__fastcall *StatGetterFn)(void*, long long*, void*);
    typedef unsigned char* (__fastcall *XpGetterFn)(void*);
    unsigned char* img = WrImage();
    unsigned char* gs = NULL;
    unsigned char* owner = NULL;
    unsigned char* pol = NULL;
    unsigned char* prod = NULL;
    unsigned int gsRva, byIdRva, stabRva, warRva, xpRva;
    unsigned int cid;
    long long pp = 0, cp = 0, stab = 0, war = 0;
    unsigned int armies = 0, fleets = 0, lines = 0;

    if (outCountry == NULL || outCountry->struct_size != sizeof(Hoi4CountrySnapshotV1)) return HOI4_ERR_INVALID_ARG;
    if (!NativeAdapter_GroupReady(NG_WORLD_READ) || img == NULL) return HOI4_ERR_UNAVAILABLE;

    gsRva = NativeAdapter_Symbol(NSY_GAMESTATE);
    byIdRva = NativeAdapter_Symbol(NSY_WORLD_COUNTRY_BY_ID);
    stabRva = NativeAdapter_Symbol(NSY_WORLD_STABILITY);
    warRva = NativeAdapter_Symbol(NSY_WORLD_WAR_SUPPORT);
    xpRva = NativeAdapter_Symbol(NSY_WORLD_XP);
    if (!gsRva || !byIdRva || !stabRva || !warRva || !xpRva) return HOI4_ERR_UNAVAILABLE;
    if (!WrReadPtr(img + gsRva, (void**)&gs) || gs == NULL) return HOI4_ERR_UNAVAILABLE;

    if (countryId == 0) {
        if (!WrReadPlayerId(gs, &countryId)) return HOI4_ERR_NOT_FOUND;
    }
    cid = (unsigned int)countryId;
    __try {
        owner = (unsigned char*)((CountryByIdFn)(img + byIdRva))(&cid);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        owner = NULL;
    }
    if (owner == NULL || !WrCheckObjectVt(owner, NSY_WORLD_COUNTRY_VT)) return HOI4_ERR_NOT_FOUND;

    memset(outCountry, 0, sizeof(*outCountry));
    outCountry->struct_size = sizeof(*outCountry);
    outCountry->country_id = countryId;
    WrReadTagAt(gs, countryId, outCountry->tag);

    if (WrReadBytes(owner + 0x1f0, &cp, 8)) outCountry->command_power_fixed = cp;
    if (WrReadBytes(owner + 0x29c, &armies, 4) && armies <= 100000u) outCountry->army_count = armies;
    if (WrReadBytes(owner + 0x284, &fleets, 4) && fleets <= 100000u) outCountry->fleet_count = fleets;

    if (WrReadPtr(owner + 0xf90, (void**)&pol) && pol != NULL && WrCheckObjectVt(pol, NSY_WORLD_POLITICS_VT)) {
        if (WrReadBytes(pol + 0xe0, &pp, 8)) outCountry->political_power_fixed = pp;
    }

    __try {
        ((StatGetterFn)(img + stabRva))(owner, &stab, NULL);
        ((StatGetterFn)(img + warRva))(owner, &war, NULL);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        stab = 0;
        war = 0;
    }
    if (stab >= 0 && stab <= 100000LL) outCountry->stability_fixed = stab;
    if (war >= 0 && war <= 100000LL) outCountry->war_support_fixed = war;

    {
        unsigned char* xp = NULL;
        long long ax = 0, nx = 0, airx = 0;
        __try {
            xp = ((XpGetterFn)(img + xpRva))(owner);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            xp = NULL;
        }
        if (xp != NULL) {
            if (WrReadBytes(xp + 0x10, &ax, 8) && ax >= 0 && ax <= 1000000000LL) outCountry->army_xp_fixed = (ax * 100000LL) / 32768LL;
            if (WrReadBytes(xp + 0x28, &nx, 8) && nx >= 0 && nx <= 1000000000LL) outCountry->navy_xp_fixed = (nx * 100000LL) / 32768LL;
            if (WrReadBytes(xp + 0x40, &airx, 8) && airx >= 0 && airx <= 1000000000LL) outCountry->air_xp_fixed = (airx * 100000LL) / 32768LL;
        }
    }

    if (WrReadPtr(owner + 0xf68, (void**)&prod) && prod != NULL && WrCheckObjectVt(prod, NSY_WORLD_PROD_VT)) {
        WrReadFactories(prod, NativeAdapter_Field(NFL_WORLD_PROD_CIV_RAW),
            &outCountry->civilian_factories, &outCountry->available_civilian_factories);
        WrReadFactories(prod, NativeAdapter_Field(NFL_WORLD_PROD_MIL_RAW),
            &outCountry->military_factories, &outCountry->available_military_factories);
        if (WrReadBytes(prod + 0x64, &lines, 4) && lines <= 4096u) outCountry->production_line_count = lines;
    }

    return HOI4_OK;
}
