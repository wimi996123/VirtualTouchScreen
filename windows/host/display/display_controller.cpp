#include "display_controller.h"

#include "d3d11_renderer.h"
#include "frame_channel.h"
#include "host_log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace vscreen::host {
namespace {

LONGLONG NowQpc()
{
    LARGE_INTEGER value{};
    QueryPerformanceCounter(&value);
    return value.QuadPart;
}

LONGLONG QpcFrequency()
{
    static const LONGLONG frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart;
    }();
    return frequency;
}

bool ValidateSize(const proto::SharedHeader *header)
{
    return header && header->width >= 16 && header->height >= 16;
}

} // namespace

struct DisplayController::Impl {
    HWND hwnd = nullptr;
    transport::FrameChannel *frame_channel = nullptr;
    ScreenConfig config;
    std::wstring shader_path;

    std::thread thread;
    HANDLE stop_event = nullptr;
    HANDLE wake_event = nullptr;
    HANDLE init_done_event = nullptr;
    bool init_ok = false;
    std::wstring init_error;

    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> linear_filter{false};
    std::atomic<int> scale_mode{static_cast<int>(touch::ScaleMode::Fit)};
    std::atomic<int32_t> status_bar_height{0};
    std::atomic<uint32_t> target_fps{60};

    mutable std::mutex stats_mutex;
    DisplayStats stats;

    D3D11Renderer renderer;
    std::wstring adapter_name;
    std::wstring backend_name;
    bool hardware = false;
    bool warp = false;

    void SetError(const std::wstring &error)
    {
        std::lock_guard<std::mutex> lock(stats_mutex);
        stats.last_error = error;
        stats.running = running.load();
    }

    void ClearError()
    {
        std::lock_guard<std::mutex> lock(stats_mutex);
        stats.last_error.clear();
    }

    bool InitializeRenderer()
    {
        RendererOptions options;
        options.hwnd = hwnd;
        options.width = config.width;
        options.height = config.height;
        options.format = static_cast<proto::PixelFormat>(config.pixel_format);
        options.allow_warp = config.allow_warp;
        options.shader_path = shader_path;
        std::wstring error;
        if (!renderer.Initialize(options, &error)) {
            init_error = error;
            HostLog::Instance().Error(L"renderer init failed: " + error);
            return false;
        }
        adapter_name = renderer.adapter_name();
        backend_name = renderer.backend_name();
        hardware = renderer.hardware();
        warp = !hardware;
        HostLog::Instance().Info(L"renderer ready: " + backend_name +
                                 L", logical " + std::to_wstring(config.width) +
                                 L"x" + std::to_wstring(config.height));
        return true;
    }

    void UpdateRendererIdentity()
    {
        std::lock_guard<std::mutex> lock(stats_mutex);
        stats.adapter = adapter_name;
        stats.backend = backend_name;
        stats.hardware = hardware;
        stats.warp = warp;
        stats.width = config.width;
        stats.height = config.height;
        stats.running = running.load();
    }

