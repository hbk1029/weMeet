#ifndef MYFACEDETECT_H
#define MYFACEDETECT_H

#include <QObject>
#include <QString>
#include <vector>
#include "opencv2/core.hpp"
#include "opencv2/objdetect.hpp"
using namespace std;

class FaceDetector : public QObject
{
    Q_OBJECT
public:
    explicit FaceDetector(QObject *parent = nullptr);

    static void FaceDetectInit();
    static void detectAndDisplay(cv::Mat &frame, vector<cv::Rect> &faces);

private:
    static cv::CascadeClassifier s_faceCascade;
    static cv::CascadeClassifier s_eyesCascade;
    static bool s_isInitialized;
};

#endif // MYFACEDETECT_H
