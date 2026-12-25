#include "renderer.h"
#include "common/trace_log.h"

#include <QOpenGLContext>
#include <utility>

namespace {

// 将单通道平面（Y、U 或 V）上传至指定纹理；尺寸未变时走 glTexSubImage2D 原地覆盖
void uploadPlaneTexture(const QByteArray& plane, int width, int height,
                        GLuint texture, bool sizeChanged)
{
    if (width <= 0 || height <= 0 || plane.size() < width * height) return;
    // 紧密排列的平面宽度未必是 4 字节倍数，必须按 1 字节对齐解包，防止画面斜切
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glBindTexture(GL_TEXTURE_2D, texture);
    if (sizeChanged) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0,
                     GL_RED, GL_UNSIGNED_BYTE, plane.constData());
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
                        GL_RED, GL_UNSIGNED_BYTE, plane.constData());
    }
}

}  // namespace

// =========================================================================
// 1. 构造、析构与对外接口
// =========================================================================

Renderer::Renderer(QWidget* parent)
    : QOpenGLWidget(parent)
{
}

Renderer::~Renderer()
{
    cleanupGL();
}

void Renderer::setMirror(bool mirror)
{
    if (m_mirror == mirror) return;
    m_mirror = mirror;
    update();
}

void Renderer::setSrgbToDisplayP3(bool enabled)
{
    if (m_srgbToP3 == enabled) return;
    m_srgbToP3 = enabled;
    update();
}

void Renderer::slot_setFrame(YuvFrame frame, int width, int height)
{
    m_cachedFrame = std::move(frame);
    m_cachedWidth = width & ~1;
    m_cachedHeight = height & ~1;
    m_hasCachedFrame = true;
    update();
}

void Renderer::slot_clear()
{
    m_hasCachedFrame = false;
    m_cachedFrame = YuvFrame();
    m_hasFrame = false;
    update();
}

// =========================================================================
// 2. Qt OpenGL 生命周期回调
// =========================================================================

void Renderer::initializeGL()
{
    initializeOpenGLFunctions();
    connect(context(), &QOpenGLContext::aboutToBeDestroyed,
            this, &Renderer::cleanupGL,
            static_cast<Qt::ConnectionType>(Qt::DirectConnection | Qt::UniqueConnection));

    glClearColor(0.075f, 0.082f, 0.114f, 1.0f);

    // 上下文重建（如卡片在侧边栏与画廊间切换）时清空纹理尺寸，促使首帧重新分配显存
    m_texWidth = 0;
    m_texHeight = 0;
    m_hasFrame = false;

    initTextures();
    m_emptyVao.create();
    initShader();
    TRACE("GL_INIT done yTex=%u", m_yTexture);
}

void Renderer::paintGL()
{
    glClear(GL_COLOR_BUFFER_BIT);

    // 1. 抽屉里有新帧 → 上传到 GPU 三张纹理并清空抽屉
    if (m_hasCachedFrame) {
        uploadFrame(m_cachedFrame, m_cachedWidth, m_cachedHeight);
        m_hasFrame = (m_texWidth > 0 && m_texHeight > 0);
        m_hasCachedFrame = false;
        m_cachedFrame = YuvFrame();
    }
    if (!m_hasFrame || m_texWidth <= 0 || m_texHeight <= 0) return;

    // 2. 绑定 VAO、着色器与开关参数
    m_emptyVao.bind();
    m_shader->bind();
    if (m_mirrorUniform >= 0) {
        m_shader->setUniformValue(m_mirrorUniform, m_mirror ? 1 : 0);
    }
    if (m_srgbToP3Uniform >= 0) {
        m_shader->setUniformValue(m_srgbToP3Uniform, m_srgbToP3 ? 1 : 0);
    }

    // 3. 按物理分辨率等比居中设置视口，并绑定 Y/U/V 纹理执行绘制
    updateViewport();
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, m_yTexture);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, m_uTexture);
    glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, m_vTexture);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    if (++m_drawCount <= 3 || m_drawCount % 300 == 0) {
        TRACE("GL_PAINT draw #%d src=%dx%d glErr=%d",
              m_drawCount, m_texWidth, m_texHeight, glGetError());
    }
}

void Renderer::resizeGL(int, int)
{
    // 视口尺寸（含 Retina 缩放比与宽高比居中）由 paintGL 内的 updateViewport 统一计算
}

// =========================================================================
// 3. OpenGL 内部辅助
// =========================================================================

