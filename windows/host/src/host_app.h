#ifndef VSCREEN_HOST_APP_H
#define VSCREEN_HOST_APP_H

#include "config.h"
#include "touch_mapper.h"
#include "vscreen_protocol.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace vscreen::transport {
class FrameChannel;
class DiscoveryPublisher;
}

namespace vscreen::host {

class DisplayController;
class IpcServer;
class ScreenWindow;
class SettingsPanel;

struct HostStartupOptions {
    bool use_webview = true;
    bool hide_control = false;
    bool auto_screen = false;
    bool override_config = false;
    ScreenConfig auto_config;
    std::wstring stats_json_path;
};

class HostApp {
public:
    HostApp();
    ~HostApp();
    HostApp(const HostApp &) = delete;
    HostApp &operator=(const HostApp &) = delete;

    bool Initialize(HINSTANCE instance, const HostStartupOptions &options,
                    std::wstring *error);
    int Run();
    void RequestShutdown();

    /* CLI 前端使用：命令从任意线程入队，由 UI 线程执行。 */
    void SubmitCliCommand(const std::string &line);
    void RequestShutdownAsync();
    void SetCliOutput(std::function<void(const std::wstring &)> output);

    /* SettingsPanel 回调（全部在 UI 线程）。 */
    void OnPanelReady();
    std::string HandleWebCommand(const std::string &message);
    void OnPanelClose();
    void OnPanelError(const std::wstring &error);

    /* ScreenWindow 回调（全部在 UI 线程）。 */
    void OnScreenCloseRequested();
    void OnScaleModeChanged(touch::ScaleMode mode);
    void OnStatusBarToggled(bool visible);
    void OnScreenshotRequested();
    void OnClientLayoutChanged(int32_t status_bar_height);
    void OnFullscreenChanged(bool fullscreen);

    std::string BuildHelloJson();
    std::string BuildStatusJson();

private:
    static VOID CALLBACK TimerProc(HWND hwnd, UINT message, UINT_PTR timer_id,
                                   DWORD time);
    void OnUiTick();
    bool CreateScreen(const ScreenConfig &config, std::wstring *error);
    void DestroyScreen();
    void SetError(const std::wstring &error);
    void PostConfigToPanel();
    void ProcessCliQueue();
    void ProcessCliLine(const std::string &line);
    void ProcessCliTouch(const std::string &args);
    void PublishTouch(proto::TouchEventType type, int32_t x, int32_t y, bool pressed);
    void CliPrint(const std::wstring &message);
    void RefreshCpuUsage();
    void WriteStatsFile(const std::string &json);
    bool EnsureSingleInstance(std::wstring *error);
    std::wstring ShaderPath() const;

    HINSTANCE instance_ = nullptr;
    HostStartupOptions options_;
    ScreenConfig config_;
    std::unique_ptr<SettingsPanel> panel_;
    std::unique_ptr<ScreenWindow> screen_;
    std::unique_ptr<IpcServer> ipc_;
    std::unique_ptr<DisplayController> display_;
    std::unique_ptr<transport::FrameChannel> frame_;
    std::unique_ptr<transport::DiscoveryPublisher> discovery_;

    HANDLE instance_mutex_ = nullptr;
    HANDLE touch_event_ = nullptr;
    HANDLE host_alive_event_ = nullptr;
    uint64_t session_id_ = 0;
    uint32_t generation_ = 0;
    bool screen_active_ = false;
    bool fullscreen_ = false;
    bool pending_close_screen_ = false;
    bool shutting_down_ = false;

    std::atomic<bool> client_connected_{false};
    std::atomic<uint32_t> client_pid_{0};
    std::atomic<bool> panel_ready_{false};

    int32_t touch_x_ = 0;
    int32_t touch_y_ = 0;
    bool touch_pressed_ = false;
    bool cli_touch_active_ = false;
    uint32_t touch_event_type_ = 0;
    uint64_t touch_sequence_ = 0;

    mutable std::mutex error_mutex_;
    std::wstring last_error_;

    std::mutex cli_mutex_;
    std::deque<std::string> cli_queue_;
    std::function<void(const std::wstring &)> cli_output_;

    uint64_t last_cpu_time_100ns_ = 0;
    uint64_t last_cpu_wall_100ns_ = 0;
    double cpu_percent_ = 0.0;
    uint64_t memory_mb_ = 0;
    uint32_t stats_tick_ = 0;

    static HostApp *instance_ptr_;
};

} // namespace vscreen::host

#endif
