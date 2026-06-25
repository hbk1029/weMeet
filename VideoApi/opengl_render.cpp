#include "opengl_render.h"

#ifdef USE_OPENGL

#include "tracelog.h"
#include <QPainter>

OpenGLRenderer::OpenGLRenderer(QWidget *parent)
    : QOpenGLWidget(parent), m_hasFrame(false)
{
    setMinimumSize(160, 120);
}

OpenGLRenderer::~OpenGLRenderer()
{
}

void OpenGLRenderer::initializeGL()
{
    initializeOpenGLFunctions();
    glClearColor(0.102f, 0.102f, 0.180f, 1.0f);
}

void OpenGLRenderer::paintGL()
{
    glClear(GL_COLOR_BUFFER_BIT);

    bool hasFrame = m_hasFrame && !m_frame.isNull();

    QPainter painter(this);
    if (hasFrame) {
        painter.drawImage(rect(), m_frame);
    } else {
        painter.fillRect(rect(), QColor(0x1A, 0x1A, 0x2E));
        painter.setPen(QColor(0x66, 0x66, 0x66));
        painter.drawText(rect(), Qt::AlignCenter, QString::fromUtf8("等待视频..."));
    }
}

void OpenGLRenderer::resizeGL(int w, int h)
{
    glViewport(0, 0, w, h);
}

void OpenGLRenderer::slot_setFrame(QImage frame)
{
    if (frame.isNull()) return;

    m_frame = frame;
    m_hasFrame = true;
    update();
}

void OpenGLRenderer::slot_clear()
{
    m_frame = QImage();
    m_hasFrame = false;
    update();
}

#endif // USE_OPENGL
