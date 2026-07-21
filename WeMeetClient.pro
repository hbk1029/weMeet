QT       += core gui

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

CONFIG += c++14 console

# ---- ASR 语音识别 Feature Flag ----
DEFINES += FEATURE_ASR
# ---- Last-N 视频解码策略 Feature Flag ----
DEFINES += FEATURE_LAST_N

# You can make your code fail to compile if it uses deprecated APIs.
# In order to do so, uncomment the following line.
#DEFINES += QT_DISABLE_DEPRECATED_BEFORE=0x060000    # disables all the APIs deprecated before Qt 6.0.0

QT += multimedia opengl

LIBS += -lWs2_32 \
    -lopengl32 \
    $$PWD/audio/opus/libopus.a -lssp \
    $$PWD/audio/speex/lib/libspeexdsp.dll.a

INCLUDEPATH += $$PWD/audio \
    $$PWD/audio/opus \
    $$PWD/audio/speex/include \
    $$PWD/asr \
    $$PWD/asr/whisper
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
    $$PWD/ffmpeg-4.2.2/lib/libswscale.dll.a \
    $$PWD/asr/whisper/libwhisper.dll.a \
    $$PWD/asr/whisper/libggml.dll.a \
    $$PWD/asr/whisper/libggml-base.dll.a \
    $$PWD/asr/whisper/libggml-cpu.dll.a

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
    video/media_recorder.cpp \
    Mediator/net_mediator.cpp \
    Mediator/tcp_client_mediator.cpp \
    network/tcp_client.cpp \
    network/udp_client.cpp \
    network/rtp_packeter.cpp \
    network/rtcp_manager.cpp \
    network/rtp_retrans.cpp \
    Mediator/udp_client_mediator.cpp \
    add_friend_dialog.cpp \
    friend_request_dialog.cpp \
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
    chat_bubble_delegate.cpp \
    asr/vad_processor.cpp \
    asr/whisper_engine.cpp \
    asr/asr_manager.cpp

HEADERS += \
    tracelog.h \
    Mediator/net_mediator.h \
    Mediator/tcp_client_mediator.h \
    network/net.h \
    network/tcp_client.h \
    network/udp_client.h \
    network/rtp_packeter.h \
    network/rtcp_manager.h \
    network/rtp_retrans.h \
    Mediator/udp_client_mediator.h \
    network/def.h \
    add_friend_dialog.h \
    friend_request_dialog.h \
    friend_request_list_dialog.h \
    friend_item.h \
    friend_list.h \
    kernel.h \
    login_dialog.h \
    meeting_dialog.h \
    recording_files_dialog.h \
    chat_dialog.h \
    chat_bubble_delegate.h \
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
    video/media_recorder.h \
    stats_collector.h \
    asr/ring_buffer.h \
    asr/vad_processor.h \
    asr/whisper_engine.h \
    asr/asr_manager.h

FORMS += \
    add_friend_dialog.ui \
    friend_request_dialog.ui \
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
