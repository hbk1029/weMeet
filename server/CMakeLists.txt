cmake_minimum_required(VERSION 3.16)

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(MYSQL REQUIRED IMPORTED_TARGET mysqlclient)

# 内嵌 libbcrypt（纯 C 编译，兼容 arm64 / x86_64，零外部安装步骤）
add_library(wemeet_bcrypt STATIC
    mysql/bcrypt/src/bcrypt.c
    mysql/bcrypt/src/crypt_blowfish.c
    mysql/bcrypt/src/crypt_gensalt.c
    mysql/bcrypt/src/wrapper.c
)
target_include_directories(wemeet_bcrypt
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/mysql/bcrypt/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/mysql/bcrypt/include/bcrypt
            ${CMAKE_CURRENT_SOURCE_DIR}/mysql/bcrypt/src
)
target_compile_options(wemeet_bcrypt PRIVATE -O3 -w)

add_executable(WeMeetServer
    main.cpp
    control/kernel.cpp
    control/kernel.h
    control/online_users.cpp
    control/online_users.h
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
    wemeet_bcrypt
    PkgConfig::MYSQL
    Threads::Threads
    crypt
)

# 构建完成后若输出目录尚无 server.conf，自动复制一份示例配置
add_custom_command(TARGET WeMeetServer POST_BUILD
    COMMAND /bin/sh -c "test -f \"$<TARGET_FILE_DIR:WeMeetServer>/server.conf\" || cp \"${CMAKE_CURRENT_SOURCE_DIR}/server.conf.example\" \"$<TARGET_FILE_DIR:WeMeetServer>/server.conf\""
    VERBATIM
)
