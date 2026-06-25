#pragma once
#include <QObject>
#include <vector>
#include <opencv2/core.hpp>
#include <opencv2/objdetect.hpp>
using namespace std;

class FaceDetector : public QObject
{
    Q_OBJECT
public:
    explicit FaceDetector(QObject* parent = nullptr);

    bool init();                                       // 加载 XML 模型，失败返回 false
    void find(cv::Mat& frame, vector<cv::Rect>& faces); // 检测→眼睛验证→绘制

private:
    // 级联分类器：人脸检测 + 眼睛验证（用眼睛过滤假脸，正面人脸眼睛在脸上半部）
    cv::CascadeClassifier m_faceModel;
    cv::CascadeClassifier m_eyeModel;
    bool m_isReady = false;
};
