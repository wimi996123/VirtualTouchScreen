#include "host_app.h"

#include <commctrl.h>
#include <io.h>
#include <objbase.h>
#include <shellapi.h>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

void ConsoleWriteLine(const std::wstring &text)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) {
        return;
    }
    const std::wstring line = text + L"\r\n";
    DWORD written = 0;
    if (WriteConsoleW(out, line.c_str(), static_cast<DWORD>(line.size()),
                      &written, nullptr)) {
        return;
    }
    const int utf8_length = WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1,
                                                nullptr, 0, nullptr, nullptr);
    if (utf8_length <= 1) {
        return;
    }
    std::vector<char> utf8(static_cast<size_t>(utf8_length));
    WideCharToMultiByte(CP_UTF8, 0, line.c_str(), -1, utf8.data(), utf8_length,
                        nullptr, nullptr);
    WriteFile(out, utf8.data(), static_cast<DWORD>(utf8_length - 1), &written,
              nullptr);
}

std::wstring Usage()
{
    return L"VirtualTouchScreenCLI.exe - 虚拟显示屏/单点触摸主机（CLI 前端）\r\n"
           L"\r\n"
           L"启动参数：\r\n"
           L"  --width=N --height=N       初始逻辑分辨率\r\n"
           L"  --format=FORMAT            rgb565|rgb888|xrgb8888|argb8888\r\n"
           L"  --fps=N                    10..120\r\n"
           L"  --scale=fit|1x|2x|3x\r\n"
           L"  --linear                   线性过滤；默认最近邻\r\n"
           L"  --no-status-bar            隐藏屏幕状态栏\r\n"
           L"  --allow-warp               无硬件 D3D11 时允许 WARP\r\n"
           L"  --create / --auto-screen   启动时立即创建屏幕\r\n"
           L"  --stats-json=PATH          每秒写状态 JSON\r\n"
           L"  --help                     显示本帮助\r\n"
           L"\r\n"
           L"交互命令：create [宽x高] [格式] / close / status / config /\r\n"
           L"  screenshot [路径] / fullscreen on|off / scale fit|1x|2x|3x /\r\n"
           L"  fps N / filter nearest|linear / statusbar on|off / client / quit\r\n"
           L"\r\n"
           L"示例：\r\n"
           L"  VirtualTouchScreenCLI.exe --width=800 --height=480 --format=rgb565 --create\r\n"
           L"  echo create 1024x600 xrgb8888 | VirtualTouchScreenCLI.exe\r\n";
}

struct CliOptions {
    vscreen::host::HostStartupOptions startup;
    bool help = false;
    std::wstring error;
};

bool ParseUnsigned(const std::wstring &text, uint32_t *value)
{
    if (!value || text.empty()) {
        return false;
    }
    wchar_t *end = nullptr;
    const unsigned long parsed = std::wcstoul(text.c_str(), &end, 10);
    if (!end || *end != L'\0') {
        return false;
    }
    *value = static_cast<uint32_t>(parsed);
    return true;
}

std::wstring LowerAscii(std::wstring text)
{
    for (wchar_t &ch : text) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return text;
}

