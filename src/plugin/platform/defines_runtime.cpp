#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>

#include "defines_runtime.h"
extern "C" {
#include "../SDK_RVA/common/native_memory.h"
#include "../SDK_RVA/common/native_string.h"
#include "../SDK_RVA/common/plugin_log.h"
#include "../SDK_RVA/hook/file_redirect.h"
#include "../adapter/native_adapter.h"
int as_native_put(void* c, const char* key, long long raw);
int as_native_erase(void* c, const char* key);
}

namespace {

constexpr long long kFixedScale = 100000LL;
constexpr double kFixed32kScale = 32768.0;
constexpr int kMaxSavedOverrides = 512;
constexpr size_t kMaxSavedStringBytes = 96;

struct DefineEntry {
    std::string canonical;
    std::string upperCanonical;
    std::string group;
    std::string key;
    std::string upperKey;
    std::string reason;
    uint64_t hash64 = 0;
    uintptr_t globalAddr = 0;
    uint32_t gvarRva = 0;
    uint32_t loadFnRva = 0;
    uint32_t calleeRva = 0;
    uint32_t type = HOI4_DEFINE_UNKNOWN;
    uint32_t hotness = HOI4_DEFINE_HOT;
    uint32_t xrefCount = 0;
};

struct OverrideKey {
    uint64_t hash64;
    int32_t elemIndex;
    bool operator==(const OverrideKey& o) const { return hash64 == o.hash64 && elemIndex == o.elemIndex; }
};

struct OverrideKeyHash {
    size_t operator()(const OverrideKey& k) const {
        return (size_t)(k.hash64 ^ ((uint64_t)(uint32_t)k.elemIndex * 0x9E3779B97F4A7C15ULL));
    }
};

struct OverrideRecord {
    size_t defineIdx = 0;
    int32_t elemIndex = -1;
    uint32_t type = HOI4_DEFINE_UNKNOWN;
    uint64_t origBits = 0;
    uint64_t curBits = 0;
    std::string origStr;
    std::string curStr;
};

struct ParadoxArrayHeader {
    uintptr_t data;
    int32_t capacity;
    int32_t count;
};

SRWLOCK g_defLock = SRWLOCK_INIT;
bool g_initialized = false;
std::vector<DefineEntry> g_defines;
std::unordered_map<std::string, size_t> g_byCanonical;
std::unordered_map<uint64_t, size_t> g_byHash;
std::unordered_map<std::string, std::vector<size_t>> g_byKey;
std::unordered_map<OverrideKey, OverrideRecord, OverrideKeyHash> g_overrides;
void* g_lastGlobalContainer = nullptr;
long long g_lastSyncToken = 0;
uint32_t g_frameCounter = 0;
int g_lastPersistedCount = 0;
std::string g_defaultReportPath;

int SafePtrRange(const void* p) {
    uintptr_t a = (uintptr_t)p;
    return a >= (uintptr_t)0x10000ULL && a < (uintptr_t)0x00007FFFFFFF0000ULL;
}

int SafeReadMem(const void* src, void* dst, size_t bytes) {
    if (!SafePtrRange(src) || !dst || bytes == 0 || bytes > 4096) return 0;
    __try {
        memcpy(dst, src, bytes);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeWriteMem(void* dst, const void* src, size_t bytes) {
    if (!SafePtrRange(dst) || !src || bytes == 0 || bytes > 4096) return 0;
    __try {
        memcpy(dst, src, bytes);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeAssignNativeString(void* dstNativeStr, const char* text, size_t len) {
    unsigned char* img = (unsigned char*)GetModuleHandleA(NULL);
    uint32_t assignRva = NativeAdapter_Symbol(NSY_STRING_ASSIGN);
    if (!img || !assignRva || !dstNativeStr || !text) return 0;
    if (!NativeMemory_IsReadable(img + assignRva, 16) || !NativeMemory_IsReadable(dstNativeStr, 32)) return 0;
    typedef void** (__fastcall *AssignFn)(void**, const void*, size_t);
    __try {
        ((AssignFn)(img + assignRva))((void**)dstNativeStr, text, len);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

int SafeReadNativeString(const void* srcNativeStr, std::string& out) {
    NativeString ns = {};
    if (!SafeReadMem(srcNativeStr, &ns, sizeof(ns))) return 0;
    if (ns.size > 512 || ns.cap < ns.size) return 0;
    out.resize((size_t)ns.size);
    if (ns.size == 0) return 1;
    const void* ptr = (ns.cap <= 15) ? (const void*)ns.u.buf : (const void*)ns.u.ptr;
    return SafeReadMem(ptr, &out[0], (size_t)ns.size);
}

uint32_t Fnv1a32(const char* s) {
    uint32_t h = 0x811C9DC5u;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 0x01000193u;
    }
    return h;
}

uint64_t Fnv1a64(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : s) {
        h ^= (uint64_t)c;
        h *= 1099511628211ULL;
    }
    return h;
}

std::string ToUpperAscii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    }
    return out;
}

bool LookupContainerRaw(void* container, const char* name, long long* out) {
    unsigned char hdr[40];
    unsigned char* buckets;
    int mask;
    uint32_t h;
    if (!container || !name || !name[0]) return false;
    if (!SafeReadMem((unsigned char*)container + 16, hdr, 32)) return false;
    memcpy(&buckets, hdr + 8, sizeof(buckets));
    memcpy(&mask, hdr + 20, sizeof(mask));
    if (!buckets || mask <= 0 || mask > 0x100000) return false;
    h = Fnv1a32(name);
    unsigned char* bucket = buckets + (size_t)48 * (h & (uint32_t)mask);
    size_t nameLen = strlen(name);
    for (int i = 0; i < 255; ++i) {
        unsigned char node[48];
        if (!SafeReadMem(bucket + (size_t)48 * i, node, sizeof(node))) return false;
        int count = (int)node[4];
        if (count <= i) return false;
        int nodeHash = 0;
        memcpy(&nodeHash, node, 4);
        if (nodeHash != (int)h) continue;
        uint64_t sz = 0, cap = 0;
        memcpy(&sz, node + 24, 8);
        memcpy(&cap, node + 32, 8);
        if (sz != nameLen || cap < sz || sz > 250) continue;
        char buf[256];
        if (cap <= 15) {
            memcpy(buf, node + 8, (size_t)sz);
        } else {
            void* ptr = nullptr;
            memcpy(&ptr, node + 8, 8);
            if (!SafeReadMem(ptr, buf, (size_t)sz)) continue;
        }
        if (memcmp(buf, name, nameLen) != 0) continue;
        if (out) {
            long long val = 0;
            memcpy(&val, node + 40, 8);
            *out = val;
        }
        return true;
    }
    return false;
}

void* GetGlobalContainer() {
    if (!NativeAdapter_GroupReady(NG_VAR64) || !NativeAdapter_GroupReady(NG_ARRAY64)) return nullptr;
    unsigned char* img = (unsigned char*)GetModuleHandleA(NULL);
    uint32_t gsRva = NativeAdapter_Symbol(NSY_GAMESTATE);
    uint32_t off = NativeAdapter_Field(NFL_VAR64_GLOBAL_CONTAINER);
    if (!img || !gsRva || !off) return nullptr;
    unsigned char* gs = nullptr;
    if (!SafeReadMem(img + gsRva, &gs, sizeof(gs)) || !gs) return nullptr;
    void* container = nullptr;
    if (!SafeReadMem(gs + off, &container, sizeof(container)) || !container) return nullptr;
    if (!NativeMemory_IsReadable(container, 56)) return nullptr;
    return container;
}

bool IsTypeWritable(uint32_t t) {
    return t >= HOI4_DEFINE_FIXED100K && t <= HOI4_DEFINE_FLOAT2;
}

bool IsArrayLikeType(uint32_t t) {
    return t == HOI4_DEFINE_VEC_FIXED100K || t == HOI4_DEFINE_VEC_FLOAT || t == HOI4_DEFINE_VEC_INT32
        || t == HOI4_DEFINE_FLOAT3 || t == HOI4_DEFINE_FLOAT2;
}

int GetElementCount(const DefineEntry& d) {
    if (d.type == HOI4_DEFINE_FLOAT3) return 3;
    if (d.type == HOI4_DEFINE_FLOAT2) return 2;
    if (d.type == HOI4_DEFINE_VEC_FIXED100K || d.type == HOI4_DEFINE_VEC_FLOAT || d.type == HOI4_DEFINE_VEC_INT32) {
        ParadoxArrayHeader hdr = {};
        if (!SafeReadMem((const void*)d.globalAddr, &hdr, sizeof(hdr))) return 0;
        if (hdr.count < 0 || hdr.count > 4096 || (hdr.count > 0 && !hdr.data)) return 0;
        return hdr.count;
    }
    return 0;
}

bool ReadDefineBits(const DefineEntry& d, int elemIndex, uint64_t& outBits, std::string& outStr) {
    outBits = 0;
    outStr.clear();
    switch (d.type) {
    case HOI4_DEFINE_FIXED100K:
    case HOI4_DEFINE_FIXED32K: {
        int64_t v = 0;
        if (!SafeReadMem((const void*)d.globalAddr, &v, sizeof(v))) return false;
        outBits = (uint64_t)v;
        return true;
    }
    case HOI4_DEFINE_INT32:
    case HOI4_DEFINE_GAMEDATE: {
        int32_t v = 0;
        if (!SafeReadMem((const void*)d.globalAddr, &v, sizeof(v))) return false;
        outBits = (uint64_t)(uint32_t)v;
        return true;
    }
    case HOI4_DEFINE_FLOAT: {
        uint32_t v = 0;
        if (!SafeReadMem((const void*)d.globalAddr, &v, sizeof(v))) return false;
        outBits = (uint64_t)v;
        return true;
    }
    case HOI4_DEFINE_BOOL: {
        uint8_t v = 0;
        if (!SafeReadMem((const void*)d.globalAddr, &v, sizeof(v))) return false;
        outBits = v ? 1ULL : 0ULL;
        return true;
    }
    case HOI4_DEFINE_STRING:
        return SafeReadNativeString((const void*)d.globalAddr, outStr) != 0;
    case HOI4_DEFINE_FLOAT3:
    case HOI4_DEFINE_FLOAT2: {
        int lim = (d.type == HOI4_DEFINE_FLOAT3) ? 3 : 2;
        if (elemIndex < 0 || elemIndex >= lim) return false;
        uint32_t v = 0;
        if (!SafeReadMem((const unsigned char*)d.globalAddr + (size_t)elemIndex * 4, &v, 4)) return false;
        outBits = (uint64_t)v;
        return true;
    }
    case HOI4_DEFINE_VEC_FIXED100K: {
        ParadoxArrayHeader hdr = {};
        if (!SafeReadMem((const void*)d.globalAddr, &hdr, sizeof(hdr))) return false;
        if (elemIndex < 0 || elemIndex >= hdr.count || hdr.count > 4096 || !hdr.data) return false;
        int64_t v = 0;
        if (!SafeReadMem((const unsigned char*)hdr.data + (size_t)elemIndex * 8, &v, 8)) return false;
        outBits = (uint64_t)v;
        return true;
    }
    case HOI4_DEFINE_VEC_FLOAT:
    case HOI4_DEFINE_VEC_INT32: {
        ParadoxArrayHeader hdr = {};
        if (!SafeReadMem((const void*)d.globalAddr, &hdr, sizeof(hdr))) return false;
        if (elemIndex < 0 || elemIndex >= hdr.count || hdr.count > 4096 || !hdr.data) return false;
        uint32_t v = 0;
        if (!SafeReadMem((const unsigned char*)hdr.data + (size_t)elemIndex * 4, &v, 4)) return false;
        outBits = (uint64_t)v;
        return true;
    }
    default:
        return false;
    }
}

bool WriteDefineBits(const DefineEntry& d, int elemIndex, uint64_t bits, const std::string& strVal) {
    switch (d.type) {
    case HOI4_DEFINE_FIXED100K:
    case HOI4_DEFINE_FIXED32K: {
        int64_t v = (int64_t)bits;
        return SafeWriteMem((void*)d.globalAddr, &v, sizeof(v)) != 0;
    }
    case HOI4_DEFINE_INT32:
    case HOI4_DEFINE_GAMEDATE: {
        int32_t v = (int32_t)(uint32_t)bits;
        return SafeWriteMem((void*)d.globalAddr, &v, sizeof(v)) != 0;
    }
    case HOI4_DEFINE_FLOAT: {
        uint32_t v = (uint32_t)bits;
        return SafeWriteMem((void*)d.globalAddr, &v, sizeof(v)) != 0;
    }
    case HOI4_DEFINE_BOOL: {
        uint8_t v = bits ? 1u : 0u;
        return SafeWriteMem((void*)d.globalAddr, &v, sizeof(v)) != 0;
    }
    case HOI4_DEFINE_STRING:
        return SafeAssignNativeString((void*)d.globalAddr, strVal.c_str(), strVal.size()) != 0;
    case HOI4_DEFINE_FLOAT3:
    case HOI4_DEFINE_FLOAT2: {
        int lim = (d.type == HOI4_DEFINE_FLOAT3) ? 3 : 2;
        if (elemIndex < 0 || elemIndex >= lim) return false;
        uint32_t v = (uint32_t)bits;
        return SafeWriteMem((unsigned char*)d.globalAddr + (size_t)elemIndex * 4, &v, 4) != 0;
    }
    case HOI4_DEFINE_VEC_FIXED100K: {
        ParadoxArrayHeader hdr = {};
        if (!SafeReadMem((const void*)d.globalAddr, &hdr, sizeof(hdr))) return false;
        if (elemIndex < 0 || elemIndex >= hdr.count || hdr.count > 4096 || !hdr.data) return false;
        int64_t v = (int64_t)bits;
        return SafeWriteMem((unsigned char*)hdr.data + (size_t)elemIndex * 8, &v, 8) != 0;
    }
    case HOI4_DEFINE_VEC_FLOAT:
    case HOI4_DEFINE_VEC_INT32: {
        ParadoxArrayHeader hdr = {};
        if (!SafeReadMem((const void*)d.globalAddr, &hdr, sizeof(hdr))) return false;
        if (elemIndex < 0 || elemIndex >= hdr.count || hdr.count > 4096 || !hdr.data) return false;
        uint32_t v = (uint32_t)bits;
        return SafeWriteMem((unsigned char*)hdr.data + (size_t)elemIndex * 4, &v, 4) != 0;
    }
    default:
        return false;
    }
}

int64_t BitsToFixed100k(uint32_t type, uint64_t bits) {
    switch (type) {
    case HOI4_DEFINE_FIXED100K:
    case HOI4_DEFINE_VEC_FIXED100K:
        return (int64_t)bits;
    case HOI4_DEFINE_FIXED32K:
        return (int64_t)llround(((double)(int64_t)bits / kFixed32kScale) * (double)kFixedScale);
    case HOI4_DEFINE_INT32:
    case HOI4_DEFINE_GAMEDATE:
    case HOI4_DEFINE_VEC_INT32:
        return (int64_t)(int32_t)(uint32_t)bits * kFixedScale;
    case HOI4_DEFINE_FLOAT:
    case HOI4_DEFINE_VEC_FLOAT:
    case HOI4_DEFINE_FLOAT3:
    case HOI4_DEFINE_FLOAT2: {
        float f = 0.0f;
        uint32_t u = (uint32_t)bits;
        memcpy(&f, &u, 4);
        if (!isfinite(f)) return 0;
        double scaled = (double)f * (double)kFixedScale;
        if (scaled > 9.0e18) return 9000000000000000000LL;
        if (scaled < -9.0e18) return -9000000000000000000LL;
        return (int64_t)llround(scaled);
    }
    case HOI4_DEFINE_BOOL:
        return bits ? kFixedScale : 0LL;
    default:
        return 0;
    }
}

bool Fixed100kToBits(uint32_t type, int64_t valueFixed, uint64_t& outBits) {
    outBits = 0;
    switch (type) {
    case HOI4_DEFINE_FIXED100K:
    case HOI4_DEFINE_VEC_FIXED100K:
        outBits = (uint64_t)valueFixed;
        return true;
    case HOI4_DEFINE_FIXED32K: {
        double d = ((double)valueFixed / (double)kFixedScale) * kFixed32kScale;
        outBits = (uint64_t)(int64_t)llround(d);
        return true;
    }
    case HOI4_DEFINE_INT32:
    case HOI4_DEFINE_GAMEDATE:
    case HOI4_DEFINE_VEC_INT32: {
        int64_t v = (int64_t)llround((double)valueFixed / (double)kFixedScale);
        if (v > 2147483647LL) v = 2147483647LL;
        if (v < -2147483648LL) v = -2147483648LL;
        outBits = (uint64_t)(uint32_t)(int32_t)v;
        return true;
    }
    case HOI4_DEFINE_FLOAT:
    case HOI4_DEFINE_VEC_FLOAT:
    case HOI4_DEFINE_FLOAT3:
    case HOI4_DEFINE_FLOAT2: {
        float f = (float)((double)valueFixed / (double)kFixedScale);
        uint32_t u = 0;
        memcpy(&u, &f, 4);
        outBits = (uint64_t)u;
        return true;
    }
    case HOI4_DEFINE_BOOL:
        outBits = valueFixed != 0 ? 1ULL : 0ULL;
        return true;
    default:
        return false;
    }
}

bool DoubleToBits(uint32_t type, double val, uint64_t& outBits) {
    if (!isfinite(val)) return false;
    switch (type) {
    case HOI4_DEFINE_FIXED100K:
    case HOI4_DEFINE_VEC_FIXED100K:
        outBits = (uint64_t)(int64_t)llround(val * (double)kFixedScale);
        return true;
    case HOI4_DEFINE_FIXED32K:
        outBits = (uint64_t)(int64_t)llround(val * kFixed32kScale);
        return true;
    case HOI4_DEFINE_INT32:
    case HOI4_DEFINE_GAMEDATE:
    case HOI4_DEFINE_VEC_INT32: {
        int64_t v = (int64_t)llround(val);
        if (v > 2147483647LL) v = 2147483647LL;
        if (v < -2147483648LL) v = -2147483648LL;
        outBits = (uint64_t)(uint32_t)(int32_t)v;
        return true;
    }
    case HOI4_DEFINE_FLOAT:
    case HOI4_DEFINE_VEC_FLOAT:
    case HOI4_DEFINE_FLOAT3:
    case HOI4_DEFINE_FLOAT2: {
        float f = (float)val;
        uint32_t u = 0;
        memcpy(&u, &f, 4);
        outBits = (uint64_t)u;
        return true;
    }
    case HOI4_DEFINE_BOOL:
        outBits = (val != 0.0) ? 1ULL : 0ULL;
        return true;
    default:
        return false;
    }
}

void FormatFixedValue(int64_t raw, char* out, size_t cap) {
    unsigned long long mag = raw < 0 ? 0ULL - (unsigned long long)raw : (unsigned long long)raw;
    unsigned long long frac = mag % 100000ULL;
    if (frac == 0) {
        _snprintf_s(out, cap, _TRUNCATE, "%s%llu", raw < 0 ? "-" : "", mag / 100000ULL);
    } else {
        _snprintf_s(out, cap, _TRUNCATE, "%s%llu.%05llu", raw < 0 ? "-" : "", mag / 100000ULL, frac);
        size_t n = strlen(out);
        while (n > 0 && out[n - 1] == '0') out[--n] = 0;
    }
}

void FormatDefineValue(const DefineEntry& d, int elemIndex, uint64_t bits, const std::string& strVal, char* out, size_t cap) {
    if (!out || cap < 8) return;
    out[0] = 0;
    switch (d.type) {
    case HOI4_DEFINE_FIXED100K:
    case HOI4_DEFINE_VEC_FIXED100K:
        FormatFixedValue((int64_t)bits, out, cap);
        return;
    case HOI4_DEFINE_FIXED32K: {
        double v = (double)(int64_t)bits / kFixed32kScale;
        _snprintf_s(out, cap, _TRUNCATE, "%.5g", v);
        return;
    }
    case HOI4_DEFINE_INT32:
    case HOI4_DEFINE_GAMEDATE:
    case HOI4_DEFINE_VEC_INT32:
        _snprintf_s(out, cap, _TRUNCATE, "%d", (int32_t)(uint32_t)bits);
        return;
    case HOI4_DEFINE_FLOAT:
    case HOI4_DEFINE_VEC_FLOAT:
    case HOI4_DEFINE_FLOAT3:
    case HOI4_DEFINE_FLOAT2: {
        float f = 0.0f;
        uint32_t u = (uint32_t)bits;
        memcpy(&f, &u, 4);
        _snprintf_s(out, cap, _TRUNCATE, "%.6g", (double)f);
        return;
    }
    case HOI4_DEFINE_BOOL:
        _snprintf_s(out, cap, _TRUNCATE, "%s", bits ? "true" : "false");
        return;
    case HOI4_DEFINE_STRING:
        _snprintf_s(out, cap, _TRUNCATE, "\"%s\"", strVal.c_str());
        return;
    default:
        (void)elemIndex;
        _snprintf_s(out, cap, _TRUNCATE, "<complex>");
        return;
    }
}

void FormatArraySummary(const DefineEntry& d, char* out, size_t cap) {
    int count = GetElementCount(d);
    if (count <= 0) {
        _snprintf_s(out, cap, _TRUNCATE, "[] (0 items)");
        return;
    }
    std::string acc = "[";
    int show = count < 8 ? count : 8;
    for (int i = 0; i < show; ++i) {
        uint64_t bits = 0;
        std::string sv;
        char elem[48] = "?";
        if (ReadDefineBits(d, i, bits, sv)) FormatDefineValue(d, i, bits, sv, elem, sizeof(elem));
        if (i) acc += ", ";
        acc += elem;
    }
    if (count > show) {
        char tail[32];
        _snprintf_s(tail, sizeof(tail), _TRUNCATE, ", ... (%d total)", count);
        acc += tail;
    }
    acc += "]";
    _snprintf_s(out, cap, _TRUNCATE, "%s", acc.c_str());
}

void PutChunked64(void* c, int slot, char k0, char k1, char k2, uint64_t val) {
    char key[24];
    long long c0 = (long long)(val & 0x3FFFFFULL);
    long long c1 = (long long)((val >> 22) & 0x3FFFFFULL);
    long long c2 = (long long)((val >> 44) & 0xFFFFFULL);
    _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, k0);
    as_native_put(c, key, c0 * kFixedScale);
    _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, k1);
    as_native_put(c, key, c1 * kFixedScale);
    _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, k2);
    as_native_put(c, key, c2 * kFixedScale);
}

