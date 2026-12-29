#ifndef VSCREEN_SDK_CLIENT_RUNTIME_H
#define VSCREEN_SDK_CLIENT_RUNTIME_H

#include "callback_worker.h"
#include "client_connection.h"
#include "vscreen.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace vscreen::sdk {

struct PollReadResult {
    bool has_event = false;
    bool has_more = false;
    bool overflow = false;
    uint32_t overflow_count = 0;
    proto::SharedTouchEvent event{};
};

/*
 * DLL 的惰性全局运行时。首次调用任意公开函数时构造；后台管理线程负责
 * 重连，回调线程由 CallbackWorker 管理。DllMain 不建立 IPC/线程。
 */
class ClientRuntime {
public:
    static ClientRuntime &Instance();
    ~ClientRuntime();
    ClientRuntime(const ClientRuntime &) = delete;
    ClientRuntime &operator=(const ClientRuntime &) = delete;

    /* 已连接时快速返回；未连接时同步尝试一次连接。 */
    std::shared_ptr<ClientConnection> Acquire(int32_t *status,
                                              std::wstring *detail);

    /* 非阻塞获取当前连接；不会发起新的 IPC 连接。 */
    std::shared_ptr<ClientConnection> GetConnection();

    int32_t SetTouchCallback(VScreenTouchCallback_t callback, void *user_data);

    PollReadResult ReadPollEvent(const proto::SharedHeader *header);
    bool PollHasMore(const proto::SharedHeader *header);

    int32_t last_status() const { return last_status_.load(std::memory_order_acquire); }

private:
    ClientRuntime();
    void ManagerLoop();
    std::shared_ptr<ClientConnection> ConnectLocked(int32_t *status,
                                                   std::wstring *detail);
    void DropConnection(const std::shared_ptr<ClientConnection> &connection);

    HANDLE stop_event_ = nullptr;
    HANDLE reconnect_event_ = nullptr;

    std::mutex state_mutex_;
    std::shared_ptr<ClientConnection> connection_;
    std::mutex connect_mutex_;
    std::atomic<int32_t> last_status_{VSCREEN_E_NOT_CONNECTED};

    std::mutex poll_mutex_;
    uint64_t poll_cursor_ = 0;
    uint64_t poll_session_ = 0;
    uint32_t poll_generation_ = 0;

    std::unique_ptr<CallbackWorker> callback_worker_;
    std::thread manager_thread_;
    std::atomic<bool> stopping_{false};
};

} // namespace vscreen::sdk

#endif
