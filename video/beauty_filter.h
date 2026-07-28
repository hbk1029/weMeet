#pragma once
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

class BeautyFilter
{
public:
    BeautyFilter();

    void setEnabled(bool on)  { m_enabled = on; }
    bool isEnabled() const    { return m_enabled; }

    // 输入 BGR cv::Mat，输出美颜后 BGR cv::Mat。应在 isEnabled()==true 时调用
    cv::Mat apply(const cv::Mat& bgr);

private:
    bool m_enabled = false;
    cv::Mat m_ycrcb;     // BGR→亮度+色度分离，复用
    cv::Mat m_skinMask;  // 皮肤位置黑白图，白=皮肤，复用
    cv::Mat m_smooth;    // 亮度通道模糊临时结果，复用
    cv::Mat m_lutY;      // 提亮曲线查找表 256×1 CV_8UC1
};
