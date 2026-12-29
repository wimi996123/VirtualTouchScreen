#include "host_app.h"

#include "display/display_controller.h"
#include "display/screen_window.h"
#include "host_log.h"
#include "ipc_server.h"
#include "screenshot.h"
#include "settings_panel.h"

#include "discovery.h"
#include "frame_channel.h"
#include "touch_channel.h"

#include "json.hpp"

#include <psapi.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>

namespace vscreen::host {

using nlohmann::json;

HostApp *HostApp::instance_ptr_ = nullptr;

namespace {

std::string ToUtf8(const std::wstring &value)
{
    if (value.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1,
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 1) {
        return {};
    }
    std::string result(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, result.data(), length,
                        nullptr, nullptr);
    return result;
}

std::wstring FromUtf8(const std::string &value)
{
    if (value.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr,
                                           0);
    if (length <= 1) {
        return {};
    }
    std::wstring result(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, result.data(), length);
    return result;
}

const char *FormatName(uint32_t format)
{
    switch (format) {
    case 1: return "rgb565";
    case 2: return "rgb888";
    case 3: return "xrgb8888";
    case 4: return "argb8888";
    default: return "unknown";
    }
}

const char *ScaleName(touch::ScaleMode mode)
{
    switch (mode) {
    case touch::ScaleMode::Fit: return "fit";
    case touch::ScaleMode::OneToOne: return "1x";
    case touch::ScaleMode::TwoTimes: return "2x";
    case touch::ScaleMode::ThreeTimes: return "3x";
    }
    return "fit";
}

uint32_t BytesPerPixel(uint32_t format)
{
    switch (format) {
    case 1: return 2;
    case 2: return 3;
    case 3:
    case 4: return 4;
    default: return 0;
    }
}

json ConfigToJson(const ScreenConfig &config)
{
    return json{
        {"width", config.width},
        {"height", config.height},
        {"format", FormatName(config.pixel_format)},
        {"fps", config.target_fps},
        {"scale", ScaleName(config.scale)},
        {"linear", config.linear_filter},
        {"status_bar", config.show_status_bar},
        {"allow_warp", config.allow_warp},
    };
}

bool ConfigFromJson(const json &value, ScreenConfig *config, std::wstring *error)
{
    if (!config || !value.is_object()) {
        if (error) {
            *error = L"配置对象无效";
        }
        return false;
    }
    ScreenConfig result = *config;
    try {
        result.width = value.value("width", result.width);
        result.height = value.value("height", result.height);
        result.target_fps = value.value("fps", result.target_fps);
        result.linear_filter = value.value("linear", result.linear_filter);
        result.show_status_bar = value.value("status_bar", result.show_status_bar);
        result.allow_warp = value.value("allow_warp", result.allow_warp);
        const std::string format = value.value("format", "xrgb8888");
        const std::string scale = value.value("scale", "fit");
        if (!ParsePixelFormat(format, &result.pixel_format)) {
            if (error) {
                *error = L"像素格式无效";
            }
            return false;
        }
        if (!ParseScaleMode(scale, &result.scale)) {
            if (error) {
                *error = L"缩放模式无效";
            }
            return false;
        }
    } catch (const std::exception &e) {
        if (error) {
            *error = L"配置类型错误: " + FromUtf8(e.what());
        }
        return false;
    }
    if (!ValidateConfig(result, error)) {
        return false;
    }
    *config = result;
    return true;
}

json CommandResult(bool ok, const std::wstring &message,
                   const json &extra = json::object())
{
    json result{
        {"type", "command_result"},
        {"ok", ok},
        {"message", ToUtf8(message)},
    };
    if (extra.is_object()) {
        for (auto it = extra.begin(); it != extra.end(); ++it) {
            result[it.key()] = it.value();
        }
    }
    return result;
}

} // namespace

HostApp::HostApp()
{
    instance_ptr_ = this;
}

HostApp::~HostApp()
{
    KillTimer(panel_ ? panel_->hwnd() : nullptr, 1);
    DestroyScreen();
    if (panel_) {
        panel_->Destroy();
        panel_.reset();
    }
    if (instance_mutex_) {
        ReleaseMutex(instance_mutex_);
        CloseHandle(instance_mutex_);
        instance_mutex_ = nullptr;
    }
    instance_ptr_ = nullptr;
}

bool HostApp::Initialize(HINSTANCE instance, const HostStartupOptions &options,
                         std::wstring *error)
{
    instance_ = instance;
    options_ = options;

    std::wstring log_error;
    if (!HostLog::Instance().Initialize(DataDirectory(), &log_error)) {
        // 日志失败不是致命错误，界面仍可工作。
        SetError(log_error);
    }
    HostLog::Instance().Info(L"VirtualTouchScreen host starting");

    if (!EnsureSingleInstance(error)) {
        return false;
    }

    std::wstring warning;
    LoadConfig(&config_, &warning);
    if (!warning.empty()) {
        SetError(warning);
    }
    if (options_.auto_screen || options_.override_config) {
        config_ = options_.auto_config;
    }

    panel_ = std::make_unique<SettingsPanel>();
    SettingsPanelCallbacks callbacks;
    callbacks.on_command = [this](const std::string &message) {
        return HandleWebCommand(message);
    };
    callbacks.on_ready = [this] { OnPanelReady(); };
    callbacks.on_close = [this] { OnPanelClose(); };
    callbacks.on_error = [this](const std::wstring &message) {
        OnPanelError(message);
    };
    callbacks.on_native_command = [this] { ProcessCliQueue(); };
    std::wstring panel_error;
    if (!panel_->Create(instance_, options_.use_webview, callbacks,
                        options_.hide_control, &panel_error)) {
        if (error) {
            *error = panel_error;
        }
        return false;
    }
    if (!options_.hide_control) {
        panel_->Show();
    }
    SetTimer(panel_->hwnd(), 1, 200, &HostApp::TimerProc);

    if (options_.auto_screen) {
        std::wstring screen_error;
        if (!CreateScreen(config_, &screen_error)) {
            SetError(screen_error);
            HostLog::Instance().Error(L"auto screen failed: " + screen_error);
        }
    }
    return true;
}

int HostApp::Run()
{
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    KillTimer(panel_ ? panel_->hwnd() : nullptr, 1);
    return static_cast<int>(message.wParam);
}

void HostApp::RequestShutdown()
{
    if (shutting_down_) {
        return;
    }
    shutting_down_ = true;
    KillTimer(panel_ ? panel_->hwnd() : nullptr, 1);
    PostQuitMessage(0);
}

bool HostApp::EnsureSingleInstance(std::wstring *error)
{
    const std::wstring name = proto::InstanceMutexName();
    instance_mutex_ = CreateMutexW(nullptr, FALSE, name.c_str());
    if (!instance_mutex_) {
        if (error) {
            *error = L"CreateMutex(instance) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    const DWORD wait = WaitForSingleObject(instance_mutex_, 0);
    if (wait == WAIT_TIMEOUT) {
        if (error) {
            *error = L"VirtualTouchScreen 已在当前用户会话中运行。";
        }
        CloseHandle(instance_mutex_);
        instance_mutex_ = nullptr;
        return false;
    }
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        if (error) {
            *error = L"等待实例互斥量失败: " +
                     proto::Win32ErrorText(GetLastError());
        }
        CloseHandle(instance_mutex_);
        instance_mutex_ = nullptr;
        return false;
    }
    return true;
}

void HostApp::PostConfigToPanel()
{
    if (panel_ && panel_ready_.load(std::memory_order_acquire)) {
        panel_->PostJson(
            json{{"type", "config"}, {"config", ConfigToJson(config_)}}.dump());
    }
}

void HostApp::SetError(const std::wstring &error)
{
    {
        std::lock_guard<std::mutex> lock(error_mutex_);
        last_error_ = error;
    }
    if (!error.empty()) {
        HostLog::Instance().Error(error);
    }
}

void HostApp::OnPanelReady()
{
    HostLog::Instance().Info(L"WebView2 control panel ready (JS handshake)");
    panel_ready_.store(true, std::memory_order_release);
    if (panel_) {
        panel_->PostJson(BuildHelloJson());
        panel_->SetStatusJson(BuildStatusJson());
    }
}

void HostApp::OnPanelClose()
{
    RequestShutdown();
}

void HostApp::OnPanelError(const std::wstring &error)
{
    SetError(error);
}

std::wstring HostApp::ShaderPath() const
{
    return ExecutableDirectory() + L"\\shaders\\vscreen.hlsl";
}

bool HostApp::CreateScreen(const ScreenConfig &config, std::wstring *error)
{
    if (client_connected_.load(std::memory_order_acquire)) {
        if (error) {
            *error = L"客户端连接期间不能重建屏幕；请先关闭屏幕或退出客户端。";
        }
        return false;
    }
    if (!ValidateConfig(config, error)) {
        return false;
    }
    DestroyScreen();

    config_ = config;
    session_id_ = proto::CreateSessionId();
    if (session_id_ == 0) {
        if (error) {
            *error = L"无法生成主机会话 ID";
        }
        return false;
    }
    ++generation_;
    const proto::IpcNames names = proto::MakeIpcNames(session_id_);

    touch_event_ = CreateEventW(nullptr, FALSE, FALSE, names.touch_event.c_str());
    host_alive_event_ =
        CreateEventW(nullptr, TRUE, FALSE, names.host_alive_event.c_str());
    if (!touch_event_ || !host_alive_event_) {
        if (error) {
            *error = L"创建触摸/存活事件失败: " +
                     proto::Win32ErrorText(GetLastError());
        }
        DestroyScreen();
        return false;
    }
    SetEvent(host_alive_event_);

    frame_ = std::make_unique<transport::FrameChannel>();
    if (!frame_->CreateHost(names, config.width, config.height,
                            static_cast<proto::PixelFormat>(config.pixel_format),
                            generation_, session_id_,
                            proto::CurrentProcessStartTime(), error)) {
        DestroyScreen();
        return false;
    }

    screen_ = std::make_unique<ScreenWindow>();
    if (!screen_->Create(instance_, this, config, error)) {
        DestroyScreen();
        return false;
    }
    screen_->SetTouchSink([this](proto::TouchEventType type, int32_t x, int32_t y,
                                 bool pressed) {
        if (!cli_touch_active_ && (type == proto::TouchEventType::Down || touch_pressed_)) {
            PublishTouch(type, x, y, pressed);
        }
    });

    ipc_ = std::make_unique<IpcServer>();
    ipc_->SetCallbacks(
        [this](uint32_t pid) {
            client_connected_.store(true, std::memory_order_release);
            client_pid_.store(pid, std::memory_order_release);
            if (frame_) {
                frame_->SetClientConnected(true);
            }
        },
        [this] {
            client_connected_.store(false, std::memory_order_release);
            client_pid_.store(0, std::memory_order_release);
            if (frame_) {
                frame_->SetClientConnected(false);
            }
        });
    if (!ipc_->Start(names, session_id_, generation_, error)) {
        DestroyScreen();
        return false;
    }

    display_ = std::make_unique<DisplayController>();
    if (!display_->Start(screen_->hwnd(), config, frame_.get(), ShaderPath(),
                         error)) {
        DestroyScreen();
        return false;
    }
    display_->SetStatusBarHeight(screen_->status_bar_height());

    discovery_ = std::make_unique<transport::DiscoveryPublisher>();
    if (!discovery_->Create(error) ||
        !discovery_->PublishReady(session_id_, generation_, config.width,
                                  config.height,
                                  static_cast<proto::PixelFormat>(
                                      config.pixel_format),
                                  BytesPerPixel(config.pixel_format),
                                  frame_->mapping_size(), names, error)) {
        DestroyScreen();
        return false;
    }

    screen_active_ = true;
    screen_->Show();
    {
        std::lock_guard<std::mutex> lock(error_mutex_);
        last_error_.clear();
    }
    HostLog::Instance().Info(
        L"screen created: " + std::to_wstring(config.width) + L"x" +
        std::to_wstring(config.height) + L" format=" +
        FromUtf8(FormatName(config.pixel_format)) + L" generation=" +
        std::to_wstring(generation_));
    return true;
}

void HostApp::DestroyScreen()
{
    pending_close_screen_ = false;
    if (discovery_) {
        discovery_->MarkStopping();
    }
    if (host_alive_event_) {
        ResetEvent(host_alive_event_);
    }
    if (ipc_) {
        ipc_->Stop();
        ipc_.reset();
    }
    if (display_) {
        display_->Stop();
        display_.reset();
    }
    if (screen_) {
        screen_->Destroy();
        screen_.reset();
    }
    if (frame_) {
        frame_->Close();
        frame_.reset();
    }
    if (discovery_) {
        discovery_->Close();
        discovery_.reset();
    }
    if (touch_event_) {
        CloseHandle(touch_event_);
        touch_event_ = nullptr;
    }
    if (host_alive_event_) {
        CloseHandle(host_alive_event_);
        host_alive_event_ = nullptr;
    }
    screen_active_ = false;
    client_connected_.store(false, std::memory_order_release);
    client_pid_.store(0, std::memory_order_release);
    touch_pressed_ = false;
    cli_touch_active_ = false;
    touch_x_ = 0;
    touch_y_ = 0;
    touch_sequence_ = 0;
    HostLog::Instance().Info(L"screen destroyed");
}

void HostApp::OnScreenCloseRequested()
{
    // WM_CLOSE 处理中不能销毁自身窗口；推迟到下一次 UI 定时器。
    pending_close_screen_ = true;
}

void HostApp::OnScaleModeChanged(touch::ScaleMode mode)
{
    config_.scale = mode;
    if (display_) {
        display_->SetScaleMode(mode);
        display_->Wake();
    }
    PostConfigToPanel();
}

void HostApp::OnStatusBarToggled(bool visible)
{
    config_.show_status_bar = visible;
    if (display_) {
        display_->SetStatusBarHeight(screen_ ? screen_->status_bar_height() : 0);
        display_->Wake();
    }
    PostConfigToPanel();
}

void HostApp::OnScreenshotRequested()
{
    if (!frame_ || !screen_active_) {
        SetError(L"没有可截图的屏幕。");
        return;
    }
    const std::wstring path = MakeScreenshotPath();
    std::wstring error;
    if (!SaveLogicalScreenshot(*frame_, path, &error)) {
        SetError(error);
        if (panel_) {
            panel_->PostJson(json{{"type", "log"},
                                  {"level", "error"},
                                  {"message", ToUtf8(error)}}
                                 .dump());
        }
        return;
    }
    HostLog::Instance().Info(L"screenshot saved: " + path);
    if (panel_) {
        panel_->PostJson(
            json{{"type", "log"},
                 {"level", "info"},
                 {"message", "截图已保存: " + ToUtf8(path)}}
                .dump());
        panel_->SetStatusJson(BuildStatusJson());
    }
}

void HostApp::OnClientLayoutChanged(int32_t status_bar_height)
{
    if (display_) {
        display_->SetStatusBarHeight(status_bar_height);
        display_->Wake();
    }
}

void HostApp::OnFullscreenChanged(bool fullscreen)
{
    fullscreen_ = fullscreen;
    if (display_) {
        display_->Wake();
    }
}

void HostApp::RefreshCpuUsage()
{
    FILETIME creation{}, exit_time{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit_time, &kernel,
                         &user)) {
        return;
    }
    ULARGE_INTEGER k{};
    ULARGE_INTEGER u{};
    k.LowPart = kernel.dwLowDateTime;
    k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;
    u.HighPart = user.dwHighDateTime;
    const uint64_t cpu = k.QuadPart + u.QuadPart;
    const uint64_t wall = GetTickCount64() * 10000ull;
    if (last_cpu_wall_100ns_ != 0 && wall > last_cpu_wall_100ns_ &&
        cpu >= last_cpu_time_100ns_) {
        const double cpu_delta = static_cast<double>(cpu - last_cpu_time_100ns_);
        const double wall_delta = static_cast<double>(wall - last_cpu_wall_100ns_);
        cpu_percent_ = wall_delta > 0.0 ? cpu_delta / wall_delta * 100.0 : 0.0;
    }
    last_cpu_time_100ns_ = cpu;
    last_cpu_wall_100ns_ = wall;

    PROCESS_MEMORY_COUNTERS_EX counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS *>(&counters),
                             sizeof(counters))) {
        memory_mb_ = static_cast<uint64_t>(counters.WorkingSetSize / (1024 * 1024));
    }
}

