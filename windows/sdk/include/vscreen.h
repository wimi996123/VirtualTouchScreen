/*
 * vscreen.h - VirtualTouchScreen 客户端 C ABI
 *
 * 平台：Windows 10/11 x64。
 * 语言：C99 及以上；也可由 C++17 及以上包含。
 *
 * 本 DLL 只导出以下三个函数：
 *   VScreen_WriteRect
 *   VScreen_ReadTouch
 *   VScreen_SetTouchCallback
 *
 * 设计约束：
 *   - 结构体使用编译器默认对齐（x64 下指针/uint64_t 为 8 字节对齐）。
 *   - 所有跨边界字段均为固定宽度整数或调用方拥有的缓冲区指针。
 *   - 不传递 C++ 对象、C++ 异常或需要另一侧释放的隐藏堆对象。
 *   - 头文件中的 static_assert 固定 v1 ABI 的字段偏移；修改布局必须提升
 *     VSCREEN_ABI_VERSION，并同步更新 docs/api.md 与 docs/protocol.md。
 */
#ifndef VSCREEN_H
#define VSCREEN_H

#include <stddef.h>
#include <stdint.h>

#if !defined(_WIN64)
#error "vscreen.h: first release supports Windows x64 only"
#endif

#if defined(_WIN32)
#  if defined(VSCREEN_EXPORTS)
#    define VSCREEN_API __declspec(dllexport)
#  else
#    define VSCREEN_API __declspec(dllimport)
#  endif
#  if defined(_MSC_VER)
#    define VSCREEN_CALL __cdecl
#  else
#    define VSCREEN_CALL __attribute__((cdecl))
#  endif
#else
#  error "vscreen.h: Windows is required"
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define VSCREEN_ABI_VERSION 1u

#define VSCREEN_MIN_WIDTH 16u
#define VSCREEN_MIN_HEIGHT 16u
#define VSCREEN_MAX_WIDTH 4096u
#define VSCREEN_MAX_HEIGHT 4096u
/* 4096 * 4096 * 4，同时作为单块共享内存的硬上限。 */
#define VSCREEN_MAX_FRAMEBUFFER_BYTES (64ull * 1024ull * 1024ull)

/*
 * 像素格式编号。
 *
 * 所有多字节整数均为小端（Little Endian）。这是 v1 的固定约定，UI 不提供
 * 大端切换。下面“内存字节”一行描述的是每个像素在内存中的字节顺序，而
 * 不是 32 位整数书写顺序。
 *
 * VSCREEN_PIXEL_FORMAT_RGB565:
 *   16 位/像素；位布局 RRRRRGGG GGGBBBBB（R 位 15..11，G 位 10..5，
 *   B 位 4..0）；内存字节 [低字节][高字节]。
 *   纯红 0xF800 -> 00 F8；纯绿 0x07E0 -> E0 07；纯蓝 0x001F -> 1F 00。
 *
 * VSCREEN_PIXEL_FORMAT_RGB888:
 *   24 位/像素；内存字节 [R][G][B]；一行的像素连续排列，末尾无隐式 padding。
 *   纯红 FF 00 00；纯绿 00 FF 00；纯蓝 00 00 FF。
 *
 * VSCREEN_PIXEL_FORMAT_XRGB8888:
 *   32 位/像素；32 位字 XXRRGGBB（X 被忽略）；内存字节 [B][G][R][X]。
 *   纯红 00 00 FF 00；纯绿 00 FF 00 00；纯蓝 FF 00 00 00。
 *
 * VSCREEN_PIXEL_FORMAT_ARGB8888:
 *   32 位/像素；32 位字 AARRGGBB；内存字节 [B][G][R][A]。
 *   纯红 00 00 FF FF（A=FF）；纯绿 00 FF 00 FF；纯蓝 FF 00 00 FF。
 *
 * v1 的屏幕默认不透明：X 字节被忽略，A 字节被忽略，显示端不会执行 alpha
 * 混合，最终画面 alpha 恒为 1。后续如需透明合成，必须通过新格式或新 ABI
 * 明确定义，不能在 v1 内暗中改变行为。
 */
typedef uint32_t VScreenPixelFormat;
#define VSCREEN_PIXEL_FORMAT_UNKNOWN 0u
#define VSCREEN_PIXEL_FORMAT_RGB565 1u
#define VSCREEN_PIXEL_FORMAT_RGB888 2u
#define VSCREEN_PIXEL_FORMAT_XRGB8888 3u
#define VSCREEN_PIXEL_FORMAT_ARGB8888 4u

