#include "console_gui.h"
#include "completion.h"
#include "protocol.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <richedit.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <algorithm>
#include <deque>
#include <mutex>
#include <thread>

namespace ConsoleGui {
namespace {

constexpr wchar_t kWndClass[] = L"Hoi4ExternalDebugConsoleWnd";
constexpr wchar_t kDefaultAppId[] = L"ParadoxInteractive.HeartsOfIronIV";
constexpr int kIdLogEdit = 101;
constexpr int kIdInputEdit = 102;
constexpr int kIdStatusLabel = 103;
constexpr int kIdPromptLabel = 104;
constexpr COLORREF kBgMain = RGB(20, 23, 29);
constexpr COLORREF kBgPanel = RGB(28, 33, 42);
constexpr COLORREF kBgInput = RGB(34, 40, 52);
constexpr COLORREF kFgNormal = RGB(220, 227, 236);
constexpr COLORREF kFgMuted = RGB(144, 156, 174);
constexpr COLORREF kFgPrompt = RGB(92, 230, 138);
constexpr size_t kMaxLogChars = 480000;
constexpr size_t kTrimLogChars = 120000;

struct PendingItem {
    bool isClear = false;
    std::wstring text;
};

struct CompletionPacket {
    uint64_t revision = 0;
    std::wstring edit;
    size_t cursor = 0, begin = 0, end = 0;
    std::string prefix, error;
    std::vector<std::string> names;
};

struct GuiState {
    HWND hwnd = nullptr;
    HWND logEdit = nullptr;
    HWND inputEdit = nullptr;
    HWND statusLabel = nullptr;
    HWND promptLabel = nullptr;
    WNDPROC origInputProc = nullptr;
    HFONT fontMono = nullptr;
    HFONT fontUi = nullptr;
    HBRUSH brushMain = nullptr;
    HBRUSH brushPanel = nullptr;
    HBRUSH brushInput = nullptr;
    HICON iconBig = nullptr;
    HICON iconSmall = nullptr;
    Config cfg;
    Callbacks cb;
    std::mutex queueLock;
    std::deque<PendingItem> pendingLines;
    std::mutex compLock;
    bool compPending = false;
    bool compReady = false;
    uint64_t editRevision = 0;
    CompletionPacket compPacket;
    std::deque<std::wstring> history;
    size_t histIndex = 0;
    bool closing = false;
};

GuiState* g_state = nullptr;
std::mutex g_stateLock;

std::string Utf8(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    if (n) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    if (n) MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    for (auto& c : w) if ((c < 32 && c != L'\t') || c == 127) c = L' ';
    return w;
}

struct FindGameCtx {
    DWORD pid;
    HWND found;
};

BOOL CALLBACK EnumGameHwnd(HWND w, LPARAM lparam) {
    auto* ctx = (FindGameCtx*)lparam;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    RECT r = {};
    if (pid == ctx->pid && !GetWindow(w, GW_OWNER) && IsWindowVisible(w) &&
        (IsIconic(w) || (GetWindowRect(w, &r) && (r.right - r.left) >= 320 && (r.bottom - r.top) >= 200))) {
        ctx->found = w;
        return FALSE;
    }
    return TRUE;
}

HWND FindGameWindow(DWORD gamePid) {
    FindGameCtx ctx = {gamePid, nullptr};
    EnumWindows(EnumGameHwnd, (LPARAM)&ctx);
    return ctx.found;
}

std::wstring ReadWindowAppId(HWND hwnd) {
    std::wstring result;
    if (!hwnd) return result;
    IPropertyStore* store = nullptr;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) || !store) return result;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0]) {
        result = pv.pwszVal;
    }
    PropVariantClear(&pv);
    store->Release();
    return result;
}

