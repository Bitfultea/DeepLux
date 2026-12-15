#include "PlanarDegreePlugin.h"

#include "core/common/Logger.h"
#include "core/geometry/MeasurementData.h"
#include "plugins/hymson3d/common/Hymson3DAdapter.h"

#include <QVariant>
#include <cmath>
#include <mutex>

namespace DeepLux {

namespace {

void ensureHymsonLogBridgeInstalled() {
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

PlanarDegreePlugin::PlanarDegreePlugin(QObject* parent) : ModuleBase(parent) {
    m_moduleId = QStringLiteral("com.deeplux.plugin.hymson3d.planardegree");
    m_name = QStringLiteral("HymsonPlanarDegree");
    m_category = QStringLiteral("hymson3d");
    m_version = QStringLiteral("1.0.0");
    m_author = QStringLiteral("DeepLux Team");
    m_description = tr("基于 HymsonVision3D 的 3D 点云平面度评估与偏差热力图显示");

    m_defaultParams = QJsonObject{{QStringLiteral("toleranceThreshold"), 0.1},
                                  {QStringLiteral("useRansac"), false},
                                  {QStringLiteral("ransacDistanceThreshold"), 0.01},
                                  {QStringLiteral("ransacIterations"), 100},
                                  {QStringLiteral("colorizeByDeviation"), true}};
    m_params = m_defaultParams;
}

PlanarDegreePlugin::~PlanarDegreePlugin() = default;

bool PlanarDegreePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    ensureHymsonLogBridgeInstalled();
    return true;
}

void PlanarDegreePlugin::shutdown() {
    m_displayCloud.clear();
    m_hasDisplayCloud = false;
    m_lastPlanarDegree = 0.0;
    m_lastPass = false;
    ModuleBase::shutdown();
}

bool PlanarDegreePlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    error.clear();

    const QJsonValue tolVal = params.value(QStringLiteral("toleranceThreshold"));
    if (!tolVal.isDouble() || !std::isfinite(tolVal.toDouble()) || tolVal.toDouble() < 0.0001 ||
        tolVal.toDouble() > 1000.0) {
        error = tr("toleranceThreshold 必须在 [0.0001, 1000.0] 范围内");
        return false;
    }

    if (!params.value(QStringLiteral("useRansac")).isBool()) {
        error = tr("useRansac 必须为布尔值");
        return false;
    }

    const QJsonValue ransacDistVal = params.value(QStringLiteral("ransacDistanceThreshold"));
    if (!ransacDistVal.isDouble() || !std::isfinite(ransacDistVal.toDouble()) || ransacDistVal.toDouble() < 0.0001 ||
        ransacDistVal.toDouble() > 100.0) {
        error = tr("ransacDistanceThreshold 必须在 [0.0001, 100.0] 范围内");
        return false;
    }

    const QJsonValue iterVal = params.value(QStringLiteral("ransacIterations"));
    if (!iterVal.isDouble() || !std::isfinite(iterVal.toDouble()) ||
        std::floor(iterVal.toDouble()) != iterVal.toDouble() || iterVal.toInt() < 10 || iterVal.toInt() > 100000) {
        error = tr("ransacIterations 必须为 [10, 100000] 内的整数");
        return false;
    }

    if (!params.value(QStringLiteral("colorizeByDeviation")).isBool()) {
        error = tr("colorizeByDeviation 必须为布尔值");
        return false;
    }

