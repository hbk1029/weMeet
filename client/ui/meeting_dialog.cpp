#include "meeting_dialog.h"
#include "ui_meeting_dialog.h"
#include "meeting_member_list.h"
#include "meeting_video_view.h"
#include "recording_files_dialog.h"
#include "common/trace_log.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFont>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardPaths>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>

namespace {

constexpr const char* BTN_NEUTRAL =
    "QPushButton { background: #E5E6EB; color: #1D1D1F; border-radius: 8px; font-size: 13px;"
    "  border: none; padding: 0 18px; }"
    "QPushButton:hover { background: #D8DAE0; }"
    "QPushButton:disabled { background: #F2F3F5; color: #999999; }";

constexpr const char* BTN_ACTIVE =
    "QPushButton { background: #EBF3FF; color: #1677FF; border-radius: 8px; font-size: 13px; font-weight: bold;"
    "  border: 1px solid #BBD8FF; padding: 0 18px; }"
    "QPushButton:hover { background: #DCEBFF; }";

constexpr const char* BTN_PRIMARY =
    "QPushButton { background: #1677FF; color: #FFFFFF; border-radius: 8px; font-size: 13px; font-weight: bold;"
    "  border: none; padding: 0 18px; }"
    "QPushButton:hover { background: #4096FF; }";

constexpr const char* BTN_DANGER =
    "QPushButton { background: #FF4D4F; color: #FFFFFF; border-radius: 8px; font-size: 13px; font-weight: bold;"
    "  border: none; padding: 0 18px; }"
    "QPushButton:hover { background: #FF7875; }";

QString recordsDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/records/";
}

}  // namespace

MeetingDialog::MeetingDialog(QWidget* parent)
    : QWidget(parent)
    , ui(new Ui::MeetingDialog)
{
    ui->setupUi(this);

    auto* videoLayout = new QHBoxLayout(ui->wdg_videoArea);
    videoLayout->setContentsMargins(0, 0, 0, 0);
    videoLayout->setSpacing(0);
    m_videoView = new MeetingVideoView(ui->wdg_videoArea);
    videoLayout->addWidget(m_videoView, 1);

    m_memberList = new MeetingMemberList(ui->wdg_memberPanel);
    ui->vl_memberPanel->addWidget(m_memberList, 1);
    connect(m_memberList, &MeetingMemberList::sig_kickMember, this, [this](int userId) {
        Q_EMIT sig_kickMember(m_meetingId, userId);
    });
    connect(m_memberList, &MeetingMemberList::sig_muteMember, this, [this](int userId, bool muted) {
        Q_EMIT sig_muteMember(m_meetingId, userId, muted ? 1 : 0);
    });

    connect(ui->pb_microphone, &QPushButton::clicked, this, &MeetingDialog::slot_handleAudio);
    connect(ui->pb_camera, &QPushButton::clicked, this, &MeetingDialog::slot_handleCamera);
    connect(ui->pb_screenShare, &QPushButton::clicked, this, &MeetingDialog::slot_handleScreen);

    ui->pb_send->setAutoDefault(false);
    connect(ui->le_input, &QLineEdit::returnPressed, this, &MeetingDialog::on_pb_send_clicked);

    m_timer = new QTimer(this);
    connect(m_timer, &QTimer::timeout, this, &MeetingDialog::slot_timerTick);

    m_recordTimer = new QTimer(this);
    connect(m_recordTimer, &QTimer::timeout, this, &MeetingDialog::slot_recordTimerTick);
}

MeetingDialog::~MeetingDialog()
{
    delete ui;
}

// =========================================================================
// 会议信息与重连刷新
// =========================================================================

void MeetingDialog::setLocalUser(int userId, const QString& name)
{
    setWindowTitle(QString::fromUtf8("会议 - %1").arg(name));
    m_videoView->setLocalUserId(userId);
}

void MeetingDialog::setMeetingInfo(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));

    m_memberList->setHost(isCreator);
    m_memberList->clearMembers();
    m_videoView->clearAll();
    if (m_mutedByHost) {
        setMutedByHost(false);
    }

    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");
    ui->pb_endMeeting->setVisible(m_isCreator);
    QDir().mkpath(recordsDir());

    resetControlButtons();
    m_timer->start(1000);
}

