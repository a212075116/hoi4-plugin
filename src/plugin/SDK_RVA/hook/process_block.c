#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>

#include "process_block.h"
#include "inline_hook.h"
#include "hook_guard.h"

#include "../common/plugin_log.h"

__declspec(thread) int g_hookReentry = 0;

typedef BOOL (WINAPI *CreateProcessAFn)(LPCSTR, LPSTR, LPSECURITY_ATTRIBUTES,
                                        LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID,
                                        LPCSTR, LPSTARTUPINFOA, LPPROCESS_INFORMATION);
typedef BOOL (WINAPI *CreateProcessWFn)(LPCWSTR, LPWSTR, LPSECURITY_ATTRIBUTES,
                                        LPSECURITY_ATTRIBUTES, BOOL, DWORD, LPVOID,
                                        LPCWSTR, LPSTARTUPINFOW, LPPROCESS_INFORMATION);

static CreateProcessAFn g_originalCreateProcessA = NULL;
static CreateProcessWFn g_originalCreateProcessW = NULL;
static int g_hookInstalled = 0;
static volatile LONG g_blockingEnabled = 1;
static volatile LONG g_blockedProcessCount = 0;
static SRWLOCK g_procBlockLock = SRWLOCK_INIT;

static int ProcBlock_CharsEqualIgnoreCase(char a, char b)
{
    if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
    if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
    return a == b;
}

static int ContainsNoCaseA(const char* hay, const char* needle)
{
    size_t i;
    if (hay == NULL || needle == NULL) return 0;
    if (needle[0] == 0) return 1;
    for (i = 0; hay[i] != 0; ++i) {
        size_t j = 0;
        while (needle[j] != 0 && hay[i + j] != 0 && ProcBlock_CharsEqualIgnoreCase(hay[i + j], needle[j])) ++j;
        if (needle[j] == 0) return 1;
    }
    return 0;
}