void HostApp::SubmitCliCommand(const std::string &line)
{
    if (!panel_ || line.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(cli_mutex_);
        cli_queue_.push_back(line);
    }
    PostMessageW(panel_->hwnd(), WM_APP + 0x210, 0, 0);
}

void HostApp::RequestShutdownAsync()
{
    if (panel_) {
        PostMessageW(panel_->hwnd(), WM_CLOSE, 0, 0);
    }
}

void HostApp::SetCliOutput(std::function<void(const std::wstring &)> output)
{
    cli_output_ = std::move(output);
}

void HostApp::CliPrint(const std::wstring &message)
{
    if (cli_output_) {
        cli_output_(message);
    }
}

void HostApp::ProcessCliQueue()
{
    std::deque<std::string> pending;
    {
        std::lock_guard<std::mutex> lock(cli_mutex_);
        pending.swap(cli_queue_);
    }
    for (const std::string &line : pending) {
        ProcessCliLine(line);
    }
}

void HostApp::ProcessCliLine(const std::string &raw_line)
{
    size_t begin = 0;
    while (begin < raw_line.size() &&
           (raw_line[begin] == ' ' || raw_line[begin] == '\t' ||
            raw_line[begin] == '\r')) {
        ++begin;
    }
    size_t end = raw_line.size();
    while (end > begin &&
           (raw_line[end - 1] == ' ' || raw_line[end - 1] == '\t' ||
            raw_line[end - 1] == '\r')) {
        --end;
    }
    const std::string line = raw_line.substr(begin, end - begin);
    if (line.empty()) {
        return;
    }
    const size_t space = line.find_first_of(" \t");
    const std::string command = line.substr(0, space);
    std::string rest;
    if (space != std::string::npos) {
        const size_t rest_start = line.find_first_not_of(" \t", space);
        if (rest_start != std::string::npos) {
            rest = line.substr(rest_start);
        }
    }

    if (command == "help" || command == "?") {
        CliPrint(
            L"命令：\n"
            L"  create [宽x高] [格式]  创建/应用屏幕（格式 rgb565/rgb888/xrgb8888/argb8888）\n"
            L"  close                 关闭屏幕\n"
            L"  status                打印状态 JSON\n"
            L"  config                打印当前配置\n"
            L"  screenshot [路径]     保存完整逻辑帧为 BMP\n"
            L"  touch down|move|up X Y 发送一次逻辑坐标触摸事件\n"
            L"  fullscreen on|off     切换全屏\n"
            L"  scale fit|1x|2x|3x    切换显示倍率/适应\n"
            L"  fps 10..120           设置目标呈现帧率\n"
            L"  filter nearest|linear 设置采样方式\n"
            L"  statusbar on|off      显示/隐藏状态栏\n"
            L"  client                查看客户端连接状态\n"
            L"  quit / exit           退出 CLI 与主机\n");
        return;
    }
    if (command == "status") {
        try {
            CliPrint(FromUtf8(json::parse(BuildStatusJson()).dump(2)));
        } catch (...) {
            CliPrint(L"状态序列化失败");
        }
        return;
    }
    if (command == "config") {
        try {
            CliPrint(FromUtf8(
                json{{"config", ConfigToJson(config_)}}.dump(2)));
        } catch (...) {
            CliPrint(L"配置序列化失败");
        }
        return;
    }
    if (command == "client") {
        if (client_connected_.load(std::memory_order_acquire)) {
            CliPrint(L"客户端已连接，pid=" +
                     std::to_wstring(client_pid_.load(std::memory_order_acquire)));
        } else {
            CliPrint(L"客户端未连接");
        }
        return;
    }
    if (command == "quit" || command == "exit") {
        CliPrint(L"正在退出。");
        RequestShutdown();
        return;
    }
    if (command == "create" || command == "apply") {
        ScreenConfig requested = config_;
        if (!rest.empty()) {
            const size_t sep = rest.find_first_of(" \t");
            const std::string size_text = rest.substr(0, sep);
            const std::wstring wide_size = FromUtf8(size_text);
            const size_t x = wide_size.find(L'x');
            if (x != std::wstring::npos) {
                requested.width = static_cast<uint32_t>(
                    std::wcstoul(wide_size.substr(0, x).c_str(), nullptr, 10));
                requested.height = static_cast<uint32_t>(
                    std::wcstoul(wide_size.substr(x + 1).c_str(), nullptr, 10));
            }
            if (sep != std::string::npos) {
                const std::string format =
                    rest.substr(rest.find_first_not_of(" \t", sep));
                uint32_t parsed = 0;
                if (ParsePixelFormat(format, &parsed)) {
                    requested.pixel_format = parsed;
                }
            }
        }
        std::wstring error;
        if (!ValidateConfig(requested, &error)) {
            CliPrint(L"配置无效: " + error);
            return;
        }
        json request;
        request["cmd"] = "apply";
        request["config"] = ConfigToJson(requested);
        try {
            const json response = json::parse(HandleWebCommand(request.dump()));
            CliPrint(FromUtf8(response.value("message", "")));
        } catch (const std::exception &e) {
            CliPrint(L"命令失败: " + FromUtf8(e.what()));
        }
        return;
    }
    if (command == "close") {
        try {
            const json response = json::parse(
                HandleWebCommand(R"({"cmd":"close_screen"})"));
            CliPrint(FromUtf8(response.value("message", "")));
        } catch (...) {
            CliPrint(L"关闭屏幕失败");
        }
        return;
    }
    if (command == "screenshot") {
        if (!rest.empty()) {
            const std::wstring path = FromUtf8(rest);
            SetEnvironmentVariableW(L"VSCREEN_SCREENSHOT_PATH", path.c_str());
        }
        try {
            const json response = json::parse(
                HandleWebCommand(R"({"cmd":"screenshot"})"));
            CliPrint(FromUtf8(response.value("message", "")));
        } catch (...) {
            CliPrint(L"截图失败");
        }
        return;
    }
    if (command == "touch") {
        ProcessCliTouch(rest);
        return;
    }
    if (command == "fullscreen") {
        if (!screen_) {
            CliPrint(L"屏幕未创建");
            return;
        }
        const bool on = rest == "on" || rest == "1" || rest == "true";
        screen_->SetFullscreen(on);
        CliPrint(on ? L"已进入全屏" : L"已退出全屏");
        return;
    }
    if (command == "scale") {
        if (!screen_) {
            CliPrint(L"屏幕未创建");
            return;
        }
        touch::ScaleMode mode = config_.scale;
        if (!ParseScaleMode(rest, &mode)) {
            CliPrint(L"scale 只支持 fit/1x/2x/3x");
            return;
        }
        screen_->SetScaleMode(mode, true);
        CliPrint(L"缩放模式已切换");
        return;
    }
    if (command == "fps") {
        const uint32_t fps =
            static_cast<uint32_t>(std::wcstoul(FromUtf8(rest).c_str(), nullptr, 10));
        if (fps < 10 || fps > 120) {
            CliPrint(L"fps 必须在 10..120");
            return;
        }
        config_.target_fps = fps;
        if (display_) {
            display_->SetTargetFps(fps);
        }
        CliPrint(L"目标帧率已设置为 " + std::to_wstring(fps));
        return;
    }
    if (command == "filter") {
        if (rest != "nearest" && rest != "linear") {
            CliPrint(L"filter 只支持 nearest/linear");
            return;
        }
        config_.linear_filter = rest == "linear";
        if (display_) {
            display_->SetFilter(config_.linear_filter);
        }
        CliPrint(config_.linear_filter ? L"已启用线性过滤"
                                       : L"已启用最近邻采样");
        return;
    }
    if (command == "statusbar") {
        if (!screen_) {
            CliPrint(L"屏幕未创建");
            return;
        }
        const bool on = rest == "on" || rest == "1" || rest == "true";
        screen_->SetStatusBarVisible(on, true);
        CliPrint(on ? L"状态栏已显示" : L"状态栏已隐藏");
        return;
    }
    CliPrint(L"未知命令，输入 help 查看帮助");
}

