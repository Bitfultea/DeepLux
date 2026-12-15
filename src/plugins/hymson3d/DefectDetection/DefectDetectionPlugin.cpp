#include "DefectDetectionPlugin.h"

#include "core/common/ConfigWidgetHelper.h"
#include "core/common/Logger.h"
#include "core/geometry/MeasurementData.h"
#include "plugins/hymson3d/common/Hymson3DAdapter.h"

#include <QFormLayout>
#include <QGroupBox>
#include <QPointer>
#include <QVBoxLayout>
#include <cmath>
#include <mutex>

namespace DeepLux {

namespace {

void ensureDefectHymsonLogBridge() {
    static std::once_flag s_once;
    std::call_once(s_once, []() {
        Hymson3DAdapter::installHymsonLogBridge([](int level, const std::string& message) {
            const QString qmsg = QString::fromStdString(message);
            const QString tag = QStringLiteral("HymsonVision3D");
            switch (level) {
            case 0:
            case 1:
                Logger::instance().debug(qmsg, tag);
                break;
            case 2:
                Logger::instance().info(qmsg, tag);
                break;
            case 3:
                Logger::instance().warning(qmsg, tag);
                break;
            default:
                Logger::instance().error(qmsg, tag);
                break;
            }
        });
    });
}

} // namespace

DefectDetectionPlugin::DefectDetectionPlugin(QObject* parent) : ModuleBase(parent), m_hasDefects(false) {
    m_moduleId = "com.deeplux.plugin.defectdetection";
    m_name = tr("缺陷检测");
    m_category = "hymson3d";
    m_version = "1.0.0";
    m_author = "DeepLux Team";
    m_description = tr("基于HymsonVision3D的点云缺陷检测");

    m_defaultParams = QJsonObject{{"longNormalDegree", 30.0},
                                  {"longCurvatureThreshold", 0.02},
                                  {"rcornerNormalDegree", 30.0},
                                  {"rcornerCurvatureThreshold", 0.02},
                                  {"heightThreshold", 0.0},
                                  {"radius", 0.08},
                                  {"minPoints", 5},
                                  {"minDefectsSize", 500},
                                  {"debugMode", false}};
    m_params = m_defaultParams;
}

DefectDetectionPlugin::~DefectDetectionPlugin() {}

bool DefectDetectionPlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    ensureDefectHymsonLogBridge();
    qDebug() << "DefectDetectionPlugin initialized";
    Logger::instance().info("缺陷检测插件已初始化", "DefectDetection");
    return true;
}

void DefectDetectionPlugin::shutdown() {
    m_defectData.clear();
    m_hasDefects = false;
    ModuleBase::shutdown();
}

