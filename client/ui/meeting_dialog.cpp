#include "meeting_dialog.h"
#include "ui_meeting_dialog.h"
#include "recording_files_dialog.h"
#include "common/trace_log.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFont>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>

namespace {
constexpr const char* kBtnNeutral =
    "QPushButton { background: #E5E6EB; color: #1D1D1F; border-radius: 8px; font-size: 13px;"
    "  border: none; padding: 0 18px; }"
    "QPushButton:hover { background: #D8DAE0; }"
    "QPushButton:disabled { background: #F2F3F5; color: #999999; }";

constexpr const char* kBtnActive =
    "QPushButton { background: #EBF3FF; color: #1677FF; border-radius: 8px; font-size: 13px; font-weight: bold;"
    "  border: 1px solid #BBD8FF; padding: 0 18px; }"
    "QPushButton:hover { background: #DCEBFF; }";

constexpr const char* kBtnPrimary =
    "QPushButton { background: #1677FF; color: #FFFFFF; border-radius: 8px; font-size: 13px; font-weight: bold;"
    "  border: none; padding: 0 18px; }"
    "QPushButton:hover { background: #4096FF; }";

constexpr const char* kBtnDanger =
    "QPushButton { background: #FF4D4F; color: #FFFFFF; border-radius: 8px; font-size: 13px; font-weight: bold;"
    "  border: none; padding: 0 18px; }"
    "QPushButton:hover { background: #FF7875; }";
}  // namespace

MeetingDialog::MeetingDialog(QWidget* parent)
    : QWidget(parent)
    , ui(new Ui::MeetingDialog)
{
    ui->setupUi(this);

    connect(ui->pb_microphone, &QPushButton::clicked, this, &MeetingDialog::slot_handleAudio);
    connect(ui->pb_camera, &QPushButton::clicked, this, &MeetingDialog::slot_handleCamera);
    connect(ui->pb_screenShare, &QPushButton::clicked, this, &MeetingDialog::slot_handleScreen);

    ui->pb_send->setAutoDefault(false);
    connect(ui->le_input, &QLineEdit::returnPressed, this, &MeetingDialog::on_pb_send_clicked);

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &MeetingDialog::slot_timerTick);

    m_recordTimer = new QTimer(this);
    connect(m_recordTimer, &QTimer::timeout, this, &MeetingDialog::slot_recordTimerTick);

    ui->lw_memberList->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(ui->lw_memberList, &QListWidget::customContextMenuRequested,
            this, &MeetingDialog::slot_memberListContextMenu);
}

MeetingDialog::~MeetingDialog()
{
    if (m_timer) m_timer->stop();
    if (m_recordTimer) m_recordTimer->stop();
    delete ui;
}

// =========================================================================
// 会议信息与布局初始化
// =========================================================================

void MeetingDialog::setUserName(const QString& name)
{
    setWindowTitle(QString::fromUtf8("会议 - %1").arg(name));
}

void MeetingDialog::setMeetingInfo(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));
    ui->lw_memberList->clear();
    m_memberItems.clear();
    m_memberIsCreator.clear();
    m_mutedUsers.clear();
    m_mutedByHost = false;
    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");

    initMeetingLayout();
    resetControlButtons();
}

void MeetingDialog::refreshForRejoin(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));

    removeAllRemoteCards();
    ui->lw_memberList->clear();
    m_memberItems.clear();
    m_memberIsCreator.clear();
    m_mutedUsers.clear();
    m_mutedByHost = false;
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    if (!m_screenOn && m_mainRenderer) {
        m_mainRenderer->slot_clear();
    }
    if (!m_screenOn) {
        ui->pb_screenShare->setEnabled(true);
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(kBtnNeutral);
    }
    updateScreenLayout();

    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");
    TRACE("REJOIN UI refreshed meetingId=%d isCreator=%d", meetingId, isCreator);
}