void HostApp::ProcessCliTouch(const std::string &args)
{
    if (!screen_active_ || !frame_) {
        CliPrint(L"屏幕未创建");
        return;
    }

    std::istringstream input(args);
    std::string phase;
    int32_t x, y;
    if (!(input >> phase >> x >> y) || !(input >> std::ws).eof()) {
        CliPrint(L"用法: touch down|move|up X Y");
        return;
    }
    if (x < 0 || y < 0 || static_cast<uint32_t>(x) >= config_.width ||
        static_cast<uint32_t>(y) >= config_.height) {
        CliPrint(L"触摸位置超出逻辑屏幕");
        return;
    }

    proto::TouchEventType type;
    if (phase == "down") {
        type = proto::TouchEventType::Down;
    } else if (phase == "move") {
        type = proto::TouchEventType::Move;
    } else if (phase == "up") {
        type = proto::TouchEventType::Up;
    } else {
        CliPrint(L"用法: touch down|move|up X Y");
        return;
    }
    if (type == proto::TouchEventType::Down ? touch_pressed_ : !cli_touch_active_) {
        CliPrint(L"触摸命令需要按 down、可选 move、up 的顺序执行");
        return;
    }

    // CLI 在逻辑坐标中发送单点触摸，与鼠标共用客户端事件队列。
    cli_touch_active_ = type != proto::TouchEventType::Up;
    PublishTouch(type, x, y, cli_touch_active_);
}

