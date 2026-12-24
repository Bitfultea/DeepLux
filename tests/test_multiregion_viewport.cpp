#include <QApplication>
#include <QGridLayout>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QtTest/QtTest>
#include <core/display/ViewportBinding.h>
#include <core/engine/DisplayFrame.h>
#include <core/engine/EngineTestSupport.h>
#include <core/engine/RunSnapshot.h>
#include <core/geometry/MeasurementData.h>
#include <core/manager/ProjectManager.h>
#include <core/model/Project.h>
#include <core/model/ProjectMigrator.h>
#include <memory>
#include <plugins/image_processing/CropImage/CropImagePlugin.h>
#include <plugins/image_processing/ShowImage/ShowImagePlugin.h>
#include <ui/display/3d/Viewport3DContent.h>
#include <ui/display/DisplayManager.h>
#include <ui/display/ImageRefreshCoalescer.h>
#include <ui/panels/MeasurementResultsPanel.h>
#include <ui/views/MainWindow.h>
#include <ui/widgets/DetachableHostWindow.h>
#include <ui/widgets/FlowCanvas.h>
#include <ui/widgets/ViewportWidget.h>

using namespace DeepLux;

class TestMultiRegionViewport : public QObject {
    Q_OBJECT

private slots:
    void testCropImageStableRegionIdsAndDynamicPorts();
    void testProjectMigratorEnsuresCropRegionSpecs();
    void testDisplayManagerSplitPresetsAndProjectPersistence();
    void testCoalescerIsolatesFlowIdAndViewportId();
    void testFlowOverviewDisplaysMultipleColoredPlanePatches();
    void testFlowCanvasReadableLabelsAndExpandToggle();
    void testDefaultFollowSelectionShowsMultiRegionAndFocusesRow();
    void testSplit2PinnedViewportKeepsOwnContentOnSelectionSwitch();
    void testSplit3GridSpansAndLegacyLayoutCompat();
    void testToggleSoloViewportPreservesLayoutAndBindings();
    void testViewportPopOutReattachPreservesContentAndMode();
    void testFlowCanvasPopOutReattachRestoresTabAndSignals();
    void testDetachedHostsDestroyedWithMainWindowCleanly();
    void testShowImageTargetViewportParam();
};

void TestMultiRegionViewport::testCropImageStableRegionIdsAndDynamicPorts() {
    CropImagePlugin plugin;
    QVERIFY(plugin.initialize());

    QJsonArray rects{QJsonArray{50.0, 50.0, 20.0, 15.0, 0.0}, QJsonArray{150.0, 60.0, 25.0, 20.0, 0.0}};
    QJsonArray specs{
        QJsonObject{{QStringLiteral("id"), QStringLiteral("rect_left")},
                    {QStringLiteral("label"), QStringLiteral("左基准区")}},
        QJsonObject{{QStringLiteral("id"), QStringLiteral("rect_right")},
                    {QStringLiteral("label"), QStringLiteral("右台阶区")}},
    };
    plugin.setParams(QJsonObject{
        {QStringLiteral("rectangles"), rects},
        {QStringLiteral("regionSpecs"), specs},
        {QStringLiteral("outputFirstAsImage"), true},
        {QStringLiteral("mode"), QStringLiteral("2d")},
    });

    const QList<PortSpec> ports = plugin.outputPorts();
    auto hasPort = [&ports](const QString& id, const QString& label) {
        for (const PortSpec& p : ports) {
            if (p.id == id && (label.isEmpty() || p.displayName == label)) {
                return true;
            }
        }
        return false;
    };
    QVERIFY(hasPort(QStringLiteral("region:rect_left"), QStringLiteral("左基准区")));
    QVERIFY(hasPort(QStringLiteral("region:rect_right"), QStringLiteral("右台阶区")));
    QVERIFY(hasPort(QStringLiteral("regions"), QString()));

    QImage img(240, 140, QImage::Format_RGB32);
    img.fill(Qt::gray);
    PortValueMap inPorts;
    inPorts.insert(QStringLiteral("image"), QVariant::fromValue(ImageData(img)));
    PortValueMap outPorts;
    ExecutionContext ctx;
    const ExecutionResult res = plugin.execute(inPorts, outPorts, ctx);
    QVERIFY2(res.success, qPrintable(res.userMessage));
    QVERIFY(outPorts.contains(QStringLiteral("region:rect_left")));
    QVERIFY(outPorts.contains(QStringLiteral("region:rect_right")));
    QVERIFY(outPorts.contains(QStringLiteral("regions")));

    const ImageData leftCrop = outPorts.value(QStringLiteral("region:rect_left")).value<ImageData>();
    const ImageData rightCrop = outPorts.value(QStringLiteral("region:rect_right")).value<ImageData>();
    QCOMPARE(leftCrop.data(QStringLiteral("region_id")).toString(), QStringLiteral("rect_left"));
    QCOMPARE(leftCrop.data(QStringLiteral("region_label")).toString(), QStringLiteral("左基准区"));
    QCOMPARE(rightCrop.data(QStringLiteral("region_id")).toString(), QStringLiteral("rect_right"));
    QCOMPARE(rightCrop.data(QStringLiteral("region_label")).toString(), QStringLiteral("右台阶区"));
    QCOMPARE(outPorts.value(QStringLiteral("regions")).toList().size(), 2);

    // 删除第一个矩形后，第二个矩形仍稳定保持 rect_right 端口名不漂移
    rects.removeAt(0);
    specs.removeAt(0);
    plugin.setParams(QJsonObject{
        {QStringLiteral("rectangles"), rects},
        {QStringLiteral("regionSpecs"), specs},
        {QStringLiteral("outputFirstAsImage"), true},
        {QStringLiteral("mode"), QStringLiteral("2d")},
    });
    const QList<PortSpec> afterPorts = plugin.outputPorts();
    bool hasRight = false;
    bool hasLeft = false;
    for (const PortSpec& p : afterPorts) {
        hasRight |= (p.id == QLatin1String("region:rect_right"));
        hasLeft |= (p.id == QLatin1String("region:rect_left"));
    }
    QVERIFY(!hasLeft);
    QVERIFY(hasRight);
}

void TestMultiRegionViewport::testProjectMigratorEnsuresCropRegionSpecs() {
    Project project;
    ModuleInstance crop;
    crop.id = QStringLiteral("crop_legacy");
    crop.moduleId = QStringLiteral("CropImage");
    crop.params = QJsonObject{
        {QStringLiteral("rectangles"), QJsonArray{QJsonArray{10, 10, 5, 5, 0}, QJsonArray{30, 30, 5, 5, 0}}},
        {QStringLiteral("outputFirstAsImage"), true},
    };
    project.addModule(crop);

    QCOMPARE(ProjectMigrator::ensureCropRegionSpecs(project), 1);
    const auto migrated = project.moduleById(crop.id);
    QVERIFY(migrated.has_value());
    const QJsonArray specs = migrated->params.value(QStringLiteral("regionSpecs")).toArray();
    QCOMPARE(specs.size(), 2);
    QCOMPARE(specs.at(0).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("rect_0"));
    QCOMPARE(specs.at(1).toObject().value(QStringLiteral("id")).toString(), QStringLiteral("rect_1"));

    // 幂等校验
    QCOMPARE(ProjectMigrator::ensureCropRegionSpecs(project), 0);
}