void MeetingDialog::initMeetingLayout()
{
    if (!m_videoAreaLayout) {
        m_videoAreaLayout = new QHBoxLayout(ui->wdg_videoArea);
        m_videoAreaLayout->setContentsMargins(0, 0, 0, 0);
        m_videoAreaLayout->setSpacing(0);

        // 画廊网格容器
        m_galleryContainer = new QWidget(ui->wdg_videoArea);
        m_galleryContainer->setStyleSheet("background: #1A1A2E;");
        m_galleryLayout = new QGridLayout(m_galleryContainer);
        m_galleryLayout->setContentsMargins(10, 10, 10, 10);
        m_galleryLayout->setSpacing(8);
        m_galleryLayout->setAlignment(Qt::AlignCenter);
        m_videoAreaLayout->addWidget(m_galleryContainer, 1);
        m_galleryContainer->setVisible(false);

        // 左侧屏幕共享主画面区
        m_screenContainer = new QWidget(ui->wdg_videoArea);
        m_screenContainer->setStyleSheet("background: #0D0D1A;");
        m_screenContainer->setVisible(true);
        QVBoxLayout* screenLayout = new QVBoxLayout(m_screenContainer);
        screenLayout->setContentsMargins(0, 0, 0, 0);

        m_mainRenderer = new Renderer(m_screenContainer);
        screenLayout->addWidget(m_mainRenderer, 1);
        m_videoAreaLayout->addWidget(m_screenContainer, 1);

        // 右侧摄像头竖列（168px）
        m_cameraScroll = new QScrollArea(ui->wdg_videoArea);
        m_cameraScroll->setVisible(true);
        m_cameraScroll->setWidgetResizable(true);
        m_cameraScroll->setFrameShape(QFrame::NoFrame);
        m_cameraScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_cameraScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        m_cameraScroll->setStyleSheet(
            "QScrollArea { border: none; border-left: 1px solid #2D2D44; padding: 0px; background: #1E1E32; }"
            "QScrollArea > QWidget { padding: 0px; margin: 0px; background: #1E1E32; }");
        m_cameraScroll->setFixedWidth(CAMERA_STRIP_WIDTH);
        m_videoAreaLayout->addWidget(m_cameraScroll);

        m_cardContainer = new QWidget(m_cameraScroll);
        m_cardContainer->setStyleSheet("background: #1E1E32;");
        m_cardLayout = new QVBoxLayout(m_cardContainer);
        m_cardLayout->setContentsMargins(8, 8, 8, 8);
        m_cardLayout->setSpacing(8);
        m_cardLayout->setAlignment(Qt::AlignTop | Qt::AlignHCenter);
        m_cameraScroll->setWidget(m_cardContainer);
    }

    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/";
    QDir().mkpath(recordsDir);

    ui->wdg_videoArea->setVisible(true);
    if (ui->pb_endMeeting) ui->pb_endMeeting->setVisible(m_isCreator);
    m_timer->start(1000);
}

void MeetingDialog::resetControlButtons()
{
    m_cameraOn = false;
    m_screenOn = false;
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    m_selfMuted = true;
    m_recording = false;

    ui->pb_microphone->setEnabled(true);
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_microphone->setStyleSheet(kBtnNeutral);

    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_camera->setStyleSheet(kBtnNeutral);

    ui->pb_screenShare->setEnabled(true);
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->pb_screenShare->setStyleSheet(kBtnNeutral);

    ui->lb_recordTimer->setText("");
    ui->pb_record->setText(QString::fromUtf8("开始录制"));
    ui->pb_record->setStyleSheet(kBtnNeutral);
}

// =========================================================================
// 音视频与录制按钮交互（只更新 UI 并发出意图信号给 Kernel/MediaSession）
// =========================================================================

void MeetingDialog::slot_handleAudio()
{
    if (m_mutedByHost) return;

    m_selfMuted = !m_selfMuted;
    if (m_selfMuted) {
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        ui->pb_microphone->setStyleSheet(kBtnNeutral);
    } else {
        ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
        ui->pb_microphone->setStyleSheet(kBtnActive);
    }
    Q_EMIT sig_micMutedChanged(m_selfMuted);
}

void MeetingDialog::slot_handleCamera()
{
    if (m_cameraOn) {
        m_cameraOn = false;
        destroyLocalCard();
        ui->pb_camera->setText(QString::fromUtf8("摄像头"));
        ui->pb_camera->setStyleSheet(kBtnNeutral);
        Q_EMIT sig_cameraToggleRequested(false);
    } else {
        m_cameraOn = true;
        createLocalCard();
        ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));
        ui->pb_camera->setStyleSheet(kBtnActive);
        Q_EMIT sig_cameraToggleRequested(true);
    }
}

