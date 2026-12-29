#include "sdk_log.h"

#include <windows.h>

#include <cstdlib>
#include <cwchar>
#include <mutex>
#include <vector>

namespace vscreen::sdk {
namespace {

std::mutex g_log_mutex;

std::wstring Timestamp()
{
    SYSTEMTIME local{};
    GetLocalTime(&local);
    wchar_t buffer[64] = {};
    std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]),
                  L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
                  local.wYear, local.wMonth, local.wDay, local.wHour,
                  local.wMinute, local.wSecond, local.wMilliseconds);
    return buffer;
}

void Write(const wchar_t *level, const std::wstring &message)
{
    const std::wstring line =
        L"[vscreen.dll][" + std::wstring(level) + L"] " + Timestamp() + L" " +
        message + L"\r\n";
    OutputDebugStringW(line.c_str());

    wchar_t path[1024] = {};
    const DWORD length = GetEnvironmentVariableW(L"VSCREEN_LOG_PATH", path,
                                                 static_cast<DWORD>(
                                                     sizeof(path) / sizeof(path[0])));
    if (length == 0 || length >= sizeof(path) / sizeof(path[0])) {
        return;
    }
    const int utf8_length = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1,
                                                nullptr, 0, nullptr, nullptr);
    if (utf8_length <= 1) {
        return;
    }
    std::vector<char> utf8(static_cast<size_t>(utf8_length));
    WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, utf8.data(), utf8_length,
                        nullptr, nullptr);
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD written = 0;
    WriteFile(file, utf8.data(), static_cast<DWORD>(utf8_length - 1), &written,
              nullptr);
    CloseHandle(file);
}

} // namespace

void LogDebug(const std::wstring &message)
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    Write(L"info", message);
}

void LogError(const std::wstring &message)
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    Write(L"error", message);
}

} // namespace vscreen::sdk