/* VScreen_WriteRect 的 flags；未知位会被拒绝。 */
#define VSCREEN_WRITE_FLAG_NONE 0x00000000u
/* 本矩形是批次中的中间提交：仍同步复制像素，但不立即唤醒显示线程。
 * 显示线程最迟在下一次呈现周期（目标帧率上限内）自动兜底刷新，因此即使
 * 客户端永远不发送结束标志也不会无限等待。 */
#define VSCREEN_WRITE_FLAG_DEFER_PRESENT 0x00000001u
/* 明确表示批次结束并立即唤醒显示线程；不能与 DEFER_PRESENT 同时使用。 */
#define VSCREEN_WRITE_FLAG_FLUSH 0x00000002u

/* VScreen_ReadTouch 的 mode。 */
#define VSCREEN_TOUCH_MODE_LATEST 0u /* 只读最新状态，不消费事件队列 */
#define VSCREEN_TOUCH_MODE_EVENT 1u  /* 非阻塞读取一条排队事件；空则回退到最新状态 */

/* 触摸事件类型。 */
#define VSCREEN_TOUCH_EVENT_NONE 0u
#define VSCREEN_TOUCH_EVENT_DOWN 1u
#define VSCREEN_TOUCH_EVENT_MOVE 2u
#define VSCREEN_TOUCH_EVENT_UP 3u
#define VSCREEN_TOUCH_EVENT_CANCEL 4u

/* 返回值。成功为 0，错误为负；ReadTouch 的“队列为空”仍返回 0，并通过
 * has_event == 0 表示。 */
#define VSCREEN_OK 0
#define VSCREEN_E_INVALID_ARGUMENT (-1) /* 结构体大小/指针/模式等参数非法 */
#define VSCREEN_E_NOT_CONNECTED (-2)    /* 软件未运行、屏幕未创建或连接已断开 */
#define VSCREEN_E_DEVICE_BUSY (-3)      /* 已有另一个客户端占用该屏幕 */
#define VSCREEN_E_ABI_MISMATCH (-4)     /* DLL 与主机协议的 ABI 版本不兼容 */
#define VSCREEN_E_UNSUPPORTED_FORMAT (-5)
#define VSCREEN_E_FORMAT_MISMATCH (-6)  /* 请求格式与当前屏幕配置不一致 */
#define VSCREEN_E_OUT_OF_BOUNDS (-7)    /* x/y/w/h 超出逻辑屏幕；v1 不做隐式裁剪 */
#define VSCREEN_E_BUFFER_TOO_SMALL (-8) /* stride / 总字节数不足 */
#define VSCREEN_E_TIMEOUT (-9)          /* 连接或内部同步等待超时 */
#define VSCREEN_E_WRONG_THREAD (-10)    /* 例如在触摸回调内注销自身 */
#define VSCREEN_E_QUEUE_OVERFLOW (-11)  /* 触摸队列发生溢出；output 仍为最新状态 */
#define VSCREEN_E_INTERNAL (-12)
#define VSCREEN_E_NOT_READY (-13)       /* 主机存在但尚未完成屏幕/共享内存初始化 */

/*
 * 设备信息。放在触摸输出结构内，使客户端不需要第四个公开函数即可取得
 * 当前逻辑宽高与像素格式。struct_size / abi_version 由 DLL 填写。
 */
typedef struct VScreenScreenInfo_t {
    uint32_t struct_size;   /* sizeof(VScreenScreenInfo_t) */
    uint32_t abi_version;   /* VSCREEN_ABI_VERSION */
    uint32_t width;         /* 逻辑宽度，像素 */
    uint32_t height;        /* 逻辑高度，像素 */
    uint32_t pixel_format;  /* VSCREEN_PIXEL_FORMAT_* */
    uint32_t bytes_per_pixel;
    uint32_t generation;    /* 屏幕/配置代数；变化时客户端应重置输入缓存 */
    uint32_t reserved0;
    uint64_t session_id;    /* 主机本次运行的会话标识 */
    uint64_t reserved[3];
} VScreenScreenInfo_t;

/*
 * 触摸输出。
 *
 * 调用方填写 struct_size 与 abi_version；DLL 写入其余字段。调用方在调用前
 * 应把整个结构清零（DLL 也会清零 v1 已知区域）。
 *
 * x/y 是逻辑屏幕坐标，满足 0 <= x < width, 0 <= y < height。
 * 释放后 pressed == 0，x/y 保留最后有效坐标。
 * has_event 表示本次是否从该消费者自己的队列游标取得一条新事件。
 * has_more 表示该消费者队列中还有未读事件。
 * queue_overflow / queue_overflow_count 在同一消费者游标发生溢出时置位；
 * 此时 VScreen_ReadTouch 返回 VSCREEN_E_QUEUE_OVERFLOW，但 output 仍是最新
 * 一致状态（不会出现永久 pressed=1 的卡死）。
 */
