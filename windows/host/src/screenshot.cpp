#include "screenshot.h"

#include "config.h"
#include "frame_channel.h"
#include "vscreen_protocol.h"

#include <windows.h>

#include <cstdint>
#include <cwchar>
#include <vector>

namespace vscreen::host {
namespace {

#pragma pack(push, 1)
struct BmpFileHeader {
    uint16_t type = 0x4D42; // "BM"
    uint32_t size = 0;
    uint16_t reserved1 = 0;
    uint16_t reserved2 = 0;
    uint32_t off_bits = 54;
};

struct BmpInfoHeader {
    uint32_t size = 40;
    int32_t width = 0;
    int32_t height = 0;
    uint16_t planes = 1;
    uint16_t bit_count = 32;
    uint32_t compression = 0; // BI_RGB
    uint32_t size_image = 0;
    int32_t x_pels_per_meter = 0;
    int32_t y_pels_per_meter = 0;
    uint32_t clr_used = 0;
    uint32_t clr_important = 0;
};
#pragma pack(pop)
static_assert(sizeof(BmpFileHeader) == 14, "BMP file header must be packed");
static_assert(sizeof(BmpInfoHeader) == 40, "BMP info header must be 40 bytes");

std::wstring ScreenshotDirectory()
{
    return DataDirectory() + L"\\screenshots";
}

bool EnsureDirectory(const std::wstring &path)
{
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES &&
        (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
        return true;
    }
    return CreateDirectoryW(path.c_str(), nullptr) != FALSE;
}

void DecodePixel(const uint8_t *source, proto::PixelFormat format,
                 uint8_t *b, uint8_t *g, uint8_t *r)
{
    switch (format) {
    case proto::PixelFormat::Rgb565: {
        const uint16_t value =
            static_cast<uint16_t>(source[0] | (source[1] << 8));
        const uint32_t r5 = (value >> 11) & 0x1Fu;
        const uint32_t g6 = (value >> 5) & 0x3Fu;
        const uint32_t b5 = value & 0x1Fu;
        *r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
        *g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
        *b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
        break;
    }
    case proto::PixelFormat::Rgb888:
        *r = source[0];
        *g = source[1];
        *b = source[2];
        break;
    case proto::PixelFormat::Xrgb8888:
    case proto::PixelFormat::Argb8888:
    default:
        *b = source[0];
        *g = source[1];
        *r = source[2];
        break;
    }
}

} // namespace

std::wstring MakeScreenshotPath()
{
    wchar_t override_path[32768] = {};
    const DWORD length = GetEnvironmentVariableW(
        L"VSCREEN_SCREENSHOT_PATH", override_path,
        static_cast<DWORD>(sizeof(override_path) / sizeof(override_path[0])));
    if (length > 0 && length < sizeof(override_path) / sizeof(override_path[0])) {
        return override_path;
    }

    const std::wstring dir = ScreenshotDirectory();
    EnsureDirectory(DataDirectory());
    EnsureDirectory(dir);
    SYSTEMTIME local{};
    GetLocalTime(&local);
    wchar_t name[128] = {};
    std::swprintf(name, sizeof(name) / sizeof(name[0]),
                  L"vscreen_%04u%02u%02u_%02u%02u%02u_%03u.bmp",
                  local.wYear, local.wMonth, local.wDay, local.wHour,
                  local.wMinute, local.wSecond, local.wMilliseconds);
    return dir + L"\\" + name;
}

bool SaveLogicalScreenshot(transport::FrameChannel &frame,
                           const std::wstring &path, std::wstring *error)
{
    std::vector<uint8_t> source;
    if (!frame.CopyFullFrame(source, error)) {
        return false;
    }
    const proto::SharedHeader *header = frame.header();
    if (!header) {
        if (error) {
            *error = L"frame header is not available";
        }
        return false;
    }
    const uint32_t width = header->width;
    const uint32_t height = header->height;
    const auto format = static_cast<proto::PixelFormat>(header->pixel_format);
    const uint32_t bpp = header->bytes_per_pixel;
    if (width == 0 || height == 0 || bpp == 0) {
        if (error) {
            *error = L"screen has invalid dimensions";
        }
        return false;
    }

    const uint64_t image_size = static_cast<uint64_t>(width) * height * 4u;
    const uint64_t file_size = 54u + image_size;
    if (file_size > 0xFFFFFFFFull) {
        if (error) {
            *error = L"screenshot is too large for BMP";
        }
        return false;
    }
    BmpFileHeader file_header{};
    file_header.size = static_cast<uint32_t>(file_size);
    BmpInfoHeader info_header{};
    info_header.width = static_cast<int32_t>(width);
    info_header.height = static_cast<int32_t>(height);
    info_header.size_image = static_cast<uint32_t>(image_size);

    const size_t row_bytes = static_cast<size_t>(width) * 4u;
    std::vector<uint8_t> pixels(row_bytes * height);
    const uint8_t *src = source.data();
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *src_row = src + static_cast<size_t>(y) * width * bpp;
        uint8_t *dst_row =
            pixels.data() + static_cast<size_t>(height - 1 - y) * row_bytes;
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t b = 0;
            uint8_t g = 0;
            uint8_t r = 0;
            DecodePixel(src_row + static_cast<size_t>(x) * bpp, format, &b, &g,
                        &r);
            dst_row[x * 4 + 0] = b;
            dst_row[x * 4 + 1] = g;
            dst_row[x * 4 + 2] = r;
            dst_row[x * 4 + 3] = 0;
        }
    }

    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) {
            *error = L"cannot create screenshot: " + path +
                     L" (error " + std::to_wstring(GetLastError()) + L")";
        }
        return false;
    }
    bool ok = true;
    DWORD written = 0;
    if (!WriteFile(file, &file_header, sizeof(file_header), &written, nullptr) ||
        written != sizeof(file_header)) {
        ok = false;
    }
    if (ok &&
        (!WriteFile(file, &info_header, sizeof(info_header), &written, nullptr) ||
         written != sizeof(info_header))) {
        ok = false;
    }
    if (ok &&
        (!WriteFile(file, pixels.data(), static_cast<DWORD>(pixels.size()),
                    &written, nullptr) ||
         written != pixels.size())) {
        ok = false;
    }
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(path.c_str());
        if (error) {
            *error = L"write screenshot failed: " + path;
        }
        return false;
    }
    return true;
}

} // namespace vscreen::host
