cmake_minimum_required(VERSION 3.16)

if(NOT APPLE)
    message(FATAL_ERROR "WeMeetClient is macOS-only.")
endif()

if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "14.0" CACHE STRING "Minimum macOS deployment version")
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt5 REQUIRED COMPONENTS
    Core
    Gui
    Widgets
    Network
    Multimedia
    OpenGL
)

pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
    libavcodec
    libavformat
    libavutil
    libswscale
    libswresample
)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

set(WEMEET_CLIENT_SOURCES
    main.cpp
    ${CMAKE_SOURCE_DIR}/common/trace_log.cpp

    # 1. UI 界面层
    ui/login_dialog.cpp
    ui/login_dialog.h
    ui/login_dialog.ui
    ui/friend_list.cpp
    ui/friend_list.h
    ui/friend_list.ui
    ui/friend_item.cpp
    ui/friend_item.h
    ui/friend_item.ui
    ui/add_friend_dialog.cpp
    ui/add_friend_dialog.h
    ui/add_friend_dialog.ui
    ui/friend_request_list_dialog.cpp
    ui/friend_request_list_dialog.h
    ui/friend_request_list_dialog.ui
    ui/chat_dialog.cpp
    ui/chat_dialog.h
    ui/chat_dialog.ui
    ui/chat_bubble_delegate.cpp
    ui/chat_bubble_delegate.h
    ui/meeting_dialog.cpp
    ui/meeting_dialog.h
    ui/meeting_dialog.ui
    ui/meeting_member_list.cpp
    ui/meeting_member_list.h
    ui/meeting_video_view.cpp
    ui/meeting_video_view.h
    ui/recording_files_dialog.cpp
    ui/recording_files_dialog.h
    ui/recording_files_dialog.ui

    # 2. Control 控制层
    control/kernel.cpp
    control/kernel.h
    control/friend_manager.cpp
    control/friend_manager.h
    control/meeting_manager.cpp
    control/meeting_manager.h

    # 3. Media 媒体层
    media/media_session.cpp
    media/media_session.h
    media/audio/audio_capture.cpp
    media/audio/audio_capture.h
    media/audio/audio_playback.cpp
    media/audio/audio_playback.h
    media/audio/audio_encoder.cpp
    media/audio/audio_encoder.h
    media/audio/audio_decoder.cpp
    media/audio/audio_decoder.h
    media/audio/audio_jitter_buffer.cpp
    media/audio/audio_jitter_buffer.h
    media/audio/audio_dsp.cpp
    media/audio/audio_dsp.h

    media/video/camera_capture.cpp
    media/video/camera_capture.h
    media/video/screen_capture.cpp
    media/video/screen_capture.h
    media/video/video_encoder.cpp
    media/video/video_encoder.h
    media/video/video_decoder.cpp
    media/video/video_decoder.h
    media/video/simulcast_encoder.cpp
    media/video/simulcast_encoder.h
    media/video/renderer.cpp
    media/video/renderer.h
    media/video/shaders/shaders.qrc
    media/video/video_frame.h

    media/sync/syncer.cpp
    media/sync/syncer.h

    media/recording/media_recorder.cpp
    media/recording/media_recorder.h

    # 4. Network 网络层
    network/tcp_client.cpp
    network/tcp_client.h
    network/udp_client.cpp
    network/udp_client.h
    network/rtp/rtp_session.cpp
    network/rtp/rtp_session.h
    network/rtp/rtp_packeter.cpp
    network/rtp/rtp_packeter.h
    network/rtp/rtp_pacer.cpp
    network/rtp/rtp_pacer.h
    network/rtp/rtp_nack.cpp
    network/rtp/rtp_nack.h
    network/rtcp/rtcp_manager.cpp
    network/rtcp/rtcp_manager.h
)

set(WEMEET_APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/wemeet.icns")
set_source_files_properties(${WEMEET_APP_ICON} PROPERTIES
    MACOSX_PACKAGE_LOCATION "Resources"
)

add_executable(WeMeetClient MACOSX_BUNDLE ${WEMEET_CLIENT_SOURCES} ${WEMEET_APP_ICON})

target_include_directories(WeMeetClient PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

find_library(OPENGL_FRAMEWORK OpenGL REQUIRED)

target_link_libraries(WeMeetClient PRIVATE
    Qt5::Core
    Qt5::Gui
    Qt5::Widgets
    Qt5::Network
    Qt5::Multimedia
    Qt5::OpenGL
    PkgConfig::FFMPEG
    PkgConfig::SDL2
    PkgConfig::OPUS
    PkgConfig::SPEEXDSP
    ${OPENGL_FRAMEWORK}
)

target_compile_definitions(WeMeetClient PRIVATE GL_SILENCE_DEPRECATION)

set_target_properties(WeMeetClient PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
    MACOSX_BUNDLE_BUNDLE_NAME "WeMeet"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.wemeet.client"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
)

set(WEMEET_CODESIGN_IDENTITY "" CACHE STRING
    "macOS code signing identity (empty = auto-detect first valid local codesigning identity)")

# 构建完成后将 server.conf 置于标准的 Contents/Resources/ 下（避免污染 Contents/MacOS/ 导致 codesign 失败），
# 并使用本机稳定代码签名证书对 WeMeetClient.app 签名，防止每次重编译 cdhash 变化触发 macOS TCC 重复授权弹窗
add_custom_command(TARGET WeMeetClient POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E echo "Checking runtime server.conf in Contents/Resources..."
    COMMAND /bin/sh -c "rm -f \"$<TARGET_FILE_DIR:WeMeetClient>/server.conf\" && mkdir -p \"$<TARGET_BUNDLE_CONTENT_DIR:WeMeetClient>/Resources\" && (test -f \"$<TARGET_BUNDLE_CONTENT_DIR:WeMeetClient>/Resources/server.conf\" || cp \"${CMAKE_CURRENT_SOURCE_DIR}/server.conf.example\" \"$<TARGET_BUNDLE_CONTENT_DIR:WeMeetClient>/Resources/server.conf\")"
    COMMAND /bin/sh -c "ID=\"${WEMEET_CODESIGN_IDENTITY}\"; if [ -z \"$ID\" ]; then ID=$(security find-identity -v -p codesigning 2>/dev/null | sed -n 's/.*\"\\(.*\\)\".*/\\1/p' | head -n 1); fi; if [ -n \"$ID\" ]; then echo \"Signing WeMeetClient.app with identity: $ID\"; codesign --force --sign \"$ID\" \"$<TARGET_BUNDLE_DIR:WeMeetClient>\"; else echo \"Note: no local codesigning identity available in this shell; WeMeetClient.app remains ad-hoc signed.\"; fi"
    VERBATIM
)
