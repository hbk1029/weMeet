#ifndef MEETING_MEMBER_LIST_H
#define MEETING_MEMBER_LIST_H

#include <QListWidget>
#include <QString>
#include <map>

class QLabel;

// 会议成员列表控件：展示参会人头像/名称/主持人标记/禁言状态，并提供主持人右键管理菜单
class MeetingMemberList : public QListWidget
{
    Q_OBJECT
public:
    explicit MeetingMemberList(QWidget* parent = nullptr);
    ~MeetingMemberList() override = default;

    void setHost(bool isHost);
    void addMember(int userId, const QString& userName, bool isCreator = false);
    void removeMember(int userId);
    void setMemberMuted(int userId, bool muted);
    void clearMembers();

    int memberCount() const { return static_cast<int>(m_members.size()); }

signals:
    void sig_kickMember(int userId);
    void sig_muteMember(int userId, bool muted);

private slots:
    void slot_showContextMenu(const QPoint& pos);

private:
    struct MemberEntry {
        QListWidgetItem* item      = nullptr;
        QLabel*          nameLabel = nullptr;
        QString          name;
        bool             isCreator = false;
        bool             isMuted   = false;
    };

    bool                       m_isHost = false;
    std::map<int, MemberEntry> m_members;
};

#endif // MEETING_MEMBER_LIST_H
