#include "touch_mapper.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace vscreen::touch {
namespace {

/* Viewport 的内容尺寸字段是 int32；超过该范围直接判为无效布局。 */
constexpr std::int64_t kMaxContentDimension =
    static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());

/* 以 2 为除数的向下取整；C++ 的 / 对负数向 0 截断，所以单独处理。 */
constexpr std::int64_t FloorDiv2(std::int64_t value) noexcept
{
    return value >= 0 ? value / 2 : -((-value + 1) / 2);
}

/* 把 value 限制到 [low, high]。调用方保证 low <= high。 */
std::int64_t ClampRange(std::int64_t value, std::int64_t low, std::int64_t high) noexcept
{
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}

/*
 * 单轴映射：local 是相对图像左上角的客户区像素偏移。
 *
 * 使用 floor 而不是四舍五入：放大时右/下边像素归前一个逻辑像素，1:1 时
 * 最后一个像素正好落在 logical_size - 1。最后再钳制一次，既处理 Fit 模式
 * 下 double 的微小误差，也保证输出严格位于 [0, logical_size - 1]。
 */
std::int32_t MapAxis(std::int64_t local, double scale, std::uint32_t logical_size)
{
    if (logical_size == 0u || !(scale > 0.0)) {
        return 0;
    }

    double maximum = static_cast<double>(logical_size - 1u);
    const double int32_maximum =
        static_cast<double>(std::numeric_limits<std::int32_t>::max());
    if (maximum > int32_maximum) {
        /* 输出类型是 int32；逻辑尺寸超过 2^31 时最多给到 int32 上限。 */
        maximum = int32_maximum;
    }

    double mapped = std::floor(static_cast<double>(local) / scale);
    if (!(mapped >= 0.0)) { /* 同时把 NaN 当作 0 */
        mapped = 0.0;
    } else if (mapped > maximum) {
        mapped = maximum;
    }
    return static_cast<std::int32_t>(mapped);
}

bool IsUsableViewport(const Viewport &viewport,
                      std::uint32_t logical_width,
                      std::uint32_t logical_height)
{
    return viewport.valid && logical_width > 0u && logical_height > 0u &&
           viewport.content_width > 0 && viewport.content_height > 0 &&
           viewport.scale_x > 0.0 && viewport.scale_y > 0.0 &&
           std::isfinite(viewport.scale_x) && std::isfinite(viewport.scale_y);
}

void ClearOutputs(std::int32_t *out_x, std::int32_t *out_y)
{
    if (out_x != nullptr) {
        *out_x = 0;
    }
    if (out_y != nullptr) {
        *out_y = 0;
    }
}

} // namespace

Viewport ComputeViewport(std::int32_t client_width,
                         std::int32_t client_height,
                         std::int32_t status_bar_height,
                         std::uint32_t logical_width,
                         std::uint32_t logical_height,
                         ScaleMode mode)
{
    Viewport viewport;

    if (client_width <= 0 || client_height <= 0) {
        return viewport;
    }
    if (logical_width == 0u || logical_height == 0u) {
        return viewport;
    }

    /* 状态栏固定在客户区底部；负数按 0 处理，不让错误参数扩大图像区。 */
    const std::int32_t bar_height = status_bar_height > 0 ? status_bar_height : 0;
    const std::int64_t available_height =
        static_cast<std::int64_t>(client_height) - static_cast<std::int64_t>(bar_height);
    if (available_height <= 0) {
        return viewport;
    }

    double scale = 1.0;
    std::int64_t content_width = 0;
    std::int64_t content_height = 0;

    switch (mode) {
    case ScaleMode::Fit: {
        const double scale_for_width =
            static_cast<double>(client_width) / static_cast<double>(logical_width);
        const double scale_for_height =
            static_cast<double>(available_height) / static_cast<double>(logical_height);
        scale = scale_for_width < scale_for_height ? scale_for_width : scale_for_height;
        if (!(scale > 0.0) || !std::isfinite(scale)) {
            return viewport;
        }
        /*
         * 显示尺寸向上取整，保证缩放后的内容覆盖整个逻辑范围；由于
         * scale 取自宽/高两个方向的最小值，ceil 后仍不会超过可用区域。
         */
        content_width = static_cast<std::int64_t>(
            std::ceil(static_cast<double>(logical_width) * scale));
        content_height = static_cast<std::int64_t>(
            std::ceil(static_cast<double>(logical_height) * scale));
        /* 防御浮点舍入造成的 +1：Fit 的内容绝不能超过可用区域。 */
        if (content_width > client_width) {
            content_width = client_width;
        }
        if (content_height > available_height) {
            content_height = available_height;
        }
        break;
    }
    case ScaleMode::OneToOne:
        scale = 1.0;
        content_width = static_cast<std::int64_t>(logical_width);
        content_height = static_cast<std::int64_t>(logical_height);
        break;
    case ScaleMode::TwoTimes:
        scale = 2.0;
        content_width = static_cast<std::int64_t>(logical_width) * 2;
        content_height = static_cast<std::int64_t>(logical_height) * 2;
        break;
    case ScaleMode::ThreeTimes:
        scale = 3.0;
        content_width = static_cast<std::int64_t>(logical_width) * 3;
        content_height = static_cast<std::int64_t>(logical_height) * 3;
        break;
    default:
        /* 非法枚举值（调用方强转）视为无效布局，避免产生误导坐标。 */
        return viewport;
    }

    if (content_width < 1 || content_height < 1 ||
        content_width > kMaxContentDimension || content_height > kMaxContentDimension) {
        return viewport;
    }

    /*
     * 水平方向始终居中：内容比客户区宽时 content_x 为负，左右同时裁切。
     * 垂直方向在内容较小时居中；内容高于可用区域时贴住状态栏上沿
     * （content_y = available_height - content_height），裁切顶部。这样
     * 图像矩形的底边永远不会进入底部状态栏，命中测试无需再知道状态栏高度。
     */
    const std::int64_t width_extra = static_cast<std::int64_t>(client_width) - content_width;
    const std::int64_t height_extra = available_height - content_height;
    const std::int64_t content_x = FloorDiv2(width_extra);
    const std::int64_t content_y =
        height_extra >= 0 ? FloorDiv2(height_extra) : height_extra;

    viewport.client_width = client_width;
    viewport.client_height = client_height;
    viewport.content_x = static_cast<std::int32_t>(content_x);
    viewport.content_y = static_cast<std::int32_t>(content_y);
    viewport.content_width = static_cast<std::int32_t>(content_width);
    viewport.content_height = static_cast<std::int32_t>(content_height);
    viewport.scale_x = scale;
    viewport.scale_y = scale;
    viewport.valid = true;
    return viewport;
}

