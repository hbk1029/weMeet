#include "meeting_member_list.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>

MeetingMemberList::MeetingMemberList(QWidget* parent)
    : QListWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setStyleSheet(
        "QListWidget { background: #F5F6FA; border-radius: 10px; border: 1px solid #EEF0F4; padding: 6px; }"
        "QListWidget::item { padding: 2px 0; border: none; border-radius: 6px; }"
        "QListWidget::item:hover { background: #ECEFF5; }");

    setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this, &QListWidget::customContextMenuRequested,
            this, &MeetingMemberList::slot_showContextMenu);
}

void MeetingMemberList::setHost(bool isHost)
{
    m_isHost = isHost;
}

void MeetingMemberList::addMember(int userId, const QString& userName, bool isCreator)
{
    if (m_members.count(userId) > 0) return;

    auto* item = new QListWidgetItem(this);
    item->setSizeHint(QSize(0, 38));

    auto* rowWidget = new QWidget();
    rowWidget->setStyleSheet("background: transparent;");
    auto* rowLayout = new QHBoxLayout(rowWidget);
    rowLayout->setContentsMargins(8, 2, 8, 2);
    rowLayout->setSpacing(10);

    auto* avatar = new QLabel(rowWidget);
    avatar->setFixedSize(26, 26);
    avatar->setAlignment(Qt::AlignCenter);
    const QString firstChar = userName.isEmpty() ? QString("?") : QString(userName.at(0)).toUpper();
    avatar->setText(firstChar);
    avatar->setStyleSheet(isCreator
        ? "background: #F59E0B; color: #FFFFFF; border-radius: 13px; font-size: 12px; font-weight: bold;"
        : "background: #1677FF; color: #FFFFFF; border-radius: 13px; font-size: 12px; font-weight: bold;");

    auto* nameLabel = new QLabel(userName, rowWidget);
    nameLabel->setStyleSheet("font-size: 13px; color: #222222; background: transparent;");

    rowLayout->addWidget(avatar);
    rowLayout->addWidget(nameLabel);
    rowLayout->addStretch();

    if (isCreator) {
        auto* hostTag = new QLabel(QString::fromUtf8("主持人"), rowWidget);
        hostTag->setStyleSheet(
            "background: #FEF3C7; color: #B45309; border-radius: 4px; padding: 2px 6px; font-size: 11px;");
        rowLayout->addWidget(hostTag);
    }

    setItemWidget(item, rowWidget);
    m_members[userId] = {item, nameLabel, userName, isCreator, false};
}

void MeetingMemberList::removeMember(int userId)
{
    auto it = m_members.find(userId);
    if (it == m_members.end()) return;

    const int itemRow = row(it->second.item);
    takeItem(itemRow);
    delete it->second.item;
    m_members.erase(it);
}

void MeetingMemberList::setMemberMuted(int userId, bool muted)
{
    auto it = m_members.find(userId);
    if (it == m_members.end()) return;

    MemberEntry& entry = it->second;
    entry.isMuted = muted;
    if (muted) {
        entry.nameLabel->setText(entry.name + QString::fromUtf8(" (已禁言)"));
        entry.nameLabel->setStyleSheet("font-size: 13px; color: #999999; background: transparent;");
    } else {
        entry.nameLabel->setText(entry.name);
        entry.nameLabel->setStyleSheet("font-size: 13px; color: #222222; background: transparent;");
    }
}

void MeetingMemberList::clearMembers()
{
    clear();
    m_members.clear();
}

void MeetingMemberList::slot_showContextMenu(const QPoint& pos)
{
    if (!m_isHost) return;
    QListWidgetItem* clickedItem = itemAt(pos);
    if (!clickedItem) return;

    int targetUserId = -1;
    const MemberEntry* targetEntry = nullptr;
    for (const auto& kv : m_members) {
        if (kv.second.item == clickedItem) {
            targetUserId = kv.first;
            targetEntry  = &kv.second;
            break;
        }
    }
    if (!targetEntry || targetEntry->isCreator) return;

    QMenu menu(this);
    QAction* kickAction = menu.addAction(QString::fromUtf8("踢出会议"));
    QAction* muteAction = menu.addAction(targetEntry->isMuted
        ? QString::fromUtf8("解除禁言") : QString::fromUtf8("禁言"));

    QAction* chosen = menu.exec(viewport()->mapToGlobal(pos));
    if (chosen == kickAction) {
        Q_EMIT sig_kickMember(targetUserId);
    } else if (chosen == muteAction) {
        Q_EMIT sig_muteMember(targetUserId, !targetEntry->isMuted);
    }
}