bool DefectDetectionPlugin::process(const ImageData& input, ImageData& output) {
    m_defectData.clear();
    m_hasDefects = false;

    if (!Hymson3DAdapter::isHymson3DAvailable()) {
        const QString message = tr("HymsonVision3D SDK 未启用，缺陷检测不可用");
        emit errorOccurred(message);
        Logger::instance().warning(message, "DefectDetection");
        return false;
    }

    QString cloudError;
    const auto cloudRef = MeasurementData::pointCloudRef(input, &cloudError);
    PointCloudData fallbackCloud;
    const PointCloudData* cloudPtr = cloudRef ? &(*cloudRef) : nullptr;
    if (!cloudPtr || cloudPtr->isEmpty()) {
        const QVariant displayValue = input.data("display_data");
        if (displayValue.canConvert<DisplayData>()) {
            const DisplayData displayData = displayValue.value<DisplayData>();
            if (const PointCloudData* cloud = displayData.pointCloudData()) {
                fallbackCloud = *cloud;
                cloudPtr = &fallbackCloud;
            }
        }
    }

    if (!cloudPtr || cloudPtr->isEmpty()) {
        Logger::instance().error("输入中未找到有效点云数据", "DefectDetection");
        output = input;
        output.setData("has_defects", false);
        output.setData("defect_count", 0);
        return false;
    }

    const QJsonObject params = currentParams();
    Hymson3DAdapter::PointCloudView cloudView;
    cloudView.points = cloudPtr->points.empty() ? nullptr : cloudPtr->points.data();
    cloudView.pointCount = cloudPtr->points.size();
    cloudView.normals = cloudPtr->normals.empty() ? nullptr : cloudPtr->normals.data();
    cloudView.normalCount = cloudPtr->normals.size();
    cloudView.colors = cloudPtr->colors.empty() ? nullptr : cloudPtr->colors.data();
    cloudView.colorCount = cloudPtr->colors.size();
    cloudView.intensities = cloudPtr->intensities.empty() ? nullptr : cloudPtr->intensities.data();
    cloudView.intensityCount = cloudPtr->intensities.size();
    cloudView.labels = cloudPtr->labels.empty() ? nullptr : cloudPtr->labels.data();
    cloudView.labelCount = cloudPtr->labels.size();
    cloudView.raster.width = input.isValid() ? static_cast<size_t>(input.width()) : 0;
    cloudView.raster.height = input.isValid() ? static_cast<size_t>(input.height()) : 0;
    const auto readScale = [&input](const char* key) {
        bool ok = false;
        const double v = input.data(QLatin1String(key)).toDouble(&ok);
        return (ok && std::isfinite(v) && v > 0.0) ? v : 1.0;
    };
    cloudView.raster.scaleX = readScale("point_scale_x");
    cloudView.raster.scaleY = readScale("point_scale_y");
    cloudView.raster.scaleZ = readScale("point_scale_z");

    Hymson3DAdapter::DefectDetectionOptions options;
    options.normalDegree = static_cast<float>(params["longNormalDegree"].toDouble(30.0));
    options.curvatureThreshold = static_cast<float>(params["longCurvatureThreshold"].toDouble(0.02));
    options.heightThreshold = static_cast<float>(params["heightThreshold"].toDouble(0.0));
    options.radius = static_cast<float>(params["radius"].toDouble(0.08));
    options.minDefectsSize = params["minDefectsSize"].toInt(500);
    options.debugMode = params["debugMode"].toBool(false);

    Hymson3DAdapter::DefectDetectionResult algoResult =
        Hymson3DAdapter::runSmoothSurfaceDefectDetection(cloudView, options);
    if (!algoResult.status.ok) {
        const QString errMsg = QString::fromStdString(algoResult.status.error);
        emit errorOccurred(errMsg);
        Logger::instance().error(errMsg, "DefectDetection");
        output = input;
        output.setData("has_defects", false);
        output.setData("defect_count", 0);
        return false;
    }

    m_defectData.points = std::move(algoResult.defectCloud.points);
    m_defectData.normals = std::move(algoResult.defectCloud.normals);
    m_defectData.colors = std::move(algoResult.defectCloud.colors);
    m_defectData.intensities = std::move(algoResult.defectCloud.intensities);
    m_defectData.labels = std::move(algoResult.defectCloud.labels);

    m_hasDefects = !m_defectData.isEmpty();
    output = input;
    output.setData("defect_point_cloud", MeasurementData::makePointCloudVariant(PointCloudData(m_defectData)));
    output.setData("has_defects", m_hasDefects);
    output.setData("defect_count", static_cast<int>(m_defectData.size()));

    if (m_hasDefects) {
        Logger::instance().info(QString("检测到 %1 个缺陷点").arg(m_defectData.size()), "DefectDetection");
    } else {
        Logger::instance().info("未检测到缺陷", "DefectDetection");
    }

    return true;
}

