#include "vscreen_protocol.h"

#include <objbase.h>
#include <sddl.h>

#include <vector>

#include <cstdio>
#include <cwchar>
#include <mutex>

namespace vscreen::proto {
namespace {

constexpr uint64_t kFnvOffset = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

uint64_t Fnv1a(const wchar_t *text)
{
    uint64_t hash = kFnvOffset;
    if (!text) {
        return hash;
    }
    while (*text) {
        const uint32_t code_unit = static_cast<uint32_t>(*text++);
        hash ^= (code_unit & 0xFFu);
        hash *= kFnvPrime;
        hash ^= ((code_unit >> 8) & 0xFFu);
        hash *= kFnvPrime;
    }
    return hash;
}

std::wstring UserSidString()
{
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return {};
    }

    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(token);
        return {};
    }

    std::vector<unsigned char> buffer(needed);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed)) {
        CloseHandle(token);
        return {};
    }
    CloseHandle(token);

    auto *user = reinterpret_cast<TOKEN_USER *>(buffer.data());
    LPWSTR sid_text = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid_text)) {
        return {};
    }
    std::wstring result(sid_text);
    LocalFree(sid_text);
    return result;
}

std::wstring UserKey()
{
    static std::once_flag once;
    static std::wstring key;
    std::call_once(once, [] {
        std::wstring sid = UserSidString();
        if (sid.empty()) {
            wchar_t name[256] = {};
            DWORD size = 256;
            if (!GetUserNameW(name, &size)) {
                wcscpy(name, L"unknown-user");
            }
            sid.assign(name);
        }
        key = FormatHex64(Fnv1a(sid.c_str()));
    });
    return key;
}

} // namespace

std::wstring FormatHex64(uint64_t value)
{
    wchar_t buffer[32] = {};
    std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]), L"%016llX",
                  static_cast<unsigned long long>(value));
    return buffer;
}

std::wstring Win32ErrorText(DWORD error)
{
    wchar_t *message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, error, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&message), 0, nullptr);
    std::wstring result;
    if (length != 0 && message) {
        result.assign(message, length);
        while (!result.empty() &&
               (result.back() == L'\r' || result.back() == L'\n' ||
                result.back() == L' ')) {
            result.pop_back();
        }
    }
    if (message) {
        LocalFree(message);
    }
    if (result.empty()) {
        wchar_t buffer[64] = {};
        std::swprintf(buffer, sizeof(buffer) / sizeof(buffer[0]),
                      L"Win32 error %lu", static_cast<unsigned long>(error));
        result = buffer;
    }
    return result;
}

uint64_t FileTimeToUint64(const FILETIME &ft)
{
    ULARGE_INTEGER value{};
    value.LowPart = ft.dwLowDateTime;
    value.HighPart = ft.dwHighDateTime;
    return value.QuadPart;
}

uint64_t CurrentProcessStartTime()
{
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
        return 0;
    }
    return FileTimeToUint64(creation);
}

bool IsProcessAliveWithStartTime(uint32_t pid, uint64_t start_filetime)
{
    if (pid == 0) {
        return false;
    }
    HANDLE process = OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                                 FALSE, static_cast<DWORD>(pid));
    if (!process) {
        return false;
    }
    bool alive = WaitForSingleObject(process, 0) == WAIT_TIMEOUT;
    if (alive && start_filetime != 0) {
        FILETIME creation{}, exit{}, kernel{}, user{};
        if (GetProcessTimes(process, &creation, &exit, &kernel, &user)) {
            alive = FileTimeToUint64(creation) == start_filetime;
        }
    }
    CloseHandle(process);
    return alive;
}

std::wstring CurrentUserKey()
{
    return UserKey();
}

std::wstring DiscoveryName()
{
    return L"Local\\VirtualTouchScreen.v1." + UserKey() + L".Discovery";
}

std::wstring InstanceMutexName()
{
    return L"Local\\VirtualTouchScreen.v1." + UserKey() + L".Instance";
}

std::wstring PipeName()
{
    return L"\\\\.\\pipe\\VirtualTouchScreen.v1." + UserKey();
}

uint64_t CreateSessionId()
{
    GUID guid{};
    if (SUCCEEDED(CoCreateGuid(&guid))) {
        const uint64_t part1 = (static_cast<uint64_t>(guid.Data1) << 32) |
                               (static_cast<uint64_t>(guid.Data2) << 16) |
                               static_cast<uint64_t>(guid.Data3);
        uint64_t part2 = 0;
        for (unsigned char byte : guid.Data4) {
            part2 = (part2 << 8) | byte;
        }
        uint64_t value = part1 ^ (part2 * 0x9E3779B97F4A7C15ull);
        if (value != 0) {
            return value;
        }
    }
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    uint64_t fallback = static_cast<uint64_t>(qpc.QuadPart) ^
                        (static_cast<uint64_t>(GetCurrentProcessId()) << 32) ^
                        GetTickCount64();
    return fallback ? fallback : 1;
}

IpcNames MakeIpcNames(uint64_t session_id)
{
    IpcNames names;
    const std::wstring key = UserKey();
    const std::wstring prefix = L"Local\\VirtualTouchScreen.v1." + key;
    const std::wstring suffix = L"." + FormatHex64(session_id);
    names.discovery = prefix + L".Discovery";
    names.instance_mutex = prefix + L".Instance";
    names.pipe = L"\\\\.\\pipe\\VirtualTouchScreen.v1." + key;
    names.data_map = prefix + L".Data" + suffix;
    names.frame_event = prefix + L".FrameEvent" + suffix;
    names.touch_event = prefix + L".TouchEvent" + suffix;
    names.host_alive_event = prefix + L".HostAlive" + suffix;
    return names;
}

} // namespace vscreen::proto
