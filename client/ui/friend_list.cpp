#include "friend_list.h"
#include "ui_friend_list.h"
#include <QMenu>
#include <QMessageBox>
#include <QStyle>
#include "control/kernel.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QDir>
#include <QStandardPaths>

FriendList::FriendList(QWidget *parent)
    : QWidget(parent), ui(new Ui::FriendList)
{
    ui->setupUi(this);
    setNavButtonActive(ui->pb_meeting, true);

    connect(ui->le_search, &QLineEdit::textChanged,
            this, &FriendList::on_le_search_textChanged);
    connect(ui->le_meetingCode, &QLineEdit::returnPressed,
            this, &FriendList::on_pb_joinByCode_clicked);

    ui->lw_friendList->setContextMenuPolicy(Qt::CustomContextMenu);

    connect(ui->lw_friendList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        QWidget* w = ui->lw_friendList->itemWidget(item);
        FriendItem* fi = qobject_cast<FriendItem*>(w);
        if (fi) Q_EMIT sig_openChat(fi->getFriendId(), fi->getFriendName());
    });

    connect(ui->lw_meetingHistory, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        if (item) {
            QString id = item->data(Qt::UserRole).toString();
            if (!id.isEmpty()) Q_EMIT sig_meetingJoinHistory(id);
        }
    });

    loadMeetingHistory();

    connect(ui->pb_friendRequests, &QPushButton::clicked, this, [this]() {
        Q_EMIT sig_showFriendRequests();
    });

    // 保持原有初始状态：隐藏通讯录控件，默认显示会议视图
    ui->wdg_profile->setVisible(false);
    ui->le_search->setVisible(false);
    ui->lw_friendList->setVisible(false);
    ui->pb_addFriend->setVisible(false);
}

FriendList::~FriendList()
{
    delete ui;
}

void FriendList::setNavButtonActive(QPushButton* button, bool active)
{
    button->setProperty("active", active);
    button->style()->unpolish(button);
    button->style()->polish(button);
}

void FriendList::on_pb_contact_clicked()
{
    setNavButtonActive(ui->pb_contact, true);
    setNavButtonActive(ui->pb_meeting, false);
    setNavButtonActive(ui->pb_settings, false);
    ui->wdg_profile->setVisible(true);
    ui->le_search->setVisible(true);
    ui->lw_friendList->setVisible(true);
    ui->pb_addFriend->setVisible(true);
    ui->pb_friendRequests->setVisible(true);
    ui->lb_friendCount->setVisible(true);
    ui->wdg_quickCard->setVisible(false);
    ui->wdg_joinCard->setVisible(false);
    ui->stk_history->setVisible(false);
    ui->lb_meetingHistory->setVisible(false);
}

void FriendList::on_pb_meeting_clicked()
{
    setNavButtonActive(ui->pb_contact, false);
    setNavButtonActive(ui->pb_meeting, true);
    setNavButtonActive(ui->pb_settings, false);
    ui->wdg_profile->setVisible(false);
    ui->wdg_quickCard->setVisible(true);
    ui->wdg_joinCard->setVisible(true);
    ui->stk_history->setVisible(true);
    ui->lb_meetingHistory->setVisible(true);
    ui->le_search->setVisible(false);
    ui->lw_friendList->setVisible(false);
    ui->pb_addFriend->setVisible(false);
    ui->pb_friendRequests->setVisible(false);
    ui->lb_friendCount->setVisible(false);
}

void FriendList::setCurrentTel(const QString& tel)
{
    m_currentTel = tel;
}

void FriendList::clearAllFriends()
{
    ui->lw_friendList->clear();
    ui->lb_friendCount->setText(QString::fromUtf8("共 0 位好友"));
    m_currentTel.clear();
    ui->lb_userName->setText(QString::fromUtf8("未登录"));
    ui->lb_userFeeling->clear();
    ui->lb_avatar->setText(QString::fromUtf8("我"));
    ui->le_search->clear();
    ui->le_meetingCode->clear();
    setFriendRequestCount(0);
}

void FriendList::on_pb_settings_clicked()
{
    QMenu menu(this);
    menu.setMinimumWidth(176);

    QString curText = m_currentTel.isEmpty() ? QString::fromUtf8("未登录")
                                             : (QString::fromUtf8("当前: ") + m_currentTel);
    menu.addAction(curText)->setEnabled(false);
    menu.addSeparator();

    QMenu* switchMenu = menu.addMenu(QString::fromUtf8("切换账号"));
    QStringList accounts = Kernel::listAccounts();
    for (const QString& tel : accounts) {
        if (tel == m_currentTel) continue;
        QAction* act = switchMenu->addAction(tel);
        act->setData(tel);
        connect(act, &QAction::triggered, this, [this, tel]() {
            Q_EMIT sig_switchAccount(tel);
        });
    }
    if (accounts.size() <= 1) switchMenu->setEnabled(false);

    menu.addSeparator();
    QAction* logoutAct = menu.addAction(QString::fromUtf8("退出登录"));
    connect(logoutAct, &QAction::triggered, this, [this]() {
        Q_EMIT sig_logout();
    });

    // 动态根据菜单实际高度定位，避免 macOS 弹窗偏移
    const QSize menuSize = menu.sizeHint();
    const int menuX = ui->wdg_sidebar->mapToGlobal(QPoint(ui->wdg_sidebar->width() + 4, 0)).x();
    const int btnBottom = ui->pb_settings->mapToGlobal(QPoint(0, ui->pb_settings->height())).y();
    menu.exec(QPoint(menuX, btnBottom - menuSize.height()));
}

