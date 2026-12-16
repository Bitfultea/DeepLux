#include <QApplication>
#include <QCheckBox>
#include <QSignalSpy>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <core/engine/RunSnapshot.h>
#include <core/geometry/MeasurementData.h>
#include <ui/display/3d/FitResultOverlay.h>
#include <ui/panels/MeasurementResultsPanel.h>

using namespace DeepLux;

class TestRunSnapshot : public QObject {
    Q_OBJECT

private slots:
    void testCoordinateFrameFromImageProvenance();
    void testRunSnapshotExtractsPlanePatchForAnyPlugin();
    void testBuildFitResultOverlayFromSceneItem();
    void testMeasurementResultsPanelAndFilter();
};

void TestRunSnapshot::testCoordinateFrameFromImageProvenance() {
    ImageCoordinateProvenance prov;
    prov.sourceImageId = QStringLiteral("img_0");
    prov.sourceSize = QSize(640, 480);
    QVERIFY(prov.offsetLocalOrigin(QPointF(100.0, 200.0)));
    QVERIFY(prov.isValid());

    const CoordinateFrame root = CoordinateFrame::identity(QStringLiteral("root"));
    QCOMPARE(root.kind, TransformKind::Identity);
    QCOMPARE(root.matrix[0], 1.0);
    QCOMPARE(root.matrix[5], 1.0);
    QCOMPARE(root.matrix[10], 1.0);
    QCOMPARE(root.matrix[15], 1.0);

    const CoordinateFrame cropFrame = CoordinateFrame::fromImageProvenance(
        QStringLiteral("module:crop_1"), QStringLiteral("root"), prov, QSize(120, 80));
    QCOMPARE(cropFrame.parentFrameId, QStringLiteral("root"));
    QCOMPARE(cropFrame.kind, TransformKind::Affine2D);
    QCOMPARE(cropFrame.matrix[2], 100.0);
    QCOMPARE(cropFrame.matrix[6], 200.0);
    QVERIFY(cropFrame.localBounds.valid);
    QCOMPARE(cropFrame.localBounds.rect2D, QRectF(0.0, 0.0, 120.0, 80.0));
}

void TestRunSnapshot::testRunSnapshotExtractsPlanePatchForAnyPlugin() {
    const QVariantList planeValues{0.0, 0.0, 1.0, 20.0, 0.0, 1.0, 0.0, 30.0, 1.0};

    RunSnapshotBuilder::ModuleSnapshotInput customPlaneMod;
    customPlaneMod.instanceId = QStringLiteral("planar_1");
    customPlaneMod.displayName = QStringLiteral("Hymson 平面度 1");
    customPlaneMod.pluginId = QStringLiteral("com.deeplux.plugin.custom.any_plane_producer");
    customPlaneMod.uiResultsMeta = QJsonObject{
        {QStringLiteral("planar_degree"), QJsonObject{{QStringLiteral("label"), QStringLiteral("平面度 (PV)")},
                                                      {QStringLiteral("unit"), QStringLiteral("mm")},
                                                      {QStringLiteral("order"), 10}}},
        {QStringLiteral("pass"),
         QJsonObject{{QStringLiteral("label"), QStringLiteral("合格判定")}, {QStringLiteral("order"), 20}}},
    };
    customPlaneMod.data.insert(QString::fromLatin1(MeasurementKeys::Plane), planeValues);
    customPlaneMod.data.insert(QStringLiteral("planar_degree"), 0.042);
    customPlaneMod.data.insert(QStringLiteral("pass"), false);
    customPlaneMod.data.insert(QStringLiteral("max_positive_dev"), 0.025);
    customPlaneMod.data.insert(QStringLiteral("max_negative_dev"), -0.017);
    customPlaneMod.data.insert(QStringLiteral("rms_dev"), 0.011);
    customPlaneMod.data.insert(QStringLiteral("point_count"), 1024);

    RunSnapshotBuilder::ModuleSnapshotInput okFitMod;
    okFitMod.instanceId = QStringLiteral("fit_2");
    okFitMod.displayName = QStringLiteral("区域2平面拟合");
    okFitMod.pluginId = QStringLiteral("FitPlane");
    okFitMod.data.insert(QString::fromLatin1(MeasurementKeys::Plane), planeValues);
    okFitMod.data.insert(QStringLiteral("flatness"), 0.012);
    okFitMod.data.insert(QStringLiteral("pass"), true);

    const RunSnapshot snapshot =
        RunSnapshotBuilder::build(QStringLiteral("main"), 7, QStringLiteral("run_01"), {customPlaneMod, okFitMod});

    QVERIFY(!snapshot.isEmpty());
    QVERIFY(snapshot.hasJudgement);
    QVERIFY(!snapshot.overallPass);

    const QList<SceneItem> planeItems = snapshot.sceneItemsOfKind(SceneItemKind::PlanePatch3D);
    QCOMPARE(planeItems.size(), 2);
    QCOMPARE(planeItems.at(0).moduleId, QStringLiteral("planar_1"));
    QCOMPARE(planeItems.at(1).moduleId, QStringLiteral("fit_2"));
    QCOMPARE(planeItems.at(0).payload.value(QStringLiteral("planar_degree")).toDouble(), 0.042);

    const QList<MeasurementItem> mod1Items = snapshot.measurementsForModule(QStringLiteral("planar_1"));
    QCOMPARE(mod1Items.size(), 2);
    QCOMPARE(mod1Items.at(0).label, QStringLiteral("平面度 (PV)"));
    QCOMPARE(mod1Items.at(0).unit, QStringLiteral("mm"));
    QVERIFY(mod1Items.at(0).isFailure());
    QVERIFY(mod1Items.at(1).isFailure());
}

