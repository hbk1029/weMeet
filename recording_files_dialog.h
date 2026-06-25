#pragma once
#include <QDialog>
#include <QModelIndex>

namespace Ui { class RecordingFilesDialog; }

// 录制文件管理对话框：表格式列表 + 播放/删除/刷新
class RecordingFilesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit RecordingFilesDialog(const QString& recordsDir, QWidget* parent = nullptr);
    ~RecordingFilesDialog();

private slots:
    void slot_refresh();                        // 刷新文件列表
    void slot_play();                           // 播放选中文件
    void slot_remove();                         // 删除选中文件
    void slot_showMenu(const QPoint& pos);      // 右键菜单

private:
    QList<QModelIndex> selectRows() const;      // 获取所有选中行

    Ui::RecordingFilesDialog* ui;
    QString m_recordsDir;
};