void MeetingDialog::onCameraStartFailed()
{
    m_cameraOn = false;
    destroyLocalCard();
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_camera->setStyleSheet(kBtnNeutral);
    appendSystemMsg(QString::fromUtf8("未检测到可用摄像头，请检查系统权限"));
}

void MeetingDialog::slot_handleScreen()
{
    if (!m_screenOn && m_hasRemoteScreen) {
        QString msg = m_remoteScreenSharerName.isEmpty()
            ? QString::fromUtf8("远端正在共享屏幕")
            : QString::fromUtf8("%1 正在共享屏幕").arg(m_remoteScreenSharerName);
        appendSystemMsg(msg);
        return;
    }

    if (m_screenOn) {
        m_screenOn = false;
        if (m_mainRenderer) m_mainRenderer->slot_clear();
        updateScreenLayout();
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(kBtnNeutral);
        Q_EMIT sig_screenToggleRequested(false);
    } else {
        m_screenOn = true;
        updateScreenLayout();
        ui->pb_screenShare->setText(QString::fromUtf8("停止共享"));
        ui->pb_screenShare->setStyleSheet(kBtnPrimary);
        Q_EMIT sig_screenToggleRequested(true);
    }
}

void MeetingDialog::on_pb_record_clicked()
{
    if (m_recording) {
        m_recording = false;
        m_recordTimer->stop();
        ui->lb_recordTimer->setText("");
        ui->pb_record->setText(QString::fromUtf8("开始录制"));
        ui->pb_record->setStyleSheet(kBtnNeutral);
        Q_EMIT sig_recordToggleRequested(false, QString());
    } else {
        QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        QString filePath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                           + "/records/recording_" + timestamp + ".mp4";
        m_recording = true;
        m_recordSec = 0;
        m_recordTimer->start(1000);
        ui->pb_record->setText(QString::fromUtf8("停止录制"));
        ui->pb_record->setStyleSheet(kBtnDanger);
        Q_EMIT sig_recordToggleRequested(true, filePath);
    }
}

void MeetingDialog::on_pb_playRecording_clicked()
{
    QString recordsDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                         + "/records/";
    RecordingFilesDialog dlg(recordsDir, this);
    dlg.exec();
}

void MeetingDialog::onRecordingStarted()
{
    appendSystemMsg(QString::fromUtf8("开始录制"));
}

void MeetingDialog::onRecordingStopped()
{
    m_recording = false;
    m_recordTimer->stop();
    ui->lb_recordTimer->setText("");
    ui->pb_record->setText(QString::fromUtf8("开始录制"));
    ui->pb_record->setStyleSheet(kBtnNeutral);
    appendSystemMsg(QString::fromUtf8("录制已停止"));
}

// =========================================================================
// 媒体画面渲染回调（来自 MediaSession）
// =========================================================================

void MeetingDialog::onLocalCameraFrame(const QImage& image)
{
    if (m_localCard.renderer) {
        m_localCard.renderer->slot_setFrame(
            Renderer::fromQImage(image), image.width(), image.height());
    }
}

void MeetingDialog::onRemoteCameraFrame(int userId, const YuvFrame& yuv, int width, int height)
{
    auto it = m_remoteCards.find(userId);
    if (it == m_remoteCards.end()) {
        CameraCard card = createCameraCard(memberName(userId), false);
        addCardToLayout(card.widget);
        it = m_remoteCards.emplace(userId, card).first;
    }
    if (it->second.renderer) {
        it->second.renderer->slot_setFrame(yuv, width, height);
    }
}

void MeetingDialog::onRemoteCameraRemoved(int userId)
{
    auto it = m_remoteCards.find(userId);
    if (it != m_remoteCards.end()) {
        if (it->second.widget) {
            removeCardFromLayout(it->second.widget);
        }
        m_remoteCards.erase(it);
    }
    if (m_remoteCards.empty() && m_galleryContainer) {
        m_galleryContainer->setVisible(false);
    }
    if (!m_hasRemoteScreen && !m_screenOn && m_remoteCards.empty() && m_mainRenderer) {
        m_mainRenderer->slot_clear();
    }
}

