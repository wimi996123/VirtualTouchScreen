#include "callback_worker.h"

#include "touch_channel.h"

#include <algorithm>

namespace vscreen::sdk {
namespace {

thread_local bool g_in_callback = false;

void FillScreenInfo(VScreenTouch_t *out, const proto::SharedHeader *header)
{
    out->screen.struct_size = static_cast<uint32_t>(sizeof(VScreenScreenInfo_t));
    out->screen.abi_version = VSCREEN_ABI_VERSION;
    out->screen.width = header->width;
    out->screen.height = header->height;
    out->screen.pixel_format = header->pixel_format;
    out->screen.bytes_per_pixel = header->bytes_per_pixel;
    out->screen.generation = header->screen_generation;
    out->screen.session_id = header->session_id;
}

void FillFromEvent(VScreenTouch_t *out, const proto::SharedTouchEvent &event,
                   const proto::SharedHeader *header, bool has_more)
{
    out->struct_size = static_cast<uint32_t>(sizeof(VScreenTouch_t));
    out->abi_version = VSCREEN_ABI_VERSION;
    out->x = event.x;
    out->y = event.y;
    out->pressed = event.pressed;
    out->has_event = 1;
    out->has_more = has_more ? 1u : 0u;
    out->event_type = event.event_type;
    out->sequence = event.sequence;
    out->timestamp_us = event.timestamp_us;
    FillScreenInfo(out, header);
}

void FillFromLatest(VScreenTouch_t *out, const proto::SharedTouchState &latest,
                    const proto::SharedHeader *header, bool has_more,
                    uint32_t overflow, uint32_t overflow_count)
{
    out->struct_size = static_cast<uint32_t>(sizeof(VScreenTouch_t));
    out->abi_version = VSCREEN_ABI_VERSION;
    out->x = latest.x;
    out->y = latest.y;
    out->pressed = latest.pressed;
    out->has_event = 0;
    out->has_more = has_more ? 1u : 0u;
    out->event_type = latest.event_type;
    out->sequence = latest.sequence;
    out->timestamp_us = latest.timestamp_us;
    out->queue_overflow = overflow;
    out->queue_overflow_count = overflow_count;
    FillScreenInfo(out, header);
}

} // namespace

CallbackWorker::CallbackWorker(ConnectionProvider provider, HANDLE reconnect_event,
                               HANDLE stop_event)
    : provider_(std::move(provider)),
      reconnect_event_(reconnect_event),
      stop_event_(stop_event)
{
    wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

CallbackWorker::~CallbackWorker()
{
    Stop();
    if (wake_event_) {
        CloseHandle(wake_event_);
        wake_event_ = nullptr;
    }
}

bool CallbackWorker::InCallback()
{
    return g_in_callback;
}

int32_t CallbackWorker::SetCallback(VScreenTouchCallback_t callback,
                                    void *user_data)
{
    if (g_in_callback) {
        return VSCREEN_E_WRONG_THREAD;
    }

    {
        std::unique_lock<std::mutex> lock(state_mutex_);
        // 替换/注销时等待旧回调执行完毕，保证返回后旧指针不再被调用。
        idle_cv_.wait(lock, [this] { return active_callbacks_ == 0; });
        callback_ = callback;
        user_data_ = user_data;
        if (callback != nullptr && !thread_started_) {
            thread_started_ = true;
            thread_ = std::thread(&CallbackWorker::Loop, this);
        }
    }

    // 跳过注册之前的历史事件，并唤醒线程立即建立连接/事件游标。
    if (callback != nullptr) {
        std::shared_ptr<ClientConnection> connection = provider_();
        if (connection) {
            ResetCursor(connection->header());
        }
        if (wake_event_) {
            SetEvent(wake_event_);
        }
    }
    return VSCREEN_OK;
}

void CallbackWorker::ResetCursor(const proto::SharedHeader *header)
{
    if (!header) {
        return;
    }
    std::lock_guard<std::mutex> lock(cursor_mutex_);
    transport::ResetCursorToNow(header, &cursor_);
    last_session_ = header->session_id;
    last_generation_ = header->screen_generation;
    cursor_initialized_ = true;
}

void CallbackWorker::Invoke(const VScreenTouch_t &sample)
{
    VScreenTouchCallback_t callback = nullptr;
    void *user_data = nullptr;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (!callback_) {
            return;
        }
        callback = callback_;
        user_data = user_data_;
        ++active_callbacks_;
    }

    g_in_callback = true;
    try {
        callback(&sample, user_data);
    } catch (...) {
        // C ABI 回调不应抛出 C++ 异常；即使用户代码抛了，也不能破坏 DLL 线程。
    }
    g_in_callback = false;

    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (active_callbacks_ > 0) {
            --active_callbacks_;
        }
        idle_cv_.notify_all();
    }
}

