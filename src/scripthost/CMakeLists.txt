add_library(gs_scripthost_wire STATIC
    src/Pipe.h
    src/Wire.cpp
    src/Wire.h
)
if(WIN32)
    target_sources(gs_scripthost_wire PRIVATE src/windows/Pipe.cpp)
elseif(UNIX AND NOT APPLE)
    target_sources(gs_scripthost_wire PRIVATE src/linux/Pipe.cpp)
endif()
target_include_directories(gs_scripthost_wire PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(gs_scripthost_wire PUBLIC gs::script gs::base)
gs_apply_compiler_policy(gs_scripthost_wire)

add_library(gs_scripthost STATIC
    include/gs/scripthost/RemoteLogicHost.h
    src/RemoteLogicHost.cpp
    src/Sandbox.h
)
if(WIN32)
    target_sources(gs_scripthost PRIVATE src/windows/Sandbox.cpp)
elseif(UNIX AND NOT APPLE)
    target_sources(gs_scripthost PRIVATE src/linux/Sandbox.cpp)
endif()
add_library(gs::scripthost ALIAS gs_scripthost)

target_include_directories(gs_scripthost PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(gs_scripthost PUBLIC gs::script gs::base PRIVATE gs_scripthost_wire gs::ext gs::platform)
if(WIN32)
    target_link_libraries(gs_scripthost PRIVATE userenv advapi32)
endif()
gs_apply_compiler_policy(gs_scripthost)

add_executable(gs_scripthost_program
    src/SelfTestProbe.h
    src/Server.cpp
    src/Server.h
)
if(WIN32)
    target_sources(gs_scripthost_program PRIVATE
        src/windows/Entry.cpp
        src/windows/SelfTestProbe.cpp
    )
elseif(UNIX AND NOT APPLE)
    target_sources(gs_scripthost_program PRIVATE
        src/linux/Entry.cpp
        src/linux/SelfTestProbe.cpp
    )
endif()
set_target_properties(gs_scripthost_program PROPERTIES OUTPUT_NAME gs-scripthost)
target_include_directories(gs_scripthost_program PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(gs_scripthost_program PRIVATE gs_scripthost_wire gs::script gs::platform)
if(WIN32)
    target_link_libraries(gs_scripthost_program PRIVATE ws2_32)
endif()
gs_apply_compiler_policy(gs_scripthost_program)