void Renderer::initTextures()
{
    auto createTexture = [this](GLuint& texture) {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    };
    m_yTexture = m_uTexture = m_vTexture = 0;
    createTexture(m_yTexture);
    createTexture(m_uTexture);
    createTexture(m_vTexture);
}

void Renderer::initShader()
{
    m_shader = std::make_unique<QOpenGLShaderProgram>();
    if (!m_shader->addShaderFromSourceFile(QOpenGLShader::Vertex,
                                           QStringLiteral(":/shaders/video.vert"))) {
        TRACE("GL_SHADER vert fail: %s", qPrintable(m_shader->log()));
    }
    if (!m_shader->addShaderFromSourceFile(QOpenGLShader::Fragment,
                                           QStringLiteral(":/shaders/video.frag"))) {
        TRACE("GL_SHADER frag fail: %s", qPrintable(m_shader->log()));
    }
    if (!m_shader->link()) {
        TRACE("GL_SHADER link fail: %s", qPrintable(m_shader->log()));
    }

    m_shader->bind();
    m_shader->setUniformValue("texY", 0);
    m_shader->setUniformValue("texU", 1);
    m_shader->setUniformValue("texV", 2);
    m_mirrorUniform = m_shader->uniformLocation("uMirror");
    m_srgbToP3Uniform = m_shader->uniformLocation("uSrgbToP3");
    TRACE("GL_SHADER ready");
}

void Renderer::cleanupGL()
{
    if (!context()) return;
    makeCurrent();
    if (m_yTexture) { glDeleteTextures(1, &m_yTexture); m_yTexture = 0; }
    if (m_uTexture) { glDeleteTextures(1, &m_uTexture); m_uTexture = 0; }
    if (m_vTexture) { glDeleteTextures(1, &m_vTexture); m_vTexture = 0; }
    if (m_emptyVao.isCreated()) {
        m_emptyVao.destroy();
    }
    m_shader.reset();
    m_texWidth = 0;
    m_texHeight = 0;
    m_hasFrame = false;
    doneCurrent();
}

void Renderer::uploadFrame(const YuvFrame& frame, int width, int height)
{
    const int evenWidth = width & ~1;
    const int evenHeight = height & ~1;
    if (evenWidth <= 0 || evenHeight <= 0) return;

    const int uvWidth = evenWidth / 2;
    const int uvHeight = evenHeight / 2;
    if (frame.y.size() < evenWidth * evenHeight ||
        frame.u.size() < uvWidth * uvHeight ||
        frame.v.size() < uvWidth * uvHeight) {
        return;
    }

    const bool sizeChanged = (evenWidth != m_texWidth || evenHeight != m_texHeight);
    glActiveTexture(GL_TEXTURE0); uploadPlaneTexture(frame.y, evenWidth, evenHeight, m_yTexture, sizeChanged);
    glActiveTexture(GL_TEXTURE1); uploadPlaneTexture(frame.u, uvWidth,   uvHeight,   m_uTexture, sizeChanged);
    glActiveTexture(GL_TEXTURE2); uploadPlaneTexture(frame.v, uvWidth,   uvHeight,   m_vTexture, sizeChanged);
    m_texWidth = evenWidth;
    m_texHeight = evenHeight;
}

void Renderer::updateViewport()
{
    // High-DPI：OpenGL framebuffer 使用物理像素，需乘以屏幕缩放比
    const qreal scale = devicePixelRatioF();
    const int canvasWidth = qMax(1, qRound(width() * scale));
    const int canvasHeight = qMax(1, qRound(height() * scale));

    int viewX = 0;
    int viewY = 0;
    int viewWidth = canvasWidth;
    int viewHeight = canvasHeight;

    const double videoAspect = static_cast<double>(m_texWidth) / static_cast<double>(m_texHeight);
    const double canvasAspect = static_cast<double>(canvasWidth) / static_cast<double>(canvasHeight);
    if (videoAspect > canvasAspect) {
        viewHeight = qMax(1, qRound(canvasWidth / videoAspect));
        viewY = (canvasHeight - viewHeight) / 2;
    } else {
        viewWidth = qMax(1, qRound(canvasHeight * videoAspect));
        viewX = (canvasWidth - viewWidth) / 2;
    }

    glViewport(viewX, viewY, viewWidth, viewHeight);
}

// =========================================================================
// 4. 本地预览格式转换（RGB → 限幅 BT.601 YUV420P）
// =========================================================================

