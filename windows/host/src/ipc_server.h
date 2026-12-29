#ifndef VSCREEN_HOST_IPC_SERVER_H
#define VSCREEN_HOST_IPC_SERVER_H

#include "vscreen_protocol.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace vscreen::host {

/*
 * 单客户端命名管道服务。
 *
 * - 屏幕创建期间保持一个监听实例；有客户端连接后不再创建新实例，因此
 *   第二个客户端拿到 ERROR_PIPE_BUSY，DLL 映射为 VSCREEN_E_DEVICE_BUSY。
 * - 管道只用于占用/版本/会话握手和断线探测；像素与触摸走共享内存/事件。
 * - 客户端断开或进程退出后自动重新监听。
 */
class IpcServer {
public:
    using ConnectedCallback = std::function<void(uint32_t client_pid)>;
    using DisconnectedCallback = std::function<void()>;

    IpcServer();
    ~IpcServer();
    IpcServer(const IpcServer &) = delete;
    IpcServer &operator=(const IpcServer &) = delete;

    void SetCallbacks(ConnectedCallback on_connected,
                      DisconnectedCallback on_disconnected);
    bool Start(const proto::IpcNames &names, uint64_t session_id,
               uint32_t screen_generation, std::wstring *error);
    void Stop();

    bool client_connected() const;
    uint32_t client_pid() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vscreen::host

#endif
