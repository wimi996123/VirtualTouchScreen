# Shared warning policy. Keep this in one place so all modules compile alike.
if(MSVC)
    set(VSCREEN_WARNING_FLAGS
        /W4
        /permissive-
        /Zc:__cplusplus
        /utf-8)
else()
    set(VSCREEN_WARNING_FLAGS
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wformat=2
        -Wundef
        -Wno-unused-parameter)
endif()

function(vscreen_apply_runtime target)
    if(MINGW)
        target_link_options(${target} PRIVATE
            -static
            -static-libgcc
            -static-libstdc++)
    endif()
endfunction()
