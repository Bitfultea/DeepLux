#pragma once

#include "IPointCloudRenderer.h"
#include "LODController.h"
#include "PointCloudGPUBuffer.h"
#include "PointCloudLODBuffer.h"

#include <QMatrix4x4>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <array>
#include <memory>

namespace DeepLux {

/**
 * @brief OpenGL 点云渲染器
 *
 * 使用 OpenGL VBO 实现高效点云渲染，支持 LOD
 */
class PointCloudRendererOpenGL : public IPointCloudRenderer, protected QOpenGLFunctions {
public:
    PointCloudRendererOpenGL();
    ~PointCloudRendererOpenGL() override;

    // IPointCloudRenderer
    void setPointCloud(const PointCloudGPUBuffer& buffer) override;
    void setPointCloud(const PointCloudGPUBuffer& buffer, bool enableLOD) override;
    void clear() override;
    void setBackgroundColor(const QColor& color) override;
    void scheduleRedraw() override;
    void setPointSize(float size) override;
    void setColorMode(ColorMode mode) override;
    ColorMode colorMode() const override {
        return m_colorMode;
    }
    void setUniformColor(const QColor& color) override;
    void render(const QMatrix4x4& viewMatrix, const QMatrix4x4& projectionMatrix) override;
    bool isValid() const override;

    // LOD 支持
    void setLODEnabled(bool enabled) override;
    bool isLODEnabled() const override {
        return m_lodEnabled;
    }
    void updateLODForDistance(float distance) override;
    int currentLODLevel() const override {
        return m_lodBuffer.currentLevel();
    }
    size_t currentPointCount() const {
        return m_pointCount;
    }

    void setInteractionActive(bool active);
    bool isInteractionActive() const {
        return m_interactionActive;
    }
    void setInteractionLODThreshold(size_t pointThreshold) {
        m_interactionLODThreshold = pointThreshold;
    }
    size_t interactionLODThreshold() const {
        return m_interactionLODThreshold;
    }
    float heightMinimum() const {
        return m_zMin;
    }
    float heightMaximum() const {
        return m_zMax;
    }

    /**
     * @brief 获取 LOD 控制器引用（用于配置距离阈值等）
     */
    LODController& lodController() {
        return m_lodController;
    }
    const LODController& lodController() const {
        return m_lodController;
    }

    /**
     * @brief 初始化 OpenGL 资源
     * 必须在有效的 OpenGL 上下文中调用
     */
    void initializeGL();
    /**
     * @brief 释放当前上下文的 OpenGL 资源并重置初始化状态，供上下文重建前调用
     */
    void releaseGLResources();

private:
    struct VboSet {
        unsigned int positions = 0;
        unsigned int colors = 0;
        unsigned int normals = 0;
        unsigned int intensities = 0;
        bool uploaded = false;
    };

    void uploadBuffers();
    void cleanupBuffers();
    void selectLODLevel(int level);
    int activeLODLevel() const;

    // VBO IDs
    unsigned int m_vboPositions = 0;
    unsigned int m_vboColors = 0;
    unsigned int m_vboNormals = 0;
    unsigned int m_vboIntensities = 0;
    std::unique_ptr<QOpenGLShaderProgram> m_program;

    // 当前数据
    const PointCloudGPUBuffer* m_buffer = nullptr;
    size_t m_pointCount = 0;
    float m_zMin = 0;
    float m_zMax = 1;
    float m_sceneScale = 1.0f;

    // LOD 支持
    PointCloudLODBuffer m_lodBuffer;
    LODController m_lodController; // 用户可配置的 LOD 控制器
    bool m_lodEnabled = true;
    float m_currentDistance = 0.0f;
    bool m_interactionActive = false;
    int m_interactionLODLevel = 1;
    size_t m_interactionLODThreshold = LODController::DEFAULT_POINT_BUDGET;

    // 渲染参数
    float m_pointSize = 2.0f;
    ColorMode m_colorMode = ColorMode::Uniform;
    QColor m_uniformColor = Qt::white;
    QColor m_backgroundColor = Qt::darkGray;

    std::array<VboSet, LODController::MAX_LOD_LEVELS> m_vboCache;

    // 脏标记
    bool m_buffersDirty = true;
    bool m_cacheInvalid = false;
    bool m_initialized = false;
};

// 顶点着色器（Blinn-Phong 光照）
const char* const POINT_CLOUD_VERTEX_SHADER = R"(
    #version 130
    attribute vec3 aPosition;
    attribute vec3 aColor;
    attribute vec3 aNormal;
    attribute float aIntensity;

    uniform mat4 uViewMatrix;
    uniform mat4 uProjectionMatrix;
    uniform float uPointSize;
    uniform int uColorMode;
    uniform vec3 uUniformColor;
    uniform float uZMin;
    uniform float uZMax;