void TestRunSnapshot::testBuildFitResultOverlayFromSceneItem() {
    SceneItem item;
    item.itemId = QStringLiteral("planar_1:plane_patch");
    item.moduleId = QStringLiteral("planar_1");
    item.kind = SceneItemKind::PlanePatch3D;
    item.payload.insert(QString::fromLatin1(MeasurementKeys::Plane),
                        QVariantList{0.0, 0.0, 2.0, 10.0, 0.0, 2.0, 0.0, 10.0, 2.0});
    item.payload.insert(QStringLiteral("display_name"), QStringLiteral("Hymson 平面度"));
    item.payload.insert(QStringLiteral("planar_degree"), 0.025);
    item.payload.insert(QStringLiteral("point_count"), 500);
    item.payload.insert(QStringLiteral("pass"), true);

    const auto overlay = buildFitResultOverlay(item, QRectF(0.0, 0.0, 10.0, 10.0));
    QVERIFY(overlay.has_value());
    QCOMPARE(overlay->faces.size(), 1);
    QCOMPARE(overlay->faces.first().vertices.size(), 4);
    const QString infoText = overlay->infoLines.join(QLatin1Char('\n'));
    QVERIFY(infoText.contains(QStringLiteral("平面拟合")));
    QVERIFY(infoText.contains(QStringLiteral("平面度 (PV)")));
    QVERIFY(infoText.contains(QStringLiteral("合格判定: OK")));

    SceneItem wrongKind = item;
    wrongKind.kind = SceneItemKind::TextCallout;
    QVERIFY(!buildFitResultOverlay(wrongKind, std::nullopt).has_value());
}

void TestRunSnapshot::testMeasurementResultsPanelAndFilter() {
    RunSnapshot snapshot;
    snapshot.flowId = QStringLiteral("main");
    snapshot.hasJudgement = true;
    snapshot.overallPass = false;

    MeasurementItem m1;
    m1.id = QStringLiteral("mod_a::flatness");
    m1.moduleId = QStringLiteral("mod_a");
    m1.moduleName = QStringLiteral("平面 A");
    m1.regionId = QStringLiteral("region_1");
    m1.regionLabel = QStringLiteral("区域 1");
    m1.label = QStringLiteral("平面度");
    m1.value = 0.015;
    m1.unit = QStringLiteral("mm");
    m1.pass = true;

    MeasurementItem m2;
    m2.id = QStringLiteral("mod_b::planar_degree");
    m2.moduleId = QStringLiteral("mod_b");
    m2.moduleName = QStringLiteral("平面 B");
    m2.regionId = QStringLiteral("region_2");
    m2.regionLabel = QStringLiteral("区域 2");
    m2.label = QStringLiteral("平面度 (PV)");
    m2.value = 0.088;
    m2.unit = QStringLiteral("mm");
    m2.tolMax = 0.05;
    m2.pass = false;

    snapshot.measurements = {m1, m2};

    MeasurementResultsPanel panel;
    panel.resize(720, 260);
    panel.show();
    QCoreApplication::processEvents();

    panel.setSnapshot(snapshot);
    QCOMPARE(panel.visibleRowCount(), 2);
    QCOMPARE(panel.overallStatusText(), QStringLiteral("NG"));

    auto* table = panel.findChild<QTableWidget*>(QStringLiteral("MeasurementResultsTable"));
    auto* ngCheck = panel.findChild<QCheckBox*>(QStringLiteral("MeasurementFilterNgOnlyCheck"));
    QVERIFY(table != nullptr);
    QVERIFY(ngCheck != nullptr);

    // 高亮特定模块不得回发 measurementSelected 死循环信号
    QSignalSpy selectedSpy(&panel, &MeasurementResultsPanel::measurementSelected);
    panel.highlightModule(QStringLiteral("mod_a"));
    QCOMPARE(selectedSpy.count(), 0);
    QCOMPARE(table->currentRow(), 0);

    // 勾选“仅看 NG”应只保留不合格行
    ngCheck->setChecked(true);
    QCOMPARE(panel.visibleRowCount(), 1);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("平面 B"));

    // 用户选择 NG 行应触发联动信号
    ngCheck->setChecked(false);
    QCOMPARE(panel.visibleRowCount(), 2);
    table->selectRow(1);
    QCoreApplication::processEvents();
    QCOMPARE(selectedSpy.count(), 1);
    QCOMPARE(selectedSpy.first().at(0).toString(), QStringLiteral("mod_b"));
    QCOMPARE(selectedSpy.first().at(1).toString(), QStringLiteral("region_2"));
    QCOMPARE(selectedSpy.first().at(2).toString(), QStringLiteral("mod_b::planar_degree"));

    panel.clear();
    QCOMPARE(panel.visibleRowCount(), 0);
    QCOMPARE(panel.overallStatusText(), QStringLiteral("就绪"));
}

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    TestRunSnapshot tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "test_runsnapshot.moc"
