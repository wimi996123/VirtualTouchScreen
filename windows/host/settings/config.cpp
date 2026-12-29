#include "config.h"

#include "vscreen.h"

#include "json.hpp"

#include <windows.h>

#include <algorithm>
#include <fstream>
#include <vector>

namespace vscreen::host {
namespace {

using nlohmann::json;

std::string Narrow(const std::wstring &value)
{
    if (value.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1,
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 1) {
        return {};
    }
    std::string result(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, result.data(), length,
                        nullptr, nullptr);
    return result;
}

std::wstring Widen(const std::string &value)
{
    if (value.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1,
                                           nullptr, 0);
    if (length <= 1) {
        return {};
    }
    std::wstring result(static_cast<size_t>(length - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, result.data(), length);
    return result;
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

std::string ConfigPathUtf8()
{
    return Narrow(DataDirectory() + L"\\config.json");
}

} // namespace

std::wstring ExecutableDirectory()
{
    std::wstring path(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, path.data(),
                                            static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) {
        return L".";
    }
    path.resize(length);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : path.substr(0, slash);
}

std::wstring DataDirectory()
{
    wchar_t local_app_data[32768] = {};
    const DWORD override_length = GetEnvironmentVariableW(
        L"VSCREEN_DATA_DIR", local_app_data, static_cast<DWORD>(std::size(local_app_data)));
    if (override_length > 0 && override_length < std::size(local_app_data)) {
        const std::wstring dir(local_app_data, override_length);
        EnsureDirectory(dir);
        return dir;
    }
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA", local_app_data,
        static_cast<DWORD>(sizeof(local_app_data) / sizeof(local_app_data[0])));
    std::wstring base;
    if (length > 0 && length < sizeof(local_app_data) / sizeof(local_app_data[0])) {
        base.assign(local_app_data, length);
    } else {
        base = ExecutableDirectory() + L"\\data";
    }
    const std::wstring dir = base + L"\\VirtualTouchScreen";
    EnsureDirectory(dir);
    return dir;
}

bool ValidateConfig(const ScreenConfig &config, std::wstring *error)
{
    if (config.width < 16 || config.width > 4096 || config.height < 16 ||
        config.height > 4096) {
        if (error) {
            *error = L"逻辑尺寸必须在 16..4096 之间";
        }
        return false;
    }
    if (config.pixel_format < 1 || config.pixel_format > 4) {
        if (error) {
            *error = L"像素格式无效";
        }
        return false;
    }
    if (config.target_fps < 10 || config.target_fps > 120) {
        if (error) {
            *error = L"目标帧率必须在 10..120 之间";
        }
        return false;
    }
    const uint64_t bytes = static_cast<uint64_t>(config.width) * config.height *
                           (config.pixel_format == 1 ? 2u
                            : config.pixel_format == 2 ? 3u
                                                       : 4u);
    if (bytes > VSCREEN_MAX_FRAMEBUFFER_BYTES) {
        if (error) {
            *error = L"该分辨率的帧缓存超过 64 MiB 限制";
        }
        return false;
    }
    return true;
}

std::string PixelFormatName(uint32_t format)
{
    switch (format) {
    case VSCREEN_PIXEL_FORMAT_RGB565: return "rgb565";
    case VSCREEN_PIXEL_FORMAT_RGB888: return "rgb888";
    case VSCREEN_PIXEL_FORMAT_XRGB8888: return "xrgb8888";
    case VSCREEN_PIXEL_FORMAT_ARGB8888: return "argb8888";
    default: return "unknown";
    }
}

std::string ScaleModeName(touch::ScaleMode mode)
{
    switch (mode) {
    case touch::ScaleMode::Fit: return "fit";
    case touch::ScaleMode::OneToOne: return "1x";
    case touch::ScaleMode::TwoTimes: return "2x";
    case touch::ScaleMode::ThreeTimes: return "3x";
    default: return "fit";
    }
}

bool ParsePixelFormat(const std::string &name, uint32_t *format)
{
    if (!format) {
        return false;
    }
    if (name == "rgb565") {
        *format = VSCREEN_PIXEL_FORMAT_RGB565;
    } else if (name == "rgb888") {
        *format = VSCREEN_PIXEL_FORMAT_RGB888;
    } else if (name == "xrgb8888") {
        *format = VSCREEN_PIXEL_FORMAT_XRGB8888;
    } else if (name == "argb8888") {
        *format = VSCREEN_PIXEL_FORMAT_ARGB8888;
    } else {
        return false;
    }
    return true;
}

bool ParseScaleMode(const std::string &name, touch::ScaleMode *mode)
{
    if (!mode) {
        return false;
    }
    if (name == "fit") {
        *mode = touch::ScaleMode::Fit;
    } else if (name == "1x") {
        *mode = touch::ScaleMode::OneToOne;
    } else if (name == "2x") {
        *mode = touch::ScaleMode::TwoTimes;
    } else if (name == "3x") {
        *mode = touch::ScaleMode::ThreeTimes;
    } else {
        return false;
    }
    return true;
}

bool LoadConfig(ScreenConfig *config, std::wstring *warning)
{
    if (!config) {
        return false;
    }
    std::ifstream file(ConfigPathUtf8());
    if (!file.is_open()) {
        return false;
    }
    try {
        json root;
        file >> root;
        const json &screen = root.at("screen");
        ScreenConfig loaded = *config;
        loaded.width = screen.value("width", loaded.width);
        loaded.height = screen.value("height", loaded.height);
        loaded.target_fps = screen.value("fps", loaded.target_fps);
        loaded.show_status_bar = screen.value("show_status_bar", true);
        loaded.linear_filter = screen.value("linear", false);
        loaded.allow_warp = screen.value("allow_warp", false);
        const std::string format = screen.value("format", "xrgb8888");
        const std::string scale = screen.value("scale", "fit");
        if (!ParsePixelFormat(format, &loaded.pixel_format) ||
            !ParseScaleMode(scale, &loaded.scale) ||
            !ValidateConfig(loaded, warning)) {
            if (warning && warning->empty()) {
                *warning = L"配置文件字段无效，已使用默认值";
            }
            return false;
        }
        *config = loaded;
        return true;
    } catch (const std::exception &e) {
        if (warning) {
            *warning = L"读取配置失败: " + Widen(e.what());
        }
        return false;
    }
}

bool SaveConfig(const ScreenConfig &config, std::wstring *error)
{
    if (!ValidateConfig(config, error)) {
        return false;
    }
    json root;
    root["version"] = 1;
    root["screen"] = {
        {"width", config.width},
        {"height", config.height},
        {"format", PixelFormatName(config.pixel_format)},
        {"fps", config.target_fps},
        {"scale", ScaleModeName(config.scale)},
        {"linear", config.linear_filter},
        {"show_status_bar", config.show_status_bar},
        {"allow_warp", config.allow_warp},
    };
    const std::wstring path = DataDirectory() + L"\\config.json";
    const std::wstring temp = path + L".tmp";
    {
        std::ofstream file(Narrow(temp), std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            if (error) {
                *error = L"无法写入配置文件: " + path;
            }
            return false;
        }
        file << root.dump(2) << "\n";
        if (!file.good()) {
            if (error) {
                *error = L"写入配置文件失败: " + path;
            }
            return false;
        }
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        if (error) {
            *error = L"替换配置文件失败: " + std::to_wstring(GetLastError());
        }
        return false;
    }
    return true;
}

} // namespace vscreen::host
