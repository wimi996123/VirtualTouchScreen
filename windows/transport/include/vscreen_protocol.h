/*
 * vscreen_protocol.h - VirtualTouchScreen 内部跨进程协议
 *
 * 该头文件不是客户端 SDK 的一部分。主机与 vscreen.dll 共同包含它。
 * 所有跨进程结构都是固定宽度 POD：不包含指针、size_t、STL 类型或
 * 编译器特有布局。共享对象名称包含当前用户 SID 哈希与会话 ID，避免
 * 不同用户或旧会话互相接管。
 */
#ifndef VSCREEN_PROTOCOL_H
#define VSCREEN_PROTOCOL_H

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace vscreen::proto {

constexpr uint32_t kDiscoveryMagic = 0x56534431u;  /* 'VSD1' */
constexpr uint32_t kDataMagic = 0x56534352u;       /* 'VSCR' */
constexpr uint32_t kProtocolVersion = 1u;
constexpr uint32_t kDiscoveryVersion = 1u;
constexpr uint32_t kAbiVersion = 1u; /* 必须与 sdk/include/vscreen.h 保持一致 */

constexpr uint32_t kMaxWidth = 4096u;
constexpr uint32_t kMaxHeight = 4096u;
constexpr uint64_t kMaxFrameBytes = 64ull * 1024ull * 1024ull;

constexpr uint32_t kDirtyRectCapacity = 16u;
constexpr uint32_t kTouchQueueCapacity = 256u;

/* 数据映射开头保留 16 KiB 给共享头，之后是紧密排列的完整帧缓存。 */
constexpr uint32_t kDataHeaderSize = 16u * 1024u;
constexpr uint32_t kDiscoveryMapSize = 8192u;

constexpr uint32_t kSharedFlagReady = 0x00000001u;
constexpr uint32_t kSharedFlagClientConnected = 0x00000002u;

/* 与 sdk/include/vscreen.h 的 VSCREEN_WRITE_FLAG_* 保持一致。 */
constexpr uint32_t kWriteFlagDeferPresent = 0x00000001u;
constexpr uint32_t kWriteFlagFlush = 0x00000002u;
constexpr uint32_t kWriteFlagKnown = kWriteFlagDeferPresent | kWriteFlagFlush;

enum class DiscoveryState : LONG {
    Empty = 0,
    Starting = 1,
    Ready = 2,
    Stopping = 3,
};

enum class TouchEventType : uint32_t {
    None = 0,
    Down = 1,
    Move = 2,
    Up = 3,
    Cancel = 4,
};

enum class PixelFormat : uint32_t {
    Unknown = 0,
    Rgb565 = 1,
    Rgb888 = 2,
    Xrgb8888 = 3,
    Argb8888 = 4,
};

#pragma pack(push, 4)
struct DirtyRect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
};
#pragma pack(pop)

#pragma pack(push, 8)
/* 触摸事件的发布状态。字段本身由生产者串行写入；消费者用 seqlock 读取。 */
struct SharedTouchState {
    int32_t x;
    int32_t y;
    uint32_t pressed;
    uint32_t event_type;
    uint32_t reserved0;
    uint32_t reserved1;
    uint64_t sequence;
    uint64_t timestamp_us;
    uint64_t reserved[2];
};

/* 每个槽位自带 seqlock，允许生产者覆盖旧事件而读者不会读到撕裂字段。 */
struct SharedTouchEvent {
    volatile LONG lock;  /* 偶数稳定，奇数写入中 */
    int32_t x;
    int32_t y;
    uint32_t pressed;
    uint32_t event_type;
    uint32_t reserved0;
    uint64_t sequence;
    uint64_t timestamp_us;
    uint64_t reserved[1];
};
#pragma pack(pop)

/*
 * 完整帧数据头。
 *
 * 同步：
 *   - dirty_count / dirty[] / frame 受主机创建的命名互斥量保护。
 *   - latest 受 latest_seqlock 保护（单写多读 seqlock）。
 *   - touch_events 每个槽位有自己的 lock；touch_write_seq 最后发布。
 *   - frame_write_seq / bytes 使用 Interlocked*，只作为统计与调试用途。
 */
#pragma pack(push, 8)
struct SharedHeader {
    uint32_t magic;
    uint32_t header_size;
    uint32_t protocol_version;
    uint32_t abi_version;
    uint64_t session_id;
    uint32_t host_pid;
    uint32_t screen_generation;

    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t bytes_per_pixel;

    uint32_t frame_stride_bytes;
    volatile LONG flags;
    uint64_t host_start_filetime;

    uint64_t frame_capacity_bytes;
    volatile LONG64 frame_write_seq;
    volatile LONG64 total_bytes_accepted;
    volatile LONG state;

    volatile LONG latest_seqlock;
    uint32_t reserved0;
    uint64_t latest_sequence;
    uint64_t latest_timestamp_us;

