add_library(vscreen SHARED
    src/vscreen.cpp
    src/client_runtime.cpp
    src/client_connection.cpp
    src/callback_worker.cpp
    src/sdk_log.cpp)

target_include_directories(vscreen
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${PROJECT_SOURCE_DIR}/transport/src")

target_link_libraries(vscreen
    PRIVATE
        vscreen_transport
        vscreen_shared_settings
        advapi32
        ole32
        user32)

target_compile_definitions(vscreen PRIVATE VSCREEN_EXPORTS)

set_target_properties(vscreen PROPERTIES
    PREFIX ""
    OUTPUT_NAME "vscreen"
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/vscreen.def"
    ARCHIVE_OUTPUT_NAME "vscreen")

if(MSVC)
    target_link_options(vscreen PRIVATE "/DEF:${CMAKE_CURRENT_SOURCE_DIR}/vscreen.def")
else()
    # GNU ld 直接接收 .def 文件作为链接输入；同时关闭自动导出，只保留 def
    # 与 __declspec(dllexport) 标记的三个函数。
    target_link_options(vscreen PRIVATE
        "-Wl,--exclude-all-symbols"
        "${CMAKE_CURRENT_SOURCE_DIR}/vscreen.def")
endif()

# The GCC import library is produced by the toolchain as libvscreen.dll.a.
# Generate an additional MSVC-style COFF import library with dlltool.  It is
# verified/exported as a deliverable; no MSVC compiler is required to build it.
find_program(VSCREEN_DLLTOOL_EXECUTABLE NAMES dlltool)
if(VSCREEN_DLLTOOL_EXECUTABLE)
    add_custom_command(TARGET vscreen POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/lib"
        COMMAND "${VSCREEN_DLLTOOL_EXECUTABLE}"
                --kill-at
                --def "${CMAKE_CURRENT_SOURCE_DIR}/vscreen.def"
                --output-lib "${CMAKE_BINARY_DIR}/lib/vscreen.lib"
        COMMENT "Generating v1 import library: lib/vscreen.lib")
else()
    message(WARNING "dlltool not found; MSVC-style vscreen.lib will not be generated")
endif()

add_library(vscreen_sdk INTERFACE)
target_link_libraries(vscreen_sdk INTERFACE vscreen)