void TestMultiRegionViewport::testDisplayManagerSplitPresetsAndProjectPersistence() {
    DisplayManager dm;
    QCOMPARE(dm.layoutPreset(), ViewportLayoutPreset::Single);
    QCOMPARE(dm.allViewports().size(), 1);

    dm.setLayoutPreset(ViewportLayoutPreset::Split2);
    QCOMPARE(dm.layoutPreset(), ViewportLayoutPreset::Split2);
    QCOMPARE(dm.allViewports().size(), 2);

    dm.setLayoutPreset(ViewportLayoutPreset::Grid4);
    QCOMPARE(dm.layoutPreset(), ViewportLayoutPreset::Grid4);
    QCOMPARE(dm.allViewports().size(), 4);

    ViewportBinding b1 = dm.viewportBinding(dm.viewportOrder().at(0));
    b1.sourceMode = ViewportSourceMode::FlowOverview;
    b1.flowId = QStringLiteral("flow_a");
    ViewportBinding b2 = dm.viewportBinding(dm.viewportOrder().at(1));
    b2.sourceMode = ViewportSourceMode::PinnedNode;
    b2.pinnedNodeId = QStringLiteral("fit_right");
    dm.setViewportBinding(b1);
    dm.setViewportBinding(b2);

    Project project;
    project.setViewportLayout(dm.layoutPreset());
    project.setViewportBindings(dm.allViewportBindings());

    const QJsonObject json = project.toJson();
    Project loaded;
    QVERIFY(loaded.fromJson(json));
    QCOMPARE(loaded.viewportLayout(), ViewportLayoutPreset::Grid4);
    QCOMPARE(loaded.viewportBindings().size(), 4);
    QCOMPARE(loaded.viewportBindings().at(0).sourceMode, ViewportSourceMode::FlowOverview);
    QCOMPARE(loaded.viewportBindings().at(0).flowId, QStringLiteral("flow_a"));
    QCOMPARE(loaded.viewportBindings().at(1).sourceMode, ViewportSourceMode::PinnedNode);
    QCOMPARE(loaded.viewportBindings().at(1).pinnedNodeId, QStringLiteral("fit_right"));
}

void TestMultiRegionViewport::testCoalescerIsolatesFlowIdAndViewportId() {
    ImageRefreshCoalescer coalescer;
    QList<QPair<QString, QString>> rendered;
    coalescer.setRenderCallback([&rendered](const DisplayFrame& frame) {
        rendered.append({frame.flowId, frame.runId});
    });

    DisplayFrame a1;
    a1.flowId = QStringLiteral("flow_a");
    a1.viewportId = QStringLiteral("main");
    a1.runId = QStringLiteral("rA1");
    a1.frameId = 1;

    DisplayFrame b1;
    b1.flowId = QStringLiteral("flow_b");
    b1.viewportId = QStringLiteral("main");
    b1.runId = QStringLiteral("rB1");
    b1.frameId = 1;

    coalescer.schedule(a1);
    coalescer.schedule(b1);

    QVERIFY(coalescer.hasPending(QStringLiteral("flow_a"), QStringLiteral("main")));
    QVERIFY(coalescer.hasPending(QStringLiteral("flow_b"), QStringLiteral("main")));
    QCOMPARE(coalescer.pendingRunId(QStringLiteral("flow_a"), QStringLiteral("main")), QStringLiteral("rA1"));
    QCOMPARE(coalescer.pendingRunId(QStringLiteral("flow_b"), QStringLiteral("main")), QStringLiteral("rB1"));

    coalescer.forceFlush();
    QCOMPARE(rendered.size(), 2);
}

void TestMultiRegionViewport::testFlowOverviewDisplaysMultipleColoredPlanePatches() {
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();

    auto* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm != nullptr);
    ViewportWidget* vp = dm->allViewports().first();
    QVERIFY(vp != nullptr);

    PointCloudData baseCloud;
    baseCloud.points = {{0.0, 0.0, 0.0}, {40.0, 0.0, 0.0}, {0.0, 40.0, 0.0}};
    DisplayData cloudData;
    cloudData.variant() = baseCloud;
    vp->displayData(cloudData);
    QCoreApplication::processEvents();
    QVERIFY(vp->viewport3D() && vp->viewport3D()->hasCloudBounds());

    ViewportBinding binding = dm->viewportBinding(vp->viewportId());
    binding.sourceMode = ViewportSourceMode::FlowOverview;
    dm->setViewportBinding(binding);

    RunSnapshotBuilder::ModuleSnapshotInput m1;
    m1.instanceId = QStringLiteral("fit_1");
    m1.displayName = QStringLiteral("左区域平面");
    m1.data.insert(QString::fromLatin1(MeasurementKeys::Plane),
                   QVariantList{0.0, 0.0, 1.0, 10.0, 0.0, 1.0, 0.0, 10.0, 1.0});
    m1.data.insert(QStringLiteral("plane_bounds"), QVariantList{0.0, 0.0, 10.0, 10.0});
    m1.data.insert(QStringLiteral("region_id"), QStringLiteral("rect_left"));

    RunSnapshotBuilder::ModuleSnapshotInput m2;
    m2.instanceId = QStringLiteral("fit_2");
    m2.displayName = QStringLiteral("右区域平面");
    m2.data.insert(QString::fromLatin1(MeasurementKeys::Plane),
                   QVariantList{20.0, 0.0, 2.0, 30.0, 0.0, 2.0, 20.0, 10.0, 2.0});
    m2.data.insert(QStringLiteral("plane_bounds"), QVariantList{20.0, 0.0, 30.0, 10.0});
    m2.data.insert(QStringLiteral("region_id"), QStringLiteral("rect_right"));

    DisplayFrame frame;
    frame.viewportId = vp->viewportId();
    frame.runSnapshot = RunSnapshotBuilder::build(QStringLiteral("main"), 1, QStringLiteral("run_ov"), {m1, m2});
    frame.moduleDataSnapshot.insert(m1.instanceId, m1.data);
    frame.moduleDataSnapshot.insert(m2.instanceId, m2.data);
    window.setLatestDisplayFrameForTest(frame);
    window.updateFitResultOverlay3DForTest(frame.moduleDataSnapshot);

    Viewport3DContent* content3D = vp->viewport3D();
    QVERIFY(content3D != nullptr);
    const QList<MeasurementOverlayFace3D> faces = content3D->measurementFaces3D();
    QCOMPARE(faces.size(), 2);
    QVERIFY(faces.at(0).fillColor != faces.at(1).fillColor);
    const QString info = content3D->measurementInfoPanel().join(QLatin1Char('\n'));
    QVERIFY(info.contains(QStringLiteral("概览: 2 个拟合面")));
    QVERIFY(info.contains(QStringLiteral("rect_left")));
    QVERIFY(info.contains(QStringLiteral("rect_right")));
}

