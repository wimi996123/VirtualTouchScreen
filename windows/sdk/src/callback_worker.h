#ifndef VSCREEN_SDK_CALLBACK_WORKER_H
#define VSCREEN_SDK_CALLBACK_WORKER_H

#include "client_connection.h"
#include "vscreen.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

namespace vscreen::sdk {

/*
 * 专用回调线程。
 *
 * - 通过命名事件等待触摸输入，不忙循环。
 * - 回调在持有任何内部锁之外执行。
 * - 注销会等待正在执行的旧回调结束，然后才返回。
 * - 轮询和回调各自维护 cursor，互不消费。
 */
class CallbackWorker {
public:
    using ConnectionProvider = std::function<std::shared_ptr<ClientConnection>()>;

    CallbackWorker(ConnectionProvider provider, HANDLE reconnect_event,
                   HANDLE stop_event);
    ~CallbackWorker();
    CallbackWorker(const CallbackWorker &) = delete;
    CallbackWorker &operator=(const CallbackWorker &) = delete;

    int32_t SetCallback(VScreenTouchCallback_t callback, void *user_data);
    void Stop();

    static bool InCallback();

private:
    void Loop();
    void Invoke(const VScreenTouch_t &sample);
    void ResetCursor(const proto::SharedHeader *header);

    ConnectionProvider provider_;
    HANDLE reconnect_event_ = nullptr;
    HANDLE stop_event_ = nullptr;
    HANDLE wake_event_ = nullptr;

    std::thread thread_;
    std::mutex state_mutex_;
    std::condition_variable idle_cv_;
    VScreenTouchCallback_t callback_ = nullptr;
    void *user_data_ = nullptr;
    uint32_t active_callbacks_ = 0;
    bool thread_started_ = false;
    std::atomic<bool> stop_requested_{false};

    std::mutex cursor_mutex_;
    uint64_t cursor_ = 0;
    uint64_t last_session_ = 0;
    uint32_t last_generation_ = 0;
    bool cursor_initialized_ = false;
};

} // namespace vscreen::sdk

#endif
