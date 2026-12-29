#ifndef VSCREEN_HOST_SETTINGS_PANEL_H
#define VSCREEN_HOST_SETTINGS_PANEL_H

#include <windows.h>

#include <functional>
#include <string>

namespace vscreen::host {

struct SettingsPanelCallbacks {
    std::function<std::string(const std::string &)> on_command;
    std::function<void()> on_ready;
    std::function<void()> on_close;
    std::function<void(const std::wstring &)> on_error;
    std::function<void()> on_native_command;
};

/* CLI 用消息窗口把标准输入命令交给渲染主线程。 */
class SettingsPanel {
public:
    ~SettingsPanel();
    bool Create(HINSTANCE instance, bool use_webview,
                const SettingsPanelCallbacks &callbacks,
                bool hidden, std::wstring *error);
    void Destroy();
    void Show() {}
    HWND hwnd() const { return hwnd_; }
    void PostJson(const std::string &) {}
    void SetStatusJson(const std::string &) {}

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    HWND hwnd_ = nullptr;
    SettingsPanelCallbacks callbacks_;
};

} // namespace vscreen::host

#endif