void TestMultiRegionViewport::testFlowCanvasReadableLabelsAndExpandToggle() {
    FlowCanvas canvas;
    canvas.resize(400, 320);
    canvas.show();
    QCoreApplication::processEvents();

    const QString nodeId = canvas.addNode(QStringLiteral("com.deeplux.plugin.cropimage"), QStringLiteral("图像裁剪"),
                                          QPointF(40, 40), QStringLiteral("crop_1"));
    FlowNodeItem* node = canvas.nodeItem(nodeId);
    QVERIFY(node != nullptr);

    PortSpec pImg{QStringLiteral("image"), QStringLiteral("输出"), DataType::Image2D, false, false, false};
    PortSpec pR1{QStringLiteral("region:rect_0"), QStringLiteral("区域 1"), DataType::Image2D, false, false, false};
    PortSpec pR2{QStringLiteral("region:rect_1"), QStringLiteral("区域 2"), DataType::Image2D, false, false, false};
    canvas.refreshNodePorts(nodeId, {}, {pImg, pR1, pR2});

    const qreal deltaX = node->outputPortPos(QStringLiteral("region:rect_1")).x() -
                         node->outputPortPos(QStringLiteral("region:rect_0")).x();
    QVERIFY2(deltaX >= 40.0, qPrintable(QStringLiteral("Expected spacing >= 40px, got %1").arg(deltaX)));

    QToolButton* expandBtn = canvas.findChild<QToolButton*>(QStringLiteral("FlowCanvasExpandBtn"));
    QVERIFY(expandBtn != nullptr);
    QSignalSpy expandSpy(&canvas, &FlowCanvas::expandToggled);
    QTest::mouseClick(expandBtn, Qt::LeftButton);
    QCOMPARE(expandSpy.count(), 1);
    QCOMPARE(expandSpy.first().first().toBool(), true);
    QCOMPARE(expandBtn->text(), QStringLiteral("收起画布"));
}

void TestMultiRegionViewport::testDefaultFollowSelectionShowsMultiRegionAndFocusesRow() {
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();

    DisplayManager* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm != nullptr);
    ViewportWidget* vp = window.findChild<ViewportWidget*>();
    QVERIFY(vp != nullptr);

    PointCloudData cloud;
    cloud.points = {{0.0, 0.0, 1.0}, {30.0, 10.0, 2.0}};
    DisplayData cloudDisp;
    cloudDisp.variant() = cloud;
    dm->displayData(cloudDisp, 0, false);
    QCoreApplication::processEvents();
    QVERIFY(vp->viewport3D() && vp->viewport3D()->hasCloudBounds());

    // 确认处于默认 FollowSelection 模式，也能自动多区彩色叠加
    QCOMPARE(dm->viewportBinding(vp->viewportId()).sourceMode, ViewportSourceMode::FollowSelection);

    RunSnapshotBuilder::ModuleSnapshotInput m1;
    m1.instanceId = QStringLiteral("fit_1");
    m1.displayName = QStringLiteral("区域1拟合");
    m1.data.insert(QString::fromLatin1(MeasurementKeys::Plane),
                   QVariantList{0.0, 0.0, 1.0, 10.0, 0.0, 1.0, 0.0, 10.0, 1.0});
    m1.data.insert(QStringLiteral("plane_bounds"), QVariantList{0.0, 0.0, 10.0, 10.0});
    m1.data.insert(QStringLiteral("planar_degree"), 0.02);
    m1.data.insert(QStringLiteral("pass"), true);
    m1.data.insert(QStringLiteral("region_id"), QStringLiteral("rect_0"));

    RunSnapshotBuilder::ModuleSnapshotInput m2;
    m2.instanceId = QStringLiteral("fit_2");
    m2.displayName = QStringLiteral("区域2拟合");
    m2.data.insert(QString::fromLatin1(MeasurementKeys::Plane),
                   QVariantList{20.0, 0.0, 2.0, 30.0, 0.0, 2.0, 20.0, 10.0, 2.0});
    m2.data.insert(QStringLiteral("plane_bounds"), QVariantList{20.0, 0.0, 30.0, 10.0});
    m2.data.insert(QStringLiteral("planar_degree"), 0.03);
    m2.data.insert(QStringLiteral("pass"), true);
    m2.data.insert(QStringLiteral("region_id"), QStringLiteral("rect_1"));

    DisplayFrame frame;
    frame.viewportId = vp->viewportId();
    frame.runSnapshot = RunSnapshotBuilder::build(QStringLiteral("main"), 1, QStringLiteral("run_auto_ov"), {m1, m2});
    frame.moduleDataSnapshot.insert(m1.instanceId, m1.data);
    frame.moduleDataSnapshot.insert(m2.instanceId, m2.data);
    window.setLatestDisplayFrameForTest(frame);
    auto* resultsPanel = window.findChild<MeasurementResultsPanel*>();
    QVERIFY(resultsPanel != nullptr);
    resultsPanel->setSnapshot(frame.runSnapshot);
    window.updateFitResultOverlay3DForTest(frame.moduleDataSnapshot);

    Viewport3DContent* content3D = vp->viewport3D();
    QCOMPARE(content3D->measurementFaces3D().size(), 2);
    QVERIFY(content3D->measurementInfoPanel().join(QLatin1Char('\n')).contains(QStringLiteral("概览: 2 个拟合面")));

    // 在底部测量结果表点选特定区域行时，切换到单区域聚焦
    QTableWidget* table = resultsPanel->findChild<QTableWidget*>(QStringLiteral("MeasurementResultsTable"));
    QVERIFY(table != nullptr);
    QVERIFY(table->rowCount() >= 2);
    table->selectRow(0);
    QCoreApplication::processEvents();
    QCOMPARE(content3D->measurementFaces3D().size(), 1);
}

