#ifndef VSCREEN_SDK_CLIENT_CONNECTION_H
#define VSCREEN_SDK_CLIENT_CONNECTION_H

#include "vscreen_protocol.h"
#include "frame_channel.h"
#include "touch_channel.h"

#include <cstdint>
#include <memory>
#include <string>

namespace vscreen::sdk {

/*
 * 一个已经完成握手的客户端会话。对象拥有：
 *   - discovery 的只读快照
 *   - 数据映射/帧互斥量/帧事件（FrameChannel）
 *   - 触摸事件、主机存活事件、主机进程句柄
 *   - 命名管道句柄（用于占用判定和断线探测）
 *
 * 使用 shared_ptr 保护生命周期：连接管理器替换连接时，正在执行的 API 仍
 * 可以安全读取旧映射，直到本调用结束。
 */
class ClientConnection {
public:
    static std::shared_ptr<ClientConnection> Connect(int32_t *status,
                                                     std::wstring *detail);

    ~ClientConnection();
    ClientConnection(const ClientConnection &) = delete;
    ClientConnection &operator=(const ClientConnection &) = delete;

    bool IsAlive() const;
    bool ProbePipe() const;
    void Close();

    proto::SharedHeader *header() const { return frame_.header(); }

    uint32_t width() const;
    uint32_t height() const;
    uint32_t pixel_format() const;
    uint32_t bytes_per_pixel() const;
    uint32_t generation() const;
    uint64_t session_id() const { return session_id_; }

    HANDLE touch_event() const { return touch_event_; }
    HANDLE host_process() const { return host_process_; }

    bool WriteRect(int32_t x, int32_t y, uint32_t width, uint32_t height,
                   const void *pixels, uint64_t pixels_size_bytes,
                   uint64_t stride_bytes, uint32_t pixel_format,
                   uint32_t flags, int32_t *status);

private:
    ClientConnection() = default;

    transport::FrameChannel frame_;
    HANDLE pipe_ = nullptr;
    HANDLE touch_event_ = nullptr;
    HANDLE host_alive_event_ = nullptr;
    HANDLE host_process_ = nullptr;
    uint64_t session_id_ = 0;
    uint32_t generation_ = 0;
};

} // namespace vscreen::sdk

#endif
