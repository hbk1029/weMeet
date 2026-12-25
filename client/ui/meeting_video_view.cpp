#include "meeting_video_view.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QStackedWidget>
#include <QVBoxLayout>

MeetingVideoView::MeetingVideoView(QWidget* parent)
    : QWidget(parent)
{
    auto* rootLayout = new QHBoxLayout(this);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    // 左侧：屏幕共享区（第 1 页文字提示，第 2 页共享视频，两页互斥）
    m_screenStack = new QStackedWidget(this);

    m_emptyPage = new QWidget(m_screenStack);
    m_emptyPage->setStyleSheet("background: #121224;");
    auto* emptyLayout = new QVBoxLayout(m_emptyPage);
    emptyLayout->setAlignment(Qt::AlignCenter);
    emptyLayout->setSpacing(8);

    auto* emptyTitle = new QLabel(QString::fromUtf8("暂无屏幕共享"), m_emptyPage);
    emptyTitle->setAlignment(Qt::AlignCenter);
    emptyTitle->setStyleSheet("font-size: 16px; font-weight: bold; color: #C7CAD8; background: transparent;");

    auto* emptyHint = new QLabel(QString::fromUtf8("点击下方「屏幕共享」开始演示"), m_emptyPage);
    emptyHint->setAlignment(Qt::AlignCenter);
    emptyHint->setStyleSheet("font-size: 13px; color: #7E849C; background: transparent;");

    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addWidget(emptyHint);
    m_screenStack->addWidget(m_emptyPage);

    m_screenRenderer = new Renderer(m_screenStack);
    m_screenStack->addWidget(m_screenRenderer);
    m_screenStack->setCurrentWidget(m_emptyPage);
    rootLayout->addWidget(m_screenStack, 1);

    // 右侧：固定参会人卡片竖列（168px，可上下滚动）
    m_cardScroll = new QScrollArea(this);
    m_cardScroll->setWidgetResizable(true);
    m_cardScroll->setFrameShape(QFrame::NoFrame);
    m_cardScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_cardScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_cardScroll->setStyleSheet(
        "QScrollArea { border: none; border-left: 1px solid #2D2D44; padding: 0px; background: #1E1E32; }"
        "QScrollArea > QWidget { padding: 0px; margin: 0px; background: #1E1E32; }");
    m_cardScroll->setFixedWidth(CARD_STRIP_WIDTH);
    rootLayout->addWidget(m_cardScroll);

    m_cardContainer = new QWidget(m_cardScroll);
    m_cardContainer->setStyleSheet("background: #1E1E32;");
    m_cardLayout = new QVBoxLayout(m_cardContainer);
    m_cardLayout->setContentsMargins(8, 8, 8, 8);
    m_cardLayout->setSpacing(8);
    m_cardLayout->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
    m_cardScroll->setWidget(m_cardContainer);
}

void MeetingVideoView::setLocalUserId(int userId)
{
    m_localUserId = userId;
}

void MeetingVideoView::addMemberCard(int userId, const QString& name, bool isCreator)
{
    if (m_cards.count(userId) > 0) return;

    const bool isLocal = (m_localUserId > 0 && userId == m_localUserId);
    const QString displayName = isLocal ? QString::fromUtf8("我") : name;
    const QString sourceName  = name.isEmpty() ? displayName : name;
    const QString avatarText  = sourceName.isEmpty()
        ? QString("?") : QString(sourceName.at(0)).toUpper();

    MemberCard card = createMemberCard(displayName, avatarText, isCreator, isLocal);
    if (isLocal) {
        m_cardLayout->insertWidget(0, card.widget);
    } else {
        m_cardLayout->addWidget(card.widget);
    }
    m_cards.emplace(userId, card);
}

void MeetingVideoView::removeMemberCard(int userId)
{
    auto it = m_cards.find(userId);
    if (it == m_cards.end()) return;
    destroyCard(it->second);
    m_cards.erase(it);
}

void MeetingVideoView::clearRemoteCards()
{
    for (auto it = m_cards.begin(); it != m_cards.end(); ) {
        if (it->second.isLocal) {
            ++it;
        } else {
            destroyCard(it->second);
            it = m_cards.erase(it);
        }
    }
}

void MeetingVideoView::clearAll()
{
    for (auto& kv : m_cards) {
        destroyCard(kv.second);
    }
    m_cards.clear();
    setScreenActive(false);
}

