#include <QCoreApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest/QtTest>
#include <core/base/ModuleBase.h>
#include <core/engine/FlowRunner.h>
#include <core/engine/RunSnapshot.h>
#include <core/engine/TriggerGroup.h>
#include <core/model/Project.h>
#include <memory>
#include <plugins/image_processing/CropImage/CropImagePlugin.h>

using namespace DeepLux;

namespace {

class SyntheticSourceModule : public ModuleBase {
    Q_OBJECT
public:
    explicit SyntheticSourceModule(QColor fillColor, QObject* parent = nullptr)
        : ModuleBase(parent), m_fillColor(fillColor) {
        m_moduleId = QStringLiteral("com.deeplux.test.source");
        m_name = QStringLiteral("合成图像源");
        PortSpec out{QStringLiteral("image"), QStringLiteral("图像"), DataType::Image2D, false, false, false};
        setPorts({}, {out});
    }

protected:
    bool process(const ImageData&, ImageData& output) override {
        QImage img(160, 120, QImage::Format_RGB32);
        img.fill(m_fillColor);
        output = ImageData(img);
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

    IModule* cloneImpl() const override {
        return new SyntheticSourceModule(m_fillColor);
    }

private:
    QColor m_fillColor;
};

class ScalarInspectModule : public ModuleBase {
    Q_OBJECT
public:
    explicit ScalarInspectModule(double failThresholdRed = 180.0, QObject* parent = nullptr)
        : ModuleBase(parent), m_failThresholdRed(failThresholdRed) {
        m_moduleId = QStringLiteral("com.deeplux.test.scalarinspect");
        m_name = QStringLiteral("单区域检测");
        PortSpec inImg{QStringLiteral("image"), QStringLiteral("输入图像"), DataType::Image2D, true, false, false};
        PortSpec outImg{QStringLiteral("image"), QStringLiteral("输出图像"), DataType::Image2D, false, false, false};
        PortSpec outScore{QStringLiteral("score"), QStringLiteral("均值"), DataType::Number, false, false, false};
        PortSpec outPass{QStringLiteral("pass"), QStringLiteral("合格判定"), DataType::Boolean, false, false, false};
        setPorts({inImg}, {outImg, outScore, outPass});
    }

    int processCallCount() const {
        return m_calls;
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        ++m_calls;
        output = input;
        const QImage img = input.toQImage();
        const int r = qRed(img.pixel(0, 0));
        const double score = static_cast<double>(r);
        const bool pass = score < m_failThresholdRed;
        output.setData(QStringLiteral("score"), score);
        output.setData(QStringLiteral("pass"), pass);
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

    IModule* cloneImpl() const override {
        return new ScalarInspectModule(m_failThresholdRed);
    }

private:
    double m_failThresholdRed = 180.0;
    int m_calls = 0;
};

class ReduceListModule : public ModuleBase {
    Q_OBJECT
public:
    explicit ReduceListModule(QObject* parent = nullptr) : ModuleBase(parent) {
        m_moduleId = QStringLiteral("com.deeplux.test.reducelist");
        m_name = QStringLiteral("集合汇总");
        PortSpec inImages{
            QStringLiteral("image"), QStringLiteral("区域图像集合"), DataType::Image2D, true, true, false};
        PortSpec outCount{
            QStringLiteral("region_total"), QStringLiteral("区域总数"), DataType::Integer, false, false, false};
        setPorts({inImages}, {outCount});
    }

    int lastReceivedCount = -1;

