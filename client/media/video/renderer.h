#pragma once

#include <QByteArray>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QOpenGLWidget>
#include <memory>

#include "video_frame.h"

// OpenGL 3.3 视频渲染器：将 YUV420P 三平面上传至 GPU 纹理，由着色器转 RGB 并等比绘制
class Renderer : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT
public:
    explicit Renderer(QWidget* parent = nullptr);
    ~Renderer() override;

    // 1. 渲染开关配置
    void setMirror(bool mirror);
    void setSrgbToDisplayP3(bool enabled);

    // 2. 本地预览辅助（将 QImage 转为 YuvFrame，与远端流共用同一套 GPU 渲染管线）
    static YuvFrame fromQImage(const QImage& img);

public slots:
    // 3. 帧输入与清屏（外部调用，写入 1 帧暂存抽屉并请求重绘）
    void slot_setFrame(YuvFrame frame, int width, int height);
    void slot_clear();

protected:
    // 4. Qt OpenGL 生命周期回调（由框架自动调用）
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int width, int height) override;

private:
    void initTextures();
    void initShader();
    void cleanupGL();
    void uploadFrame(const YuvFrame& frame, int width, int height);
    void updateViewport();

    // OpenGL 显卡资源（仅在 GL 上下文有效期间存在）
    std::unique_ptr<QOpenGLShaderProgram> m_shader;
    QOpenGLVertexArrayObject m_emptyVao;
    GLuint m_yTexture = 0;
    GLuint m_uTexture = 0;
    GLuint m_vTexture = 0;
    int m_mirrorUniform = -1;
    int m_srgbToP3Uniform = -1;

    // 渲染状态
    bool m_mirror = false;
    bool m_srgbToP3 = false;
    bool m_hasFrame = false;
    int m_texWidth = 0;
    int m_texHeight = 0;
    int m_drawCount = 0;

    // 1 帧暂存抽屉（slot_setFrame 写入，paintGL 在当前 GL 上下文内上传并清空）
    YuvFrame m_cachedFrame;
    int m_cachedWidth = 0;
    int m_cachedHeight = 0;
    bool m_hasCachedFrame = false;
};
