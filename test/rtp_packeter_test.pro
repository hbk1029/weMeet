QT += core
QT -= gui
CONFIG += console c++14 testcase
CONFIG -= app_bundle
INCLUDEPATH += $$PWD/..
DEFINES += FEATURE_RTC_MEDIA_QUALITY_FIXES
DEFINES += FEATURE_RTC_REORDER_BUFFER
DEFINES += FEATURE_RTCP_TIMING_FIXES

TARGET = rtp_packeter_test
SOURCES += \
    rtp_packeter_test.cpp \
    ../network/rtp_packeter.cpp \
    ../network/rtcp_manager.cpp
HEADERS += \
    ../network/rtp_packeter.h \
    ../network/rtcp_manager.h \
    ../video/syncer.h
