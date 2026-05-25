#include "opengl_render.h"

#ifdef USE_OPENGL

#include "tracelog.h"
#include <QPainter>

OpenGLRender::OpenGLRender(QWidget *parent)
    : QOpenGLWidget(parent), m_hasFrame(false)
{
    setMinimumSize(160, 120);
    setStyleSheet("background: #1A1A2E;");
}

OpenGLRender::~OpenGLRender()
{
}

void OpenGLRender::initializeGL()
{
    initializeOpenGLFunctions();
    glClearColor(0.102f, 0.102f, 0.180f, 1.0f);
}

void OpenGLRender::paintGL()
{
    glClear(GL_COLOR_BUFFER_BIT);

    // 取帧副本（最小锁范围），所有缩放已在 slot_updateImage 中完成
    m_mutex.lock();
    bool hasFrame = m_hasFrame && !m_image.isNull();
    QImage frameCopy;
    if (hasFrame) frameCopy = m_image;
    m_mutex.unlock();

    QPainter painter(this);
    if (hasFrame) {
        // 图像已预缩放至 widget 尺寸，直接绘制（无 CPU 缩放开销）
        painter.drawImage(rect(), frameCopy);
    } else {
        painter.fillRect(rect(), QColor(0x1A, 0x1A, 0x2E));
        painter.setPen(QColor(0x66, 0x66, 0x66));
        painter.drawText(rect(), Qt::AlignCenter, QString::fromUtf8("等待视频..."));
    }
}

void OpenGLRender::resizeGL(int w, int h)
{
    glViewport(0, 0, w, h);
}

void OpenGLRender::slot_updateImage(QImage img)
{
    if (img.isNull()) return;

    // 预缩放：SmoothTransformation 质量高但在主线程 slot 中执行不阻塞 GL 渲染
    // paintGL 只负责绘制已缩放的图像，保持 60fps 流畅
    QSize sz = size();
    if (sz.width() > 0 && sz.height() > 0
        && (img.width() != sz.width() || img.height() != sz.height())) {
        img = img.scaled(sz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    m_mutex.lock();
    m_image = img;
    m_hasFrame = true;
    m_mutex.unlock();
    update();
}

void OpenGLRender::slot_clearFrame()
{
    m_mutex.lock();
    m_image = QImage();
    m_hasFrame = false;
    m_mutex.unlock();
    update();
}

#endif // USE_OPENGL
