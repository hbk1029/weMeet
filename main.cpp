#include "login_dialog.h"
#include "kernel.h"
#include "tracelog.h"
#include "stats_collector.h"
#include "video/opengl_render.h"
#include <QApplication>
#include <QSurfaceFormat>
#include <QDebug>

// SDL 的 SDL_main.h 会 #define main SDL_main，必须取消
#undef main

int main(int argc, char *argv[])
{
    // 请求 OpenGL 3.3 Core Profile（与 shader #version 330 core 匹配）
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    QSurfaceFormat::setDefaultFormat(fmt);

    //启用高DPI自适应缩放
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    //启用高DPI位图
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    QApplication a(argc, argv);
    // 禁用"最后窗口关闭自动退出"：会议窗口、聊天窗口等会频繁开关，只有主动退出才应结束进程
    a.setQuitOnLastWindowClosed(false);

    qRegisterMetaType<YuvFrame>("YuvFrame");

    // 解析命令行参数
    for (int i = 1; i < argc; ++i) {
        if (qstrcmp(argv[i], "--stats-dump") == 0) {
            StatsCollector::enable(true);
            qDebug() << "[main] StatsCollector 已启用 (--stats-dump)";
        }
    }

    // 初始化线程安全诊断日志
    initTraceLog();

    Kernel::getSingleInstance();
    return a.exec();
}
