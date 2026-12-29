#include "vscreen.h"

#include "client_runtime.h"
#include "sdk_log.h"
#include "touch_channel.h"
#include "vscreen_protocol.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace {

using vscreen::sdk::ClientConnection;
using vscreen::sdk::ClientRuntime;
namespace proto = vscreen::proto;
namespace transport = vscreen::transport;

void FillScreenInfo(VScreenScreenInfo_t *info, const proto::SharedHeader *header)
{
    info->struct_size = static_cast<uint32_t>(sizeof(VScreenScreenInfo_t));
    info->abi_version = VSCREEN_ABI_VERSION;
    if (!header) {
        return;
    }
    info->width = header->width;
    info->height = header->height;
    info->pixel_format = header->pixel_format;
    info->bytes_per_pixel = header->bytes_per_pixel;
    info->generation = header->screen_generation;
    info->session_id = header->session_id;
}

void FillLatest(VScreenTouch_t *out, const proto::SharedTouchState &latest,
                const proto::SharedHeader *header, bool has_more,
                uint32_t overflow, uint32_t overflow_count)
{
    out->x = latest.x;
    out->y = latest.y;
    out->pressed = latest.pressed;
    out->has_event = 0;
    out->has_more = has_more ? 1u : 0u;
    out->event_type = latest.event_type;
    out->sequence = latest.sequence;
    out->timestamp_us = latest.timestamp_us;
    out->queue_overflow = overflow;
    out->queue_overflow_count = overflow_count;
    FillScreenInfo(&out->screen, header);
}

void FillEvent(VScreenTouch_t *out, const proto::SharedTouchEvent &event,
               const proto::SharedHeader *header, bool has_more)
{
    out->x = event.x;
    out->y = event.y;
    out->pressed = event.pressed;
    out->has_event = 1;
    out->has_more = has_more ? 1u : 0u;
    out->event_type = event.event_type;
    out->sequence = event.sequence;
    out->timestamp_us = event.timestamp_us;
    out->queue_overflow = 0;
    out->queue_overflow_count = 0;
    FillScreenInfo(&out->screen, header);
}

int32_t ValidateWriteRequest(const VScreenWriteRect_t *request,
                             const proto::SharedHeader *header)
{
    if (!request) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (request->abi_version != VSCREEN_ABI_VERSION) {
        return VSCREEN_E_ABI_MISMATCH;
    }
    if (request->struct_size < sizeof(VScreenWriteRect_t)) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (!request->pixels || request->width == 0 || request->height == 0) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (request->x < 0 || request->y < 0) {
        return VSCREEN_E_OUT_OF_BOUNDS;
    }
    if (request->pixel_format < VSCREEN_PIXEL_FORMAT_RGB565 ||
        request->pixel_format > VSCREEN_PIXEL_FORMAT_ARGB8888) {
        return VSCREEN_E_UNSUPPORTED_FORMAT;
    }
    if (request->flags & ~(VSCREEN_WRITE_FLAG_DEFER_PRESENT |
                           VSCREEN_WRITE_FLAG_FLUSH)) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if ((request->flags & VSCREEN_WRITE_FLAG_DEFER_PRESENT) &&
        (request->flags & VSCREEN_WRITE_FLAG_FLUSH)) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (!header) {
        return VSCREEN_E_NOT_CONNECTED;
    }
    if (request->pixel_format != header->pixel_format) {
        return VSCREEN_E_FORMAT_MISMATCH;
    }

    const uint64_t x = static_cast<uint64_t>(request->x);
    const uint64_t y = static_cast<uint64_t>(request->y);
    const uint64_t width = request->width;
    const uint64_t height = request->height;
    const uint64_t screen_width = header->width;
    const uint64_t screen_height = header->height;
    if (x + width > screen_width || y + height > screen_height ||
        x + width < x || y + height < y) {
        return VSCREEN_E_OUT_OF_BOUNDS;
    }

    const uint64_t bpp = header->bytes_per_pixel;
    if (bpp == 0 || width > std::numeric_limits<uint64_t>::max() / bpp) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    const uint64_t row_bytes = width * bpp;
    if (request->stride_bytes < row_bytes) {
        return VSCREEN_E_BUFFER_TOO_SMALL;
    }
    if (height > 1) {
        if (height - 1 > std::numeric_limits<uint64_t>::max() /
                             request->stride_bytes) {
            return VSCREEN_E_INVALID_ARGUMENT;
        }
        const uint64_t last = (height - 1) * request->stride_bytes;
        if (last > std::numeric_limits<uint64_t>::max() - row_bytes) {
            return VSCREEN_E_INVALID_ARGUMENT;
        }
        if (last + row_bytes > request->pixels_size_bytes) {
            return VSCREEN_E_BUFFER_TOO_SMALL;
        }
    } else if (row_bytes > request->pixels_size_bytes) {
        return VSCREEN_E_BUFFER_TOO_SMALL;
    }
    return VSCREEN_OK;
}

} // namespace