void HostApp::PublishTouch(proto::TouchEventType type, int32_t x, int32_t y, bool pressed)
{
    if (!frame_) {
        return;
    }
    touch_x_ = x;
    touch_y_ = y;
    touch_pressed_ = pressed;
    touch_event_type_ = static_cast<uint32_t>(type);
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const auto timestamp = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
    touch_sequence_ = transport::PublishTouch(frame_->header(), touch_event_, type, x, y, pressed,
                                              static_cast<uint64_t>(timestamp));
}

std::string HostApp::BuildHelloJson()
{
    json root;
    root["type"] = "hello";
    root["config"] = ConfigToJson(config_);
    if (screen_active_ && frame_ && frame_->header()) {
        const auto *h = frame_->header();
        root["screen"] = {
            {"width", h->width},
            {"height", h->height},
            {"format", FormatName(h->pixel_format)},
            {"bpp", h->bytes_per_pixel},
            {"generation", h->screen_generation},
        };
    } else {
        root["screen"] = nullptr;
    }
    return root.dump();
}

std::string HostApp::BuildStatusJson()
{
    json status;
    status["type"] = "status";
    status["connected"] = client_connected_.load(std::memory_order_acquire);
    status["client_pid"] = client_pid_.load(std::memory_order_acquire);
    status["fullscreen"] = fullscreen_;

    if (screen_active_ && frame_ && frame_->header()) {
        const auto *h = frame_->header();
        status["screen"] = {
            {"width", h->width},
            {"height", h->height},
            {"format", FormatName(h->pixel_format)},
            {"bpp", h->bytes_per_pixel},
            {"generation", h->screen_generation},
        };
    } else {
        status["screen"] = nullptr;
    }

    DisplayStats display;
    if (display_) {
        display = display_->GetStats();
    }
    status["backend"] = {
        {"name", ToUtf8(display.backend.empty() ? L"未创建" : display.backend)},
        {"adapter", ToUtf8(display.adapter)},
        {"hardware", display.hardware},
        {"warp", display.warp},
        {"available", display.running},
    };
    status["stats"] = {
        {"submitted_fps", display.submit_rate},
        {"present_fps", display.present_fps},
        {"upload_mbps", display.upload_mib_per_second},
        {"write_bytes", frame_ && frame_->header()
                            ? frame_->header()->total_bytes_accepted
                            : 0},
        {"present_count", display.presents},
        {"gpu_upload_bytes", display.upload_bytes},
        {"host_cpu_percent", cpu_percent_},
        {"host_memory_mb", memory_mb_},
    };
    status["touch"] = {
        {"x", touch_x_},
        {"y", touch_y_},
        {"pressed", touch_pressed_},
        {"active", screen_active_},
        {"event", touch_event_type_},
        {"sequence", touch_sequence_},
    };
    std::wstring error;
    {
        std::lock_guard<std::mutex> lock(error_mutex_);
        error = last_error_;
    }
    if (error.empty() && !display.last_error.empty()) {
        error = display.last_error;
    }
    status["last_error"] = ToUtf8(error);
    return status.dump();
}