    varying vec3 vColor;
    varying vec3 vNormal;
    varying vec3 vWorldPos;

    vec3 heightColor(float z) {
        float range = max(uZMax - uZMin, max(abs(uZMin), abs(uZMax)) * 0.000001);
        float t = clamp((z - uZMin) / max(range, 0.000001), 0.0, 1.0);
        // Turbo 感知均匀色表多项式近似（高对比度工业深度伪彩）
        const vec4 kRedVec4 = vec4(0.13572138, 4.61539260, -42.66032258, 132.13108234);
        const vec4 kGreenVec4 = vec4(0.09140261, 2.19418839, 4.84296658, -14.18503333);
        const vec4 kBlueVec4 = vec4(0.10667330, 12.64194608, -60.58204836, 110.36276771);
        const vec2 kRedVec2 = vec2(-152.94239396, 59.28637943);
        const vec2 kGreenVec2 = vec2(4.27729857, 2.82956604);
        const vec2 kBlueVec2 = vec2(-89.90310912, 27.34824973);
        vec4 v4 = vec4(1.0, t, t * t, t * t * t);
        vec2 v2 = v4.zw * v4.z;
        return clamp(vec3(
            dot(v4, kRedVec4) + dot(v2, kRedVec2),
            dot(v4, kGreenVec4) + dot(v2, kGreenVec2),
            dot(v4, kBlueVec4) + dot(v2, kBlueVec2)
        ), 0.0, 1.0);
    }

    void main() {
        vec4 worldPos = uViewMatrix * vec4(aPosition, 1.0);
        gl_Position = uProjectionMatrix * worldPos;
        gl_PointSize = uPointSize;
        vNormal = mat3(uViewMatrix) * aNormal;
        vWorldPos = worldPos.xyz;

        if (uColorMode == 0) {
            vColor = uUniformColor;
        } else if (uColorMode == 1) {
            vColor = aColor;
        } else if (uColorMode == 2) {
            vColor = heightColor(aPosition.z);
        } else if (uColorMode == 3) {
            float t = clamp(aIntensity, 0.0, 1.0);
            vColor = vec3(t);
        } else if (uColorMode == 4) {
            vec3 n = normalize(vNormal);
            vColor = n * 0.5 + 0.5;
        } else {
            vColor = aColor;
        }
    }
)";

const char* const POINT_CLOUD_FRAGMENT_SHADER = R"(
    #version 130
    varying vec3 vColor;
    varying vec3 vNormal;
    varying vec3 vWorldPos;

    uniform int uColorMode;
    uniform float uPointSize;
    uniform vec3 uLightPos;
    uniform vec3 uLightColor;
    uniform vec3 uViewPos;
    uniform float uAmbient;
    uniform float uDiffuse;
    uniform float uSpecular;
    uniform float uShininess;

    void main() {
        // 点径较大时裁切为圆形点片并叠加轻微球面明暗，避免硬边方块颗粒感
        float discShade = 1.0;
        if (uPointSize > 2.0) {
            vec2 pc = gl_PointCoord * 2.0 - 1.0;
            float r2 = dot(pc, pc);
            if (r2 > 1.0) {
                discard;
            }
            discShade = mix(1.0, 1.0 - 0.14 * r2, smoothstep(2.0, 4.0, uPointSize));
        }

        if (uColorMode != 5) {
            gl_FragColor = vec4(vColor * discShade, 1.0);
            return;
        }

        if (length(vNormal) < 0.01) {
            gl_FragColor = vec4(vColor * discShade, 1.0);
            return;
        }

        // vWorldPos / vNormal 位于视图空间，与视图空间 uViewPos/uLightPos 同坐标系；
        // 双面法向翻转确保背面或未定向点云不会发黑。
        vec3 viewDir = normalize(uViewPos - vWorldPos);
        vec3 normal = normalize(vNormal);
        if (dot(normal, viewDir) < 0.0) {
            normal = -normal;
        }

        vec3 lightDir = normalize(uLightPos - vWorldPos);
        vec3 fillDir = normalize(vec3(-0.6, -0.35, 0.7));

        vec3 ambient = uAmbient * uLightColor;
        float diff = max(dot(normal, lightDir), 0.0);
        float fill = max(dot(normal, fillDir), 0.0) * 0.16;
        vec3 diffuse = (uDiffuse * diff + fill) * uLightColor;

        vec3 halfwayDir = normalize(lightDir + viewDir);
        float spec = pow(max(dot(normal, halfwayDir), 0.0), uShininess);
        vec3 specular = uSpecular * spec * uLightColor;

        vec3 result = clamp((ambient + diffuse) * vColor + specular, 0.0, 1.0) * discShade;
        gl_FragColor = vec4(result, 1.0);
    }
)";

} // namespace DeepLux
