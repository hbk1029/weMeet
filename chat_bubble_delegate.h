#ifndef CHAT_BUBBLE_DELEGATE_H
#define CHAT_BUBBLE_DELEGATE_H

#include <QStyledItemDelegate>

// 聊天气泡 Delegate — QPainter 绘制圆形头像 + 圆角气泡 + 时间戳
class ChatBubbleDelegate : public QStyledItemDelegate
{
    Q_OBJECT
public:
    explicit ChatBubbleDelegate(QObject* parent = nullptr)
        : QStyledItemDelegate(parent) {}

    QSize sizeHint(const QStyleOptionViewItem& option,
                   const QModelIndex& index) const override;
    void paint(QPainter* p, const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;

private:
    int bubbleMaxWidth(const QStyleOptionViewItem& opt) const;  // 根据视口宽算气泡最大宽
    int calcRowHeight(const QString& text, int bubbleMaxW) const;  // 折行后总高度
};

#endif
