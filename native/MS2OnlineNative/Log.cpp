#include "Log.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <share.h>
#include <string>

namespace
{
    FILE* LogFile = nullptr;
    std::mutex LogMutex;
}

void LogOpen(const char* path)
{
    std::lock_guard lock(LogMutex);
    if (LogFile && LogFile != stdout) fclose(LogFile);
    // Общий доступ: лог читается, пока игра запущена
    LogFile = path ? _fsopen(path, "w", _SH_DENYNO) : stdout;
}

const wchar_t* LogOpenW(const wchar_t* path, const wchar_t* fileName)
{
    static wchar_t opened[MAX_PATH * 2] = {};
    std::lock_guard lock(LogMutex);
    if (LogFile && LogFile != stdout) fclose(LogFile);
    LogFile = _wfsopen(path, L"w", _SH_DENYNO);
    if (LogFile)
    {
        wcsncpy_s(opened, path, _TRUNCATE);
        return opened;
    }
    // У тестера 17.11 лог не появился: папка игры без прав на запись или путь не в системной кодировке
    wchar_t local[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH))
    {
        std::wstring dir = std::wstring(local) + L"\\MS2Online";
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring fallback = dir + L"\\" + fileName;
        LogFile = _wfsopen(fallback.c_str(), L"w", _SH_DENYNO);
        if (LogFile)
        {
            wcsncpy_s(opened, fallback.c_str(), _TRUNCATE);
            return opened;
        }
    }
    opened[0] = 0;
    return opened;
}

void Log(const char* format, ...)
{
    std::lock_guard lock(LogMutex);
    if (!LogFile) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(LogFile, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list args;
    va_start(args, format);
    vfprintf(LogFile, format, args);
    va_end(args);
    fputc('\n', LogFile);
    fflush(LogFile);
}
