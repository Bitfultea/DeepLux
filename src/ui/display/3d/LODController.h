#pragma once

#include <array>
#include <cstddef>

namespace DeepLux {

/**
 * @brief LOD 控制器
 *
 * 根据相机距离计算合适的 LOD 级别
 */
class LODController {
public:
    // LOD 级别数量
    static constexpr int MAX_LOD_LEVELS = 4;

    // 相机距离 / 点云包围盒对角线
    static constexpr std::array<float, MAX_LOD_LEVELS> DEFAULT_DISTANCES = {1.0f, 2.5f, 5.0f, 9.0f};

    // 默认采样率
    static constexpr std::array<float, MAX_LOD_LEVELS> DEFAULT_SAMPLE_RATES = {1.0f, 0.5f, 0.25f, 0.125f};

    // 默认点数预算（现代 OpenGL 静态 VBO 可流畅渲染 100 万点，避免常规扫描被过早抽稀）
    static constexpr size_t DEFAULT_POINT_BUDGET = 1000000;

    LODController();

    /**
     * @brief 根据相机距离计算 LOD 级别
     * @param cameraDistance 相机距离与场景对角线的比值
     * @return LOD 级别 (0 = 最高细节)
     */
    int calculateLODLevel(float cameraDistance) const;

    /**
     * @brief 设置距离阈值（必须按升序排列）
     */
    void setDistanceThresholds(const std::array<float, MAX_LOD_LEVELS>& thresholds);

    /**
     * @brief 获取距离阈值
     */
    const std::array<float, MAX_LOD_LEVELS>& distanceThresholds() const {
        return m_distanceThresholds;
    }

    /**
     * @brief 设置/获取 LOD 是否启用
     */
    void setEnabled(bool enabled) {
        m_enabled = enabled;
    }
    bool isEnabled() const {
        return m_enabled;
    }

    /**
     * @brief 点数预算（用于采样计算）
     */
    void setPointBudget(size_t budget) {
        m_pointBudget = budget;
    }
    size_t pointBudget() const {
        return m_pointBudget;
    }

    /**
     * @brief 获取指定 LOD 级别的目标点数
     * @param originalCount 原始点数
     * @param level LOD 级别
     */
    size_t getTargetPointCount(size_t originalCount, int level) const;

private:
    std::array<float, MAX_LOD_LEVELS> m_distanceThresholds = DEFAULT_DISTANCES;
    bool m_enabled = true;
    size_t m_pointBudget = DEFAULT_POINT_BUDGET;
};

} // namespace DeepLux