    ExecutionResult execute(const PortValueMap& inputs, PortValueMap& outputs, ExecutionContext&) override {
        const QVariantList list = inputs.value(QStringLiteral("image")).toList();
        lastReceivedCount = list.size();
        ImageData summary;
        summary.setData(QStringLiteral("region_total"), list.size());
        outputs.insert(QStringLiteral("region_total"), list.size());
        outputs.insert(QStringLiteral("image"), QVariant::fromValue(summary));
        return ExecutionResult::ok();
    }

protected:
    QWidget* createConfigWidget() override {
        return nullptr;
    }
    bool process(const ImageData&, ImageData&) override {
        return true;
    }
    IModule* cloneImpl() const override {
        return new ReduceListModule();
    }
};

} // namespace

class TestMultiFlowAutoMap : public QObject {
    Q_OBJECT

private slots:
    void testFlowRunnerAndSchedulerMultiStationIsolation();
    void testProjectMultiFlowsAndTriggerGroupPersistence();
    void testAutoMapLiftAndSnapshotExpansion();
    void testTriggerGroupSyncAndMismatchRejection();
};

void TestMultiFlowAutoMap::testFlowRunnerAndSchedulerMultiStationIsolation() {
    FlowScheduler scheduler;
    FlowRunner* runnerA = scheduler.createRunner(QStringLiteral("station_a"));
    FlowRunner* runnerB = scheduler.createRunner(QStringLiteral("station_b"));
    QVERIFY(runnerA && runnerB);
    QCOMPARE(scheduler.flowIds().size(), 2);

    auto addMod = [&](FlowRunner* r, Project& proj, ModuleBase* mod, const QString& instId) {
        mod->initialize();
        mod->setInstanceName(instId);
        r->engine()->addModule(mod);
        ModuleInstance inst;
        inst.id = instId;
        inst.moduleId = mod->moduleId();
        inst.name = instId;
        proj.addModule(inst);
    };

    Project projA;
    auto srcA = std::make_unique<SyntheticSourceModule>(QColor(20, 100, 40));
    auto opA = std::make_unique<ScalarInspectModule>(180.0);
    addMod(runnerA, projA, srcA.get(), QStringLiteral("src_a"));
    addMod(runnerA, projA, opA.get(), QStringLiteral("op_a"));
    projA.addConnection({QStringLiteral("src_a"), QStringLiteral("op_a"), 0, 0, QStringLiteral("image"),
                         QStringLiteral("image"), QStringLiteral("data")});
    QString err;
    QVERIFY2(runnerA->engine()->buildExecutionOrder(&projA, err), qPrintable(err));

    Project projB;
    auto srcB = std::make_unique<SyntheticSourceModule>(QColor(220, 10, 10));
    auto opB = std::make_unique<ScalarInspectModule>(180.0);
    addMod(runnerB, projB, srcB.get(), QStringLiteral("src_b"));
    addMod(runnerB, projB, opB.get(), QStringLiteral("op_b"));
    projB.addConnection({QStringLiteral("src_b"), QStringLiteral("op_b"), 0, 0, QStringLiteral("image"),
                         QStringLiteral("image"), QStringLiteral("data")});
    QVERIFY2(runnerB->engine()->buildExecutionOrder(&projB, err), qPrintable(err));

    QSignalSpy finishedSpy(&scheduler, &FlowScheduler::flowRunFinished);
    const QStringList started = scheduler.runAllFlowsAsync();
    QCOMPARE(started.size(), 2);
    QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 2, 5000);

