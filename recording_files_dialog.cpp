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
#include <QDir>
using namespace std;

RecordingFilesDialog::RecordingFilesDialog(const QString& recordsDir, QWidget* parent)
    : QDialog(parent)
    , ui(new Ui::RecordingFilesDialog)
    , m_recordsDir(recordsDir)
{
    ui->setupUi(this);

    // ---- 表格设置 ----
    ui->tw_files->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    ui->tw_files->setColumnWidth(1, 90);
    ui->tw_files->setColumnWidth(2, 150);
    ui->tw_files->verticalHeader()->setDefaultSectionSize(36);
    ui->tw_files->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);

    // ---- 按钮 ----
    connect(ui->pb_play, &QPushButton::clicked, this, &RecordingFilesDialog::slot_play);
    connect(ui->pb_delete, &QPushButton::clicked, this, &RecordingFilesDialog::slot_remove);
    connect(ui->pb_refresh, &QPushButton::clicked, this, &RecordingFilesDialog::slot_refresh);

    // ---- 全选 ----
    connect(ui->cb_selectAll, &QCheckBox::clicked, this, [this](bool checked) {
        checked ? ui->tw_files->selectAll() : ui->tw_files->clearSelection();
    });

    // ---- 双击 → 播放 ----
    connect(ui->tw_files, &QTableWidget::cellDoubleClicked, this, [this](int, int) { slot_play(); });

    // ---- 选择变化 → 按钮状态 ----
    connect(ui->tw_files, &QTableWidget::itemSelectionChanged, this, [this]() {
        int n = selectRows().size();
        bool hasSel = n > 0;
        ui->pb_play->setEnabled(n == 1);
        ui->pb_delete->setEnabled(hasSel);
        ui->pb_delete->setText(hasSel && n > 1
            ? QString::fromUtf8("删除 (%1)").arg(n)
            : QString::fromUtf8("删除"));
    });

    // ---- 右键菜单 ----
    connect(ui->tw_files, &QTableWidget::customContextMenuRequested,
            this, &RecordingFilesDialog::slot_showMenu);

    slot_refresh();
}

RecordingFilesDialog::~RecordingFilesDialog()
{
    delete ui;
}

// =========================================================================
// 获取选中行（统一入口，拒绝 for 循环遍历）
// =========================================================================

QList<QModelIndex> RecordingFilesDialog::selectRows() const
{
    return ui->tw_files->selectionModel()->selectedRows();
}

// =========================================================================
// 刷新：清空表格 → 扫描目录 → 逐行填充
// =========================================================================

void RecordingFilesDialog::slot_refresh()
{
    ui->tw_files->setRowCount(0);

    QDir dir(m_recordsDir);
    auto files = dir.entryInfoList({"*.mp4"}, QDir::Files, QDir::Time);

    if (files.isEmpty()) {
        ui->lb_info->setText(QString::fromUtf8("暂无录制文件"));
        ui->cb_selectAll->setEnabled(false);
        return;
    }

    ui->cb_selectAll->setEnabled(true);
    ui->cb_selectAll->setCheckState(Qt::Unchecked);
    ui->lb_info->setText(QString::fromUtf8("共 %1 个录制文件").arg(files.size()));

    for (int i = 0; i < files.size(); ++i) {
        const auto& fi = files[i];
        ui->tw_files->insertRow(i);

        auto* nameItem = new QTableWidgetItem(fi.fileName());
        nameItem->setData(Qt::UserRole, fi.filePath());
        nameItem->setToolTip(fi.fileName());
        nameItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        ui->tw_files->setItem(i, 0, nameItem);

        qint64 kb = fi.size() / 1024;
        QString sizeStr = kb < 1024
            ? QString("%1 KB").arg(kb)
            : QString("%1 MB").arg(kb / 1024.0, 0, 'f', 1);
        auto* sizeItem = new QTableWidgetItem(sizeStr);
        sizeItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        ui->tw_files->setItem(i, 1, sizeItem);

        auto* timeItem = new QTableWidgetItem(
            fi.lastModified().toString("yyyy-MM-dd HH:mm:ss"));
        timeItem->setTextAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        ui->tw_files->setItem(i, 2, timeItem);
    }
}

// =========================================================================
// 播放：打开系统默认播放器
// =========================================================================

void RecordingFilesDialog::slot_play()
{
    auto rows = selectRows();
    if (rows.size() != 1) return;

    QString path = ui->tw_files->item(rows[0].row(), 0)->data(Qt::UserRole).toString();
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

// =========================================================================
// 删除：确认 → 逐个删除 → 失败则弹警告
// =========================================================================

void RecordingFilesDialog::slot_remove()
{
    auto rows = selectRows();
    if (rows.isEmpty()) return;

    int n = rows.size();
    QString msg = n == 1
        ? QString::fromUtf8("确定要删除 %1 吗？\n此操作不可恢复。")
            .arg(ui->tw_files->item(rows[0].row(), 0)->text())
        : QString::fromUtf8("确定要删除 %1 个文件吗？\n此操作不可恢复。").arg(n);

    if (QMessageBox::question(this, QString::fromUtf8("确认删除"), msg,
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;

    for (const auto& idx : rows) {
        QString path = ui->tw_files->item(idx.row(), 0)->data(Qt::UserRole).toString();
        if (!QFile::remove(path))
            QMessageBox::warning(this, QString::fromUtf8("删除失败"),
                QString::fromUtf8("无法删除文件:\n%1").arg(path));
    }

    slot_refresh();
}

// =========================================================================
// 右键菜单
// =========================================================================

void RecordingFilesDialog::slot_showMenu(const QPoint& pos)
{
    QModelIndex idx = ui->tw_files->indexAt(pos);
    if (!idx.isValid()) return;

    // 右键的行未选中 → 切换为单选此行
    if (!ui->tw_files->selectionModel()->isSelected(idx)) {
        ui->tw_files->clearSelection();
        ui->tw_files->selectRow(idx.row());
    }

    int n = selectRows().size();

    QMenu menu(this);
    menu.setStyleSheet(
        "QMenu { background: white; border: 1px solid #E5E6EB; border-radius: 8px;"
        " padding: 4px; font-size: 13px; font-family: Microsoft YaHei; }"
        "QMenu::item { padding: 8px 24px; border-radius: 4px; }"
        "QMenu::item:selected { background: #F0F5FF; color: #1677FF; }");

    QAction* actPlay = (n == 1)
        ? menu.addAction(QString::fromUtf8("播放")) : nullptr;
    QAction* actDelete = menu.addAction(n > 1
        ? QString::fromUtf8("删除 (%1)").arg(n)
        : QString::fromUtf8("删除"));

    QAction* chosen = menu.exec(ui->tw_files->viewport()->mapToGlobal(pos));
    if (!chosen) return;
    if (chosen == actPlay)      slot_play();
    else if (chosen == actDelete) slot_remove();
}
