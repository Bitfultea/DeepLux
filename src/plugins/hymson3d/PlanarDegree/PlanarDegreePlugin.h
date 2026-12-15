#pragma once

#include "core/base/ModuleBase.h"
#include "core/display/DisplayData.h"
#include "core/display/IDisplayPort.h"

namespace DeepLux {

/**
 * @brief 端到端案例插件：打通 HymsonVision3D 算法层与 DeepLux UI/视窗层
 *
 * 工程示范要点：
 * 1. 本头文件与 .cpp 均不直接包含 HymsonVision3D 头文件，完全通过 Hymson3DAdapter 隔离 Qt 宏与第三方依赖；
 * 2. createConfigWidget() 返回 nullptr，参数表单与结果展示由 metadata.json + ModuleInspectorPanel 自动驱动；
 * 3. process() 使用 MeasurementData::pointCloudRef() 零拷贝读取点云，计算结果后写入端口契约，
 *    并通过 IDisplayPort 将带偏差热力图着色的点云渲染到 3D 视窗。
 */
class DEEPLUX_PLUGIN_API PlanarDegreePlugin : public ModuleBase, public IDisplayPort {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID DEEPLUX_MODULE_INTERFACE_IID FILE "metadata.json")
    Q_INTERFACES(DeepLux::IModule)

public:
    explicit PlanarDegreePlugin(QObject* parent = nullptr);
    ~PlanarDegreePlugin() override;

    QString moduleId() const override {
        return QStringLiteral("com.deeplux.plugin.hymson3d.planardegree");
    }
    QString name() const override {
        return QStringLiteral("HymsonPlanarDegree");
    }
    QString category() const override {
        return QStringLiteral("hymson3d");
    }
    QString version() const override {
        return QStringLiteral("1.0.0");
    }
    QString author() const override {
        return QStringLiteral("DeepLux Team");
    }
    QString description() const override {
        return tr("基于 HymsonVision3D 的 3D 点云平面度评估与偏差热力图显示");
    }

    bool initialize() override;
    void shutdown() override;
    QWidget* createConfigWidget() override {
        return nullptr;
    }

    // IDisplayPort interface
    bool hasDisplayOutput() const override;
    DisplayData getDisplayData() const override;
    QString preferredViewport() const override;

protected:
    bool process(const ImageData& input, ImageData& output) override;
    bool doValidateParams(const QJsonObject& params, QString& error) const override;
    IModule* cloneImpl() const override;

private:
    PointCloudData m_displayCloud;
    bool m_hasDisplayCloud = false;
    double m_lastPlanarDegree = 0.0;
    bool m_lastPass = false;
};

} // namespace DeepLux
