#include "core/base/ModuleBase.h"
#include "core/deeplux/DataContract.h"
#include "core/display/IDisplayPort.h"
#include "core/geometry/MeasurementData.h"
#include "core/interface/IModule.h"
#include "core/manager/PluginManager.h"
#include "core/model/ImageData.h"
#include "ui/widgets/ModuleInspectorPanel.h"

#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <cmath>
#include <vector>

using namespace DeepLux;

namespace {

bool installPlugin(const QString& pluginRoot, const QString& name, const QString& metaSrc, const QString& libSrc) {
    QDir root(pluginRoot);
    if (!root.mkpath(name)) {
        return false;
    }
    QDir dir(root.filePath(name));
    if (!QFileInfo::exists(metaSrc) || !QFileInfo::exists(libSrc)) {
        return false;
    }
    const QString destLib = dir.filePath(QFileInfo(libSrc).fileName());
    QFile::remove(dir.filePath(QStringLiteral("metadata.json")));
    QFile::remove(destLib);
    return QFile::copy(metaSrc, dir.filePath(QStringLiteral("metadata.json"))) && QFile::copy(libSrc, destLib);
}

ImageData makeSyntheticPlanarCloud(bool withBumpAndDent, const Eigen::Vector3d& offset = Eigen::Vector3d::Zero()) {
    PointCloudData cloud;
    const int n = 20;
    cloud.points.reserve(static_cast<size_t>(n * n));
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            double z = 0.0;
            if (withBumpAndDent && x == 5 && y == 5) {
                z = 0.25;
            } else if (withBumpAndDent && x == 14 && y == 14) {
                z = -0.15;
            }
            cloud.points.emplace_back(offset.x() + static_cast<double>(x) * 0.1,
                                      offset.y() + static_cast<double>(y) * 0.1, offset.z() + z);
        }
    }
    ImageData data;
    MeasurementData::setPointCloud(data, std::move(cloud));
    return data;
}

#ifdef TEST_HYMSON3D_ENABLED
QString findResultFieldText(ModuleInspectorPanel& panel, const QString& fieldLabel) {
    const QList<QLabel*> labels = panel.findChildren<QLabel*>();
    for (QLabel* candidate : labels) {
        if (candidate->property("fieldLabel").toString() == fieldLabel) {
            return candidate->text();
        }
    }
    return QString();
}
#endif

} // namespace

class TestHymson3DPlugins : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_appDir;

