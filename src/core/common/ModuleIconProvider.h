#pragma once

#include <QColor>
#include <QIcon>
#include <QMap>

namespace DeepLux {

/**
 * @brief 模块图标运行时生成器
 *
 * 根据模块 category 和名称生成统一风格的图标。
 * 替代 metadata.json 中的 emoji 或缺失的 PNG。
 */
class ModuleIconProvider {
public:
    static ModuleIconProvider& instance();

    /**
     * @brief 为指定模块获取或生成图标
     * @param moduleId 模块 ID（如 GrabImage）
     * @param category 模块分类（如 image_processing）
     * @param colorCategory 可选的显示分组颜色；工具箱图标使用所在分组颜色
     * @return 32x32 的分类色图标
     */
    QIcon iconFor(const QString& moduleId, const QString& category, const QString& colorCategory = QString());

    /**
     * @brief 直接从 PNG 文件加载图标（回退方案）
     */
    static QIcon fromPngFile(const QString& filePath);

private:
    ModuleIconProvider() = default;
    QColor colorForCategory(const QString& category) const;

    QMap<QString, QIcon> m_cache;
};

} // namespace DeepLux