static int ContainsNoCaseW(const WCHAR* hay, const WCHAR* needle)
{
    size_t i;
    if (hay == NULL || needle == NULL) return 0;
    if (needle[0] == 0) return 1;
    for (i = 0; hay[i] != 0; ++i) {
        size_t j = 0;
        while (needle[j] != 0 && hay[i + j] != 0) {
            WCHAR a = hay[i + j];
            WCHAR b = needle[j];
            if (a >= 'A' && a <= 'Z') a = (WCHAR)(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = (WCHAR)(b - 'A' + 'a');
            if (a != b) break;
            ++j;
        }
        if (needle[j] == 0) return 1;
    }
    return 0;
}

static int ShouldBlockA(const char* app, const char* cmd)
{
    int hasNotepad = ContainsNoCaseA(app, "notepad") || ContainsNoCaseA(cmd, "notepad");
    int hasLog = ContainsNoCaseA(app, ".log") || ContainsNoCaseA(cmd, ".log");
    return hasNotepad && hasLog;
}

static int ShouldBlockW(const WCHAR* app, const WCHAR* cmd)
{
    int hasNotepad = ContainsNoCaseW(app, L"notepad") || ContainsNoCaseW(cmd, L"notepad");
    int hasLog = ContainsNoCaseW(app, L".log") || ContainsNoCaseW(cmd, L".log");
    return hasNotepad && hasLog;
}

static void ClearProcessInfo(LPPROCESS_INFORMATION pi)
{
    if (pi == NULL) return;
    pi->hProcess = NULL;
    pi->hThread = NULL;
    pi->dwProcessId = 0;
    pi->dwThreadId = 0;
}

static BOOL WINAPI Hook_CreateProcessA(LPCSTR app, LPSTR cmd, LPSECURITY_ATTRIBUTES pa,
                                       LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags,
                                       LPVOID env, LPCSTR cwd, LPSTARTUPINFOA si,
                                       LPPROCESS_INFORMATION pi)
{
    int hit;
    if (g_hookReentry > 0) {
        return g_originalCreateProcessA(app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
    }
    ++g_hookReentry;
    hit = (InterlockedCompareExchange(&g_blockingEnabled, 0, 0) && ShouldBlockA(app, cmd));
    if (hit) {
        LONG blocked = InterlockedIncrement(&g_blockedProcessCount);
        Plugin_Log("[pblock] blocked #%ld A: %s", blocked, cmd != NULL ? cmd : "(null)");
        ClearProcessInfo(pi);
        SetLastError(ERROR_ACCESS_DENIED);
    }
    --g_hookReentry;
    if (hit) return FALSE;
    return g_originalCreateProcessA(app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
}

static BOOL WINAPI Hook_CreateProcessW(LPCWSTR app, LPWSTR cmd, LPSECURITY_ATTRIBUTES pa,
                                       LPSECURITY_ATTRIBUTES ta, BOOL inherit, DWORD flags,
                                       LPVOID env, LPCWSTR cwd, LPSTARTUPINFOW si,
                                       LPPROCESS_INFORMATION pi)
{
    int hit;
    if (g_hookReentry > 0) {
        return g_originalCreateProcessW(app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
    }
    ++g_hookReentry;
    hit = (InterlockedCompareExchange(&g_blockingEnabled, 0, 0) && ShouldBlockW(app, cmd));
    if (hit) {
        LONG blocked = InterlockedIncrement(&g_blockedProcessCount);
        Plugin_Log("[pblock] blocked #%ld W", blocked);
        ClearProcessInfo(pi);
        SetLastError(ERROR_ACCESS_DENIED);
    }
    --g_hookReentry;
    if (hit) return FALSE;
    return g_originalCreateProcessW(app, cmd, pa, ta, inherit, flags, env, cwd, si, pi);
}

static void* ApiTarget(const WCHAR* module, const char* name)
{
    HMODULE hm = GetModuleHandleW(module);
    if (hm == NULL) return NULL;
    return (void*)GetProcAddress(hm, name);
}

int ProcBlock_Install(void)
{
    void* t1;
    void* t2;
    AcquireSRWLockExclusive(&g_procBlockLock);
    if (g_hookInstalled) {
        ReleaseSRWLockExclusive(&g_procBlockLock);
        return 1;
    }

    t1 = ApiTarget(L"kernel32.dll", "CreateProcessA");
    t2 = ApiTarget(L"kernel32.dll", "CreateProcessW");
    if (t1 == NULL && t2 == NULL) {
        ReleaseSRWLockExclusive(&g_procBlockLock);
        Plugin_Log("[pblock] no CreateProcess found");
        return 0;
    }

    if (t1 != NULL && g_originalCreateProcessA == NULL) {
        if (!InlineHook_InstallInto(t1, (void*)Hook_CreateProcessA, (void**)&g_originalCreateProcessA))
            g_originalCreateProcessA = NULL;
    }
    if (t2 != NULL && g_originalCreateProcessW == NULL) {
        if (!InlineHook_InstallInto(t2, (void*)Hook_CreateProcessW, (void**)&g_originalCreateProcessW))
            g_originalCreateProcessW = NULL;
    }
    if (g_originalCreateProcessA == NULL && g_originalCreateProcessW == NULL) {
        ReleaseSRWLockExclusive(&g_procBlockLock);
        Plugin_Log("[pblock] install failed");
        return 0;
    }

    g_hookInstalled = 1;
    ReleaseSRWLockExclusive(&g_procBlockLock);
    Plugin_Log("[pblock] installed via MinHook A=%p W=%p origA=%p origW=%p",
               t1, t2, (void*)g_originalCreateProcessA, (void*)g_originalCreateProcessW);
    return 1;
}

int ProcBlock_Installed(void) { return g_hookInstalled; }
int ProcBlock_Complete(void) { return g_hookInstalled && g_originalCreateProcessA != NULL && g_originalCreateProcessW != NULL; }
int ProcBlock_BlockedCount(void) { return (int)InterlockedCompareExchange(&g_blockedProcessCount, 0, 0); }
void ProcBlock_SetEnabled(int on) { InterlockedExchange(&g_blockingEnabled, on ? 1 : 0); }
int ProcBlock_Enabled(void) { return (int)InterlockedCompareExchange(&g_blockingEnabled, 0, 0); }