// Phase 1 验收：Split2 下 viewport_1 跟随选中、viewport_2 固定 FitPlane_B；
// 运行一轮（合成轮末快照帧）后切换主选择到 FitPlane_A，两块视口各自显示正确的
// 图像/点云与 3D 平面叠加且互不串台；中间帧（无快照）也不得抢占固定视口。
void TestMultiRegionViewport::testSplit2PinnedViewportKeepsOwnContentOnSelectionSwitch() {
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    QVERIFY(ProjectManager::instance().newProject());

    DisplayManager* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm);

    // Split2：viewport_1 跟随选中（默认绑定），viewport_2 固定到 FitPlane_B。
    const QString followId = dm->viewportOrder().value(0);
    QVERIFY(!followId.isEmpty());
    QList<ViewportBinding> bindings;
    ViewportBinding followBinding;
    followBinding.viewportId = followId;
    followBinding.sourceMode = ViewportSourceMode::FollowSelection;
    bindings.append(followBinding);
    ViewportBinding pinnedBinding;
    pinnedBinding.viewportId = QStringLiteral("viewport_2");
    pinnedBinding.sourceMode = ViewportSourceMode::PinnedNode;
    pinnedBinding.pinnedNodeId = QStringLiteral("FitPlane_B");
    bindings.append(pinnedBinding);
    dm->applyViewportBindings(ViewportLayoutPreset::Split2, bindings);
    QCOMPARE(dm->viewportOrder().size(), 2);
    ViewportWidget* vpFollow = dm->viewport(followId);
    ViewportWidget* vpPinned = dm->viewport(QStringLiteral("viewport_2"));
    QVERIFY(vpFollow);
    QVERIFY(vpPinned);

    // 种子媒体表：FitPlane_A=红(64x48)、FitPlane_B=蓝(80x60)——尺寸+颜色双重区分。
    // 身份与合成帧一致（未跑过真实 job：jobId=0，runId=引擎当前 lastRunId）。
    RunEngine& engine = RunEngine::instance();
    const QString runId = engine.lastRunId();
    RunEngineTestAccess engineAccess(engine);
    const auto makeEntry = [runId](const QImage& image, quint64 frameId) {
        DisplayMediaEntry entry;
        entry.media = ImageData(image);
        entry.jobId = 0;
        entry.runId = runId;
        entry.frameId = frameId;
        return entry;
    };
    QImage imageA(64, 48, QImage::Format_RGB32);
    imageA.fill(Qt::red);
    QImage imageB(80, 60, QImage::Format_RGB32);
    imageB.fill(Qt::blue);
    engineAccess.storeDisplayMediaEntryForTest(RunEngine::displayMediaKey(QStringLiteral("FitPlane_A")),
                                               makeEntry(imageA, 1));
    engineAccess.storeDisplayMediaEntryForTest(RunEngine::displayMediaKey(QStringLiteral("FitPlane_B")),
                                               makeEntry(imageB, 2));

    // 轮末快照帧：两个拟合模块各自带平面参数与点云（A 云 x∈[0,10]，B 云 x∈[100,130]）。
    RunSnapshotBuilder::ModuleSnapshotInput inputA;
    inputA.instanceId = QStringLiteral("FitPlane_A");
    inputA.displayName = QStringLiteral("Plane A");
    inputA.data.insert(QString::fromLatin1(MeasurementKeys::Plane),
                       QVariantList{0.0, 0.0, 1.0, 10.0, 0.0, 1.0, 0.0, 10.0, 1.0});
    inputA.data.insert(QStringLiteral("plane_bounds"), QVariantList{0.0, 0.0, 10.0, 10.0});
    PointCloudData cloudA;
    cloudA.points = {{0.0, 0.0, 0.0}, {10.0, 0.0, 1.0}, {0.0, 10.0, 1.0}};
    inputA.data.insert(QString::fromLatin1(MeasurementKeys::PointCloud), QVariant::fromValue(cloudA));

    RunSnapshotBuilder::ModuleSnapshotInput inputB;
    inputB.instanceId = QStringLiteral("FitPlane_B");
    inputB.displayName = QStringLiteral("Plane B");
    inputB.data.insert(QString::fromLatin1(MeasurementKeys::Plane),
                       QVariantList{100.0, 0.0, 1.0, 110.0, 0.0, 1.0, 100.0, 10.0, 1.0});
    inputB.data.insert(QStringLiteral("plane_bounds"), QVariantList{100.0, 0.0, 130.0, 10.0});
    PointCloudData cloudB;
    cloudB.points = {{100.0, 0.0, 0.0}, {130.0, 0.0, 1.0}, {100.0, 10.0, 1.0}};
    inputB.data.insert(QString::fromLatin1(MeasurementKeys::PointCloud), QVariant::fromValue(cloudB));

    DisplayFrame frame;
    frame.flowId = QStringLiteral("main");
    frame.jobId = 0;
    frame.runId = runId;
    frame.frameId = 2;
    frame.moduleId = QStringLiteral("FitPlane_A");
    frame.viewportId = QStringLiteral("main");
    frame.image = imageA;
    frame.runSnapshot = RunSnapshotBuilder::build(QStringLiteral("main"), 0, runId, {inputA, inputB});
    frame.moduleDataSnapshot.insert(inputA.instanceId, inputA.data);
    frame.moduleDataSnapshot.insert(inputB.instanceId, inputB.data);

    window.renderDisplayFrameForTest(frame);
    QCoreApplication::processEvents();

    // 底图路由：跟随视口显示 A（红），固定视口显示 B（蓝）——互不串台。
    QCOMPARE(vpFollow->currentImage().size(), QSize(64, 48));
    QCOMPARE(vpPinned->currentImage().size(), QSize(80, 60));
    // 底云各自在正确坐标系：固定视口的云必须落在 B 的 x∈[100,130] 区域。
    QVERIFY(vpFollow->viewport3D() && vpFollow->viewport3D()->hasCloudBounds());
    QVERIFY(vpPinned->viewport3D() && vpPinned->viewport3D()->hasCloudBounds());
    QVERIFY2(vpFollow->viewport3D()->cloudBounds()->center().x() < 50.0,
             qPrintable(QStringLiteral("follow viewport cloud must be A's (x≈5), got %1")
                            .arg(vpFollow->viewport3D()->cloudBounds()->center().x())));
    QVERIFY2(vpPinned->viewport3D()->cloudBounds()->center().x() > 50.0,
             qPrintable(QStringLiteral("pinned viewport cloud must be B's (x≈115), got %1")
                            .arg(vpPinned->viewport3D()->cloudBounds()->center().x())));
    // 3D 叠加：固定视口只有 B 面片；跟随视口（无选择）显示两个面片的概览。
    QVERIFY2(vpPinned->viewport3D()->measurementFaces3D().size() == 1,
             qPrintable(QStringLiteral("pinned viewport must show only B's patch, got %1")
                            .arg(vpPinned->viewport3D()->measurementFaces3D().size())));
    QCOMPARE(vpFollow->viewport3D()->measurementFaces3D().size(), 2);

    // 切换主选择到 FitPlane_A：固定视口不得被抢占（图像/云/叠加仍是 B）。
    window.selectModuleForCapture(QStringLiteral("FitPlane_A"));
    QCoreApplication::processEvents();
    QCOMPARE(vpPinned->currentImage().size(), QSize(80, 60));
    QVERIFY(vpPinned->viewport3D()->cloudBounds()->center().x() > 50.0);
    QCOMPARE(vpPinned->viewport3D()->measurementFaces3D().size(), 1);
    // 跟随视口聚焦到 A：单面片。
    QCOMPARE(vpFollow->currentImage().size(), QSize(64, 48));
    QCOMPARE(vpFollow->viewport3D()->measurementFaces3D().size(), 1);

    // 中间帧（无快照，viewportId="main"）：落到跟随视口，不覆盖固定视口。
    DisplayFrame midFrame;
    midFrame.flowId = QStringLiteral("main");
    midFrame.jobId = 0;
    midFrame.runId = runId;
    midFrame.frameId = 3;
    midFrame.moduleId = QStringLiteral("ShowImage_X");
    midFrame.viewportId = QStringLiteral("main");
    QImage imageG(72, 54, QImage::Format_RGB32);
    imageG.fill(Qt::green);
    midFrame.image = imageG;
    window.renderDisplayFrameForTest(midFrame);
    QCOMPARE(vpFollow->currentImage().size(), QSize(72, 54));
    QCOMPARE(vpPinned->currentImage().size(), QSize(80, 60));
}

