#include "client_connection.h"

#include "discovery.h"

#include "vscreen.h"

#include <algorithm>
#include <cstring>
#include <cwchar>

namespace vscreen::sdk {
namespace {

constexpr DWORD kPipeIoTimeoutMs = 1500u;

int32_t StatusFromDiscovery(transport::DiscoveryResult result)
{
    switch (result) {
    case transport::DiscoveryResult::NotConnected:
        return VSCREEN_E_NOT_CONNECTED;
    case transport::DiscoveryResult::NotReady:
        return VSCREEN_E_NOT_READY;
    case transport::DiscoveryResult::VersionMismatch:
        return VSCREEN_E_ABI_MISMATCH;
    case transport::DiscoveryResult::Invalid:
    case transport::DiscoveryResult::Ok:
    default:
        return VSCREEN_E_INTERNAL;
    }
}

bool WaitIo(HANDLE pipe, OVERLAPPED &overlapped, DWORD timeout_ms,
            DWORD *transferred, std::wstring *detail, int32_t *status)
{
    const DWORD wait = WaitForSingleObject(overlapped.hEvent, timeout_ms);
    if (wait == WAIT_TIMEOUT) {
        CancelIoEx(pipe, &overlapped);
        WaitForSingleObject(overlapped.hEvent, 100);
        if (detail) {
            *detail = L"named pipe I/O timed out";
        }
        if (status) {
            *status = VSCREEN_E_TIMEOUT;
        }
        return false;
    }
    if (wait != WAIT_OBJECT_0) {
        if (detail) {
            *detail = L"named pipe wait failed: " +
                      proto::Win32ErrorText(GetLastError());
        }
        if (status) {
            *status = VSCREEN_E_NOT_CONNECTED;
        }
        return false;
    }
    DWORD bytes = 0;
    if (!GetOverlappedResult(pipe, &overlapped, &bytes, FALSE)) {
        const DWORD error = GetLastError();
        if (detail) {
            *detail = L"named pipe I/O failed: " + proto::Win32ErrorText(error);
        }
        if (status) {
            *status = (error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED)
                          ? VSCREEN_E_NOT_CONNECTED
                          : VSCREEN_E_INTERNAL;
        }
        return false;
    }
    if (transferred) {
        *transferred = bytes;
    }
    return true;
}

bool PipeWrite(HANDLE pipe, const void *data, DWORD size, std::wstring *detail,
               int32_t *status)
{
    OVERLAPPED overlapped{};
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
        if (status) {
            *status = VSCREEN_E_INTERNAL;
        }
        return false;
    }
    overlapped.hEvent = event;
    DWORD written = 0;
    const BOOL ok = WriteFile(pipe, data, size, &written, &overlapped);
    bool result = false;
    if (ok) {
        result = written == size;
        if (!result && status) {
            *status = VSCREEN_E_INTERNAL;
        }
    } else if (GetLastError() == ERROR_IO_PENDING) {
        result = WaitIo(pipe, overlapped, kPipeIoTimeoutMs, &written, detail, status);
        result = result && written == size;
    } else {
        const DWORD error = GetLastError();
        if (detail) {
            *detail = L"pipe hello write failed: " + proto::Win32ErrorText(error);
        }
        if (status) {
            *status = (error == ERROR_BROKEN_PIPE || error == ERROR_PIPE_NOT_CONNECTED)
                          ? VSCREEN_E_NOT_CONNECTED
                          : VSCREEN_E_INTERNAL;
        }
    }
    CloseHandle(event);
    return result;
}

bool PipeRead(HANDLE pipe, void *data, DWORD size, std::wstring *detail,
              int32_t *status)
{
    OVERLAPPED overlapped{};
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
        if (status) {
            *status = VSCREEN_E_INTERNAL;
        }
        return false;
    }
    overlapped.hEvent = event;
    DWORD received = 0;
    const BOOL ok = ReadFile(pipe, data, size, &received, &overlapped);
    bool result = false;
    if (ok) {
        result = received == size;
        if (!result && status) {
            *status = VSCREEN_E_NOT_CONNECTED;
        }
    } else if (GetLastError() == ERROR_IO_PENDING) {
        result = WaitIo(pipe, overlapped, kPipeIoTimeoutMs, &received, detail, status);
        result = result && received == size;
    } else {
        const DWORD error = GetLastError();
        if (detail) {
            *detail = L"pipe reply read failed: " + proto::Win32ErrorText(error);
        }
        if (status) {
            *status = VSCREEN_E_NOT_CONNECTED;
        }
    }
    CloseHandle(event);
    return result;
}

} // namespace

