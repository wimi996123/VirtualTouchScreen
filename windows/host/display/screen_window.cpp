#include "screen_window.h"

#include "host_app.h"
#include "host_log.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cwchar>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#define DWMWCP_ROUND 2
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#define DWMSBT_MAINWINDOW 2
#define DWMSBT_TRANSIENTWINDOW 3
#endif

namespace vscreen::host {
namespace {

std::wstring FormatLabel(uint32_t format)
{
    switch (format) {
    case 1: return L"RGB565";
    case 2: return L"RGB888";
    case 3: return L"XRGB8888";
    case 4: return L"ARGB8888";
    default: return L"UNKNOWN";
    }
}

int ScaleFactor(touch::ScaleMode mode)
{
    switch (mode) {
    case touch::ScaleMode::Fit: return 1;
    case touch::ScaleMode::OneToOne: return 1;
    case touch::ScaleMode::TwoTimes: return 2;
    case touch::ScaleMode::ThreeTimes: return 3;
    }
    return 1;
}

} // namespace

ScreenWindow::ScreenWindow() = default;

ScreenWindow::~ScreenWindow()
{
    Destroy();
}

void ScreenWindow::SetTouchSink(MouseTouch::Sink sink)
{
    mouse_.SetSink(std::move(sink));
}

bool ScreenWindow::Create(HINSTANCE instance, HostApp *app,
                          const ScreenConfig &config, std::wstring *error)
{
    Destroy();
    instance_ = instance;
    app_ = app;
    config_ = config;
    saved_placement_.length = sizeof(saved_placement_);

    static const bool registered = [] {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_OWNDC;
        wc.lpfnWndProc = &ScreenWindow::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.hbrBackground = CreateSolidBrush(RGB(0, 0, 0));
        wc.lpszClassName = kClassName;
        return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    }();
    if (!registered) {
        if (error) {
            *error = L"RegisterClassEx(display) failed";
        }
        return false;
    }

    const std::wstring title = L"Virtual Touch Screen - " +
                               std::to_wstring(config_.width) + L"x" +
                               std::to_wstring(config_.height) + L" " +
                               FormatLabel(config_.pixel_format);
    hwnd_ = CreateWindowExW(
        0, kClassName, title.c_str(), WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
        CW_USEDEFAULT, 960, 640, nullptr, nullptr, instance, this);
    if (!hwnd_) {
        if (error) {
            *error = L"CreateWindowEx(display) failed";
        }
        return false;
    }

    // Windows 11 亚克力标题栏/外框（best-effort）。Win10 或不支持的 DWM
    // 版本会返回失败，此时保持系统默认边框；不影响 D3D 客户区与触摸。
    const BOOL dark_mode = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_mode,
                          sizeof(dark_mode));
    const int corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner,
                          sizeof(corner));
    const int backdrop = DWMSBT_TRANSIENTWINDOW; // Acrylic
    const HRESULT backdrop_hr =
        DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop,
                              sizeof(backdrop));
    if (FAILED(backdrop_hr)) {
        HostLog::Instance().Info(L"Windows backdrop material unavailable; using default frame");
    }

    // 让固定倍率模式初始窗口尽量贴合内容；Fit 模式给一个舒适的观察窗口。
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int factor = ScaleFactor(config_.scale);
    uint32_t desired_w = config_.width * static_cast<uint32_t>(factor);
    uint32_t desired_h = config_.height * static_cast<uint32_t>(factor);
    if (config_.scale == touch::ScaleMode::Fit) {
        desired_w = std::min<uint32_t>(config_.width, 1000);
        desired_h = std::min<uint32_t>(config_.height, 700);
    }
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor);
    const uint32_t max_w =
        static_cast<uint32_t>(monitor.rcWork.right - monitor.rcWork.left) * 9 / 10;
    const uint32_t max_h =
        static_cast<uint32_t>(monitor.rcWork.bottom - monitor.rcWork.top) * 9 / 10;
    desired_w = std::max<uint32_t>(240, std::min(desired_w, max_w));
    desired_h = std::max<uint32_t>(180, std::min(desired_h, max_h));
    RECT outer{0, 0, static_cast<LONG>(desired_w),
               static_cast<LONG>(desired_h + status_bar_height())};
    AdjustWindowRectEx(&outer, static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE)),
                       menu_ != nullptr,
                       static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE)));
    // AdjustWindowRectEx 的 bMenu 参数已计入菜单栏；不要再额外加 SM_CYMENU。
    const int width = outer.right - outer.left;
    const int height = outer.bottom - outer.top;
    const int x = monitor.rcWork.left +
                  (monitor.rcWork.right - monitor.rcWork.left - width) / 2;
    const int y = monitor.rcWork.top +
                  (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2;
    SetWindowPos(hwnd_, nullptr, x, y, width, height,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    Layout();
    RecomputeViewport();
    RefreshMenuChecks();
    return true;
}

bool ScreenWindow::OnCreate()
{
    menu_ = CreateMenu();
    HMENU file = CreatePopupMenu();
    HMENU view = CreatePopupMenu();
    if (!menu_ || !file || !view) {
        return false;
    }
    AppendMenuW(file, MF_STRING, kIdFileScreenshot, L"保存截图\tF12");
    AppendMenuW(file, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(file, MF_STRING, kIdFileClose, L"关闭屏幕");
    AppendMenuW(view, MF_STRING, kIdViewFit, L"保持宽高比适应");
    AppendMenuW(view, MF_STRING, kIdView1x, L"1:1");
    AppendMenuW(view, MF_STRING, kIdView2x, L"2x");
    AppendMenuW(view, MF_STRING, kIdView3x, L"3x");
    AppendMenuW(view, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(view, MF_STRING, kIdViewFullscreen, L"全屏\tF11");
    AppendMenuW(view, MF_STRING, kIdViewStatusBar, L"状态栏");
    AppendMenuW(menu_, MF_POPUP, reinterpret_cast<UINT_PTR>(file), L"文件");
    AppendMenuW(menu_, MF_POPUP, reinterpret_cast<UINT_PTR>(view), L"视图");
    SetMenu(hwnd_, menu_);

    status_bar_ = CreateWindowExW(
        0, STATUSCLASSNAMEW, nullptr,
        WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP, 0, 0, 0, 0, hwnd_, nullptr,
        instance_, nullptr);
    if (!status_bar_) {
        return false;
    }
    SendMessageW(status_bar_, WM_SETFONT,
                 reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    RECT status_rect{};
    GetWindowRect(status_bar_, &status_rect);
    status_height_ = status_rect.bottom - status_rect.top;
    if (!config_.show_status_bar) {
        ShowWindow(status_bar_, SW_HIDE);
        status_height_ = 0;
    }
    int parts[3] = {250, 550, -1};
    SendMessageW(status_bar_, SB_SETPARTS, 3, reinterpret_cast<LPARAM>(parts));
    touch_text_ = L"触摸: --";
    render_text_ = L"呈现: --";
    client_text_ = L"客户端: 未连接";
    UpdateStatusBar();
    return true;
}

void ScreenWindow::OnDestroy()
{
    if (menu_ && hwnd_) {
        SetMenu(hwnd_, nullptr);
    }
    if (menu_) {
        DestroyMenu(menu_);
        menu_ = nullptr;
    }
    status_bar_ = nullptr; // 子窗口随父窗口销毁
    hwnd_ = nullptr;
}

void ScreenWindow::Show()
{
    if (hwnd_) {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
        SetForegroundWindow(hwnd_);
    }
}

void ScreenWindow::Destroy()
{
    if (hwnd_) {
        HWND hwnd = hwnd_;
        hwnd_ = nullptr;
        SetMenu(hwnd, nullptr);
        DestroyWindow(hwnd);
    }
    if (menu_) {
        DestroyMenu(menu_);
        menu_ = nullptr;
    }
    status_bar_ = nullptr;
}

void ScreenWindow::SetScaleMode(touch::ScaleMode mode, bool notify_app)
{
    config_.scale = mode;
    RefreshMenuChecks();
    RecomputeViewport();
    if (notify_app && app_) {
        app_->OnScaleModeChanged(mode);
    }
}

void ScreenWindow::SetStatusBarVisible(bool visible, bool notify_app)
{
    config_.show_status_bar = visible;
    if (status_bar_) {
        ShowWindow(status_bar_, visible ? SW_SHOW : SW_HIDE);
    }
    RefreshMenuChecks();
    Layout();
    if (notify_app && app_) {
        app_->OnStatusBarToggled(visible);
    }
}

int32_t ScreenWindow::status_bar_height() const
{
    return (config_.show_status_bar && status_bar_) ? status_height_ : 0;
}

void ScreenWindow::Layout()
{
    if (!hwnd_) {
        return;
    }
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int width = std::max<LONG>(0, client.right);
    const int height = std::max<LONG>(0, client.bottom);
    if (status_bar_ && config_.show_status_bar) {
        RECT status_rect{};
        GetWindowRect(status_bar_, &status_rect);
        status_height_ = std::max<LONG>(0, status_rect.bottom - status_rect.top);
        SetWindowPos(status_bar_, nullptr, 0, height - status_height_, width,
                     status_height_, SWP_NOZORDER | SWP_NOACTIVATE);
        SendMessageW(status_bar_, WM_SIZE, 0, 0);
        int parts[3] = {width * 34 / 100, width * 72 / 100, -1};
        SendMessageW(status_bar_, SB_SETPARTS, 3, reinterpret_cast<LPARAM>(parts));
    }
    UpdateStatusBar();
    RecomputeViewport();
    if (app_) {
        app_->OnClientLayoutChanged(status_bar_height());
    }
}

void ScreenWindow::RecomputeViewport()
{
    if (!hwnd_ || !config_.width || !config_.height) {
        return;
    }
    RECT client{};
    GetClientRect(hwnd_, &client);
    viewport_ = touch::ComputeViewport(
        std::max<LONG>(0, client.right), std::max<LONG>(0, client.bottom),
        status_bar_height(), config_.width, config_.height, config_.scale);
    mouse_.Configure(viewport_, config_.width, config_.height);
}

void ScreenWindow::SetStatusText(const std::wstring &touch,
                                 const std::wstring &render,
                                 const std::wstring &client)
{
    touch_text_ = touch;
    render_text_ = render;
    client_text_ = client;
    UpdateStatusBar();
}

void ScreenWindow::UpdateStatusBar()
{
    if (!status_bar_) {
        return;
    }
    SendMessageW(status_bar_, SB_SETTEXTW, 0,
                 reinterpret_cast<LPARAM>(touch_text_.c_str()));
    SendMessageW(status_bar_, SB_SETTEXTW, 1,
                 reinterpret_cast<LPARAM>(render_text_.c_str()));
    SendMessageW(status_bar_, SB_SETTEXTW, 2,
                 reinterpret_cast<LPARAM>(client_text_.c_str()));
}

void ScreenWindow::RefreshMenuChecks()
{
    if (!menu_) {
        return;
    }
    UINT scale_id = kIdViewFit;
    switch (config_.scale) {
    case touch::ScaleMode::Fit: scale_id = kIdViewFit; break;
    case touch::ScaleMode::OneToOne: scale_id = kIdView1x; break;
    case touch::ScaleMode::TwoTimes: scale_id = kIdView2x; break;
    case touch::ScaleMode::ThreeTimes: scale_id = kIdView3x; break;
    }
    CheckMenuRadioItem(menu_, kIdViewFit, kIdView3x, scale_id, MF_BYCOMMAND);
    CheckMenuItem(menu_, kIdViewStatusBar,
                  MF_BYCOMMAND | (config_.show_status_bar ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(menu_, kIdViewFullscreen,
                  MF_BYCOMMAND | (fullscreen_ ? MF_CHECKED : MF_UNCHECKED));
}

void ScreenWindow::ForceRelease(proto::TouchEventType type)
{
    if (mouse_.ForceRelease(type)) {
        if (GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        UpdateStatusBar();
    }
}

void ScreenWindow::SaveWindowPlacement()
{
    if (!hwnd_) {
        return;
    }
    saved_style_ = static_cast<LONG>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    saved_exstyle_ = static_cast<LONG>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
    saved_placement_.length = sizeof(saved_placement_);
    GetWindowPlacement(hwnd_, &saved_placement_);
}

void ScreenWindow::SetFullscreen(bool fullscreen)
{
    if (!hwnd_ || fullscreen_ == fullscreen) {
        return;
    }
    ForceRelease(proto::TouchEventType::Cancel);
    if (fullscreen) {
        SaveWindowPlacement();
        SetMenu(hwnd_, nullptr);
        if (status_bar_) {
            ShowWindow(status_bar_, SW_HIDE);
        }
        SetWindowLongPtrW(hwnd_, GWL_STYLE,
                          static_cast<LONG_PTR>(WS_POPUP | WS_VISIBLE));
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE,
                          static_cast<LONG_PTR>(saved_exstyle_ & ~WS_EX_WINDOWEDGE));
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST),
                        &monitor);
        SetWindowPos(hwnd_, HWND_TOP, monitor.rcMonitor.left,
                     monitor.rcMonitor.top,
                     monitor.rcMonitor.right - monitor.rcMonitor.left,
                     monitor.rcMonitor.bottom - monitor.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        fullscreen_ = true;
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, saved_style_);
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, saved_exstyle_);
        if (menu_) {
            SetMenu(hwnd_, menu_);
        }
        if (status_bar_ && config_.show_status_bar) {
            ShowWindow(status_bar_, SW_SHOW);
        }
        SetWindowPlacement(hwnd_, &saved_placement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        fullscreen_ = false;
    }
    RefreshMenuChecks();
    Layout();
    if (app_) {
        app_->OnFullscreenChanged(fullscreen_);
    }
}

void ScreenWindow::OnCommand(int id)
{
    switch (id) {
    case kIdFileScreenshot:
        if (app_) {
            app_->OnScreenshotRequested();
        }
        break;
    case kIdFileClose:
        if (app_) {
            app_->OnScreenCloseRequested();
        }
        break;
    case kIdViewFit:
        SetScaleMode(touch::ScaleMode::Fit, true);
        break;
    case kIdView1x:
        SetScaleMode(touch::ScaleMode::OneToOne, true);
        break;
    case kIdView2x:
        SetScaleMode(touch::ScaleMode::TwoTimes, true);
        break;
    case kIdView3x:
        SetScaleMode(touch::ScaleMode::ThreeTimes, true);
        break;
    case kIdViewFullscreen:
        SetFullscreen(!fullscreen_);
        break;
    case kIdViewStatusBar:
        SetStatusBarVisible(!config_.show_status_bar, true);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK ScreenWindow::WndProc(HWND hwnd, UINT message, WPARAM wparam,
                                       LPARAM lparam)
{
    ScreenWindow *self =
        reinterpret_cast<ScreenWindow *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto *create = reinterpret_cast<CREATESTRUCTW *>(lparam);
        self = static_cast<ScreenWindow *>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self) {
            self->hwnd_ = hwnd;
        }
    }
    if (self) {
        return self->HandleMessage(message, wparam, lparam);
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

LRESULT ScreenWindow::HandleMessage(UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message) {
    case WM_CREATE:
        if (!OnCreate()) {
            return -1;
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(hwnd_, &paint);
        FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        EndPaint(hwnd_, &paint);
        return 0;
    }
    case WM_SIZE:
        ForceRelease(proto::TouchEventType::Cancel);
        Layout();
        return 0;
    case WM_DPICHANGED: {
        RECT *suggested = reinterpret_cast<RECT *>(lparam);
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left,
                     suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ForceRelease(proto::TouchEventType::Cancel);
        Layout();
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto *info = reinterpret_cast<MINMAXINFO *>(lparam);
        info->ptMinTrackSize.x = 240;
        info->ptMinTrackSize.y = 180;
        return 0;
    }
    case WM_COMMAND:
        OnCommand(LOWORD(wparam));
        return 0;
    case WM_KEYDOWN:
        if (wparam == VK_F11) {
            SetFullscreen(!fullscreen_);
            return 0;
        }
        if (wparam == VK_F12) {
            if (app_) {
                app_->OnScreenshotRequested();
            }
            return 0;
        }
        if (wparam == VK_ESCAPE && fullscreen_) {
            SetFullscreen(false);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd_);
        const int x = GET_X_LPARAM(lparam);
        const int y = GET_Y_LPARAM(lparam);
        if (mouse_.OnDown(x, y)) {
            SetCapture(hwnd_);
            UpdateStatusBar();
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const int x = GET_X_LPARAM(lparam);
        const int y = GET_Y_LPARAM(lparam);
        if (mouse_.pressed() && GetCapture() != hwnd_) {
            ForceRelease(proto::TouchEventType::Cancel);
            return 0;
        }
        if (mouse_.pressed()) {
            mouse_.OnMove(x, y);
            UpdateStatusBar();
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        mouse_.OnUp(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
        if (GetCapture() == hwnd_) {
            ReleaseCapture();
        }
        UpdateStatusBar();
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (mouse_.pressed()) {
            ForceRelease(proto::TouchEventType::Cancel);
        }
        return 0;
    case WM_KILLFOCUS:
        ForceRelease(proto::TouchEventType::Cancel);
        return 0;
    case WM_ACTIVATEAPP:
        if (wparam == FALSE) {
            ForceRelease(proto::TouchEventType::Cancel);
        }
        return 0;
    case WM_DISPLAYCHANGE:
        ForceRelease(proto::TouchEventType::Cancel);
        Layout();
        return 0;
    case WM_CLOSE:
        if (app_) {
            app_->OnScreenCloseRequested();
        }
        return 0;
    case WM_DESTROY:
        OnDestroy();
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

} // namespace vscreen::host
