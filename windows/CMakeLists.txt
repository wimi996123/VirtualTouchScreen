project(VirtualTouchScreen VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
include(cmake/VScreenCompiler.cmake)

add_library(vscreen_shared_settings INTERFACE)
target_compile_definitions(vscreen_shared_settings INTERFACE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_compile_options(vscreen_shared_settings INTERFACE
    $<$<COMPILE_LANGUAGE:C,CXX>:${VSCREEN_WARNING_FLAGS}>)
target_link_options(vscreen_shared_settings INTERFACE -static -static-libgcc -static-libstdc++)

add_subdirectory(transport)
add_subdirectory(sdk)
add_subdirectory(host)
