#include "mouse_touch.h"

namespace vscreen::host {

void MouseTouch::Configure(const touch::Viewport &viewport,
                           uint32_t logical_width, uint32_t logical_height)
{
    viewport_ = viewport;
    logical_width_ = logical_width;
    logical_height_ = logical_height;
    if (!viewport.valid) {
        ForceRelease(proto::TouchEventType::Cancel);
    }
}

void MouseTouch::Reset()
{
    pressed_ = false;
    last_x_ = 0;
    last_y_ = 0;
}

void MouseTouch::Emit(proto::TouchEventType type, int32_t x, int32_t y,
                      bool pressed, bool dedupe)
{
    if (dedupe && x == last_x_ && y == last_y_) {
        return;
    }
    last_x_ = x;
    last_y_ = y;
    if (sink_) {
        sink_(type, x, y, pressed);
    }
}

bool MouseTouch::OnDown(int32_t client_x, int32_t client_y)
{
    if (pressed_ || !viewport_.valid) {
        return false;
    }
    int32_t x = 0;
    int32_t y = 0;
    if (!touch::ClientToLogical(viewport_, client_x, client_y, logical_width_,
                                logical_height_, &x, &y)) {
        return false;
    }
    pressed_ = true;
    last_x_ = x;
    last_y_ = y;
    Emit(proto::TouchEventType::Down, x, y, true, false);
    return true;
}

bool MouseTouch::OnMove(int32_t client_x, int32_t client_y)
{
    if (!pressed_) {
        return false;
    }
    int32_t x = 0;
    int32_t y = 0;
    touch::ClientToLogicalClamped(viewport_, client_x, client_y, logical_width_,
                                  logical_height_, &x, &y);
    Emit(proto::TouchEventType::Move, x, y, true, true);
    return true;
}

bool MouseTouch::OnUp(int32_t client_x, int32_t client_y)
{
    if (!pressed_) {
        return false;
    }
    int32_t x = last_x_;
    int32_t y = last_y_;
    touch::ClientToLogicalClamped(viewport_, client_x, client_y, logical_width_,
                                  logical_height_, &x, &y);
    pressed_ = false;
    Emit(proto::TouchEventType::Up, x, y, false, false);
    return true;
}

bool MouseTouch::ForceRelease(proto::TouchEventType type)
{
    if (!pressed_) {
        return false;
    }
    // 使用最后有效坐标；不把 CANCEL 变成一次意外 DOWN。
    pressed_ = false;
    if (sink_) {
        sink_(type, last_x_, last_y_, false);
    }
    return true;
}

} // namespace vscreen::host