extern "C" {

VSCREEN_API int32_t VSCREEN_CALL VScreen_WriteRect(
    const VScreenWriteRect_t *request)
{
    if (!request) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (request->abi_version != VSCREEN_ABI_VERSION) {
        return VSCREEN_E_ABI_MISMATCH;
    }
    if (request->struct_size < sizeof(VScreenWriteRect_t)) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }

    int32_t status = VSCREEN_E_NOT_CONNECTED;
    std::wstring detail;
    auto connection = ClientRuntime::Instance().Acquire(&status, &detail);
    if (!connection) {
        return status;
    }
    auto *header = connection->header();
    status = ValidateWriteRequest(request, header);
    if (status != VSCREEN_OK) {
        return status;
    }

    int32_t write_status = VSCREEN_E_INTERNAL;
    connection->WriteRect(request->x, request->y, request->width,
                          request->height, request->pixels,
                          request->pixels_size_bytes, request->stride_bytes,
                          request->pixel_format, request->flags,
                          &write_status);
    return write_status;
}

VSCREEN_API int32_t VSCREEN_CALL VScreen_ReadTouch(uint32_t mode,
                                                   VScreenTouch_t *output)
{
    if (!output) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (output->abi_version != VSCREEN_ABI_VERSION) {
        return VSCREEN_E_ABI_MISMATCH;
    }
    if (output->struct_size < sizeof(VScreenTouch_t)) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }
    if (mode != VSCREEN_TOUCH_MODE_LATEST && mode != VSCREEN_TOUCH_MODE_EVENT) {
        return VSCREEN_E_INVALID_ARGUMENT;
    }

    std::memset(output, 0, sizeof(VScreenTouch_t));
    output->struct_size = static_cast<uint32_t>(sizeof(VScreenTouch_t));
    output->abi_version = VSCREEN_ABI_VERSION;
    FillScreenInfo(&output->screen, nullptr);

    int32_t status = VSCREEN_E_NOT_CONNECTED;
    std::wstring detail;
    auto connection = ClientRuntime::Instance().Acquire(&status, &detail);
    if (!connection) {
        return status;
    }
    auto *header = connection->header();
    if (!header) {
        return VSCREEN_E_NOT_CONNECTED;
    }
    FillScreenInfo(&output->screen, header);

    proto::SharedTouchState latest{};
    transport::ReadLatest(header, &latest);

    if (mode == VSCREEN_TOUCH_MODE_LATEST) {
        FillLatest(output, latest, header,
                   ClientRuntime::Instance().PollHasMore(header), 0, 0);
        return VSCREEN_OK;
    }

    vscreen::sdk::PollReadResult result =
        ClientRuntime::Instance().ReadPollEvent(header);
    if (result.overflow) {
        FillLatest(output, latest, header, result.has_more, 1,
                   result.overflow_count);
        return VSCREEN_E_QUEUE_OVERFLOW;
    }
    if (result.has_event) {
        FillEvent(output, result.event, header, result.has_more);
        return VSCREEN_OK;
    }
    FillLatest(output, latest, header, false, 0, 0);
    return VSCREEN_OK;
}

VSCREEN_API int32_t VSCREEN_CALL VScreen_SetTouchCallback(
    VScreenTouchCallback_t callback, void *user_data)
{
    return ClientRuntime::Instance().SetTouchCallback(callback, user_data);
}

} // extern "C"

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        // DllMain 只做最小工作；不建立 IPC、不启动线程、不等待。
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
