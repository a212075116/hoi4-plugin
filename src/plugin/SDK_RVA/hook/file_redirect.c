#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <string.h>
#include <stdio.h>

#include "carrier.h"
#include "console_cmd.h"
#include "file_redirect.h"

#include "../common/plugin_log.h"

typedef HANDLE (WINAPI *CreateFileWFn)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                       DWORD, DWORD, HANDLE);
typedef HANDLE (WINAPI *CreateFileAFn)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                       DWORD, DWORD, HANDLE);
typedef BOOL   (WINAPI *CreateDirectoryWFn)(LPCWSTR, LPSECURITY_ATTRIBUTES);
typedef BOOL   (WINAPI *CreateDirectoryAFn)(LPCSTR, LPSECURITY_ATTRIBUTES);

static CreateFileWFn      g_origCreateFileW = NULL;
static CreateFileAFn      g_origCreateFileA = NULL;
static CreateDirectoryWFn g_origCreateDirW  = NULL;
static CreateDirectoryAFn g_origCreateDirA  = NULL;
static volatile LONG      g_hookInstalled = 0;
static volatile LONG      g_redirectEnabled = 1;
static char               g_gameRootPath[CRASHPATH_MAX];
static char               g_redirectSourcePrefix[CRASHPATH_MAX];
static volatile LONG      g_redirectHitCount = 0;

typedef struct RedirectIatSlot {
    void** slot;
    void* original;
    DWORD protection;
    int needsRestore;
} RedirectIatSlot;

static RedirectIatSlot g_redirectSlots[4];
static SRWLOCK g_redirectInstallLock = SRWLOCK_INIT;

static unsigned char* FileRedirect_GetModuleBase(void)
{
    return (unsigned char*)GetModuleHandleA(NULL);
}

static void NormalizeSlashes(char* s)
{
    while (*s != 0) {
        if (*s == '/') *s = '\\';
        ++s;
    }
}

static void TrimSlash(char* s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\\' || s[n - 1] == '/')) { s[n - 1] = 0; --n; }
}

static void WideToAnsi(const WCHAR* w, char* out, int cap)
{
    int n = WideCharToMultiByte(CP_ACP, 0, w, -1, out, cap - 1, NULL, NULL);
    if (n <= 0) { out[0] = 0; return; }
    out[cap - 1] = 0;
}

static int StartsWithNoCase(const char* s, const char* prefix)
{
    size_t i = 0;
    while (prefix[i] != 0) {
        char a = s[i];
        char b = prefix[i];
        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
        if (a != b) return 0;
        ++i;
    }
    return 1;
}

static WCHAR              g_gameRootPathW[CRASHPATH_MAX];
static WCHAR              g_redirectSourcePrefixW[CRASHPATH_MAX];
static size_t             g_redirectSourcePrefixWLen = 0;
static volatile LONG      g_widePathsReady = 0;

static void NormalizeSlashesW(WCHAR* s)
{
    while (*s != 0) {
        if (*s == L'/') *s = L'\\';
        ++s;
    }
}

static void TrimSlashW(WCHAR* s)
{
    size_t n = wcslen(s);
    while (n > 0 && (s[n - 1] == L'\\' || s[n - 1] == L'/')) { s[n - 1] = 0; --n; }
}

static int StartsWithNoCasePathW(const WCHAR* s, const WCHAR* prefix)
{
    size_t i = 0;
    while (prefix[i] != 0) {
        WCHAR a = s[i];
        WCHAR b = prefix[i];
        if (a == L'/') a = L'\\';
        if (b == L'/') b = L'\\';
        if (a >= L'A' && a <= L'Z') a = (WCHAR)(a - L'A' + L'a');
        if (b >= L'A' && b <= L'Z') b = (WCHAR)(b - L'A' + L'a');
        if (a != b) return 0;
        ++i;
    }
    return 1;
}

