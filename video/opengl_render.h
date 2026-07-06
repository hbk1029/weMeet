#pragma once

#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QByteArray>
// YUV420P 裸数据结构体：Y 层完整分辨率，U/V 层各半分辨率
struct YuvFrame {
    QByteArray y, u, v;
};

// GPU 纹理渲染器：YUV 数据上传到显卡 → shader 转成 RGB → 显示
class OpenGLRenderer : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT
public:
    explicit OpenGLRenderer(QWidget *parent = nullptr);
    ~OpenGLRenderer();

public slots:
    // captureMs: 采集端会话时钟（ms），-1 表示无时间戳（本地预览）
    void slot_setFrame(YuvFrame frame, int width, int height, qint64 captureMs = -1);
    void slot_setPipFrame(YuvFrame frame, int width, int height, qint64 captureMs = -1);
    void slot_clear();

    // 帮本地预览把 QImage(RGB) 转成 YuvFrame，统一走 YUV 渲染管线
    static YuvFrame fromQImage(const QImage& img);

protected:
    void initializeGL() override;   // 显卡初始化：建纹理 + 编译 shader
    void paintGL() override;        // 每帧调用：上传像素 + 画矩形
    void resizeGL(int w, int h) override;

private:
    void initShader();
    void uploadMain(const YuvFrame& frame, int w, int h);
    void uploadPip(const YuvFrame& frame, int w, int h);
    void bindAndDraw(GLuint texY, GLuint texU, GLuint texV);  // 绑纹理+画全屏矩形

    QOpenGLShaderProgram* m_shader = nullptr;
    QOpenGLVertexArrayObject m_emptyVao;
    // 主画面纹理
    GLuint m_yTexture = 0, m_uTexture = 0, m_vTexture = 0;
    // 画中画纹理
    GLuint m_pipYTexture = 0, m_pipUTexture = 0, m_pipVTexture = 0;

    bool m_hasFrame = false;
    int  m_lastW = 0, m_lastH = 0;
    bool m_hasPipFrame = false;
    int  m_lastPipW = 0, m_lastPipH = 0;

    // 诊断用：采集端时间戳水印
    qint64 m_mainCaptureMs = -1;
    qint64 m_pipCaptureMs = -1;
};