    return true;
}

bool PlanarDegreePlugin::process(const ImageData& input, ImageData& output) {
    m_displayCloud.clear();
    m_hasDisplayCloud = false;
    m_lastPlanarDegree = 0.0;
    m_lastPass = false;

    if (!Hymson3DAdapter::isHymson3DAvailable()) {
        const QString message = tr("HymsonVision3D SDK 未启用，3D平面度检测不可用");
        emit errorOccurred(message);
        Logger::instance().warning(message, QStringLiteral("HymsonPlanarDegree"));
        return false;
    }

    QString cloudError;
    const auto cloudRef = MeasurementData::pointCloudRef(input, &cloudError);
    if (!cloudRef || cloudRef->isEmpty()) {
        const QString message =
            cloudError.isEmpty() ? tr("输入中未找到有效点云数据") : tr("输入点云无效: %1").arg(cloudError);
        emit errorOccurred(message);
        Logger::instance().error(message, QStringLiteral("HymsonPlanarDegree"));
        return false;
    }

    const QJsonObject params = currentParams();
    Hymson3DAdapter::PlanarDegreeOptions options;
    options.toleranceThreshold = params.value(QStringLiteral("toleranceThreshold")).toDouble(0.1);
    options.useRansac = params.value(QStringLiteral("useRansac")).toBool(false);
    options.ransacDistanceThreshold = params.value(QStringLiteral("ransacDistanceThreshold")).toDouble(0.01);
    options.ransacIterations = params.value(QStringLiteral("ransacIterations")).toInt(100);
    options.colorizeByDeviation = params.value(QStringLiteral("colorizeByDeviation")).toBool(true);

    Hymson3DAdapter::PointCloudView cloudView;
    cloudView.points = cloudRef->points.data();
    cloudView.pointCount = cloudRef->points.size();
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

    Hymson3DAdapter::PlanarDegreeResult algoResult = Hymson3DAdapter::runPlanarDegree(cloudView, options);
    if (!algoResult.status.ok) {
        const QString message = QString::fromStdString(algoResult.status.error);
        emit errorOccurred(message);
        Logger::instance().error(message, QStringLiteral("HymsonPlanarDegree"));
        return false;
    }

    output = input;
    output.setData(QStringLiteral("planar_degree"), algoResult.planarDegree);
    output.setData(QStringLiteral("pass"), algoResult.pass);
    output.setData(QStringLiteral("max_positive_dev"), algoResult.maxPositiveDeviation);
    output.setData(QStringLiteral("max_negative_dev"), algoResult.maxNegativeDeviation);
    output.setData(QStringLiteral("rms_dev"), algoResult.rmsDeviation);
    output.setData(QStringLiteral("point_count"), algoResult.pointCount);

    QVariantList planeList;
    planeList.reserve(9);
    for (double coord : algoResult.planeSamplePoints) {
        planeList.append(coord);
    }
    output.setData(QStringLiteral("plane"), planeList);

    if (options.colorizeByDeviation && !algoResult.coloredCloud.points.empty()) {
        m_displayCloud.points = std::move(algoResult.coloredCloud.points);
        m_displayCloud.colors = std::move(algoResult.coloredCloud.colors);
        if (cloudRef->hasNormals() && cloudRef->normals.size() == m_displayCloud.points.size()) {
            m_displayCloud.normals = cloudRef->normals;
        }
        m_hasDisplayCloud = true;
        MeasurementData::setPointCloud(output, PointCloudData(m_displayCloud));
    } else {
        m_displayCloud = *cloudRef;
        m_hasDisplayCloud = !m_displayCloud.isEmpty();
    }

    m_lastPlanarDegree = algoResult.planarDegree;
    m_lastPass = algoResult.pass;

    Logger::instance().info(QStringLiteral("平面度=%1, 判定=%2, +Dev=%3, -Dev=%4, RMS=%5, 点数=%6")
                                .arg(algoResult.planarDegree, 0, 'f', 4)
                                .arg(algoResult.pass ? QStringLiteral("PASS") : QStringLiteral("FAIL"))
                                .arg(algoResult.maxPositiveDeviation, 0, 'f', 4)
                                .arg(algoResult.maxNegativeDeviation, 0, 'f', 4)
                                .arg(algoResult.rmsDeviation, 0, 'f', 4)
                                .arg(algoResult.pointCount),
                            QStringLiteral("HymsonPlanarDegree"));
    return true;
}

IModule* PlanarDegreePlugin::cloneImpl() const {
    auto* clone = new PlanarDegreePlugin();
    clone->setParams(currentParams());
    return clone;
}

bool PlanarDegreePlugin::hasDisplayOutput() const {
    return m_hasDisplayCloud;
}

DisplayData PlanarDegreePlugin::getDisplayData() const {
    DisplayData data;
    if (m_hasDisplayCloud) {
        data.variant() = m_displayCloud;
        data.metadata().insert(QStringLiteral("plugin"), QStringLiteral("HymsonPlanarDegree"));
        data.metadata().insert(QStringLiteral("planar_degree"), m_lastPlanarDegree);
        data.metadata().insert(QStringLiteral("pass"), m_lastPass);
    }
    return data;
}

QString PlanarDegreePlugin::preferredViewport() const {
    return QString();
}

} // namespace DeepLux
