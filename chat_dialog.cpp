#include "chat_dialog.h"
#include "ui_chat_dialog.h"
#include "chat_bubble_delegate.h"
#include <QScrollBar>
#include <QTimer>
#include <QTime>
#include <QLineEdit>

static constexpr int ROLE_TEXT   = Qt::UserRole;
static constexpr int ROLE_IS_SELF = Qt::UserRole + 1;
static constexpr int ROLE_TIME   = Qt::UserRole + 2;
static constexpr int ROLE_SENDER = Qt::UserRole + 3;

ChatDialog::ChatDialog(int friendId, const QString& friendName, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::ChatDialog)
    , m_friendId(friendId)
    , m_friendName(friendName)
{
    ui->setupUi(this);
    setWindowTitle(QString::fromUtf8("与 %1 聊天").arg(friendName));
    ui->lb_title->setText(QString::fromUtf8("与 %1 聊天").arg(friendName));

    // ── Model-View ──
    m_pModel = new QStandardItemModel(this);
    ui->lv_messages->setModel(m_pModel);
    ui->lv_messages->setEditTriggers(QAbstractItemView::NoEditTriggers);
    ui->lv_messages->setSelectionMode(QAbstractItemView::NoSelection);
    ui->lv_messages->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    ui->lv_messages->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    ui->lv_messages->setItemDelegate(new ChatBubbleDelegate(this));

    // ── 回车发送 ──
    connect(ui->le_input, &QLineEdit::returnPressed,
            this, &ChatDialog::on_pb_send_clicked);

    // ── 测试消息 ──
    addMessageRow(friendName, QString::fromUtf8("你好！我们开始聊天吧"), false);
    addMessageRow(QString::fromUtf8("我"), QString::fromUtf8("你好呀！"), true);
}

ChatDialog::~ChatDialog()
{
    delete ui;
}

void ChatDialog::on_pb_send_clicked()
{
    QString text = ui->le_input->text().trimmed();
    if (text.isEmpty()) return;
    ui->le_input->clear();

    appendMessage(QString::fromUtf8("我"), text, true);
    Q_EMIT sig_sendMessage(m_friendId, text);
}

void ChatDialog::appendMessage(const QString& senderName, const QString& content,
                               bool isSelf)
{
    addMessageRow(senderName, content, isSelf);
}

void ChatDialog::addMessageRow(const QString& sender, const QString& text,
                               bool isSelf)
{
    QString timeStr = QTime::currentTime().toString("HH:mm");
    QString displayText = QString("%1  %2: %3").arg(timeStr, sender, text);

    QStandardItem* item = new QStandardItem(displayText);
    item->setData(text,     ROLE_TEXT);
    item->setData(isSelf,   ROLE_IS_SELF);
    item->setData(timeStr,  ROLE_TIME);
    item->setData(sender,   ROLE_SENDER);
    item->setEditable(false);

    m_pModel->appendRow(item);
    QTimer::singleShot(0, this, [this]() {
        ui->lv_messages->scrollToBottom();
    });
}
