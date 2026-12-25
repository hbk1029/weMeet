#include "ui/login_dialog.h"
#include "control/kernel.h"
#include "common/trace_log.h"
#include "media/video/video_frame.h"
#include "common/protocol.h"
#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QColor>
#include <QDebug>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFont>
#include <QFontDatabase>
#include <QFontInfo>
#include <QIcon>
#include <QLibraryInfo>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QProxyStyle>
#include <QPushButton>
#include <QStyleOption>
#include <QSurfaceFormat>
#include <QTextEdit>
#include <QTranslator>
#include <QWidget>
#include <cstdio>

namespace {

void applyMacLineEditSpacing(QLineEdit* le)
{
    if (!le) return;
    const bool passwordDots = (le->echoMode() == QLineEdit::Password && !le->text().isEmpty());
    const qreal targetSpacing = passwordDots ? 2.6 : 0.4;
    QFont f = le->font();
    if (f.letterSpacingType() != QFont::AbsoluteSpacing ||
        !qFuzzyCompare(f.letterSpacing() + 1.0, targetSpacing + 1.0)) {
        f.setLetterSpacing(QFont::AbsoluteSpacing, targetSpacing);
        le->setFont(f);
    }
}

// 修复 Qt 5.15 QMacStyle 在 macOS 26 (Tahoe) 下的两处原生绘制兼容问题：
// 1. 屏蔽 QMacStyle 沿用旧版 Big Sur 偏移量绘制的错位蓝色焦点环（PE_FrameFocusRect）；
// 2. 用抗锯齿细线箭头替代 QMenu 子菜单默认的生硬实心黑三角/粗箭头。
class MacStyleFix : public QProxyStyle
{
public:
    using QProxyStyle::QProxyStyle;

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
                       QPainter* painter, const QWidget* widget = nullptr) const override
    {
        if (element == PE_FrameFocusRect) {
            return;
        }
        if (element == PE_IndicatorArrowRight && qobject_cast<const QMenu*>(widget)) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing, true);
            const bool selected = (option->state & State_Selected) && (option->state & State_Enabled);
            const bool enabled = (option->state & State_Enabled);
            QColor color = !enabled ? QColor("#C0C6D0")
                                    : (selected ? QColor("#1677FF") : QColor("#8C95A6"));
            QPen pen(color, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
            painter->setPen(pen);
            painter->setBrush(Qt::NoBrush);

            const QPointF c = QRectF(option->rect).center();
            QPainterPath arrow;
            arrow.moveTo(c.x() - 2.0, c.y() - 4.0);
            arrow.lineTo(c.x() + 2.5, c.y());
            arrow.lineTo(c.x() - 2.0, c.y() + 4.0);
            painter->drawPath(arrow);
            painter->restore();
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

// 统一做 macOS 原生控件细节校正：
// 1. WA_LayoutUsesWidgetRect：消除 QMacStyle 给自定义 QSS 控件加的隐式光学外边距，
//    使布局内的输入框与按钮左右像素级齐平；
// 2. WA_MacShowFocusRect(false)：消除 Qt 5.15 在 macOS 26 下错位的原生焦点蓝框；
// 3. QMenu 启用无边框透明底板，消除圆角 QSS 外圈露出的直角窗口重影；
// 4. 为 QLineEdit 配置舒适字距与柔和占位色。
class MacUiPolishFilter : public QObject
{
public:
    using QObject::QObject;
    void setKernel(Kernel* kernel) { m_kernel = kernel; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == qApp && event->type() == QEvent::ApplicationActivate && m_kernel) {
            m_kernel->activateMainWindow();
            return false;
        }
        if (event->type() == QEvent::Polish) {
            if (auto* w = qobject_cast<QWidget*>(watched)) {
                if (auto* menu = qobject_cast<QMenu*>(w)) {
                    if (!menu->isVisible() && !menu->property("_macMenuPolished").toBool()) {
                        menu->setProperty("_macMenuPolished", true);
                        menu->setWindowFlags(menu->windowFlags()
                                             | Qt::FramelessWindowHint
                                             | Qt::NoDropShadowWindowHint);
                        menu->setAttribute(Qt::WA_TranslucentBackground, true);
                    }
                    return QObject::eventFilter(watched, event);
                }

                auto* le = qobject_cast<QLineEdit*>(w);
                const bool isView = qobject_cast<QAbstractItemView*>(w) != nullptr;
                const bool isTextEdit = qobject_cast<QTextEdit*>(w) != nullptr;
                const bool isBtn = qobject_cast<QPushButton*>(w) != nullptr;
                const bool isCheck = qobject_cast<QCheckBox*>(w) != nullptr;
                const bool hasCustomStyle = !w->styleSheet().isEmpty();
                const bool insideMessageBox = qobject_cast<QMessageBox*>(w->window()) != nullptr;

                if (!insideMessageBox && hasCustomStyle && (le || isView || isTextEdit || isBtn || isCheck)) {
                    w->setAttribute(Qt::WA_LayoutUsesWidgetRect, true);
                }
                if (le || isView || isTextEdit || isBtn) {
                    w->setAttribute(Qt::WA_MacShowFocusRect, false);
                }
                if (le) {
                    applyMacLineEditSpacing(le);
                    if (!le->property("_macInputPolished").toBool()) {
                        le->setProperty("_macInputPolished", true);
                        QPalette pal = le->palette();
                        pal.setColor(QPalette::PlaceholderText, QColor("#98A2B3"));
                        le->setPalette(pal);

                        if (le->echoMode() == QLineEdit::Password) {
                            QObject::connect(le, &QLineEdit::textChanged, le, [le]() {
                                applyMacLineEditSpacing(le);
                            });
                        }
                    }
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    Kernel* m_kernel = nullptr;
};

}  // namespace

int main(int argc, char *argv[])
{
    // 请求 OpenGL 3.3 Core Profile（macOS 要求 Core Profile，与 shader #version 330 core 匹配）
    QSurfaceFormat fmt;
    fmt.setVersion(3, 3);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setSwapBehavior(QSurfaceFormat::DoubleBuffer);
    QSurfaceFormat::setDefaultFormat(fmt);

    // 启用 macOS Retina 高 DPI 自适应缩放与高分位图
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
    QApplication::setAttribute(Qt::AA_DontShowIconsInMenus, true);
    QApplication a(argc, argv);
    // 禁用"最后窗口关闭自动退出"：符合 macOS 应用习惯，会议/聊天窗口开关不会误退进程
    a.setQuitOnLastWindowClosed(false);

    // 设置应用窗口图标（Contents/Resources/wemeet.icns）
    const QString iconPath = QDir::cleanPath(
        QCoreApplication::applicationDirPath() + QStringLiteral("/../Resources/wemeet.icns"));
    if (QFile::exists(iconPath)) {
        a.setWindowIcon(QIcon(iconPath));
    }

    // 加载 Qt 内置中文翻译，使原生 QMessageBox 按钮显示「确定 / 取消 / 是 / 否」
    QTranslator qtTranslator;
    if (qtTranslator.load(QStringLiteral("qtbase_zh_CN"),
                          QLibraryInfo::location(QLibraryInfo::TranslationsPath))) {
        a.installTranslator(&qtTranslator);
    }

    // 挂载 macOS 26 兼容修正代理样式（默认构造内部自建独立 QMacStyle，避免与旧 app_style 析构冲突）
    a.setStyle(new MacStyleFix());

    // 采用 macOS 原生系统字体（.AppleSystemUIFont：西文/数字/密码点走 SF Pro，中文原生级联苹方）
    QFont appFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    appFont.setPixelSize(13);
    appFont.setStyleStrategy(QFont::PreferAntialias);
    a.setFont(appFont);

    MacUiPolishFilter macPolishFilter;
    a.installEventFilter(&macPolishFilter);

    // 全应用统一基础样式（消息弹窗、透明无重影圆角菜单、滚动条与提示气泡）
    a.setStyleSheet(QStringLiteral(
        "QAbstractItemView { outline: none; }"
        "QMessageBox { background: #FFFFFF; }"
        "QMessageBox QLabel { color: #1D1D1F; font-size: 13px; background: transparent; }"
        "QMessageBox QPushButton { min-width: 72px; min-height: 30px; padding: 0 16px; border-radius: 7px; font-size: 13px; background: #E5E6EB; color: #1D1D1F; border: none; }"
        "QMessageBox QPushButton:hover { background: #D8DAE0; }"
        "QMessageBox QPushButton:default { background: #1677FF; color: #FFFFFF; font-weight: bold; }"
        "QMessageBox QPushButton:default:hover { background: #3B8BFF; }"
        "QMessageBox QPushButton:default:pressed { background: #0958D9; }"
        "QMenu { background-color: #FFFFFF; border: 1px solid #D8DDE6; border-radius: 10px; padding: 5px; font-size: 13px; }"
        "QMenu::item { padding: 6px 26px 6px 12px; border-radius: 6px; color: #1D1D1F; background: transparent; }"
        "QMenu::item:selected { background-color: #F0F5FF; color: #1677FF; }"
        "QMenu::item:disabled { color: #8C95A6; background: transparent; }"
        "QMenu::separator { height: 1px; background: #ECEFF4; margin: 4px 8px; }"
        "QScrollBar:vertical { background: transparent; width: 6px; margin: 2px 0; }"
        "QScrollBar::handle:vertical { background: rgba(140, 148, 166, 0.35); border-radius: 3px; min-height: 24px; }"
        "QScrollBar::handle:vertical:hover { background: rgba(140, 148, 166, 0.6); }"
        "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }"
        "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }"
        "QScrollBar:horizontal { background: transparent; height: 6px; margin: 0 2px; }"
        "QScrollBar::handle:horizontal { background: rgba(140, 148, 166, 0.35); border-radius: 3px; min-width: 24px; }"
        "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }"
        "QToolTip { background: #1F2430; color: #F9FAFB; border: none; border-radius: 6px; padding: 5px 8px; font-size: 12px; }"
    ));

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

    initTraceLog();
    TRACE("UI font configured: req='%s' resolved='%s' px=%d",
          appFont.family().toUtf8().constData(),
          QFontInfo(appFont).family().toUtf8().constData(),
          appFont.pixelSize());

    Kernel kernel;
    if (!kernel.start()) {
        return 1;
    }
    macPolishFilter.setKernel(&kernel);
    QObject::connect(&a, &QCoreApplication::aboutToQuit, &kernel, &Kernel::stop);
    const int ret = a.exec();
    macPolishFilter.setKernel(nullptr);
    return ret;
}
