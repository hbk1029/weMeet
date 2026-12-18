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
    ../sync/av_sync.cpp \
    ../network/rtp/rtp_packeter.cpp \
    ../network/rtcp/rtcp_manager.cpp
HEADERS += \
    ../network/rtp/rtp_packeter.h \
    ../network/rtcp/rtcp_manager.h \
    ../sync/av_sync.h
