add_library(gs_exthost STATIC
    include/gs/exthost/Hosted.h
    include/gs/exthost/InProcess.h
    include/gs/exthost/Media.h
    include/gs/exthost/Module.h
    include/gs/exthost/Server.h
    src/Channel.cpp
    src/Channel.h
    src/Container.h
    src/HostProcess.h
    src/Hosted.cpp
    src/ImageSection.cpp
    src/ImageSection.h
    src/InProcess.cpp
    src/MediaRing.cpp
    src/MediaRing.h
    src/Module.cpp
    src/OsIpc.h
    src/Server.cpp
    src/StepWatch.h
    src/Store.cpp
    src/Store.h
    src/TapSection.cpp
    src/TapSection.h
    src/Wire.cpp
    src/Wire.h
)
add_library(gs::exthost ALIAS gs_exthost)

if(WIN32)
    target_sources(gs_exthost PRIVATE
        src/windows/Container.cpp
        src/windows/HostProcess.cpp
        src/windows/OsIpc.cpp
    )
elseif(UNIX AND NOT APPLE)
    target_sources(gs_exthost PRIVATE
        src/linux/Container.cpp
        src/linux/Container.h
        src/linux/HostProcess.cpp
        src/linux/OsIpc.cpp
    )
endif()

target_include_directories(gs_exthost
    PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${PROJECT_SOURCE_DIR}/sdk/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(gs_exthost PUBLIC gs::base PRIVATE gs::nlohmann_json gs::platform gs::ext)
if(WIN32)
    target_link_libraries(gs_exthost PRIVATE userenv advapi32)
elseif(UNIX AND NOT APPLE)
    target_link_libraries(gs_exthost PRIVATE ${CMAKE_DL_LIBS})
endif()
gs_apply_compiler_policy(gs_exthost)

if(WIN32)
    add_executable(gs_exthost_program src/windows/Entry.cpp)
elseif(UNIX AND NOT APPLE)
    add_executable(gs_exthost_program src/linux/Entry.cpp)
endif()
set_target_properties(gs_exthost_program PROPERTIES OUTPUT_NAME gs-exthost)
target_link_libraries(gs_exthost_program PRIVATE gs::exthost)
gs_apply_compiler_policy(gs_exthost_program)

add_subdirectory("${PROJECT_SOURCE_DIR}/examples/extensions/pc-clock" "${PROJECT_BINARY_DIR}/examples/pc-clock")
