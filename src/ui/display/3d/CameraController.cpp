#include "CameraController.h"

#include <algorithm>
#include <cmath>

namespace DeepLux {

CameraController::CameraController()
    : m_center(0, 0, 0), m_eye(0, 0, 5), m_up(0, 1, 0), m_fov(45.0f), m_near(0.1f), m_far(1000.0f), m_azimuth(0.0f),
      m_elevation(0.0f), m_distance(5.0f), m_framedCenter(0, 0, 0), m_framedDistance(5.0f), m_framedFar(1000.0f) {}

void CameraController::orbit(float deltaAzimuth, float deltaElevation) {
    m_azimuth += deltaAzimuth;
    m_elevation += deltaElevation;

    // 限制仰角避免万向锁
    const float PI = static_cast<float>(M_PI);
    m_elevation = std::max(-PI / 2.0f + 0.01f, std::min(PI / 2.0f - 0.01f, m_elevation));

    updateEyeFromAngles();
}

void CameraController::pan(float deltaX, float deltaY) {
    // 计算相机的右向量和上向量
    QVector3D forward = (m_center - m_eye).normalized();
    QVector3D right = QVector3D::crossProduct(forward, m_up).normalized();
    QVector3D up = QVector3D::crossProduct(right, forward).normalized();

    // 在视平面内平移
    float scale = m_distance * 0.002f; // 缩放因子
    QVector3D offset = right * deltaX * scale + up * deltaY * scale;
    m_center += offset;
    m_eye += offset;
    updateClipPlanes();
}

void CameraController::zoom(float delta) {
    m_distance *= std::exp(-delta * 0.1f);
    const float minDistance = std::max(m_sceneRadius * 0.002f, 0.001f);
    const float maxDistance = std::max(m_framedFar * 50.0f, 100000.0f);
    m_distance = std::clamp(m_distance, minDistance, maxDistance);
    updateEyeFromAngles();
}

void CameraController::reset() {
    m_azimuth = 0.0f;
    m_elevation = 0.0f;
    m_distance = m_framedDistance;
    m_center = m_framedCenter;
    m_far = m_framedFar;
    m_autoClipPlanes = true;
    updateEyeFromAngles();
}

void CameraController::setTarget(const QVector3D& center) {
    m_center = center;
    updateEyeFromAngles();
}

float CameraController::distance() const {
    return m_distance;
}

void CameraController::frameData(const QVector3D& bboxMin, const QVector3D& bboxMax) {
    QVector3D size = bboxMax - bboxMin;
    if (size.length() < 0.0001f) {
        m_center = QVector3D(0, 0, 0);
        m_distance = 5.0f;
        m_far = 1000.0f;
        m_near = 0.1f;
        m_framedCenter = QVector3D(0, 0, 0);
        m_framedDistance = 5.0f;
        m_framedFar = 1000.0f;
        m_sceneRadius = 2.5f;
        m_azimuth = 0.0f;
        m_elevation = 0.0f;
        m_autoClipPlanes = true;
        updateEyeFromAngles();
        return;
    }
    float diagonal = size.length();
    m_sceneRadius = std::max(diagonal * 0.5f, 1e-4f);
    m_center = (bboxMin + bboxMax) * 0.5f;
    float fovRad = m_fov * static_cast<float>(M_PI) / 180.0f;
    m_distance = (diagonal * 0.5f) / std::tan(fovRad * 0.5f) * 0.7f;
    const float minFrameDist = std::min(0.5f, m_sceneRadius * 0.25f);
    const float maxFrameDist = std::max(5000.0f, m_sceneRadius * 10.0f);
    m_distance = std::clamp(m_distance, minFrameDist, maxFrameDist);
    m_framedCenter = m_center;
    m_framedDistance = m_distance;
    m_framedFar = std::max(diagonal * 4.0f, 10.0f);
    m_azimuth = 0.0f;
    m_elevation = 0.0f;
    m_autoClipPlanes = true;
    updateEyeFromAngles();
}

QMatrix4x4 CameraController::viewMatrix() const {
    QMatrix4x4 view;
    view.lookAt(m_eye, m_center, m_up);
    return view;
}

QMatrix4x4 CameraController::projectionMatrix(float aspectRatio) const {
    QMatrix4x4 projection;
    projection.perspective(m_fov, aspectRatio, m_near, m_far);
    return projection;
}

void CameraController::updateEyeFromAngles() {
    float x = m_distance * std::cos(m_elevation) * std::sin(m_azimuth);
    float y = m_distance * std::sin(m_elevation);
    float z = m_distance * std::cos(m_elevation) * std::cos(m_azimuth);

    m_eye = QVector3D(x, y, z) + m_center;

    // 保持 up 向量大致向上
    if (std::abs(m_elevation) > M_PI / 2.0f - 0.1f) {
        m_up = QVector3D(0, 1, 0);
    } else {
        m_up = QVector3D(0, 1, 0);
    }

    updateClipPlanes();
}

void CameraController::updateClipPlanes() {
    if (!m_autoClipPlanes) {
        return;
    }

    const float distToCloud = (m_eye - m_framedCenter).length();
    const float maxSceneDist = std::max(m_distance, distToCloud) + m_sceneRadius;
    m_far = std::max({m_framedFar, maxSceneDist * 2.0f, 10.0f});

    // 远平面随相机拉远动态扩展，同时按比例抬高近平面以维持 24-bit 深度缓冲精度且不裁切前景
    const float targetNear = std::max(m_far * 1e-4f, m_distance * 1e-3f);
    const float frontClearance =
        distToCloud > m_sceneRadius * 1.05f ? (distToCloud - m_sceneRadius) * 0.5f : m_distance * 0.1f;
    const float maxSafeNear = std::min(m_distance * 0.1f, frontClearance);
    m_near = std::clamp(targetNear, 1e-4f, std::max(maxSafeNear, 1e-4f));
}

} // namespace DeepLux
