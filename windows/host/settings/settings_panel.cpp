#include "settings_panel.h"

namespace vscreen::host {

SettingsPanel::~SettingsPanel()
{
    Destroy();
}

bool SettingsPanel::Create(HINSTANCE instance, bool use_webview,
                           const SettingsPanelCallbacks &callbacks,
                           bool hidden, std::wstring *error)
{
    if (use_webview || !hidden) {
        if (error) {
            *error = L"此预览工具使用 CLI 消息窗口。";
        }
        return false;
    }

    constexpr wchar_t class_name[] = L"VScreenSkillCliMessages";
    WNDCLASSW window_class{};
    window_class.lpfnWndProc = &SettingsPanel::WndProc;
    window_class.hInstance = instance;
    window_class.lpszClassName = class_name;
    if (!RegisterClassW(&window_class) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        if (error) {
            *error = L"无法注册 CLI 消息窗口。";
        }
        return false;
    }
    callbacks_ = callbacks;
    hwnd_ = CreateWindowExW(0, class_name, L"", 0, 0, 0, 0, 0,
                            HWND_MESSAGE, nullptr, instance, this);
    if (!hwnd_ && error) {
        *error = L"无法创建 CLI 消息窗口。";
    }
    return hwnd_ != nullptr;
}

void SettingsPanel::Destroy()
{
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

LRESULT CALLBACK SettingsPanel::WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lparam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto *panel = reinterpret_cast<SettingsPanel *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (panel && message == WM_APP + 0x210) {
        panel->callbacks_.on_native_command();
        return 0;
    }
    if (panel && message == WM_CLOSE) {
        panel->callbacks_.on_close();
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

} // namespace vscreen::host