void MeetingDialog::onScreenFrame(const YuvFrame& yuv, int width, int height)
{
    if (m_mainRenderer) {
        m_mainRenderer->slot_setFrame(yuv, width, height);
    }
}

void MeetingDialog::onRemoteScreenStarted(const QString& sharerName)
{
    m_hasRemoteScreen = true;
    m_remoteScreenSharerName = sharerName;
    updateScreenLayout();

    const QString label = sharerName.isEmpty() ? QString::fromUtf8("远端") : sharerName;
    ui->pb_screenShare->setEnabled(false);
    ui->pb_screenShare->setText(QString::fromUtf8("%1 正在共享").arg(label));
    ui->pb_screenShare->setStyleSheet(kBtnNeutral);
}

void MeetingDialog::onRemoteScreenStopped()
{
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    if (m_mainRenderer) m_mainRenderer->slot_clear();

    if (!m_screenOn) {
        ui->pb_screenShare->setEnabled(true);
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(kBtnNeutral);
    }
    updateScreenLayout();
}

void MeetingDialog::onLocalScreenStopped()
{
    m_screenOn = false;
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->pb_screenShare->setStyleSheet(kBtnNeutral);
    updateScreenLayout();
}

// =========================================================================
// 会议控制、聊天与计时器
// =========================================================================

void MeetingDialog::on_pb_send_clicked()
{
    QString text = ui->le_input->text().trimmed();
    if (text.isEmpty()) return;
    ui->le_input->clear();
    Q_EMIT sig_meetingChat(text);
}

void MeetingDialog::closeEvent(QCloseEvent* event)
{
    event->ignore();
    QTimer::singleShot(0, this, [this]() {
        if (m_isCreator) {
            if (m_memberItems.size() <= 1) {
                on_pb_endMeeting_clicked();
                return;
            }
            QMessageBox box(this);
            box.setIcon(QMessageBox::Question);
            box.setWindowTitle(QString::fromUtf8("离开或结束会议"));
            box.setText(QString::fromUtf8("你是当前会议的主持人，请选择操作："));
            QPushButton* endBtn = box.addButton(QString::fromUtf8("结束全员会议"), QMessageBox::AcceptRole);
            QPushButton* leaveBtn = box.addButton(QString::fromUtf8("仅自己离开"), QMessageBox::ActionRole);
            box.addButton(QString::fromUtf8("取消"), QMessageBox::RejectRole);
            box.setDefaultButton(endBtn);
            box.exec();
            if (box.clickedButton() == endBtn) {
                on_pb_endMeeting_clicked();
            } else if (box.clickedButton() == leaveBtn) {
                on_pb_exit_clicked();
            }
        } else {
            on_pb_exit_clicked();
        }
    });
}

void MeetingDialog::on_pb_exit_clicked()
{
    m_timer->stop();
    m_recordTimer->stop();
    Q_EMIT sig_meetingExit();
}

void MeetingDialog::on_pb_endMeeting_clicked()
{
    m_timer->stop();
    m_recordTimer->stop();
    Q_EMIT sig_meetingEnd();
}

void MeetingDialog::on_pb_copy_clicked()
{
    QApplication::clipboard()->setText(QString::number(m_meetingId));
    ui->pb_copy->setText(QString::fromUtf8("已复制"));
    QTimer::singleShot(2000, this, [this]() { ui->pb_copy->setText(QString::fromUtf8("复制")); });
}

void MeetingDialog::slot_timerTick()
{
    m_elapsedSec++;
    ui->lb_timer->setText(QString("%1:%2")
        .arg(m_elapsedSec / 60, 2, 10, QChar('0'))
        .arg(m_elapsedSec % 60, 2, 10, QChar('0')));
}

void MeetingDialog::slot_recordTimerTick()
{
    m_recordSec++;
    ui->lb_recordTimer->setText(QString("%1:%2:%3")
        .arg(m_recordSec / 3600, 2, 10, QChar('0'))
        .arg((m_recordSec % 3600) / 60, 2, 10, QChar('0'))
        .arg(m_recordSec % 60, 2, 10, QChar('0')));
}

// =========================================================================
// 成员列表与右键管理
// =========================================================================