// Phase 3 验收：Split3 = 左 1 跨两行大图 + 右侧上下 2 小图（列宽 3:2）；
// 旧版 .dproj（viewportLayout 为 1/2/4 或缺失/未知值）零警告向上兼容。
void TestMultiRegionViewport::testSplit3GridSpansAndLegacyLayoutCompat() {
    // 窗口要足够宽：视口最小宽度合计约 712px，中央显示区过窄时布局等分挤压
    //（既有行为，Split2 同样如此），3:2 列拉伸只在空间富余时生效。
    MainWindow window;
    window.resize(2400, 1400);
    window.show();
    QCoreApplication::processEvents();
    DisplayManager* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm);
    dm->setLayoutPreset(ViewportLayoutPreset::Split3);
    QCoreApplication::processEvents();
    QCOMPARE(dm->allViewports().size(), 3);
    QCOMPARE(dm->layoutPreset(), ViewportLayoutPreset::Split3);

    ViewportWidget* vpLeft = dm->viewport(dm->viewportOrder().at(0));
    ViewportWidget* vpTopRight = dm->viewport(dm->viewportOrder().at(1));
    ViewportWidget* vpBottomRight = dm->viewport(dm->viewportOrder().at(2));
    QVERIFY(vpLeft && vpTopRight && vpBottomRight);
    QVERIFY(vpLeft->isVisible() && vpTopRight->isVisible() && vpBottomRight->isVisible());
    // 左侧大图跨两行：高度覆盖右侧两格之和；列宽 3:2 → 左格更宽。
    QVERIFY2(vpLeft->height() > vpTopRight->height() + 20,
             qPrintable(QStringLiteral("left big cell must span two rows: %1 vs %2")
                            .arg(vpLeft->height())
                            .arg(vpTopRight->height())));
    QVERIFY2(vpLeft->width() > vpTopRight->width(),
             qPrintable(QStringLiteral("left column must be wider (3:2 stretch): %1 vs %2")
                            .arg(vpLeft->width())
                            .arg(vpTopRight->width())));
    // 右侧两格上下排列、左对齐。
    QVERIFY(vpBottomRight->y() > vpTopRight->y());
    QCOMPARE(vpBottomRight->x(), vpTopRight->x());

    // 旧版 .dproj 兼容：3 往返；缺失/未知值回退 Single；1/2/4 原样映射。
    Project project;
    project.setViewportLayout(ViewportLayoutPreset::Split3);
    Project reloaded;
    QVERIFY(reloaded.fromJson(project.toJson()));
    QCOMPARE(reloaded.viewportLayout(), ViewportLayoutPreset::Split3);

    QJsonObject baseJson = project.toJson();
    baseJson.remove(QStringLiteral("viewportLayout"));
    Project legacyMissing;
    QVERIFY(legacyMissing.fromJson(baseJson));
    QCOMPARE(legacyMissing.viewportLayout(), ViewportLayoutPreset::Single);

    const struct {
        int raw;
        ViewportLayoutPreset expected;
    } legacyCases[] = {
        {1, ViewportLayoutPreset::Single},
        {2, ViewportLayoutPreset::Split2},
        {4, ViewportLayoutPreset::Grid4},
        {7, ViewportLayoutPreset::Single},
    };
    for (const auto& testCase : legacyCases) {
        QJsonObject json = project.toJson();
        json[QStringLiteral("viewportLayout")] = testCase.raw;
        Project legacy;
        QVERIFY2(legacy.fromJson(json), qPrintable(QStringLiteral("legacy layout %1 must load").arg(testCase.raw)));
        QCOMPARE(legacy.viewportLayout(), testCase.expected);
    }
}

