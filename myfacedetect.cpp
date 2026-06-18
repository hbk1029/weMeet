#include "myfacedetect.h"
#include "opencv2/objdetect.hpp"
#include "opencv2/imgproc.hpp"
#include <QCoreApplication>
#include <QDebug>
using namespace std;

cv::CascadeClassifier FaceDetector::s_faceCascade;
cv::CascadeClassifier FaceDetector::s_eyesCascade;
bool FaceDetector::s_isInitialized = false;

FaceDetector::FaceDetector(QObject *parent) : QObject(parent)
{
}

void FaceDetector::FaceDetectInit()
{
    if (s_isInitialized) return;

    QString face_cascade_name = QCoreApplication::applicationDirPath()
        + "/haarcascade_frontalface_default.xml";
    QString eyes_cascade_name = QCoreApplication::applicationDirPath()
        + "/haarcascade_eye_tree_eyeglasses.xml";

    qDebug() << "Face cascade:" << face_cascade_name;
    if (!s_faceCascade.load(face_cascade_name.toStdString())) {
        qDebug() << "--(!)Error loading face cascade";
        return;
    }

    qDebug() << "Eyes cascade:" << eyes_cascade_name;
    if (!s_eyesCascade.load(eyes_cascade_name.toStdString())) {
        qDebug() << "--(!)Error loading eyes cascade";
        return;
    }

    s_isInitialized = true;
}

void FaceDetector::detectAndDisplay(cv::Mat &frame, vector<cv::Rect> &faces)
{
    if (!s_isInitialized) return;

    cv::Mat frame_gray;
    cvtColor(frame, frame_gray, cv::COLOR_BGR2GRAY);
    equalizeHist(frame_gray, frame_gray);

    // 多尺寸检测人脸（最大 600x600 适配高分辨率摄像头）
    s_faceCascade.detectMultiScale(frame_gray, faces,
        1.1, 6, 0, cv::Size(80, 80), cv::Size(600, 600));
    qDebug() << "Face detect raw count:" << faces.size();

    // 绘制识别的人脸椭圆
    for (auto ite = faces.begin(); ite != faces.end(); ++ite) {
        cv::Rect rct = *ite;
        cv::Point center(rct.x + rct.width * 0.5, rct.y + rct.height * 0.5);
        ellipse(frame, center, cv::Size(rct.width * 0.5, rct.height * 0.5),
                0, 0, 360, cv::Scalar(255, 0, 255), 4, 8, 0);
    }

    // 用眼睛检测验证，过滤误识别
    for (auto ite = faces.begin(); ite != faces.end(); ) {
        cv::Rect rct = *ite;
        cv::Mat faceROI = frame_gray(rct);
        vector<cv::Rect> eyes;
        s_eyesCascade.detectMultiScale(faceROI, eyes, 1.1, 2, 0, cv::Size(20, 20));

        // 至少检测到1只眼睛 + 眼睛位置在脸上半部分才认为是真脸
        if (eyes.empty()) {
            ite = faces.erase(ite);
        } else {
            if (rct.height * 0.5 < eyes[0].y) {
                ite = faces.erase(ite);
                continue;
            }
            ++ite;
        }
    }
}
