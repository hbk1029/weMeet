#include "opengl_render.h"
#include "../tracelog.h"

OpenGLRenderer::OpenGLRenderer(QWidget *parent)
    : QOpenGLWidget(parent)
{
}

OpenGLRenderer::~OpenGLRenderer()
{
    makeCurrent();
    if (m_yTexture)    glDeleteTextures(1, &m_yTexture);
    if (m_uTexture)    glDeleteTextures(1, &m_uTexture);
    if (m_vTexture)    glDeleteTextures(1, &m_vTexture);
    if (m_pipYTexture) glDeleteTextures(1, &m_pipYTexture);
    if (m_pipUTexture) glDeleteTextures(1, &m_pipUTexture);
    if (m_pipVTexture) glDeleteTextures(1, &m_pipVTexture);
    m_emptyVao.destroy();
    delete m_shader;
    doneCurrent();
}

void OpenGLRenderer::initializeGL()
{
    initializeOpenGLFunctions();
    glClearColor(0.102f, 0.102f, 0.180f, 1.0f);

    auto createTex = [this](GLuint& tex) {
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    createTex(m_yTexture);
    createTex(m_uTexture);
    createTex(m_vTexture);
    createTex(m_pipYTexture);
    createTex(m_pipUTexture);
    createTex(m_pipVTexture);

    m_emptyVao.create();
    initShader();
    TRACE("GL_INIT done yTex=%u pipYTex=%u", m_yTexture, m_pipYTexture);
}

void OpenGLRenderer::initShader()
{
    // 顶点着色器 — gl_VertexID 生成全屏矩形（Core Profile 兼容，不需 VBO）
    const char* vertexSrc = R"(
#version 330 core
out vec2 texCoord;
void main() {
    float x = float(gl_VertexID / 2) * 4.0 - 1.0;
    float y = float(gl_VertexID % 2) * 4.0 - 1.0;
    gl_Position = vec4(x, y, 0.0, 1.0);
    texCoord = vec2((x + 1.0) * 0.5, (1.0 - y) * 0.5);
}
)";
    const char* fragmentSrc = R"(
#version 330 core
in vec2 texCoord;
uniform sampler2D texY, texU, texV;
out vec4 outColor;
void main() {
    float y = texture(texY, texCoord).r;
    float u = texture(texU, texCoord).r - 0.5;
    float v = texture(texV, texCoord).r - 0.5;
    outColor = vec4(
        y + 1.402 * v,
        y - 0.344 * u - 0.714 * v,
        y + 1.772 * u,
        1.0);
}
)";
    m_shader = new QOpenGLShaderProgram(this);
    if (!m_shader->addShaderFromSourceCode(QOpenGLShader::Vertex, vertexSrc))
        TRACE("GL_SHADER vert fail: %s", qPrintable(m_shader->log()));
    if (!m_shader->addShaderFromSourceCode(QOpenGLShader::Fragment, fragmentSrc))
        TRACE("GL_SHADER frag fail: %s", qPrintable(m_shader->log()));
    if (!m_shader->link())
        TRACE("GL_SHADER link fail: %s", qPrintable(m_shader->log()));
    TRACE("GL_SHADER ready");
    m_shader->bind();
    m_shader->setUniformValue("texY", 0);
    m_shader->setUniformValue("texU", 1);
    m_shader->setUniformValue("texV", 2);
}

// ── 纹理上传（通用）────────────────────────────────────────

static void uploadTex(const QByteArray& data, int w, int h, GLuint tex, bool sizeChanged)
{
    glBindTexture(GL_TEXTURE_2D, tex);
    if (sizeChanged)
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0,
                     GL_RED, GL_UNSIGNED_BYTE, data.constData());
    else
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h,
                        GL_RED, GL_UNSIGNED_BYTE, data.constData());
}

void OpenGLRenderer::uploadMain(const YuvFrame& frame, int w, int h)
{
    bool chg = (w != m_lastW || h != m_lastH);
    glActiveTexture(GL_TEXTURE0); uploadTex(frame.y, w,     h,     m_yTexture, chg);
    glActiveTexture(GL_TEXTURE1); uploadTex(frame.u, w / 2, h / 2, m_uTexture, chg);
    glActiveTexture(GL_TEXTURE2); uploadTex(frame.v, w / 2, h / 2, m_vTexture, chg);
    m_lastW = w; m_lastH = h;
}

void OpenGLRenderer::uploadPip(const YuvFrame& frame, int w, int h)
{
    bool chg = (w != m_lastPipW || h != m_lastPipH);
    glActiveTexture(GL_TEXTURE0); uploadTex(frame.y, w,     h,     m_pipYTexture, chg);
    glActiveTexture(GL_TEXTURE1); uploadTex(frame.u, w / 2, h / 2, m_pipUTexture, chg);
    glActiveTexture(GL_TEXTURE2); uploadTex(frame.v, w / 2, h / 2, m_pipVTexture, chg);
    m_lastPipW = w; m_lastPipH = h;
}

