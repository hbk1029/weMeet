#!/bin/bash
# WeMeetClient 32位构建脚本
# 用法: ./build.sh

set -e

# 强制 32 位工具链优先
export PATH="/d/SDKs/Qt/5.15.2/mingw81_32/bin:/d/SDKs/Qt/Tools/mingw810_32/bin:$PATH"

PROJECT_DIR="D:/Projects/dev-projects/cpp/qt/demo/WeMeetClient"
cd "$PROJECT_DIR"

echo "=== 清理 ==="
mingw32-make -f Makefile.Release clean 2>/dev/null || true

echo "=== qmake (win32-g++) ==="
qmake WeMeetClient.pro -spec win32-g++ "CONFIG+=release"

echo "=== 编译 ==="
mingw32-make -f Makefile.Release -j4

echo "=== 复制 32位运行时 DLL ==="
MINGW_BIN="/d/SDKs/Qt/Tools/mingw810_32/bin"
QT_BIN="/d/SDKs/Qt/5.15.2/mingw81_32/bin"
QT_PLUGINS="/d/SDKs/Qt/5.15.2/mingw81_32/plugins"
RELEASE_DIR="$PROJECT_DIR/release"

# MinGW 运行时
cp "$MINGW_BIN/libgcc_s_dw2-1.dll" "$RELEASE_DIR/"
cp "$MINGW_BIN/libstdc++-6.dll" "$RELEASE_DIR/"
cp "$MINGW_BIN/libwinpthread-1.dll" "$RELEASE_DIR/"
cp "$MINGW_BIN/libssp-0.dll" "$RELEASE_DIR/"

# Qt DLL
cp "$QT_BIN/Qt5Core.dll" "$RELEASE_DIR/"
cp "$QT_BIN/Qt5Gui.dll" "$RELEASE_DIR/"
cp "$QT_BIN/Qt5Widgets.dll" "$RELEASE_DIR/"
cp "$QT_BIN/Qt5Network.dll" "$RELEASE_DIR/"
cp "$QT_BIN/Qt5Multimedia.dll" "$RELEASE_DIR/"
cp "$QT_BIN/Qt5MultimediaWidgets.dll" "$RELEASE_DIR/"
cp "$QT_BIN/Qt5OpenGL.dll" "$RELEASE_DIR/"

# Qt 插件
mkdir -p "$RELEASE_DIR/platforms"
cp "$QT_PLUGINS/platforms/"*.dll "$RELEASE_DIR/platforms/"
mkdir -p "$RELEASE_DIR/audio"
cp "$QT_PLUGINS/audio/"*.dll "$RELEASE_DIR/audio/" 2>/dev/null || true
mkdir -p "$RELEASE_DIR/mediaservice"
cp "$QT_PLUGINS/mediaservice/"*.dll "$RELEASE_DIR/mediaservice/" 2>/dev/null || true
mkdir -p "$RELEASE_DIR/imageformats"
cp "$QT_PLUGINS/imageformats/"*.dll "$RELEASE_DIR/imageformats/" 2>/dev/null || true

echo "=== 构建完成 ==="
file "$RELEASE_DIR/WeMeetClient.exe"
file "$RELEASE_DIR/Qt5Core.dll"