// Phase 3 验收：toggleSoloViewport 放大/还原后布局预设与绑定无丢失；
// 按钮/Esc/销毁路径都恢复分屏；未知视口 no-op。
void TestMultiRegionViewport::testToggleSoloViewportPreservesLayoutAndBindings() {
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    DisplayManager* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm);
    dm->setLayoutPreset(ViewportLayoutPreset::Split2);
    QCoreApplication::processEvents();
    const QString firstId = dm->viewportOrder().at(0);
    const QString secondId = dm->viewportOrder().at(1);
    ViewportWidget* first = dm->viewport(firstId);
    ViewportWidget* second = dm->viewport(secondId);
    QVERIFY(first && second);

    ViewportBinding pinned = dm->viewportBinding(secondId);
    pinned.sourceMode = ViewportSourceMode::PinnedNode;
    pinned.pinnedNodeId = QStringLiteral("fit_x");
    dm->setViewportBinding(pinned);

    QStringList soloChanges;
    connect(dm, &DisplayManager::soloViewportChanged, &window,
            [&soloChanges](const QString& id) { soloChanges.append(id); });

    // 按钮级 solo：ViewportMaximizeBtn_<id> 点击 → 放大；勾选态回填按钮。
    QToolButton* soloBtn = second->findChild<QToolButton*>(QStringLiteral("ViewportMaximizeBtn_") + secondId);
    QVERIFY(soloBtn);
    QTest::mouseClick(soloBtn, Qt::LeftButton);
    QCoreApplication::processEvents();
    QCOMPARE(dm->soloViewportId(), secondId);
    QVERIFY(second->isVisible());
    QVERIFY(!first->isVisible());
    QCOMPARE(soloChanges.size(), 1);
    QCOMPARE(soloChanges.first(), secondId);
    QVERIFY(soloBtn->isChecked());
    // solo 不触碰持久化预设与绑定。
    QCOMPARE(dm->layoutPreset(), ViewportLayoutPreset::Split2);
    QCOMPARE(dm->viewportBinding(secondId).pinnedNodeId, QStringLiteral("fit_x"));

    // 再次点击同一视口 = 恢复分屏。
    QTest::mouseClick(soloBtn, Qt::LeftButton);
    QCoreApplication::processEvents();
    QVERIFY(dm->soloViewportId().isEmpty());
    QVERIFY(first->isVisible() && second->isVisible());
    QVERIFY(!soloBtn->isChecked());

    // 放大 viewport_1 后按 Esc 退出。
    QToolButton* firstSoloBtn = first->findChild<QToolButton*>(QStringLiteral("ViewportMaximizeBtn_") + firstId);
    QVERIFY(firstSoloBtn);
    QTest::mouseClick(firstSoloBtn, Qt::LeftButton);
    QCoreApplication::processEvents();
    QCOMPARE(dm->soloViewportId(), firstId);
    QTest::keyClick(&window, Qt::Key_Escape);
    QCoreApplication::processEvents();
    QVERIFY(dm->soloViewportId().isEmpty());
    QVERIFY(first->isVisible() && second->isVisible());

    // 切换目标 = 换 solo 视口；未知视口 no-op；销毁 solo 目标自动恢复。
    dm->toggleSoloViewport(firstId);
    dm->toggleSoloViewport(secondId);
    QCOMPARE(dm->soloViewportId(), secondId);
    // 切换分屏预设时自动退出 solo（避免停留在旧 Solo 视图）。
    dm->setLayoutPreset(ViewportLayoutPreset::Split3);
    QVERIFY(dm->soloViewportId().isEmpty());
    QCOMPARE(soloChanges.last(), QString());
    QCOMPARE(dm->allViewports().size(), 3);
    dm->toggleSoloViewport(firstId);
    QCOMPARE(dm->soloViewportId(), firstId);
    dm->toggleSoloViewport(QStringLiteral("viewport_99"));
    QCOMPARE(dm->soloViewportId(), firstId);
    dm->destroyViewport(firstId);
    QVERIFY(dm->soloViewportId().isEmpty());
    QCOMPARE(soloChanges.last(), QString());
}

// Phase 4 验收 1：视口（2D 图像 + 3D 点云）弹出 → 弹窗内刷新数据 → 关闭归位后，
// 内容/绑定完整保留、占位卡片接管原位、无崩溃/黑屏。
void TestMultiRegionViewport::testViewportPopOutReattachPreservesContentAndMode() {
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    DisplayManager* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm);
    dm->setLayoutPreset(ViewportLayoutPreset::Split2);
    QCoreApplication::processEvents();
    const QString secondId = dm->viewportOrder().at(1);
    ViewportWidget* vp2 = dm->viewport(secondId);
    QVERIFY(vp2);

    // 双数据（图像 + 点云）与固定绑定。
    QImage image(64, 48, QImage::Format_RGB32);
    image.fill(Qt::blue);
    PointCloudData cloud;
    cloud.points = {{0.0, 0.0, 0.0}, {10.0, 0.0, 0.0}, {0.0, 10.0, 0.0}};
    DisplayData cloudData;
    cloudData.variant() = cloud;
    dm->displayDualDataToViewport(image, cloudData, secondId);
    QCoreApplication::processEvents();
    QVERIFY(vp2->viewport3D() && vp2->viewport3D()->hasCloudBounds());
    ViewportBinding binding = dm->viewportBinding(secondId);
    binding.sourceMode = ViewportSourceMode::PinnedNode;
    binding.pinnedNodeId = QStringLiteral("fit_x");
    dm->setViewportBinding(binding);

    // 弹出：按钮点击 → 宿主窗口 + 占位卡片 + m_viewports 引用不变。
    QToolButton* popBtn = vp2->findChild<QToolButton*>(QStringLiteral("ViewportPopOutBtn_") + secondId);
    QVERIFY(popBtn);
    QTest::mouseClick(popBtn, Qt::LeftButton);
    QCoreApplication::processEvents();
    DetachableHostWindow* host = window.findChild<DetachableHostWindow*>();
    QVERIFY(host);
    QVERIFY(host->isVisible());
    QCOMPARE(host->content(), static_cast<QWidget*>(vp2));
    QVERIFY(dm->isViewportPoppedOut(secondId));
    QCOMPARE(dm->viewport(secondId), vp2); // 引用保持不变
    QWidget* placeholder = dm->placeholderFor(secondId);
    QVERIFY(placeholder);
    QCOMPARE(placeholder->parentWidget(), dm->centralDisplay()); // 占位卡片接管原网格位置
    QCOMPARE(popBtn->text(), QStringLiteral("归位"));

    // 弹出期间刷新数据：直接在弹窗内更新。
    QImage updated(80, 60, QImage::Format_RGB32);
    updated.fill(Qt::green);
    dm->displayImage(updated, secondId, /*preserveView=*/false);
    QCoreApplication::processEvents();
    QCOMPARE(vp2->currentImage().size(), QSize(80, 60));

    // 关闭弹窗 → 归位：内容/绑定/3D 状态完整保留。
    host->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
    QVERIFY(!dm->isViewportPoppedOut(secondId));
    QVERIFY(window.findChild<DetachableHostWindow*>() == nullptr);
    QCOMPARE(dm->viewport(secondId), vp2);
    QVERIFY(vp2->isVisible()); // 回到网格且可见
    QCOMPARE(dm->viewportBinding(secondId).pinnedNodeId, QStringLiteral("fit_x"));
    QCOMPARE(vp2->currentImage().size(), QSize(80, 60));
    // 无黑屏：3D 内容（点云包围盒）在 reparent 后仍有效。
    QVERIFY(vp2->viewport3D() && vp2->viewport3D()->hasCloudBounds());
    QCOMPARE(popBtn->text(), QStringLiteral("弹出"));
}

