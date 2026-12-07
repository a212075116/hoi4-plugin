#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace CommandCatalog {
struct CommandInfo {
    std::string name;
    std::vector<std::string> aliases;
    std::string description;
    std::vector<std::string> args;
};
std::vector<std::string> Query(DWORD pid, const std::string& prefix, std::string& error);
bool Describe(DWORD pid, const std::string& query, CommandInfo& out, std::string& error);
}