private slots:
    void initTestCase() {
        QVERIFY(m_appDir.isValid());
        qputenv("DEEPLUX_APP_DATA_DIR", m_appDir.path().toLocal8Bit());
        PluginManager::instance().shutdown();

        const QString pluginRoot = QDir(m_appDir.path()).filePath(QStringLiteral("plugins"));
        QVERIFY2(installPlugin(pluginRoot, QStringLiteral("HymsonPlanarDegree"),
                               QStringLiteral(HYMSON3D_TEST_META_PlanarDegree),
                               QStringLiteral(HYMSON3D_TEST_LIB_PlanarDegree)),
                 "install HymsonPlanarDegree");
        QVERIFY2(installPlugin(pluginRoot, QStringLiteral("DefectDetection"),
                               QStringLiteral(HYMSON3D_TEST_META_DefectDetection),
                               QStringLiteral(HYMSON3D_TEST_LIB_DefectDetection)),
                 "install DefectDetection");

        PluginManager::instance().addPluginPath(pluginRoot);
        QVERIFY(PluginManager::instance().initialize());
        QVERIFY(PluginManager::instance().loadPlugin(QStringLiteral("HymsonPlanarDegree")));
        QVERIFY(PluginManager::instance().loadPlugin(QStringLiteral("DefectDetection")));
    }

    void cleanupTestCase() {
        PluginManager::instance().shutdown();
    }

    void testPlanarDegreeMetadataAndInspectorUi() {
        auto module = PluginManager::instance().createManagedModule(QStringLiteral("HymsonPlanarDegree"));
        QVERIFY(module != nullptr);
        QVERIFY(module->initialize());
        QCOMPARE(module->category(), QStringLiteral("hymson3d"));

        // 默认参数与非法参数校验
        QString error;
        QVERIFY2(module->validateParams(module->defaultParams(), error), qPrintable(error));

        QJsonObject badParams = module->defaultParams();
        badParams[QStringLiteral("toleranceThreshold")] = -1.0;
        QVERIFY(!module->validateParams(badParams, error));
        QVERIFY(!error.isEmpty());

        // 克隆实例互不干扰
        QJsonObject customParams = module->defaultParams();
        customParams[QStringLiteral("toleranceThreshold")] = 0.5;
        module->setParams(customParams);

        IModule* clonedRaw = module->clone();
        QVERIFY(clonedRaw != nullptr);
        std::unique_ptr<IModule> cloned(clonedRaw);
        QCOMPARE(cloned->currentParams().value(QStringLiteral("toleranceThreshold")).toDouble(), 0.5);

        QJsonObject updated = module->defaultParams();
        updated[QStringLiteral("toleranceThreshold")] = 0.2;
        module->setParams(updated);
        QCOMPARE(cloned->currentParams().value(QStringLiteral("toleranceThreshold")).toDouble(), 0.5);

        // UI 检查器绑定验证（metadata.json 驱动参数控件生成）
        const PluginInfo info = PluginManager::instance().pluginInfo(QStringLiteral("HymsonPlanarDegree"));
        QCOMPARE(info.name, QStringLiteral("HymsonPlanarDegree"));
        QVERIFY(info.ui.contains(QStringLiteral("parameters")));
        QVERIFY(info.ui.contains(QStringLiteral("results")));

        ModuleInspectorPanel panel;
        panel.setModule(module.get(), QStringLiteral("hymson_planar_1"), info);

        const QList<QDoubleSpinBox*> doubleSpins = panel.findChildren<QDoubleSpinBox*>();
        QVERIFY2(doubleSpins.size() >= 2, "ModuleInspectorPanel should render numeric schema controls");
        const QList<QLabel*> labels = panel.findChildren<QLabel*>();
        bool foundTolLabel = false;
        for (QLabel* lbl : labels) {
            if (lbl->text().contains(QStringLiteral("平面度公差阈值"))) {
                foundTolLabel = true;
                break;
            }
        }
        QVERIFY2(foundTolLabel, "Inspector UI should show localized parameter label");
    }

    void testPlanarDegreeExecutionAndViewportOutput() {
        auto module = PluginManager::instance().createManagedModule(QStringLiteral("HymsonPlanarDegree"));
        QVERIFY(module != nullptr);
        QVERIFY(module->initialize());

        const ImageData input = makeSyntheticPlanarCloud(/*withBumpAndDent=*/true);
        PortValueMap inputs;
        inputs.insert(QStringLiteral("image"), QVariant::fromValue(input));
        PortValueMap outputs;
        ExecutionContext ctx;

#ifdef TEST_HYMSON3D_ENABLED
        // 使用 RANSAC 拟合主平面，使局部 +0.25/-0.15 极值点不拉偏基准面
        QJsonObject params = module->defaultParams();
        params[QStringLiteral("useRansac")] = true;
        params[QStringLiteral("ransacDistanceThreshold")] = 0.02;
        params[QStringLiteral("ransacIterations")] = 200;
        params[QStringLiteral("toleranceThreshold")] = 0.1;
        params[QStringLiteral("colorizeByDeviation")] = true;
        module->setParams(params);

        const ExecutionResult result = module->execute(inputs, outputs, ctx);
        QVERIFY2(result.success, qPrintable(result.userMessage));

        const double planarDegree = outputs.value(QStringLiteral("planar_degree")).toDouble();
        QVERIFY2(planarDegree >= 0.38 && planarDegree <= 0.42,
                 qPrintable(QStringLiteral("Unexpected planar_degree: %1").arg(planarDegree)));
        QCOMPARE(outputs.value(QStringLiteral("pass")).toBool(), false);
        QCOMPARE(outputs.value(QStringLiteral("point_count")).toInt(), 400);

        const QVariantList plane9 = outputs.value(QStringLiteral("plane")).toList();
        QCOMPARE(plane9.size(), 9);
        QVERIFY(DeepLux::portValueMatchesType(plane9, DeepLux::DataType::Plane3D));

        // 零拷贝点云输出包含偏差热力图 RGB 颜色
        const ImageData outImg = outputs.value(QStringLiteral("image")).value<ImageData>();
        const auto outCloud = MeasurementData::pointCloudRef(outImg, nullptr);
        QVERIFY(static_cast<bool>(outCloud));
        QCOMPARE(outCloud->points.size(), static_cast<size_t>(400));
        QCOMPARE(outCloud->colors.size(), static_cast<size_t>(400));

        // 3D 视窗 IDisplayPort 接口输出同样包含着色点云
        auto* displayPort = dynamic_cast<IDisplayPort*>(module.get());
        QVERIFY(displayPort != nullptr);
        QVERIFY(displayPort->hasDisplayOutput());
        const DisplayData dispData = displayPort->getDisplayData();
        const PointCloudData* dispCloud = dispData.pointCloudData();
        QVERIFY(dispCloud != nullptr);
        QCOMPARE(dispCloud->points.size(), static_cast<size_t>(400));
        QCOMPARE(dispCloud->colors.size(), static_cast<size_t>(400));

        // 将结果推入检查器 UI 面板，验证结果卡片文本已绑定
        const PluginInfo info = PluginManager::instance().pluginInfo(QStringLiteral("HymsonPlanarDegree"));
        ModuleInspectorPanel panel;
        panel.setModule(module.get(), QStringLiteral("hymson_planar_ui"), info);
        panel.setOutput(outImg, true, 5);
        QVERIFY(!findResultFieldText(panel, QStringLiteral("平面度 (PV)")).isEmpty());
        QVERIFY(!findResultFieldText(panel, QStringLiteral("合格判定")).isEmpty());

        // 放宽公差阈值应转为合格
        params[QStringLiteral("toleranceThreshold")] = 0.5;
        module->setParams(params);
        PortValueMap passOutputs;
        const ExecutionResult passResult = module->execute(inputs, passOutputs, ctx);
        QVERIFY2(passResult.success, qPrintable(passResult.userMessage));
        QCOMPARE(passOutputs.value(QStringLiteral("pass")).toBool(), true);
#else
        QSignalSpy errSpy(module.get(), &IModule::errorOccurred);
        const ExecutionResult result = module->execute(inputs, outputs, ctx);
        QVERIFY(!result.success);
        QCOMPARE(errSpy.count(), 1);
        QVERIFY(errSpy.takeFirst().at(0).toString().contains(QStringLiteral("HymsonVision3D SDK 未启用")));
#endif
    }

    void testPlanarDegreeLargeCoordinateOffsetAndNoColorFastPath() {
        auto planarModule = PluginManager::instance().createManagedModule(QStringLiteral("HymsonPlanarDegree"));
        QVERIFY(planarModule != nullptr);
        QVERIFY(planarModule->initialize());

        // 工程级大世界坐标偏移，用于验证 PointCloudView 零拷贝路径、RANSAC 内点精修与 double 精度保持
        const Eigen::Vector3d worldOffset(1000000.0, 2000000.0, 50000.0);
        const ImageData largeInput = makeSyntheticPlanarCloud(/*withBumpAndDent=*/true, worldOffset);
        PortValueMap inputs;
        inputs.insert(QStringLiteral("image"), QVariant::fromValue(largeInput));
        PortValueMap outputs;
        ExecutionContext ctx;

#ifdef TEST_HYMSON3D_ENABLED
        QJsonObject params = planarModule->defaultParams();
        params[QStringLiteral("useRansac")] = true;
        params[QStringLiteral("ransacDistanceThreshold")] = 0.02;
        params[QStringLiteral("ransacIterations")] = 200;
        params[QStringLiteral("toleranceThreshold")] = 0.5;
        params[QStringLiteral("colorizeByDeviation")] = false;
        planarModule->setParams(params);

        const ExecutionResult planarResult = planarModule->execute(inputs, outputs, ctx);
        QVERIFY2(planarResult.success, qPrintable(planarResult.userMessage));
        const double pv = outputs.value(QStringLiteral("planar_degree")).toDouble();
        QVERIFY2(pv >= 0.39 && pv <= 0.41, qPrintable(QStringLiteral("Large-offset RANSAC PV drift: %1").arg(pv)));
        QCOMPARE(outputs.value(QStringLiteral("pass")).toBool(), true);

        // DefectDetection 对同样大偏移点云走 to_pcl_pointcloud_centered 路径不应崩溃或精度退化失败
        auto defectModule = PluginManager::instance().createManagedModule(QStringLiteral("DefectDetection"));
        QVERIFY(defectModule != nullptr);
        QVERIFY(defectModule->initialize());
        QJsonObject defectParams = defectModule->defaultParams();
        defectParams[QStringLiteral("debugMode")] = false;
        defectParams[QStringLiteral("radius")] = 0.25;
        defectModule->setParams(defectParams);

        PortValueMap defectOutputs;
        const ExecutionResult defectResult = defectModule->execute(inputs, defectOutputs, ctx);
        QVERIFY2(defectResult.success, qPrintable(defectResult.userMessage));
        QVERIFY(defectOutputs.contains(QStringLiteral("has_defects")));
#else
        QSignalSpy errSpy(planarModule.get(), &IModule::errorOccurred);
        const ExecutionResult result = planarModule->execute(inputs, outputs, ctx);
        QVERIFY(!result.success);
        QCOMPARE(errSpy.count(), 1);
#endif
    }

    void testDefectDetectionAdapterSmoke() {
        auto module = PluginManager::instance().createManagedModule(QStringLiteral("DefectDetection"));
        QVERIFY(module != nullptr);
        QVERIFY(module->initialize());

        // 不带 intensities_ 通道的点云在两模式下均不得崩溃
        const ImageData input = makeSyntheticPlanarCloud(/*withBumpAndDent=*/false);
        PortValueMap inputs;
        inputs.insert(QStringLiteral("image"), QVariant::fromValue(input));
        PortValueMap outputs;
        ExecutionContext ctx;

#ifdef TEST_HYMSON3D_ENABLED
        QJsonObject params = module->defaultParams();
        params[QStringLiteral("debugMode")] = false;
        params[QStringLiteral("radius")] = 0.25;
        module->setParams(params);
        const ExecutionResult result = module->execute(inputs, outputs, ctx);
        QVERIFY2(result.success, qPrintable(result.userMessage));
        QVERIFY(outputs.contains(QStringLiteral("has_defects")));
        QVERIFY(outputs.contains(QStringLiteral("defect_count")));
#else
        QSignalSpy errSpy(module.get(), &IModule::errorOccurred);
        const ExecutionResult result = module->execute(inputs, outputs, ctx);
        QVERIFY(!result.success);
        QCOMPARE(errSpy.count(), 1);
        QCOMPARE(errSpy.takeFirst().at(0).toString(), QStringLiteral("HymsonVision3D SDK 未启用，缺陷检测不可用"));
#endif
    }
};

QTEST_MAIN(TestHymson3DPlugins)
#include "test_hymson3d_plugins.moc"
