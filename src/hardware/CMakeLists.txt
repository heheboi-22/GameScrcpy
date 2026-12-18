add_library(gs_hardware STATIC
    include/gs/hardware/Backend.h
    include/gs/hardware/Devices.h
    include/gs/hardware/FakeBackend.h
    src/Devices.cpp
    src/FakeBackend.cpp
    src/Links.h
    src/Worker.cpp
    src/Worker.h
)
add_library(gs::hardware ALIAS gs_hardware)

target_include_directories(gs_hardware
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

if(WIN32)
    target_sources(gs_hardware PRIVATE
        src/windows/BleLink.cpp
        src/windows/HidLink.cpp
        src/windows/SerialLink.cpp
        src/windows/Win32.cpp
        src/windows/WindowsBackend.cpp
    )
    target_link_libraries(gs_hardware
        PUBLIC gs::base
        PRIVATE setupapi cfgmgr32 hid ole32 windowsapp
    )
elseif(UNIX AND NOT APPLE)
    target_sources(gs_hardware PRIVATE
        src/linux/LinuxBackend.cpp
    )
    target_link_libraries(gs_hardware PUBLIC gs::base)
endif()

gs_apply_compiler_policy(gs_hardware)
if(MSVC)
    target_compile_options(gs_hardware PRIVATE /bigobj)
endif()
