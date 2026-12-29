#include "ipc_server.h"

#include "host_log.h"

#include <algorithm>
#include <cstring>
#include <thread>

namespace vscreen::host {
namespace {

constexpr DWORD kHelloTimeoutMs = 2000;

bool WaitOverlapped(HANDLE pipe, OVERLAPPED &overlapped, DWORD timeout_ms,
                    DWORD *bytes, DWORD *error)
{
    const DWORD wait = WaitForSingleObject(overlapped.hEvent, timeout_ms);
    if (wait == WAIT_TIMEOUT) {
        CancelIoEx(pipe, &overlapped);
        WaitForSingleObject(overlapped.hEvent, 100);
        if (error) {
            *error = ERROR_TIMEOUT;
        }
        return false;
    }
    if (wait != WAIT_OBJECT_0) {
        if (error) {
            *error = GetLastError();
        }
        return false;
    }
    DWORD transferred = 0;
    if (!GetOverlappedResult(pipe, &overlapped, &transferred, FALSE)) {
        if (error) {
            *error = GetLastError();
        }
        return false;
    }
    if (bytes) {
        *bytes = transferred;
    }
    return true;
}

bool ReadExact(HANDLE pipe, void *data, DWORD size, DWORD *error)
{
    OVERLAPPED overlapped{};
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
        if (error) {
            *error = GetLastError();
        }
        return false;
    }
    overlapped.hEvent = event;
    DWORD received = 0;
    bool ok = false;
    DWORD last_error = 0;
    const BOOL immediate = ReadFile(pipe, data, size, &received, &overlapped);
    if (immediate) {
        ok = received == size;
        last_error = ok ? ERROR_SUCCESS : ERROR_BROKEN_PIPE;
    } else if (GetLastError() == ERROR_IO_PENDING) {
        ok = WaitOverlapped(pipe, overlapped, kHelloTimeoutMs, &received,
                            &last_error) &&
             received == size;
    } else {
        last_error = GetLastError();
    }
    CloseHandle(event);
    if (error) {
        *error = last_error;
    }
    return ok;
}

bool WriteExact(HANDLE pipe, const void *data, DWORD size, DWORD *error)
{
    OVERLAPPED overlapped{};
    HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!event) {
        if (error) {
            *error = GetLastError();
        }
        return false;
    }
    overlapped.hEvent = event;
    DWORD written = 0;
    bool ok = false;
    DWORD last_error = 0;
    const BOOL immediate = WriteFile(pipe, data, size, &written, &overlapped);
    if (immediate) {
        ok = written == size;
        last_error = ok ? ERROR_SUCCESS : ERROR_BROKEN_PIPE;
    } else if (GetLastError() == ERROR_IO_PENDING) {
        ok = WaitOverlapped(pipe, overlapped, kHelloTimeoutMs, &written,
                            &last_error) &&
             written == size;
    } else {
        last_error = GetLastError();
    }
    CloseHandle(event);
    if (error) {
        *error = last_error;
    }
    return ok;
}

} // namespace

struct IpcServer::Impl {
    proto::IpcNames names;
    uint64_t session_id = 0;
    uint32_t generation = 0;
    std::thread thread;
    HANDLE stop_event = nullptr;
    HANDLE pipe = nullptr;
    std::atomic<bool> running{false};
    std::atomic<bool> client_connected{false};
    std::atomic<uint32_t> client_pid{0};
    ConnectedCallback on_connected;
    DisconnectedCallback on_disconnected;

    void NotifyConnected(uint32_t pid)
    {
        client_pid.store(pid, std::memory_order_release);
        client_connected.store(true, std::memory_order_release);
        if (on_connected) {
            on_connected(pid);
        }
    }

    void NotifyDisconnected()
    {
        const bool was_connected = client_connected.exchange(
            false, std::memory_order_acq_rel);
        client_pid.store(0, std::memory_order_release);
        if (was_connected && on_disconnected) {
            on_disconnected();
        }
    }

    bool CreateListener(std::wstring *error)
    {
        pipe = CreateNamedPipeW(
            names.pipe.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1,
            static_cast<DWORD>(sizeof(proto::PipeHello)),
            static_cast<DWORD>(sizeof(proto::PipeReply)), 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = nullptr;
            if (error) {
                *error = L"CreateNamedPipe failed: " +
                         proto::Win32ErrorText(GetLastError());
            }
            return false;
        }
        return true;
    }

    void ClosePipe()
    {
        if (pipe) {
            CancelIoEx(pipe, nullptr);
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
            pipe = nullptr;
        }
    }

