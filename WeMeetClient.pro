QT       += core gui

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

CONFIG += c++14 console
VERSION = 0.1.0

isEmpty(WEMEET_GIT_COMMIT) {
    WEMEET_GIT_COMMIT = $$system(git -C $$PWD rev-parse --short=12 HEAD)
}
isEmpty(WEMEET_GIT_COMMIT): WEMEET_GIT_COMMIT = unknown
DEFINES += WEMEET_GIT_COMMIT=$$WEMEET_GIT_COMMIT

# ---- Last-N 视频解码策略 Feature Flag ----
DEFINES += FEATURE_LAST_N
# ---- UDP 首包探测，建立客户端防火墙/NAT 回程状态 ----
DEFINES += FEATURE_UDP_PROBE
# ---- P0 媒体质量修复：RTCP 码率调节按真实媒体层执行，可一键回退 ----
DEFINES += FEATURE_RTC_MEDIA_QUALITY_FIXES
# Capture pipeline v2 keeps only the newest queued frame, moves camera I/O off
# the GUI thread, and preserves the physical screen aspect ratio. Remove this
# define to return to the frozen P0 capture path.
DEFINES += FEATURE_RTC_CAPTURE_PIPELINE_V2
# Keep fragmented H.264 access units until every FU-A sequence arrives, and
# use a single monotonic clock domain for RTCP DLSR/RTT. Each flag can be
# removed independently to restore the frozen P0 behaviour.
DEFINES += FEATURE_RTC_REORDER_BUFFER
DEFINES += FEATURE_RTCP_TIMING_FIXES
# Keep two remote video frames in the renderer so the 100 ms audio playout
# prebuffer does not make video lead speech. Remove this define to restore the
# immediate-presentation path.
DEFINES += FEATURE_RTC_AV_PRESENTATION_DELAY
win32:LIBS += -lgdi32 -luser32

# Test-only process controller. Normal Debug/Release builds do not contain it.
contains(CONFIG, test_automation) {
    DEFINES += FEATURE_TEST_AUTOMATION
    DEFINES += FEATURE_RTC_TEST_TELEMETRY
    DEFINES += FEATURE_RTC_QOS_TELEMETRY
    # Test-only reference/decoded frame sampling and objective quality gates.
    DEFINES += FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    SOURCES += \
        automation/automation_controller.cpp \
        telemetry/rtc_event_writer.cpp \
        telemetry/rtc_qos_collector.cpp \
        telemetry/rtc_test_context.cpp
    HEADERS += \
        automation/automation_controller.h \
        telemetry/rtc_event_writer.h \
        telemetry/rtc_qos_collector.h \
        telemetry/rtc_test_context.h
}

# You can make your code fail to compile if it uses deprecated APIs.
# In order to do so, uncomment the following line.
#DEFINES += QT_DISABLE_DEPRECATED_BEFORE=0x060000    # disables all the APIs deprecated before Qt 6.0.0

QT += multimedia opengl network

LIBS += -lopengl32 \
    $$PWD/audio/opus/libopus.a -lssp \
    $$PWD/audio/speex/lib/libspeexdsp.dll.a

INCLUDEPATH += $$PWD/audio \
    $$PWD/audio/opus \
    $$PWD/audio/speex/include
INCLUDEPATH += $$PWD/video \
    $$PWD/opencv/include \
    $$PWD/ffmpeg-4.2.2/include \
    $$PWD/SDL2-2.0.10/include

LIBS += $$PWD/SDL2-2.0.10/lib/x86/SDL2.lib \
    $$PWD/opencv/lib/libopencv_core420.dll.a \
    $$PWD/opencv/lib/libopencv_imgproc420.dll.a \
    $$PWD/opencv/lib/libopencv_imgcodecs420.dll.a \
    $$PWD/opencv/lib/libopencv_highgui420.dll.a \
    $$PWD/opencv/lib/libopencv_videoio420.dll.a \
    $$PWD/opencv/lib/libopencv_flann420.dll.a \
    $$PWD/opencv/lib/libopencv_features2d420.dll.a \
    $$PWD/opencv/lib/libopencv_calib3d420.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libavcodec.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libavdevice.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libavfilter.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libavformat.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libavutil.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libpostproc.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libswresample.dll.a \
    $$PWD/ffmpeg-4.2.2/lib/libswscale.dll.a

SOURCES += \
    tracelog.cpp \
    audio/audio_capture.cpp \
    audio/audio_playback.cpp \
    audio/audio_encoder.cpp \
    audio/audio_decoder.cpp \
    audio/audio_dsp.cpp \
    video/camera_capture.cpp \
    video/video_decoder.cpp \
    video/opengl_render.cpp \
    video/video_encoder.cpp \
    video/screen_capture.cpp \
    video/simulcast_encoder.cpp \
    recording/media_recorder.cpp \
    network/tcp_client.cpp \
    network/udp_client.cpp \
    sync/av_sync.cpp \
    network/rtp/rtp_client.cpp \
    network/rtp/rtp_pacer.cpp \
    network/rtp/rtp_packeter.cpp \
    network/rtcp/rtcp_manager.cpp \
    network/rtp/rtp_retrans.cpp \
    add_friend_dialog.cpp \
    friend_request_list_dialog.cpp \
    friend_item.cpp \
    friend_list.cpp \
    kernel.cpp \
    main.cpp \
    login_dialog.cpp \
    meeting_dialog.cpp \
    recording_files_dialog.cpp \
    stats_collector.cpp \
    chat_dialog.cpp \
    chat_bubble_delegate.cpp

HEADERS += \
    tracelog.h \
    network/tcp_client.h \
    network/udp_client.h \
    network/rtp/rtp_client.h \
    network/rtp/rtp_pacer.h \
    sync/av_sync.h \
    video/video_frame.h \
    network/rtp/rtp_packeter.h \
    network/rtcp/rtcp_manager.h \
    network/rtp/rtp_retrans.h \
    network/def.h \
    add_friend_dialog.h \
    friend_request_list_dialog.h \
    friend_item.h \
    friend_list.h \
    kernel.h \
    login_dialog.h \
    meeting_dialog.h \
    recording_files_dialog.h \
    chat_dialog.h \
    chat_bubble_delegate.h \
    version_info.h \
    audio/audio_capture.h \
    audio/audio_playback.h \
    audio/audio_encoder.h \
    audio/audio_decoder.h \
    audio/audio_dsp.h \
    video/camera_capture.h \
    video/video_decoder.h \
    video/opengl_render.h \
    video/video_encoder.h \
    video/screen_capture.h \
    video/simulcast_encoder.h \
    recording/media_recorder.h \
    stats_collector.h

FORMS += \
    add_friend_dialog.ui \
    friend_request_list_dialog.ui \
    friend_item.ui \
    friend_list.ui \
    login_dialog.ui \
    meeting_dialog.ui \
    recording_files_dialog.ui \
    chat_dialog.ui

# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target

RESOURCES += \
    res.qrc

# Use the matched sender audio clock; disable to compare with legacy global playback clock.
DEFINES += FEATURE_RTC_PER_STREAM_SYNC