CliOptions ParseArguments()
{
    CliOptions result;
    result.startup.use_webview = false;
    result.startup.hide_control = true;
    result.startup.auto_config = vscreen::host::ScreenConfig{};
    std::wstring ignored;
    vscreen::host::LoadConfig(&result.startup.auto_config, &ignored);
    bool config_overridden = false;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) {
        result.error = L"CommandLineToArgvW failed";
        return result;
    }
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--help" || arg == L"-h") {
            result.help = true;
        } else if (arg == L"--create" || arg == L"--auto-screen") {
            result.startup.auto_screen = true;
        } else if (arg == L"--linear") {
            result.startup.auto_config.linear_filter = true;
            config_overridden = true;
        } else if (arg == L"--no-status-bar") {
            result.startup.auto_config.show_status_bar = false;
            config_overridden = true;
        } else if (arg == L"--allow-warp") {
            result.startup.auto_config.allow_warp = true;
            config_overridden = true;
        } else if (arg.rfind(L"--width=", 0) == 0) {
            if (!ParseUnsigned(arg.substr(8), &result.startup.auto_config.width)) {
                result.error = L"--width 需要整数";
                break;
            }
            config_overridden = true;
        } else if (arg.rfind(L"--height=", 0) == 0) {
            if (!ParseUnsigned(arg.substr(9), &result.startup.auto_config.height)) {
                result.error = L"--height 需要整数";
                break;
            }
            config_overridden = true;
        } else if (arg.rfind(L"--fps=", 0) == 0) {
            if (!ParseUnsigned(arg.substr(6), &result.startup.auto_config.target_fps)) {
                result.error = L"--fps 需要整数";
                break;
            }
            config_overridden = true;
        } else if (arg.rfind(L"--format=", 0) == 0) {
            const std::wstring name = LowerAscii(arg.substr(9));
            std::string utf8(name.begin(), name.end());
            if (!vscreen::host::ParsePixelFormat(utf8,
                                                 &result.startup.auto_config.pixel_format)) {
                result.error = L"--format 只支持 rgb565/rgb888/xrgb8888/argb8888";
                break;
            }
            config_overridden = true;
        } else if (arg.rfind(L"--scale=", 0) == 0) {
            const std::wstring name = LowerAscii(arg.substr(8));
            std::string utf8(name.begin(), name.end());
            if (!vscreen::host::ParseScaleMode(utf8,
                                               &result.startup.auto_config.scale)) {
                result.error = L"--scale 只支持 fit/1x/2x/3x";
                break;
            }
            config_overridden = true;
        } else if (arg.rfind(L"--stats-json=", 0) == 0) {
            result.startup.stats_json_path = arg.substr(13);
        } else {
            result.error = L"未知参数: " + arg;
            break;
        }
    }
    LocalFree(argv);
    result.startup.override_config = config_overridden;
    if (result.error.empty()) {
        std::wstring validation;
        if (!vscreen::host::ValidateConfig(result.startup.auto_config, &validation)) {
            result.error = validation;
        }
    }
    return result;
}

std::string TrimAscii(const std::string &value)
{
    const size_t begin = value.find_first_not_of(" \t\r");
    if (begin == std::string::npos) {
        return {};
    }
    const size_t end = value.find_last_not_of(" \t\r");
    return value.substr(begin, end - begin + 1);
}

} // namespace

int main()
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
    SetConsoleTitleW(L"VirtualTouchScreen CLI");

    CliOptions options = ParseArguments();
    if (!options.error.empty()) {
        ConsoleWriteLine(options.error);
        ConsoleWriteLine(Usage());
        return 2;
    }
    if (options.help) {
        ConsoleWriteLine(Usage());
        return 0;
    }

    const HRESULT com =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com) && com != RPC_E_CHANGED_MODE) {
        ConsoleWriteLine(L"COM 初始化失败");
        return 1;
    }
    INITCOMMONCONTROLSEX controls{};
    controls.dwSize = sizeof(controls);
    controls.dwICC = ICC_BAR_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&controls);

    std::atomic<vscreen::host::HostApp *> app_ptr{nullptr};
    std::promise<bool> ready;
    std::wstring init_error;
    std::thread ui_thread([&] {
        vscreen::host::HostApp app;
        app.SetCliOutput(ConsoleWriteLine);
        app_ptr.store(&app, std::memory_order_release);
        std::wstring error;
        const bool ok = app.Initialize(GetModuleHandleW(nullptr), options.startup,
                                       &error);
        init_error = error;
        ready.set_value(ok);
        if (ok) {
            app.Run();
        }
        app_ptr.store(nullptr, std::memory_order_release);
    });

    const bool initialized = ready.get_future().get();
    if (!initialized) {
        ui_thread.join();
        ConsoleWriteLine(L"启动失败: " + init_error);
        if (SUCCEEDED(com)) {
            CoUninitialize();
        }
        return 1;
    }

    vscreen::host::HostApp *app = app_ptr.load(std::memory_order_acquire);
    ConsoleWriteLine(L"VirtualTouchScreen CLI 已启动。输入 help 查看命令；quit 退出。");
    if (app) {
        app->SubmitCliCommand("status");
    }

    const bool interactive = _isatty(_fileno(stdin)) != 0;
    std::string line;
    while (true) {
        if (interactive) {
            std::cout << "vts> " << std::flush;
        }
        if (!std::getline(std::cin, line)) {
            break;
        }
        line = TrimAscii(line);
        if (line.empty()) {
            continue;
        }
        app = app_ptr.load(std::memory_order_acquire);
        if (!app) {
            break;
        }
        app->SubmitCliCommand(line);
        if (line == "quit" || line == "exit") {
            break;
        }
    }

    app = app_ptr.load(std::memory_order_acquire);
    if (app) {
        app->RequestShutdownAsync();
    }
    ui_thread.join();
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return 0;
}
