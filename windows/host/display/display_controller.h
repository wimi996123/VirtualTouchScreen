#ifndef VSCREEN_HOST_DISPLAY_CONTROLLER_H
#define VSCREEN_HOST_DISPLAY_CONTROLLER_H

#include "config.h"
#include "touch_mapper.h"
#include "vscreen_protocol.h"

#include <windows.h>

#include <cstdint>
#include <memory>
#include <string>

namespace vscreen::transport {
class FrameChannel;
}

namespace vscreen::host {

struct DisplayStats {
    bool running = false;
    bool hardware = false;
    bool warp = false;
    std::wstring backend;
    std::wstring adapter;
    std::wstring last_error;
    double present_fps = 0.0;
    double submit_rate = 0.0;
    double upload_mib_per_second = 0.0;
    uint64_t presents = 0;
    uint64_t upload_bytes = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

/*
 * 渲染线程控制器。窗口线程只通过原子的设置/唤醒接口通信；D3D 设备、
 * 交换链、纹理全部属于渲染线程。
 */
class DisplayController {
public:
    DisplayController();
    ~DisplayController();
    DisplayController(const DisplayController &) = delete;
    DisplayController &operator=(const DisplayController &) = delete;

    bool Start(HWND hwnd, const ScreenConfig &config,
               transport::FrameChannel *frame_channel,
               const std::wstring &shader_path, std::wstring *error);
    void Stop();

    void Wake();
    void SetFilter(bool linear);
    void SetScaleMode(touch::ScaleMode mode);
    void SetStatusBarHeight(int32_t height);
    void SetTargetFps(uint32_t fps);

    DisplayStats GetStats() const;
    bool running() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace vscreen::host

#endif
