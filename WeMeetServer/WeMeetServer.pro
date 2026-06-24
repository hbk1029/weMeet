TEMPLATE = app
CONFIG += console c++11
CONFIG -= app_bundle
CONFIG -= qt

SOURCES += \
    Net/tcp_server.cpp \
    Net/udp_server.cpp \
    MySQL/mysql.cpp \
    Kernel/kernel.cpp \
    Task/task.cpp \
    ThreadPool/thread_pool.cpp \
    main.cpp

HEADERS += \
    Net/def.h \
    Net/tcp_server.h \
    Net/udp_server.h \
    MySQL/mysql.h \
    Kernel/kernel.h \
    Task/task.h \
    ThreadPool/thread_pool.h

INCLUDEPATH += \
    /usr/local/include

LIBS += \
    -lpthread \
    -lmysqlclient \
    -L/usr/local/lib -lbcrypt \
    -lcrypt