// Phase 4 验收 2：FlowCanvas 弹出 → 弹窗内加节点 → 归位后原 Tab 位置恢复、
// 占位页移除、内容保留、信号链正常（展开切换仍触发）。
void TestMultiRegionViewport::testFlowCanvasPopOutReattachRestoresTabAndSignals() {
    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    FlowCanvas* canvas = window.findChild<FlowCanvas*>();
    QVERIFY(canvas);
    // Tab 页的实际父级是 QTabWidget 内部的 QStackedWidget：向上查找宿主 TabWidget。
    const auto tabWidgetOf = [](QWidget* widget) -> QTabWidget* {
        for (QWidget* w = widget; w; w = w->parentWidget()) {
            if (QTabWidget* tabs = qobject_cast<QTabWidget*>(w)) {
                return tabs;
            }
        }
        return nullptr;
    };
    QTabWidget* tabs = tabWidgetOf(canvas);
    QVERIFY(tabs);
    const int originalIndex = tabs->indexOf(canvas);
    QVERIFY(originalIndex >= 0);

    // 若画布弹出前处于「展开画布」状态，弹出时应先收起主窗口侧栏，不继续占宽。
    tabs->setCurrentWidget(canvas);
    QCoreApplication::processEvents();
    QToolButton* expandBtnBeforePop = canvas->findChild<QToolButton*>(QStringLiteral("FlowCanvasExpandBtn"));
    QVERIFY(expandBtnBeforePop);
    QTest::mouseClick(expandBtnBeforePop, Qt::LeftButton);
    QCoreApplication::processEvents();
    QVERIFY(expandBtnBeforePop->isChecked());

    QToolButton* popBtn = canvas->findChild<QToolButton*>(QStringLiteral("FlowCanvasPopOutBtn"));
    QVERIFY(popBtn);
    QTest::mouseClick(popBtn, Qt::LeftButton);
    QCoreApplication::processEvents();
    QVERIFY(!expandBtnBeforePop->isChecked());
    if (QWidget* processPanel = window.findChild<QWidget*>(QStringLiteral("ProcessPanelWidget"))) {
        QVERIFY(processPanel->maximumWidth() < 1000);
    }
    DetachableHostWindow* host = window.findChild<DetachableHostWindow*>();
    QVERIFY(host);
    QCOMPARE(host->content(), static_cast<QWidget*>(canvas));
    QCOMPARE(popBtn->text(), QStringLiteral("归位"));
    // 占位 Tab 页在原位置。
    QWidget* placeholder = window.findChild<QWidget*>(QStringLiteral("FlowCanvasPopOutPlaceholder"));
    QVERIFY(placeholder);
    QCOMPARE(tabWidgetOf(placeholder), tabs);
    QCOMPARE(tabs->indexOf(placeholder), originalIndex);

    // 弹窗内交互：添加节点。
    const QString nodeId = canvas->addNode(QStringLiteral("com.deeplux.plugin.cropimage"), QStringLiteral("图像裁剪"),
                                           QPointF(40, 40), QStringLiteral("pop_node"));
    QVERIFY(canvas->nodeItem(nodeId));

    // 关闭弹窗 → 归位：画布回原 Tab 位置，内容保留，按钮文案复位。
    host->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
    QCOMPARE(tabs->indexOf(canvas), originalIndex);
    QVERIFY(window.findChild<QWidget*>(QStringLiteral("FlowCanvasPopOutPlaceholder")) == nullptr);
    QVERIFY(canvas->nodeItem(nodeId));
    QCOMPARE(popBtn->text(), QStringLiteral("独立窗口"));
    // 非当前 Tab 页天然不可见（QStackedWidget 语义）：切到画布页后可见性正常。
    tabs->setCurrentWidget(canvas);
    QCoreApplication::processEvents();
    QVERIFY(canvas->isVisible());

    // 归位后展开信号链仍工作。
    QSignalSpy expandSpy(canvas, &FlowCanvas::expandToggled);
    QToolButton* expandBtn = canvas->findChild<QToolButton*>(QStringLiteral("FlowCanvasExpandBtn"));
    QVERIFY(expandBtn);
    QTest::mouseClick(expandBtn, Qt::LeftButton);
    QCOMPARE(expandSpy.count(), 1);
}

// Phase 4 验收 3：弹窗未关闭时销毁主窗口——宿主随主窗口销毁、无悬空引用、
// 无崩溃、进程可继续（不阻塞退出）。
void TestMultiRegionViewport::testDetachedHostsDestroyedWithMainWindowCleanly() {
    QPointer<DetachableHostWindow> hostPtr;
    {
        MainWindow window;
        window.show();
        QCoreApplication::processEvents();
        DisplayManager* dm = window.findChild<DisplayManager*>();
        QVERIFY(dm);
        dm->setLayoutPreset(ViewportLayoutPreset::Split2);
        QCoreApplication::processEvents();
        ViewportWidget* vp2 = dm->viewport(dm->viewportOrder().at(1));
        QVERIFY(vp2);
        QToolButton* popBtn = vp2->findChild<QToolButton*>(QStringLiteral("ViewportPopOutBtn_") + vp2->viewportId());
        QVERIFY(popBtn);
        QTest::mouseClick(popBtn, Qt::LeftButton);
        FlowCanvas* canvas = window.findChild<FlowCanvas*>();
        QVERIFY(canvas);
        QToolButton* canvasBtn = canvas->findChild<QToolButton*>(QStringLiteral("FlowCanvasPopOutBtn"));
        QVERIFY(canvasBtn);
        QTest::mouseClick(canvasBtn, Qt::LeftButton);
        QCoreApplication::processEvents();
        hostPtr = window.findChild<DetachableHostWindow*>();
        QVERIFY(!hostPtr.isNull());
        // 不手动关闭弹窗：直接析构主窗口（restoreAllDetachedContent 必须先把内容归位）。
    }
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCoreApplication::processEvents();
    QVERIFY(hostPtr.isNull()); // 宿主随主窗口销毁，无悬空顶层窗口
    // 引擎状态干净、事件循环可继续（无死锁/无崩溃）。
    QVERIFY(!RunEngine::instance().isBusy());
}