void MeetingDialog::slot_memberListContextMenu(const QPoint& pos)
{
    QListWidgetItem* item = ui->lw_memberList->itemAt(pos);
    if (!item || !m_isCreator) return;

    int userId = -1;
    for (const auto& pair : m_memberItems) {
        if (pair.second == item) {
            userId = pair.first;
            break;
        }
    }
    if (userId == -1) return;
    if (m_memberIsCreator.count(userId) && m_memberIsCreator[userId]) return;

    m_selectedMemberId = userId;

    QMenu menu(this);
    QAction* kickAction = menu.addAction(QString::fromUtf8("踢出会议"));
    connect(kickAction, &QAction::triggered, this, &MeetingDialog::slot_kickAction);

    const bool isMuted = m_mutedUsers.count(userId) > 0;
    QAction* muteAction = menu.addAction(isMuted
        ? QString::fromUtf8("解除禁言") : QString::fromUtf8("禁言"));
    connect(muteAction, &QAction::triggered, this, &MeetingDialog::slot_muteAction);

    menu.exec(ui->lw_memberList->viewport()->mapToGlobal(pos));
}

void MeetingDialog::slot_kickAction()
{
    if (m_selectedMemberId == 0) return;
    Q_EMIT sig_kickMember(m_meetingId, m_selectedMemberId);
    m_selectedMemberId = 0;
}

void MeetingDialog::slot_muteAction()
{
    if (m_selectedMemberId == 0) return;
    const bool isMuted = m_mutedUsers.count(m_selectedMemberId) > 0;
    Q_EMIT sig_muteMember(m_meetingId, m_selectedMemberId, isMuted ? 0 : 1);
    m_selectedMemberId = 0;
}

void MeetingDialog::addMember(int userId, QString userName, bool isCreator)
{
    if (m_memberItems.count(userId) > 0) return;

    QListWidgetItem* item = new QListWidgetItem(ui->lw_memberList);
    item->setSizeHint(QSize(0, 38));

    QWidget* memberWidget = new QWidget();
    memberWidget->setStyleSheet("background: transparent;");
    QHBoxLayout* innerLayout = new QHBoxLayout(memberWidget);
    innerLayout->setContentsMargins(8, 2, 8, 2);
    innerLayout->setSpacing(10);

    QLabel* avatar = new QLabel(memberWidget);
    avatar->setFixedSize(26, 26);
    avatar->setAlignment(Qt::AlignCenter);
    QString firstChar = userName.isEmpty() ? QString("?") : QString(userName.at(0)).toUpper();
    avatar->setText(firstChar);
    avatar->setStyleSheet(isCreator
        ? "background: #F59E0B; color: #FFFFFF; border-radius: 13px; font-size: 12px; font-weight: bold;"
        : "background: #1677FF; color: #FFFFFF; border-radius: 13px; font-size: 12px; font-weight: bold;");

    QLabel* nameLabel = new QLabel(userName, memberWidget);
    nameLabel->setObjectName(QStringLiteral("memberNameLabel"));
    nameLabel->setStyleSheet("font-size: 13px; color: #222222; background: transparent;");

    innerLayout->addWidget(avatar);
    innerLayout->addWidget(nameLabel);
    innerLayout->addStretch();

    if (isCreator) {
        QLabel* hostBadge = new QLabel(QString::fromUtf8("主持人"), memberWidget);
        hostBadge->setStyleSheet(
            "background: #FEF3C7; color: #B45309; border-radius: 4px; padding: 2px 6px; font-size: 11px;");
        innerLayout->addWidget(hostBadge);
    }

    ui->lw_memberList->setItemWidget(item, memberWidget);
    m_memberItems[userId] = item;
    m_memberIsCreator[userId] = isCreator;
}

void MeetingDialog::removeMember(int userId)
{
    auto it = m_memberItems.find(userId);
    if (it != m_memberItems.end()) {
        int row = ui->lw_memberList->row(it->second);
        ui->lw_memberList->takeItem(row);
        delete it->second;
        m_memberItems.erase(it);
    }
    m_memberIsCreator.erase(userId);
    m_mutedUsers.erase(userId);
    onRemoteCameraRemoved(userId);
}

