#ifndef VSCREEN_HOST_LOG_H
#define VSCREEN_HOST_LOG_H

#include <string>

namespace vscreen::host {

/*
 * 主机日志：文件位于 %LOCALAPPDATA%\VirtualTouchScreen\logs\host.log，
 * 同时写 OutputDebugStringW。客户端日志由 vscreen.dll 的 VSCREEN_LOG_PATH
 * 独立控制，二者前缀不同，便于区分。
 */
class HostLog {
public:
    static HostLog &Instance();

    bool Initialize(const std::wstring &data_dir, std::wstring *error);
    void Info(const std::wstring &message);
    void Error(const std::wstring &message);
    const std::wstring &path() const { return path_; }

private:
    HostLog() = default;
    void Write(const wchar_t *level, const std::wstring &message);

    std::wstring path_;
    void *file_ = nullptr; // HANDLE，避免在头文件暴露 windows.h
};

} // namespace vscreen::host

#endif
