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
    // ---- 布局常量 ----
    enum LayoutMetric {
        AVATAR_SIZE = 36,
        AVATAR_GAP = 10,
        SIDE_MARGIN = 12,
        BUBBLE_PADDING_X = 12,
        BUBBLE_PADDING_Y = 8,
        BUBBLE_RADIUS = 12,
        TIME_Y = 2,
        TIME_H = 16,
        NAME_Y = 22,
        NAME_H = 14,
        BUBBLE_TOP = 38,
        BOTTOM_MARGIN = 16
    };

    // ---- 气泡尺寸 ----
    int getBubbleMaxWidth(const QStyleOptionViewItem& opt) const;
    int calculateRowHeight(const QString& text, int maxBubbleW) const;

    // ---- 绘制子步骤 ----
    void drawTime(QPainter* p, int topY, int width, const QString& time) const;
    void drawSenderName(QPainter* p, int topY, int avatarX, int width,
                        bool isSelf, const QString& sender) const;
    void drawBubble(QPainter* p, int topY, int bubbleX,
                    int bubbleW, int bubbleH, int textMaxW, int textH,
                    bool isSelf, const QString& text) const;
    void drawAvatar(QPainter* p, int topY, int avatarX,
                    bool isSelf, const QString& sender) const;

    // ---- 缓存字体（构造时初始化，paint 中不再创建）----
    QFont m_textFont;     // 11pt  正文
    QFont m_timeFont;     // 9pt   时间
    QFont m_nameFont;     // 10pt  昵称（加粗）
    QFont m_avatarFont;   // 14pt  头像字母（加粗）
};
