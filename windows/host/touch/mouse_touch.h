#ifndef VSCREEN_HOST_MOUSE_TOUCH_H
#define VSCREEN_HOST_MOUSE_TOUCH_H

#include "touch_mapper.h"
#include "vscreen_protocol.h"

#include <cstdint>
#include <functional>

namespace vscreen::host {

/*
 * 单点鼠标触摸状态机。只接受窗口客户区坐标，输出逻辑屏幕坐标。
 *
 * 规则：
 *   - 图像区按下才产生 DOWN；黑边/状态栏按下不触发。
 *   - 按住时移动产生 MOVE；拖出图像区时坐标钳制到最近边缘。
 *   - 松开产生 UP；捕获丢失/失焦产生 CANCEL 并强制 pressed=false。
 *   - 未按下时移动不产生事件。
 */
class MouseTouch {
public:
    using Sink = std::function<void(proto::TouchEventType type, int32_t x,
                                    int32_t y, bool pressed)>;

    void SetSink(Sink sink) { sink_ = std::move(sink); }
    void Configure(const touch::Viewport &viewport, uint32_t logical_width,
                   uint32_t logical_height);
    void Reset();

    bool OnDown(int32_t client_x, int32_t client_y);
    bool OnMove(int32_t client_x, int32_t client_y);
    bool OnUp(int32_t client_x, int32_t client_y);
    bool ForceRelease(proto::TouchEventType type);

    bool pressed() const { return pressed_; }
    int32_t last_x() const { return last_x_; }
    int32_t last_y() const { return last_y_; }

private:
    void Emit(proto::TouchEventType type, int32_t x, int32_t y, bool pressed,
              bool dedupe);

    Sink sink_;
    touch::Viewport viewport_{};
    uint32_t logical_width_ = 0;
    uint32_t logical_height_ = 0;
    bool pressed_ = false;
    int32_t last_x_ = 0;
    int32_t last_y_ = 0;
};

} // namespace vscreen::host

#endif
