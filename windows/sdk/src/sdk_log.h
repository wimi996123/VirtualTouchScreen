#ifndef VSCREEN_SDK_LOG_H
#define VSCREEN_SDK_LOG_H

#include <string>

namespace vscreen::sdk {

/*
 * 客户端侧日志：设置环境变量 VSCREEN_LOG_PATH 时追加到 UTF-8 文件，
 * 否则只写 OutputDebugStringW。日志不进入高频像素路径。
 */
void LogDebug(const std::wstring &message);
void LogError(const std::wstring &message);

} // namespace vscreen::sdk

#endif