void SetPropString(IPropertyStore* store, const PROPERTYKEY& key, const std::wstring& value) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    size_t bytes = (value.size() + 1) * sizeof(wchar_t);
    pv.pwszVal = (LPWSTR)CoTaskMemAlloc(bytes);
    if (pv.pwszVal) {
        memcpy(pv.pwszVal, value.c_str(), bytes);
        pv.vt = VT_LPWSTR;
        store->SetValue(key, pv);
    }
    PropVariantClear(&pv);
}

void ApplyWindowTaskbarProps(HWND hwnd, const std::wstring& appId, const std::wstring& gameExePath) {
    if (!hwnd || appId.empty()) return;
    IPropertyStore* store = nullptr;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) || !store) return;
    SetPropString(store, PKEY_AppUserModel_ID, appId);
    if (!gameExePath.empty()) {
        SetPropString(store, PKEY_AppUserModel_RelaunchCommand, L"\"" + gameExePath + L"\"");
        SetPropString(store, PKEY_AppUserModel_RelaunchIconResource, gameExePath + L",0");
        SetPropString(store, PKEY_AppUserModel_RelaunchDisplayNameResource, L"Hearts of Iron IV");
    }
    store->Commit();
    store->Release();
}

void EnableDarkTitleBar(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
}

bool IsScrolledNearBottom(HWND edit) {
    SCROLLINFO si = {};
    si.cbSize = sizeof(si);
    si.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
    if (!GetScrollInfo(edit, SB_VERT, &si)) return true;
    return (si.nPos + (int)si.nPage + 24) >= si.nMax;
}