bool ClientToLogical(const Viewport &viewport,
                     std::int32_t client_x,
                     std::int32_t client_y,
                     std::uint32_t logical_width,
                     std::uint32_t logical_height,
                     std::int32_t *out_x,
                     std::int32_t *out_y)
{
    if (!IsUsableViewport(viewport, logical_width, logical_height)) {
        ClearOutputs(out_x, out_y);
        return false;
    }

    /* 客户区之外（例如捕获时拖出窗口）不属于图像显示区。 */
    if (client_x < 0 || client_x >= viewport.client_width ||
        client_y < 0 || client_y >= viewport.client_height) {
        ClearOutputs(out_x, out_y);
        return false;
    }

    const std::int64_t local_x =
        static_cast<std::int64_t>(client_x) - static_cast<std::int64_t>(viewport.content_x);
    const std::int64_t local_y =
        static_cast<std::int64_t>(client_y) - static_cast<std::int64_t>(viewport.content_y);

    /* 右/下边界为开区间：content_x + content_width 已经超出图像。 */
    if (local_x < 0 || local_x >= viewport.content_width ||
        local_y < 0 || local_y >= viewport.content_height) {
        ClearOutputs(out_x, out_y);
        return false;
    }

    if (out_x != nullptr) {
        *out_x = MapAxis(local_x, viewport.scale_x, logical_width);
    }
    if (out_y != nullptr) {
        *out_y = MapAxis(local_y, viewport.scale_y, logical_height);
    }
    return true;
}

void ClientToLogicalClamped(const Viewport &viewport,
                            std::int32_t client_x,
                            std::int32_t client_y,
                            std::uint32_t logical_width,
                            std::uint32_t logical_height,
                            std::int32_t *out_x,
                            std::int32_t *out_y)
{
    if (out_x == nullptr && out_y == nullptr) {
        return;
    }
    if (!IsUsableViewport(viewport, logical_width, logical_height)) {
        ClearOutputs(out_x, out_y);
        return;
    }

    /*
     * 可见图像区域 = 完整图像矩形与客户区的交集。窗口小于内容时图像可能
     * 超出左/上/右边，此时“最近边缘”取客户区内实际可见的那一条边。
     * 状态栏在图像矩形下方（见 ComputeViewport），因此底部交集也会排除
     * 状态栏。
     */
    const std::int64_t content_right =
        static_cast<std::int64_t>(viewport.content_x) + viewport.content_width;
    const std::int64_t content_bottom =
        static_cast<std::int64_t>(viewport.content_y) + viewport.content_height;

    const std::int64_t visible_left =
        std::max<std::int64_t>(static_cast<std::int64_t>(viewport.content_x), 0);
    const std::int64_t visible_top =
        std::max<std::int64_t>(static_cast<std::int64_t>(viewport.content_y), 0);
    const std::int64_t visible_right =
        std::min<std::int64_t>(content_right, viewport.client_width) - 1;
    const std::int64_t visible_bottom =
        std::min<std::int64_t>(content_bottom, viewport.client_height) - 1;

    if (visible_right < visible_left || visible_bottom < visible_top) {
        /* 理论上有效 Viewport 不会发生；防御性处理，避免越界映射。 */
        ClearOutputs(out_x, out_y);
        return;
    }

    const std::int64_t clamped_x = ClampRange(client_x, visible_left, visible_right);
    const std::int64_t clamped_y = ClampRange(client_y, visible_top, visible_bottom);
    const std::int64_t local_x =
        clamped_x - static_cast<std::int64_t>(viewport.content_x);
    const std::int64_t local_y =
        clamped_y - static_cast<std::int64_t>(viewport.content_y);

    if (out_x != nullptr) {
        *out_x = MapAxis(local_x, viewport.scale_x, logical_width);
    }
    if (out_y != nullptr) {
        *out_y = MapAxis(local_y, viewport.scale_y, logical_height);
    }
}

} // namespace vscreen::touch