void MeetingVideoView::startLocalCamera()
{
    auto it = m_cards.find(m_localUserId);
    if (it != m_cards.end()) {
        activateVideo(it->second);
    }
}

void MeetingVideoView::stopLocalCamera()
{
    auto it = m_cards.find(m_localUserId);
    if (it != m_cards.end()) {
        deactivateVideo(it->second);
    }
}

void MeetingVideoView::updateLocalCameraFrame(const QImage& image)
{
    auto it = m_cards.find(m_localUserId);
    if (it == m_cards.end() || !it->second.renderer) return;
    it->second.renderer->slot_setFrame(
        Renderer::fromQImage(image), image.width(), image.height());
}

void MeetingVideoView::updateRemoteCameraFrame(int userId, const YuvFrame& yuv,
                                               int width, int height)
{
    auto it = m_cards.find(userId);
    if (it == m_cards.end()) return;

    activateVideo(it->second);
    it->second.renderer->slot_setFrame(yuv, width, height);
}

void MeetingVideoView::stopRemoteCamera(int userId)
{
    auto it = m_cards.find(userId);
    if (it != m_cards.end()) {
        deactivateVideo(it->second);
    }
}

void MeetingVideoView::setScreenActive(bool active)
{
    if (!active) {
        m_screenRenderer->slot_clear();
    }
    m_screenStack->setCurrentWidget(active
        ? static_cast<QWidget*>(m_screenRenderer) : m_emptyPage);
}

void MeetingVideoView::updateScreenFrame(const YuvFrame& yuv, int width, int height)
{
    m_screenRenderer->slot_setFrame(yuv, width, height);
}

MeetingVideoView::MemberCard MeetingVideoView::createMemberCard(
    const QString& displayName, const QString& avatarText, bool isCreator, bool isLocal)
{
    MemberCard card;
    card.isLocal = isLocal;

    card.widget = new QWidget(m_cardContainer);
    card.widget->setFixedSize(CARD_WIDTH, CARD_HEIGHT);
    card.widget->setStyleSheet("background: #2A2A3E; border-radius: 8px;");

    card.layout = new QVBoxLayout(card.widget);
    card.layout->setContentsMargins(0, 0, 0, 0);
    card.layout->setSpacing(0);

    // 占位头像区（未开摄像头时显示）
    card.placeholder = new QWidget(card.widget);
    card.placeholder->setStyleSheet(
        "background: #222236; border-top-left-radius: 8px; border-top-right-radius: 8px;");
    auto* avatarLayout = new QVBoxLayout(card.placeholder);
    avatarLayout->setAlignment(Qt::AlignCenter);

    auto* avatar = new QLabel(avatarText, card.placeholder);
    avatar->setFixedSize(AVATAR_SIZE, AVATAR_SIZE);
    avatar->setAlignment(Qt::AlignCenter);
    avatar->setStyleSheet(isCreator
        ? "background: #F59E0B; color: #FFFFFF; border-radius: 22px; font-size: 16px; font-weight: bold;"
        : "background: #1677FF; color: #FFFFFF; border-radius: 22px; font-size: 16px; font-weight: bold;");
    avatarLayout->addWidget(avatar);
    card.layout->addWidget(card.placeholder, 1);

    // 底部姓名条
    auto* nameLabel = new QLabel(displayName, card.widget);
    nameLabel->setFixedHeight(NAME_BAR_HEIGHT);
    nameLabel->setAlignment(Qt::AlignCenter);
    nameLabel->setStyleSheet("font-size: 12px; color: #D4D7E0; background: transparent;");
    card.layout->addWidget(nameLabel);

    return card;
}

void MeetingVideoView::activateVideo(MemberCard& card)
{
    if (card.renderer) return;
    card.placeholder->hide();
    card.renderer = new Renderer(card.widget);
    card.renderer->setMirror(card.isLocal);
    card.renderer->setSrgbToDisplayP3(true);
    card.layout->insertWidget(0, card.renderer, 1);
}

void MeetingVideoView::deactivateVideo(MemberCard& card)
{
    if (!card.renderer) return;
    card.layout->removeWidget(card.renderer);
    card.renderer->hide();
    card.renderer->deleteLater();
    card.renderer = nullptr;
    card.placeholder->show();
}

void MeetingVideoView::destroyCard(MemberCard& card)
{
    if (!card.widget) return;
    m_cardLayout->removeWidget(card.widget);
    card.widget->hide();
    card.widget->deleteLater();
    card = {};
}
