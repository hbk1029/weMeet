#include "chat_bubble_delegate.h"
#include <QPainter>
#include <QFontMetrics>
#include <QListView>

// ── 与 ChatDialog::addMessageRow 的数据角色保持一致 ──
enum {
    kRoleText   = Qt::UserRole,
    kRoleIsSelf = Qt::UserRole + 1,
    kRoleTime   = Qt::UserRole + 2,
    kRoleSender = Qt::UserRole + 3
};

// ── 布局常量 ──
static constexpr int kAvatarD   = 36;  // 头像直径
static constexpr int kAvatarGap = 10;  // 头像—气泡间距
static constexpr int kSideGap   = 12;  // 左右边缘留白
static constexpr int kPadH      = 12;  // 气泡水平内边距
static constexpr int kPadV      = 8;   // 气泡垂直内边距
static constexpr int kBubbleR   = 12;  // 圆角半径

// ── 气泡最大宽度 = 视口宽 × 65%，至少 100px ──
int ChatBubbleDelegate::bubbleMaxWidth(const QStyleOptionViewItem& opt) const
{
    if (opt.widget) {
        auto* lv = qobject_cast<const QListView*>(opt.widget);
        if (lv && lv->viewport()) return qMax(100, lv->viewport()->width() * 65 / 100);
    }
    return 300;
}

// ── 计算折行后总行高 ──
int ChatBubbleDelegate::calcRowHeight(const QString& text, int bubbleMaxW) const
{
    int textMaxW = bubbleMaxW - kPadH * 2;
    if (textMaxW < 50) textMaxW = 50;

    QFont f;
    f.setPointSize(11);
    QRect textRect = QFontMetrics(f).boundingRect(
        QRect(0, 0, textMaxW, 10000),       // ← 用 QRect 版，与 paint 一致
        Qt::AlignLeft | Qt::TextWrapAnywhere, text);

    int bubbleH = textRect.height() + kPadV * 2;
    return 28 + qMax(kAvatarD, bubbleH) + 16;  // 时间行 + max(头像,气泡) + 底部留白(16px)
}

// ── sizeHint ──
QSize ChatBubbleDelegate::sizeHint(const QStyleOptionViewItem& option,
                                   const QModelIndex& index) const
{
    QString text = index.data(kRoleText).toString();
    int maxW = bubbleMaxWidth(option);
    return QSize(-1, calcRowHeight(text, maxW));  // -1 = 让 ListView 决定宽度
}

// ── paint ──
void ChatBubbleDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt,
                               const QModelIndex& index) const
{
    // ★ 关键：所有 Y 坐标基于 opt.rect 的顶部
    int baseY = opt.rect.top();
    int w     = opt.rect.width();

    p->save();
    p->setRenderHint(QPainter::Antialiasing);

    // ── 读取数据 ──
    bool    isSelf = index.data(kRoleIsSelf).toBool();
    QString sender = index.data(kRoleSender).toString();
    QString text   = index.data(kRoleText).toString();
    QString time   = index.data(kRoleTime).toString();
    if (text.isEmpty()) { p->restore(); return; }

    int maxBubbleW = bubbleMaxWidth(opt);
    int textMaxW   = maxBubbleW - kPadH * 2;
    if (textMaxW < 50) textMaxW = 50;

    // ── 计算文字折行（与 calcRowHeight 共用同一套约束） ──
    QFont textFont; textFont.setPointSize(11);
    QFontMetrics tfm(textFont);
    // boundingRect 用 textMaxW 限宽 + TextWordWrap 触发折行
    QRect textR = tfm.boundingRect(QRect(0, 0, textMaxW, 10000),
                                   Qt::AlignLeft | Qt::TextWrapAnywhere, text);
    // 气泡宽 = 文本实际宽度 + 内边距，但不能超过 textMaxW + padH*2
    int bubbleW = qMin(textR.width(), textMaxW) + kPadH * 2;
    int bubbleH = textR.height() + kPadV * 2;

    // ── 头像 X 坐标 ──
    int avatarX = isSelf ? (w - kSideGap - kAvatarD) : kSideGap;

    // ── 行1：居中时间 ──
    QFont timeFont; timeFont.setPointSize(9);
    p->setFont(timeFont);
    p->setPen(QColor("#B0B0B0"));
    p->drawText(QRect(0, baseY + 2, w, 16), Qt::AlignHCenter, time);
    int y = baseY + 22;

    // ── 行2：昵称 ──
    QFont nameFont; nameFont.setPointSize(10); nameFont.setBold(true);
    p->setFont(nameFont);
    p->setPen(QColor("#999999"));
    int nameW = w - kSideGap * 2 - kAvatarD - kAvatarGap;
    if (isSelf)
        p->drawText(QRect(kSideGap, y, nameW, 14), Qt::AlignRight, sender);
    else
        p->drawText(QRect(avatarX + kAvatarD + kAvatarGap, y, nameW, 14),
                    Qt::AlignLeft, sender);
    y += 16;

    // ── 行3：圆角气泡 ──
    int bubbleX = isSelf ? (avatarX - kAvatarGap - bubbleW)
                         : (avatarX + kAvatarD + kAvatarGap);
    int bubbleY = y;
    QColor bubbleBg = isSelf ? QColor("#1677FF") : QColor("#FFFFFF");
    p->setPen(isSelf ? Qt::NoPen : QPen(QColor("#E5E6EB"), 1));
    p->setBrush(bubbleBg);
    p->drawRoundedRect(bubbleX, bubbleY, bubbleW, bubbleH, kBubbleR, kBubbleR);

    // ── 气泡内文字（绘制矩形宽度 = textMaxW，与 boundingRect 约束一致） ──
    p->setFont(textFont);
    p->setPen(isSelf ? Qt::white : QColor("#333333"));
    p->drawText(QRect(bubbleX + kPadH, bubbleY + kPadV,
                      textMaxW, textR.height() + kPadV),
                Qt::AlignLeft | Qt::TextWrapAnywhere, text);

    // ── 圆形头像 ──
    QColor avatarBg = isSelf ? QColor("#1677FF") : QColor("#87D068");
    p->setPen(Qt::NoPen);
    p->setBrush(avatarBg);
    p->drawEllipse(avatarX, bubbleY, kAvatarD, kAvatarD);

    QFont avatarFont; avatarFont.setPointSize(14);
    avatarFont.setBold(true);
    p->setFont(avatarFont);
    p->setPen(Qt::white);
    QString face = sender.isEmpty() ? "?" : sender.left(1);
    p->drawText(QRect(avatarX, bubbleY, kAvatarD, kAvatarD),
                Qt::AlignCenter, face);

    p->restore();
}
