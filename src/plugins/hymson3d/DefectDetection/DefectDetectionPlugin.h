#pragma once

#include "core/base/ModuleBase.h"
#include "core/display/DisplayData.h"
#include "core/display/IDisplayPort.h"

namespace DeepLux {

class DEEPLUX_PLUGIN_API DefectDetectionPlugin : public ModuleBase, public IDisplayPort {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID DEEPLUX_MODULE_INTERFACE_IID FILE "metadata.json")
    Q_INTERFACES(DeepLux::IModule)

public:
    explicit DefectDetectionPlugin(QObject* parent = nullptr);
    ~DefectDetectionPlugin() override;

    QString moduleId() const override {
        return QStringLiteral("com.deeplux.plugin.defectdetection");
    }
    QString name() const override {
        return tr("缺陷检测");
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
        return tr("基于HymsonVision3D的点云缺陷检测");
    }

    bool initialize() override;
    void shutdown() override;
    QWidget* createConfigWidget() override;

    // IDisplayPort interface
    bool hasDisplayOutput() const override;
    DisplayData getDisplayData() const override;
    QString preferredViewport() const override;

protected:
    bool process(const ImageData& input, ImageData& output) override;
    bool doValidateParams(const QJsonObject& params, QString& error) const override;
    IModule* cloneImpl() const override;

private:
    // 检测结果
    PointCloudData m_defectData;
    bool m_hasDefects = false;
};

} // namespace DeepLux