ClientConnection::~ClientConnection()
{
    Close();
}

std::shared_ptr<ClientConnection> ClientConnection::Connect(int32_t *status,
                                                            std::wstring *detail)
{
    if (status) {
        *status = VSCREEN_E_NOT_CONNECTED;
    }
    transport::DiscoveryReader reader;
    std::wstring local_detail;
    transport::DiscoveryResult discovery_result = reader.Open(&local_detail);
    if (discovery_result != transport::DiscoveryResult::Ok) {
        if (status) {
            *status = StatusFromDiscovery(discovery_result);
        }
        if (detail) {
            *detail = local_detail;
        }
        return nullptr;
    }
    proto::DiscoveryBlock discovery{};
    discovery_result = reader.Read(&discovery, &local_detail);
    if (discovery_result != transport::DiscoveryResult::Ok) {
        if (status) {
            *status = StatusFromDiscovery(discovery_result);
        }
        if (detail) {
            *detail = local_detail;
        }
        return nullptr;
    }

    auto connection = std::shared_ptr<ClientConnection>(new ClientConnection());
    connection->session_id_ = discovery.session_id;
    connection->generation_ = discovery.screen_generation;

    if (!connection->frame_.OpenClient(discovery, &local_detail)) {
        if (status) {
            *status = VSCREEN_E_NOT_READY;
        }
        if (detail) {
            *detail = local_detail;
        }
        return nullptr;
    }

    // 主机存活事件在优雅关闭时被重置；进程句柄用于崩溃检测。
    connection->host_alive_event_ =
        OpenEventW(SYNCHRONIZE, FALSE, discovery.host_alive_event_name);
    if (!connection->host_alive_event_) {
        if (status) {
            *status = VSCREEN_E_NOT_READY;
        }
        if (detail) {
            *detail = L"OpenEvent(host alive) failed: " +
                      proto::Win32ErrorText(GetLastError());
        }
        return nullptr;
    }
    connection->touch_event_ =
        OpenEventW(SYNCHRONIZE, FALSE, discovery.touch_event_name);
    if (!connection->touch_event_) {
        if (status) {
            *status = VSCREEN_E_NOT_READY;
        }
        if (detail) {
            *detail = L"OpenEvent(touch) failed: " +
                      proto::Win32ErrorText(GetLastError());
        }
        return nullptr;
    }
    connection->host_process_ =
        OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                    discovery.host_pid);
    if (!connection->host_process_) {
        if (status) {
            *status = VSCREEN_E_NOT_CONNECTED;
        }
        if (detail) {
            *detail = L"OpenProcess(host) failed: " +
                      proto::Win32ErrorText(GetLastError());
        }
        return nullptr;
    }
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (GetProcessTimes(connection->host_process_, &creation, &exit, &kernel,
                        &user) &&
        proto::FileTimeToUint64(creation) != discovery.host_start_filetime) {
        if (status) {
            *status = VSCREEN_E_NOT_CONNECTED;
        }
        if (detail) {
            *detail = L"host process start time mismatch";
        }
        return nullptr;
    }
    if (WaitForSingleObject(connection->host_alive_event_, 0) != WAIT_OBJECT_0) {
        if (status) {
            *status = VSCREEN_E_NOT_READY;
        }
        if (detail) {
            *detail = L"host session is not alive";
        }
        return nullptr;
    }

    // 命名管道握手：占用/ABI 不兼容在这里区分。
    connection->pipe_ = CreateFileW(
        discovery.pipe_name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (connection->pipe_ == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        connection->pipe_ = nullptr;
        if (status) {
            *status = (error == ERROR_PIPE_BUSY) ? VSCREEN_E_DEVICE_BUSY
                                                 : VSCREEN_E_NOT_CONNECTED;
        }
        if (detail) {
            *detail = error == ERROR_PIPE_BUSY
                          ? L"another client owns the virtual screen"
                          : L"connect to host pipe failed: " +
                                proto::Win32ErrorText(error);
        }
        return nullptr;
    }

    proto::PipeHello hello{};
    hello.magic = proto::kPipeMagic;
    hello.struct_size = static_cast<uint32_t>(sizeof(hello));
    hello.protocol_version = proto::kProtocolVersion;
    hello.abi_version = proto::kAbiVersion;
    hello.client_pid = GetCurrentProcessId();
    hello.expected_session_id = discovery.session_id;
    hello.client_start_filetime = proto::CurrentProcessStartTime();
    std::wcsncpy(hello.client_name, L"vscreen.dll client", 63);
    int32_t local_status = VSCREEN_OK;
    if (!PipeWrite(connection->pipe_, &hello, sizeof(hello), &local_detail,
                   &local_status)) {
        if (status) {
            *status = local_status;
        }
        if (detail) {
            *detail = local_detail;
        }
        return nullptr;
    }
    proto::PipeReply reply{};
    if (!PipeRead(connection->pipe_, &reply, sizeof(reply), &local_detail,
                  &local_status)) {
        if (status) {
            *status = local_status;
        }
        if (detail) {
            *detail = local_detail;
        }
        return nullptr;
    }
    if (reply.magic != proto::kPipeMagic ||
        reply.struct_size < sizeof(proto::PipeReply) ||
        reply.protocol_version != proto::kProtocolVersion) {
        if (status) {
            *status = VSCREEN_E_ABI_MISMATCH;
        }
        if (detail) {
            *detail = L"host pipe reply magic/protocol mismatch";
        }
        return nullptr;
    }
    if (reply.status != VSCREEN_OK) {
        if (status) {
            *status = reply.status;
        }
        if (detail) {
            *detail = L"host rejected connection: " + std::wstring(reply.message);
        }
        return nullptr;
    }
    if (reply.session_id != discovery.session_id) {
        if (status) {
            *status = VSCREEN_E_NOT_CONNECTED;
        }
        if (detail) {
            *detail = L"host pipe session mismatch";
        }
        return nullptr;
    }

    if (status) {
        *status = VSCREEN_OK;
    }
    if (detail) {
        detail->clear();
    }
    return connection;
}

