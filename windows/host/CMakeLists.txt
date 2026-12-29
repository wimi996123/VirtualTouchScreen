add_executable(vscreen_cli
    src/cli_main.cpp
    src/host_app.cpp
    src/ipc_server.cpp
    src/screenshot.cpp
    src/host_log.cpp
    settings/config.cpp
    settings/settings_panel.cpp
    display/d3d11_renderer.cpp
    display/display_controller.cpp
    display/screen_window.cpp
    touch/touch_mapper.cpp
    touch/mouse_touch.cpp)
set_target_properties(vscreen_cli PROPERTIES OUTPUT_NAME "VirtualTouchScreenCLI")

target_include_directories(vscreen_cli PRIVATE
    "." src settings display touch
    "${PROJECT_SOURCE_DIR}/sdk/include"
    "${PROJECT_SOURCE_DIR}/transport/src"
    "${PROJECT_SOURCE_DIR}/third_party/nlohmann")
target_link_libraries(vscreen_cli PRIVATE
    vscreen_transport vscreen_shared_settings
    d3d11 dxgi d3dcompiler dwmapi shcore comctl32 comdlg32 shell32 ole32 oleaut32
    uuid user32 gdi32 advapi32 psapi winmm)
target_compile_definitions(vscreen_cli PRIVATE VSCREEN_HOST_VERSION="${PROJECT_VERSION}")

add_custom_command(TARGET vscreen_cli POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:vscreen_cli>/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${PROJECT_SOURCE_DIR}/shaders/vscreen.hlsl" "$<TARGET_FILE_DIR:vscreen_cli>/shaders/vscreen.hlsl")
set_property(TARGET vscreen_cli APPEND PROPERTY LINK_DEPENDS "${PROJECT_SOURCE_DIR}/shaders/vscreen.hlsl")
