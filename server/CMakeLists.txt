cmake_minimum_required(VERSION 3.16)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(MYSQL REQUIRED IMPORTED_TARGET mysqlclient)

add_executable(WeMeetServer
    main.cpp
    control/kernel.cpp
    control/kernel.h
    control/online_users.cpp
    control/online_users.h
    control/password_hasher.cpp
    control/password_hasher.h
    control/user_service.cpp
    control/user_service.h
    control/meeting_service.cpp
    control/meeting_service.h
    net/tcp_server.cpp
    net/tcp_server.h
    net/udp_server.cpp
    net/udp_server.h
    net/quality_control.cpp
    net/quality_control.h
    mysql/mysql.cpp
    mysql/mysql.h
    thread_pool/thread_pool.cpp
    thread_pool/thread_pool.h
)

target_include_directories(WeMeetServer PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(WeMeetServer PRIVATE
    PkgConfig::SODIUM
    PkgConfig::MYSQL
    Threads::Threads
)

# 构建完成后若输出目录尚无 server.conf，自动复制一份示例配置
add_custom_command(TARGET WeMeetServer POST_BUILD
    COMMAND /bin/sh -c "test -f \"$<TARGET_FILE_DIR:WeMeetServer>/server.conf\" || cp \"${CMAKE_CURRENT_SOURCE_DIR}/server.conf.example\" \"$<TARGET_FILE_DIR:WeMeetServer>/server.conf\""
    VERBATIM
)
