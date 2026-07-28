#include "beauty_filter.h"

BeautyFilter::BeautyFilter()
{
    // 初始化提亮曲线：暗部+15，亮部递减，255截断
    m_lutY.create(1, 256, CV_8UC1);
    for (int i = 0; i < 256; i++)
        m_lutY.at<uchar>(i) = cv::saturate_cast<uchar>(i + 15);
}

cv::Mat BeautyFilter::apply(const cv::Mat& bgr)
{
    // 1. BGR → YCrCb
    cv::cvtColor(bgr, m_ycrcb, cv::COLOR_BGR2YCrCb);

    // 2. 肤色检测: 77≤Cb≤127, 133≤Cr≤173
    cv::inRange(m_ycrcb,
                cv::Scalar(0, 133, 77),
                cv::Scalar(255, 173, 127),
                m_skinMask);

    // 3. 拆三个通道 planes[0]=Y, planes[1]=Cr, planes[2]=Cb
    std::vector<cv::Mat> planes;
    cv::split(m_ycrcb, planes);

    // 4. 双边滤波磨皮，只在皮肤区生效
    cv::bilateralFilter(planes[0], m_smooth, 9, 40.0, 40.0);
    m_smooth.copyTo(planes[0], m_skinMask);

    // 5. 查表提亮 Y 通道
    cv::LUT(planes[0], m_lutY, planes[0]);

    // 6. 红润：Cr += 6，cv::Mat::operator+= 自带 saturate_cast 截断
    planes[1] += 6;

    // 7. 合并通道，YCrCb → BGR
    cv::merge(planes, m_ycrcb);
    cv::Mat result;
    cv::cvtColor(m_ycrcb, result, cv::COLOR_YCrCb2BGR);
    return result;
}