void CallbackWorker::Loop()
{
    while (!stop_requested_.load(std::memory_order_acquire)) {
        std::shared_ptr<ClientConnection> connection = provider_();
        if (!connection) {
            HANDLE handles[2] = {stop_event_, reconnect_event_};
            WaitForMultipleObjects(2, handles, FALSE, 1000);
            continue;
        }

        proto::SharedHeader *header = connection->header();
        if (!header) {
            HANDLE handles[2] = {stop_event_, reconnect_event_};
            WaitForMultipleObjects(2, handles, FALSE, 1000);
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(cursor_mutex_);
            if (!cursor_initialized_ || header->session_id != last_session_ ||
                header->screen_generation != last_generation_) {
                transport::ResetCursorToNow(header, &cursor_);
                last_session_ = header->session_id;
                last_generation_ = header->screen_generation;
                cursor_initialized_ = true;
            }
        }

        HANDLE handles[4] = {stop_event_, reconnect_event_, wake_event_};
        DWORD count = 3;
        if (connection->touch_event()) {
            handles[count++] = connection->touch_event();
        }
        const DWORD wait = WaitForMultipleObjects(count, handles, FALSE, 1000);
        if (stop_requested_.load(std::memory_order_acquire)) {
            break;
        }
        if (wait == WAIT_TIMEOUT || wait == WAIT_OBJECT_0 ||
            wait == WAIT_OBJECT_0 + 1 || wait == WAIT_OBJECT_0 + 2) {
            continue;
        }
        if (count < 4 || wait != WAIT_OBJECT_0 + 3) {
            continue;
        }

        for (int budget = 0; budget < 64; ++budget) {
            proto::SharedTouchEvent event{};
            bool overflow = false;
            uint32_t overflow_count = 0;
            bool has_event = false;
            bool has_more = false;
            {
                std::lock_guard<std::mutex> lock(cursor_mutex_);
                if (!cursor_initialized_ || header->session_id != last_session_ ||
                    header->screen_generation != last_generation_) {
                    transport::ResetCursorToNow(header, &cursor_);
                    last_session_ = header->session_id;
                    last_generation_ = header->screen_generation;
                    cursor_initialized_ = true;
                }
                transport::TouchReadResult result =
                    transport::ReadNext(header, &cursor_);
                overflow = result.overflow;
                overflow_count = result.overflow_count;
                has_event = result.has_event;
                has_more = result.has_more;
                event = result.event;
            }

            if (overflow) {
                proto::SharedTouchState latest{};
                transport::ReadLatest(header, &latest);
                VScreenTouch_t sample{};
                FillFromLatest(&sample, latest, header, false, 1, overflow_count);
                Invoke(sample);
                break;
            }
            if (!has_event) {
                break;
            }
            VScreenTouch_t sample{};
            FillFromEvent(&sample, event, header, has_more);
            Invoke(sample);
            if (!has_more) {
                break;
            }
        }
    }
}

void CallbackWorker::Stop()
{
    if (!thread_.joinable()) {
        return;
    }
    stop_requested_.store(true, std::memory_order_release);
    if (stop_event_) {
        SetEvent(stop_event_);
    }
    if (wake_event_) {
        SetEvent(wake_event_);
    }
    thread_.join();
}

} // namespace vscreen::sdk
