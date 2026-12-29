#ifndef VSCREEN_TRANSPORT_TOUCH_CHANNEL_H
#define VSCREEN_TRANSPORT_TOUCH_CHANNEL_H

#include "vscreen_protocol.h"

#include <cstdint>

namespace vscreen::transport {

struct TouchReadResult {
    bool has_event = false;
    bool has_more = false;
    bool overflow = false;
    uint32_t overflow_count = 0;
    proto::SharedTouchEvent event{};
};

/* 主机侧发布一个规范化触摸采样；返回本次事件的递增序号。 */
uint64_t PublishTouch(proto::SharedHeader *header, HANDLE touch_event,
                      proto::TouchEventType type, int32_t x, int32_t y,
                      bool pressed, uint64_t timestamp_us);

/* 客户端侧读取最新状态（seqlock，无锁、非阻塞）。 */
bool ReadLatest(const proto::SharedHeader *header,
                proto::SharedTouchState *out);

/* 当前已经发布到队列的事件序号。 */
uint64_t CurrentWriteSeq(const proto::SharedHeader *header);

/* 初始化消费者游标：跳过连接之前的历史事件。 */
void ResetCursorToNow(const proto::SharedHeader *header, uint64_t *cursor);

/*
 * 读取 cursor 指向的下一条事件。cursor 是“下一条要读的序号”（从 1 开始）。
 * 如果读者落后超过 256 条，返回 overflow=true，并把游标推到当前末尾。
 */
TouchReadResult ReadNext(const proto::SharedHeader *header, uint64_t *cursor);

} // namespace vscreen::transport

#endif
