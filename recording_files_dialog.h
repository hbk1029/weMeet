#ifndef RECORDING_FILES_DIALOG_H
#define RECORDING_FILES_DIALOG_H

#include <QDialog>
#include <QDir>

namespace Ui {
class RecordingFilesDialog;
}

// 录制文件管理对话框：表格式列表 + 播放/删除/刷新
class RecordingFilesDialog : public QDialog
{
    Q_OBJECT
public:
    explicit RecordingFilesDialog(const QString& recordsDir, QWidget* parent = nullptr);
    ~RecordingFilesDialog();

private slots:
    void slot_refresh();
    void slot_playFile();
    void slot_deleteSelected();
    void slot_selectAll(bool checked);
    void slot_contextMenu(const QPoint& pos);

private:
    int selectedCount() const;
    Ui::RecordingFilesDialog* ui;
    QString m_recordsDir;
};

#endif // RECORDING_FILES_DIALOG_H