void AppendColoredLine(GuiState* st, const std::wstring& line) {
    if (!st || !st->logEdit) return;
    bool stick = IsScrolledNearBottom(st->logEdit);
    CHARRANGE oldSel = {};
    SendMessageW(st->logEdit, EM_EXGETSEL, 0, (LPARAM)&oldSel);
    POINT oldScroll = {};
    SendMessageW(st->logEdit, EM_GETSCROLLPOS, 0, (LPARAM)&oldScroll);
    SendMessageW(st->logEdit, WM_SETREDRAW, FALSE, 0);

    GETTEXTLENGTHEX gtl = {GTL_NUMCHARS, 1200};
    LRESULT total = SendMessageW(st->logEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    if (total > (LRESULT)kMaxLogChars) {
        CHARRANGE trimRange = {0, (LONG)kTrimLogChars};
        SendMessageW(st->logEdit, EM_EXSETSEL, 0, (LPARAM)&trimRange);
        SendMessageW(st->logEdit, EM_REPLACESEL, FALSE, (LPARAM)L"");
        total = SendMessageW(st->logEdit, EM_GETTEXTLENGTHEX, (WPARAM)&gtl, 0);
    }

    CHARRANGE endRange = {(LONG)total, (LONG)total};
    SendMessageW(st->logEdit, EM_EXSETSEL, 0, (LPARAM)&endRange);
    CHARFORMAT2W cf = {};
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR;
    cf.crTextColor = LineRgb(line);
    SendMessageW(st->logEdit, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);

    std::wstring payload = line + L"\r\n";
    SendMessageW(st->logEdit, EM_REPLACESEL, FALSE, (LPARAM)payload.c_str());

    if (stick) {
        SendMessageW(st->logEdit, WM_VSCROLL, SB_BOTTOM, 0);
    } else {
        SendMessageW(st->logEdit, EM_EXSETSEL, 0, (LPARAM)&oldSel);
        SendMessageW(st->logEdit, EM_SETSCROLLPOS, 0, (LPARAM)&oldScroll);
    }
    SendMessageW(st->logEdit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(st->logEdit, nullptr, FALSE);
}

void FlushQueue(GuiState* st) {
    std::deque<PendingItem> batch;
    {
        std::lock_guard<std::mutex> lock(st->queueLock);
        batch.swap(st->pendingLines);
    }
    for (const auto& item : batch) {
        if (item.isClear) {
            SetWindowTextW(st->logEdit, L"");
        } else {
            AppendColoredLine(st, item.text);
        }
    }
}

void LayoutControls(GuiState* st, int w, int h) {
    if (!st || w < 100 || h < 100) return;
    int topH = 26;
    int botH = 34;
    int pad = 8;
    int logH = (std::max)(40, h - topH - botH - pad * 2);
    MoveWindow(st->statusLabel, pad, 4, w - pad * 2, topH - 4, TRUE);
    MoveWindow(st->logEdit, pad, topH, w - pad * 2, logH, TRUE);
    int inputY = topH + logH + pad;
    MoveWindow(st->promptLabel, pad, inputY + 4, 20, botH - 10, TRUE);
    MoveWindow(st->inputEdit, pad + 22, inputY + 2, (std::max)(60, w - pad * 2 - 22), botH - 8, TRUE);
}

void StartTabCompletion(GuiState* st) {
    if (!st || !st->inputEdit || !st->cb.completePrefix) return;
    if (st->cfg.readOnly) {
        AppendColoredLine(st, L"[warning] Completion unavailable: read-only viewer.");
        return;
    }
    int len = GetWindowTextLengthW(st->inputEdit);
    std::wstring edit((size_t)len, L'\0');
    if (len > 0) GetWindowTextW(st->inputEdit, &edit[0], len + 1);
    DWORD selStart = 0, selEnd = 0;
    SendMessageW(st->inputEdit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    size_t cursor = selEnd <= edit.size() ? (size_t)selEnd : edit.size();
    size_t begin = 0, end = 0;
    std::string prefix;
    if (!Completion::Token(edit, cursor, begin, end, prefix)) return;

    uint64_t rev = 0;
    {
        std::lock_guard<std::mutex> lock(st->compLock);
        if (st->compPending) return;
        st->compPending = true;
        rev = st->editRevision;
        st->compPacket = {};
        st->compPacket.revision = rev;
        st->compPacket.edit = edit;
        st->compPacket.cursor = cursor;
        st->compPacket.begin = begin;
        st->compPacket.end = end;
        st->compPacket.prefix = prefix;
    }

    auto completeFn = st->cb.completePrefix;
    HWND targetHwnd = st->hwnd;
    std::thread([st, completeFn, targetHwnd, prefix, rev]() {
        std::vector<std::string> names;
        std::string err;
        completeFn(prefix, names, err);
        {
            std::lock_guard<std::mutex> lock(st->compLock);
            if (st->compPacket.revision == rev) {
                st->compPacket.names = std::move(names);
                st->compPacket.error = std::move(err);
                st->compReady = true;
            } else {
                st->compPending = false;
            }
        }
        PostMessageW(targetHwnd, kMsgCompletionReady, 0, 0);
    }).detach();
}

void ApplyCompletionResult(GuiState* st) {
    CompletionPacket pkt;
    {
        std::lock_guard<std::mutex> lock(st->compLock);
        if (!st->compReady) return;
        st->compReady = false;
        st->compPending = false;
        pkt = std::move(st->compPacket);
    }
    int len = GetWindowTextLengthW(st->inputEdit);
    std::wstring nowEdit((size_t)len, L'\0');
    if (len > 0) GetWindowTextW(st->inputEdit, &nowEdit[0], len + 1);
    DWORD selStart = 0, selEnd = 0;
    SendMessageW(st->inputEdit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    size_t nowCursor = selEnd <= nowEdit.size() ? (size_t)selEnd : nowEdit.size();
    if (!Completion::SnapshotMatches(pkt.revision, st->editRevision, pkt.edit, nowEdit, pkt.cursor, nowCursor)) return;

    if (!pkt.error.empty()) {
        AppendColoredLine(st, L"[warning] Completion unavailable: " + Wide(pkt.error));
        return;
    }
    if (pkt.names.empty()) {
        AppendColoredLine(st, L"[info] No matching command.");
        return;
    }
    std::string common = Completion::Common(pkt.names);
    if (common.size() >= pkt.prefix.size()) {
        std::wstring rep = Wide(common);
        std::wstring next = nowEdit;
        next.replace(pkt.begin, pkt.end - pkt.begin, rep);
        if (Utf8(next).size() <= DC_INPUT_MAX) {
            SetWindowTextW(st->inputEdit, next.c_str());
            DWORD caret = (DWORD)(pkt.begin + rep.size());
            SendMessageW(st->inputEdit, EM_SETSEL, caret, caret);
            ++st->editRevision;
        }
    }
    if (pkt.names.size() == 1) {
        AppendColoredLine(st, L"[info] Completed: " + Wide(pkt.names[0]));
    } else {
        AppendColoredLine(st, L"[info] Matching commands (" + std::to_wstring(pkt.names.size()) + L"):");
        std::wstring row = L"  ";
        size_t perRow = 0;
        for (size_t i = 0; i < pkt.names.size(); ++i) {
            if (perRow && (perRow >= Completion::RowSize() || row.size() + pkt.names[i].size() + 2 > 100)) {
                AppendColoredLine(st, row);
                row = L"  ";
                perRow = 0;
            }
            if (perRow) row += L"  ";
            row += Wide(pkt.names[i]);
            ++perRow;
        }
        if (perRow) AppendColoredLine(st, row);
    }
}

void HandleEnter(GuiState* st) {
    int len = GetWindowTextLengthW(st->inputEdit);
    std::wstring line((size_t)len, L'\0');
    if (len > 0) GetWindowTextW(st->inputEdit, &line[0], len + 1);
    SetWindowTextW(st->inputEdit, L"");
    ++st->editRevision;
    if (line.empty()) return;

    AppendColoredLine(st, L"> " + line);
    if (st->history.empty() || st->history.back() != line) {
        st->history.push_back(line);
        if (st->history.size() > 128) st->history.pop_front();
    }
    st->histIndex = st->history.size();

    std::string utf8 = Utf8(line), helpTarget;
    if (Completion::ParseHelpThis(utf8, helpTarget)) {
        if (st->cb.submitCommand) st->cb.submitCommand(utf8);
        return;
    }
    if (line == L"/quit") {
        DestroyWindow(st->hwnd);
        return;
    }
    if (line == L"/help") {
        AppendColoredLine(st, L"[info] /filter all|game|error|plugin|function, /clear, /reconnect, /quit; <cmd> -help_this inspects any command; Tab completes names; Up/Down history; Ctrl+L clears.");
        return;
    }
    if (line == L"/clear") {
        SetWindowTextW(st->logEdit, L"");
        return;
    }
    if (line.rfind(L"/filter ", 0) == 0) {
        std::wstring f = line.substr(8);
        int filter = f == L"all" ? 0 : f == L"game" ? 1 : f == L"error" ? 2 : f == L"plugin" ? 3 : f == L"function" ? 4 : -1;
        if (filter < 0) AppendColoredLine(st, L"[warning] Unknown filter (use: all, game, error, plugin, function).");
        else {
            if (st->cb.setFilter) st->cb.setFilter(filter);
            AppendColoredLine(st, L"[info] Filter=" + f);
        }
        return;
    }
    if (line == L"/reconnect") {
        if (st->cb.submitCommand) st->cb.submitCommand("/reconnect");
        return;
    }
    if (line[0] == L'/') {
        AppendColoredLine(st, L"[warning] Unknown local action; type /help.");
        return;
    }
    if (st->cb.submitCommand) st->cb.submitCommand(utf8);
}

LRESULT CALLBACK InputSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GuiState* st = (GuiState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (st && msg == WM_GETDLGCODE) {
        return DLGC_WANTALLKEYS;
    }
    if (st && msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) {
            HandleEnter(st);
            return 0;
        }
        if (wp == VK_TAB) {
            StartTabCompletion(st);
            return 0;
        }
        if (wp == VK_ESCAPE) {
            SetWindowTextW(hwnd, L"");
            ++st->editRevision;
            return 0;
        }
        if (wp == 'L' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            SetWindowTextW(st->logEdit, L"");
            return 0;
        }
        if (wp == VK_UP) {
            if (st->histIndex > 0) {
                --st->histIndex;
                SetWindowTextW(hwnd, st->history[st->histIndex].c_str());
                DWORD end = (DWORD)st->history[st->histIndex].size();
                SendMessageW(hwnd, EM_SETSEL, end, end);
                ++st->editRevision;
            }
            return 0;
        }
        if (wp == VK_DOWN) {
            if (st->histIndex < st->history.size()) {
                ++st->histIndex;
                std::wstring next = st->histIndex < st->history.size() ? st->history[st->histIndex] : L"";
                SetWindowTextW(hwnd, next.c_str());
                DWORD end = (DWORD)next.size();
                SendMessageW(hwnd, EM_SETSEL, end, end);
                ++st->editRevision;
            }
            return 0;
        }
    }
    if (st && msg == WM_CHAR && (wp == '\r' || wp == '\n' || wp == '\t' || wp == 27 || wp == 12)) {
        return 0;
    }
    LRESULT res = CallWindowProcW(st ? st->origInputProc : DefWindowProcW, hwnd, msg, wp, lp);
    if (st && (msg == WM_CHAR || msg == WM_PASTE || msg == WM_CUT || msg == WM_CLEAR || (msg == WM_KEYDOWN && (wp == VK_BACK || wp == VK_DELETE)))) {
        ++st->editRevision;
    }
    return res;
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    GuiState* st = (GuiState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_SIZE:
        LayoutControls(st, LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_SETFOCUS:
        if (st && st->inputEdit) SetFocus(st->inputEdit);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        HWND ctrl = (HWND)lp;
        SetBkMode(hdc, OPAQUE);
        if (st && ctrl == st->promptLabel) {
            SetTextColor(hdc, kFgPrompt);
            SetBkColor(hdc, kBgMain);
            return (LRESULT)st->brushMain;
        }
        SetTextColor(hdc, kFgMuted);
        SetBkColor(hdc, kBgMain);
        return (LRESULT)(st ? st->brushMain : GetStockObject(BLACK_BRUSH));
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, kBgInput);
        return (LRESULT)(st ? st->brushInput : GetStockObject(BLACK_BRUSH));
    }
    case kMsgFlushLines:
        if (st) FlushQueue(st);
        return 0;
    case kMsgCompletionReady:
        if (st) ApplyCompletionResult(st);
        return 0;
    case kMsgGameExited:
        if (st) {
            FlushQueue(st);
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (st) {
            st->closing = true;
            if (st->cb.onStop) st->cb.onStop();
        }
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

}

bool FocusExistingWindow(DWORD gamePid) {
    wchar_t propName[64];
    _snwprintf_s(propName, _countof(propName), _TRUNCATE, L"HOI4_DC_PID_%lu", gamePid);
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, kWndClass, nullptr)) != nullptr) {
        if (GetPropW(w, propName) != nullptr) {
            if (IsIconic(w)) ShowWindow(w, SW_RESTORE);
            SetForegroundWindow(w);
            return true;
        }
    }
    return false;
}

COLORREF LineRgb(const std::wstring& line) {
    if (line.size() >= 2 && line[0] == L'>' && line[1] == L' ') return RGB(255, 255, 255);
    std::wstring tags = line;
    for (auto& c : tags) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    if (tags.find(L"[function:unavailable]") != std::wstring::npos) return RGB(224, 123, 255);
    if (tags.find(L"[function:available]") != std::wstring::npos) return RGB(92, 230, 138);
    if (tags.find(L"[error]") != std::wstring::npos || tags.find(L"[fatal]") != std::wstring::npos) return RGB(255, 107, 107);
    if (tags.find(L"[warning]") != std::wstring::npos || tags.find(L"[waring]") != std::wstring::npos || tags.find(L"[warn]") != std::wstring::npos) return RGB(255, 209, 102);
    if (tags.find(L"[success]") != std::wstring::npos || tags.find(L"[ok]") != std::wstring::npos || tags.find(L"[pass]") != std::wstring::npos) return RGB(92, 230, 138);
    if (tags.find(L"[info]") != std::wstring::npos || tags.find(L"[notice]") != std::wstring::npos) return RGB(86, 212, 245);
    if (tags.find(L"[debug]") != std::wstring::npos || tags.find(L"[trace]") != std::wstring::npos) return RGB(138, 148, 166);
    return kFgNormal;
}

void PostLine(const std::wstring& line) {
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_stateLock);
        if (!g_state || g_state->closing || !g_state->hwnd) return;
        std::lock_guard<std::mutex> ql(g_state->queueLock);
        g_state->pendingLines.push_back({false, line});
        target = g_state->hwnd;
    }
    PostMessageW(target, kMsgFlushLines, 0, 0);
}

