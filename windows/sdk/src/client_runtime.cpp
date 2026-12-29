#include "client_runtime.h"

#include "touch_channel.h"

namespace vscreen::sdk {

ClientRuntime &ClientRuntime::Instance()
{
    static ClientRuntime runtime;
    return runtime;
}

ClientRuntime::ClientRuntime()
{
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    reconnect_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    callback_worker_ = std::make_unique<CallbackWorker>(
        [this] { return GetConnection(); }, reconnect_event_, stop_event_);
    manager_thread_ = std::thread(&ClientRuntime::ManagerLoop, this);
}

ClientRuntime::~ClientRuntime()
{
    stopping_.store(true, std::memory_order_release);
    if (stop_event_) {
        SetEvent(stop_event_);
    }
    if (callback_worker_) {
        callback_worker_->Stop();
    }
    if (manager_thread_.joinable()) {
        manager_thread_.join();
    }
    if (callback_worker_) {
        callback_worker_.reset();
    }
    if (reconnect_event_) {
        CloseHandle(reconnect_event_);
        reconnect_event_ = nullptr;
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
}

std::shared_ptr<ClientConnection> ClientRuntime::GetConnection()
{
    std::shared_ptr<ClientConnection> connection;
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        connection = connection_;
    }
    if (connection && connection->IsAlive()) {
        return connection;
    }
    return nullptr;
}

std::shared_ptr<ClientConnection> ClientRuntime::ConnectLocked(
    int32_t *status, std::wstring *detail)
{
    int32_t local_status = VSCREEN_E_NOT_CONNECTED;
    std::wstring local_detail;
    auto connection = ClientConnection::Connect(&local_status, &local_detail);
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (connection) {
            connection_ = connection;
            // 连接建立时把轮询游标定位到“当前末尾”，只读取连接之后的事件。
            {
                std::lock_guard<std::mutex> poll_lock(poll_mutex_);
                transport::ResetCursorToNow(connection->header(), &poll_cursor_);
                poll_session_ = connection->header()->session_id;
                poll_generation_ = connection->header()->screen_generation;
            }
            last_status_.store(VSCREEN_OK, std::memory_order_release);
            if (reconnect_event_) {
                SetEvent(reconnect_event_);
            }
        } else {
            last_status_.store(local_status, std::memory_order_release);
        }
    }
    if (status) {
        *status = local_status;
    }
    if (detail) {
        *detail = local_detail;
    }
    return connection;
}

std::shared_ptr<ClientConnection> ClientRuntime::Acquire(int32_t *status,
                                                         std::wstring *detail)
{
    auto connection = GetConnection();
    if (connection) {
        if (status) {
            *status = VSCREEN_OK;
        }
        return connection;
    }

    std::lock_guard<std::mutex> connect_lock(connect_mutex_);
    connection = GetConnection();
    if (connection) {
        if (status) {
            *status = VSCREEN_OK;
        }
        return connection;
    }

    // 清除已经失效的旧引用；重连采用新会话。
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        connection_.reset();
    }
    if (reconnect_event_) {
        SetEvent(reconnect_event_);
    }
    return ConnectLocked(status, detail);
}

void ClientRuntime::DropConnection(
    const std::shared_ptr<ClientConnection> &connection)
{
    {
        std::lock_guard<std::mutex> lock(state_mutex_);
        if (connection_ == connection) {
            connection_.reset();
        }
        last_status_.store(VSCREEN_E_NOT_CONNECTED, std::memory_order_release);
    }
    if (reconnect_event_) {
        SetEvent(reconnect_event_);
    }
}

void ClientRuntime::ManagerLoop()
{
    while (!stopping_.load(std::memory_order_acquire)) {
        auto connection = GetConnection();
        if (!connection || !connection->ProbePipe()) {
            if (connection) {
                DropConnection(connection);
            }
            int32_t status = VSCREEN_E_NOT_CONNECTED;
            std::wstring detail;
            auto acquired = Acquire(&status, &detail);
            (void)acquired;
        }
        if (stop_event_) {
            WaitForSingleObject(stop_event_, 750);
        } else {
            Sleep(750);
        }
    }
}

int32_t ClientRuntime::SetTouchCallback(VScreenTouchCallback_t callback,
                                        void *user_data)
{
    if (!callback_worker_) {
        return VSCREEN_E_INTERNAL;
    }
    return callback_worker_->SetCallback(callback, user_data);
}

PollReadResult ClientRuntime::ReadPollEvent(const proto::SharedHeader *header)
{
    PollReadResult output;
    if (!header) {
        return output;
    }
    std::lock_guard<std::mutex> lock(poll_mutex_);
    if (poll_session_ != header->session_id ||
        poll_generation_ != header->screen_generation) {
        transport::ResetCursorToNow(header, &poll_cursor_);
        poll_session_ = header->session_id;
        poll_generation_ = header->screen_generation;
    } else if (poll_cursor_ == 0) {
        // 正常情况下连接建立时已初始化；极端竞态下从队列起点读，避免
        // 吞掉连接后的第一条按下事件。
        poll_cursor_ = 1;
    }
    transport::TouchReadResult result =
        transport::ReadNext(header, &poll_cursor_);
    output.has_event = result.has_event;
    output.has_more = result.has_more;
    output.overflow = result.overflow;
    output.overflow_count = result.overflow_count;
    output.event = result.event;
    return output;
}

bool ClientRuntime::PollHasMore(const proto::SharedHeader *header)
{
    if (!header) {
        return false;
    }
    std::lock_guard<std::mutex> lock(poll_mutex_);
    if (poll_cursor_ == 0 || poll_session_ != header->session_id ||
        poll_generation_ != header->screen_generation) {
        return false;
    }
    return poll_cursor_ <= transport::CurrentWriteSeq(header);
}

} // namespace vscreen::sdk