    bool WaitForConnection()
    {
        OVERLAPPED overlapped{};
        HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!event) {
            return false;
        }
        overlapped.hEvent = event;
        const BOOL connected = ConnectNamedPipe(pipe, &overlapped);
        bool accepted = false;
        if (connected) {
            accepted = true;
        } else {
            const DWORD error = GetLastError();
            if (error == ERROR_PIPE_CONNECTED) {
                accepted = true;
            } else if (error == ERROR_IO_PENDING) {
                HANDLE handles[2] = {stop_event, event};
                const DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                if (wait == WAIT_OBJECT_0 + 1) {
                    DWORD bytes = 0;
                    accepted = GetOverlappedResult(pipe, &overlapped, &bytes, FALSE) != FALSE;
                } else {
                    CancelIoEx(pipe, &overlapped);
                }
            }
        }
        CloseHandle(event);
        return accepted;
    }

    proto::PipeReply HandleHello()
    {
        proto::PipeReply reply{};
        reply.magic = proto::kPipeMagic;
        reply.struct_size = static_cast<uint32_t>(sizeof(reply));
        reply.protocol_version = proto::kProtocolVersion;
        reply.abi_version = proto::kAbiVersion;
        reply.session_id = session_id;
        reply.screen_generation = generation;

        proto::PipeHello hello{};
        DWORD error = 0;
        if (!ReadExact(pipe, &hello, sizeof(hello), &error)) {
            reply.status = -2; // not connected
            std::wcsncpy(reply.message, L"hello read failed", 127);
            return reply;
        }
        if (hello.magic != proto::kPipeMagic ||
            hello.struct_size < sizeof(proto::PipeHello)) {
            reply.status = -12;
            std::wcsncpy(reply.message, L"bad hello magic/size", 127);
            return reply;
        }
        if (hello.protocol_version != proto::kProtocolVersion ||
            hello.abi_version != proto::kAbiVersion) {
            reply.status = -4;
            std::wcsncpy(reply.message, L"DLL/host ABI mismatch", 127);
            return reply;
        }
        if (hello.expected_session_id != session_id) {
            reply.status = -13;
            std::wcsncpy(reply.message, L"stale session", 127);
            return reply;
        }
        if (client_connected.load(std::memory_order_acquire)) {
            reply.status = -3;
            std::wcsncpy(reply.message, L"device busy", 127);
            return reply;
        }
        reply.status = 0;
        std::wcsncpy(reply.message, L"ok", 127);
        HostLog::Instance().Info(L"client connected, pid=" +
                                 std::to_wstring(hello.client_pid));
        NotifyConnected(hello.client_pid);
        return reply;
    }

    void ServeConnection()
    {
        proto::PipeReply reply = HandleHello();
        DWORD error = 0;
        if (!WriteExact(pipe, &reply, sizeof(reply), &error)) {
            HostLog::Instance().Error(L"pipe reply write failed: " +
                                      proto::Win32ErrorText(error));
            NotifyDisconnected();
            return;
        }
        FlushFileBuffers(pipe);
        if (reply.status != 0) {
            return;
        }

        while (WaitForSingleObject(stop_event, 0) != WAIT_OBJECT_0) {
            if (WaitForSingleObject(stop_event, 200) == WAIT_OBJECT_0) {
                break;
            }
            DWORD available = 0;
            if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
                const DWORD peek_error = GetLastError();
                if (peek_error == ERROR_BROKEN_PIPE ||
                    peek_error == ERROR_PIPE_NOT_CONNECTED) {
                    break;
                }
            }
        }
        NotifyDisconnected();
        HostLog::Instance().Info(L"client disconnected");
    }

    void Run()
    {
        running.store(true, std::memory_order_release);
        std::wstring error;
        // Start() 已经同步创建监听实例；若没有（异常路径），再补一个。
        if (!pipe && !CreateListener(&error)) {
            HostLog::Instance().Error(error);
            running.store(false);
            return;
        }
        while (stop_event &&
               WaitForSingleObject(stop_event, 0) != WAIT_OBJECT_0) {
            if (!WaitForConnection()) {
                if (stop_event &&
                    WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
                    break;
                }
                ClosePipe();
                if (stop_event &&
                    WaitForSingleObject(stop_event, 100) == WAIT_OBJECT_0) {
                    break;
                }
                if (!CreateListener(&error)) {
                    HostLog::Instance().Error(error);
                    if (stop_event &&
                        WaitForSingleObject(stop_event, 500) == WAIT_OBJECT_0) {
                        break;
                    }
                }
                continue;
            }

            ServeConnection();
            ClosePipe();
            if (stop_event &&
                WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
                break;
            }
            if (!CreateListener(&error)) {
                HostLog::Instance().Error(error);
                if (stop_event &&
                    WaitForSingleObject(stop_event, 500) == WAIT_OBJECT_0) {
                    break;
                }
            }
        }
        ClosePipe();
        running.store(false);
    }

    void StopThread()
    {
        if (!thread.joinable()) {
            if (stop_event) {
                CloseHandle(stop_event);
                stop_event = nullptr;
            }
            return;
        }
        SetEvent(stop_event);
        thread.join();
        if (stop_event) {
            CloseHandle(stop_event);
            stop_event = nullptr;
        }
        NotifyDisconnected();
    }
};

IpcServer::IpcServer() : impl_(std::make_unique<Impl>()) {}

IpcServer::~IpcServer()
{
    Stop();
}

void IpcServer::SetCallbacks(ConnectedCallback on_connected,
                             DisconnectedCallback on_disconnected)
{
    impl_->on_connected = std::move(on_connected);
    impl_->on_disconnected = std::move(on_disconnected);
}

bool IpcServer::Start(const proto::IpcNames &names, uint64_t session_id,
                      uint32_t screen_generation, std::wstring *error)
{
    Stop();
    impl_->names = names;
    impl_->session_id = session_id;
    impl_->generation = screen_generation;
    impl_->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl_->stop_event) {
        if (error) {
            *error = L"cannot create IPC stop event";
        }
        return false;
    }
    // 先同步创建监听实例，确保 discovery 发布 Ready 时主机已经可连接。
    if (!impl_->CreateListener(error)) {
        CloseHandle(impl_->stop_event);
        impl_->stop_event = nullptr;
        return false;
    }
    impl_->thread = std::thread(&Impl::Run, impl_.get());
    return true;
}

void IpcServer::Stop()
{
    if (impl_) {
        impl_->StopThread();
    }
}

bool IpcServer::client_connected() const
{
    return impl_ && impl_->client_connected.load(std::memory_order_acquire);
}

uint32_t IpcServer::client_pid() const
{
    return impl_ ? impl_->client_pid.load(std::memory_order_acquire) : 0;
}

} // namespace vscreen::host
