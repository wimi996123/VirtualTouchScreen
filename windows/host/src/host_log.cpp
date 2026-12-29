#include "host_log.h"

#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <mutex>

namespace vscreen::host {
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

bool EnsureDirectory(const std::wstring &path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return true;
    }
    return CreateDirectoryW(path.c_str(), nullptr) != FALSE;
}

} // namespace

HostLog &HostLog::Instance()
{
    static HostLog log;
    return log;
}

bool HostLog::Initialize(const std::wstring &data_dir, std::wstring *error)
{
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (file_) {
        CloseHandle(static_cast<HANDLE>(file_));
        file_ = nullptr;
    }
    const std::wstring log_dir = data_dir + L"\\logs";
    if (!EnsureDirectory(data_dir) || !EnsureDirectory(log_dir)) {
        if (error) {
            *error = L"cannot create log directory: " + log_dir;
        }
        return false;
    }
    path_ = log_dir + L"\\host.log";
    HANDLE file = CreateFileW(path_.c_str(), FILE_APPEND_DATA,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) {
            *error = L"cannot open host log: " + path_;
        }
        return false;
    }
    file_ = file;
    return true;
}

void HostLog::Write(const wchar_t *level, const std::wstring &message)
{
    {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        const std::wstring line = L"[vscreen_host][" + std::wstring(level) +
                                  L"] " + Timestamp() + L" " + message +
                                  L"\r\n";
        OutputDebugStringW(line.c_str());
        if (!file_) {
            return;
        }
        const int utf8_length = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1,
                                                    nullptr, 0, nullptr, nullptr);
        if (utf8_length <= 1) {
            return;
        }
        std::string utf8(static_cast<size_t>(utf8_length - 1), '\0');
        WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, utf8.data(),
                            utf8_length, nullptr, nullptr);
        DWORD written = 0;
        WriteFile(static_cast<HANDLE>(file_), utf8.data(),
                  static_cast<DWORD>(utf8.size()), &written, nullptr);
    }
}

void HostLog::Info(const std::wstring &message)
{
    Write(L"info", message);
}

void HostLog::Error(const std::wstring &message)
{
    Write(L"error", message);
}

} // namespace vscreen::host
