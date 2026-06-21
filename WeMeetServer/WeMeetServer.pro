TEMPLATE = app
CONFIG += console c++11
CONFIG -= app_bundle
CONFIG -= qt

SOURCES += \
    Net/TCPServer.cpp \
    Net/udp_relay.cpp \
    MySQL/MySQL.cpp \
    Kernel/Kernel.cpp \
    Task/Task.cpp \
    ThreadPool/ThreadPool.cpp \
    main.cpp

HEADERS += \
    Net/def.h \
    Net/TCPServer.h \
    Net/udp_relay.h \
    MySQL/MySQL.h \
    Kernel/Kernel.h \
    Task/Task.h \
    ThreadPool/ThreadPool.h

INCLUDEPATH += \
    /usr/local/include

LIBS += \
    -lpthread \
    -lmysqlclient \
    -L/usr/local/lib -lbcrypt \
    -lcrypt
