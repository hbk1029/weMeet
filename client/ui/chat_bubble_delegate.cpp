#include "chat_bubble_delegate.h"
#include <QPainter>
#include <QFontMetrics>
#include <QListView>

enum { ROLE_TEXT = Qt::UserRole, ROLE_IS_SELF = Qt::UserRole + 1,
       ROLE_TIME = Qt::UserRole + 2, ROLE_SENDER = Qt::UserRole + 3 };

ChatBubbleDelegate::ChatBubbleDelegate(QObject* parent)
    : QStyledItemDelegate(parent)
{
    // 统一使用 pixelSize，保证 macOS Retina 显示下字号度量稳定清晰
    m_textFont.setPixelSize(14);

    m_timeFont.setPixelSize(11);

    m_nameFont.setPixelSize(12);
    m_nameFont.setWeight(QFont::DemiBold);

    m_avatarFont.setPixelSize(15);
    m_avatarFont.setBold(true);
}

int ChatBubbleDelegate::getBubbleMaxWidth(const QStyleOptionViewItem& opt) const
{
    if (opt.widget) {
        auto* lv = qobject_cast<const QListView*>(opt.widget);
        if (lv && lv->viewport())
            return qMax(120, lv->viewport()->width() * 68 / 100);
    }
    return 320;
}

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

QSize ChatBubbleDelegate::sizeHint(const QStyleOptionViewItem& option,
                                    const QModelIndex& index) const
{
    return QSize(-1, calculateRowHeight(index.data(ROLE_TEXT).toString(),
                                         getBubbleMaxWidth(option)));
}

void ChatBubbleDelegate::paint(QPainter* p, const QStyleOptionViewItem& opt,
                                const QModelIndex& index) const
{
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

    int maxBubbleW = getBubbleMaxWidth(opt);
    int textMaxW   = maxBubbleW - BUBBLE_PADDING_X * 2;
    if (textMaxW < 50) textMaxW = 50;

    QFontMetrics fm(m_textFont);
    QRect textR = fm.boundingRect(QRect(0, 0, textMaxW, 10000),
                                   Qt::AlignLeft | Qt::TextWrapAnywhere, text);
    int bubbleW = qMin(textR.width() + 2, textMaxW) + BUBBLE_PADDING_X * 2;
    int bubbleH = textR.height() + BUBBLE_PADDING_Y * 2;
    int textH   = textR.height();

    int avatarX = isSelf ? (w - SIDE_MARGIN - AVATAR_SIZE) : SIDE_MARGIN;
    int bubbleX = isSelf ? (avatarX - AVATAR_GAP - bubbleW)
                         : (avatarX + AVATAR_SIZE + AVATAR_GAP);

    drawTime(p, topY, w, time);
    drawSenderName(p, topY, avatarX, w, isSelf, sender);
    drawBubble(p, topY, bubbleX, bubbleW, bubbleH, textMaxW, textH, isSelf, text);
    drawAvatar(p, topY, avatarX, isSelf, sender);

    p->restore();
}

void ChatBubbleDelegate::drawTime(QPainter* p, int topY, int width,
                                   const QString& time) const
{
    p->setFont(m_timeFont);
    p->setPen(QColor("#9CA3AF"));
    p->drawText(QRect(0, topY + TIME_Y, width, TIME_H), Qt::AlignHCenter | Qt::AlignVCenter, time);
}

void ChatBubbleDelegate::drawSenderName(QPainter* p, int topY, int avatarX,
                                         int width, bool isSelf,
                                         const QString& sender) const
{
    if (sender.isEmpty()) return;

    p->setFont(m_nameFont);
    p->setPen(QColor("#6B7280"));

    int nameW = width - SIDE_MARGIN * 2 - AVATAR_SIZE - AVATAR_GAP;
    int nameX = isSelf ? SIDE_MARGIN
                       : (avatarX + AVATAR_SIZE + AVATAR_GAP);
    p->drawText(QRect(nameX, topY + NAME_Y, nameW, NAME_H),
                (isSelf ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter, sender);
}

void ChatBubbleDelegate::drawBubble(QPainter* p, int topY, int bubbleX,
                                     int bubbleW, int bubbleH,
                                     int textMaxW, int textH,
                                     bool isSelf, const QString& text) const
{
    int bubbleY = topY + BUBBLE_TOP;

    p->setPen(isSelf ? Qt::NoPen : QPen(QColor("#E6E9F0"), 1));
    p->setBrush(isSelf ? QColor("#1677FF") : QColor("#FFFFFF"));
    p->drawRoundedRect(bubbleX, bubbleY, bubbleW, bubbleH, BUBBLE_RADIUS, BUBBLE_RADIUS);

    p->setFont(m_textFont);
    p->setPen(isSelf ? Qt::white : QColor("#1F2937"));
    p->drawText(QRect(bubbleX + BUBBLE_PADDING_X, bubbleY + BUBBLE_PADDING_Y,
                      textMaxW, textH + BUBBLE_PADDING_Y),
                Qt::AlignLeft | Qt::TextWrapAnywhere, text);
}

void ChatBubbleDelegate::drawAvatar(QPainter* p, int topY, int avatarX,
                                     bool isSelf, const QString& sender) const
{
    int avatarY = topY + BUBBLE_TOP;

    p->setPen(Qt::NoPen);
    p->setBrush(isSelf ? QColor("#1677FF") : QColor("#10B981"));
    p->drawEllipse(avatarX, avatarY, AVATAR_SIZE, AVATAR_SIZE);

    p->setFont(m_avatarFont);
    p->setPen(Qt::white);
    QString initial = sender.isEmpty() ? "?" : sender.left(1).toUpper();
    p->drawText(QRect(avatarX, avatarY, AVATAR_SIZE, AVATAR_SIZE),
                Qt::AlignCenter, initial);
}
