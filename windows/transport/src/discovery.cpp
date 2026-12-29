#include "discovery.h"

#include <cstring>
#include <cwchar>

namespace vscreen::transport {
namespace {

void CopyWide(wchar_t *dst, size_t capacity, const std::wstring &src)
{
    if (capacity == 0) {
        return;
    }
    const size_t length = src.size() < capacity - 1 ? src.size() : capacity - 1;
    std::wmemcpy(dst, src.data(), length);
    dst[length] = L'\0';
}

bool ValidateBlock(const proto::DiscoveryBlock &block, std::wstring *detail,
                   bool *alive)
{
    if (block.magic != proto::kDiscoveryMagic ||
        block.struct_size < offsetof(proto::DiscoveryBlock, reserved)) {
        if (detail) {
            *detail = L"discovery block magic/size is invalid";
        }
        return false;
    }
    if (block.discovery_version != proto::kDiscoveryVersion) {
        if (detail) {
            *detail = L"discovery version mismatch";
        }
        return false;
    }
    if (block.abi_version != proto::kAbiVersion) {
        if (detail) {
            *detail = L"ABI version mismatch";
        }
        return false;
    }
    if (block.state != static_cast<LONG>(proto::DiscoveryState::Ready)) {
        if (detail) {
            *detail = L"host session is not ready";
        }
        return false;
    }
    if (block.session_id == 0 || block.data_map_size < proto::kDataHeaderSize ||
        block.width < 16 || block.height < 16 || block.width > proto::kMaxWidth ||
        block.height > proto::kMaxHeight ||
        !proto::IsKnownFormat(static_cast<proto::PixelFormat>(block.pixel_format))) {
        if (detail) {
            *detail = L"discovery screen description is invalid";
        }
        return false;
    }
    *alive = proto::IsProcessAliveWithStartTime(block.host_pid,
                                                block.host_start_filetime);
    return true;
}

} // namespace

DiscoveryPublisher::~DiscoveryPublisher()
{
    Close();
}

bool DiscoveryPublisher::Create(std::wstring *error)
{
    Close();
    const std::wstring name = proto::DiscoveryName();
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                  proto::kDiscoveryMapSize, name.c_str());
    if (!mapping_) {
        if (error) {
            *error = L"CreateFileMapping(discovery) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    created_new_ = GetLastError() != ERROR_ALREADY_EXISTS;
    void *view = MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0,
                               proto::kDiscoveryMapSize);
    if (!view) {
        if (error) {
            *error = L"MapViewOfFile(discovery) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        CloseHandle(mapping_);
        mapping_ = nullptr;
        return false;
    }
    block_ = static_cast<proto::DiscoveryBlock *>(view);
    // 先把状态置为 Starting，避免客户端把上一次运行的字段当作有效会话。
    InterlockedExchange(&block_->state,
                        static_cast<LONG>(proto::DiscoveryState::Starting));
    MemoryBarrier();
    const LONG starting = block_->state;
    std::memset(block_, 0, sizeof(*block_));
    block_->state = starting;
    block_->magic = proto::kDiscoveryMagic;
    block_->struct_size = static_cast<uint32_t>(sizeof(proto::DiscoveryBlock));
    block_->discovery_version = proto::kDiscoveryVersion;
    block_->abi_version = proto::kAbiVersion;
    block_->host_pid = GetCurrentProcessId();
    block_->host_start_filetime = proto::CurrentProcessStartTime();
    return true;
}

bool DiscoveryPublisher::PublishReady(uint64_t session_id,
                                      uint32_t screen_generation,
                                      uint32_t width, uint32_t height,
                                      proto::PixelFormat format,
                                      uint32_t bytes_per_pixel,
                                      uint64_t data_map_size,
                                      const proto::IpcNames &names,
                                      std::wstring *error)
{
    if (!block_) {
        if (error) {
            *error = L"discovery mapping is not open";
        }
        return false;
    }
    block_->session_id = session_id;
    block_->screen_generation = screen_generation;
    block_->width = width;
    block_->height = height;
    block_->pixel_format = static_cast<uint32_t>(format);
    block_->bytes_per_pixel = bytes_per_pixel;
    block_->reserved0 = 0;
    block_->data_map_size = data_map_size;
    CopyWide(block_->data_map_name, 160, names.data_map);
    CopyWide(block_->frame_event_name, 160, names.frame_event);
    CopyWide(block_->touch_event_name, 160, names.touch_event);
    CopyWide(block_->host_alive_event_name, 160, names.host_alive_event);
    CopyWide(block_->pipe_name, 160, names.pipe);
    MemoryBarrier();
    InterlockedExchange(&block_->state,
                        static_cast<LONG>(proto::DiscoveryState::Ready));
    return true;
}

void DiscoveryPublisher::MarkStopping()
{
    if (block_) {
        InterlockedExchange(&block_->state,
                            static_cast<LONG>(proto::DiscoveryState::Stopping));
        MemoryBarrier();
    }
}

void DiscoveryPublisher::Close()
{
    if (block_) {
        UnmapViewOfFile(block_);
        block_ = nullptr;
    }
    if (mapping_) {
        CloseHandle(mapping_);
        mapping_ = nullptr;
    }
    created_new_ = false;
}

DiscoveryReader::~DiscoveryReader()
{
    Close();
}

DiscoveryResult DiscoveryReader::Open(std::wstring *detail)
{
    Close();
    const std::wstring name = proto::DiscoveryName();
    mapping_ = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
    if (!mapping_) {
        const DWORD error = GetLastError();
        if (detail) {
            *detail = L"OpenFileMapping(discovery) failed: " +
                      proto::Win32ErrorText(error);
        }
        return DiscoveryResult::NotConnected;
    }
    block_ = static_cast<proto::DiscoveryBlock *>(
        MapViewOfFile(mapping_, FILE_MAP_READ, 0, 0, proto::kDiscoveryMapSize));
    if (!block_) {
        if (detail) {
            *detail = L"MapViewOfFile(discovery) failed: " +
                      proto::Win32ErrorText(GetLastError());
        }
        CloseHandle(mapping_);
        mapping_ = nullptr;
        return DiscoveryResult::NotConnected;
    }
    return DiscoveryResult::Ok;
}

DiscoveryResult DiscoveryReader::Read(proto::DiscoveryBlock *out,
                                       std::wstring *detail)
{
    if (!block_ || !out) {
        if (detail) {
            *detail = L"discovery is not open";
        }
        return DiscoveryResult::NotConnected;
    }

    // 先检查 magic/version，再复制。主机重启时最多让客户端看到一次 NotReady。
    if (block_->magic != proto::kDiscoveryMagic ||
        block_->struct_size < offsetof(proto::DiscoveryBlock, reserved)) {
        if (detail) {
            *detail = L"discovery magic/size is invalid";
        }
        return DiscoveryResult::Invalid;
    }
    if (block_->discovery_version != proto::kDiscoveryVersion) {
        if (detail) {
            *detail = L"discovery protocol version mismatch";
        }
        return DiscoveryResult::VersionMismatch;
    }
    if (block_->abi_version != proto::kAbiVersion) {
        if (detail) {
            *detail = L"ABI version mismatch";
        }
        return DiscoveryResult::VersionMismatch;
    }
    if (block_->state != static_cast<LONG>(proto::DiscoveryState::Ready)) {
        if (detail) {
            *detail = L"host session is not ready";
        }
        return DiscoveryResult::NotReady;
    }

    const LONG state_before = block_->state;
    std::memcpy(out, block_, sizeof(*out));
    MemoryBarrier();
    if (block_->state != state_before ||
        block_->state != static_cast<LONG>(proto::DiscoveryState::Ready)) {
        if (detail) {
            *detail = L"host session changed while reading discovery";
        }
        return DiscoveryResult::NotReady;
    }

    bool alive = false;
    if (!ValidateBlock(*out, detail, &alive)) {
        return DiscoveryResult::Invalid;
    }
    if (!alive) {
        if (detail) {
            *detail = L"host process is not alive";
        }
        return DiscoveryResult::NotConnected;
    }
    return DiscoveryResult::Ok;
}

void DiscoveryReader::Close()
{
    if (block_) {
        UnmapViewOfFile(block_);
        block_ = nullptr;
    }
    if (mapping_) {
        CloseHandle(mapping_);
        mapping_ = nullptr;
    }
}

} // namespace vscreen::transport
