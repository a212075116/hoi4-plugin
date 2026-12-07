#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "log.h"

void Log_BuildReportPath(char* out, size_t capacity, const char* fileName) {
    char modulePath[MAX_PATH];
    DWORD length;
    char* slash;
    if (out == NULL || capacity == 0) return;
    out[0] = 0;
    if (fileName == NULL || fileName[0] == 0) return;
    length = GetModuleFileNameA(NULL, modulePath, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        slash = strrchr(modulePath, '\\');
        if (slash == NULL) slash = strrchr(modulePath, '/');
        if (slash != NULL) {
            *slash = 0;
            _snprintf_s(out, capacity, _TRUNCATE, "%s/reports/%s", modulePath, fileName);
            return;
        }
    }
    _snprintf_s(out, capacity, _TRUNCATE, "reports/%s", fileName);
}

static void Log_EnsureParentDir(const char* path) {
    char directory[MAX_PATH];
    char* slash;
    if (path == NULL) return;
    if (strncpy_s(directory, sizeof(directory), path, _TRUNCATE) != 0) return;
    slash = strrchr(directory, '\\');
    {
        char* fwd = strrchr(directory, '/');
        if (fwd != NULL && (slash == NULL || fwd > slash)) slash = fwd;
    }
    if (slash == NULL || slash == directory) return;
    *slash = 0;
    CreateDirectoryA(directory, NULL);
}

void Log_AppendV(const char* path, const char* format, va_list arguments) {
    char message[2048], line[2304];
    SYSTEMTIME time;
    HANDLE file;
    DWORD written = 0;
    int length;
    if (_vsnprintf_s(message, sizeof(message), _TRUNCATE, format, arguments) < 0) return;
    GetLocalTime(&time);
    file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                      NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PATH_NOT_FOUND) {
        Log_EnsureParentDir(path);
        file = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (file == INVALID_HANDLE_VALUE) return;
    length = _snprintf_s(line, sizeof(line), _TRUNCATE, "[%02d:%02d:%02d.%03d] %s\r\n",
                         time.wHour, time.wMinute, time.wSecond, time.wMilliseconds, message);
    if (length > 0) WriteFile(file, line, (DWORD)length, &written, NULL);
    CloseHandle(file);
}
