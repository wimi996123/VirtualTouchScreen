/*
 * touch_mapper.h - 鼠标/客户区像素坐标到逻辑屏幕坐标的纯函数映射
 *
 * 本模块不创建窗口、不读取全局状态、不调用 Windows API，可以被主机窗口、
 * 触摸状态机和单元测试共同复用。
 *
 * 坐标系约定：
 *   - 客户区原点在左上角，x 向右、y 向下，单位为像素（客户区已经是物理
 *     像素，因此本模块不处理 DPI，由调用方完成 DPI 换算）。
 *   - 逻辑屏幕原点同样在左上角，有效范围是
 *       0 <= x < logical_width，0 <= y < logical_height。
 *   - 状态栏位于客户区底部，高度为 status_bar_height；扣除状态栏后的区域
 *     才是图像可用区域。状态栏内、以及 Fit 模式的黑边内都不产生触摸。
 *
 * 缩放模式：
 *   - Fit：在可用区域内保持逻辑宽高比，完整显示，居中留黑边。
 *   - OneToOne / TwoTimes / ThreeTimes：逻辑像素分别按 1/2/3 倍显示。
 *     内容小于可用区域时居中留边；内容大于可用区域时水平居中裁切、垂直
 *     贴住状态栏上沿并裁切顶部，保证状态栏区域永远不会被命中。
 *
 * 像素归属与取整：
 *   - Fit 的显示尺寸使用 double 计算后向上取整（ceil），保证缩放后的内容
 *     完整覆盖逻辑像素，不会在右/下边留下不到 1 像素的缝隙。
 *   - 映射使用 double：logical = floor((client - content_origin) / scale)。
 *     因此放大时右/下边像素归前一个逻辑像素，例如 2 倍时客户区 x=2 映射
 *     到逻辑 x=1；1:1 时最后一个客户区像素正好映射到 width-1/height-1。
 *   - 所有输出都会被严格钳制到 [0, width-1] / [0, height-1]。
 *
 * Viewport 中 content_* 表示按 scale 缩放后的完整图像矩形（客户区像素），
 * 它可能超出客户区的左、上、右边（窗口小于内容时），但底边不会进入状态
 * 栏。invalid 的 Viewport 所有字段为 0，调用方不应继续使用。
 */
#ifndef VSCREEN_TOUCH_TOUCH_MAPPER_H
#define VSCREEN_TOUCH_TOUCH_MAPPER_H

#include <cstdint>

namespace vscreen::touch {

/* 图像在可用区域内的缩放方式。 */
enum class ScaleMode {
    Fit,        /* 保持宽高比，完整显示，居中留黑边 */
    OneToOne,   /* 1 个逻辑像素 = 1 个客户区像素 */
    TwoTimes,   /* 1 个逻辑像素 = 2 个客户区像素 */
    ThreeTimes, /* 1 个逻辑像素 = 3 个客户区像素 */
};

/*
 * 一次布局计算的完整结果。
 *
 * client_width / client_height 是传入的客户区尺寸（含状态栏）。
 * content_x / content_y 是缩放后图像左上角在客户区中的像素坐标，窗口小于
 * 内容时可以为负；content_width / content_height 是缩放后的完整图像尺寸，
 * 不会被客户区裁小，便于渲染端直接把完整帧缓冲贴到该矩形。
 * scale_x / scale_y 是“逻辑像素 -> 客户区像素”的倍数，Fit 模式下两者相等。
 */
struct Viewport {
    std::int32_t client_width{0};
    std::int32_t client_height{0};
    std::int32_t content_x{0};
    std::int32_t content_y{0};
    std::int32_t content_width{0};
    std::int32_t content_height{0};
    double scale_x{0.0};
    double scale_y{0.0};
    bool valid{false};
};

/*
 * 根据客户区尺寸、状态栏高度、逻辑屏幕尺寸和缩放模式计算布局。
 *
 * 无效输入返回 valid == false（其余字段保持 0）：
 *   - client_width <= 0 或 client_height <= 0；
 *   - logical_width == 0 或 logical_height == 0；
 *   - 扣除状态栏后可用高度 <= 0（状态栏高于或等于客户区高度）；
 *   - 缩放后的内容尺寸超出 int32 可表示范围（正常 16..4096 逻辑尺寸不会
 *     触发）；
 *   - mode 不是已定义的枚举值。
 *
 * status_bar_height 为负数时按 0 处理，避免错误参数把图像区域变大。
 */
Viewport ComputeViewport(std::int32_t client_width,
                         std::int32_t client_height,
                         std::int32_t status_bar_height,
                         std::uint32_t logical_width,
                         std::uint32_t logical_height,
                         ScaleMode mode);

/*
 * 把客户区像素坐标映射为逻辑坐标。
 *
 * 返回 true 表示坐标落在当前可见的图像区域内（既在客户区内，也在图像
 * 矩形内，且不在状态栏/黑边中）；返回 false 时调用方应按“未命中”处理，
 * 且 out_x/out_y 会被置 0（指针非空时）。
 *
 * 输出始终满足 0 <= x < logical_width、0 <= y < logical_height。
 * out_x/out_y 可以为空，对应坐标不写回。
 */
bool ClientToLogical(const Viewport &viewport,
                     std::int32_t client_x,
                     std::int32_t client_y,
                     std::uint32_t logical_width,
                     std::uint32_t logical_height,
                     std::int32_t *out_x,
                     std::int32_t *out_y);

/*
 * 捕获状态（鼠标按住并拖出图像区）使用的映射。
 *
 * 与 ClientToLogical 不同，本函数不返回 false：把客户区坐标先钳制到当前
 * 可见图像区域（图像矩形与客户区的交集）的最近边缘，再做映射，最后把结果
 * 钳制到 [0, width-1] / [0, height-1]。因此把鼠标拖到状态栏、黑边或窗口
 * 外时，输出仍保持为最近边缘上的有效逻辑坐标。
 *
 * Viewport 无效或逻辑尺寸为 0 时输出 (0, 0)。
 */
void ClientToLogicalClamped(const Viewport &viewport,
                            std::int32_t client_x,
                            std::int32_t client_y,
                            std::uint32_t logical_width,
                            std::uint32_t logical_height,
                            std::int32_t *out_x,
                            std::int32_t *out_y);

} // namespace vscreen::touch

#endif /* VSCREEN_TOUCH_TOUCH_MAPPER_H */