typedef struct VScreenTouch_t {
    uint32_t struct_size;        /* sizeof(VScreenTouch_t) */
    uint32_t abi_version;        /* VSCREEN_ABI_VERSION */
    int32_t x;
    int32_t y;
    uint32_t pressed;
    uint32_t has_event;
    uint32_t has_more;
    uint32_t event_type;         /* VSCREEN_TOUCH_EVENT_*，最新模式下为最近事件类型 */
    uint32_t queue_overflow;
    uint32_t queue_overflow_count;
    uint32_t reserved0;
    uint32_t reserved1;
    uint64_t sequence;           /* 事件序号；最新状态保留最后一个事件序号 */
    uint64_t timestamp_us;       /* QueryPerformanceCounter 换算的单调微秒时间戳 */
    VScreenScreenInfo_t screen;  /* 独立设备信息部分 */
    uint64_t reserved[4];
} VScreenTouch_t;

/* VScreen_WriteRect 请求。调用方拥有 pixels 指向的内存。 */
typedef struct VScreenWriteRect_t {
    uint32_t struct_size;        /* sizeof(VScreenWriteRect_t) 或未来更大版本 */
    uint32_t abi_version;        /* VSCREEN_ABI_VERSION */
    int32_t x;                   /* 目标左上角，逻辑坐标 */
    int32_t y;
    uint32_t width;              /* 像素数，必须 > 0 */
    uint32_t height;             /* 像素数，必须 > 0 */
    const void *pixels;          /* 源缓冲区首像素地址；调用期间有效即可 */
    uint64_t pixels_size_bytes;  /* 源缓冲区可读总字节数 */
    uint64_t stride_bytes;       /* 相邻扫描行首字节距离，>= width*bytes_per_pixel */
    uint32_t pixel_format;       /* 必须等于当前屏幕格式 */
    uint32_t flags;              /* VSCREEN_WRITE_FLAG_* */
    uint64_t reserved0;
    uint64_t reserved[3];
} VScreenWriteRect_t;

/*
 * 触摸事件回调。callback 在 DLL 创建的专用线程中串行调用；sample 指向
 * 本次调用期间有效的栈上结构，需要保留时必须自行复制。回调应快速返回。
 *
 * 禁止在回调内部注销或替换自身（会返回 VSCREEN_E_WRONG_THREAD），也禁止
 * 在回调中执行阻塞等待。回调内部可以安全调用 VScreen_ReadTouch。
 */
typedef void (VSCREEN_CALL *VScreenTouchCallback_t)(const VScreenTouch_t *sample,
                                                     void *user_data);

/*
 * 同步写入一个矩形像素块。坐标原点为逻辑屏幕左上角。
 *
 * - 成功返回表示像素已经被复制进共享完整帧缓存，调用方可以立即复用或释放
 *   pixels；不表示已经 GPU 呈现。
 * - 只覆盖指定矩形，其他区域保留。
 * - 越界直接返回 VSCREEN_E_OUT_OF_BOUNDS，不隐式裁剪。
 * - 行列乘法、stride 和总长度都会做 64 位溢出检查。
 * - 不要求最后一行末尾有 padding：所需字节数按实际访问范围计算。
 * - pixels 只同步读取，DLL 不会保存该指针。
 * - 格式必须与当前屏幕配置一致，否则返回 VSCREEN_E_FORMAT_MISMATCH。
 * - 未连接/未创建屏幕返回 VSCREEN_E_NOT_CONNECTED，可稍后重试。
 */
VSCREEN_API int32_t VSCREEN_CALL VScreen_WriteRect(const VScreenWriteRect_t *request);

/*
 * 非阻塞读取触摸状态。
 *
 * VSCREEN_TOUCH_MODE_LATEST:
 *   只取共享缓存中的最新状态，不消费任何事件；has_event 恒为 0。
 * VSCREEN_TOUCH_MODE_EVENT:
 *   若该消费者的队列游标后有事件，取一条并置 has_event=1；否则返回最新状态
 *   并置 has_event=0。has_more 表示后面还有。
 *
 * 轮询与回调是相互独立的消费游标：轮询不会消费回调的事件，反之亦然。
 * 队列溢出时返回 VSCREEN_E_QUEUE_OVERFLOW，并填入最新状态。
 * 所有读取都立即返回，不等待下一次鼠标输入。
 */
