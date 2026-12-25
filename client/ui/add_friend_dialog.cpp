#include "add_friend_dialog.h"
#include "ui_add_friend_dialog.h"

AddFriendDialog::AddFriendDialog(QWidget *parent)
    : QDialog(parent), ui(new Ui::AddFriendDialog)
{
    ui->setupUi(this);
    ui->le_input->setFocus();
    connect(ui->le_input, &QLineEdit::returnPressed, this, &AddFriendDialog::on_pb_send_clicked);
}

AddFriendDialog::~AddFriendDialog()
{
    delete ui;
}

QString AddFriendDialog::getInputText() const
{
    return ui->le_input->text().trimmed();
}

void AddFriendDialog::on_pb_send_clicked()
{
    if (ui->le_input->text().trimmed().isEmpty()) {
        return;
    }
    accept();
}

void AddFriendDialog::on_pb_cancel_clicked()
{
    reject();
}