    const QMap<QString, RunSnapshot> snapshots = scheduler.latestSnapshots();
    QVERIFY(snapshots.contains(QStringLiteral("station_a")));
    QVERIFY(snapshots.contains(QStringLiteral("station_b")));
    QCOMPARE(snapshots.value(QStringLiteral("station_a")).flowId, QStringLiteral("station_a"));
    QCOMPARE(snapshots.value(QStringLiteral("station_b")).flowId, QStringLiteral("station_b"));
    QVERIFY(snapshots.value(QStringLiteral("station_a")).overallPass);
    QVERIFY(!snapshots.value(QStringLiteral("station_b")).overallPass);
    QVERIFY(!RunEngine::instance().isBusy());
    scheduler.stopAll();
    runnerA->engine()->clearModules();
    runnerB->engine()->clearModules();
}

void TestMultiFlowAutoMap::testProjectMultiFlowsAndTriggerGroupPersistence() {
    Project project;
    ModuleInstance m1;
    m1.id = QStringLiteral("grab_1");
    m1.moduleId = QStringLiteral("GrabImage");
    m1.name = QStringLiteral("左工位相机");
    project.addModule(m1);

    QVERIFY(project.addFlow(QStringLiteral("station_2"), QStringLiteral("右工位")));
    QCOMPARE(project.flows().size(), 2);
    project.setActiveFlowId(QStringLiteral("station_2"));

    ModuleInstance m2;
    m2.id = QStringLiteral("grab_2");
    m2.moduleId = QStringLiteral("GrabImage");
    m2.name = QStringLiteral("右工位相机");
    project.addModule(m2);

    QCOMPARE(project.modulesInFlow(QStringLiteral("main")).size(), 1);
    QCOMPARE(project.modulesInFlow(QStringLiteral("main")).first().id, QStringLiteral("grab_1"));
    QCOMPARE(project.modulesInFlow(QStringLiteral("station_2")).size(), 1);
    QCOMPARE(project.modulesInFlow(QStringLiteral("station_2")).first().id, QStringLiteral("grab_2"));

    TriggerGroupSpec tg;
    tg.id = QStringLiteral("tg_stereo");
    tg.name = QStringLiteral("双目同步组");
    tg.sourceIds = QStringList{QStringLiteral("cam_left"), QStringLiteral("cam_right")};
    tg.mode = TriggerSyncMode::TimestampWindow;
    tg.maxSkewMs = 25;
    project.setTriggerGroups({tg});

    const QJsonObject serialized = project.toJson();
    Project reloaded;
    QVERIFY(reloaded.fromJson(serialized));
    QCOMPARE(reloaded.flows().size(), 2);
    QCOMPARE(reloaded.modulesInFlow(QStringLiteral("station_2")).size(), 1);
    QCOMPARE(reloaded.triggerGroups().size(), 1);
    QCOMPARE(reloaded.triggerGroups().first().id, QStringLiteral("tg_stereo"));
    QCOMPARE(reloaded.triggerGroups().first().mode, TriggerSyncMode::TimestampWindow);
    QCOMPARE(reloaded.triggerGroups().first().maxSkewMs, 25);
}

void TestMultiFlowAutoMap::testAutoMapLiftAndSnapshotExpansion() {
    class QuadrantSourceModule : public ModuleBase {
    public:
        QuadrantSourceModule() {
            m_moduleId = QStringLiteral("com.deeplux.test.quadrant");
            m_name = QStringLiteral("四象限图源");
            PortSpec out{QStringLiteral("image"), QStringLiteral("图像"), DataType::Image2D, false, false, false};
            setPorts({}, {out});
        }

    protected:
        bool process(const ImageData&, ImageData& output) override {
            QImage img(200, 200, QImage::Format_RGB32);
            img.fill(QColor(20, 80, 120));
            // 第 3 块区域（右下附近）涂高红值以触发单区 NG
            for (int y = 110; y < 190; ++y) {
                for (int x = 110; x < 190; ++x) {
                    img.setPixelColor(x, y, QColor(230, 20, 20));
                }
            }
            output = ImageData(img);
            return true;
        }
        QWidget* createConfigWidget() override {
            return nullptr;
        }
        IModule* cloneImpl() const override {
            return new QuadrantSourceModule();
        }
    };

    FlowRunner runner(QStringLiteral("automap_flow"));
    Project proj;
    auto addProjMod = [&](ModuleBase* mod, const QString& instId) {
        mod->initialize();
        mod->setInstanceName(instId);
        runner.engine()->addModule(mod);
        ModuleInstance inst;
        inst.id = instId;
        inst.moduleId = mod->moduleId();
        inst.name = instId;
        proj.addModule(inst);
    };

    auto src = std::make_unique<QuadrantSourceModule>();
    auto crop = std::make_unique<CropImagePlugin>();
    crop->setParams(QJsonObject{
        {QStringLiteral("rectangles"), QJsonArray{QJsonArray{40, 40, 20, 20, 0}, QJsonArray{150, 40, 20, 20, 0},
                                                  QJsonArray{40, 150, 20, 20, 0}, QJsonArray{150, 150, 20, 20, 0}}},
        {QStringLiteral("regionSpecs"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("r1")},
                                                               {QStringLiteral("label"), QStringLiteral("区1")}},
                                                   QJsonObject{{QStringLiteral("id"), QStringLiteral("r2")},
                                                               {QStringLiteral("label"), QStringLiteral("区2")}},
                                                   QJsonObject{{QStringLiteral("id"), QStringLiteral("r3")},
                                                               {QStringLiteral("label"), QStringLiteral("区3")}},
                                                   QJsonObject{{QStringLiteral("id"), QStringLiteral("r4")},
                                                               {QStringLiteral("label"), QStringLiteral("区4")}}}},
        {QStringLiteral("outputFirstAsImage"), true},
        {QStringLiteral("mode"), QStringLiteral("2d")},
    });
    auto inspect = std::make_unique<ScalarInspectModule>(180.0);
    auto reducer = std::make_unique<ReduceListModule>();

    addProjMod(src.get(), QStringLiteral("src_quad"));
    addProjMod(crop.get(), QStringLiteral("crop_quad"));
    addProjMod(inspect.get(), QStringLiteral("inspect_scalar"));
    addProjMod(reducer.get(), QStringLiteral("reduce_list"));

    proj.addConnection({QStringLiteral("src_quad"), QStringLiteral("crop_quad"), 0, 0, QStringLiteral("image"),
                        QStringLiteral("image"), QStringLiteral("data")});
    proj.addConnection({QStringLiteral("crop_quad"), QStringLiteral("inspect_scalar"), 0, 0, QStringLiteral("regions"),
                        QStringLiteral("image"), QStringLiteral("data")});
    proj.addConnection({QStringLiteral("inspect_scalar"), QStringLiteral("reduce_list"), 0, 0, QStringLiteral("image"),
                        QStringLiteral("image"), QStringLiteral("data")});

    QString reason;
    QVERIFY2(runner.engine()->buildExecutionOrder(&proj, reason), qPrintable(reason));
    QVERIFY2(runner.runOnce(&reason), qPrintable(reason));
    QCOMPARE(inspect->processCallCount(), 4);
    QCOMPARE(reducer->lastReceivedCount, 4);

    const RunSnapshot snap = runner.latestSnapshot();
    QVERIFY(snap.hasJudgement);
    QVERIFY(!snap.overallPass); // 第 4 块区域 R=230 > 180 触发 NG

    const QList<MeasurementItem> inspectItems = snap.measurementsForModule(QStringLiteral("inspect_scalar"));
    // 4 个区域 × (score + pass) = 8 项
    QCOMPARE(inspectItems.size(), 8);
    int r4Failures = 0;
    int passCount = 0;
    for (const MeasurementItem& item : inspectItems) {
        QVERIFY(!item.regionId.isEmpty());
        if (item.regionId == QLatin1String("r4") && item.isFailure()) {
            ++r4Failures;
        }
        if (item.pass.has_value() && *item.pass) {
            ++passCount;
        }
    }
    QVERIFY(r4Failures >= 1);
    QCOMPARE(passCount, 3);
    runner.engine()->clearModules();
}