    void Run()
    {
        if (!InitializeRenderer()) {
            init_ok = false;
            SetEvent(init_done_event);
            return;
        }
        init_ok = true;
        running.store(true);
        UpdateRendererIdentity();
        SetEvent(init_done_event);

        std::vector<uint8_t> staging;
        std::vector<proto::DirtyRect> rects;
        uint32_t copied_bytes = 0;
        uint64_t uploaded_total = 0;
        uint64_t presents = 0;
        bool minimized_was = false;
        bool occluded = false;
        bool force_full = true;
        uint32_t last_client_w = 0;
        uint32_t last_client_h = 0;
        LONGLONG next_frame_due = NowQpc();
        LONGLONG stats_start = NowQpc();
        uint64_t stats_presents = 0;
        uint64_t stats_bytes = 0;
        int64_t stats_submit_start = 0;

        const auto update_stats = [&] {
            const LONGLONG elapsed = NowQpc() - stats_start;
            if (elapsed < QpcFrequency() / 2) {
                return;
            }
            const double seconds =
                static_cast<double>(elapsed) / QpcFrequency();
            const int64_t submit_now = InterlockedCompareExchange64(
                &frame_channel->header()->frame_write_seq, 0, 0);
            double submit_rate = 0.0;
            if (stats_submit_start != 0) {
                submit_rate = static_cast<double>(submit_now -
                                                  stats_submit_start) /
                              seconds;
            }
            {
                std::lock_guard<std::mutex> lock(stats_mutex);
                stats.present_fps = static_cast<double>(stats_presents) / seconds;
                stats.submit_rate = submit_rate;
                stats.upload_mib_per_second =
                    static_cast<double>(stats_bytes) / (1024.0 * 1024.0) /
                    seconds;
                stats.running = true;
            }
            stats_start = NowQpc();
            stats_presents = 0;
            stats_bytes = 0;
            stats_submit_start = submit_now;
        };

        while (!stop_requested.load(std::memory_order_acquire)) {
            // 即使静止/最小化/遮挡，也按窗口更新统计，避免 FPS 停在旧值。
            update_stats();
            const bool minimized = IsIconic(hwnd) != FALSE;
            if (minimized) {
                if (!minimized_was) {
                    minimized_was = true;
                    HostLog::Instance().Info(L"screen minimized; presentation paused");
                }
                HANDLE handles[2] = {stop_event, wake_event};
                WaitForMultipleObjects(2, handles, FALSE, 150);
                continue;
            }
            minimized_was = false;

            RECT client{};
            if (!GetClientRect(hwnd, &client)) {
                WaitForSingleObject(stop_event, 100);
                continue;
            }
            const uint32_t client_w =
                static_cast<uint32_t>(std::max<LONG>(0, client.right));
            const uint32_t client_h =
                static_cast<uint32_t>(std::max<LONG>(0, client.bottom));
            if (client_w == 0 || client_h == 0) {
                WaitForSingleObject(stop_event, 100);
                continue;
            }

            if (occluded) {
                HANDLE handles[2] = {stop_event, wake_event};
                WaitForMultipleObjects(2, handles, FALSE, 200);
                if (renderer.TestPresent()) {
                    occluded = false;
                    force_full = true;
                    next_frame_due = 0;
                    frame_channel->MarkFullDirty();
                    HostLog::Instance().Info(L"window restored; full frame restored from CPU state");
                }
                continue;
            }

            if (client_w != last_client_w || client_h != last_client_h) {
                std::wstring resize_error;
                if (!renderer.Resize(client_w, client_h, &resize_error)) {
                    SetError(resize_error);
                    if (resize_error.find(L"device lost") != std::wstring::npos) {
                        occluded = false;
                    }
                    // Resize 失败通常意味着设备丢失；进入恢复等待。
                    WaitForSingleObject(stop_event, 400);
                    if (!renderer.initialized()) {
                        std::wstring recreate_error;
                        if (InitializeRenderer()) {
                            ClearError();
                            force_full = true;
                        } else {
                            SetError(recreate_error);
                        }
                    }
                    continue;
                }
                last_client_w = client_w;
                last_client_h = client_h;
                force_full = true;
            }

            if (force_full) {
                frame_channel->MarkFullDirty();
                force_full = false;
            }

            const uint32_t target = std::max<uint32_t>(
                10, std::min<uint32_t>(120, target_fps.load()));
            const LONGLONG interval =
                std::max<LONGLONG>(1, QpcFrequency() / static_cast<LONGLONG>(target));
            const LONGLONG now = NowQpc();
            if (next_frame_due != 0 && now < next_frame_due) {
                const LONGLONG remaining =
                    (next_frame_due - now) * 1000 / QpcFrequency();
                HANDLE handles[3] = {stop_event, wake_event,
                                     frame_channel->frame_event()};
                WaitForMultipleObjects(3, handles, FALSE,
                                       static_cast<DWORD>(
                                           std::max<LONGLONG>(1, remaining)));
                continue;
            }

            std::wstring snapshot_error;
            if (!frame_channel->SnapshotDirty(staging, rects, &copied_bytes,
                                              &snapshot_error)) {
                if (!snapshot_error.empty()) {
                    SetError(snapshot_error);
                }
                HANDLE handles[3] = {stop_event, wake_event,
                                     frame_channel->frame_event()};
                WaitForMultipleObjects(3, handles, FALSE, 100);
                continue;
            }

            const touch::Viewport viewport = touch::ComputeViewport(
                static_cast<int32_t>(client_w), static_cast<int32_t>(client_h),
                status_bar_height.load(), config.width, config.height,
                static_cast<touch::ScaleMode>(scale_mode.load()));
            uint64_t upload_this_frame = 0;
            std::wstring render_error;
            const RenderResult result = renderer.Render(
                staging.data(), renderer.target_pitch(), rects, viewport,
                linear_filter.load(), &upload_this_frame, &render_error);
            if (result == RenderResult::Occluded) {
                occluded = true;
                HostLog::Instance().Info(L"window occluded; presentation paused");
                continue;
            }
            if (result == RenderResult::DeviceLost) {
                SetError(render_error);
                HostLog::Instance().Error(L"device lost: " + render_error);
                running.store(false);
                renderer.Shutdown();
                Sleep(400);
                std::wstring recreate_error;
                if (InitializeRenderer()) {
                    ClearError();
                    last_client_w = 0;
                    last_client_h = 0;
                    force_full = true;
                    next_frame_due = 0;
                    running.store(true);
                    UpdateRendererIdentity();
                } else {
                    SetError(recreate_error);
                    frame_channel->MarkFullDirty();
                    WaitForSingleObject(stop_event, 1000);
                }
                continue;
            }
            if (result == RenderResult::Error) {
                SetError(render_error);
                HostLog::Instance().Error(L"render failed: " + render_error);
                WaitForSingleObject(stop_event, 500);
                continue;
            }

            presents++;
            stats_presents++;
            stats_bytes += upload_this_frame;
            uploaded_total += upload_this_frame;
            // 使用绝对截止时间而不是“Present 后再睡一个完整间隔”。在
            // 180Hz 显示器上 Present(1,0) 只阻塞约 5.6ms；若再等待完整
            // 16.7ms，实际会掉到约 45 FPS。绝对截止时间可保证目标帧率。
            next_frame_due += interval;
            const LONGLONG after_present = NowQpc();
            if (next_frame_due < after_present) {
                next_frame_due = after_present;
            }
            {
                std::lock_guard<std::mutex> lock(stats_mutex);
                stats.running = true;
                stats.presents = presents;
                stats.upload_bytes = uploaded_total;
                stats.last_error.clear();
            }

            update_stats();
        }

        running.store(false);
        renderer.Shutdown();
        std::lock_guard<std::mutex> lock(stats_mutex);
        stats.running = false;
        stats.present_fps = 0.0;
        stats.upload_mib_per_second = 0.0;
    }

