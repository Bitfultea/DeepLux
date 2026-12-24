#include "core/agent/AgentActor.h"
#include "core/agent/AgentControllerInternal.h"
#include "core/agent/AgentMemoryStore.h"
#include "core/agent/ToolSchema.h"
#include "core/agent/VisualTuningHelpers.h"
#include "core/base/ModuleBase.h"
#include "core/common/UserManager.h"
#include "core/display/DisplayData.h"
#include "core/engine/RunEngine.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/model/ImageData.h"
#include "core/model/Project.h"

#include <QColor>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace DeepLux;

namespace {

class ScopedAppDataDir {
public:
    ScopedAppDataDir()
        : m_wasSet(qEnvironmentVariableIsSet("DEEPLUX_APP_DATA_DIR")), m_oldValue(qgetenv("DEEPLUX_APP_DATA_DIR")) {
        if (m_dir.isValid())
            qputenv("DEEPLUX_APP_DATA_DIR", m_dir.path().toUtf8());
    }
    ~ScopedAppDataDir() {
        RunEngine::instance().stop();
        RunEngine::instance().clearModules();
        ProjectManager::instance().closeProject();
        if (m_wasSet)
            qputenv("DEEPLUX_APP_DATA_DIR", m_oldValue);
        else
            qunsetenv("DEEPLUX_APP_DATA_DIR");
    }
    bool isValid() const {
        return m_dir.isValid();
    }

private:
    QTemporaryDir m_dir;
    bool m_wasSet = false;
    QByteArray m_oldValue;
};

class SyntheticImageModule final : public ModuleBase {
public:
    explicit SyntheticImageModule(const QString& instName, const QImage& img, const PointCloudData* cloud = nullptr)
        : m_img(img) {
        m_moduleId = QStringLiteral("SyntheticImage");
        m_name = QStringLiteral("SyntheticImage");
        m_category = QStringLiteral("Test");
        setInstanceName(instName);
        if (cloud) {
            m_cloud = *cloud;
            m_hasCloud = true;
        }
    }

    ExecutionResult execute(const PortValueMap&, PortValueMap& outputs, ExecutionContext&) override {
        ImageData imgData(m_img);
        outputs.insert(QStringLiteral("image"), QVariant::fromValue(imgData));
        if (m_hasCloud)
            outputs.insert(QStringLiteral("point_cloud"), QVariant::fromValue(m_cloud));
        return ExecutionResult::ok();
    }

protected:
    bool process(const ImageData&, ImageData&) override {
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QImage m_img;
    PointCloudData m_cloud;
    bool m_hasCloud = false;
};

QImage makeBimodalGrayImage(int w, int h, int darkVal, int brightVal) {
    QImage img(w, h, QImage::Format_RGB32);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int v = (x < w / 2) ? darkVal : brightVal;
            img.setPixel(x, y, qRgb(v, v, v));
        }
    }
    return img;
}

PointCloudData makeSyntheticCloud() {
    PointCloudData cloud;
    for (int ix = 0; ix < 10; ++ix) {
        for (int iy = 0; iy < 10; ++iy) {
            cloud.points.emplace_back(static_cast<double>(ix), static_cast<double>(iy), 1.0 + 0.05 * ix);
        }
    }
    // Add two clear Z outliers
    cloud.points.emplace_back(5.0, 5.0, 25.0);
    cloud.points.emplace_back(6.0, 6.0, -20.0);
    return cloud;
}

} // namespace

