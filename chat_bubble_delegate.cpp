#include "chat_bubble_delegate.h"
#include <QPainter>
#include <QFontMetrics>
#include <QListView>

// ── 数据角色（与 ChatDialog::addMessageRow 保持一致）──
enum { ROLE_TEXT = Qt::UserRole, ROLE_IS_SELF = Qt::UserRole + 1,
       ROLE_TIME = Qt::UserRole + 2, ROLE_SENDER = Qt::UserRole + 3 };

// =========================================================================
// 构造：预创建所有字体，paint 中不再 new QFont
// =========================================================================

ChatBubbleDelegate::ChatBubbleDelegate(QObject* parent)
    : QStyledItemDelegate(parent)
{
    m_textFont.setPointSize(11);

    m_timeFont.setPointSize(9);

    m_nameFont.setPointSize(10);
    m_nameFont.setBold(true);

    m_avatarFont.setPointSize(14);
    m_avatarFont.setBold(true);
}

// =========================================================================
// 气泡最大宽度 = 视口宽 × 65%，至少 100px
// =========================================================================

int ChatBubbleDelegate::getBubbleMaxWidth(const QStyleOptionViewItem& opt) const
{
    if (opt.widget) {
        auto* lv = qobject_cast<const QListView*>(opt.widget);
        if (lv && lv->viewport())
            return qMax(100, lv->viewport()->width() * 65 / 100);
    }
    return 300;
}

// =========================================================================
// 行高 = 时间行 + 昵称行 + max(头像, 气泡) + 底部留白
// 与 paint 中的绘制坐标使用同一套布局常量，确保严格一致
// =========================================================================

int ChatBubbleDelegate::calculateRowHeight(const QString& text, int maxBubbleW) const
{
    int textMaxW = maxBubbleW - BUBBLE_PADDING_X * 2;
    if (textMaxW < 50) textMaxW = 50;

    QFontMetrics fm(m_textFont);
    QRect textR = fm.boundingRect(QRect(0, 0, textMaxW, 10000),
                                   Qt::AlignLeft | Qt::TextWrapAnywhere, text);
    int bubbleH = textR.height() + BUBBLE_PADDING_Y * 2;

    return BUBBLE_TOP + qMax(static_cast<int>(AVATAR_SIZE), bubbleH) + BOTTOM_MARGIN;
}

// =========================================================================
// sizeHint：让 ListView 决定宽度，高度由折行计算得出
// =========================================================================

QSize ChatBubbleDelegate::sizeHint(const QStyleOptionViewItem& option,
                                    const QModelIndex& index) const
{
    return QSize(-1, calculateRowHeight(index.data(ROLE_TEXT).toString(),
                                         getBubbleMaxWidth(option)));
}

// =========================================================================
// paint：拆分为 4 个子步骤，坐标全部相对 opt.rect.top()
// =========================================================================

void ChatBubbleDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt,
                                const QModelIndex& index) const
{
    // ── 卫语句：无效索引或空文本直接退出 ──
    if (!index.isValid()) return;

    QString text = index.data(ROLE_TEXT).toString();
    if (text.isEmpty()) return;

    QString time   = index.data(ROLE_TIME).toString();
    QString sender = index.data(ROLE_SENDER).toString();
    bool    isSelf = index.data(ROLE_IS_SELF).toBool();

    p->save();
    p->setRenderHint(QPainter::Antialiasing);

    int topY = opt.rect.top();
    int w    = opt.rect.width();

    // ── 计算气泡尺寸（与 calculateRowHeight 使用同一字体）──
    int maxBubbleW = getBubbleMaxWidth(opt);
    int textMaxW   = maxBubbleW - BUBBLE_PADDING_X * 2;
    if (textMaxW < 50) textMaxW = 50;

    QFontMetrics fm(m_textFont);
    QRect textR = fm.boundingRect(QRect(0, 0, textMaxW, 10000),
                                   Qt::AlignLeft | Qt::TextWrapAnywhere, text);
    int bubbleW = qMin(textR.width(), textMaxW) + BUBBLE_PADDING_X * 2;
    int bubbleH = textR.height() + BUBBLE_PADDING_Y * 2;
    int textH   = textR.height();

    // ── X 坐标 ──
    int avatarX = isSelf ? (w - SIDE_MARGIN - AVATAR_SIZE) : SIDE_MARGIN;
    int bubbleX = isSelf ? (avatarX - AVATAR_GAP - bubbleW)
                         : (avatarX + AVATAR_SIZE + AVATAR_GAP);

    // ── 绘制 ──
    drawTime(p, topY, w, time);
    drawSenderName(p, topY, avatarX, w, isSelf, sender);
    drawBubble(p, topY, bubbleX, bubbleW, bubbleH, textMaxW, textH, isSelf, text);
    drawAvatar(p, topY, avatarX, isSelf, sender);

    p->restore();
}

