add_library(gs_capture STATIC
    include/gs/capture/AudioCapture.h
    include/gs/capture/AudioPairing.h
    include/gs/capture/CaptureDevices.h
    include/gs/capture/CaptureFormat.h
    include/gs/capture/CaptureSource.h
    include/gs/capture/CropDetector.h
    include/gs/capture/Encoders.h
    include/gs/capture/FrameBuilder.h
    include/gs/capture/MediaFoundationSource.h
    src/CaptureFormat.cpp
    src/CropDetector.cpp
)
add_library(gs::capture ALIAS gs_capture)

if(WIN32)
    target_sources(gs_capture PRIVATE
        src/windows/AudioCapture.cpp
        src/windows/AudioPairing.cpp
        src/windows/CaptureDevices.cpp
        src/windows/Encoders.cpp
        src/windows/FrameBuilder.cpp
        src/windows/MediaFoundation.cpp
        src/windows/MediaFoundation.h
        src/windows/MediaFoundationSource.cpp
    )
    target_link_libraries(gs_capture
        PUBLIC gs::base gs::protocol gs::media
        PRIVATE gs::platform FFmpeg::swresample d3d11 mfplat mfreadwrite mf mfuuid ole32 cfgmgr32 avrt
    )
elseif(UNIX AND NOT APPLE)
    target_sources(gs_capture PRIVATE
        src/linux/AudioCapture.cpp
        src/linux/AudioPairing.cpp
        src/linux/CaptureDevices.cpp
        src/linux/Encoders.cpp
        src/linux/FrameBuilder.cpp
        src/linux/MediaFoundationSource.cpp
    )
    target_link_libraries(gs_capture
        PUBLIC gs::base gs::protocol gs::media
        PRIVATE gs::platform FFmpeg::avcodec FFmpeg::avutil FFmpeg::swresample FFmpeg::swscale
    )
endif()

target_include_directories(gs_capture PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
gs_apply_compiler_policy(gs_capture)
