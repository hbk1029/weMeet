QT += core
QT -= gui
CONFIG += console c++14 testcase release
CONFIG -= app_bundle

TARGET = audio_acoustic_loop_test

INCLUDEPATH += \
    ../audio \
    ../audio/speex/include \
    ../SDL2-2.0.10/include

LIBS += \
    $$PWD/../audio/speex/lib/libspeexdsp.dll.a \
    $$PWD/../SDL2-2.0.10/lib/x86/SDL2.lib \
    -lole32 \
    -luuid

SOURCES += \
    audio_acoustic_loop_test.cpp \
    ../audio/audio_dsp.cpp

HEADERS += \
    ../audio/audio_dsp.h