bool GetChunked64(void* c, int slot, char k0, char k1, char k2, uint64_t& out) {
    char key[24];
    long long r0 = 0, r1 = 0, r2 = 0;
    _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, k0);
    if (!LookupContainerRaw(c, key, &r0)) return false;
    _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, k1);
    if (!LookupContainerRaw(c, key, &r1)) return false;
    _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, k2);
    if (!LookupContainerRaw(c, key, &r2)) return false;
    uint64_t c0 = (uint64_t)(r0 / kFixedScale) & 0x3FFFFFULL;
    uint64_t c1 = (uint64_t)(r1 / kFixedScale) & 0x3FFFFFULL;
    uint64_t c2 = (uint64_t)(r2 / kFixedScale) & 0xFFFFFULL;
    out = c0 | (c1 << 22) | (c2 << 44);
    return true;
}

void EraseSlotKeys(void* c, int slot) {
    static const char kFields[] = {'a', 'b', 'c', 'm', 'x', 'y', 'z'};
    char key[24];
    for (char f : kFields) {
        _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_%c", slot, f);
        as_native_erase(c, key);
    }
    for (int s = 0; s < 32; ++s) {
        _snprintf_s(key, sizeof(key), _TRUNCATE, "__v64d_%d_s%d", slot, s);
        if (!as_native_erase(c, key)) break;
    }
}

