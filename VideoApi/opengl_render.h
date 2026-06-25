#ifndef OPENGL_RENDER_H
#define OPENGL_RENDER_H

#define USE_OPENGL

#ifdef USE_OPENGL

#include <QOpenGLWidget>
#include <QOpenGLFunctions>
#include <QImage>

class OpenGLRenderer : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT
public:
    explicit OpenGLRenderer(QWidget *parent = nullptr);
    ~OpenGLRenderer();

public slots:
    void slot_setFrame(QImage frame);
    void slot_clear();

protected:
    void initializeGL() override;
    void paintGL() override;
    void resizeGL(int w, int h) override;

private:
    QImage m_frame;
    bool m_hasFrame;
};

#endif // USE_OPENGL
#endif // OPENGL_RENDER_H
