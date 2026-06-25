#include "face_detect.h"
#include <opencv2/imgproc.hpp>
#include <QCoreApplication>
#include <QDebug>
using namespace std;

FaceDetector::FaceDetector(QObject* parent) : QObject(parent) {}

bool FaceDetector::init()
{
    if (m_isReady) return true;

    QString faceXml = QCoreApplication::applicationDirPath() + "/haarcascade_frontalface_default.xml";
    QString eyeXml  = QCoreApplication::applicationDirPath() + "/haarcascade_eye_tree_eyeglasses.xml";

    if (!m_faceModel.load(faceXml.toStdString())) {
        qWarning() << "[FaceDetector] 人脸模型加载失败:" << faceXml;
        return false;
    }
    if (!m_eyeModel.load(eyeXml.toStdString())) {
        qWarning() << "[FaceDetector] 眼睛模型加载失败:" << eyeXml;
        return false;
    }

    m_isReady = true;
    return true;
}

void FaceDetector::find(cv::Mat& frame, vector<cv::Rect>& faces)
{
    if (!m_isReady) return;

    // 1. 灰度化 + 直方图均衡（仅执行一次）
    cv::Mat gray;
    cvtColor(frame, gray, cv::COLOR_BGR2GRAY);
    equalizeHist(gray, gray);

    // 2. 多尺寸人脸检测
    m_faceModel.detectMultiScale(gray, faces, 1.1, 6, 0, cv::Size(80, 80), cv::Size(600, 600));

    // 3. 眼睛验证：必须有至少一只眼睛且眼睛在脸上半部分才是真脸
    //    假脸（如背景纹理）不会有眼睛特征，直接移除
    for (auto it = faces.begin(); it != faces.end(); ) {
        cv::Mat faceRoi = gray(*it);
        vector<cv::Rect> eyes;
        m_eyeModel.detectMultiScale(faceRoi, eyes, 1.1, 2, 0, cv::Size(20, 20));

        if (eyes.empty() || it->height * 0.5 < eyes[0].y)
            it = faces.erase(it);
        else
            ++it;
    }

    // 4. 绘制：只画验证通过的真脸
    for (const auto& r : faces) {
        cv::Point center(r.x + r.width / 2, r.y + r.height / 2);
        ellipse(frame, center, cv::Size(r.width / 2, r.height / 2),
                0, 0, 360, cv::Scalar(255, 0, 255), 4);
    }
}