bool DefectDetectionPlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    error.clear();
    auto checkNum = [&params, &error](const char* key, double lo, double hi, bool isInt) {
        const QJsonValue v = params.value(QLatin1String(key));
        if (!v.isDouble() || !std::isfinite(v.toDouble())) {
            error = QStringLiteral("%1 必须为有限数值").arg(QLatin1String(key));
            return false;
        }
        const double d = v.toDouble();
        if (d < lo || d > hi || (isInt && std::floor(d) != d)) {
            error = QStringLiteral("%1 超出允许范围 [%2, %3]").arg(QLatin1String(key)).arg(lo).arg(hi);
            return false;
        }
        return true;
    };

    if (!checkNum("longNormalDegree", 0.0, 90.0, false) || !checkNum("longCurvatureThreshold", 0.0, 1.0, false) ||
        !checkNum("rcornerNormalDegree", 0.0, 90.0, false) || !checkNum("rcornerCurvatureThreshold", 0.0, 1.0, false) ||
        !checkNum("heightThreshold", -1000.0, 1000.0, false) || !checkNum("radius", 0.001, 100.0, false) ||
        !checkNum("minPoints", 1.0, 10000.0, true) || !checkNum("minDefectsSize", 1.0, 1000000.0, true)) {
        return false;
    }
    if (!params.value(QLatin1String("debugMode")).isBool()) {
        error = tr("debugMode 必须为布尔值");
        return false;
    }
    return true;
}