class TestAgentVisualTuning : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        UserManager::instance().login(QStringLiteral("developer"), QString());
        ToolSchema::instance().registerDefaultTools();
    }

    void testCropAndGridAnnotation() {
        QRect parsed;
        QString err;
        QVERIFY(VisualTuningHelpers::parseCropRect(QJsonValue(), &parsed, &err));
        QVERIFY(!parsed.isValid());
        QVERIFY(!VisualTuningHelpers::parseCropRect(QJsonArray{1, 2, 0, 10}, &parsed, &err));
        QVERIFY(!VisualTuningHelpers::parseCropRect(QJsonArray{1.5, 2, 10, 10}, &parsed, &err));
        QVERIFY(VisualTuningHelpers::parseCropRect(QJsonArray{40, 30, 120, 80}, &parsed, &err));
        QCOMPARE(parsed, QRect(40, 30, 120, 80));

        const QImage src = makeBimodalGrayImage(300, 200, 40, 200);
        // Out-of-bounds crop returns null
        QVERIFY(VisualTuningHelpers::applyCropAndGrid(src, QRect(500, 500, 50, 50), false).isNull());

        QRect applied;
        const QImage croppedPlain =
            VisualTuningHelpers::applyCropAndGrid(src, QRect(40, 30, 120, 80), false, 0, &applied);
        QCOMPARE(applied, QRect(40, 30, 120, 80));
        QCOMPARE(croppedPlain.size(), QSize(120, 80));

        const QImage croppedGrid =
            VisualTuningHelpers::applyCropAndGrid(src, QRect(40, 30, 120, 80), true, 50, &applied);
        QCOMPARE(croppedGrid.size(), QSize(120, 80));
        // Grid overlay must visibly modify at least some pixels vs plain crop
        QVERIFY(croppedGrid != croppedPlain.convertToFormat(QImage::Format_ARGB32));
    }

    void testBeforeAfterComparisonAndDiff() {
        const QImage before = makeBimodalGrayImage(160, 120, 50, 180);
        const QImage after = makeBimodalGrayImage(160, 120, 50, 240);

        const QImage twoPanel = VisualTuningHelpers::composeBeforeAfterComparison(
            before, after, QStringLiteral("Before"), QStringLiteral("After"), false);
        QVERIFY(!twoPanel.isNull());
        QVERIFY(twoPanel.width() > 320);

        const QImage threePanel = VisualTuningHelpers::composeBeforeAfterComparison(
            before, after, QStringLiteral("Before"), QStringLiteral("After"), true);
        QVERIFY(!threePanel.isNull());
        QVERIFY(threePanel.width() > twoPanel.width());
    }

    void testPointCloudMultiViewAndStats() {
        const PointCloudData cloud = makeSyntheticCloud();
        const QJsonObject stats = VisualTuningHelpers::analyzePointCloudStats(cloud);
        QVERIFY(!stats.contains(QStringLiteral("error")));
        QCOMPARE(stats.value(QStringLiteral("finitePoints")).toInt(), 102);
        const QJsonObject zStats = stats.value(QStringLiteral("zStats")).toObject();
        QVERIFY(zStats.value(QStringLiteral("p50")).toDouble() >= 1.0);
        QVERIFY(zStats.value(QStringLiteral("p50")).toDouble() <= 1.5);
        QVERIFY(zStats.value(QStringLiteral("outlierRatio")).toDouble() > 0.0);
        QCOMPARE(stats.value(QStringLiteral("zHistogram")).toArray().size(), 10);

        QString errCode;
        QString errText;
        const QImage mv = VisualTuningHelpers::composePointCloudMultiView(cloud, 240, 180, &errCode, &errText);
        QVERIFY2(!mv.isNull(), qPrintable(errText));
        QVERIFY(mv.width() >= 480);
        QVERIFY(mv.height() >= 360);
    }

    void testAnalyzeImageRegionStatsAndTool() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        const QImage bimodal = makeBimodalGrayImage(200, 100, 40, 210);
        const QJsonObject fullStats = VisualTuningHelpers::analyzeImageRegionStats(bimodal);
        const QJsonObject gray = fullStats.value(QStringLiteral("grayscale")).toObject();
        QCOMPARE(gray.value(QStringLiteral("min")).toInt(), 40);
        QCOMPARE(gray.value(QStringLiteral("max")).toInt(), 210);
        QVERIFY(qAbs(gray.value(QStringLiteral("mean")).toDouble() - 125.0) < 1.0);
        const int otsu = gray.value(QStringLiteral("otsuThreshold")).toInt();
        QVERIFY2(otsu >= 40 && otsu < 210, qPrintable(QString::number(otsu)));
        QCOMPARE(gray.value(QStringLiteral("peaks")).toArray().size(), 2);
        QCOMPARE(fullStats.value(QStringLiteral("isColor")).toBool(), false);

        // ROI restricted to left dark half
        const QJsonObject darkStats = VisualTuningHelpers::analyzeImageRegionStats(bimodal, QRect(0, 0, 80, 100));
        QCOMPARE(darkStats.value(QStringLiteral("grayscale")).toObject().value(QStringLiteral("max")).toInt(), 40);

        // End-to-end tool call via AgentActor + viewport provider + multi_view capture
        AgentActor actor;
        actor.setViewportImageProvider([&bimodal](const QString&, QString*) { return bimodal; });
        const QJsonObject toolStats =
            actor.executeTool(QStringLiteral("analyze_image_region"),
                              QJsonObject{{QStringLiteral("viewportId"), QStringLiteral("viewport_1")},
                                          {QStringLiteral("rect"), QJsonArray{120, 0, 60, 100}}});
        QCOMPARE(toolStats.value(QStringLiteral("dataType")).toString(), QStringLiteral("image"));
        QCOMPARE(toolStats.value(QStringLiteral("grayscale")).toObject().value(QStringLiteral("min")).toInt(), 210);

        // Capture with annotateGrid + cropRect
        const QJsonObject capRes =
            actor.executeTool(QStringLiteral("capture_viewport_image"),
                              QJsonObject{{QStringLiteral("viewportId"), QStringLiteral("viewport_1")},
                                          {QStringLiteral("annotateGrid"), true},
                                          {QStringLiteral("cropRect"), QJsonArray{20, 10, 100, 60}}});
        QVERIFY(!capRes.contains(QStringLiteral("error")));
        QCOMPARE(capRes.value(QStringLiteral("width")).toInt(), 100);
        QCOMPARE(capRes.value(QStringLiteral("height")).toInt(), 60);
        QCOMPARE(capRes.value(QStringLiteral("annotatedGrid")).toBool(), true);
        QVERIFY(QFileInfo::exists(capRes.value(QStringLiteral("imagePath")).toString()));

        // Multi-view 3D projection via capture_viewport_image
        QVERIFY(ProjectManager::instance().newProject());
        Project* proj = ProjectManager::instance().currentProject();
        QVERIFY(proj != nullptr);
        ModuleInstance inst;
        inst.id = QStringLiteral("pc_node");
        inst.name = QStringLiteral("pc_node");
        inst.moduleId = QStringLiteral("SyntheticImage");
        proj->addModule(inst);
        const PointCloudData cloud = makeSyntheticCloud();
        QVERIFY(RunEngine::instance().loadProject(proj, [&bimodal, &cloud](const ModuleInstance& m) -> ModuleBase* {
            return new SyntheticImageModule(m.name, bimodal, &cloud);
        }));
        QVERIFY(RunEngine::instance().runOnceChecked());

        const QJsonObject mvRes =
            actor.executeTool(QStringLiteral("capture_viewport_image"),
                              QJsonObject{{QStringLiteral("projection"), QStringLiteral("multi_view")}});
        QVERIFY(!mvRes.contains(QStringLiteral("error")));
        QCOMPARE(mvRes.value(QStringLiteral("source")).toString(), QStringLiteral("pointcloud_multi_view"));
        QCOMPARE(mvRes.value(QStringLiteral("projection")).toString(), QStringLiteral("multi_view"));
        QVERIFY(QFileInfo::exists(mvRes.value(QStringLiteral("imagePath")).toString()));
    }

    void testParameterSweepValidationAndSheetAndContracts() {
        // Verify schema contracts + image-producing tool routing
        QVERIFY(AgentControllerDetail::isImageProducingTool(QStringLiteral("tune_node_with_rollback")));
        QVERIFY(AgentControllerDetail::isImageProducingTool(QStringLiteral("preview_parameter_sweep")));
        const ToolDefinition analyzeTool = ToolSchema::instance().findTool(QStringLiteral("analyze_image_region"));
        QVERIFY(analyzeTool.readOnly);
        QVERIFY(!analyzeTool.dangerous);
        const ToolDefinition sweepTool = ToolSchema::instance().findTool(QStringLiteral("preview_parameter_sweep"));
        QVERIFY(!sweepTool.readOnly);
        QVERIFY(sweepTool.dangerous);

        // Contact sheet rendering
        const QImage imgA = makeBimodalGrayImage(120, 80, 30, 190);
        const QImage imgB = makeBimodalGrayImage(120, 80, 80, 220);
        const QList<VisualTuningHelpers::SweepCell> cells = {
            {QStringLiteral("threshold=60"), QStringLiteral("OK | 5ms"), imgA, true},
            {QStringLiteral("threshold=120"), QStringLiteral("OK | 4ms"), imgB, true},
            {QStringLiteral("threshold=200"), QStringLiteral("FAIL"), QImage(), false},
        };
        const QImage sheet =
            VisualTuningHelpers::composeParameterSweepSheet(cells, QStringLiteral("Test Sweep"), 200, 140);
        QVERIFY(!sheet.isNull());
        QVERIFY(sheet.width() >= 400);
        QVERIFY(sheet.height() >= 300);

        // Input validation on preview_parameter_sweep
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());
        QVERIFY(ProjectManager::instance().newProject());
        AgentActor actor;
        const QJsonObject tooFew =
            actor.executeTool(QStringLiteral("preview_parameter_sweep"),
                              QJsonObject{{QStringLiteral("nodeName"), QStringLiteral("n1")},
                                          {QStringLiteral("paramKey"), QStringLiteral("threshold")},
                                          {QStringLiteral("values"), QJsonArray{100}}});
        QVERIFY(tooFew.contains(QStringLiteral("error")));
        const QJsonObject tooMany =
            actor.executeTool(QStringLiteral("preview_parameter_sweep"),
                              QJsonObject{{QStringLiteral("nodeName"), QStringLiteral("n1")},
                                          {QStringLiteral("paramKey"), QStringLiteral("threshold")},
                                          {QStringLiteral("values"), QJsonArray{1, 2, 3, 4, 5, 6, 7}}});
        QVERIFY(tooMany.contains(QStringLiteral("error")));
    }

    void testPluginTuningHintsFamiliesAndRealTool() {
        // Verify all 5 plugin families + real registered tool names only
        struct Case {
            QString plugin;
            QString category;
            QString expectedFamily;
        };
        const QList<Case> cases = {
            {QStringLiteral("FindCircle"), QStringLiteral("Geometry"), QStringLiteral("roi_geometry")},
            {QStringLiteral("Blob"), QStringLiteral("Detection"), QStringLiteral("preprocess_segmentation")},
            {QStringLiteral("EdgeDefectDetection"), QStringLiteral("Detection"),
             QStringLiteral("preprocess_segmentation")},
            {QStringLiteral("MeasureLine"), QStringLiteral("Measurement"), QStringLiteral("measurement_caliper")},
            {QStringLiteral("SamPredict"), QStringLiteral("AI"), QStringLiteral("sam_ai")},
            {QStringLiteral("FitPlane"), QStringLiteral("3D"), QStringLiteral("pointcloud_3d")},
            {QStringLiteral("UnknownCustomPlugin"), QStringLiteral("Other"), QStringLiteral("general")},
        };
        for (const Case& c : cases) {
            const QJsonObject hints = VisualTuningHelpers::tuningHintsForPlugin(c.plugin, c.category);
            QCOMPARE(hints.value(QStringLiteral("family")).toString(), c.expectedFamily);
            QVERIFY(!hints.value(QStringLiteral("recommendedCapture")).toString().isEmpty());
            const QJsonArray tools = hints.value(QStringLiteral("recommendedTools")).toArray();
            QVERIFY(!tools.isEmpty());
            for (const QJsonValue& tv : tools) {
                const QString toolName = tv.toString();
                QVERIFY2(!ToolSchema::instance().findTool(toolName).name.isEmpty(),
                         qPrintable(QStringLiteral("Recommended tool not registered in ToolSchema: %1").arg(toolName)));
            }
            QVERIFY(!hints.value(QStringLiteral("symptomToParam")).toArray().isEmpty());
        }
    }

    void testEndToEndSweepComparisonMemoryAndSchemaHints() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        const QString pluginsDir = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../plugins"));
        PluginManager& pm = PluginManager::instance();
        pm.addPluginPath(pluginsDir);
        pm.scanPlugins();
        QVERIFY2(pm.loadPlugin(QStringLiteral("GrabImage")), "GrabImage plugin must load from build/plugins");
        QVERIFY2(pm.loadPlugin(QStringLiteral("PerProcessing")), "PerProcessing plugin must load from build/plugins");

        AgentActor actor;
        QVERIFY(!actor.executeTool(QStringLiteral("create_project"), QJsonObject{{"name", "vt-e2e"}})
                     .contains(QStringLiteral("error")));
        QVERIFY(!actor
                     .executeTool(QStringLiteral("add_module"),
                                  QJsonObject{{"plugin", "GrabImage"}, {"instanceName", "grab"}})
                     .contains(QStringLiteral("error")));
        QVERIFY(!actor
                     .executeTool(QStringLiteral("add_module"),
                                  QJsonObject{{"plugin", "PerProcessing"}, {"instanceName", "prep"}})
                     .contains(QStringLiteral("error")));
        Project* proj = ProjectManager::instance().currentProject();
        QVERIFY(proj != nullptr);
        QVERIFY(proj->setModuleParam(QStringLiteral("grab"), QStringLiteral("grabSource"), QStringLiteral("Demo")));
        QVERIFY(proj->setModuleParam(QStringLiteral("prep"), QStringLiteral("kernelSize"), 3));

        QVERIFY(!actor.executeTool(QStringLiteral("connect_modules"), QJsonObject{{"fromId", "grab"}, {"toId", "prep"}})
                     .contains(QStringLiteral("error")));

        // Phase C: get_module_params_schema includes tuningHints
        const QJsonObject schema =
            actor.executeTool(QStringLiteral("get_module_params_schema"), QJsonObject{{"instanceId", "prep"}});
        QVERIFY(!schema.contains(QStringLiteral("error")));
        const QJsonObject hints = schema.value(QStringLiteral("tuningHints")).toObject();
        QCOMPARE(hints.value(QStringLiteral("family")).toString(), QStringLiteral("preprocess_segmentation"));
        QVERIFY(!hints.value(QStringLiteral("recommendedTools")).toArray().isEmpty());

        // Phase B: preview_parameter_sweep runs 3 candidates, produces Contact Sheet, and restores prior kernelSize=3
        const QJsonObject sweepRes =
            actor.executeTool(QStringLiteral("preview_parameter_sweep"),
                              QJsonObject{{QStringLiteral("nodeName"), QStringLiteral("prep")},
                                          {QStringLiteral("paramKey"), QStringLiteral("kernelSize")},
                                          {QStringLiteral("values"), QJsonArray{3, 5, 7}},
                                          {QStringLiteral("captureTarget"), QJsonObject{{"port", "image"}}}});
        QCOMPARE(sweepRes.value(QStringLiteral("success")).toBool(), true);
        QCOMPARE(sweepRes.value(QStringLiteral("parametersRestored")).toBool(), true);
        const QJsonArray candidates = sweepRes.value(QStringLiteral("candidates")).toArray();
        QCOMPARE(candidates.size(), 3);
        for (const QJsonValue& cv : candidates)
            QCOMPARE(cv.toObject().value(QStringLiteral("success")).toBool(), true);
        QVERIFY(QFileInfo::exists(sweepRes.value(QStringLiteral("imagePath")).toString()));
        const std::optional<ModuleInstance> afterSweep = proj->moduleById(QStringLiteral("prep"));
        QVERIFY(afterSweep.has_value());
        QCOMPARE(afterSweep->params.value(QStringLiteral("kernelSize")).toInt(), 3);

        // Phase A + C: tune_node_with_rollback with captureComparison + rememberOnSuccess
        const QJsonObject tunePass = actor.executeTool(
            QStringLiteral("tune_node_with_rollback"),
            QJsonObject{{QStringLiteral("nodeName"), QStringLiteral("prep")},
                        {QStringLiteral("parameters"), QJsonObject{{"kernelSize", 5}}},
                        {QStringLiteral("captureComparison"), true},
                        {QStringLiteral("comparisonTarget"), QJsonObject{{"port", "image"}, {"includeDiff", true}}},
                        {QStringLiteral("rememberOnSuccess"), true}});
        QCOMPARE(tunePass.value(QStringLiteral("expectationMet")).toBool(), true);
        QVERIFY(QFileInfo::exists(tunePass.value(QStringLiteral("imagePath")).toString()));
        QCOMPARE(tunePass.value(QStringLiteral("memoryRecorded")).toBool(), true);

        const QList<AgentMemoryEntry> memories = AgentMemoryStore::searchEntries(proj, QStringLiteral("PerProcessing"),
                                                                                 {QStringLiteral("PerProcessing")}, 10);
        bool foundConverged = false;
        for (const AgentMemoryEntry& entry : memories) {
            if (entry.source == QStringLiteral("visual_tune_converged"))
                foundConverged = true;
        }
        QVERIFY(foundConverged);

        // Rollback path reports bestKnownParams from the previous converged run
        const QJsonObject tuneFail =
            actor.executeTool(QStringLiteral("tune_node_with_rollback"),
                              QJsonObject{{QStringLiteral("nodeName"), QStringLiteral("prep")},
                                          {QStringLiteral("parameters"), QJsonObject{{"kernelSize", 7}}},
                                          {QStringLiteral("rollbackOnFailure"), true},
                                          {QStringLiteral("captureComparison"), true},
                                          {QStringLiteral("expectation"),
                                           QJsonObject{{"requiredOutputs", QJsonArray{"nonexistent_output_key"}}}}});
        QCOMPARE(tuneFail.value(QStringLiteral("parametersRolledBack")).toBool(), true);
        QVERIFY(QFileInfo::exists(tuneFail.value(QStringLiteral("imagePath")).toString()));
        QCOMPARE(
            tuneFail.value(QStringLiteral("bestKnownParams")).toObject().value(QStringLiteral("kernelSize")).toInt(),
            5);
    }
};

QTEST_MAIN(TestAgentVisualTuning)
#include "test_agent_visual_tuning.moc"
