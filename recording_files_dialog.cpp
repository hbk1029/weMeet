#include "recording_files_dialog.h"
#include "ui_recording_files_dialog.h"
#include <QHeaderView>
#include <QFileInfo>
#include <QDateTime>
#include <QDesktopServices>
#include <QUrl>
#include <QMessageBox>
#include <QMenu>
#include <QAction>
#include <QFile>
using namespace std;

RecordingFilesDialog::RecordingFilesDialog(const QString& recordsDir, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::RecordingFilesDialog)
    , m_recordsDir(recordsDir)
{
    ui->setupUi(this);

    // 表格列宽 + 行高 + 表头对齐
    ui->tw_files->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    ui->tw_files->setColumnWidth(1, 90);
    ui->tw_files->setColumnWidth(2, 150);
    ui->tw_files->verticalHeader()->setDefaultSectionSize(36);  // 统一行高
    ui->tw_files->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    // 信号连接
    connect(ui->tw_files, &QTableWidget::cellDoubleClicked, this,
            [this](int, int) { slot_playFile(); });
    connect(ui->tw_files, &QTableWidget::itemSelectionChanged, this, [this]() {
        bool hasSel = ui->tw_files->currentRow() >= 0;
        ui->pb_play->setEnabled(hasSel);
        ui->pb_delete->setEnabled(hasSel);
    });
    connect(ui->tw_files, &QTableWidget::customContextMenuRequested,
            this, &RecordingFilesDialog::slot_contextMenu);
    connect(ui->pb_play, &QPushButton::clicked, this, &RecordingFilesDialog::slot_playFile);
    connect(ui->pb_delete, &QPushButton::clicked, this, &RecordingFilesDialog::slot_deleteFile);
    connect(ui->pb_refresh, &QPushButton::clicked, this, &RecordingFilesDialog::slot_refresh);

    slot_refresh();
}

RecordingFilesDialog::~RecordingFilesDialog()
{
    delete ui;
}

void RecordingFilesDialog::slot_refresh()
{
    ui->tw_files->setRowCount(0);
    QDir dir(m_recordsDir);
    auto files = dir.entryInfoList({"*.mp4"}, QDir::Files, QDir::Time);

    if (files.isEmpty()) {
        ui->lb_info->setText(QString::fromUtf8("暂无录制文件"));
        return;
    }

    ui->lb_info->setText(QString::fromUtf8("共 %1 个录制文件").arg(files.size()));

    for (int i = 0; i < files.size(); ++i) {
        const auto& fi = files[i];
        ui->tw_files->insertRow(i);

        // 文件名
        auto* nameItem = new QTableWidgetItem(fi.fileName());
        nameItem->setData(Qt::UserRole, fi.filePath());
        nameItem->setToolTip(fi.fileName());
        nameItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        ui->tw_files->setItem(i, 0, nameItem);

        // 大小
        QString sizeStr;
        qint64 kb = fi.size() / 1024;
        if (kb < 1024)
            sizeStr = QString("%1 KB").arg(kb);
        else
            sizeStr = QString("%1 MB").arg(kb / 1024.0, 0, 'f', 1);
        auto* sizeItem = new QTableWidgetItem(sizeStr);
        sizeItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        ui->tw_files->setItem(i, 1, sizeItem);

        // 时间
        auto* timeItem = new QTableWidgetItem(
            fi.lastModified().toString("yyyy-MM-dd HH:mm:ss"));
        timeItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        ui->tw_files->setItem(i, 2, timeItem);
    }
}

void RecordingFilesDialog::slot_playFile()
{
    int row = ui->tw_files->currentRow();
    if (row < 0) return;
    QString path = ui->tw_files->item(row, 0)->data(Qt::UserRole).toString();
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void RecordingFilesDialog::slot_deleteFile()
{
    int row = ui->tw_files->currentRow();
    if (row < 0) return;

    QString path = ui->tw_files->item(row, 0)->data(Qt::UserRole).toString();
    QFileInfo fi(path);

    auto btn = QMessageBox::question(this,
        QString::fromUtf8("确认删除"),
        QString::fromUtf8("确定要删除 %1 吗？\n此操作不可恢复。").arg(fi.fileName()),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);

    if (btn == QMessageBox::Yes) {
        QFile::remove(path);
        slot_refresh();
    }
}

void RecordingFilesDialog::slot_contextMenu(const QPoint& pos)
{
    auto* item = ui->tw_files->itemAt(pos);
    if (!item) return;

    ui->tw_files->selectRow(item->row());

    QMenu menu(this);
    menu.setStyleSheet(
        "QMenu { background: white; border: 1px solid #E5E6EB; border-radius: 8px;"
        " padding: 4px; font-size: 13px; font-family: Microsoft YaHei; }"
        "QMenu::item { padding: 8px 24px; border-radius: 4px; }"
        "QMenu::item:selected { background: #F0F5FF; color: #1677FF; }");
    menu.addAction(QString::fromUtf8("播放"));
    menu.addAction(QString::fromUtf8("删除"));

    QAction* chosen = menu.exec(ui->tw_files->viewport()->mapToGlobal(pos));
    if (!chosen) return;
    if (menu.actions().indexOf(chosen) == 0)
        slot_playFile();
    else
        slot_deleteFile();
}
