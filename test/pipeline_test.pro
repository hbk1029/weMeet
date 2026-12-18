QT += core network
QT -= gui
CONFIG += console c++14 testcase
CONFIG -= app_bundle
TARGET = pipeline_test
INCLUDEPATH += $$PWD/.. $$PWD/../audio $$PWD/../audio/opus $$PWD/../audio/speex/include $$PWD/../SDL2-2.0.10/include
DEFINES += FEATURE_RTC_CAPTURE_PIPELINE_V2 FEATURE_RTC_REORDER_BUFFER FEATURE_RTCP_TIMING_FIXES FEATURE_RTC_AV_PRESENTATION_DELAY FEATURE_RTC_PER_STREAM_SYNC FEATURE_TEST_AUTOMATION
SOURCES += pipeline_test.cpp \
    ../network/tcp_client.cpp \
    ../network/udp_client.cpp \
    ../network/rtp/rtp_client.cpp \
    ../network/rtp/rtp_pacer.cpp \
    ../network/rtp/rtp_packeter.cpp \
    ../network/rtp/rtp_retrans.cpp \
    ../network/rtcp/rtcp_manager.cpp \
    ../sync/av_sync.cpp \
    ../audio/audio_playback.cpp \
    ../audio/audio_decoder.cpp \
    ../audio/audio_dsp.cpp
HEADERS += ../network/tcp_client.h ../network/udp_client.h ../network/rtp/rtp_client.h ../network/rtp/rtp_retrans.h \
    ../network/rtcp/rtcp_manager.h ../audio/audio_playback.h ../audio/audio_decoder.h ../audio/audio_dsp.h
LIBS += $$PWD/../audio/opus/libopus.a -lssp $$PWD/../audio/speex/lib/libspeexdsp.dll.a $$PWD/../SDL2-2.0.10/lib/x86/SDL2.lib