void MeetingDialog::refreshForRejoin(int meetingId, bool isCreator)
{
    m_meetingId = meetingId;
    m_isCreator = isCreator;
    ui->lb_meetingId->setText(QString::number(meetingId));
    ui->pb_endMeeting->setVisible(m_isCreator);

    m_memberList->setHost(isCreator);
    m_memberList->clearMembers();
    m_videoView->clearRemoteCards();
    if (m_mutedByHost) {
        setMutedByHost(false);
    }

    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    if (!m_screenOn) {
        ui->pb_screenShare->setEnabled(true);
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(BTN_NEUTRAL);
    }
    m_videoView->setScreenActive(m_screenOn);

    ui->tb_messages->clear();
    m_elapsedSec = 0;
    ui->lb_timer->setText("00:00");
    TRACE("REJOIN UI refreshed meetingId=%d isCreator=%d", meetingId, isCreator);
}

void MeetingDialog::resetControlButtons()
{
    m_cameraOn = false;
    m_screenOn = false;
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    m_selfMuted = true;

    ui->pb_microphone->setEnabled(true);
    ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
    ui->pb_microphone->setStyleSheet(BTN_NEUTRAL);

    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_camera->setStyleSheet(BTN_NEUTRAL);

    ui->pb_screenShare->setEnabled(true);
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->pb_screenShare->setStyleSheet(BTN_NEUTRAL);

    resetRecordButton();
}

void MeetingDialog::resetRecordButton()
{
    m_recording = false;
    m_recordTimer->stop();
    ui->lb_recordTimer->setText("");
    ui->pb_record->setText(QString::fromUtf8("开始录制"));
    ui->pb_record->setStyleSheet(BTN_NEUTRAL);
}

// =========================================================================
// 音视频与录制按钮交互（只更新 UI 并发出意图信号给 MeetingManager/MediaSession）
// =========================================================================

void MeetingDialog::slot_handleAudio()
{
    if (m_mutedByHost) return;

    m_selfMuted = !m_selfMuted;
    if (m_selfMuted) {
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        ui->pb_microphone->setStyleSheet(BTN_NEUTRAL);
    } else {
        ui->pb_microphone->setText(QString::fromUtf8("关闭麦克风"));
        ui->pb_microphone->setStyleSheet(BTN_ACTIVE);
    }
    Q_EMIT sig_micMutedChanged(m_selfMuted);
}

void MeetingDialog::slot_handleCamera()
{
    if (m_cameraOn) {
        m_cameraOn = false;
        m_videoView->stopLocalCamera();
        ui->pb_camera->setText(QString::fromUtf8("摄像头"));
        ui->pb_camera->setStyleSheet(BTN_NEUTRAL);
        Q_EMIT sig_cameraToggleRequested(false);
    } else {
        m_cameraOn = true;
        m_videoView->startLocalCamera();
        ui->pb_camera->setText(QString::fromUtf8("关闭摄像头"));
        ui->pb_camera->setStyleSheet(BTN_ACTIVE);
        Q_EMIT sig_cameraToggleRequested(true);
    }
}

void MeetingDialog::onCameraStartFailed()
{
    m_cameraOn = false;
    m_videoView->stopLocalCamera();
    ui->pb_camera->setText(QString::fromUtf8("摄像头"));
    ui->pb_camera->setStyleSheet(BTN_NEUTRAL);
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
        m_videoView->setScreenActive(m_hasRemoteScreen);
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(BTN_NEUTRAL);
        Q_EMIT sig_screenToggleRequested(false);
    } else {
        m_screenOn = true;
        m_videoView->setScreenActive(true);
        ui->pb_screenShare->setText(QString::fromUtf8("停止共享"));
        ui->pb_screenShare->setStyleSheet(BTN_PRIMARY);
        Q_EMIT sig_screenToggleRequested(true);
    }
}

void MeetingDialog::on_pb_record_clicked()
{
    if (m_recording) {
        resetRecordButton();
        Q_EMIT sig_recordToggleRequested(false, QString());
    } else {
        const QString timestamp = QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss");
        const QString filePath = recordsDir() + "recording_" + timestamp + ".mp4";
        m_recording = true;
        m_recordSec = 0;
        m_recordTimer->start(1000);
        ui->pb_record->setText(QString::fromUtf8("停止录制"));
        ui->pb_record->setStyleSheet(BTN_DANGER);
        Q_EMIT sig_recordToggleRequested(true, filePath);
    }
}

void MeetingDialog::on_pb_playRecording_clicked()
{
    RecordingFilesDialog dlg(recordsDir(), this);
    dlg.exec();
}

void MeetingDialog::onRecordingStarted()
{
    appendSystemMsg(QString::fromUtf8("开始录制"));
}

