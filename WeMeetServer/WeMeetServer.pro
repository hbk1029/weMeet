TEMPLATE = app
CONFIG += console c++11
CONFIG -= app_bundle
CONFIG -= qt
VERSION = 0.1.0

isEmpty(WEMEET_GIT_COMMIT) {
    WEMEET_GIT_COMMIT = $$system(git -C $$PWD rev-parse --short=12 HEAD)
}
isEmpty(WEMEET_GIT_COMMIT): WEMEET_GIT_COMMIT = unknown
DEFINES += WEMEET_GIT_COMMIT=$$WEMEET_GIT_COMMIT

# Preserve the distinction between a fresh join and a TCP reconnect while
# keeping disconnect cleanup and an immediate rollback path.
DEFINES += FEATURE_TCP_REJOIN_TRACKING

# P0 media-quality fix: parse standard RR fields and jitter units correctly.
# Remove this define to restore the legacy receiver-layer decision path.
DEFINES += FEATURE_RTC_MEDIA_QUALITY_FIXES

# Allow a supervised restart to bind immediately while connections from the
# previous process are still in FIN-WAIT/TIME-WAIT. Remove this define to
# restore the frozen P0 listener behaviour.
DEFINES += FEATURE_TCP_REUSE_ADDR

# Clear stale per-fd framing state when Linux reuses a closed descriptor.
# Remove this define to restore the frozen P0 connection-state behaviour.
DEFINES += FEATURE_TCP_RECV_STATE_CLEANUP

# Select camera and screen simulcast layers independently. A camera loss spike
# must not force a sharp screen-share stream down to its low layer.
DEFINES += FEATURE_INDEPENDENT_SIMULCAST_LAYERS

contains(CONFIG, rtc_test_telemetry) {
    DEFINES += FEATURE_RTC_TEST_TELEMETRY
    SOURCES += Telemetry/rtc_event_writer.cpp
    HEADERS += Telemetry/rtc_event_writer.h
}

SOURCES += \
    Net/tcp_server.cpp \
    Net/udp_server.cpp \
    MySQL/mysql.cpp \
    Kernel/kernel.cpp \
    ThreadPool/thread_pool.cpp \
    main.cpp

HEADERS += \
    Net/def.h \
    Net/tcp_server.h \
    Net/udp_server.h \
    MySQL/mysql.h \
    Kernel/kernel.h \
    Task/task.h \
    ThreadPool/thread_pool.h \
    version_info.h

INCLUDEPATH += \
    /usr/local/include

LIBS += \
    -lpthread \
    -lmysqlclient \
    -L/usr/local/lib -lbcrypt \
    -lcrypt