void HostApp::WriteStatsFile(const std::string &json_text)
{
    if (options_.stats_json_path.empty()) {
        return;
    }
    try {
        const std::filesystem::path final_path(options_.stats_json_path);
        const std::filesystem::path temp_path = final_path.wstring() + L".tmp";
        {
            std::ofstream file(temp_path, std::ios::binary | std::ios::trunc);
            if (!file.is_open()) {
                return;
            }
            file << json_text << "\n";
        }
        // 原子替换，避免测试/监控进程读到写了一半的 JSON。
        if (!MoveFileExW(temp_path.wstring().c_str(),
                         final_path.wstring().c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::error_code ec;
            std::filesystem::remove(temp_path, ec);
        }
    } catch (...) {
    }
}

void HostApp::OnUiTick()
{
    if (shutting_down_) {
        return;
    }
    if (pending_close_screen_) {
        DestroyScreen();
    }
    RefreshCpuUsage();
    const std::string status = BuildStatusJson();
    if (panel_ready_.load(std::memory_order_acquire) && panel_) {
        panel_->SetStatusJson(status);
    }
    if (screen_) {
        std::wstring touch = L"触摸: --";
        if (screen_active_) {
            touch = L"触摸: (" + std::to_wstring(touch_x_) + L"," +
                    std::to_wstring(touch_y_) + L") " +
                    (touch_pressed_ ? L"按下" : L"释放");
        }
        DisplayStats display;
        if (display_) {
            display = display_->GetStats();
        }
        wchar_t render_buffer[256] = {};
        std::swprintf(render_buffer,
                      sizeof(render_buffer) / sizeof(render_buffer[0]),
                      L"呈现: %.1f FPS | 提交: %.0f/s | 上传: %.2f MiB/s",
                      display.present_fps, display.submit_rate,
                      display.upload_mib_per_second);
        std::wstring client = L"客户端: 未连接";
        if (client_connected_.load(std::memory_order_acquire)) {
            client = L"客户端: 已连接 pid " +
                     std::to_wstring(client_pid_.load(std::memory_order_acquire));
        } else if (screen_active_) {
            client = L"客户端: 等待连接";
        }
        screen_->SetStatusText(touch, render_buffer, client);
    }
    if (++stats_tick_ % 5 == 0) {
        WriteStatsFile(status);
    }
}

VOID CALLBACK HostApp::TimerProc(HWND hwnd, UINT message, UINT_PTR timer_id,
                                 DWORD time)
{
    (void)hwnd;
    (void)message;
    (void)timer_id;
    (void)time;
    if (instance_ptr_) {
        instance_ptr_->OnUiTick();
    }
}

std::string HostApp::HandleWebCommand(const std::string &message)
{
    json request;
    try {
        request = json::parse(message);
    } catch (const std::exception &e) {
        return CommandResult(false, L"命令不是有效 JSON: " +
                                        FromUtf8(e.what()))
            .dump();
    }
    const std::string command = request.value("cmd", "");
    try {
        if (command == "apply") {
            if (client_connected_.load(std::memory_order_acquire)) {
                return CommandResult(false,
                                     L"客户端已连接，逻辑分辨率/像素格式已锁定。")
                    .dump();
            }
            ScreenConfig requested = config_;
            std::wstring error;
            if (!request.contains("config") ||
                !ConfigFromJson(request["config"], &requested, &error)) {
                return CommandResult(false, error.empty() ? L"配置无效" : error)
                    .dump();
            }
            config_ = requested;
            if (!CreateScreen(requested, &error)) {
                return CommandResult(false, error).dump();
            }
            if (panel_) {
                PostConfigToPanel();
                panel_->SetStatusJson(BuildStatusJson());
            }
            return CommandResult(true, L"屏幕已应用。").dump();
        }
        if (command == "close_screen") {
            DestroyScreen();
            return CommandResult(true, L"屏幕已关闭。").dump();
        }
        if (command == "save_config") {
            std::wstring error;
            if (!SaveConfig(config_, &error)) {
                return CommandResult(false, error).dump();
            }
            return CommandResult(true, L"配置已保存到 " +
                                           DataDirectory() + L"\\config.json")
                .dump();
        }
        if (command == "load_config") {
            if (client_connected_.load(std::memory_order_acquire)) {
                return CommandResult(false,
                                     L"客户端已连接，不能加载新配置。")
                    .dump();
            }
            ScreenConfig loaded = config_;
            std::wstring warning;
            if (!LoadConfig(&loaded, &warning)) {
                return CommandResult(false, warning.empty() ? L"没有配置文件"
                                                            : warning)
                    .dump();
            }
            std::wstring error;
            config_ = loaded;
            if (!CreateScreen(loaded, &error)) {
                return CommandResult(false, error).dump();
            }
            if (panel_) {
                PostConfigToPanel();
                panel_->SetStatusJson(BuildStatusJson());
            }
            return CommandResult(true, L"配置已加载并应用。").dump();
        }
        if (command == "screenshot") {
            if (!frame_ || !screen_active_) {
                return CommandResult(false, L"没有可截图的屏幕。").dump();
            }
            const std::wstring path = MakeScreenshotPath();
            std::wstring error;
            if (!SaveLogicalScreenshot(*frame_, path, &error)) {
                return CommandResult(false, error).dump();
            }
            return CommandResult(true, L"截图已保存: " + path).dump();
        }
        if (command == "fullscreen") {
            if (!screen_) {
                return CommandResult(false, L"屏幕未创建。").dump();
            }
            const bool value = request.value("value", false);
            screen_->SetFullscreen(value);
            return CommandResult(true, value ? L"已进入全屏" : L"已退出全屏")
                .dump();
        }
        return CommandResult(false, L"未知命令: " + FromUtf8(command)).dump();
    } catch (const std::exception &e) {
        return CommandResult(false, L"命令执行失败: " + FromUtf8(e.what()))
            .dump();
    }
}

} // namespace vscreen::host
