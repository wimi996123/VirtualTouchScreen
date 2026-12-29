#ifndef VSCREEN_HOST_SCREEN_WINDOW_H
#define VSCREEN_HOST_SCREEN_WINDOW_H

#include "config.h"
#include "mouse_touch.h"

#include <windows.h>

#include <cstdint>
#include <string>

namespace vscreen::host {

class HostApp;

class ScreenWindow {
public:
    enum MenuId {
        kIdFileScreenshot = 40001,
        kIdFileClose = 40002,
        kIdViewFit = 40010,
        kIdView1x = 40011,
        kIdView2x = 40012,
        kIdView3x = 40013,
        kIdViewFullscreen = 40014,
        kIdViewStatusBar = 40015,
    };

    ScreenWindow();
    ~ScreenWindow();
    ScreenWindow(const ScreenWindow &) = delete;
    ScreenWindow &operator=(const ScreenWindow &) = delete;

    bool Create(HINSTANCE instance, HostApp *app, const ScreenConfig &config,
                std::wstring *error);
    void Show();
    void Destroy();

    HWND hwnd() const { return hwnd_; }
    MouseTouch &mouse() { return mouse_; }
    void SetTouchSink(MouseTouch::Sink sink);
    void SetScaleMode(touch::ScaleMode mode, bool notify_app);
    void SetStatusBarVisible(bool visible, bool notify_app);
    void SetFullscreen(bool fullscreen);
    bool fullscreen() const { return fullscreen_; }
    void Layout();
    void RecomputeViewport();
    int32_t status_bar_height() const;
    void SetStatusText(const std::wstring &touch, const std::wstring &render,
                       const std::wstring &client);
    void RefreshMenuChecks();

    static constexpr const wchar_t *kClassName = L"VScreenDisplayWindow";

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam,
                                    LPARAM lparam);
    LRESULT HandleMessage(UINT message, WPARAM wparam, LPARAM lparam);
    bool OnCreate();
    void OnDestroy();
    void OnCommand(int id);
    void UpdateStatusBar();
    void ForceRelease(proto::TouchEventType type);
    void SaveWindowPlacement();

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HWND status_bar_ = nullptr;
    HMENU menu_ = nullptr;
    HostApp *app_ = nullptr;
    ScreenConfig config_{};
    MouseTouch mouse_;
    touch::Viewport viewport_{};
    int32_t status_height_ = 0;
    bool fullscreen_ = false;
    WINDOWPLACEMENT saved_placement_{};
    LONG saved_style_ = 0;
    LONG saved_exstyle_ = 0;
    std::wstring touch_text_;
    std::wstring render_text_;
    std::wstring client_text_;
};

} // namespace vscreen::host

#endif