void PostClear() {
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_stateLock);
        if (!g_state || g_state->closing || !g_state->hwnd) return;
        std::lock_guard<std::mutex> ql(g_state->queueLock);
        g_state->pendingLines.push_back({true, L""});
        target = g_state->hwnd;
    }
    PostMessageW(target, kMsgFlushLines, 0, 0);
}

void PostGameExited() {
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_stateLock);
        if (!g_state || !g_state->hwnd) return;
        target = g_state->hwnd;
    }
    PostMessageW(target, kMsgGameExited, 0, 0);
}

int Run(HINSTANCE instance, const Config& cfg, const Callbacks& cb) {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    HMODULE richEditMod = LoadLibraryW(L"Msftedit.dll");

    HWND gameHwnd = FindGameWindow(cfg.gamePid);
    std::wstring appId = ReadWindowAppId(gameHwnd);
    if (appId.empty()) appId = kDefaultAppId;
    SetCurrentProcessExplicitAppUserModelID(appId.c_str());

    GuiState state;
    state.cfg = cfg;
    state.cb = cb;
    state.brushMain = CreateSolidBrush(kBgMain);
    state.brushPanel = CreateSolidBrush(kBgPanel);
    state.brushInput = CreateSolidBrush(kBgInput);
    if (!cfg.gameExePath.empty()) {
        ExtractIconExW(cfg.gameExePath.c_str(), 0, &state.iconBig, &state.iconSmall, 1);
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = state.brushMain;
    wc.hIcon = state.iconBig ? state.iconBig : LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION);
    wc.hIconSm = state.iconSmall ? state.iconSmall : LoadIconW(nullptr, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    std::wstring title = cfg.title.empty() ? L"HOI4 External Debug Console" : cfg.title;
    state.hwnd = CreateWindowExW(
        0, kWndClass, title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 960, 620,
        nullptr, nullptr, instance, nullptr);
    if (!state.hwnd) {
        if (richEditMod) FreeLibrary(richEditMod);
        if (SUCCEEDED(comHr)) CoUninitialize();
        return 2;
    }

    SetWindowLongPtrW(state.hwnd, GWLP_USERDATA, (LONG_PTR)&state);
    ApplyWindowTaskbarProps(state.hwnd, appId, cfg.gameExePath);
    EnableDarkTitleBar(state.hwnd);
    if (state.iconBig) SendMessageW(state.hwnd, WM_SETICON, ICON_BIG, (LPARAM)state.iconBig);
    if (state.iconSmall) SendMessageW(state.hwnd, WM_SETICON, ICON_SMALL, (LPARAM)state.iconSmall);

    wchar_t propName[64];
    _snwprintf_s(propName, _countof(propName), _TRUNCATE, L"HOI4_DC_PID_%lu", cfg.gamePid);
    SetPropW(state.hwnd, propName, (HANDLE)(uintptr_t)cfg.gamePid);

    state.fontMono = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    state.fontUi = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    wchar_t statusText[256];
    _snwprintf_s(statusText, _countof(statusText), _TRUNCATE,
        L"Hearts of Iron IV (PID %lu)%s  |  Tab: Complete  |  <cmd> -help_this  |  Up/Down: History  |  /filter  |  Ctrl+L: Clear",
        cfg.gamePid, cfg.readOnly ? L" [Read-Only]" : L"");

    state.statusLabel = CreateWindowExW(0, L"STATIC", statusText, WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
        0, 0, 100, 22, state.hwnd, (HMENU)(INT_PTR)kIdStatusLabel, instance, nullptr);
    SendMessageW(state.statusLabel, WM_SETFONT, (WPARAM)state.fontUi, TRUE);

    const wchar_t* richClass = richEditMod ? MSFTEDIT_CLASS : L"EDIT";
    state.logEdit = CreateWindowExW(0, richClass, L"",
        WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | ES_NOHIDESEL,
        0, 0, 100, 100, state.hwnd, (HMENU)(INT_PTR)kIdLogEdit, instance, nullptr);
    SendMessageW(state.logEdit, WM_SETFONT, (WPARAM)state.fontMono, TRUE);
    if (richEditMod) {
        SendMessageW(state.logEdit, EM_SETBKGNDCOLOR, 0, (LPARAM)kBgMain);
        SendMessageW(state.logEdit, EM_EXLIMITTEXT, 0, (LPARAM)1048576);
    }

    state.promptLabel = CreateWindowExW(0, L"STATIC", L">", WS_CHILD | WS_VISIBLE | SS_CENTER,
        0, 0, 20, 24, state.hwnd, (HMENU)(INT_PTR)kIdPromptLabel, instance, nullptr);
    SendMessageW(state.promptLabel, WM_SETFONT, (WPARAM)state.fontMono, TRUE);

    state.inputEdit = CreateWindowExW(0, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | (cfg.readOnly ? ES_READONLY : 0),
        0, 0, 100, 24, state.hwnd, (HMENU)(INT_PTR)kIdInputEdit, instance, nullptr);
    SendMessageW(state.inputEdit, WM_SETFONT, (WPARAM)state.fontMono, TRUE);
    SendMessageW(state.inputEdit, EM_SETLIMITTEXT, DC_INPUT_MAX, 0);
    SetWindowLongPtrW(state.inputEdit, GWLP_USERDATA, (LONG_PTR)&state);
    state.origInputProc = (WNDPROC)SetWindowLongPtrW(state.inputEdit, GWLP_WNDPROC, (LONG_PTR)InputSubclassProc);

    RECT rc = {};
    GetClientRect(state.hwnd, &rc);
    LayoutControls(&state, rc.right - rc.left, rc.bottom - rc.top);

    {
        std::lock_guard<std::mutex> lock(g_stateLock);
        g_state = &state;
    }

    AppendColoredLine(&state, L"[info] HOI4 External Debug Console ready. Type /help or <command> -help_this.");
    ShowWindow(state.hwnd, SW_SHOW);
    UpdateWindow(state.hwnd);
    SetFocus(state.inputEdit);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    {
        std::lock_guard<std::mutex> lock(g_stateLock);
        g_state = nullptr;
    }
    RemovePropW(state.hwnd, propName);
    if (state.fontMono) DeleteObject(state.fontMono);
    if (state.fontUi) DeleteObject(state.fontUi);
    if (state.brushMain) DeleteObject(state.brushMain);
    if (state.brushPanel) DeleteObject(state.brushPanel);
    if (state.brushInput) DeleteObject(state.brushInput);
    if (state.iconBig) DestroyIcon(state.iconBig);
    if (state.iconSmall) DestroyIcon(state.iconSmall);
    UnregisterClassW(kWndClass, instance);
    if (richEditMod) FreeLibrary(richEditMod);
    if (SUCCEEDED(comHr)) CoUninitialize();
    return 0;
}

}