static void BuildWidePaths(void)
{
    WCHAR docs[CRASHPATH_MAX];
    DWORD length;
    WCHAR* slash;
    g_gameRootPathW[0] = 0;
    g_redirectSourcePrefixW[0] = 0;
    g_redirectSourcePrefixWLen = 0;
    length = GetModuleFileNameW(NULL, g_gameRootPathW, CRASHPATH_MAX);
    if (length > 0 && length < CRASHPATH_MAX) {
        slash = wcsrchr(g_gameRootPathW, L'\\');
        if (slash == NULL) slash = wcsrchr(g_gameRootPathW, L'/');
        if (slash != NULL) *slash = 0;
        NormalizeSlashesW(g_gameRootPathW);
        TrimSlashW(g_gameRootPathW);
    } else {
        g_gameRootPathW[0] = 0;
    }
    docs[0] = 0;
    if (FAILED(SHGetFolderPathW(NULL, 0x0005, NULL, 0, docs))) {
        docs[0] = 0;
    }
    if (docs[0] == 0) {
        DWORD n = GetEnvironmentVariableW(L"USERPROFILE", docs, CRASHPATH_MAX);
        if (n == 0 || n >= CRASHPATH_MAX) docs[0] = 0;
        if (docs[0] != 0 && wcsncat_s(docs, CRASHPATH_MAX, L"\\Documents", _TRUNCATE) != 0) docs[0] = 0;
    }
    if (docs[0] != 0 && wcsncat_s(docs, CRASHPATH_MAX, L"\\Paradox Interactive\\Hearts of Iron IV\\crashes", _TRUNCATE) == 0) {
        NormalizeSlashesW(docs);
        TrimSlashW(docs);
        if (wcsncpy_s(g_redirectSourcePrefixW, CRASHPATH_MAX, docs, _TRUNCATE) == 0) {
            g_redirectSourcePrefixWLen = wcslen(g_redirectSourcePrefixW);
        }
    }
    InterlockedExchange(&g_widePathsReady, (g_redirectSourcePrefixWLen > 0 && g_gameRootPathW[0] != 0) ? 1 : 0);
}

static void BuildSourcePrefix(void)
{
    char docs[CRASHPATH_MAX];
    WCHAR wbuf[CRASHPATH_MAX];
    BuildWidePaths();
    docs[0] = 0;
    if (SUCCEEDED(SHGetFolderPathW(NULL, 0x0005, NULL, 0, wbuf))) {
        WideToAnsi(wbuf, docs, CRASHPATH_MAX);
    }
    if (docs[0] == 0) {
        DWORD n = GetEnvironmentVariableA("USERPROFILE", docs, CRASHPATH_MAX);
        if (n == 0 || n >= CRASHPATH_MAX) docs[0] = 0;
        if (docs[0] != 0 && strncat_s(docs, CRASHPATH_MAX, "\\Documents", _TRUNCATE) != 0) docs[0] = 0;
    }
    if (docs[0] == 0) return;
    if (strncat_s(docs, CRASHPATH_MAX, "\\Paradox Interactive\\Hearts of Iron IV\\crashes", _TRUNCATE) != 0) return;
    NormalizeSlashes(docs);
    TrimSlash(docs);
    strncpy_s(g_redirectSourcePrefix, CRASHPATH_MAX, docs, _TRUNCATE);
}

