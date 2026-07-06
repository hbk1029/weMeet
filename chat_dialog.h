#ifndef CHAT_DIALOG_H
#define CHAT_DIALOG_H

#include <QDialog>
#include <QString>
#include <QListView>
#include <QStandardItemModel>

namespace Ui {
class ChatDialog;
}

class ChatDialog : public QDialog
{
    Q_OBJECT
public:
    explicit ChatDialog(int friendId, const QString& friendName,
                        QWidget* parent = nullptr);
    ~ChatDialog();

    void appendMessage(const QString& senderName, const QString& content,
                       bool isSelf = false);

signals:
    void sig_sendMessage(int friendId, const QString& content);

protected:
    void closeEvent(QCloseEvent* event) override;

private slots:
    void on_pb_send_clicked();

private:
    void addMessageRow(const QString& sender, const QString& text, bool isSelf);

    Ui::ChatDialog*     ui;
    QStandardItemModel* m_pModel = nullptr;

    int     m_friendId;
    QString m_friendName;
};

#endif // CHAT_DIALOG_H