    volatile LONG64 touch_write_seq;
    volatile LONG touch_dropped_count;
    uint32_t reserved1;
    uint32_t reserved2;

    uint32_t dirty_count;
    uint32_t reserved3;
    DirtyRect dirty[kDirtyRectCapacity];

    SharedTouchState latest;
    SharedTouchEvent touch_events[kTouchQueueCapacity];
};
#pragma pack(pop)

struct DiscoveryBlock {
    uint32_t magic;
    uint32_t struct_size;
    uint32_t discovery_version;
    uint32_t abi_version;
    volatile LONG state;
    uint32_t host_pid;
    uint64_t host_start_filetime;
    uint64_t session_id;

    uint32_t screen_generation;
    uint32_t width;
    uint32_t height;
    uint32_t pixel_format;
    uint32_t bytes_per_pixel;
    uint32_t reserved0;
    uint64_t data_map_size;

    wchar_t data_map_name[160];
    wchar_t frame_event_name[160];
    wchar_t touch_event_name[160];
    wchar_t host_alive_event_name[160];
    wchar_t pipe_name[160];
    wchar_t reserved_names[4][64];
    uint32_t reserved[32];
};

struct PipeHello {
    uint32_t magic;
    uint32_t struct_size;
    uint32_t protocol_version;
    uint32_t abi_version;
    uint32_t client_pid;
    uint32_t reserved0;
    uint64_t expected_session_id;
    uint64_t client_start_filetime;
    wchar_t client_name[64];
};

struct PipeReply {
    uint32_t magic;
    int32_t status;
    uint32_t struct_size;
    uint32_t protocol_version;
    uint32_t abi_version;
    uint32_t reserved0;
    uint64_t session_id;
    uint64_t screen_generation;
    wchar_t message[128];
};

constexpr uint32_t kPipeMagic = 0x56535045u; /* 'VSPE' */

struct IpcNames {
    std::wstring discovery;
    std::wstring instance_mutex;
    std::wstring pipe;
    std::wstring data_map;
    std::wstring frame_event;
    std::wstring touch_event;
    std::wstring host_alive_event;
};

/* 当前用户 SID 的稳定哈希（FNV-1a 64），用于隔离不同用户。 */
std::wstring CurrentUserKey();

/* 只依赖当前用户 SID 的固定名称；可在读取 discovery 之前使用。 */
std::wstring DiscoveryName();
std::wstring InstanceMutexName();
std::wstring PipeName();

/* 主机在创建会话 ID 后调用；data/event 名称包含会话 ID。 */
IpcNames MakeIpcNames(uint64_t session_id);

/* 生成主机运行会话 ID；仅主机调用。 */
uint64_t CreateSessionId();

/* FILETIME 转 uint64。 */
uint64_t FileTimeToUint64(const FILETIME &ft);

/* 当前进程启动时间（UTC FILETIME）。 */
uint64_t CurrentProcessStartTime();

/* 校验 PID 对应进程仍存活且启动时间匹配，用于识别旧 discovery。 */
bool IsProcessAliveWithStartTime(uint32_t pid, uint64_t start_filetime);

std::wstring FormatHex64(uint64_t value);

/* FormatMessageW 的便捷包装；失败时返回十六进制错误号。 */
std::wstring Win32ErrorText(DWORD error);

constexpr uint32_t BytesPerPixel(PixelFormat format)
{
    switch (format) {
    case PixelFormat::Rgb565: return 2;
    case PixelFormat::Rgb888: return 3;
    case PixelFormat::Xrgb8888: return 4;
    case PixelFormat::Argb8888: return 4;
    default: return 0;
    }
}

constexpr bool IsKnownFormat(PixelFormat format)
{
    return BytesPerPixel(format) != 0;
}

inline uint32_t Align4(uint32_t value)
{
    return (value + 3u) & ~3u;
}

} // namespace vscreen::proto

static_assert(sizeof(vscreen::proto::DirtyRect) == 16, "DirtyRect layout");
static_assert(sizeof(vscreen::proto::SharedTouchState) == 56, "SharedTouchState layout");
static_assert(sizeof(vscreen::proto::SharedTouchEvent) == 48, "SharedTouchEvent layout");
static_assert(offsetof(vscreen::proto::SharedHeader, dirty) == 148,
              "SharedHeader dirty offset");
static_assert(offsetof(vscreen::proto::SharedHeader, latest) == 408,
              "SharedHeader latest offset");
static_assert(offsetof(vscreen::proto::SharedHeader, touch_events) == 464,
              "SharedHeader event offset");
static_assert(sizeof(vscreen::proto::DiscoveryBlock) <=
                  vscreen::proto::kDiscoveryMapSize,
              "DiscoveryBlock must fit in discovery mapping");
static_assert(sizeof(vscreen::proto::SharedHeader) <=
                  vscreen::proto::kDataHeaderSize,
              "SharedHeader must fit in reserved area");

#endif /* VSCREEN_PROTOCOL_H */