static int RedirectA(const char* name, char* out, int cap, int* didRedirect)
{
    char ansi[CRASHPATH_MAX];
    const char* rest;

    if (didRedirect != NULL) *didRedirect = 0;
    if (name == NULL || out == NULL || cap <= 0) return 0;
    if (g_redirectEnabled == 0) return 0;
    if (InterlockedCompareExchange(&g_hookInstalled, 0, 0) == 0) return 0;
    if (g_redirectSourcePrefix[0] == 0 || g_gameRootPath[0] == 0) return 0;

    if (strncpy_s(ansi, CRASHPATH_MAX, name, _TRUNCATE) != 0) return 0;
    NormalizeSlashes(ansi);
    if (!StartsWithNoCase(ansi, g_redirectSourcePrefix)) return 0;

    rest = ansi + strlen(g_redirectSourcePrefix);
    if (*rest != '\\') return 0;
    ++rest;
    if (*rest == 0) return 0;

    out[0] = 0;
    if (strncat_s(out, (size_t)cap, g_gameRootPath, _TRUNCATE) != 0) return 0;
    if (strncat_s(out, (size_t)cap, "\\crashes\\", _TRUNCATE) != 0) return 0;
    if (strncat_s(out, (size_t)cap, rest, _TRUNCATE) != 0) return 0;
    if (didRedirect != NULL) *didRedirect = 1;
    return 1;
}

static void WideToUtf8(const WCHAR* w, char* out, int cap)
{
    int n;
    if (out == NULL || cap <= 0) return;
    out[0] = 0;
    if (w == NULL) return;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    if (n <= 0) out[0] = 0;
    else out[cap - 1] = 0;
}

static int Redirect(const WCHAR* name, WCHAR* out, int cap, int* didRedirect)
{
    const WCHAR* rest;
    if (didRedirect != NULL) *didRedirect = 0;
    if (name == NULL || out == NULL || cap <= 0) return 0;
    if (InterlockedCompareExchange(&g_redirectEnabled, 0, 0) == 0) return 0;
    if (InterlockedCompareExchange(&g_hookInstalled, 0, 0) == 0) return 0;
    if (InterlockedCompareExchange(&g_widePathsReady, 0, 0) == 0) return 0;
    if (g_redirectSourcePrefixWLen == 0 || g_gameRootPathW[0] == 0) return 0;
    if (!StartsWithNoCasePathW(name, g_redirectSourcePrefixW)) return 0;
    rest = name + g_redirectSourcePrefixWLen;
    if (*rest != L'\\' && *rest != L'/') return 0;
    ++rest;
    if (*rest == 0) return 0;
    out[0] = 0;
    if (wcsncat_s(out, (size_t)cap, g_gameRootPathW, _TRUNCATE) != 0) return 0;
    if (wcsncat_s(out, (size_t)cap, L"\\crashes\\", _TRUNCATE) != 0) return 0;
    if (wcsncat_s(out, (size_t)cap, rest, _TRUNCATE) != 0) return 0;
    NormalizeSlashesW(out);
    if (didRedirect != NULL) *didRedirect = 1;
    return 1;
}

static HANDLE WINAPI Hook_CreateFileW(LPCWSTR name, DWORD access, DWORD share,
                                      LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                      DWORD flags, HANDLE tmpl)
{
    WCHAR mapped[CRASHPATH_MAX];
    int did = 0;
    if (name != NULL && Redirect(name, mapped, CRASHPATH_MAX, &did) && did) {
        char utf8[CRASHPATH_MAX * 2];
        LONG hit = InterlockedIncrement(&g_redirectHitCount);
        WideToUtf8(mapped, utf8, sizeof(utf8));
        Plugin_Log("[redir] CreateFileW #%ld -> %s", hit, utf8);
        return g_origCreateFileW(mapped, access, share, sa, disp, flags, tmpl);
    }
    return g_origCreateFileW(name, access, share, sa, disp, flags, tmpl);
}

static HANDLE WINAPI Hook_CreateFileA(LPCSTR name, DWORD access, DWORD share,
                                      LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                      DWORD flags, HANDLE tmpl)
{
    char built[CRASHPATH_MAX * 2];
    int did = 0;
    if (RedirectA(name, built, CRASHPATH_MAX * 2, &did) && did) {
        LONG hit = InterlockedIncrement(&g_redirectHitCount);
        Plugin_Log("[redir] CreateFileA #%ld -> %s", hit, built);
        return g_origCreateFileA(built, access, share, sa, disp, flags, tmpl);
    }
    return g_origCreateFileA(name, access, share, sa, disp, flags, tmpl);
}