void PersistOverridesToGlobalLocked() {
    void* c = GetGlobalContainer();
    if (!c) return;
    int prevN = g_lastPersistedCount;
    long long existingN = 0;
    if (LookupContainerRaw(c, "__v64d_n", &existingN)) {
        int en = (int)(existingN / kFixedScale);
        if (en > prevN && en <= kMaxSavedOverrides) prevN = en;
    }

    if (g_overrides.empty()) {
        for (int i = 0; i < prevN; ++i) EraseSlotKeys(c, i);
        as_native_erase(c, "__v64d_n");
        as_native_erase(c, "__v64d_tok");
        g_lastPersistedCount = 0;
        g_lastGlobalContainer = c;
        g_lastSyncToken = 0;
        return;
    }

    int slot = 0;
    for (const auto& kv : g_overrides) {
        if (slot >= kMaxSavedOverrides) break;
        const OverrideRecord& rec = kv.second;
        const DefineEntry& d = g_defines[rec.defineIdx];
        PutChunked64(c, slot, 'a', 'b', 'c', d.hash64);
        uint32_t elemPacked = (rec.elemIndex < 0) ? 0xFFFFu : ((uint32_t)rec.elemIndex & 0xFFFFu);
        uint32_t meta = (rec.type & 0xFFu) | (elemPacked << 8);
        char mkey[24];
        _snprintf_s(mkey, sizeof(mkey), _TRUNCATE, "__v64d_%d_m", slot);
        as_native_put(c, mkey, (long long)meta * kFixedScale);
        if (rec.type == HOI4_DEFINE_STRING) {
            size_t len = rec.curStr.size() < kMaxSavedStringBytes ? rec.curStr.size() : kMaxSavedStringBytes;
            PutChunked64(c, slot, 'x', 'y', 'z', (uint64_t)len);
            int chunks = (int)((len + 2) / 3);
            for (int s = 0; s < chunks; ++s) {
                uint32_t b0 = (uint8_t)rec.curStr[(size_t)s * 3];
                uint32_t b1 = ((size_t)s * 3 + 1 < len) ? (uint8_t)rec.curStr[(size_t)s * 3 + 1] : 0u;
                uint32_t b2 = ((size_t)s * 3 + 2 < len) ? (uint8_t)rec.curStr[(size_t)s * 3 + 2] : 0u;
                uint32_t pack = b0 | (b1 << 8) | (b2 << 16);
                char skey[24];
                _snprintf_s(skey, sizeof(skey), _TRUNCATE, "__v64d_%d_s%d", slot, s);
                as_native_put(c, skey, (long long)pack * kFixedScale);
            }
        } else {
            PutChunked64(c, slot, 'x', 'y', 'z', rec.curBits);
        }
        ++slot;
    }
    for (int i = slot; i < prevN; ++i) EraseSlotKeys(c, i);
    as_native_put(c, "__v64d_n", (long long)slot * kFixedScale);
    long long nextTok = g_lastSyncToken + 1;
    if (nextTok <= 0 || nextTok > 2000000000LL) nextTok = 1;
    as_native_put(c, "__v64d_tok", nextTok * kFixedScale);
    g_lastPersistedCount = slot;
    g_lastGlobalContainer = c;
    g_lastSyncToken = nextTok;
}

int ResetAllInMemoryLocked() {
    int count = 0;
    for (const auto& kv : g_overrides) {
        const OverrideRecord& rec = kv.second;
        if (rec.defineIdx < g_defines.size()) {
            WriteDefineBits(g_defines[rec.defineIdx], rec.elemIndex, rec.origBits, rec.origStr);
            ++count;
        }
    }
    g_overrides.clear();
    return count;
}