YuvFrame Renderer::fromQImage(const QImage& img)
{
    if (img.isNull()) return {};

    const int width = img.width() & ~1;
    const int height = img.height() & ~1;
    if (width <= 0 || height <= 0) return {};

    const int uvWidth = width / 2;
    const int uvHeight = height / 2;

    YuvFrame yuv;
    yuv.y.resize(width * height);
    yuv.u.resize(uvWidth * uvHeight);
    yuv.v.resize(uvWidth * uvHeight);

    uchar* yDst = reinterpret_cast<uchar*>(yuv.y.data());
    uchar* uDst = reinterpret_cast<uchar*>(yuv.u.data());
    uchar* vDst = reinterpret_cast<uchar*>(yuv.v.data());

    auto clampByte = [](int value) -> uchar {
        return static_cast<uchar>(value < 0 ? 0 : (value > 255 ? 255 : value));
    };

    // 将一个 2×2 像素块写入 4 个 Y 与 1 组平均 U/V
    auto writeBlock2x2 = [&](int row, int col,
                             int r00, int g00, int b00,
                             int r01, int g01, int b01,
                             int r10, int g10, int b10,
                             int r11, int g11, int b11) {
        uchar* yRow0 = yDst + row * width;
        uchar* yRow1 = yDst + (row + 1) * width;
        yRow0[col]     = clampByte(((66 * r00 + 129 * g00 + 25 * b00 + 128) >> 8) + 16);
        yRow0[col + 1] = clampByte(((66 * r01 + 129 * g01 + 25 * b01 + 128) >> 8) + 16);
        yRow1[col]     = clampByte(((66 * r10 + 129 * g10 + 25 * b10 + 128) >> 8) + 16);
        yRow1[col + 1] = clampByte(((66 * r11 + 129 * g11 + 25 * b11 + 128) >> 8) + 16);

        const int rAvg = (r00 + r01 + r10 + r11 + 2) >> 2;
        const int gAvg = (g00 + g01 + g10 + g11 + 2) >> 2;
        const int bAvg = (b00 + b01 + b10 + b11 + 2) >> 2;
        const int uvIdx = (row >> 1) * uvWidth + (col >> 1);
        uDst[uvIdx] = clampByte(((-38 * rAvg - 74 * gAvg + 112 * bAvg + 128) >> 8) + 128);
        vDst[uvIdx] = clampByte(((112 * rAvg - 94 * gAvg -  18 * bAvg + 128) >> 8) + 128);
    };

    if (img.format() == QImage::Format_RGB888) {
        const uchar* bits = img.constBits();
        const int stride = img.bytesPerLine();
        for (int row = 0; row < height; row += 2) {
            const uchar* row0 = bits + row * stride;
            const uchar* row1 = bits + (row + 1) * stride;
            for (int col = 0; col < width; col += 2) {
                const int offset = col * 3;
                writeBlock2x2(row, col,
                              row0[offset + 0], row0[offset + 1], row0[offset + 2],
                              row0[offset + 3], row0[offset + 4], row0[offset + 5],
                              row1[offset + 0], row1[offset + 1], row1[offset + 2],
                              row1[offset + 3], row1[offset + 4], row1[offset + 5]);
            }
        }
        return yuv;
    }

    QImage rgb = (img.format() == QImage::Format_RGB32 ||
                  img.format() == QImage::Format_ARGB32 ||
                  img.format() == QImage::Format_ARGB32_Premultiplied)
                 ? img
                 : img.convertToFormat(QImage::Format_RGB32);
    const uchar* bits = rgb.constBits();
    const int stride = rgb.bytesPerLine();
    for (int row = 0; row < height; row += 2) {
        const uint* row0 = reinterpret_cast<const uint*>(bits + row * stride);
        const uint* row1 = reinterpret_cast<const uint*>(bits + (row + 1) * stride);
        for (int col = 0; col < width; col += 2) {
            const uint p00 = row0[col],     p01 = row0[col + 1];
            const uint p10 = row1[col],     p11 = row1[col + 1];
            writeBlock2x2(row, col,
                          (p00 >> 16) & 0xFF, (p00 >> 8) & 0xFF, p00 & 0xFF,
                          (p01 >> 16) & 0xFF, (p01 >> 8) & 0xFF, p01 & 0xFF,
                          (p10 >> 16) & 0xFF, (p10 >> 8) & 0xFF, p10 & 0xFF,
                          (p11 >> 16) & 0xFF, (p11 >> 8) & 0xFF, p11 & 0xFF);
        }
    }
    return yuv;
}