void FriendList::on_pb_addFriend_clicked()
{
    Q_EMIT sig_addFriendItem();
}

void FriendList::on_pb_joinByCode_clicked()
{
    QString code = ui->le_meetingCode->text().trimmed();
    if (code.length() != 9) {
        QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("请输入9位数字会议号"));
        return;
    }
    for (const QChar& ch : code) {
        if (!ch.isDigit()) {
            QMessageBox::warning(this, QString::fromUtf8("提示"), QString::fromUtf8("会议号必须为9位数字"));
            return;
        }
    }
    Q_EMIT sig_meetingJoinHistory(code);
}

void FriendList::setUserInfo(QString name, QString feeling)
{
    ui->lb_userName->setText(name);
    ui->lb_userFeeling->setText(feeling);
    ui->lb_avatar->setText(name.isEmpty() ? QString::fromUtf8("我") : QString(name.at(0)).toUpper());
}

void FriendList::addFriendItem(FriendItem* item)
{
    QListWidgetItem* listItem = new QListWidgetItem(ui->lw_friendList);
    listItem->setSizeHint(QSize(0, 68));
    item->setStyleSheet("background: transparent;");
    ui->lw_friendList->setItemWidget(listItem, item);
    ui->lb_friendCount->setText(QString::fromUtf8("共 %1 位好友").arg(ui->lw_friendList->count()));
}

void FriendList::removeFriendItem(FriendItem* item)
{
    for (int i = 0; i < ui->lw_friendList->count(); ++i) {
        QListWidgetItem* listItem = ui->lw_friendList->item(i);
        if (ui->lw_friendList->itemWidget(listItem) == item) {
            ui->lw_friendList->takeItem(i);
            delete listItem;
            ui->lb_friendCount->setText(QString::fromUtf8("共 %1 位好友").arg(ui->lw_friendList->count()));
            return;
        }
    }
}

void FriendList::on_le_search_textChanged(const QString& text)
{
    for (int i = 0; i < ui->lw_friendList->count(); ++i) {
        QListWidgetItem* listItem = ui->lw_friendList->item(i);
        QWidget* widget = ui->lw_friendList->itemWidget(listItem);
        FriendItem* friendItem = qobject_cast<FriendItem*>(widget);
        if (friendItem) {
            bool match = text.isEmpty() ||
                friendItem->getFriendName().contains(text, Qt::CaseInsensitive);
            listItem->setHidden(!match);
        }
    }
}

void FriendList::on_lw_friendList_customContextMenuRequested(const QPoint& pos)
{
    QListWidgetItem* listItem = ui->lw_friendList->itemAt(pos);
    if (!listItem) return;

    QWidget* widget = ui->lw_friendList->itemWidget(listItem);
    FriendItem* friendItem = qobject_cast<FriendItem*>(widget);
    if (!friendItem) return;

    QMenu menu(this);
    QAction* deleteAction = menu.addAction(QString::fromUtf8("删除好友"));
    QAction* selected = menu.exec(ui->lw_friendList->viewport()->mapToGlobal(pos));
    if (selected == deleteAction) {
        int ret = QMessageBox::question(this, QString::fromUtf8("删除好友"),
            QString::fromUtf8("确定要删除好友 %1 吗？").arg(friendItem->getFriendName()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ret == QMessageBox::Yes) {
            Q_EMIT sig_deleteFriend(friendItem->getFriendId());
        }
    }
}

void FriendList::on_pb_quickMeeting_clicked()
{
    Q_EMIT sig_meetingCreate();
}

void FriendList::addMeetingHistory(QString meetingId)
{
    for (int i = 0; i < m_meetingHistory.size(); ++i) {
        if (m_meetingHistory[i].id == meetingId) {
            m_meetingHistory.removeAt(i);
            break;
        }
    }
    MeetingRecord rec;
    rec.id = meetingId;
    rec.timeStr = QDateTime::currentDateTime().toString("MM-dd hh:mm");
    rec.isActive = true;
    m_meetingHistory.prepend(rec);
    if (m_meetingHistory.size() > 20) m_meetingHistory.removeLast();
    saveMeetingHistory();
    rebuildHistoryList();
}

void FriendList::updateMeetingStatus(QString meetingId, bool isActive)
{
    for (int i = 0; i < m_meetingHistory.size(); ++i) {
        if (m_meetingHistory[i].id == meetingId) {
            m_meetingHistory[i].isActive = isActive;
            saveMeetingHistory();
            break;
        }
    }
    rebuildHistoryList();
}

void FriendList::loadMeetingHistory()
{
    QString filePath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/meeting_history.json";
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        rebuildHistoryList();
        return;
    }

    QByteArray jsonData = file.readAll();
    file.close();

    QJsonDocument doc = QJsonDocument::fromJson(jsonData);
    if (!doc.isArray()) {
        rebuildHistoryList();
        return;
    }

    m_meetingHistory.clear();
    for (const QJsonValue& val : doc.array()) {
        QJsonObject obj = val.toObject();
        MeetingRecord rec;
        rec.id = obj["id"].toString();
        rec.timeStr = obj["timeStr"].toString();
        rec.isActive = obj["isActive"].toBool(false);
        m_meetingHistory.append(rec);
    }
    rebuildHistoryList();
}

