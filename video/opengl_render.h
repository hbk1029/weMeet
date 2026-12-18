#pragma once

#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QByteArray>
#include "video_frame.h"

// GPU 纹理渲染器：YUV 数据上传到显卡 → shader 转成 RGB → 显示
class OpenGLRenderer : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT
public:
    explicit OpenGLRenderer(QWidget *parent = nullptr);
    ~OpenGLRenderer();
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    // Test-only presentation evidence. 0=none/local preview, 1=camera, 2=screen.
    void setQualityStreamType(int streamType) { m_qualityStreamType = streamType; }
#endif

public slots:
    // captureMs: 采集端会话时钟（ms），-1 表示无时间戳（本地预览）
    void slot_setFrame(YuvFrame frame, int width, int height,
                       qint64 captureMs = -1, unsigned int ssrc = 0);
    void slot_clear();

    // 帮本地预览把 QImage(RGB) 转成 YuvFrame，统一走 YUV 渲染管线
    static YuvFrame fromQImage(const QImage& img);
    // YUV420P → RGB24 QImage，用于录制画布合成等需 QImage 的路径
    static QImage yuvToQImage(const YuvFrame& yuv, int w, int h);

protected:
    void initializeGL() override;   // 显卡初始化：建纹理 + 编译 shader
    void paintGL() override;        // 每帧调用：上传像素 + 画矩形
    void resizeGL(int w, int h) override;

private:
    void initShader();
    void uploadMain(const YuvFrame& frame, int w, int h);
    void bindAndDraw(GLuint texY, GLuint texU, GLuint texV);  // 绑纹理+画全屏矩形

    QOpenGLShaderProgram* m_shader = nullptr;
    QOpenGLVertexArrayObject m_emptyVao;
    // 纹理
    GLuint m_yTexture = 0, m_uTexture = 0, m_vTexture = 0;

    bool m_hasFrame = false;
    int  m_lastW = 0, m_lastH = 0;
#ifdef FEATURE_RTC_CAPTURE_PIPELINE_V2
    // Decoded-frame signals arrive on the GUI thread.  Keep only the newest
    // frame and upload it from paintGL, where the context is already current;
    // this prevents one makeCurrent/upload/doneCurrent cycle per queued frame.
    YuvFrame m_pendingFrame;
    int m_pendingW = 0, m_pendingH = 0;
    qint64 m_pendingCaptureMs = -1;
    unsigned int m_pendingSsrc = 0;
    bool m_hasPendingFrame = false;
#endif
    qint64 m_mainCaptureMs = -1;
    unsigned int m_mainSsrc = 0;
    bool m_pendingTelemetryFrame = false;
#ifdef FEATURE_RTC_MEDIA_QUALITY_ANALYSIS
    int m_qualityStreamType = 0;
#endif
};