// ── 绘制 ───────────────────────────────────────────────────

void OpenGLRenderer::bindAndDraw(GLuint texY, GLuint texU, GLuint texV)
{
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, texY);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, texU);
    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, texV);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

void OpenGLRenderer::paintGL()
{
    static int drawCnt = 0;
    glClear(GL_COLOR_BUFFER_BIT);
    // 主帧和 PIP 都没有 → 直接返回
    if (!m_hasFrame && !m_hasPipFrame) {
        return;
    }

    m_emptyVao.bind();
    m_shader->bind();

    // High-DPI：Qt 的 OpenGL framebuffer 是物理像素，需用 devicePixelRatio 修正坐标
    int dpr = devicePixelRatio();
    int fbW = width() * dpr;
    int fbH = height() * dpr;

    // 1. 主画面 — 全屏
    if (m_hasFrame) {
        glViewport(0, 0, fbW, fbH);
        bindAndDraw(m_yTexture, m_uTexture, m_vTexture);
    }

    // 2. 画中画 — 右上角 160×120（glViewport 原点在左下角，y 从底部往上算）
    if (m_hasPipFrame) {
        int pipW = 160 * dpr, pipH = 120 * dpr, margin = 10 * dpr;
        glViewport(fbW - pipW - margin, fbH - pipH - margin, pipW, pipH);
        bindAndDraw(m_pipYTexture, m_pipUTexture, m_pipVTexture);
    }

    GLenum err = glGetError();
    drawCnt++;
    if (drawCnt <= 3 || drawCnt % 150 == 0)
        TRACE("GL_PAINT draw #%d fb=%dx%d dpr=%d main=%d pip=%d glErr=%d",
              drawCnt, fbW, fbH, dpr, m_hasFrame ? 1 : 0, m_hasPipFrame ? 1 : 0, err);
}

void OpenGLRenderer::resizeGL(int w, int h)
{
    Q_UNUSED(w); Q_UNUSED(h);
    // paintGL 里自行处理 viewport（含 High-DPI），此处不做
}

// ── Slots ──────────────────────────────────────────────────

void OpenGLRenderer::slot_setFrame(YuvFrame frame, int width, int height, qint64 captureMs)
{
    static int cnt = 0;
    if (m_yTexture == 0) {
        if (++cnt % 150 == 0) TRACE("GL_MAIN tex=0 skip #%d", cnt);
        update(); return;
    }
    makeCurrent();
    uploadMain(frame, width, height);
    m_hasFrame = true;
    m_mainCaptureMs = captureMs;
    doneCurrent();
    update();
    if (++cnt % 150 == 0) TRACE("GL_MAIN frame %dx%d tex=%u capMs=%lld", width, height, m_yTexture, captureMs);
}

void OpenGLRenderer::slot_setPipFrame(YuvFrame frame, int width, int height, qint64 captureMs)
{
    static int cnt = 0;
    if (m_pipYTexture == 0) {
        if (++cnt % 30 == 0) TRACE("GL_PIP tex=0 skip #%d", cnt);
        return;
    }
    makeCurrent();
    uploadPip(frame, width, height);
    m_hasPipFrame = true;
    m_pipCaptureMs = captureMs;
    doneCurrent();
    update();
    if (++cnt % 30 == 0) TRACE("GL_PIP frame %dx%d tex=%u capMs=%lld", width, height, m_pipYTexture, captureMs);
}

void OpenGLRenderer::slot_clear()
{
    makeCurrent();
    m_hasFrame = false;
    m_hasPipFrame = false;
    doneCurrent();
    update();
}

// ── RGB → YUV（CPU，仅供本地预览）──────────────────────────

YuvFrame OpenGLRenderer::fromQImage(const QImage& img)
{
    QImage rgb = img.convertToFormat(QImage::Format_RGB32);
    int w = rgb.width(), h = rgb.height();

    YuvFrame yuv;
    yuv.y.resize(w * h);
    yuv.u.resize(w / 2 * h / 2);
    yuv.v.resize(w / 2 * h / 2);

    const uchar* pixels = rgb.constBits();
    int rowBytes = rgb.bytesPerLine();

    for (int row = 0; row < h; row++) {
        uchar* yRow  = (uchar*)yuv.y.data() + row * w;
        const uint* rgbRow = (const uint*)(pixels + row * rowBytes);

        for (int col = 0; col < w; col++) {
            uint p = rgbRow[col];
            int r = (p >> 16) & 0xFF;
            int g = (p >> 8) & 0xFF;
            int b = p & 0xFF;

            yRow[col] = (30*r + 59*g + 11*b) / 100;

            if (row % 2 == 0 && col % 2 == 0) {
                int idx = (row/2) * (w/2) + (col/2);
                ((uchar*)yuv.u.data())[idx] = ((-17*r - 33*g + 50*b) / 100) + 128;
                ((uchar*)yuv.v.data())[idx] = (( 50*r - 42*g -  8*b) / 100) + 128;
            }
        }
    }
    return yuv;
}
