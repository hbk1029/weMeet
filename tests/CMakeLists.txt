function(add_wemeet_test name)
    cmake_parse_arguments(ARG "" "" "SOURCES;INCLUDES;LIBS" ${ARGN})
    add_executable(${name} ${ARG_SOURCES})
    target_include_directories(${name} PRIVATE ${CMAKE_SOURCE_DIR} ${ARG_INCLUDES})
    if(ARG_LIBS)
        target_link_libraries(${name} PRIVATE ${ARG_LIBS})
    endif()
    target_compile_options(${name} PRIVATE -Wall -Wextra)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# ---- 跨平台纯 C++ 服务端核心逻辑单测（macOS 与 Linux 双端通用，零外部依赖） ----

add_wemeet_test(test_quality_control
    SOURCES
        test_quality_control.cpp
        ${CMAKE_SOURCE_DIR}/server/net/quality_control.cpp
    INCLUDES ${CMAKE_SOURCE_DIR}/server
)

add_wemeet_test(test_online_users
    SOURCES
        test_online_users.cpp
        ${CMAKE_SOURCE_DIR}/server/control/online_users.cpp
    INCLUDES ${CMAKE_SOURCE_DIR}/server
)

add_wemeet_test(test_password_hasher
    SOURCES
        test_password_hasher.cpp
        ${CMAKE_SOURCE_DIR}/server/control/password_hasher.cpp
    INCLUDES ${CMAKE_SOURCE_DIR}/server
    LIBS PkgConfig::SODIUM
)

# ---- macOS 客户端核心算法单测 ----

if(WEMEET_BUILD_CLIENT)
    add_wemeet_test(test_audio_jitter_buffer
        SOURCES
            test_audio_jitter_buffer.cpp
            ${CMAKE_SOURCE_DIR}/client/media/audio/audio_jitter_buffer.cpp
            ${CMAKE_SOURCE_DIR}/client/media/audio/audio_decoder.cpp
            ${CMAKE_SOURCE_DIR}/common/trace_log.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/client
        LIBS Qt5::Core PkgConfig::OPUS
    )

    add_wemeet_test(test_audio_dsp
        SOURCES
            test_audio_dsp.cpp
            ${CMAKE_SOURCE_DIR}/client/media/audio/audio_dsp.cpp
            ${CMAKE_SOURCE_DIR}/common/trace_log.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/client
        LIBS Qt5::Core PkgConfig::SPEEXDSP
    )

    add_wemeet_test(test_rtp_packeter
        SOURCES
            test_rtp_packeter.cpp
            ${CMAKE_SOURCE_DIR}/client/network/rtp/rtp_packeter.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/client
        LIBS Qt5::Core
    )

    add_wemeet_test(test_rtcp_manager
        SOURCES
            test_rtcp_manager.cpp
            ${CMAKE_SOURCE_DIR}/client/network/rtcp/rtcp_manager.cpp
            ${CMAKE_SOURCE_DIR}/client/network/rtcp/rtcp_manager.h
            ${CMAKE_SOURCE_DIR}/common/trace_log.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/client
        LIBS Qt5::Core
    )
    set_target_properties(test_rtcp_manager PROPERTIES AUTOMOC ON)

    add_wemeet_test(test_rtp_nack
        SOURCES
            test_rtp_nack.cpp
            ${CMAKE_SOURCE_DIR}/client/network/rtp/rtp_nack.cpp
            ${CMAKE_SOURCE_DIR}/client/network/rtp/rtp_nack.h
        INCLUDES ${CMAKE_SOURCE_DIR}/client
        LIBS Qt5::Core
    )
    set_target_properties(test_rtp_nack PROPERTIES AUTOMOC ON)

    add_wemeet_test(test_syncer
        SOURCES
            test_syncer.cpp
            ${CMAKE_SOURCE_DIR}/client/media/sync/syncer.cpp
        INCLUDES ${CMAKE_SOURCE_DIR}/client
        LIBS Qt5::Core
    )
endif()
