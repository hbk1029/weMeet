#include "friend_request_list_dialog.h"
#include "ui_friend_request_list_dialog.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

FriendRequestListDialog::FriendRequestListDialog(QWidget* parent)
    : QDialog(parent), ui(new Ui::FriendRequestListDialog)
{
    ui->setupUi(this);
}

FriendRequestListDialog::~FriendRequestListDialog()
{
    delete ui;
}

void FriendRequestListDialog::setRequests(const QList<_STRU_FRIEND_REQUEST_ITEM>& requests)
{
    m_requests = requests;
    ui->lw_requests->clear();

    for (const auto& req : m_requests) {
        QListWidgetItem* item = new QListWidgetItem();
        item->setSizeHint(QSize(0, 68));
        ui->lw_requests->addItem(item);

        QWidget* w = new QWidget();
        w->setStyleSheet("background: transparent;");
        QHBoxLayout* row = new QHBoxLayout(w);
        row->setContentsMargins(14, 10, 14, 10);
        row->setSpacing(12);

        QLabel* avatar = new QLabel(QString::fromUtf8(req.fromName).left(1).toUpper());
        avatar->setFixedSize(40, 40);
        avatar->setAlignment(Qt::AlignCenter);
        avatar->setStyleSheet(
            "background: #1677FF; color: #FFFFFF; border-radius: 20px;"
            "font-size: 15px; font-weight: bold;");

        QLabel* nameLabel = new QLabel(QString::fromUtf8(req.fromName));
        nameLabel->setStyleSheet("font-size: 14px; font-weight: bold; color: #1D1D1F; background: transparent;");
        QLabel* hintLabel = new QLabel(QString::fromUtf8("请求添加你为好友"));
        hintLabel->setStyleSheet("font-size: 12px; color: #6B7280; background: transparent;");
        QVBoxLayout* textCol = new QVBoxLayout();
        textCol->setSpacing(2);
        textCol->addWidget(nameLabel);
        textCol->addWidget(hintLabel);

        QPushButton* acceptBtn = new QPushButton(QString::fromUtf8("同意"));
        acceptBtn->setCursor(Qt::PointingHandCursor);
        acceptBtn->setFixedSize(62, 32);
        acceptBtn->setStyleSheet(
            "QPushButton { background: #1677FF; color: #FFFFFF; border-radius: 7px; font-size: 13px; border: none; }"
            "QPushButton:hover { background: #3B8BFF; }");

        QPushButton* refuseBtn = new QPushButton(QString::fromUtf8("拒绝"));
        refuseBtn->setCursor(Qt::PointingHandCursor);
        refuseBtn->setFixedSize(62, 32);
        refuseBtn->setStyleSheet(
            "QPushButton { background: #F7F8FA; color: #4B5563; border: 1px solid #E2E6EE; border-radius: 7px; font-size: 13px; }"
            "QPushButton:hover { background: #FFF1F0; color: #DC2626; border-color: #FECACA; }");

        row->addWidget(avatar);
        row->addLayout(textCol);
        row->addStretch();
        row->addWidget(acceptBtn);
        row->addWidget(refuseBtn);

        ui->lw_requests->setItemWidget(item, w);

        int requestId = req.requestId;
        int fromId = req.fromId;
        QString fromName = QString::fromUtf8(req.fromName);

        connect(acceptBtn, &QPushButton::clicked, this, [this, requestId, fromId, fromName, item]() {
            Q_EMIT sig_acceptRequest(requestId, fromId, fromName);
            int rowIdx = ui->lw_requests->row(item);
            QListWidgetItem* taken = ui->lw_requests->takeItem(rowIdx);
            delete taken;
            if (ui->lw_requests->count() == 0) accept();
        });

        connect(refuseBtn, &QPushButton::clicked, this, [this, requestId, item]() {
            Q_EMIT sig_refuseRequest(requestId);
            int rowIdx = ui->lw_requests->row(item);
            QListWidgetItem* taken = ui->lw_requests->takeItem(rowIdx);
            delete taken;
            if (ui->lw_requests->count() == 0) reject();
        });
    }
}