// Phase 5 验收：ShowImage 的 targetViewport 可选参数——默认自动（空），
// 指定后 preferredViewport() 返回该视口（引擎按身份直投）；非法值被参数契约拒绝；
// clone/setParams 完整保留参数。业务插件不耦合视口号（仅展示插件有此参数）。
void TestMultiRegionViewport::testShowImageTargetViewportParam() {
    ShowImagePlugin plugin;
    QVERIFY(plugin.initialize());

    // 默认：自动（空串）——帧仍走 "main" 主显示流；默认参数必须通过校验。
    QCOMPARE(plugin.preferredViewport(), QString());
    QString error;
    QVERIFY2(plugin.validateParams(plugin.currentParams(), error), qPrintable(error));

    // 指定视口：preferredViewport() 返回该值。
    plugin.setParam(QStringLiteral("targetViewport"), QStringLiteral("viewport_2"));
    QCOMPARE(plugin.preferredViewport(), QStringLiteral("viewport_2"));
    QVERIFY(plugin.validateParams(plugin.currentParams(), error));

    // 非法视口被校验拒绝（枚举范围）。
    QJsonObject bad = plugin.currentParams();
    bad[QStringLiteral("targetViewport")] = QStringLiteral("viewport_9");
    QVERIFY2(!plugin.validateParams(bad, error), "viewport_9 must be rejected");

    // clone 完整保留参数（工程节点由模板 clone，实例独立）。
    std::unique_ptr<IModule> cloned(plugin.clone());
    QVERIFY(cloned);
    auto* showCloned = qobject_cast<ShowImagePlugin*>(cloned.get());
    QVERIFY(showCloned);
    QCOMPARE(showCloned->preferredViewport(), QStringLiteral("viewport_2"));
    cloned.release();
    delete showCloned;

    // setParams 全量替换（工程加载路径）同样生效。
    plugin.setParams(QJsonObject{
        {QStringLiteral("targetViewport"), QStringLiteral("viewport_4")},
        {QStringLiteral("windowTitle"), QStringLiteral("T")},
        {QStringLiteral("delay"), 0},
    });
    QCOMPARE(plugin.preferredViewport(), QStringLiteral("viewport_4"));
    QVERIFY(plugin.validateParams(plugin.currentParams(), error));

    // Phase 1 × Phase 5 端到端：Split2 下 viewport_2 保持默认 FollowSelection，
    // ShowImage_2 指定 targetViewport="viewport_2"；跑完一轮结算轮末快照时，
    // viewport_2 仍保留 ShowImage_2 的直投图像，不被默认 FollowSelection 覆写。
    class StubImageSource final : public ModuleBase {
    public:
        StubImageSource() {
            m_moduleId = QStringLiteral("com.deeplux.test.stubsource");
            m_name = QStringLiteral("合成图像源");
            PortSpec out{QStringLiteral("image"), QStringLiteral("图像"), DataType::Image2D, false, false, false};
            setPorts({}, {out});
        }
        QWidget* createConfigWidget() override {
            return nullptr;
        }

    protected:
        bool process(const ImageData& /*input*/, ImageData& output) override {
            QImage img(240, 180, QImage::Format_RGB32);
            img.fill(Qt::darkGray);
            output = ImageData(img);
            return true;
        }
        IModule* cloneImpl() const override {
            return new StubImageSource();
        }
    };

    MainWindow window;
    window.show();
    QCoreApplication::processEvents();
    Project* project = ProjectManager::instance().newProject();
    QVERIFY(project);
    DisplayManager* dm = window.findChild<DisplayManager*>();
    QVERIFY(dm);
    dm->setLayoutPreset(ViewportLayoutPreset::Split2);
    QCoreApplication::processEvents();
    QCOMPARE(dm->viewportOrder().size(), 2);
    ViewportWidget* vp1 = dm->viewport(dm->viewportOrder().at(0));
    ViewportWidget* vp2 = dm->viewport(QStringLiteral("viewport_2"));
    QVERIFY(vp1 && vp2);

    auto* src = new StubImageSource();
    src->setInstanceName(QStringLiteral("src_e2e"));
    QVERIFY(src->initialize());

    auto* crop = new CropImagePlugin();
    crop->setInstanceName(QStringLiteral("crop_e2e"));
    crop->setParams(QJsonObject{
        {QStringLiteral("rectangles"), QJsonArray{QJsonArray{40, 30, 30, 20, 0}, QJsonArray{120, 90, 48, 36, 0}}},
        {QStringLiteral("regionSpecs"), QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("rect_0")},
                                                               {QStringLiteral("label"), QStringLiteral("区1")}},
                                                   QJsonObject{{QStringLiteral("id"), QStringLiteral("rect_1")},
                                                               {QStringLiteral("label"), QStringLiteral("区2")}}}},
        {QStringLiteral("outputFirstAsImage"), true},
        {QStringLiteral("mode"), QStringLiteral("2d")},
    });
    QVERIFY(crop->initialize());

    auto* show1 = new ShowImagePlugin();
    show1->setInstanceName(QStringLiteral("show_1"));
    show1->setParams(QJsonObject{{QStringLiteral("windowTitle"), QStringLiteral("S1")},
                                 {QStringLiteral("delay"), 0},
                                 {QStringLiteral("targetViewport"), QString()}});
    QVERIFY(show1->initialize());

    auto* show2 = new ShowImagePlugin();
    show2->setInstanceName(QStringLiteral("show_2"));
    show2->setParams(QJsonObject{{QStringLiteral("windowTitle"), QStringLiteral("S2")},
                                 {QStringLiteral("delay"), 0},
                                 {QStringLiteral("targetViewport"), QStringLiteral("viewport_2")}});
    QVERIFY(show2->initialize());

    auto addToProject = [&](const QString& id, const QString& pluginId, ModuleBase* mod) {
        ModuleInstance inst;
        inst.id = id;
        inst.moduleId = pluginId;
        inst.name = id;
        inst.params = mod->currentParams();
        project->addModule(inst);
        window.registerFlowModule(id, mod);
    };
    addToProject(QStringLiteral("src_e2e"), QStringLiteral("com.deeplux.test.stubsource"), src);
    addToProject(QStringLiteral("crop_e2e"), QStringLiteral("CropImage"), crop);
    addToProject(QStringLiteral("show_1"), QStringLiteral("ShowImage"), show1);
    addToProject(QStringLiteral("show_2"), QStringLiteral("ShowImage"), show2);

    auto addEdge = [&](const QString& fromMod, const QString& fromPort, const QString& toMod, const QString& toPort) {
        ModuleConnection edge;
        edge.fromModuleId = fromMod;
        edge.fromPort = fromPort;
        edge.toModuleId = toMod;
        edge.toPort = toPort;
        edge.edgeType = QStringLiteral("data");
        project->addConnection(edge);
    };
    addEdge(QStringLiteral("src_e2e"), QStringLiteral("image"), QStringLiteral("crop_e2e"), QStringLiteral("image"));
    addEdge(QStringLiteral("crop_e2e"), QStringLiteral("region:rect_0"), QStringLiteral("show_1"),
            QStringLiteral("image"));
    addEdge(QStringLiteral("crop_e2e"), QStringLiteral("region:rect_1"), QStringLiteral("show_2"),
            QStringLiteral("image"));
    QCoreApplication::processEvents();

    // 即使当前选中 show_1，轮末结算也不得用 show_1 覆写 show_2 直投到 viewport_2 的图像。
    window.selectModuleForCapture(QStringLiteral("show_1"));
    QCoreApplication::processEvents();

    QVERIFY(QMetaObject::invokeMethod(&window, "syncModulesToRunEngine", Qt::DirectConnection));
    QVERIFY(QMetaObject::invokeMethod(&window, "onRunOnce", Qt::DirectConnection));
    QTRY_VERIFY_WITH_TIMEOUT(!RunEngine::instance().isBusy(), 5000);
    QCoreApplication::processEvents();
    QTRY_COMPARE_WITH_TIMEOUT(vp2->currentImage().size(), QSize(96, 72), 2000);
    QCOMPARE(vp1->currentImage().size(), QSize(60, 40));
}

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    TestMultiRegionViewport tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_multiregion_viewport.moc"
