#include <QApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTableWidget>
#include <QToolButton>
#include <QtTest/QtTest>
#include <core/display/ViewportBinding.h>
#include <core/engine/DisplayFrame.h>
#include <core/engine/RunSnapshot.h>
#include <core/geometry/MeasurementData.h>
#include <core/manager/ProjectManager.h>
#include <core/model/Project.h>
#include <core/model/ProjectMigrator.h>
#include <plugins/image_processing/CropImage/CropImagePlugin.h>
#include <ui/display/3d/Viewport3DContent.h>
#include <ui/display/DisplayManager.h>
#include <ui/display/ImageRefreshCoalescer.h>
#include <ui/panels/MeasurementResultsPanel.h>
#include <ui/views/MainWindow.h>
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

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    TestMultiRegionViewport tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_multiregion_viewport.moc"
