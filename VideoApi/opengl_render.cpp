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

    bool hasFrame = m_hasFrame && !m_image.isNull();
    QImage frameCopy;
    if (hasFrame) frameCopy = m_image;

    QPainter painter(this);
    if (hasFrame) {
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

void OpenGLRender::slot_updateFrame(QImage img)
{
    if (img.isNull()) return;

    QSize sz = size();
    if (sz.width() > 0 && sz.height() > 0
        && (img.width() != sz.width() || img.height() != sz.height())) {
        img = img.scaled(sz, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }

    m_image = img;
    m_hasFrame = true;
    update();
}

void OpenGLRender::slot_clearFrame()
{
    m_image = QImage();
    m_hasFrame = false;
    update();
}

#endif // USE_OPENGL