void RestoreOverridesFromGlobalLocked(void* c, long long curTok) {
    int resetCount = ResetAllInMemoryLocked();
    long long rawN = 0;
    int applied = 0;
    int savedN = 0;
    if (c && LookupContainerRaw(c, "__v64d_n", &rawN)) {
        savedN = (int)(rawN / kFixedScale);
        if (savedN < 0) savedN = 0;
        if (savedN > kMaxSavedOverrides) savedN = kMaxSavedOverrides;
        for (int i = 0; i < savedN; ++i) {
            uint64_t hash64 = 0, payload = 0;
            long long metaRaw = 0;
            char mkey[24];
            if (!GetChunked64(c, i, 'a', 'b', 'c', hash64)) continue;
            _snprintf_s(mkey, sizeof(mkey), _TRUNCATE, "__v64d_%d_m", i);
            if (!LookupContainerRaw(c, mkey, &metaRaw)) continue;
            if (!GetChunked64(c, i, 'x', 'y', 'z', payload)) continue;
            auto it = g_byHash.find(hash64);
            if (it == g_byHash.end()) continue;
            size_t defIdx = it->second;
            const DefineEntry& d = g_defines[defIdx];
            uint32_t meta = (uint32_t)(metaRaw / kFixedScale);
            uint32_t savedType = meta & 0xFFu;
            int32_t elemIdx = ((meta >> 8) == 0xFFFFu) ? -1 : (int32_t)(meta >> 8);
            if (savedType != d.type || !IsTypeWritable(d.type)) continue;

            uint64_t origBits = 0;
            std::string origStr;
            if (!ReadDefineBits(d, elemIdx, origBits, origStr)) continue;

            std::string newStr;
            if (d.type == HOI4_DEFINE_STRING) {
                size_t len = (size_t)payload;
                if (len > kMaxSavedStringBytes) len = kMaxSavedStringBytes;
                newStr.resize(len);
                int chunks = (int)((len + 2) / 3);
                for (int s = 0; s < chunks; ++s) {
                    char skey[24];
                    long long sraw = 0;
                    _snprintf_s(skey, sizeof(skey), _TRUNCATE, "__v64d_%d_s%d", i, s);
                    if (!LookupContainerRaw(c, skey, &sraw)) break;
                    uint32_t pack = (uint32_t)(sraw / kFixedScale);
                    newStr[(size_t)s * 3] = (char)(pack & 0xFFu);
                    if ((size_t)s * 3 + 1 < len) newStr[(size_t)s * 3 + 1] = (char)((pack >> 8) & 0xFFu);
                    if ((size_t)s * 3 + 2 < len) newStr[(size_t)s * 3 + 2] = (char)((pack >> 16) & 0xFFu);
                }
            }
            if (WriteDefineBits(d, elemIdx, payload, newStr)) {
                OverrideKey ok = {d.hash64, elemIdx};
                OverrideRecord rec;
                rec.defineIdx = defIdx;
                rec.elemIndex = elemIdx;
                rec.type = d.type;
                rec.origBits = origBits;
                rec.curBits = payload;
                rec.origStr = std::move(origStr);
                rec.curStr = std::move(newStr);
                g_overrides[ok] = std::move(rec);
                ++applied;
            }
        }
    }
    g_lastGlobalContainer = c;
    g_lastSyncToken = curTok;
    g_lastPersistedCount = savedN;
    if (resetCount > 0 || applied > 0) {
        Plugin_Log("[defines] session sync: reset=%d restored=%d container=%p tok=%lld",
            resetCount, applied, c, curTok);
    }
}

int ResolveDefineLocked(const char* rawName, int explicitIndex, size_t& outIdx, int& outElemIdx, std::string& outErr) {
    outIdx = 0;
    outElemIdx = explicitIndex;
    outErr.clear();
    if (!rawName || !rawName[0]) {
        outErr = "Empty define name.";
        return 0;
    }
    std::string s(rawName);
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();

    size_t brk = s.find('[');
    if (brk != std::string::npos && s.back() == ']') {
        std::string idxStr = s.substr(brk + 1, s.size() - brk - 2);
        char* endp = nullptr;
        long v = strtol(idxStr.c_str(), &endp, 10);
        if (!endp || *endp != 0 || v < 0 || v > 4096) {
            outErr = "Invalid array index in define name.";
            return 0;
        }
        outElemIdx = (int)v;
        s = s.substr(0, brk);
    } else {
        size_t caret = s.find('^');
        if (caret != std::string::npos) {
            std::string idxStr = s.substr(caret + 1);
            char* endp = nullptr;
            long v = strtol(idxStr.c_str(), &endp, 10);
            if (!endp || *endp != 0 || v < 0 || v > 4096) {
                outErr = "Invalid ^index in define name.";
                return 0;
            }
            outElemIdx = (int)v;
            s = s.substr(0, caret);
        }
    }

    std::string up = ToUpperAscii(s);
    if (up.rfind("NDEFINES.", 0) == 0) up = up.substr(9);
    else if (up.rfind("NDEFINES::", 0) == 0) up = up.substr(10);
    else if (up.rfind("NDEFINES__", 0) == 0) up = up.substr(10);

    std::string normalized = up;
    size_t dot = normalized.find('.');
    if (dot != std::string::npos) {
        normalized = normalized.substr(0, dot) + "::" + normalized.substr(dot + 1);
    } else if (normalized.find("::") == std::string::npos) {
        size_t dunder = normalized.find("__");
        if (dunder != std::string::npos) {
            normalized = normalized.substr(0, dunder) + "::" + normalized.substr(dunder + 2);
        }
    }

    auto it = g_byCanonical.find(normalized);
    if (it != g_byCanonical.end()) {
        outIdx = it->second;
        return 1;
    }

    if (normalized.find("::") == std::string::npos) {
        auto kit = g_byKey.find(normalized);
        if (kit != g_byKey.end()) {
            if (kit->second.size() == 1) {
                outIdx = kit->second[0];
                return 1;
            }
            outErr = "Ambiguous define key; specify Group.Key:";
            for (size_t i = 0; i < kit->second.size() && i < 6; ++i) {
                outErr += " " + g_defines[kit->second[i]].group + "." + g_defines[kit->second[i]].key;
            }
            return 0;
        }
    }
    outErr = "Define not found: " + std::string(rawName);
    return 0;
}

