# gs_platform: OS integration below every other module (sockets, cryptography, files, input, USB).
# Public headers stay free of OS-specific headers; implementations live in src/windows/ and src/linux/.

set(gs_platform_public_headers
    include/gs/platform/Accessibility.h
    include/gs/platform/AtomicFile.h
    include/gs/platform/Autostart.h
    include/gs/platform/Console.h
    include/gs/platform/CrashHandler.h
    include/gs/platform/Credentials.h
    include/gs/platform/Crypto.h
    include/gs/platform/Cursor.h
    include/gs/platform/Diagnostics.h
    include/gs/platform/Foreground.h
    include/gs/platform/InputCapture.h
    include/gs/platform/KeyboardLayout.h
    include/gs/platform/PipeName.h
    include/gs/platform/Process.h
    include/gs/platform/RunningMarker.h
    include/gs/platform/SignalWaiter.h
    include/gs/platform/Speech.h
    include/gs/platform/StreamingPower.h
    include/gs/platform/TcpStream.h
    include/gs/platform/TextReader.h
    include/gs/platform/Thread.h
    include/gs/platform/Toast.h
    include/gs/platform/TrayNotice.h
    include/gs/platform/UdpSocket.h
    include/gs/platform/Usb.h
    include/gs/platform/WindowFrame.h
)

set(gs_platform_backend_files
    Accessibility.cpp
    AtomicFile.cpp
    Autostart.cpp
    Console.cpp
    CrashHandler.cpp
    Credentials.cpp
    Crypto.cpp
    Cursor.cpp
    Diagnostics.cpp
    Foreground.cpp
    InputCapture.cpp
    KeyboardLayout.cpp
    PipeName.cpp
    Process.cpp
    RunningMarker.cpp
    SignalWaiter.cpp
    Speech.cpp
    StreamingPower.cpp
    TcpStream.cpp
    TextReader.cpp
    Thread.cpp
    Toast.cpp
    TrayNotice.cpp
    UdpSocket.cpp
    Usb.cpp
    WindowFrame.cpp
)

if(WIN32)
    set(gs_platform_backend_dir "src/windows")
elseif(UNIX AND NOT APPLE)
    set(gs_platform_backend_dir "src/linux")
else()
    message(FATAL_ERROR "Unsupported platform for gs_platform")
endif()

set(gs_platform_sources)
foreach(f IN LISTS gs_platform_backend_files)
    list(APPEND gs_platform_sources "${gs_platform_backend_dir}/${f}")
endforeach()

add_library(gs_platform STATIC
    ${gs_platform_public_headers}
    ${gs_platform_sources}
)
add_library(gs::platform ALIAS gs_platform)

target_include_directories(gs_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(gs_platform PUBLIC gs::base PRIVATE SDL3::SDL3 libusb::libusb)

if(WIN32)
    target_compile_definitions(gs_platform PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(gs_platform PRIVATE
        ws2_32 bcrypt crypt32 advapi32 user32 shell32 dbghelp setupapi cfgmgr32 ole32
        sapi windowsapp runtimeobject dwmapi
    )
elseif(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(gs_platform PRIVATE
        Threads::Threads
        OpenSSL::Crypto
        ${CMAKE_DL_LIBS}
    )
endif()

gs_apply_compiler_policy(gs_platform)
