#include "friend_item.h"
#include "ui_friend_item.h"
#include "common/protocol.h"
#include <QStyle>

FriendItem::FriendItem(QWidget *parent) :
    QWidget(parent),
    ui(new Ui::FriendItem),
    m_friendId(0)
{
    ui->setupUi(this);
}

FriendItem::~FriendItem()
{
    delete ui;
}

void FriendItem::setFriendInfo(int friendId, QString name, QString feeling, int status)
{
    m_friendId = friendId;
    m_name = name;

    ui->lb_name->setText(name);
    ui->lb_feeling->setText(feeling);
    ui->lb_avatar->setText(name.isEmpty() ? QString("?") : QString(name.at(0)));

    setFriendStatus(status);
}

void FriendItem::setFriendStatus(int status)
{
    bool online = (_DEF_STATUS_ONLINE == status);
    ui->lb_avatar->setProperty("status", online ? "" : "offline");
    ui->lb_avatar->style()->unpolish(ui->lb_avatar);
    ui->lb_avatar->style()->polish(ui->lb_avatar);
}