// =========================================================================
// 子步骤 1：居中时间戳
// =========================================================================

void ChatBubbleDelegate::drawTime(QPainter* p, int topY, int width,
                                   const QString& time) const
{
    p->setFont(m_timeFont);
    p->setPen(QColor("#B0B0B0"));
    p->drawText(QRect(0, topY + TIME_Y, width, TIME_H), Qt::AlignHCenter, time);
}

// =========================================================================
// 子步骤 2：发送者昵称（自己靠右，别人靠左，对齐头像侧）
// =========================================================================

void ChatBubbleDelegate::drawSenderName(QPainter* p, int topY, int avatarX,
                                         int width, bool isSelf,
                                         const QString& sender) const
{
    if (sender.isEmpty()) return;

    p->setFont(m_nameFont);
    p->setPen(QColor("#999999"));

    int nameW = width - SIDE_MARGIN * 2 - AVATAR_SIZE - AVATAR_GAP;
    int nameX = isSelf ? SIDE_MARGIN
                       : (avatarX + AVATAR_SIZE + AVATAR_GAP);
    p->drawText(QRect(nameX, topY + NAME_Y, nameW, NAME_H),
                isSelf ? Qt::AlignRight : Qt::AlignLeft, sender);
}

// =========================================================================
// 子步骤 3：圆角气泡 + 折行文字
// =========================================================================

void ChatBubbleDelegate::drawBubble(QPainter* p, int topY, int bubbleX,
                                     int bubbleW, int bubbleH,
                                     int textMaxW, int textH,
                                     bool isSelf, const QString& text) const
{
    int bubbleY = topY + BUBBLE_TOP;

    // 气泡背景：自己蓝底无边，别人白底灰边
    p->setPen(isSelf ? Qt::NoPen : QPen(QColor("#E5E6EB"), 1));
    p->setBrush(isSelf ? QColor("#1677FF") : QColor("#FFFFFF"));
    p->drawRoundedRect(bubbleX, bubbleY, bubbleW, bubbleH, BUBBLE_RADIUS, BUBBLE_RADIUS);

    // 气泡内文字
    p->setFont(m_textFont);
    p->setPen(isSelf ? Qt::white : QColor("#333333"));
    // 绘制高度设为 textH + BUBBLE_PADDING_Y，给折行文字留足垂直空间
    p->drawText(QRect(bubbleX + BUBBLE_PADDING_X, bubbleY + BUBBLE_PADDING_Y,
                      textMaxW, textH + BUBBLE_PADDING_Y),
                Qt::AlignLeft | Qt::TextWrapAnywhere, text);
}

// =========================================================================
// 子步骤 4：圆形头像 + 首字母
// =========================================================================

void ChatBubbleDelegate::drawAvatar(QPainter* p, int topY, int avatarX,
                                     bool isSelf, const QString& sender) const
{
    int avatarY = topY + BUBBLE_TOP;   // 头像与气泡顶部对齐

    p->setPen(Qt::NoPen);
    p->setBrush(isSelf ? QColor("#1677FF") : QColor("#87D068"));
    p->drawEllipse(avatarX, avatarY, AVATAR_SIZE, AVATAR_SIZE);

    p->setFont(m_avatarFont);
    p->setPen(Qt::white);
    QString initial = sender.isEmpty() ? "?" : sender.left(1);
    p->drawText(QRect(avatarX, avatarY, AVATAR_SIZE, AVATAR_SIZE),
                Qt::AlignCenter, initial);
}