QString MeetingDialog::memberName(int userId) const
{
    auto it = m_memberItems.find(userId);
    if (it != m_memberItems.end()) {
        QWidget* w = ui->lw_memberList->itemWidget(it->second);
        if (w) {
            if (QLabel* label = w->findChild<QLabel*>(QStringLiteral("memberNameLabel"))) {
                QString text = label->text();
                text.remove(QString::fromUtf8(" (已禁言)"));
                if (!text.isEmpty()) return text;
            }
        }
    }
    return QString::fromUtf8("User%1").arg(userId);
}

void MeetingDialog::setMemberMuted(int userId, bool muted)
{
    if (muted) m_mutedUsers.insert(userId);
    else       m_mutedUsers.erase(userId);

    auto it = m_memberItems.find(userId);
    if (it == m_memberItems.end()) return;
    QWidget* w = ui->lw_memberList->itemWidget(it->second);
    if (!w) return;

    if (QLabel* label = w->findChild<QLabel*>(QStringLiteral("memberNameLabel"))) {
        QString text = label->text();
        const QString suffix = QString::fromUtf8(" (已禁言)");
        if (muted && !text.endsWith(suffix)) {
            label->setText(text + suffix);
            label->setStyleSheet("font-size: 13px; color: #999999; background: transparent;");
        } else if (!muted && text.endsWith(suffix)) {
            text.chop(suffix.length());
            label->setText(text);
            label->setStyleSheet("font-size: 13px; color: #222222; background: transparent;");
        }
    }
}

void MeetingDialog::setMutedByHost(bool muted)
{
    m_mutedByHost = muted;
    if (muted) {
        m_selfMuted = true;
        ui->pb_microphone->setText(QString::fromUtf8("麦克风(已被禁言)"));
        ui->pb_microphone->setStyleSheet(kBtnNeutral);
        ui->pb_microphone->setEnabled(false);
        ui->le_input->setEnabled(false);
        ui->le_input->setPlaceholderText(QString::fromUtf8("已被主持人禁言"));
        ui->pb_send->setEnabled(false);
    } else {
        ui->pb_microphone->setEnabled(true);
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        ui->pb_microphone->setStyleSheet(kBtnNeutral);
        ui->le_input->setEnabled(true);
        ui->le_input->setPlaceholderText(QString::fromUtf8("输入消息..."));
        ui->pb_send->setEnabled(true);
    }
}

// =========================================================================
// 消息展示
// =========================================================================

