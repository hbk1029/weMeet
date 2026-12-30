cmake_minimum_required(VERSION 3.16)
project(WeMeet VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 自动提取当前 Git Commit 短哈希写入版本信息
find_package(Git QUIET)
set(WEMEET_GIT_COMMIT "unknown")
if(GIT_FOUND)
    execute_process(
        COMMAND ${GIT_EXECUTABLE} rev-parse --short=12 HEAD
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
        OUTPUT_VARIABLE _git_commit
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_git_commit)
        set(WEMEET_GIT_COMMIT "${_git_commit}")
    endif()
endif()
add_compile_definitions(WEMEET_GIT_COMMIT=${WEMEET_GIT_COMMIT})

# macOS 构建客户端，Linux 构建服务端
if(APPLE)
    option(WEMEET_BUILD_CLIENT "Build WeMeet macOS Qt5 client" ON)
    option(WEMEET_BUILD_SERVER "Build WeMeet Linux server" OFF)
elseif(UNIX)
    option(WEMEET_BUILD_CLIENT "Build WeMeet macOS Qt5 client" OFF)
    option(WEMEET_BUILD_SERVER "Build WeMeet Linux server" ON)
else()
    message(FATAL_ERROR "WeMeet supports macOS (client) and Linux (server) only.")
endif()

if(WEMEET_BUILD_CLIENT)
    # 指向 Homebrew 中 keg-only 的老版本依赖（qt@5、ffmpeg@4），client 与 tests 共用
    list(PREPEND CMAKE_PREFIX_PATH "/opt/homebrew/opt/qt@5" "/opt/homebrew")
    set(_brew_pkgconfig_path "/opt/homebrew/opt/ffmpeg@4/lib/pkgconfig:/opt/homebrew/lib/pkgconfig")
    if(DEFINED ENV{PKG_CONFIG_PATH} AND NOT "$ENV{PKG_CONFIG_PATH}" STREQUAL "")
        set(ENV{PKG_CONFIG_PATH} "${_brew_pkgconfig_path}:$ENV{PKG_CONFIG_PATH}")
    else()
        set(ENV{PKG_CONFIG_PATH} "${_brew_pkgconfig_path}")
    endif()

    find_package(Qt5 REQUIRED COMPONENTS Core)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(OPUS REQUIRED IMPORTED_TARGET opus)
    pkg_check_modules(SPEEXDSP REQUIRED IMPORTED_TARGET speexdsp)

    add_subdirectory(client)
endif()

option(WEMEET_BUILD_TESTS "Build WeMeet unit tests" ON)

if(WEMEET_BUILD_SERVER OR WEMEET_BUILD_TESTS)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium)
endif()

if(WEMEET_BUILD_SERVER)
    add_subdirectory(server)
endif()

if(WEMEET_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