void FriendList::saveMeetingHistory()
{
    QString dirPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/";
    QDir().mkpath(dirPath);

    QJsonArray arr;
    for (const auto& rec : m_meetingHistory) {
        QJsonObject obj;
        obj["id"] = rec.id;
        obj["timeStr"] = rec.timeStr;
        obj["isActive"] = rec.isActive;
        arr.append(obj);
    }

    QJsonDocument doc(arr);
    QString filePath = dirPath + "meeting_history.json";
    QFile file(filePath);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(doc.toJson());
        file.close();
    }
}

void FriendList::rebuildHistoryList()
{
    QListWidget* list = ui->lw_meetingHistory;
    QStackedWidget* stack = ui->stk_history;
    list->clear();
    if (m_meetingHistory.isEmpty()) {
        stack->setCurrentIndex(1);
        return;
    }
    stack->setCurrentIndex(0);
    const char* AVATAR_COLORS[] = {"#1677FF","#52C41A","#722ED1","#FA8C16","#13C2C2","#EB2F96"};
    for (const auto& rec : m_meetingHistory) {
        int ci = qAbs(rec.id.toInt()) % 6;
        QListWidgetItem* item = new QListWidgetItem();
        item->setSizeHint(QSize(0, 64));
        item->setData(Qt::UserRole, rec.id);
        list->addItem(item);

        QWidget* w = new QWidget();
        w->setStyleSheet("background: transparent;");
        QHBoxLayout* row = new QHBoxLayout(w);
        row->setContentsMargins(16, 10, 16, 10);
        row->setSpacing(12);

        QLabel* avatar = new QLabel(QString::fromUtf8("会"));
        avatar->setFixedSize(38, 38);
        avatar->setAlignment(Qt::AlignCenter);
        avatar->setStyleSheet(QString(
            "background: %1; color: #FFFFFF; border-radius: 19px;"
            "font-size: 14px; font-weight: bold;").arg(AVATAR_COLORS[ci]));
        row->addWidget(avatar);

        QVBoxLayout* textCol = new QVBoxLayout();
        textCol->setSpacing(2);
        QLabel* idLabel = new QLabel(QString::fromUtf8("会议 %1").arg(rec.id));
        idLabel->setStyleSheet("font-size: 14px; font-weight: bold; color: #1D1D1F; background: transparent;");
        QLabel* timeLabel = new QLabel(rec.timeStr);
        timeLabel->setStyleSheet("font-size: 12px; color: #8C8C8C; background: transparent;");
        textCol->addWidget(idLabel);
        textCol->addWidget(timeLabel);
        row->addLayout(textCol);
        row->addStretch();

        QLabel* tag;
        if (rec.isActive) {
            tag = new QLabel(QString::fromUtf8("加入"));
            tag->setStyleSheet(
                "background: #E6F4FF; color: #1677FF; border-radius: 6px; padding: 3px 10px;"
                "font-size: 12px;");
        } else {
            tag = new QLabel(QString::fromUtf8("已结束"));
            tag->setStyleSheet(
                "background: #F5F6FA; color: #8C8C8C; border-radius: 6px; padding: 3px 10px;"
                "font-size: 12px;");
        }
        row->addWidget(tag);
        list->setItemWidget(item, w);
    }
}

void FriendList::setFriendRequestCount(int count)
{
    if (count > 0) {
        ui->pb_friendRequests->setText(QString::fromUtf8("好友请求 (%1)").arg(count));
        ui->pb_friendRequests->setStyleSheet(
            "QPushButton { background: #FFF1F0; color: #FF4D4F; border: 1px solid #FF4D4F; border-radius: 8px;"
            "  font-size: 13px; padding: 0 20px; }"
            "QPushButton:hover { background: #FFE7E7; }");
    } else {
        ui->pb_friendRequests->setText(QString::fromUtf8("好友请求"));
        ui->pb_friendRequests->setStyleSheet(
            "QPushButton { background: #FFFFFF; color: #1677FF; border: 1px solid #1677FF; border-radius: 8px;"
            "  font-size: 13px; padding: 0 20px; }"
            "QPushButton:hover { background: #F0F5FF; }");
    }
}