void TestMultiFlowAutoMap::testTriggerGroupSyncAndMismatchRejection() {
    TriggerGroupSpec indexSpec;
    indexSpec.id = QStringLiteral("tg_index");
    indexSpec.sourceIds = QStringList{QStringLiteral("cam_l"), QStringLiteral("cam_r")};
    indexSpec.mode = TriggerSyncMode::DatasetIndexPair;

    TriggerGroupCoordinator coord(indexSpec);
    QString err;
    QVERIFY(coord.pushFrame(QStringLiteral("cam_l"), 10, 1000, ImageData(), &err));
    QString reject;
    QVERIFY(!coord.tryTakeReadyBundle(&reject).has_value());
    QVERIFY(reject.contains(QStringLiteral("cam_r")));

    QVERIFY(coord.pushFrame(QStringLiteral("cam_r"), 11, 1020, ImageData(), &err));
    // 序号 10 缺 cam_r，序号 11 缺 cam_l —— 绝不能跨序号混帧
    QVERIFY(!coord.tryTakeReadyBundle(&reject).has_value());

    QVERIFY(coord.pushFrame(QStringLiteral("cam_r"), 10, 1005, ImageData(), &err));
    const auto bundle = coord.tryTakeReadyBundle(&reject);
    QVERIFY(bundle.has_value());
    QCOMPARE(bundle->sequenceId, quint64(10));
    QCOMPARE(bundle->frames.size(), 2);

    // TimestampWindow 测试：容差 20ms，超出 20ms 拒绝混帧，更新后落在窗口内交付
    TriggerGroupSpec tsSpec;
    tsSpec.id = QStringLiteral("tg_ts");
    tsSpec.sourceIds = QStringList{QStringLiteral("cam_l"), QStringLiteral("cam_r")};
    tsSpec.mode = TriggerSyncMode::TimestampWindow;
    tsSpec.maxSkewMs = 20;
    coord.configure(tsSpec);

    QVERIFY(coord.pushFrame(QStringLiteral("cam_l"), 1, 5000, ImageData(), &err));
    QVERIFY(coord.pushFrame(QStringLiteral("cam_r"), 1, 5045, ImageData(), &err));
    QVERIFY(!coord.tryTakeReadyBundle(&reject).has_value());
    QVERIFY(reject.contains(QStringLiteral("45 ms")));

    QVERIFY(coord.pushFrame(QStringLiteral("cam_r"), 2, 5012, ImageData(), &err));
    const auto tsBundle = coord.tryTakeReadyBundle(&reject);
    QVERIFY(tsBundle.has_value());
    QCOMPARE(tsBundle->frames.size(), 2);
}

QTEST_MAIN(TestMultiFlowAutoMap)
#include "test_multiflow_automap.moc"