bool StartsWithStr(const std::string& s, const char* prefix) {
    size_t n = strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

bool EndsWithStr(const std::string& s, const char* suffix) {
    size_t n = strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

void ClassifyHotness(DefineEntry& d) {
    if (d.xrefCount == 0) {
        d.hotness = HOI4_DEFINE_UNUSED;
        d.reason = "0 code references in game binary (dead/unused define)";
        return;
    }
    if (d.type == HOI4_DEFINE_GAMEDATE) {
        d.hotness = HOI4_DEFINE_COLD_STARTUP;
        d.reason = "game date constant read at scenario/game startup";
        return;
    }
    if (d.group == "NFrontend" || d.group == "NCareerProfile" || d.group == "NCareerProfileGUI"
        || d.group == "NFriendGUI" || d.group == "NWiki") {
        d.hotness = HOI4_DEFINE_COLD_STARTUP;
        d.reason = "frontend/profile/startup group (not simulation-hot)";
        return;
    }
    if (d.upperKey == "START_DATE" || d.upperKey == "END_DATE" || d.upperKey == "MAX_BUILDING_LEVELS"
        || d.upperKey == "SAVE_VERSION" || d.upperKey == "MAP_SCALE_PIXEL_TO_KM"
        || StartsWithStr(d.upperKey, "STARTING_") || StartsWithStr(d.upperKey, "INITIAL_")
        || EndsWithStr(d.upperKey, "_START_DATE") || EndsWithStr(d.upperKey, "_END_DATE")) {
        d.hotness = HOI4_DEFINE_COLD_STARTUP;
        d.reason = "startup/new-game initialization constant";
        return;
    }
    if (d.group == "NGraphics" || d.group == "NMapIcons" || d.group == "NMapMode"
        || d.group == "NAirGfx" || d.group == "NSound" || d.group == "NGeography") {
        d.hotness = HOI4_DEFINE_COLD_CACHE;
        d.reason = "graphics/map/audio cache (may require reload or scene refresh)";
        return;
    }
    d.hotness = HOI4_DEFINE_HOT;
    d.reason = "live simulation define";
}

bool WriteColdReportFilesLocked(const char* optionalPath, uint32_t* outColdCount, std::string& actualTxtPath) {
    char root[MAX_PATH] = {0};
    const char* redirectRoot = FileRedirect_GameRoot();
    if (redirectRoot && redirectRoot[0]) {
        strcpy_s(root, sizeof(root), redirectRoot);
    } else {
        DWORD n = GetModuleFileNameA(NULL, root, MAX_PATH);
        char* sl = (n > 0 && n < MAX_PATH) ? strrchr(root, '\\') : nullptr;
        if (sl) *sl = 0;
    }
    std::string txtPath;
    std::string jsonPath;
    if (optionalPath && optionalPath[0]) {
        txtPath = optionalPath;
        jsonPath = txtPath + ".json";
    } else {
        std::string repDir = std::string(root) + "\\reports";
        CreateDirectoryA(repDir.c_str(), NULL);
        txtPath = repDir + "\\cold_defines.txt";
        jsonPath = repDir + "\\cold_defines.json";
    }
    actualTxtPath = txtPath;
    g_defaultReportPath = txtPath;

    uint32_t nHot = 0, nStartup = 0, nCache = 0, nUnused = 0;
    for (const auto& d : g_defines) {
        if (d.hotness == HOI4_DEFINE_HOT) ++nHot;
        else if (d.hotness == HOI4_DEFINE_COLD_STARTUP) ++nStartup;
        else if (d.hotness == HOI4_DEFINE_COLD_CACHE) ++nCache;
        else ++nUnused;
    }
    uint32_t totalCold = nStartup + nCache + nUnused;
    if (outColdCount) *outColdCount = totalCold;

    FILE* ft = nullptr;
    if (fopen_s(&ft, txtPath.c_str(), "wb") != 0 || !ft) return false;
    fprintf(ft, "# HOI4 Non-Hot-Effective Defines Report (Auto-Generated)\n");
    fprintf(ft, "# Total=%zu  Hot=%u  ColdStartup=%u  ColdCache=%u  Unused(0-xref)=%u\n",
        g_defines.size(), nHot, nStartup, nCache, nUnused);
    fprintf(ft, "# Columns: [CATEGORY] Group.Key | type | xrefs | reason\n\n");
    for (const auto& d : g_defines) {
        if (d.hotness == HOI4_DEFINE_HOT) continue;
        fprintf(ft, "[%s] %s.%s | %s | xrefs=%u | %s\n",
            Defines_HotnessName(d.hotness), d.group.c_str(), d.key.c_str(),
            Defines_TypeName(d.type), d.xrefCount, d.reason.c_str());
    }
    fclose(ft);

    FILE* fj = nullptr;
    if (fopen_s(&fj, jsonPath.c_str(), "wb") == 0 && fj) {
        fprintf(fj, "{\"total\":%zu,\"hot\":%u,\"cold_startup\":%u,\"cold_cache\":%u,\"unused\":%u,\"non_hot\":[",
            g_defines.size(), nHot, nStartup, nCache, nUnused);
        bool first = true;
        for (const auto& d : g_defines) {
            if (d.hotness == HOI4_DEFINE_HOT) continue;
            fprintf(fj, "%s{\"name\":\"%s.%s\",\"group\":\"%s\",\"key\":\"%s\",\"type\":\"%s\",\"hotness\":\"%s\",\"xrefs\":%u,\"reason\":\"%s\"}",
                first ? "" : ",", d.group.c_str(), d.key.c_str(), d.group.c_str(), d.key.c_str(),
                Defines_TypeName(d.type), Defines_HotnessName(d.hotness), d.xrefCount, d.reason.c_str());
            first = false;
        }
        fprintf(fj, "]}\n");
        fclose(fj);
    }
    return true;
}

bool DiscoverAllDefinesLocked() {
    unsigned char* base = (unsigned char*)GetModuleHandleA(NULL);
    if (!base) return false;
    IMAGE_DOS_HEADER dos = {};
    if (!SafeReadMem(base, &dos, sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    IMAGE_NT_HEADERS64 nt = {};
    if (!SafeReadMem(base + dos.e_lfanew, &nt, sizeof(nt)) || nt.Signature != IMAGE_NT_SIGNATURE) return false;

    uint32_t imageSize = nt.OptionalHeader.SizeOfImage;
    uintptr_t imgBase = (uintptr_t)base;
    const IMAGE_SECTION_HEADER* secs = (const IMAGE_SECTION_HEADER*)(base + dos.e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) + nt.FileHeader.SizeOfOptionalHeader);
    uint32_t rdataRva = 0, rdataSize = 0, dataRva = 0, dataSize = 0, textRva = 0, textSize = 0;
    for (WORD i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        char sname[9] = {0};
        memcpy(sname, secs[i].Name, 8);
        if (strcmp(sname, ".rdata") == 0) {
            rdataRva = secs[i].VirtualAddress;
            rdataSize = secs[i].Misc.VirtualSize;
        } else if (strcmp(sname, ".data") == 0) {
            dataRva = secs[i].VirtualAddress;
            dataSize = secs[i].Misc.VirtualSize;
        } else if (strcmp(sname, ".text") == 0) {
            textRva = secs[i].VirtualAddress;
            textSize = secs[i].Misc.VirtualSize;
        }
    }
    if (!rdataRva || !rdataSize || !textRva || !textSize) return false;

    const unsigned char* rdata = base + rdataRva;
    static const char kPrefix[] = ".?AVCDefineRegistryHelper_";
    static const size_t kPrefixLen = sizeof(kPrefix) - 1;
    static const char kSuffix[] = "@NDefines@@";
    static const size_t kSuffixLen = sizeof(kSuffix) - 1;

    std::unordered_map<uint32_t, std::string> tdRvaToName;
    tdRvaToName.reserve(5000);
    auto scanTypeDescriptors = [&](uint32_t secRva, uint32_t secSize) {
        if (!secRva || !secSize) return;
        const unsigned char* sec = base + secRva;
        for (uint32_t i = 0; i + kPrefixLen + kSuffixLen + 2 < secSize; ++i) {
            if (sec[i] == '.' && sec[i + 1] == '?' && memcmp(sec + i, kPrefix, kPrefixLen) == 0) {
                uint32_t end = i + (uint32_t)kPrefixLen;
                while (end < secSize && end - i < 200 && sec[end] != 0) ++end;
                if (end < secSize && end > i + kPrefixLen + kSuffixLen
                    && memcmp(sec + end - kSuffixLen, kSuffix, kSuffixLen) == 0) {
                    if (i >= 0x10) {
                        uint32_t tdRva = secRva + i - 0x10;
                        tdRvaToName[tdRva] = std::string((const char*)(sec + i + kPrefixLen), (end - kSuffixLen) - (i + kPrefixLen));
                    }
                    i = end;
                }
            }
        }
    };
    scanTypeDescriptors(dataRva, dataSize);
    scanTypeDescriptors(rdataRva, rdataSize);
    if (tdRvaToName.empty()) {
        Plugin_Log("[defines] scan found 0 TypeDescriptors (data=%u rdata=%u)", dataSize, rdataSize);
        return false;
    }

    std::unordered_map<uintptr_t, std::string> colVaToName;
    colVaToName.reserve(tdRvaToName.size() + 64);
    for (uint32_t i = 0; i + 24 <= rdataSize; i += 4) {
        uint32_t sig = *(const uint32_t*)(rdata + i);
        if (sig != 1u) continue;
        uint32_t off = *(const uint32_t*)(rdata + i + 4);
        uint32_t cd = *(const uint32_t*)(rdata + i + 8);
        if (off != 0 || cd != 0) continue;
        uint32_t td = *(const uint32_t*)(rdata + i + 12);
        auto it = tdRvaToName.find(td);
        if (it != tdRvaToName.end()) {
            colVaToName[imgBase + rdataRva + i] = it->second;
        }
    }

    g_defines.clear();
    g_defines.reserve(colVaToName.size());
    std::unordered_map<uint32_t, uint32_t> calleeToType;
    std::vector<std::pair<uint32_t, size_t>> gvarSorted;
    gvarSorted.reserve(colVaToName.size());

    for (uint32_t i = 0; i + 24 <= rdataSize; i += 8) {
        uintptr_t colVa = *(const uintptr_t*)(rdata + i);
        auto it = colVaToName.find(colVa);
        if (it == colVaToName.end()) continue;
        uintptr_t fn0 = *(const uintptr_t*)(rdata + i + 8);
        uintptr_t fn1 = *(const uintptr_t*)(rdata + i + 16);
        if (fn0 < imgBase + textRva || fn0 >= imgBase + textRva + textSize) continue;
        if (fn1 < imgBase + textRva || fn1 >= imgBase + textRva + textSize) continue;
        uint32_t s0 = (uint32_t)(fn0 - imgBase);
        uint32_t s1 = (uint32_t)(fn1 - imgBase);

        std::string canonical;
        const unsigned char* p1 = base + s1;
        if (p1[0] == 0x48 && p1[1] == 0x8d && p1[2] == 0x05 && p1[7] == 0xc3) {
            int32_t disp = 0;
            memcpy(&disp, p1 + 3, 4);
            uint32_t strRva = (uint32_t)((int64_t)s1 + 7 + disp);
            if (strRva < imageSize - 4) {
                const char* s = (const char*)(base + strRva);
                size_t len = 0;
                while (len < 160 && strRva + len < imageSize && s[len] != 0) ++len;
                if (len > 0 && len < 160) canonical.assign(s, len);
            }
        }
        if (canonical.empty() || canonical.find("::") == std::string::npos) continue;

        const unsigned char* p0 = base + s0;
        uint32_t scanLim = (s0 + 0x260 < textRva + textSize) ? 0x260u : (textRva + textSize - s0);
        uint32_t gvarRva = 0, calleeRva = 0;
        for (uint32_t k = 0; k + 20 < scanLim; ++k) {
            if (p0[k] == 0x4c && p0[k + 1] == 0x8d && p0[k + 2] == 0x05
                && p0[k + 7] == 0x48 && p0[k + 8] == 0x8d && p0[k + 9] == 0x15) {
                for (uint32_t j = k + 14; j + 5 <= scanLim && j < k + 30; ++j) {
                    if (p0[j] == 0xe8) {
                        int32_t gdisp = 0, cdisp = 0;
                        memcpy(&gdisp, p0 + k + 3, 4);
                        memcpy(&cdisp, p0 + j + 1, 4);
                        uint32_t candG = (uint32_t)((int64_t)s0 + k + 7 + gdisp);
                        uint32_t candC = (uint32_t)((int64_t)s0 + j + 5 + cdisp);
                        if (candG < imageSize && candC >= textRva && candC < textRva + textSize) {
                            gvarRva = candG;
                            calleeRva = candC;
                        }
                        break;
                    }
                }
                if (gvarRva) break;
            }
        }
        if (!gvarRva || !calleeRva) continue;

        DefineEntry d;
        d.canonical = canonical;
        d.upperCanonical = ToUpperAscii(canonical);
        size_t sep = canonical.find("::");
        d.group = canonical.substr(0, sep);
        d.key = canonical.substr(sep + 2);
        d.upperKey = ToUpperAscii(d.key);
        d.hash64 = Fnv1a64(d.upperCanonical);
        d.globalAddr = imgBase + gvarRva;
        d.gvarRva = gvarRva;
        d.loadFnRva = s0;
        d.calleeRva = calleeRva;

        if (d.canonical == "NProduction::BASE_FACTORY_SPEED_MIL") calleeToType[calleeRva] = HOI4_DEFINE_FIXED100K;
        else if (d.canonical == "NGame::LAG_DAYS_FOR_LOWER_SPEED") calleeToType[calleeRva] = HOI4_DEFINE_INT32;
        else if (d.canonical == "NAI::DECLARE_WAR_MIN_FRONT_SIZE_TO_CONSIDER_FOR_NOT_READY") calleeToType[calleeRva] = HOI4_DEFINE_FLOAT;
        else if (d.canonical == "NMilitary::MAX_ARMY_EXPERIENCE") calleeToType[calleeRva] = HOI4_DEFINE_FIXED32K;
        else if (d.canonical == "NAI::ROCKET_PRIORITIZE_BARRAGE") calleeToType[calleeRva] = HOI4_DEFINE_BOOL;
        else if (d.canonical == "NCareerProfile::MOD_STATISTICS_GROUP") calleeToType[calleeRva] = HOI4_DEFINE_STRING;
        else if (d.canonical == "NGame::START_DATE") calleeToType[calleeRva] = HOI4_DEFINE_GAMEDATE;
        else if (d.canonical == "NAI::NAVAL_STRIKE_FORCE_OBJECTIVE_IMPORTANCE") calleeToType[calleeRva] = HOI4_DEFINE_VEC_FIXED100K;
        else if (d.canonical == "NAI::MAX_MISSION_PER_TASKFORCE") calleeToType[calleeRva] = HOI4_DEFINE_VEC_FLOAT;
        else if (d.canonical == "NAI::MIN_NAVAL_MISSION_PRIO_TO_ASSIGN") calleeToType[calleeRva] = HOI4_DEFINE_VEC_INT32;
        else if (d.canonical == "NGraphics::OFFENSIVE_PING_CIRCLE_COLOR") calleeToType[calleeRva] = HOI4_DEFINE_FLOAT3;
        else if (d.canonical == "NMapIcons::INTEL_MAP_MODE_MAP_ICON_OFFSET") calleeToType[calleeRva] = HOI4_DEFINE_FLOAT2;

        g_defines.push_back(std::move(d));
    }

    std::sort(g_defines.begin(), g_defines.end(), [](const DefineEntry& a, const DefineEntry& b) {
        return a.upperCanonical < b.upperCanonical;
    });

    g_byCanonical.clear();
    g_byHash.clear();
    g_byKey.clear();
    g_byCanonical.reserve(g_defines.size());
    g_byHash.reserve(g_defines.size());
    gvarSorted.clear();
    gvarSorted.reserve(g_defines.size());

    uint32_t minG = 0xFFFFFFFFu, maxG = 0;
    for (size_t i = 0; i < g_defines.size(); ++i) {
        DefineEntry& d = g_defines[i];
        auto tit = calleeToType.find(d.calleeRva);
        d.type = (tit != calleeToType.end()) ? tit->second : HOI4_DEFINE_COMPLEX;
        g_byCanonical[d.upperCanonical] = i;
        g_byHash[d.hash64] = i;
        g_byKey[d.upperKey].push_back(i);
        gvarSorted.push_back({d.gvarRva, i});
        if (d.gvarRva < minG) minG = d.gvarRva;
        if (d.gvarRva > maxG) maxG = d.gvarRva;
    }
    std::sort(gvarSorted.begin(), gvarSorted.end());

    const unsigned char* text = base + textRva;
    auto bumpIfMatch = [&](uint32_t tgt, uint32_t curRva) {
        if (tgt < minG || tgt > maxG) return;
        auto it = std::lower_bound(gvarSorted.begin(), gvarSorted.end(), std::make_pair(tgt, (size_t)0),
            [](const std::pair<uint32_t, size_t>& a, const std::pair<uint32_t, size_t>& b) { return a.first < b.first; });
        while (it != gvarSorted.end() && it->first == tgt) {
            DefineEntry& d = g_defines[it->second];
            if (!(curRva >= d.loadFnRva && curRva <= d.loadFnRva + 0x280u)) {
                ++d.xrefCount;
            }
            ++it;
        }
    };
    for (uint32_t i = 1; i + 5 < textSize; ++i) {
        if ((text[i] & 0xC7u) == 0x05u) {
            int32_t disp = 0;
            memcpy(&disp, text + i + 1, 4);
            uint32_t curRva = textRva + i;
            uint32_t tgt0 = (uint32_t)((int64_t)curRva + 5 + disp);
            bumpIfMatch(tgt0, curRva);
            bumpIfMatch(tgt0 + 1u, curRva);
        }
    }

    for (auto& d : g_defines) ClassifyHotness(d);
    return !g_defines.empty();
}

}

extern "C" {

const char* Defines_TypeName(uint32_t type) {
    switch (type) {
    case HOI4_DEFINE_FIXED100K:     return "fixed100k";
    case HOI4_DEFINE_INT32:         return "int32";
    case HOI4_DEFINE_FLOAT:         return "float";
    case HOI4_DEFINE_FIXED32K:      return "fixed32k";
    case HOI4_DEFINE_BOOL:          return "bool";
    case HOI4_DEFINE_STRING:        return "string";
    case HOI4_DEFINE_GAMEDATE:      return "gamedate";
    case HOI4_DEFINE_VEC_FIXED100K: return "vec_fixed100k";
    case HOI4_DEFINE_VEC_FLOAT:     return "vec_float";
    case HOI4_DEFINE_VEC_INT32:     return "vec_int32";
    case HOI4_DEFINE_FLOAT3:        return "float3";
    case HOI4_DEFINE_FLOAT2:        return "float2";
    case HOI4_DEFINE_COMPLEX:       return "complex";
    default:                        return "unknown";
    }
}

const char* Defines_HotnessName(uint32_t hotness) {
    switch (hotness) {
    case HOI4_DEFINE_HOT:          return "HOT";
    case HOI4_DEFINE_COLD_STARTUP: return "COLD_STARTUP";
    case HOI4_DEFINE_COLD_CACHE:   return "COLD_CACHE";
    case HOI4_DEFINE_UNUSED:       return "UNUSED";
    default:                       return "UNKNOWN";
    }
}

int Defines_Initialize(void) {
    AcquireSRWLockExclusive(&g_defLock);
    if (g_initialized) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 1;
    }
    if (!NativeAdapter_GroupReady(NG_CORE)) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    ULONGLONG t0 = GetTickCount64();
    bool ok = DiscoverAllDefinesLocked();
    ULONGLONG elapsed = GetTickCount64() - t0;
    if (ok) {
        g_initialized = true;
        uint32_t coldCount = 0;
        std::string reportPath;
        WriteColdReportFilesLocked(NULL, &coldCount, reportPath);
        uint32_t nWritable = 0, nHot = 0, nUnused = 0;
        for (const auto& d : g_defines) {
            if (IsTypeWritable(d.type)) ++nWritable;
            if (d.hotness == HOI4_DEFINE_HOT) ++nHot;
            if (d.hotness == HOI4_DEFINE_UNUSED) ++nUnused;
        }
        Plugin_Log("[defines] initialized total=%zu writable=%u hot=%u non_hot=%u unused=%u ms=%llu report=%s",
            g_defines.size(), nWritable, nHot, coldCount, nUnused, elapsed, reportPath.c_str());
    } else {
        Plugin_Log("[defines] initialization failed");
    }
    ReleaseSRWLockExclusive(&g_defLock);
    return ok ? 1 : 0;
}

int Defines_IsReady(void) {
    AcquireSRWLockShared(&g_defLock);
    int ready = g_initialized ? 1 : 0;
    ReleaseSRWLockShared(&g_defLock);
    return ready;
}

void Defines_TickSync(void) {
    if (!g_initialized) return;
    void* cur = GetGlobalContainer();
    if (!cur) return;
    if (cur == g_lastGlobalContainer && (++g_frameCounter & 7u) != 0) return;

    long long rawTok = 0;
    long long curTok = LookupContainerRaw(cur, "__v64d_tok", &rawTok) ? (rawTok / kFixedScale) : 0;
    if (cur == g_lastGlobalContainer && curTok == g_lastSyncToken) return;

    AcquireSRWLockExclusive(&g_defLock);
    if (g_initialized) {
        cur = GetGlobalContainer();
        if (cur) {
            rawTok = 0;
            curTok = LookupContainerRaw(cur, "__v64d_tok", &rawTok) ? (rawTok / kFixedScale) : 0;
            if (cur != g_lastGlobalContainer || curTok != g_lastSyncToken) {
                RestoreOverridesFromGlobalLocked(cur, curTok);
            }
        }
    }
    ReleaseSRWLockExclusive(&g_defLock);
}

int Defines_GetStats(Hoi4DefineStatsV1* outStats) {
    if (!outStats) return 0;
    AcquireSRWLockShared(&g_defLock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    memset(outStats, 0, sizeof(*outStats));
    outStats->struct_size = sizeof(*outStats);
    outStats->total_count = (uint32_t)g_defines.size();
    outStats->modified_count = (uint32_t)g_overrides.size();
    for (const auto& d : g_defines) {
        if (IsTypeWritable(d.type)) ++outStats->writable_count;
        if (d.hotness == HOI4_DEFINE_HOT) ++outStats->hot_count;
        else if (d.hotness == HOI4_DEFINE_COLD_STARTUP) ++outStats->cold_startup_count;
        else if (d.hotness == HOI4_DEFINE_COLD_CACHE) ++outStats->cold_cache_count;
        else ++outStats->unused_count;
    }
    ReleaseSRWLockShared(&g_defLock);
    return 1;
}

int Defines_Describe(const char* name, int index, Hoi4DefineInfoV1* outInfo,
                     char* outFormatted, size_t outFormattedCap, char* outDefault, size_t outDefaultCap) {
    if (outFormatted && outFormattedCap) outFormatted[0] = 0;
    if (outDefault && outDefaultCap) outDefault[0] = 0;
    AcquireSRWLockShared(&g_defLock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    size_t idx = 0;
    int elemIdx = index;
    std::string err;
    if (!ResolveDefineLocked(name, index, idx, elemIdx, err)) {
        if (outFormatted && outFormattedCap) _snprintf_s(outFormatted, outFormattedCap, _TRUNCATE, "%s", err.c_str());
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    const DefineEntry& d = g_defines[idx];
    if (outInfo) {
        memset(outInfo, 0, sizeof(*outInfo));
        outInfo->struct_size = sizeof(*outInfo);
        outInfo->type = d.type;
        outInfo->hotness = d.hotness;
        outInfo->xref_count = d.xrefCount;
        outInfo->element_count = GetElementCount(d);
        _snprintf_s(outInfo->name, sizeof(outInfo->name), _TRUNCATE, "%s.%s", d.group.c_str(), d.key.c_str());
        _snprintf_s(outInfo->reason, sizeof(outInfo->reason), _TRUNCATE, "%s", d.reason.c_str());
    }
    if (IsArrayLikeType(d.type) && elemIdx < 0) {
        if (outFormatted && outFormattedCap) FormatArraySummary(d, outFormatted, outFormattedCap);
        if (outDefault && outDefaultCap) _snprintf_s(outDefault, outDefaultCap, _TRUNCATE, "(use Name[idx] to inspect/edit element)");
        if (outInfo) {
            for (const auto& kv : g_overrides) {
                if (kv.second.defineIdx == idx) { outInfo->modified = 1; break; }
            }
        }
        ReleaseSRWLockShared(&g_defLock);
        return 1;
    }
    uint64_t curBits = 0;
    std::string curStr;
    bool got = ReadDefineBits(d, elemIdx, curBits, curStr);
    uint64_t defBits = curBits;
    std::string defStr = curStr;
    int modified = 0;
    OverrideKey ok = {d.hash64, elemIdx};
    auto oit = g_overrides.find(ok);
    if (oit != g_overrides.end()) {
        modified = 1;
        defBits = oit->second.origBits;
        defStr = oit->second.origStr;
    }
    if (outInfo) {
        outInfo->modified = modified;
        if (got) {
            outInfo->current_fixed = BitsToFixed100k(d.type, curBits);
            outInfo->default_fixed = BitsToFixed100k(d.type, defBits);
        }
    }
    if (outFormatted && outFormattedCap) {
        if (got) FormatDefineValue(d, elemIdx, curBits, curStr, outFormatted, outFormattedCap);
        else _snprintf_s(outFormatted, outFormattedCap, _TRUNCATE, "<unreadable>");
    }
    if (outDefault && outDefaultCap) {
        if (got) FormatDefineValue(d, elemIdx, defBits, defStr, outDefault, outDefaultCap);
        else _snprintf_s(outDefault, outDefaultCap, _TRUNCATE, "<unreadable>");
    }
    ReleaseSRWLockShared(&g_defLock);
    return 1;
}

int Defines_ReadFixed(const char* name, int index, int64_t* outFixed) {
    if (!outFixed) return 0;
    *outFixed = 0;
    AcquireSRWLockShared(&g_defLock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    size_t idx = 0;
    int elemIdx = index;
    std::string err;
    if (!ResolveDefineLocked(name, index, idx, elemIdx, err)) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    const DefineEntry& d = g_defines[idx];
    if (d.type == HOI4_DEFINE_STRING || d.type == HOI4_DEFINE_COMPLEX || d.type == HOI4_DEFINE_UNKNOWN) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    if (IsArrayLikeType(d.type) && elemIdx < 0) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    uint64_t bits = 0;
    std::string sv;
    bool ok = ReadDefineBits(d, elemIdx, bits, sv);
    if (ok) *outFixed = BitsToFixed100k(d.type, bits);
    ReleaseSRWLockShared(&g_defLock);
    return ok ? 1 : 0;
}

static int WriteBitsInternalLocked(size_t idx, int elemIdx, uint64_t newBits, const std::string& newStr,
                                   char* outDiag, size_t outDiagCap) {
    const DefineEntry& d = g_defines[idx];
    uint64_t beforeBits = 0;
    std::string beforeStr;
    if (!ReadDefineBits(d, elemIdx, beforeBits, beforeStr)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Cannot read target define slot (check index bounds).");
        return 0;
    }
    OverrideKey ok = {d.hash64, elemIdx};
    auto oit = g_overrides.find(ok);
    uint64_t origBits = (oit != g_overrides.end()) ? oit->second.origBits : beforeBits;
    std::string origStr = (oit != g_overrides.end()) ? oit->second.origStr : beforeStr;

    if (!WriteDefineBits(d, elemIdx, newBits, newStr)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Write failed for %s.%s", d.group.c_str(), d.key.c_str());
        return 0;
    }

    bool equalsDefault = (d.type == HOI4_DEFINE_STRING) ? (newStr == origStr) : (newBits == origBits);
    if (equalsDefault) {
        g_overrides.erase(ok);
    } else {
        OverrideRecord rec;
        rec.defineIdx = idx;
        rec.elemIndex = elemIdx;
        rec.type = d.type;
        rec.origBits = origBits;
        rec.curBits = newBits;
        rec.origStr = origStr;
        rec.curStr = newStr;
        g_overrides[ok] = std::move(rec);
    }
    PersistOverridesToGlobalLocked();

    char oldFmt[64] = "", newFmt[64] = "";
    FormatDefineValue(d, elemIdx, beforeBits, beforeStr, oldFmt, sizeof(oldFmt));
    FormatDefineValue(d, elemIdx, newBits, newStr, newFmt, sizeof(newFmt));
    if (outDiag && outDiagCap) {
        const char* warn = (d.hotness == HOI4_DEFINE_HOT) ? ""
            : (d.hotness == HOI4_DEFINE_UNUSED) ? " [WARNING: UNUSED 0-xref]"
            : (d.hotness == HOI4_DEFINE_COLD_STARTUP) ? " [WARNING: COLD_STARTUP - may not hot-apply]"
            : " [WARNING: COLD_CACHE - graphics/map/audio cache]";
        if (elemIdx >= 0) {
            _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s.%s[%d] (%s): %s -> %s (saved)%s",
                d.group.c_str(), d.key.c_str(), elemIdx, Defines_TypeName(d.type), oldFmt, newFmt, warn);
        } else {
            _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s.%s (%s): %s -> %s (saved)%s",
                d.group.c_str(), d.key.c_str(), Defines_TypeName(d.type), oldFmt, newFmt, warn);
        }
    }
    Plugin_Log("[defines] set %s.%s[%d] %s -> %s (hotness=%s)",
        d.group.c_str(), d.key.c_str(), elemIdx, oldFmt, newFmt, Defines_HotnessName(d.hotness));
    return 1;
}

int Defines_WriteFixed(const char* name, int index, int64_t valueFixed, char* outDiag, size_t outDiagCap) {
    AcquireSRWLockExclusive(&g_defLock);
    if (!g_initialized) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Defines runtime not initialized.");
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    size_t idx = 0;
    int elemIdx = index;
    std::string err;
    if (!ResolveDefineLocked(name, index, idx, elemIdx, err)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s", err.c_str());
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    const DefineEntry& d = g_defines[idx];
    if (!IsTypeWritable(d.type) || d.type == HOI4_DEFINE_STRING) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Define %s.%s has non-numeric type %s.", d.group.c_str(), d.key.c_str(), Defines_TypeName(d.type));
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    if (IsArrayLikeType(d.type) && elemIdx < 0) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Define %s.%s is %s; specify index (Name[0] or Name^0).", d.group.c_str(), d.key.c_str(), Defines_TypeName(d.type));
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    uint64_t bits = 0;
    if (!Fixed100kToBits(d.type, valueFixed, bits)) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    int ok = WriteBitsInternalLocked(idx, elemIdx, bits, std::string(), outDiag, outDiagCap);
    ReleaseSRWLockExclusive(&g_defLock);
    return ok;
}

int Defines_WriteText(const char* name, int index, const char* valueText, char* outDiag, size_t outDiagCap) {
    if (!valueText) return 0;
    AcquireSRWLockExclusive(&g_defLock);
    if (!g_initialized) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Defines runtime not initialized.");
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    size_t idx = 0;
    int elemIdx = index;
    std::string err;
    if (!ResolveDefineLocked(name, index, idx, elemIdx, err)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s", err.c_str());
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    const DefineEntry& d = g_defines[idx];
    if (!IsTypeWritable(d.type)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Define %s.%s (%s) is complex/read-only.", d.group.c_str(), d.key.c_str(), Defines_TypeName(d.type));
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    if (d.type == HOI4_DEFINE_STRING) {
        std::string sv(valueText);
        if (sv.size() > kMaxSavedStringBytes) sv.resize(kMaxSavedStringBytes);
        int ok = WriteBitsInternalLocked(idx, -1, 0, sv, outDiag, outDiagCap);
        ReleaseSRWLockExclusive(&g_defLock);
        return ok;
    }
    if (d.type == HOI4_DEFINE_BOOL) {
        std::string up = ToUpperAscii(valueText);
        uint64_t bv = 0;
        if (up == "1" || up == "TRUE" || up == "YES" || up == "ON") bv = 1;
        else if (up == "0" || up == "FALSE" || up == "NO" || up == "OFF") bv = 0;
        else {
            if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Invalid bool value: %s (use true/false/1/0)", valueText);
            ReleaseSRWLockExclusive(&g_defLock);
            return 0;
        }
        int ok = WriteBitsInternalLocked(idx, -1, bv, std::string(), outDiag, outDiagCap);
        ReleaseSRWLockExclusive(&g_defLock);
        return ok;
    }
    if ((d.type == HOI4_DEFINE_FLOAT3 || d.type == HOI4_DEFINE_FLOAT2) && elemIdx < 0 && strchr(valueText, ',') != nullptr) {
        int lim = (d.type == HOI4_DEFINE_FLOAT3) ? 3 : 2;
        double vals[3] = {0, 0, 0};
        const char* cur = valueText;
        int parsed = 0;
        while (parsed < lim && *cur) {
            char* endp = nullptr;
            vals[parsed] = strtod(cur, &endp);
            if (!endp || endp == cur) break;
            ++parsed;
            cur = endp;
            if (*cur == ',') ++cur;
        }
        if (parsed != lim) {
            if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Expected %d comma-separated floats.", lim);
            ReleaseSRWLockExclusive(&g_defLock);
            return 0;
        }
        int okAll = 1;
        for (int k = 0; k < lim && okAll; ++k) {
            uint64_t bits = 0;
            DoubleToBits(d.type, vals[k], bits);
            okAll = WriteBitsInternalLocked(idx, k, bits, std::string(), outDiag, outDiagCap);
        }
        ReleaseSRWLockExclusive(&g_defLock);
        return okAll;
    }
    if (IsArrayLikeType(d.type) && elemIdx < 0) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Define %s.%s is %s (%d items); specify Name[idx].",
            d.group.c_str(), d.key.c_str(), Defines_TypeName(d.type), GetElementCount(d));
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    char* endp = nullptr;
    double dv = strtod(valueText, &endp);
    if (!endp || endp == valueText || *endp != 0 || !isfinite(dv)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Invalid number: %s", valueText);
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    uint64_t bits = 0;
    if (!DoubleToBits(d.type, dv, bits)) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    int ok = WriteBitsInternalLocked(idx, elemIdx, bits, std::string(), outDiag, outDiagCap);
    ReleaseSRWLockExclusive(&g_defLock);
    return ok;
}

int Defines_AddFixed(const char* name, int index, int64_t deltaFixed, int64_t* outNewFixed, char* outDiag, size_t outDiagCap) {
    AcquireSRWLockExclusive(&g_defLock);
    if (!g_initialized) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    size_t idx = 0;
    int elemIdx = index;
    std::string err;
    if (!ResolveDefineLocked(name, index, idx, elemIdx, err)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s", err.c_str());
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    const DefineEntry& d = g_defines[idx];
    if (!IsTypeWritable(d.type) || d.type == HOI4_DEFINE_STRING || d.type == HOI4_DEFINE_BOOL) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Cannot add to %s define %s.%s.", Defines_TypeName(d.type), d.group.c_str(), d.key.c_str());
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    if (IsArrayLikeType(d.type) && elemIdx < 0) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Define %s.%s is %s; specify index.", d.group.c_str(), d.key.c_str(), Defines_TypeName(d.type));
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    uint64_t curBits = 0;
    std::string sv;
    if (!ReadDefineBits(d, elemIdx, curBits, sv)) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    int64_t curFixed = BitsToFixed100k(d.type, curBits);
    int64_t newFixed = curFixed + deltaFixed;
    uint64_t newBits = 0;
    if (!Fixed100kToBits(d.type, newFixed, newBits)) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    int ok = WriteBitsInternalLocked(idx, elemIdx, newBits, std::string(), outDiag, outDiagCap);
    if (ok && outNewFixed) *outNewFixed = BitsToFixed100k(d.type, newBits);
    ReleaseSRWLockExclusive(&g_defLock);
    return ok;
}

int Defines_Reset(const char* name, int index, char* outDiag, size_t outDiagCap) {
    AcquireSRWLockExclusive(&g_defLock);
    if (!g_initialized) {
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    size_t idx = 0;
    int elemIdx = index;
    std::string err;
    if (!ResolveDefineLocked(name, index, idx, elemIdx, err)) {
        if (outDiag && outDiagCap) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s", err.c_str());
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    const DefineEntry& d = g_defines[idx];
    int restored = 0;
    if (IsArrayLikeType(d.type) && elemIdx < 0) {
        for (auto it = g_overrides.begin(); it != g_overrides.end(); ) {
            if (it->second.defineIdx == idx) {
                WriteDefineBits(d, it->second.elemIndex, it->second.origBits, it->second.origStr);
                it = g_overrides.erase(it);
                ++restored;
            } else {
                ++it;
            }
        }
    } else {
        OverrideKey ok = {d.hash64, elemIdx};
        auto it = g_overrides.find(ok);
        if (it != g_overrides.end()) {
            WriteDefineBits(d, elemIdx, it->second.origBits, it->second.origStr);
            g_overrides.erase(it);
            restored = 1;
        }
    }
    if (restored > 0) PersistOverridesToGlobalLocked();
    if (outDiag && outDiagCap) {
        if (restored > 0) _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "Reset %s.%s (%d slot(s) restored).", d.group.c_str(), d.key.c_str(), restored);
        else _snprintf_s(outDiag, outDiagCap, _TRUNCATE, "%s.%s is already at default.", d.group.c_str(), d.key.c_str());
    }
    ReleaseSRWLockExclusive(&g_defLock);
    return 1;
}

int Defines_ResetAll(int* outResetCount) {
    AcquireSRWLockExclusive(&g_defLock);
    if (!g_initialized) {
        if (outResetCount) *outResetCount = 0;
        ReleaseSRWLockExclusive(&g_defLock);
        return 0;
    }
    int n = ResetAllInMemoryLocked();
    PersistOverridesToGlobalLocked();
    if (outResetCount) *outResetCount = n;
    Plugin_Log("[defines] reset_all restored=%d", n);
    ReleaseSRWLockExclusive(&g_defLock);
    return 1;
}

int Defines_Search(const char* keyword, const char* groupFilter, int onlyCold, char* outBuf, size_t outCap, int maxRows) {
    if (!outBuf || outCap < 32) return 0;
    outBuf[0] = 0;
    AcquireSRWLockShared(&g_defLock);
    if (!g_initialized) {
        _snprintf_s(outBuf, outCap, _TRUNCATE, "Defines runtime not initialized.");
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    std::string kw = keyword ? ToUpperAscii(keyword) : "";
    std::string gf = groupFilter ? ToUpperAscii(groupFilter) : "";
    if (maxRows <= 0 || maxRows > 40) maxRows = 25;

    std::string acc;
    int matched = 0, shown = 0;
    for (const auto& d : g_defines) {
        if (onlyCold && d.hotness == HOI4_DEFINE_HOT) continue;
        if (!gf.empty()) {
            std::string dg = ToUpperAscii(d.group);
            if (gf == "UNUSED") { if (d.hotness != HOI4_DEFINE_UNUSED) continue; }
            else if (gf == "STARTUP" || gf == "COLD_STARTUP") { if (d.hotness != HOI4_DEFINE_COLD_STARTUP) continue; }
            else if (gf == "CACHE" || gf == "COLD_CACHE") { if (d.hotness != HOI4_DEFINE_COLD_CACHE) continue; }
            else if (dg.find(gf) == std::string::npos) continue;
        }
        if (!kw.empty() && d.upperCanonical.find(kw) == std::string::npos) continue;
        ++matched;
        if (shown < maxRows) {
            char valStr[64] = "";
            if (IsArrayLikeType(d.type)) {
                FormatArraySummary(d, valStr, sizeof(valStr));
            } else {
                uint64_t bits = 0;
                std::string sv;
                if (ReadDefineBits(d, -1, bits, sv)) FormatDefineValue(d, -1, bits, sv, valStr, sizeof(valStr));
                else strcpy_s(valStr, sizeof(valStr), "<complex>");
            }
            char line[256];
            _snprintf_s(line, sizeof(line), _TRUNCATE, "%s.%s = %s (%s, %s, xrefs=%u)\n",
                d.group.c_str(), d.key.c_str(), valStr, Defines_TypeName(d.type), Defines_HotnessName(d.hotness), d.xrefCount);
            if (acc.size() + strlen(line) + 64 < outCap) {
                acc += line;
                ++shown;
            }
        }
    }
    char hdr[128];
    _snprintf_s(hdr, sizeof(hdr), _TRUNCATE, "Matched %d define(s) (showing %d):\n", matched, shown);
    std::string full = std::string(hdr) + acc;
    _snprintf_s(outBuf, outCap, _TRUNCATE, "%s", full.c_str());
    ReleaseSRWLockShared(&g_defLock);
    return matched;
}

int Defines_ExportColdReport(const char* optionalPath, uint32_t* outColdCount, char* outActualPath, size_t outActualCap) {
    AcquireSRWLockShared(&g_defLock);
    if (!g_initialized) {
        ReleaseSRWLockShared(&g_defLock);
        return 0;
    }
    std::string actual;
    bool ok = WriteColdReportFilesLocked(optionalPath, outColdCount, actual);
    if (ok && outActualPath && outActualCap) {
        _snprintf_s(outActualPath, outActualCap, _TRUNCATE, "%s", actual.c_str());
    }
    ReleaseSRWLockShared(&g_defLock);
    return ok ? 1 : 0;
}

}
