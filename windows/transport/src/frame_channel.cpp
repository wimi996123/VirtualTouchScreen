#include "frame_channel.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace vscreen::transport {
namespace {

constexpr DWORD kLockTimeoutMs = 1000u;

uint64_t FrameBytes(uint32_t width, uint32_t height, uint32_t bpp)
{
    return static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * bpp;
}

} // namespace

FrameChannel::~FrameChannel()
{
    Close();
}

proto::SharedHeader *FrameChannel::header() const
{
    return static_cast<proto::SharedHeader *>(view_);
}

uint8_t *FrameChannel::frame() const
{
    if (!view_) {
        return nullptr;
    }
    return static_cast<uint8_t *>(view_) + proto::kDataHeaderSize;
}

uint32_t FrameChannel::target_pitch() const
{
    if (!header()) {
        return 0;
    }
    return proto::Align4(header()->width * header()->bytes_per_pixel);
}

bool FrameChannel::CreateObjects(const proto::IpcNames &names,
                                 std::wstring *error)
{
    // 帧互斥量名称由 data map 名派生，客户端用同样规则打开。
    const std::wstring mutex_name = names.data_map + L".FrameLock";
    mutex_ = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    if (!mutex_) {
        if (error) {
            *error = L"CreateMutex(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    frame_event_ = CreateEventW(nullptr, FALSE, FALSE, names.frame_event.c_str());
    if (!frame_event_) {
        if (error) {
            *error = L"CreateEvent(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    return true;
}

bool FrameChannel::CreateHost(const proto::IpcNames &names, uint32_t width,
                              uint32_t height, proto::PixelFormat format,
                              uint32_t screen_generation, uint64_t session_id,
                              uint64_t host_start_filetime, std::wstring *error)
{
    Close();
    const uint32_t bpp = proto::BytesPerPixel(format);
    if (width < 16 || height < 16 || width > proto::kMaxWidth ||
        height > proto::kMaxHeight || bpp == 0) {
        if (error) {
            *error = L"invalid screen description for shared frame";
        }
        return false;
    }
    const uint64_t frame_bytes = FrameBytes(width, height, bpp);
    if (frame_bytes == 0 || frame_bytes > proto::kMaxFrameBytes) {
        if (error) {
            *error = L"framebuffer size exceeds the 64 MiB v1 limit";
        }
        return false;
    }
    mapping_size_ = static_cast<size_t>(proto::kDataHeaderSize + frame_bytes);
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                  static_cast<DWORD>(mapping_size_ >> 32),
                                  static_cast<DWORD>(mapping_size_ & 0xFFFFFFFFu),
                                  names.data_map.c_str());
    if (!mapping_) {
        if (error) {
            *error = L"CreateFileMapping(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    view_ = MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, mapping_size_);
    if (!view_) {
        if (error) {
            *error = L"MapViewOfFile(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        Close();
        return false;
    }
    if (!CreateObjects(names, error)) {
        Close();
        return false;
    }

    std::memset(view_, 0, mapping_size_);
    auto *h = header();
    h->magic = proto::kDataMagic;
    h->header_size = proto::kDataHeaderSize;
    h->protocol_version = proto::kProtocolVersion;
    h->abi_version = proto::kAbiVersion;
    h->session_id = session_id;
    h->host_pid = GetCurrentProcessId();
    h->screen_generation = screen_generation;
    h->width = width;
    h->height = height;
    h->pixel_format = static_cast<uint32_t>(format);
    h->bytes_per_pixel = bpp;
    h->frame_stride_bytes = width * bpp;
    h->flags = proto::kSharedFlagReady;
    h->host_start_filetime = host_start_filetime;
    h->frame_capacity_bytes = frame_bytes;
    h->frame_write_seq = 0;
    h->total_bytes_accepted = 0;
    h->state = 1;
    h->latest_seqlock = 0;
    h->latest_sequence = 0;
    h->latest_timestamp_us = 0;
    h->touch_write_seq = 0;
    h->touch_dropped_count = 0;
    h->dirty_count = 1;
    h->dirty[0] = {0, 0, static_cast<int32_t>(width),
                   static_cast<int32_t>(height)};
    MemoryBarrier();
    SetEvent(frame_event_);
    host_ = true;
    return true;
}

bool FrameChannel::ValidateHeader(const proto::DiscoveryBlock &discovery,
                                  std::wstring *error)
{
    if (!view_) {
        if (error) {
            *error = L"frame mapping is not open";
        }
        return false;
    }
    const auto *h = header();
    const uint32_t bpp =
        proto::BytesPerPixel(static_cast<proto::PixelFormat>(h->pixel_format));
    const uint64_t expected =
        static_cast<uint64_t>(h->width) * h->height * bpp;
    if (h->magic != proto::kDataMagic ||
        h->header_size != proto::kDataHeaderSize ||
        h->protocol_version != proto::kProtocolVersion ||
        h->abi_version != proto::kAbiVersion) {
        if (error) {
            *error = L"shared frame magic/version mismatch";
        }
        return false;
    }
    if (h->session_id != discovery.session_id ||
        h->screen_generation != discovery.screen_generation) {
        if (error) {
            *error = L"shared frame session/generation mismatch";
        }
        return false;
    }
    if (h->state == 0 || h->width != discovery.width ||
        h->height != discovery.height ||
        h->pixel_format != discovery.pixel_format ||
        bpp != discovery.bytes_per_pixel || h->frame_stride_bytes !=
            h->width * h->bytes_per_pixel ||
        expected > proto::kMaxFrameBytes ||
        mapping_size_ < proto::kDataHeaderSize + expected) {
        if (error) {
            *error = L"shared frame description is inconsistent";
        }
        return false;
    }
    return true;
}

bool FrameChannel::OpenClient(const proto::DiscoveryBlock &discovery,
                              std::wstring *error)
{
    Close();
    host_ = false;
    mapping_ = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE,
                                discovery.data_map_name);
    if (!mapping_) {
        if (error) {
            *error = L"OpenFileMapping(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    mapping_size_ = static_cast<size_t>(discovery.data_map_size);
    view_ = MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, mapping_size_);
    if (!view_) {
        if (error) {
            *error = L"MapViewOfFile(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        Close();
        return false;
    }

    const std::wstring mutex_name =
        std::wstring(discovery.data_map_name) + L".FrameLock";
    mutex_ = OpenMutexW(MUTEX_MODIFY_STATE | SYNCHRONIZE, FALSE,
                        mutex_name.c_str());
    if (!mutex_) {
        if (error) {
            *error = L"OpenMutex(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        Close();
        return false;
    }
    frame_event_ = OpenEventW(EVENT_MODIFY_STATE | SYNCHRONIZE, FALSE,
                              discovery.frame_event_name);
    if (!frame_event_) {
        if (error) {
            *error = L"OpenEvent(frame) failed: " +
                     proto::Win32ErrorText(GetLastError());
        }
        Close();
        return false;
    }
    if (!ValidateHeader(discovery, error)) {
        Close();
        return false;
    }
    return true;
}

bool FrameChannel::LockFrame(std::wstring *error)
{
    if (!mutex_) {
        if (error) {
            *error = L"frame mutex is not open";
        }
        return false;
    }
    const DWORD result = WaitForSingleObject(mutex_, kLockTimeoutMs);
    if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED) {
        if (error) {
            *error = result == WAIT_TIMEOUT
                         ? L"timeout waiting for frame mutex"
                         : L"wait for frame mutex failed: " +
                               proto::Win32ErrorText(GetLastError());
        }
        return false;
    }
    locked_ = true;
    return true;
}

void FrameChannel::UnlockFrame()
{
    if (locked_ && mutex_) {
        ReleaseMutex(mutex_);
    }
    locked_ = false;
}

void FrameChannel::AddDirtyLocked(int32_t x, int32_t y, uint32_t width,
                                  uint32_t height)
{
    auto *h = header();
    if (h->dirty_count < proto::kDirtyRectCapacity) {
        h->dirty[h->dirty_count++] = {x, y, static_cast<int32_t>(width),
                                      static_cast<int32_t>(height)};
        return;
    }

    // 区域表满：合并为一个包围盒，保持“最新完整状态”语义。多上传一点
    // 像素是可接受的，丢更新则不可接受。
    int32_t left = x;
    int32_t top = y;
    int32_t right = x + static_cast<int32_t>(width);
    int32_t bottom = y + static_cast<int32_t>(height);
    for (uint32_t i = 0; i < h->dirty_count; ++i) {
        left = std::min(left, h->dirty[i].x);
        top = std::min(top, h->dirty[i].y);
        right = std::max(right, h->dirty[i].x + h->dirty[i].width);
        bottom = std::max(bottom, h->dirty[i].y + h->dirty[i].height);
    }
    h->dirty_count = 1;
    h->dirty[0] = {left, top, right - left, bottom - top};
}

int32_t FrameChannel::WriteRect(int32_t x, int32_t y, uint32_t width,
                                uint32_t height, const void *pixels,
                                uint64_t pixels_size_bytes,
                                uint64_t stride_bytes, uint32_t pixel_format,
                                uint32_t flags)
{
    if (!view_ || host_) {
        return -2; // not connected / wrong side
    }
    auto *h = header();
    const uint32_t bpp = h->bytes_per_pixel;
    const uint64_t row_bytes = static_cast<uint64_t>(width) * bpp;
    if (x < 0 || y < 0 || width == 0 || height == 0 ||
        static_cast<uint32_t>(x) + width > h->width ||
        static_cast<uint32_t>(y) + height > h->height || bpp == 0 ||
        pixel_format != h->pixel_format || stride_bytes < row_bytes ||
        stride_bytes > std::numeric_limits<uint32_t>::max()) {
        return -1;
    }
    if (height > 1) {
        const uint64_t last_offset = (height - 1ull) * stride_bytes;
        if (last_offset > pixels_size_bytes ||
            row_bytes > pixels_size_bytes - last_offset) {
            return -8;
        }
    } else if (row_bytes > pixels_size_bytes) {
        return -8;
    }
    if (flags & ~proto::kWriteFlagKnown) {
        return -1;
    }
    if ((flags & proto::kWriteFlagDeferPresent) &&
        (flags & proto::kWriteFlagFlush)) {
        return -1;
    }
    if (!pixels) {
        return -1;
    }

    std::wstring lock_error;
    if (!LockFrame(&lock_error)) {
        return -9;
    }
    const uint32_t src_stride = static_cast<uint32_t>(stride_bytes);
    const uint32_t dst_stride = h->frame_stride_bytes;
    const auto *src = static_cast<const uint8_t *>(pixels);
    uint8_t *dst = frame() + static_cast<size_t>(y) * dst_stride +
                   static_cast<size_t>(x) * bpp;
    for (uint32_t row = 0; row < height; ++row) {
        std::memcpy(dst, src, static_cast<size_t>(row_bytes));
        src += src_stride;
        dst += dst_stride;
    }
    AddDirtyLocked(x, y, width, height);
    InterlockedIncrement64(&h->frame_write_seq);
    InterlockedAdd64(&h->total_bytes_accepted,
                     static_cast<LONGLONG>(row_bytes * height));
    UnlockFrame();

    if (!(flags & proto::kWriteFlagDeferPresent)) {
        SetEvent(frame_event_);
    }
    return 0;
}

bool FrameChannel::SnapshotDirty(std::vector<uint8_t> &staging,
                                 std::vector<proto::DirtyRect> &rects,
                                 uint32_t *bytes_copied, std::wstring *error)
{
    auto *h = header();
    if (!view_ || !host_ || !h || h->bytes_per_pixel == 0) {
        if (error) {
            *error = L"frame snapshot on invalid channel";
        }
        return false;
    }
    if (!LockFrame(error)) {
        return false;
    }
    if (h->dirty_count == 0) {
        UnlockFrame();
        return false;
    }

    const uint32_t pitch = target_pitch();
    const size_t required = static_cast<size_t>(pitch) * h->height;
    if (staging.size() != required) {
        staging.resize(required);
    }
    rects.clear();
    uint64_t total = 0;
    const uint32_t bpp = h->bytes_per_pixel;
    const uint32_t src_stride = h->frame_stride_bytes;
    const uint8_t *src_frame = frame();
    for (uint32_t i = 0; i < h->dirty_count; ++i) {
        proto::DirtyRect rect = h->dirty[i];
        if (rect.width <= 0 || rect.height <= 0 || rect.x < 0 || rect.y < 0 ||
            static_cast<uint32_t>(rect.x) + static_cast<uint32_t>(rect.width) >
                h->width ||
            static_cast<uint32_t>(rect.y) + static_cast<uint32_t>(rect.height) >
                h->height) {
            continue;
        }
        const uint32_t row_bytes = static_cast<uint32_t>(rect.width) * bpp;
        const uint8_t *src = src_frame + static_cast<size_t>(rect.y) * src_stride +
                             static_cast<size_t>(rect.x) * bpp;
        uint8_t *dst = staging.data() + static_cast<size_t>(rect.y) * pitch +
                       static_cast<size_t>(rect.x) * bpp;
        for (int32_t row = 0; row < rect.height; ++row) {
            std::memcpy(dst, src, row_bytes);
            src += src_stride;
            dst += pitch;
        }
        rects.push_back(rect);
        total += static_cast<uint64_t>(row_bytes) * rect.height;
    }
    h->dirty_count = 0;
    UnlockFrame();
    if (bytes_copied) {
        *bytes_copied = static_cast<uint32_t>(
            std::min<uint64_t>(total, std::numeric_limits<uint32_t>::max()));
    }
    return !rects.empty();
}

bool FrameChannel::MarkFullDirty()
{
    auto *h = header();
    if (!view_ || !host_ || !h) {
        return false;
    }
    std::wstring error;
    if (!LockFrame(&error)) {
        return false;
    }
    h->dirty_count = 1;
    h->dirty[0] = {0, 0, static_cast<int32_t>(h->width),
                   static_cast<int32_t>(h->height)};
    UnlockFrame();
    if (frame_event_) {
        SetEvent(frame_event_);
    }
    return true;
}

bool FrameChannel::CopyFullFrame(std::vector<uint8_t> &out, std::wstring *error)
{
    auto *h = header();
    if (!view_ || !host_ || !h || h->width == 0 || h->height == 0 ||
        h->bytes_per_pixel == 0) {
        if (error) {
            *error = L"frame channel is not available";
        }
        return false;
    }
    if (!LockFrame(error)) {
        return false;
    }
    const uint64_t bytes = static_cast<uint64_t>(h->width) * h->height *
                           h->bytes_per_pixel;
    if (bytes > proto::kMaxFrameBytes) {
        UnlockFrame();
        if (error) {
            *error = L"frame size exceeds limit";
        }
        return false;
    }
    out.resize(static_cast<size_t>(bytes));
    std::memcpy(out.data(), frame(), static_cast<size_t>(bytes));
    UnlockFrame();
    return true;
}

void FrameChannel::SetClientConnected(bool connected)
{
    auto *h = header();
    if (!h) {
        return;
    }
    if (connected) {
        InterlockedOr(&h->flags, static_cast<LONG>(proto::kSharedFlagClientConnected));
    } else {
        InterlockedAnd(&h->flags,
                       ~static_cast<LONG>(proto::kSharedFlagClientConnected));
    }
}

void FrameChannel::Close()
{
    if (locked_ && mutex_) {
        ReleaseMutex(mutex_);
        locked_ = false;
    }
    if (frame_event_) {
        CloseHandle(frame_event_);
        frame_event_ = nullptr;
    }
    if (mutex_) {
        CloseHandle(mutex_);
        mutex_ = nullptr;
    }
    if (view_) {
        UnmapViewOfFile(view_);
        view_ = nullptr;
    }
    if (mapping_) {
        CloseHandle(mapping_);
        mapping_ = nullptr;
    }
    mapping_size_ = 0;
    host_ = false;
}

} // namespace vscreen::transport