    void StopThread()
    {
        if (!thread.joinable()) {
            return;
        }
        stop_requested.store(true, std::memory_order_release);
        if (stop_event) {
            SetEvent(stop_event);
        }
        if (wake_event) {
            SetEvent(wake_event);
        }
        thread.join();
        if (stop_event) {
            CloseHandle(stop_event);
            stop_event = nullptr;
        }
        if (wake_event) {
            CloseHandle(wake_event);
            wake_event = nullptr;
        }
        if (init_done_event) {
            CloseHandle(init_done_event);
            init_done_event = nullptr;
        }
    }
};

DisplayController::DisplayController() : impl_(std::make_unique<Impl>()) {}

DisplayController::~DisplayController()
{
    Stop();
}

bool DisplayController::Start(HWND hwnd, const ScreenConfig &config,
                              transport::FrameChannel *frame_channel,
                              const std::wstring &shader_path,
                              std::wstring *error)
{
    Stop();
    if (!hwnd || !frame_channel || !ValidateSize(frame_channel->header())) {
        if (error) {
            *error = L"display controller requires a window and valid frame channel";
        }
        return false;
    }
    impl_->hwnd = hwnd;
    impl_->config = config;
    impl_->frame_channel = frame_channel;
    impl_->shader_path = shader_path;
    impl_->linear_filter.store(config.linear_filter);
    impl_->scale_mode.store(static_cast<int>(config.scale));
    impl_->target_fps.store(config.target_fps);
    impl_->status_bar_height.store(0);
    impl_->stop_requested.store(false);
    impl_->running.store(false);
    impl_->stats = DisplayStats{};
    impl_->stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl_->wake_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    impl_->init_done_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!impl_->stop_event || !impl_->wake_event || !impl_->init_done_event) {
        if (error) {
            *error = L"cannot create display controller events";
        }
        impl_->StopThread();
        return false;
    }
    impl_->thread = std::thread(&Impl::Run, impl_.get());
    const DWORD wait = WaitForSingleObject(impl_->init_done_event, 8000);
    if (wait != WAIT_OBJECT_0 || !impl_->init_ok) {
        if (error) {
            *error = impl_->init_error.empty()
                         ? L"renderer initialization timed out"
                         : impl_->init_error;
        }
        Stop();
        return false;
    }
    return true;
}

void DisplayController::Stop()
{
    if (!impl_) {
        return;
    }
    impl_->StopThread();
    impl_->running.store(false);
    std::lock_guard<std::mutex> lock(impl_->stats_mutex);
    impl_->stats.running = false;
}

void DisplayController::Wake()
{
    if (impl_ && impl_->wake_event) {
        SetEvent(impl_->wake_event);
    }
}

void DisplayController::SetFilter(bool linear)
{
    if (impl_) {
        impl_->linear_filter.store(linear);
        Wake();
    }
}

void DisplayController::SetScaleMode(touch::ScaleMode mode)
{
    if (impl_) {
        impl_->scale_mode.store(static_cast<int>(mode));
        Wake();
    }
}

void DisplayController::SetStatusBarHeight(int32_t height)
{
    if (impl_) {
        impl_->status_bar_height.store(std::max<int32_t>(0, height));
        Wake();
    }
}

void DisplayController::SetTargetFps(uint32_t fps)
{
    if (impl_) {
        impl_->target_fps.store(std::max<uint32_t>(10, std::min<uint32_t>(120, fps)));
        Wake();
    }
}

DisplayStats DisplayController::GetStats() const
{
    if (!impl_) {
        return {};
    }
    std::lock_guard<std::mutex> lock(impl_->stats_mutex);
    DisplayStats copy = impl_->stats;
    copy.running = impl_->running.load();
    return copy;
}

bool DisplayController::running() const
{
    return impl_ && impl_->running.load();
}

} // namespace vscreen::host