QWidget* DefectDetectionPlugin::createConfigWidget() {
    ConfigWidgetHelper factory(true); // 默认深色主题

    QWidget* widget = new QWidget();
    factory.applyContainerStyle(widget);
    QVBoxLayout* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    // 长边缺陷参数
    QGroupBox* longEdgeGroup = new QGroupBox(tr("长边缺陷参数"));
    longEdgeGroup->setStyleSheet(R"(
        QGroupBox {
            font-weight: bold;
            color: #e8f4f8;
            border: 1px solid #2d3748;
            border-radius: 6px;
            margin-top: 12px;
            padding-top: 12px;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 12px;
            padding: 0 4px;
        }
    )");
    QFormLayout* longLayout = new QFormLayout(longEdgeGroup);
    longLayout->setSpacing(8);
    longLayout->setContentsMargins(12, 8, 12, 12);

    QDoubleSpinBox* longNormalSpin = factory.createDoubleSpinBox(0, 90, m_params["longNormalDegree"].toDouble(), 2);
    longNormalSpin->setSuffix(" deg");
    longLayout->addRow(factory.createLabel(tr("法向量角度阈值:")), longNormalSpin);

    QDoubleSpinBox* longCurveSpin = factory.createDoubleSpinBox(0, 1, m_params["longCurvatureThreshold"].toDouble(), 4);
    longLayout->addRow(factory.createLabel(tr("曲率阈值:")), longCurveSpin);

    // 角落缺陷参数
    QGroupBox* cornerGroup = new QGroupBox(tr("角落缺陷参数"));
    cornerGroup->setStyleSheet(R"(
        QGroupBox {
            font-weight: bold;
            color: #e8f4f8;
            border: 1px solid #2d3748;
            border-radius: 6px;
            margin-top: 12px;
            padding-top: 12px;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 12px;
            padding: 0 4px;
        }
    )");
    QFormLayout* cornerLayout = new QFormLayout(cornerGroup);
    cornerLayout->setSpacing(8);
    cornerLayout->setContentsMargins(12, 8, 12, 12);

    QDoubleSpinBox* cornerNormalSpin =
        factory.createDoubleSpinBox(0, 90, m_params["rcornerNormalDegree"].toDouble(), 2);
    cornerNormalSpin->setSuffix(" deg");
    cornerLayout->addRow(factory.createLabel(tr("法向量角度阈值:")), cornerNormalSpin);

    QDoubleSpinBox* cornerCurveSpin =
        factory.createDoubleSpinBox(0, 1, m_params["rcornerCurvatureThreshold"].toDouble(), 4);
    cornerLayout->addRow(factory.createLabel(tr("曲率阈值:")), cornerCurveSpin);

    // 通用参数
    QGroupBox* commonGroup = new QGroupBox(tr("通用参数"));
    commonGroup->setStyleSheet(R"(
        QGroupBox {
            font-weight: bold;
            color: #e8f4f8;
            border: 1px solid #2d3748;
            border-radius: 6px;
            margin-top: 12px;
            padding-top: 12px;
        }
        QGroupBox::title {
            subcontrol-origin: margin;
            left: 12px;
            padding: 0 4px;
        }
    )");
    QFormLayout* commonLayout = new QFormLayout(commonGroup);
    commonLayout->setSpacing(8);
    commonLayout->setContentsMargins(12, 8, 12, 12);

    QDoubleSpinBox* heightSpin = factory.createDoubleSpinBox(-1, 1, m_params["heightThreshold"].toDouble(), 4);
    heightSpin->setSuffix(" m");
    commonLayout->addRow(factory.createLabel(tr("高度阈值:")), heightSpin);

    QDoubleSpinBox* radiusSpin = factory.createDoubleSpinBox(0.001, 1, m_params["radius"].toDouble(), 3);
    radiusSpin->setSuffix(" m");
    commonLayout->addRow(factory.createLabel(tr("搜索半径:")), radiusSpin);

    QSpinBox* minPointsSpin = factory.createSpinBox(1, 1000, m_params["minPoints"].toInt());
    commonLayout->addRow(factory.createLabel(tr("最小点数:")), minPointsSpin);

    QSpinBox* minDefectsSpin = factory.createSpinBox(1, 10000, m_params["minDefectsSize"].toInt());
    commonLayout->addRow(factory.createLabel(tr("最小缺陷尺寸:")), minDefectsSpin);

    QCheckBox* debugCheck = factory.createCheckBox(tr("调试模式"), m_params["debugMode"].toBool());
    commonLayout->addRow(factory.createLabel(tr("")), debugCheck);

    layout->addWidget(longEdgeGroup);
    layout->addWidget(cornerGroup);
    layout->addWidget(commonGroup);
    layout->addStretch();

    // 信号连接
    QPointer<DefectDetectionPlugin> pluginPtr(this);

    connect(longNormalSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), [pluginPtr](double v) {
        if (pluginPtr)
            pluginPtr->m_params["longNormalDegree"] = v;
    });
    connect(longCurveSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), [pluginPtr](double v) {
        if (pluginPtr)
            pluginPtr->m_params["longCurvatureThreshold"] = v;
    });
    connect(cornerNormalSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), [pluginPtr](double v) {
        if (pluginPtr)
            pluginPtr->m_params["rcornerNormalDegree"] = v;
    });
    connect(cornerCurveSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), [pluginPtr](double v) {
        if (pluginPtr)
            pluginPtr->m_params["rcornerCurvatureThreshold"] = v;
    });
    connect(heightSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), [pluginPtr](double v) {
        if (pluginPtr)
            pluginPtr->m_params["heightThreshold"] = v;
    });
    connect(radiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), [pluginPtr](double v) {
        if (pluginPtr)
            pluginPtr->m_params["radius"] = v;
    });
    connect(minPointsSpin, QOverload<int>::of(&QSpinBox::valueChanged), [pluginPtr](int v) {
        if (pluginPtr)
            pluginPtr->m_params["minPoints"] = v;
    });
    connect(minDefectsSpin, QOverload<int>::of(&QSpinBox::valueChanged), [pluginPtr](int v) {
        if (pluginPtr)
            pluginPtr->m_params["minDefectsSize"] = v;
    });
    connect(debugCheck, &QCheckBox::toggled, [pluginPtr](bool v) {
        if (pluginPtr)
            pluginPtr->m_params["debugMode"] = v;
    });

    return widget;
}

IModule* DefectDetectionPlugin::cloneImpl() const {
    DefectDetectionPlugin* clone = new DefectDetectionPlugin();
    clone->setParams(currentParams());
    return clone;
}

bool DefectDetectionPlugin::hasDisplayOutput() const {
    return m_hasDefects;
}

DisplayData DefectDetectionPlugin::getDisplayData() const {
    DisplayData data;
    if (m_hasDefects) {
        data.variant() = m_defectData;
        data.metadata()["plugin"] = QStringLiteral("DefectDetectionPlugin");
        data.metadata()["defectCount"] = static_cast<int>(m_defectData.size());
    }
    return data;
}

QString DefectDetectionPlugin::preferredViewport() const {
    return QString(); // Empty means any available viewport
}

} // namespace DeepLux
