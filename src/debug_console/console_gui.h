#pragma once
#include <windows.h>
#include <functional>
#include <string>
#include <vector>

namespace ConsoleGui {

struct Callbacks {
    std::function<void(const std::string&)> submitCommand;
    std::function<void(const std::string&, std::vector<std::string>&, std::string&)> completePrefix;
    std::function<void(int)> setFilter;
    std::function<void()> onStop;
};

struct Config {
    DWORD gamePid = 0;
    bool readOnly = false;
    std::wstring gameExePath;
    std::wstring gameDir;
    std::wstring title;
};

constexpr UINT kMsgFlushLines = WM_APP + 10;
constexpr UINT kMsgCompletionReady = WM_APP + 11;
constexpr UINT kMsgGameExited = WM_APP + 12;

bool FocusExistingWindow(DWORD gamePid);
COLORREF LineRgb(const std::wstring& line);
void PostLine(const std::wstring& line);
void PostClear();
void PostGameExited();
int Run(HINSTANCE instance, const Config& cfg, const Callbacks& cb);

}