VSCREEN_API int32_t VSCREEN_CALL VScreen_ReadTouch(uint32_t mode,
                                                   VScreenTouch_t *output);

/*
 * 注册/替换触摸回调；callback == NULL 表示注销。
 *
 * - 注册在软件未运行/屏幕未创建时也会成功并保留；后台线程会持续尝试连接。
 * - 回调线程通过事件等待唤醒，不忙循环。
 * - 注销返回后，保证此前已开始的回调已经执行完毕，且不会再调用旧回调。
 * - 在回调内部调用本函数（包括注销自身）立即返回 E_WRONG_THREAD，不改变
 *   注册状态，避免自等待死锁。
 * - 回调内可调用 VScreen_ReadTouch。
 * - 用户上下文 user_data 原样传给回调；DLL 不释放它。
 */
VSCREEN_API int32_t VSCREEN_CALL VScreen_SetTouchCallback(
    VScreenTouchCallback_t callback, void *user_data);

/* ------------------------------------------------------------------------- */
/* ABI 布局检查（C11/C++11）。若编译失败，说明目标不是 v1 ABI。             */
/* ------------------------------------------------------------------------- */

#if defined(__cplusplus)
#  define VSCREEN_STATIC_ASSERT(c, m) static_assert((c), m)
#elif defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
#  define VSCREEN_STATIC_ASSERT(c, m) _Static_assert((c), m)
#else
#  define VSCREEN_STATIC_ASSERT(c, m) /* C99 客户端无法进行编译期布局检查 */
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

VSCREEN_STATIC_ASSERT(sizeof(VScreenScreenInfo_t) == 64, "v1 screen info size");
VSCREEN_STATIC_ASSERT(offsetof(VScreenScreenInfo_t, width) == 8, "v1 width offset");
VSCREEN_STATIC_ASSERT(offsetof(VScreenScreenInfo_t, session_id) == 32, "v1 session offset");

VSCREEN_STATIC_ASSERT(sizeof(VScreenTouch_t) == 160, "v1 touch size");
VSCREEN_STATIC_ASSERT(offsetof(VScreenTouch_t, x) == 8, "v1 touch.x offset");
VSCREEN_STATIC_ASSERT(offsetof(VScreenTouch_t, sequence) == 48, "v1 touch.seq offset");
VSCREEN_STATIC_ASSERT(offsetof(VScreenTouch_t, screen) == 64, "v1 touch.screen offset");

VSCREEN_STATIC_ASSERT(sizeof(VScreenWriteRect_t) == 88, "v1 write size");
VSCREEN_STATIC_ASSERT(offsetof(VScreenWriteRect_t, pixels) == 24, "v1 write.pixels offset");
VSCREEN_STATIC_ASSERT(offsetof(VScreenWriteRect_t, pixels_size_bytes) == 32,
                      "v1 write.size offset");
VSCREEN_STATIC_ASSERT(offsetof(VScreenWriteRect_t, stride_bytes) == 40,
                      "v1 write.stride offset");

/* 便捷错误文本；不是导出函数，不会增加 DLL 导出符号。 */
static inline const char *VScreen_StatusText(int32_t status)
{
    switch (status) {
    case VSCREEN_OK: return "OK";
    case VSCREEN_E_INVALID_ARGUMENT: return "invalid argument";
    case VSCREEN_E_NOT_CONNECTED: return "not connected";
    case VSCREEN_E_DEVICE_BUSY: return "device busy";
    case VSCREEN_E_ABI_MISMATCH: return "ABI mismatch";
    case VSCREEN_E_UNSUPPORTED_FORMAT: return "unsupported pixel format";
    case VSCREEN_E_FORMAT_MISMATCH: return "format mismatch";
    case VSCREEN_E_OUT_OF_BOUNDS: return "out of bounds";
    case VSCREEN_E_BUFFER_TOO_SMALL: return "buffer too small";
    case VSCREEN_E_TIMEOUT: return "timeout";
    case VSCREEN_E_WRONG_THREAD: return "wrong thread";
    case VSCREEN_E_QUEUE_OVERFLOW: return "touch queue overflow";
    case VSCREEN_E_INTERNAL: return "internal error";
    case VSCREEN_E_NOT_READY: return "not ready";
    default: return "unknown status";
    }
}

#endif /* VSCREEN_H */
