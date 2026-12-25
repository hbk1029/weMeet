#pragma once
#include <QStyledItemDelegate>
#include <QFont>

// 聊天气泡 Delegate — QPainter 绘制圆形头像 + 圆角气泡 + 时间戳
class ChatBubbleDelegate : public QStyledItemDelegate
{
    Q_OBJECT
public:
    explicit ChatBubbleDelegate(QObject* parent = nullptr);

    QSize sizeHint(const QStyleOptionViewItem&, const QModelIndex&) const override;
    void paint(QPainter*, const QStyleOptionViewItem&, const QModelIndex&) const override;

private:
    enum LayoutMetric {
        AVATAR_SIZE = 38,
        AVATAR_GAP = 10,
        SIDE_MARGIN = 14,
        BUBBLE_PADDING_X = 14,
        BUBBLE_PADDING_Y = 9,
        BUBBLE_RADIUS = 13,
        TIME_Y = 4,
        TIME_H = 16,
        NAME_Y = 24,
        NAME_H = 18,
        BUBBLE_TOP = 44,
        BOTTOM_MARGIN = 14
    };

    int getBubbleMaxWidth(const QStyleOptionViewItem& opt) const;
    int calculateRowHeight(const QString& text, int maxBubbleW) const;

    void drawTime(QPainter* p, int topY, int width, const QString& time) const;
    void drawSenderName(QPainter* p, int topY, int avatarX, int width,
                        bool isSelf, const QString& sender) const;
    void drawBubble(QPainter* p, int topY, int bubbleX,
                    int bubbleW, int bubbleH, int textMaxW, int textH,
                    bool isSelf, const QString& text) const;
    void drawAvatar(QPainter* p, int topY, int avatarX,
                    bool isSelf, const QString& sender) const;

    QFont m_textFont;     // 14px 正文
    QFont m_timeFont;     // 11px 时间
    QFont m_nameFont;     // 12px 昵称
    QFont m_avatarFont;   // 15px 头像字母
};
