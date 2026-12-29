#ifndef VSCREEN_TRANSPORT_DISCOVERY_H
#define VSCREEN_TRANSPORT_DISCOVERY_H

#include "vscreen_protocol.h"

#include <string>

namespace vscreen::transport {

enum class DiscoveryResult {
    Ok,
    NotConnected,
    NotReady,
    VersionMismatch,
    Invalid,
};

/* 主机端：创建/覆盖固定 discovery 映射，最后才把 state 切到 Ready。 */
class DiscoveryPublisher {
public:
    DiscoveryPublisher() = default;
    ~DiscoveryPublisher();
    DiscoveryPublisher(const DiscoveryPublisher &) = delete;
    DiscoveryPublisher &operator=(const DiscoveryPublisher &) = delete;

    bool Create(std::wstring *error);
    bool PublishReady(uint64_t session_id, uint32_t screen_generation,
                      uint32_t width, uint32_t height,
                      proto::PixelFormat format, uint32_t bytes_per_pixel,
                      uint64_t data_map_size, const proto::IpcNames &names,
                      std::wstring *error);
    void MarkStopping();
    void Close();

    proto::DiscoveryBlock *block() { return block_; }
    HANDLE mapping() const { return mapping_; }

private:
    HANDLE mapping_ = nullptr;
    proto::DiscoveryBlock *block_ = nullptr;
    bool created_new_ = false;
};

/* 客户端：只读打开 discovery，复制一份稳定快照并验证会话。 */
class DiscoveryReader {
public:
    DiscoveryReader() = default;
    ~DiscoveryReader();
    DiscoveryReader(const DiscoveryReader &) = delete;
    DiscoveryReader &operator=(const DiscoveryReader &) = delete;

    DiscoveryResult Open(std::wstring *detail);
    DiscoveryResult Read(proto::DiscoveryBlock *out, std::wstring *detail);
    void Close();
    bool is_open() const { return block_ != nullptr; }

private:
    HANDLE mapping_ = nullptr;
    proto::DiscoveryBlock *block_ = nullptr;
};

} // namespace vscreen::transport

#endif
