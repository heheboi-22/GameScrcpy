# gs_render: the shared GPU graphics device and the video item of Qt Quick (PLAN 4.5).

set(QT_NO_PRIVATE_MODULE_WARNING ON)
find_package(Qt6 6.12 REQUIRED COMPONENTS GuiPrivate)

qt_add_library(gs_render STATIC)
qt_add_qml_module(gs_render
    URI GameScrcpy.Render
    VERSION 1.0
    SOURCES
        include/gs/render/FrameSlot.h
        include/gs/render/FrameTaps.h
        include/gs/render/GraphicsDevice.h
        include/gs/render/VideoFilter.h
        include/gs/render/VideoItem.h
        src/FrameSlot.cpp
        src/FrameTaps.cpp
        src/PresentClock.h
        src/VideoGeometry.h
        src/VideoItem.cpp
        src/VideoRenderNode.h
)

if(WIN32)
    target_sources(gs_render PRIVATE
        src/windows/FilterChain.cpp
        src/windows/FilterChain.h
        src/windows/GraphicsDevice.cpp
        src/windows/PresentClock.cpp
        src/windows/VideoRenderNode.cpp
    )
elseif(UNIX AND NOT APPLE)
    target_sources(gs_render PRIVATE
        src/linux/GraphicsDevice.cpp
        src/linux/PresentClock.cpp
        src/linux/VideoRenderNode.cpp
    )
endif()

gs_quiet_qmlcachegen_warnings(gs_render)
add_library(gs::render ALIAS gs_render)

target_include_directories(gs_render
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include/gs/render"
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(gs_render
    PUBLIC gs::media Qt6::Quick
    PRIVATE gs::ext Qt6::GuiPrivate
)
if(WIN32)
    target_link_libraries(gs_render PRIVATE d3d11 dxgi d3dcompiler)
    target_include_directories(gs_render PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src/windows")
elseif(UNIX AND NOT APPLE)
    target_link_libraries(gs_render PRIVATE FFmpeg::swscale FFmpeg::avutil)
endif()
gs_apply_compiler_policy(gs_render)

if(WIN32)
    find_program(GS_FXC fxc REQUIRED DOC "HLSL compiler of the Windows SDK")
    set(gs_render_shader_dir "${CMAKE_CURRENT_BINARY_DIR}/shaders")
    file(MAKE_DIRECTORY "${gs_render_shader_dir}")
    function(gs_render_shader name entry profile variable)
        set(output "${gs_render_shader_dir}/${name}.h")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND "${GS_FXC}" /nologo /O3 /WX /T ${profile} /E ${entry} ${ARGN} /Vn ${variable} /Fh "${output}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/shaders/video.hlsl"
            DEPENDS shaders/video.hlsl
            COMMENT "Compiling ${name}"
            VERBATIM
        )
        target_sources(gs_render PRIVATE "${output}")
    endfunction()
    gs_render_shader(video_vs vsMain vs_5_0 kVideoVertexShader)
    gs_render_shader(video_vs_full vsFullScreen vs_5_0 kVideoVertexShaderFullScreen)
    gs_render_shader(video_ps_nv12 psMain ps_5_0 kVideoPixelShaderNv12 /DNV12=1)
    gs_render_shader(video_ps_planar psMain ps_5_0 kVideoPixelShaderPlanar /DPLANAR=1)
    gs_render_shader(video_ps_copy psCopy ps_5_0 kVideoPixelShaderCopy /DCOPY=1)
    target_include_directories(gs_render PRIVATE "${gs_render_shader_dir}")
endif()
