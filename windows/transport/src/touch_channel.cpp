#include "touch_channel.h"

#include <cstring>

namespace vscreen::transport {
namespace {

int64_t ReadWriteSeq(const proto::SharedHeader *h)
{
    // InterlockedCompareExchange64 读取对齐的 64 位值，避免普通读在极端
    // 优化下的重排；比较值与写入值均为 0，不改变内存。
    return static_cast<int64_t>(InterlockedCompareExchange64(
        const_cast<volatile LONG64 *>(&h->touch_write_seq), 0, 0));
}

bool ReadLatestOnce(const proto::SharedHeader *h, proto::SharedTouchState *out)
{
    const LONG before = h->latest_seqlock;
    if (before & 1) {
        return false;
    }
    MemoryBarrier();
    std::memcpy(out, &h->latest, sizeof(*out));
    MemoryBarrier();
    const LONG after = h->latest_seqlock;
    return before == after && (after & 1) == 0;
}

} // namespace

uint64_t PublishTouch(proto::SharedHeader *header, HANDLE touch_event,
                      proto::TouchEventType type, int32_t x, int32_t y,
                      bool pressed, uint64_t timestamp_us)
{
    if (!header) {
        return 0;
    }
    const uint64_t seq = static_cast<uint64_t>(ReadWriteSeq(header)) + 1;

    // 先稳定发布最新状态，再发布事件；读者看到事件时最新状态已可读。
    InterlockedIncrement(&header->latest_seqlock);
    MemoryBarrier();
    header->latest.x = x;
    header->latest.y = y;
    header->latest.pressed = pressed ? 1u : 0u;
    header->latest.event_type = static_cast<uint32_t>(type);
    header->latest.sequence = seq;
    header->latest.timestamp_us = timestamp_us;
    header->latest_sequence = seq;
    header->latest_timestamp_us = timestamp_us;
    MemoryBarrier();
    InterlockedIncrement(&header->latest_seqlock);

    const uint64_t index = (seq - 1) % proto::kTouchQueueCapacity;
    proto::SharedTouchEvent *slot = &header->touch_events[index];
    InterlockedIncrement(&slot->lock);
    MemoryBarrier();
    slot->x = x;
    slot->y = y;
    slot->pressed = pressed ? 1u : 0u;
    slot->event_type = static_cast<uint32_t>(type);
    slot->reserved0 = 0;
    slot->sequence = seq;
    slot->timestamp_us = timestamp_us;
    MemoryBarrier();
    InterlockedIncrement(&slot->lock);
    MemoryBarrier();
    InterlockedIncrement64(&header->touch_write_seq);
    if (touch_event) {
        SetEvent(touch_event);
    }
    return seq;
}

bool ReadLatest(const proto::SharedHeader *header,
                proto::SharedTouchState *out)
{
    if (!header || !out) {
        return false;
    }
    for (int attempt = 0; attempt < 16; ++attempt) {
        if (ReadLatestOnce(header, out)) {
            return true;
        }
        YieldProcessor();
    }
    // 极端竞争下仍给出一份拷贝；调用方仍会用事件序号/代数做一致性检查。
    std::memcpy(out, &header->latest, sizeof(*out));
    return false;
}

uint64_t CurrentWriteSeq(const proto::SharedHeader *header)
{
    if (!header) {
        return 0;
    }
    return static_cast<uint64_t>(ReadWriteSeq(header));
}

void ResetCursorToNow(const proto::SharedHeader *header, uint64_t *cursor)
{
    if (!cursor) {
        return;
    }
    *cursor = CurrentWriteSeq(header) + 1;
}

TouchReadResult ReadNext(const proto::SharedHeader *header, uint64_t *cursor)
{
    TouchReadResult result;
    if (!header || !cursor) {
        return result;
    }
    const uint64_t write = CurrentWriteSeq(header);
    if (*cursor == 0) {
        *cursor = write + 1;
        return result;
    }
    if (*cursor > write) {
        return result;
    }

    const uint64_t oldest =
        write >= proto::kTouchQueueCapacity
            ? write - proto::kTouchQueueCapacity + 1
            : 1;
    if (*cursor < oldest) {
        result.overflow = true;
        result.overflow_count = static_cast<uint32_t>(
            oldest - *cursor > UINT32_MAX ? UINT32_MAX : oldest - *cursor);
        *cursor = write + 1;
        return result;
    }

    const uint64_t seq = *cursor;
    const uint64_t index = (seq - 1) % proto::kTouchQueueCapacity;
    const proto::SharedTouchEvent *slot = &header->touch_events[index];

    for (int attempt = 0; attempt < 16; ++attempt) {
        const LONG before = slot->lock;
        if (before & 1) {
            YieldProcessor();
            continue;
        }
        MemoryBarrier();
        proto::SharedTouchEvent copy{};
        std::memcpy(&copy, slot, sizeof(copy));
        MemoryBarrier();
        const LONG after = slot->lock;
        if (before == after && (after & 1) == 0 && copy.sequence == seq) {
            // 发布 seq 之后又可能被覆盖；再确认 write_seq 足以覆盖 seq。
            if (CurrentWriteSeq(header) < seq) {
                break;
            }
            result.has_event = true;
            result.event = copy;
            ++(*cursor);
            result.has_more = *cursor <= CurrentWriteSeq(header);
            return result;
        }
        YieldProcessor();
    }

    // 槽位在读取期间被覆盖：按溢出处理，游标推到当前末尾。
    result.overflow = true;
    result.overflow_count = 1;
    *cursor = CurrentWriteSeq(header) + 1;
    return result;
}

} // namespace vscreen::transport