static BOOL WINAPI Hook_CreateDirectoryW(LPCWSTR name, LPSECURITY_ATTRIBUTES sa)
{
    WCHAR mapped[CRASHPATH_MAX];
    int did = 0;
    if (name != NULL && Redirect(name, mapped, CRASHPATH_MAX, &did) && did) {
        char utf8[CRASHPATH_MAX * 2];
        LONG hit = InterlockedIncrement(&g_redirectHitCount);
        WideToUtf8(mapped, utf8, sizeof(utf8));
        Plugin_Log("[redir] CreateDirectoryW #%ld -> %s", hit, utf8);
        return g_origCreateDirW(mapped, sa);
    }
    return g_origCreateDirW(name, sa);
}

static BOOL WINAPI Hook_CreateDirectoryA(LPCSTR name, LPSECURITY_ATTRIBUTES sa)
{
    char built[CRASHPATH_MAX * 2];
    int did = 0;
    if (RedirectA(name, built, CRASHPATH_MAX * 2, &did) && did) {
        LONG hit = InterlockedIncrement(&g_redirectHitCount);
        Plugin_Log("[redir] CreateDirectoryA #%ld -> %s", hit, built);
        return g_origCreateDirA(built, sa);
    }
    return g_origCreateDirA(name, sa);
}

