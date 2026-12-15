#include "PointCloudRendererOpenGL.h"

#include "PointCloudGPUBuffer.h"

#include <QDebug>
#include <QOpenGLContext>
#include <QSurfaceFormat>
#include <algorithm>
#include <cmath>
#include <limits>

namespace DeepLux {

PointCloudRendererOpenGL::PointCloudRendererOpenGL()
    : m_vboPositions(0), m_vboColors(0), m_vboNormals(0), m_pointCount(0), m_pointSize(2.0f),
      m_colorMode(ColorMode::Uniform), m_buffersDirty(true), m_initialized(false) {}

PointCloudRendererOpenGL::~PointCloudRendererOpenGL() {
    cleanupBuffers();
    m_program.reset();
}

void PointCloudRendererOpenGL::initializeGL() {
    if (m_initialized)
        return;

    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (!context) {
        qWarning() << "PointCloudRendererOpenGL: initializeGL called without current context";
        return;
    }

    QOpenGLFunctions* f = context->functions();
    f->initializeOpenGLFunctions();

    m_program = std::make_unique<QOpenGLShaderProgram>();
    if (!m_program->addShaderFromSourceCode(QOpenGLShader::Vertex, POINT_CLOUD_VERTEX_SHADER)) {
        qWarning() << "PointCloudRendererOpenGL: vertex shader compile failed:" << m_program->log();
        m_program.reset();
        return;
    }
    if (!m_program->addShaderFromSourceCode(QOpenGLShader::Fragment, POINT_CLOUD_FRAGMENT_SHADER)) {
        qWarning() << "PointCloudRendererOpenGL: fragment shader compile failed:" << m_program->log();
        m_program.reset();
        return;
    }
    if (!m_program->link()) {
        qWarning() << "PointCloudRendererOpenGL: shader link failed:" << m_program->log();
        m_program.reset();
        return;
    }

    m_initialized = true;
}

void PointCloudRendererOpenGL::setPointCloud(const PointCloudGPUBuffer& buffer) {
    setPointCloud(buffer, false);
}

void PointCloudRendererOpenGL::setPointCloud(const PointCloudGPUBuffer& buffer, bool enableLOD) {
    m_lodEnabled = enableLOD;
    m_interactionActive = false;
    m_currentDistance = 0.0f;
    m_cacheInvalid = true;

    m_zMin = std::numeric_limits<float>::infinity();
    m_zMax = -std::numeric_limits<float>::infinity();
    float xMin = std::numeric_limits<float>::infinity();
    float xMax = -std::numeric_limits<float>::infinity();
    float yMin = std::numeric_limits<float>::infinity();
    float yMax = -std::numeric_limits<float>::infinity();
    for (size_t i = 2; i < buffer.positions.size(); i += 3) {
        const float x = buffer.positions[i - 2];
        const float y = buffer.positions[i - 1];
        const float z = buffer.positions[i];
        if (std::isfinite(x)) {
            xMin = std::min(xMin, x);
            xMax = std::max(xMax, x);
        }
        if (std::isfinite(y)) {
            yMin = std::min(yMin, y);
            yMax = std::max(yMax, y);
        }
        if (std::isfinite(z)) {
            m_zMin = std::min(m_zMin, z);
            m_zMax = std::max(m_zMax, z);
        }
    }
    if (!std::isfinite(m_zMin) || !std::isfinite(m_zMax)) {
        m_zMin = 0.0f;
        m_zMax = 1.0f;
    }
    const float sceneScale = std::sqrt((xMax - xMin) * (xMax - xMin) + (yMax - yMin) * (yMax - yMin) +
                                       (m_zMax - m_zMin) * (m_zMax - m_zMin));
    m_sceneScale = std::isfinite(sceneScale) ? std::max(sceneScale, 1e-6f) : 1.0f;

    // 始终将数据存储在 LOD buffer 中，按需生成各级降采样缓冲。
    m_lodBuffer.setData(buffer, m_lodController, enableLOD);
    selectLODLevel(0);
    m_buffersDirty = true;
}

void PointCloudRendererOpenGL::clear() {
    m_buffer = nullptr;
    m_pointCount = 0;
    m_zMin = 0.0f;
    m_zMax = 1.0f;
    cleanupBuffers();
}

void PointCloudRendererOpenGL::setBackgroundColor(const QColor& color) {
    m_backgroundColor = color;
}

void PointCloudRendererOpenGL::scheduleRedraw() {
    // OpenGL widget 会自动重绘
}

void PointCloudRendererOpenGL::setPointSize(float size) {
    m_pointSize = size;
}

void PointCloudRendererOpenGL::setColorMode(ColorMode mode) {
    m_colorMode = mode;
}

void PointCloudRendererOpenGL::setUniformColor(const QColor& color) {
    m_uniformColor = color;
}

void PointCloudRendererOpenGL::setLODEnabled(bool enabled) {
    if (m_lodEnabled != enabled) {
        m_lodEnabled = enabled;
        if (enabled) {
            m_lodBuffer.ensureLODLevels(m_lodController);
        }
        selectLODLevel(enabled ? m_lodBuffer.currentLevel() : 0);
        m_buffersDirty = true;
    }
}

void PointCloudRendererOpenGL::updateLODForDistance(float distance) {
    if (!m_lodEnabled || !m_lodBuffer.isValid()) {
        return;
    }
    m_lodBuffer.ensureLODLevels(m_lodController);

    if (std::abs(m_currentDistance - distance) < 0.01f && !m_interactionActive) {
        return; // 距离变化太小，跳过
    }

    m_currentDistance = distance;

    if (m_interactionActive) {
        const int targetLevel = m_lodBuffer.originalPointCount() > m_interactionLODThreshold
                                    ? std::min(m_interactionLODLevel, LODController::MAX_LOD_LEVELS - 1)
                                    : 0;
        selectLODLevel(std::max(m_lodBuffer.currentLevel(), targetLevel));
        return;
    }

    // 计算新的 LOD 级别（使用成员变量以支持用户配置）
    selectLODLevel(m_lodController.calculateLODLevel(distance / m_sceneScale));
}

void PointCloudRendererOpenGL::setInteractionActive(bool active) {
    if (m_interactionActive == active) {
        return;
    }

    m_interactionActive = active;
    if (!m_lodEnabled || !m_lodBuffer.isValid()) {
        return;
    }
    m_lodBuffer.ensureLODLevels(m_lodController);

    if (active) {
        const int targetLevel = m_lodBuffer.originalPointCount() > m_interactionLODThreshold
                                    ? std::min(m_interactionLODLevel, LODController::MAX_LOD_LEVELS - 1)
                                    : 0;
        selectLODLevel(std::max(m_lodBuffer.currentLevel(), targetLevel));
    } else {
        selectLODLevel(m_lodController.calculateLODLevel(m_currentDistance / m_sceneScale));
    }
}

bool PointCloudRendererOpenGL::isValid() const {
    return m_buffer != nullptr && m_buffer->isValid() && m_pointCount > 0;
}

int PointCloudRendererOpenGL::activeLODLevel() const {
    return m_lodEnabled ? m_lodBuffer.currentLevel() : 0;
}

void PointCloudRendererOpenGL::selectLODLevel(int level) {
    if (!m_lodBuffer.isValid()) {
        m_buffer = nullptr;
        m_pointCount = 0;
        return;
    }

    level = std::max(0, std::min(level, LODController::MAX_LOD_LEVELS - 1));
    if (!m_lodEnabled) {
        level = 0;
    }

    const int oldLevel = activeLODLevel();
    const PointCloudGPUBuffer* oldBuffer = m_buffer;
    m_lodBuffer.setCurrentLevel(level);
    const PointCloudGPUBuffer* levelBuffer = m_lodEnabled ? m_lodBuffer.getLevel(level) : &m_lodBuffer.originalBuffer();
    m_buffer = levelBuffer;
    m_pointCount = levelBuffer ? levelBuffer->pointCount() : 0;
    if (oldLevel != level || oldBuffer != m_buffer) {
        m_buffersDirty = true;
    }
}

void PointCloudRendererOpenGL::render(const QMatrix4x4& viewMatrix, const QMatrix4x4& projectionMatrix) {
    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (!context) {
        return;
    }
    QOpenGLFunctions* f = context->functions();

    if (!m_initialized) {
        initializeGL();
    }

    // 无论点云是否为空都先清屏，避免 clearDisplay() 后残影冻结在视口中。
    f->glClearColor(m_backgroundColor.redF(), m_backgroundColor.greenF(), m_backgroundColor.blueF(), 1.0f);
    f->glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    if (!m_initialized || !m_program || !isValid()) {
        return;
    }

    // 上传缓冲区
    if (m_buffersDirty) {
        uploadBuffers();
        m_buffersDirty = false;
    }

    // 启用深度测试
    f->glEnable(GL_DEPTH_TEST);
    f->glDepthFunc(GL_LESS);

    // 启用点渲染（兼容性上下文额外启用 GL_POINT_SPRITE 以确保 gl_PointCoord 有效）
    f->glEnable(GL_VERTEX_PROGRAM_POINT_SIZE);
    if (!context->isOpenGLES() && context->format().profile() != QSurfaceFormat::CoreProfile) {
        constexpr GLenum kGlPointSprite = 0x8861;
        f->glEnable(kGlPointSprite);
    }

    m_program->bind();

    // 设置 uniform
    m_program->setUniformValue("uViewMatrix", viewMatrix);
    m_program->setUniformValue("uProjectionMatrix", projectionMatrix);
    m_program->setUniformValue("uPointSize", m_pointSize);

    // 颜色模式 + 颜色
    m_program->setUniformValue("uColorMode", static_cast<int>(m_colorMode));
    m_program->setUniformValue("uUniformColor",
                               QVector3D(m_uniformColor.redF(), m_uniformColor.greenF(), m_uniformColor.blueF()));

    // 高度着色范围
    if (m_colorMode == ColorMode::Height) {
        m_program->setUniformValue("uZMin", m_zMin);
        m_program->setUniformValue("uZMax", m_zMax);
    } else {
        m_program->setUniformValue("uZMin", 0.0f);
        m_program->setUniformValue("uZMax", 1.0f);
    }

    // Blinn-Phong 光照参数（视图空间坐标系：相机恒在原点，主光随相机偏右上方照射）
    const float lightDist = std::max(m_sceneScale * 2.0f, 10.0f);
    m_program->setUniformValue("uLightPos", QVector3D(0.35f * lightDist, 0.45f * lightDist, 1.0f * lightDist));
    m_program->setUniformValue("uLightColor", QVector3D(1.0f, 1.0f, 1.0f));
    m_program->setUniformValue("uViewPos", QVector3D(0.0f, 0.0f, 0.0f));
    m_program->setUniformValue("uAmbient", 0.28f);
    m_program->setUniformValue("uDiffuse", 0.62f);
    m_program->setUniformValue("uSpecular", 0.22f);
    m_program->setUniformValue("uShininess", 32.0f);

    // 绑定 VBO 并绘制；无对应 VBO 时显式禁用属性数组，防止读入旧/已删 VBO 状态。
    if (m_vboPositions) {
        f->glBindBuffer(GL_ARRAY_BUFFER, m_vboPositions);
        m_program->enableAttributeArray("aPosition");
        m_program->setAttributeBuffer("aPosition", GL_FLOAT, 0, 3, 0);
        f->glBindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        m_program->disableAttributeArray("aPosition");
    }

    // 颜色 VBO
    if (m_vboColors) {
        m_program->enableAttributeArray("aColor");
        f->glBindBuffer(GL_ARRAY_BUFFER, m_vboColors);
        m_program->setAttributeBuffer("aColor", GL_FLOAT, 0, 3, 0);
        f->glBindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        m_program->disableAttributeArray("aColor");
        m_program->setAttributeValue("aColor",
                                     QVector3D(m_uniformColor.redF(), m_uniformColor.greenF(), m_uniformColor.blueF()));
    }

    // 强度 VBO
    if (m_colorMode == ColorMode::Intensity && m_vboIntensities) {
        m_program->enableAttributeArray("aIntensity");
        f->glBindBuffer(GL_ARRAY_BUFFER, m_vboIntensities);
        m_program->setAttributeBuffer("aIntensity", GL_FLOAT, 0, 1, 0);
        f->glBindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        m_program->disableAttributeArray("aIntensity");
        m_program->setAttributeValue("aIntensity", 0.5f);
    }

    // 法向量
    if (m_vboNormals) {
        m_program->enableAttributeArray("aNormal");
        f->glBindBuffer(GL_ARRAY_BUFFER, m_vboNormals);
        m_program->setAttributeBuffer("aNormal", GL_FLOAT, 0, 3, 0);
        f->glBindBuffer(GL_ARRAY_BUFFER, 0);
    } else {
        m_program->disableAttributeArray("aNormal");
        m_program->setAttributeValue("aNormal", QVector3D(0, 0, 1));
    }

    // 绘制点云
    if (m_vboPositions) {
        f->glDrawArrays(GL_POINTS, 0, static_cast<GLsizei>(m_pointCount));
    }

    m_program->disableAttributeArray("aPosition");
    m_program->disableAttributeArray("aColor");
    m_program->disableAttributeArray("aIntensity");
    m_program->disableAttributeArray("aNormal");
    m_program->release();
}

void PointCloudRendererOpenGL::releaseGLResources() {
    cleanupBuffers();
    m_program.reset();
    m_initialized = false;
    m_buffersDirty = true;
}

void PointCloudRendererOpenGL::uploadBuffers() {
    if (!m_buffer || !m_initialized)
        return;

    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (!context) {
        return;
    }
    QOpenGLFunctions* f = context->functions();

    if (m_cacheInvalid) {
        cleanupBuffers();
    }

    const int level = activeLODLevel();
    VboSet& vbo = m_vboCache[level];
    if (!vbo.uploaded) {
        auto upload = [f](unsigned int& id, const std::vector<float>& data) {
            if (data.empty()) {
                return;
            }
            f->glGenBuffers(1, &id);
            f->glBindBuffer(GL_ARRAY_BUFFER, id);
            f->glBufferData(GL_ARRAY_BUFFER, data.size() * sizeof(float), data.data(), GL_STATIC_DRAW);
            f->glBindBuffer(GL_ARRAY_BUFFER, 0);
        };

        upload(vbo.positions, m_buffer->positions);
        upload(vbo.colors, m_buffer->colors);
        upload(vbo.normals, m_buffer->normals);
        upload(vbo.intensities, m_buffer->intensities);
        vbo.uploaded = true;
    }

    m_vboPositions = vbo.positions;
    m_vboColors = vbo.colors;
    m_vboNormals = vbo.normals;
    m_vboIntensities = vbo.intensities;
    m_buffersDirty = false;
}

void PointCloudRendererOpenGL::cleanupBuffers() {
    if (!m_initialized)
        return;

    QOpenGLContext* context = QOpenGLContext::currentContext();
    if (!context) {
        m_cacheInvalid = true;
        return;
    }
    QOpenGLFunctions* f = context->functions();

    for (VboSet& vbo : m_vboCache) {
        if (vbo.positions)
            f->glDeleteBuffers(1, &vbo.positions);
        if (vbo.colors)
            f->glDeleteBuffers(1, &vbo.colors);
        if (vbo.normals)
            f->glDeleteBuffers(1, &vbo.normals);
        if (vbo.intensities)
            f->glDeleteBuffers(1, &vbo.intensities);
        vbo = VboSet{};
    }

    m_vboPositions = 0;
    m_vboColors = 0;
    m_vboNormals = 0;
    m_vboIntensities = 0;
    m_cacheInvalid = false;
}

} // namespace DeepLux
