#include "login_dialog.h"
#include "kernel.h"
#include "tracelog.h"
#include "stats_collector.h"
#include "video/opengl_render.h"
#include "version_info.h"
#include "network/def.h"
#include <QApplication>
#include <QSurfaceFormat>
#include <QDebug>
#include <QTimer>
#include <cstdio>
#include <memory>
#ifdef FEATURE_TEST_AUTOMATION
#include "automation/automation_controller.h"
#endif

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

    const QString buildInfo = QStringLiteral("WeMeetClient %1 git=%2 built=%3 protocol=%4 count=%5")
            .arg(QString::fromLatin1(WeMeetVersion::AppVersion))
            .arg(QString::fromLatin1(WeMeetVersion::GitCommit))
            .arg(QString::fromLatin1(WeMeetVersion::BuildTime))
            .arg(WeMeetVersion::ProtocolVersion)
            .arg(_DEF_PROTOCOL_COUNT);
    if (a.arguments().contains(QStringLiteral("--version"))) {
        const QByteArray printable = buildInfo.toLocal8Bit();
        std::fprintf(stdout, "%s\n", printable.constData());
        std::fflush(stdout);
        return 0;
    }
    qInfo().noquote() << "[build]" << buildInfo;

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

#ifdef FEATURE_TEST_AUTOMATION
    Kernel* kernel = Kernel::getSingleInstance();
    std::unique_ptr<AutomationController> automation;
    if (a.arguments().contains(QStringLiteral("--test-automation"))) {
        kernel->setAutomationMode(true);
        automation.reset(new AutomationController(kernel, a.arguments(), &a));
        QString error;
        if (!automation->initialize(&error)) {
            qCritical().noquote() << "[automation]" << error;
            return 2;
        }
        QTimer::singleShot(0, automation.get(), &AutomationController::start);
    }
#else
    Kernel::getSingleInstance();
#endif
    return a.exec();
}
