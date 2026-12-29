add_library(vscreen_transport STATIC
    src/ipc_names.cpp
    src/discovery.cpp
    src/frame_channel.cpp
    src/touch_channel.cpp)

target_include_directories(vscreen_transport
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")

target_link_libraries(vscreen_transport
    PUBLIC vscreen_shared_settings
    PRIVATE advapi32 ole32 rpcrt4)

target_compile_features(vscreen_transport PUBLIC cxx_std_17)

add_library(vscreen_transport_tests INTERFACE)
target_link_libraries(vscreen_transport_tests INTERFACE vscreen_transport)
