#ifndef VSCREEN_HOST_SCREENSHOT_H
#define VSCREEN_HOST_SCREENSHOT_H

#include <string>

namespace vscreen::transport {
class FrameChannel;
}

namespace vscreen::host {

/* 默认截图路径；VSCREEN_SCREENSHOT_PATH 环境变量可指定精确文件（自动化）。 */
std::wstring MakeScreenshotPath();

/* 从完整 CPU 帧缓存保存 32 位 BMP。不依赖 GPU 回读，不受窗口缩放影响。 */
bool SaveLogicalScreenshot(transport::FrameChannel &frame,
                           const std::wstring &path, std::wstring *error);

} // namespace vscreen::host

#endif
