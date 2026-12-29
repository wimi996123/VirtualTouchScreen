#ifndef VSCREEN_TRANSPORT_FRAME_CHANNEL_H
#define VSCREEN_TRANSPORT_FRAME_CHANNEL_H

#include "vscreen_protocol.h"

#include <cstdint>
#include <string>
#include <vector>

namespace vscreen::transport {

/*
 * 完整帧共享内存通道。
 *
 * 写者（DLL）与读者（主机渲染线程）都必须持有同一个命名互斥量才能访问
 * dirty 列表或逐行复制帧。GPU 上传、Present 绝不在这里发生。
 */
class FrameChannel {
public:
    FrameChannel() = default;
    ~FrameChannel();
    FrameChannel(const FrameChannel &) = delete;
    FrameChannel &operator=(const FrameChannel &) = delete;

    bool CreateHost(const proto::IpcNames &names, uint32_t width,
                    uint32_t height, proto::PixelFormat format,
                    uint32_t screen_generation, uint64_t session_id,
                    uint64_t host_start_filetime, std::wstring *error);

    bool OpenClient(const proto::DiscoveryBlock &discovery,
                    std::wstring *error);

    void Close();
    bool is_open() const { return view_ != nullptr; }
    bool is_host() const { return host_; }

    proto::SharedHeader *header() const;
    uint8_t *frame() const;
    HANDLE frame_event() const { return frame_event_; }
    HANDLE mutex() const { return mutex_; }

    /*
     * 前置条件：调用方已经完成完整参数校验；这里再做防御性的范围检查。
     * 同步复制后返回；成功表示数据已写入共享完整帧并登记 dirty 区域。
     */
    int32_t WriteRect(int32_t x, int32_t y, uint32_t width, uint32_t height,
                      const void *pixels, uint64_t pixels_size_bytes,
                      uint64_t stride_bytes, uint32_t pixel_format,
                      uint32_t flags);

    /* 主机侧：在锁内复制 dirty 区域到 staging 并清空 dirty。
     * staging 使用 Align4(width*bpp) 行跨度、覆盖整个逻辑帧。 */
    bool SnapshotDirty(std::vector<uint8_t> &staging,
                       std::vector<proto::DirtyRect> &rects,
                       uint32_t *bytes_copied, std::wstring *error);

    bool MarkFullDirty();

    /* 主机侧：复制一份紧密排列的完整逻辑帧（每行 width*bpp），供截图使用。
     * 不修改 dirty 状态，因此不会影响渲染线程。 */
    bool CopyFullFrame(std::vector<uint8_t> &out, std::wstring *error);

    void SetClientConnected(bool connected);
    uint32_t target_pitch() const;
    uint64_t mapping_size() const { return mapping_size_; }

private:
    bool CreateObjects(const proto::IpcNames &names, std::wstring *error);
    bool ValidateHeader(const proto::DiscoveryBlock &discovery,
                        std::wstring *error);
    bool LockFrame(std::wstring *error);
    void UnlockFrame();
    void AddDirtyLocked(int32_t x, int32_t y, uint32_t width, uint32_t height);

    HANDLE mapping_ = nullptr;
    void *view_ = nullptr;
    size_t mapping_size_ = 0;
    HANDLE mutex_ = nullptr;
    HANDLE frame_event_ = nullptr;
    bool host_ = false;
    bool locked_ = false;
};

} // namespace vscreen::transport

#endif