static void** FindIatSlot(const char* moduleName, const char* funcName)
{
    unsigned char* img = FileRedirect_GetModuleBase();
    IMAGE_DOS_HEADER* dos;
    IMAGE_NT_HEADERS* nt;
    IMAGE_IMPORT_DESCRIPTOR* imp;
    DWORD impRva;

    if (img == NULL) return NULL;
    dos = (IMAGE_DOS_HEADER*)img;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    nt = (IMAGE_NT_HEADERS*)(img + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return NULL;

    impRva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    if (impRva == 0) return NULL;
    imp = (IMAGE_IMPORT_DESCRIPTOR*)(img + impRva);

    while (imp->Name != 0) {
        const char* dll = (const char*)(img + imp->Name);
        if (StartsWithNoCase(dll, moduleName)) {
            IMAGE_THUNK_DATA* oft = (IMAGE_THUNK_DATA*)(img + imp->OriginalFirstThunk);
            IMAGE_THUNK_DATA* ft  = (IMAGE_THUNK_DATA*)(img + imp->FirstThunk);
            int i = 0;
            if (imp->OriginalFirstThunk == 0) { ++imp; continue; }
            while (oft[i].u1.AddressOfData != 0) {
                if ((oft[i].u1.Ordinal & IMAGE_ORDINAL_FLAG64) == 0) {
                    IMAGE_IMPORT_BY_NAME* ibn =
                        (IMAGE_IMPORT_BY_NAME*)(img + oft[i].u1.AddressOfData);
                    if (strcmp((const char*)ibn->Name, funcName) == 0) {
                        return (void**)&ft[i].u1.Function;
                    }
                }
                ++i;
            }
        }
        ++imp;
    }
    return NULL;
}

static int PatchSlot(RedirectIatSlot* binding, void* fn)
{
    DWORD ignored;
    int exchanged;
    if (!VirtualProtect(binding->slot, sizeof(void*), PAGE_READWRITE, &binding->protection)) return 0;
    binding->needsRestore = 1;
    exchanged = InterlockedCompareExchangePointer((PVOID volatile*)binding->slot, fn, binding->original) == binding->original;
    if (VirtualProtect(binding->slot, sizeof(void*), binding->protection, &ignored)) binding->needsRestore = 0;
    else Plugin_Log("[redir] slot protection restore failed slot=%p error=%lu", binding->slot, GetLastError());
    return exchanged && !binding->needsRestore;
}

static int EnsureRedirectSlot(RedirectIatSlot* binding, void** slot, void* fn, void** original)
{
    void* current;
    DWORD ignored;
    if (slot == NULL) return 1;
    current = *(void* volatile*)slot;
    if (binding->slot == NULL) {
        if (current == NULL || current == fn) return 0;
        binding->slot = slot;
        binding->original = current;
        *original = current;
    }
    if (binding->slot != slot || (current != binding->original && current != fn)) {
        Plugin_Log("[redir] slot ownership changed slot=%p; not overwritten", slot);
        return 0;
    }
    if (binding->needsRestore) {
        if (!VirtualProtect(slot, sizeof(void*), binding->protection, &ignored)) return 0;
        binding->needsRestore = 0;
    }
    if (current == fn) return 1;
    return PatchSlot(binding, fn);
}

static int InstallRedirectSlots(void)
{
    void** s1;
    void** s2;
    void** s3;
    void** s4;
    if (g_gameRootPath[0] == 0 || g_redirectSourcePrefix[0] == 0) {
        GetModuleFileNameA(NULL, g_gameRootPath, CRASHPATH_MAX);
        {
            char* p = g_gameRootPath + strlen(g_gameRootPath);
            while (p > g_gameRootPath && *p != '\\' && *p != '/') --p;
            *p = 0;
        }
        NormalizeSlashes(g_gameRootPath);
        TrimSlash(g_gameRootPath);

        BuildSourcePrefix();
        Plugin_Log("[redir] gameRoot=[%s]", g_gameRootPath);
        Plugin_Log("[redir] sourcePrefix=[%s]", g_redirectSourcePrefix);
    }
    if (g_redirectSourcePrefix[0] == 0) {
        Plugin_Log("[redir] cannot build source prefix, abort");
        return 0;
    }

    s1 = FindIatSlot("kernel32.dll", "CreateFileW");
    s2 = FindIatSlot("kernel32.dll", "CreateFileA");
    s3 = FindIatSlot("kernel32.dll", "CreateDirectoryW");
    s4 = FindIatSlot("kernel32.dll", "CreateDirectoryA");
    if (s1 == NULL || s3 == NULL) {
        Plugin_Log("[redir] needed IAT slots missing (w=%p dw=%p)", (void*)s1, (void*)s3);
        return 0;
    }

    if (!EnsureRedirectSlot(&g_redirectSlots[0], s1, (void*)Hook_CreateFileW, (void**)&g_origCreateFileW)
        || !EnsureRedirectSlot(&g_redirectSlots[2], s3, (void*)Hook_CreateDirectoryW, (void**)&g_origCreateDirW)
        || !EnsureRedirectSlot(&g_redirectSlots[1], s2, (void*)Hook_CreateFileA, (void**)&g_origCreateFileA)
        || !EnsureRedirectSlot(&g_redirectSlots[3], s4, (void*)Hook_CreateDirectoryA, (void**)&g_origCreateDirA)) {
        Plugin_Log("[redir] installation incomplete; owned slots retained for safe retry");
        return 0;
    }

    Plugin_Log("[redir] installed  W=%p A=%p DW=%p DA=%p",
               (void*)s1, (void*)s2, (void*)s3, (void*)s4);
    return 1;
}

int FileRedirect_Install(void)
{
    int result;
    AcquireSRWLockExclusive(&g_redirectInstallLock);
    result = InstallRedirectSlots();
    InterlockedExchange(&g_hookInstalled, result);
    ReleaseSRWLockExclusive(&g_redirectInstallLock);
    return result;
}

int FileRedirect_Installed(void) { return (int)InterlockedCompareExchange(&g_hookInstalled, 0, 0); }
const char* FileRedirect_GameRoot(void) { return g_gameRootPath; }
const char* FileRedirect_SourcePrefix(void) { return g_redirectSourcePrefix; }
void FileRedirect_SetEnabled(int on) { InterlockedExchange(&g_redirectEnabled, on ? 1 : 0); }
int FileRedirect_Enabled(void) { return (int)InterlockedCompareExchange(&g_redirectEnabled, 0, 0); }