bool ClientConnection::IsAlive() const
{
    if (!pipe_ || !host_process_ || !host_alive_event_) {
        return false;
    }
    if (WaitForSingleObject(host_process_, 0) != WAIT_TIMEOUT) {
        return false;
    }
    if (WaitForSingleObject(host_alive_event_, 0) != WAIT_OBJECT_0) {
        return false;
    }
    const auto *h = header();
    return h && h->state != 0;
}

bool ClientConnection::ProbePipe() const
{
    if (!pipe_) {
        return false;
    }
    DWORD available = 0;
    return PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr) != FALSE;
}

uint32_t ClientConnection::width() const
{
    const auto *h = header();
    return h ? h->width : 0;
}

uint32_t ClientConnection::height() const
{
    const auto *h = header();
    return h ? h->height : 0;
}

uint32_t ClientConnection::pixel_format() const
{
    const auto *h = header();
    return h ? h->pixel_format : 0;
}

uint32_t ClientConnection::bytes_per_pixel() const
{
    const auto *h = header();
    return h ? h->bytes_per_pixel : 0;
}

uint32_t ClientConnection::generation() const
{
    const auto *h = header();
    return h ? h->screen_generation : generation_;
}

bool ClientConnection::WriteRect(int32_t x, int32_t y, uint32_t width,
                                 uint32_t height, const void *pixels,
                                 uint64_t pixels_size_bytes,
                                 uint64_t stride_bytes, uint32_t pixel_format,
                                 uint32_t flags, int32_t *status)
{
    const int32_t result = frame_.WriteRect(x, y, width, height, pixels,
                                            pixels_size_bytes, stride_bytes,
                                            pixel_format, flags);
    if (status) {
        switch (result) {
        case 0: *status = VSCREEN_OK; break;
        case -2: *status = VSCREEN_E_NOT_CONNECTED; break;
        case -8: *status = VSCREEN_E_BUFFER_TOO_SMALL; break;
        case -9: *status = VSCREEN_E_TIMEOUT; break;
        case -1: *status = VSCREEN_E_INVALID_ARGUMENT; break;
        default: *status = VSCREEN_E_INTERNAL; break;
        }
    }
    return result == 0;
}

void ClientConnection::Close()
{
    if (pipe_) {
        CancelIoEx(pipe_, nullptr);
        CloseHandle(pipe_);
        pipe_ = nullptr;
    }
    if (touch_event_) {
        CloseHandle(touch_event_);
        touch_event_ = nullptr;
    }
    if (host_alive_event_) {
        CloseHandle(host_alive_event_);
        host_alive_event_ = nullptr;
    }
    if (host_process_) {
        CloseHandle(host_process_);
        host_process_ = nullptr;
    }
    frame_.Close();
}

} // namespace vscreen::sdk