void MeetingDialog::onRecordingStopped()
{
    resetRecordButton();
    appendSystemMsg(QString::fromUtf8("录制已停止"));
}

// =========================================================================
// 媒体画面渲染回调（来自 MediaSession）
// =========================================================================

void MeetingDialog::onLocalCameraFrame(const QImage& image)
{
    m_videoView->updateLocalCameraFrame(image);
}

void MeetingDialog::onRemoteCameraFrame(int userId, const YuvFrame& yuv, int width, int height)
{
    m_videoView->updateRemoteCameraFrame(userId, yuv, width, height);
}

void MeetingDialog::onRemoteCameraRemoved(int userId)
{
    m_videoView->stopRemoteCamera(userId);
}

void MeetingDialog::onScreenFrame(const YuvFrame& yuv, int width, int height)
{
    m_videoView->updateScreenFrame(yuv, width, height);
}

void MeetingDialog::onRemoteScreenStarted(const QString& sharerName)
{
    m_hasRemoteScreen = true;
    m_remoteScreenSharerName = sharerName;
    m_videoView->setScreenActive(true);

    const QString label = sharerName.isEmpty() ? QString::fromUtf8("远端") : sharerName;
    ui->pb_screenShare->setEnabled(false);
    ui->pb_screenShare->setText(QString::fromUtf8("%1 正在共享").arg(label));
    ui->pb_screenShare->setStyleSheet(BTN_NEUTRAL);
}

void MeetingDialog::onRemoteScreenStopped()
{
    m_hasRemoteScreen = false;
    m_remoteScreenSharerName.clear();
    if (!m_screenOn) {
        ui->pb_screenShare->setEnabled(true);
        ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
        ui->pb_screenShare->setStyleSheet(BTN_NEUTRAL);
    }
    m_videoView->setScreenActive(m_screenOn);
}

void MeetingDialog::onLocalScreenStopped()
{
    m_screenOn = false;
    ui->pb_screenShare->setText(QString::fromUtf8("屏幕共享"));
    ui->pb_screenShare->setStyleSheet(BTN_NEUTRAL);
    m_videoView->setScreenActive(m_hasRemoteScreen);
}

// =========================================================================
// 成员与禁言状态
// =========================================================================

void MeetingDialog::addMember(int userId, QString userName, bool isCreator)
{
    m_memberList->addMember(userId, userName, isCreator);
    m_videoView->addMemberCard(userId, userName, isCreator);
}

void MeetingDialog::removeMember(int userId)
{
    m_memberList->removeMember(userId);
    m_videoView->removeMemberCard(userId);
}

void MeetingDialog::setMemberMuted(int userId, bool muted)
{
    m_memberList->setMemberMuted(userId, muted);
}

void MeetingDialog::setMutedByHost(bool muted)
{
    m_mutedByHost = muted;
    if (muted) {
        m_selfMuted = true;
        ui->pb_microphone->setText(QString::fromUtf8("麦克风(已被禁言)"));
        ui->pb_microphone->setStyleSheet(BTN_NEUTRAL);
        ui->pb_microphone->setEnabled(false);
        ui->le_input->setEnabled(false);
        ui->le_input->setPlaceholderText(QString::fromUtf8("已被主持人禁言"));
        ui->pb_send->setEnabled(false);
    } else {
        ui->pb_microphone->setEnabled(true);
        ui->pb_microphone->setText(QString::fromUtf8("麦克风"));
        ui->pb_microphone->setStyleSheet(BTN_NEUTRAL);
        ui->le_input->setEnabled(true);
        ui->le_input->setPlaceholderText(QString::fromUtf8("输入消息..."));
        ui->pb_send->setEnabled(true);
    }
}

// =========================================================================
// 会议控制、消息展示与计时器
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
            if (m_memberList->memberCount() <= 1) {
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

void MeetingDialog::appendSystemMsg(QString msg)
{
    QTextCursor cursor = ui->tb_messages->textCursor();
    cursor.movePosition(QTextCursor::End);

    const bool isEmpty = ui->tb_messages->document()->isEmpty();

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
    scrollMessagesToBottom();
}

void MeetingDialog::appendChatMsg(QString userName, QString content)
{
    QTextCursor cursor = ui->tb_messages->textCursor();
    cursor.movePosition(QTextCursor::End);

    const bool isEmpty = ui->tb_messages->document()->isEmpty();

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
    scrollMessagesToBottom();
}

void MeetingDialog::scrollMessagesToBottom()
{
    if (QScrollBar* sb = ui->tb_messages->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
}
