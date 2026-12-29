#ifndef VSCREEN_HOST_CONFIG_H
#define VSCREEN_HOST_CONFIG_H

#include "touch_mapper.h"

#include <cstdint>
#include <string>

namespace vscreen::host {

struct ScreenConfig {
    uint32_t width = 800;
    uint32_t height = 480;
    uint32_t pixel_format = 3; /* VSCREEN_PIXEL_FORMAT_XRGB8888 */
    uint32_t target_fps = 60;
    touch::ScaleMode scale = touch::ScaleMode::Fit;
    bool linear_filter = false;
    bool show_status_bar = true;
    bool allow_warp = false;
};

std::wstring ExecutableDirectory();
std::wstring DataDirectory();

bool ValidateConfig(const ScreenConfig &config, std::wstring *error);

/* 读取 %LOCALAPPDATA%\VirtualTouchScreen\config.json；不存在时返回 false 并保留默认值。 */
bool LoadConfig(ScreenConfig *config, std::wstring *warning);
bool SaveConfig(const ScreenConfig &config, std::wstring *error);

std::string PixelFormatName(uint32_t format);
std::string ScaleModeName(touch::ScaleMode mode);
bool ParsePixelFormat(const std::string &name, uint32_t *format);
bool ParseScaleMode(const std::string &name, touch::ScaleMode *mode);

} // namespace vscreen::host

#endif