void MeetingDialog::appendSystemMsg(QString msg)
{
    QTextCursor cursor = ui->tb_messages->textCursor();
    cursor.movePosition(QTextCursor::End);

    bool isEmpty = ui->tb_messages->document()->isEmpty();

    QTextBlockFormat blockFmt;
    blockFmt.setAlignment(Qt::AlignCenter);
    blockFmt.setTopMargin(4);
    blockFmt.setBottomMargin(4);
    blockFmt.setLineHeight(150, QTextBlockFormat::ProportionalHeight);

    QTextCharFormat charFmt;
    charFmt.setForeground(QColor("#999999"));
    QFont sysFont = ui->tb_messages->font();
    sysFont.setPixelSize(12);
    charFmt.setFont(sysFont);

    if (!isEmpty) cursor.insertBlock(blockFmt, charFmt);
    else { cursor.setBlockFormat(blockFmt); cursor.setCharFormat(charFmt); }

    cursor.insertText(msg, charFmt);

    if (QScrollBar* sb = ui->tb_messages->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
}

void MeetingDialog::appendChatMsg(int userId, QString userName, QString content)
{
    Q_UNUSED(userId);
    QTextCursor cursor = ui->tb_messages->textCursor();
    cursor.movePosition(QTextCursor::End);

    bool isEmpty = ui->tb_messages->document()->isEmpty();

    QTextBlockFormat blockFmt;
    blockFmt.setAlignment(Qt::AlignLeft);
    blockFmt.setTopMargin(4);
    blockFmt.setBottomMargin(4);
    blockFmt.setLineHeight(155, QTextBlockFormat::ProportionalHeight);

    QTextCharFormat nameFmt;
    nameFmt.setForeground(QColor("#1677FF"));
    nameFmt.setFontWeight(QFont::DemiBold);

    QTextCharFormat defaultFmt;
    defaultFmt.setForeground(QColor("#222222"));

    if (!isEmpty) cursor.insertBlock(blockFmt, defaultFmt);
    else { cursor.setBlockFormat(blockFmt); cursor.setCharFormat(defaultFmt); }

    cursor.insertText(userName, nameFmt);
    cursor.insertText(": " + content, defaultFmt);

    if (QScrollBar* sb = ui->tb_messages->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
}

// =========================================================================
// 卡片与画廊布局管理
// =========================================================================

CameraCard MeetingDialog::createCameraCard(const QString& title, bool mirror)
{
    CameraCard card;
    card.widget = new QWidget(m_cardContainer);
    card.widget->setFixedSize(LOCAL_CARD_WIDTH, LOCAL_CARD_HEIGHT);
    card.widget->setStyleSheet("background: #2A2A3E; border-radius: 8px;");
    QVBoxLayout* cardLayout = new QVBoxLayout(card.widget);
    cardLayout->setContentsMargins(0, 0, 0, 0);
    cardLayout->setSpacing(0);

    card.renderer = new Renderer(card.widget);
    card.renderer->setMirror(mirror);
    card.renderer->setSrgbToDisplayP3(true);
    cardLayout->addWidget(card.renderer, 1);

    QLabel* nameLabel = new QLabel(title, card.widget);
    nameLabel->setFixedHeight(22);
    nameLabel->setAlignment(Qt::AlignCenter);
    nameLabel->setStyleSheet("font-size: 12px; color: #D4D7E0; background: transparent;");
    cardLayout->addWidget(nameLabel);

    return card;
}

void MeetingDialog::createLocalCard()
{
    if (m_localCard.widget) return;
    m_localCard = createCameraCard(QString::fromUtf8("我"), true);
    m_cardLayout->addWidget(m_localCard.widget);
}

void MeetingDialog::destroyLocalCard()
{
    if (!m_localCard.widget) return;
    removeCardFromLayout(m_localCard.widget);
    m_localCard = {};
}

void MeetingDialog::removeAllRemoteCards()
{
    for (auto& kv : m_remoteCards) {
        if (kv.second.widget) {
            removeCardFromLayout(kv.second.widget);
        }
    }
    m_remoteCards.clear();
    if (m_galleryContainer) {
        m_galleryContainer->setVisible(false);
    }
}

void MeetingDialog::addCardToLayout(QWidget* card)
{
    if (m_galleryMode) {
        const int idx = m_galleryLayout->count();
        m_galleryLayout->addWidget(card, idx / 3, idx % 3, Qt::AlignCenter);
        m_galleryContainer->setVisible(true);
    } else {
        m_cardLayout->addWidget(card);
    }
}

void MeetingDialog::removeCardFromLayout(QWidget* card)
{
    for (int i = 0; i < m_cardLayout->count(); i++) {
        if (m_cardLayout->itemAt(i)->widget() == card) {
            delete m_cardLayout->takeAt(i);
            card->deleteLater();
            return;
        }
    }
    if (m_galleryLayout) {
        for (int i = 0; i < m_galleryLayout->count(); i++) {
            if (m_galleryLayout->itemAt(i)->widget() == card) {
                delete m_galleryLayout->takeAt(i);
                card->deleteLater();
                return;
            }
        }
    }
    card->deleteLater();
}

void MeetingDialog::updateScreenLayout()
{
    const bool screenActive = m_screenOn || m_hasRemoteScreen;
    if (screenActive && m_galleryMode) {
        switchToMainViewMode();
    } else if (!screenActive && !m_galleryMode) {
        switchToGalleryMode();
    }
}

void MeetingDialog::switchToGalleryMode()
{
    if (m_galleryMode) return;
    m_galleryMode = true;
    int idx = 0;
    for (auto& kv : m_remoteCards) {
        if (kv.second.widget) {
            m_cardLayout->removeWidget(kv.second.widget);
            m_galleryLayout->addWidget(kv.second.widget, idx / 3, idx % 3, Qt::AlignCenter);
            ++idx;
        }
    }
    m_galleryContainer->setVisible(!m_remoteCards.empty());
}

void MeetingDialog::switchToMainViewMode()
{
    if (!m_galleryMode) return;
    m_galleryMode = false;
    for (auto& kv : m_remoteCards) {
        if (kv.second.widget) {
            m_galleryLayout->removeWidget(kv.second.widget);
            m_cardLayout->addWidget(kv.second.widget);
        }
    }
    m_galleryContainer->setVisible(false);
}
