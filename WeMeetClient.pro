QT       += core gui

greaterThan(QT_MAJOR_VERSION, 4): QT += widgets

CONFIG += c++14 console

# You can make your code fail to compile if it uses deprecated APIs.
# In order to do so, uncomment the following line.
#DEFINES += QT_DISABLE_DEPRECATED_BEFORE=0x060000    # disables all the APIs deprecated before Qt 6.0.0

QT += multimedia opengl

LIBS += -lWs2_32 \
    -lopengl32 \
    $$PWD/AudioApi/opus/libopus.a -lssp \
    $$PWD/AudioApi/speex/lib/libspeexdsp.dll.a

INCLUDEPATH += $$PWD/AudioApi \
    $$PWD/AudioApi/opus \
    $$PWD/AudioApi/vad \
    $$PWD/AudioApi/speex/include
INCLUDEPATH += $$PWD/VideoApi \
    $$PWD/opencv/include \
    $$PWD/ffmpeg-4.2.2/include \
    $$PWD/SDL2-2.0.10/include

LIBS += $$PWD/SDL2-2.0.10/lib/x86/SDL2.lib \
    $$PWD/opencv/lib/libopencv_core420.dll.a \
    $$PWD/opencv/lib/libopencv_imgproc420.dll.a \
    $$PWD/opencv/lib/libopencv_imgcodecs420.dll.a \
    $$PWD/opencv/lib/libopencv_highgui420.dll.a \
    $$PWD/opencv/lib/libopencv_videoio420.dll.a \
    $$PWD/opencv/lib/libopencv_objdetect420.dll.a \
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
    AudioApi/audio_capture.cpp \
    AudioApi/audio_playback.cpp \
    AudioApi/opus_enc.cpp \
    AudioApi/opus_dec.cpp \
    AudioApi/audio_dsp.cpp \
    VideoApi/camera_capture.cpp \
    VideoApi/video_dec.cpp \
    VideoApi/opengl_render.cpp \
    VideoApi/video_enc.cpp \
    VideoApi/screen_capture.cpp \
    VideoApi/media_recorder.cpp \
    Mediator/net_mediator.cpp \
    Mediator/tcp_client_mediator.cpp \
    Net/tcp_client.cpp \
    Net/udp_client.cpp \
    Net/rtp_packeter.cpp \
    Net/rtcp_manager.cpp \
    Net/rtp_retrans.cpp \
    Mediator/udp_client_mediator.cpp \
    add_friend_dialog.cpp \
    friend_request_dialog.cpp \
    friend_request_list_dialog.cpp \
    face_detect.cpp \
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
    AudioApi/vad/webrtc_vad.c \
    AudioApi/vad/vad_core.c \
    AudioApi/vad/vad_filterbank.c \
    AudioApi/vad/vad_gmm.c \
    AudioApi/vad/vad_sp.c \
    AudioApi/vad/spl_stubs.c

HEADERS += \
    tracelog.h \
    Mediator/net_mediator.h \
    Mediator/tcp_client_mediator.h \
    Net/net.h \
    Net/tcp_client.h \
    Net/udp_client.h \
    Net/rtp_packeter.h \
    Net/rtcp_manager.h \
    Net/rtp_retrans.h \
    Mediator/udp_client_mediator.h \
    Net/def.h \
    add_friend_dialog.h \
    friend_request_dialog.h \
    friend_request_list_dialog.h \
    face_detect.h \
    friend_item.h \
    friend_list.h \
    kernel.h \
    login_dialog.h \
    meeting_dialog.h \
    recording_files_dialog.h \
    chat_dialog.h \
    chat_bubble_delegate.h \
    AudioApi/audio_capture.h \
    AudioApi/audio_playback.h \
    AudioApi/opus_enc.h \
    AudioApi/opus_dec.h \
    AudioApi/audio_dsp.h \
    VideoApi/camera_capture.h \
    VideoApi/video_dec.h \
    VideoApi/opengl_render.h \
    VideoApi/video_enc.h \
    VideoApi/screen_capture.h \
    VideoApi/media_recorder.h \
    stats_collector.h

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

# 复制 haarcascade XML 到输出目录
CONFIG(release, debug|release) {
    COPIES += haarcascade_files
    haarcascade_files.files = $$PWD/haarcascade_frontalface_default.xml $$PWD/haarcascade_eye_tree_eyeglasses.xml
    haarcascade_files.path = $$OUT_PWD/release
}

# Default rules for deployment.
qnx: target.path = /tmp/$${TARGET}/bin
else: unix:!android: target.path = /opt/$${TARGET}/bin
!isEmpty(target.path): INSTALLS += target

RESOURCES += \
    res.qrc
