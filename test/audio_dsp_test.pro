QT += core
QT -= gui
CONFIG += console c++14 testcase release
CONFIG -= app_bundle

TARGET = audio_dsp_test

INCLUDEPATH += \
    ../audio \
    ../audio/speex/include

LIBS += $$PWD/../audio/speex/lib/libspeexdsp.dll.a

SOURCES += \
    audio_dsp_test.cpp \
    ../audio/audio_dsp.cpp

HEADERS += \
    ../audio/audio_dsp.h
