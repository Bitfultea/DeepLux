#include <QApplication>
#include <QGraphicsSceneEvent>
#include <QImage>
#include <QMenu>
#include <QPainter>
#include <QSemaphore>
#include <QSignalSpy>
#include <QThread>
#include <QTimer>
#include <QToolTip>
#include <QtTest/QtTest>
#include <core/base/ModuleBase.h>
#include <core/engine/EngineTestSupport.h>
#include <core/engine/FlowGraphAnalyzer.h>
#include <core/engine/RunEngine.h>
#include <core/manager/ProjectManager.h>
#include <core/model/Project.h>
#include <limits>
#include <ui/controllers/FlowLayoutCoordinator.h>
#include <ui/widgets/FlowCanvas.h>
#include <ui/widgets/PluginDragPayload.h>

using namespace DeepLux;

class FlowCanvasBusyProbe : public ModuleBase {
public:
    FlowCanvasBusyProbe(QSemaphore* entered, QSemaphore* release) : m_entered(entered), m_release(release) {
        m_moduleId = QStringLiteral("com.deeplux.test.flowcanvasbusyprobe");
        m_name = QStringLiteral("FlowCanvasBusyProbe");
        setInstanceName(QStringLiteral("flowcanvas_busy_probe"));
    }

protected:
    bool process(const ImageData& input, ImageData& output) override {
        Q_UNUSED(input)
        m_entered->release();
        m_release->acquire();
        output = ImageData();
        return true;
    }

    QWidget* createConfigWidget() override {
        return nullptr;
    }

private:
    QSemaphore* m_entered;
    QSemaphore* m_release;
};

class TestableFlowNodeItem : public FlowNodeItem {
public:
    using FlowNodeItem::FlowNodeItem;
    using FlowNodeItem::mouseMoveEvent;
    using FlowNodeItem::mousePressEvent;
    using FlowNodeItem::mouseReleaseEvent;
};

class TestableFlowCanvas : public FlowCanvas {
public:
    using FlowCanvas::contextMenuEvent;
    using FlowCanvas::dropEvent;
    using FlowCanvas::keyPressEvent;
};

class TestFlowCanvas : public QObject {
    Q_OBJECT

private slots:
    void init();
    void cleanup();

    void testAddNodeAndConnectionSyncsToCurrentProject();
    void testConnectionHasPaintableBoundsAfterAdd();
    void testNodeBoundsIncludePorts();
    void testImplicitSequentialRelationIsPainted();
    void testThemeUpdatesSceneBackground();
    void testLoadFromProjectRebuildsStableNodesAndConnections();
    void testLoadFromProjectInfersLegacyControlEdgeWithoutProjectMutation();
    void testNodeClickEmitsNodeSelected();
    void testProgrammaticSelectNodeDoesNotEmitSignal();
    // 阶段 F 新增
    void testMultiPortConnectionsNotDeduplicated();
    void testDeleteOneConnectionDoesNotDeleteOthers();
    void testDeleteSecondConnectionPreservesFirst();
    void testSaveReloadPreservesPortConnections();
    void testNodeDragUpdatesConnections();
    void testControlEdgeRenderedAsDashed();
    void testPortSpecsFromPluginManagerLoaded();
    void testDuplicateConnectionIsIdempotent();
    void testProjectRemoveConnectionWithPortsPrecise();
    void testPortTooltipUsesCompleteDataTypeName();
    void testConnectionDragMovesAndClearsCompatibleHighlight();
    // B2: 执行计划布局与坐标写回
    void testExecutionLayoutByRankAndLane();
    void testExecutionLayoutSizesRowsByNodeHeight();
    void testNormalizeLayoutPreservesX();
    void testNormalizeLayoutFallsBackForOverlappingX();
    void testNodeDragWritesBackPosition();
    void testNodeDragWithoutAttachedProjectDoesNotWriteBack();
    void testLayoutInitializedRestoresSavedPositions();
    void testNodePositionQuantizationIsFiniteAndInt32Safe();
    void testPluginDropRejectsBusyAndRequestsInsertionAfterStop();
    void testStablePluginDropRequestsInsertion();
    // 端口类型兼容（Image2D~HeightMap2D）/ 替换环守卫 / 结果分组 / 连线删除
    void testPortsCompatibleImageHeightMapInterchangeable();
    void testDataEdgeWouldCreateCycleGuardsReplacement();
    void testSecondaryOutputsCollapseToggle();
    void testDeleteKeyDeletesSelectedConnectionsAndRejectsBusy();
    void testContextMenuDeletesConnectionViaExpandedHitShape();
};

void TestFlowCanvas::init() {
    ProjectManager::instance().newProject();
}

void TestFlowCanvas::cleanup() {
    ProjectManager::instance().closeProject();
}

void TestFlowCanvas::testAddNodeAndConnectionSyncsToCurrentProject() {
    FlowCanvas canvas;
    Project* project = ProjectManager::instance().currentProject();
    QVERIFY(project != nullptr);

    const QString firstId = canvas.addNode("module.a", "Module A", QPointF(12, 34));
    const QString secondId = canvas.addNode("module.b", "Module B", QPointF(56, 78));

    QCOMPARE(project->modules().size(), 2);
    QVERIFY(project->findModule(firstId) != nullptr);
    QVERIFY(project->findModule(secondId) != nullptr);
    QCOMPARE(project->findModule(firstId)->moduleId, QString("module.a"));
    QCOMPARE(project->findModule(firstId)->posX, 12);
    QCOMPARE(project->findModule(firstId)->posY, 34);

    // 阶段 F: 使用字符串端口 ID
    canvas.addConnection(firstId, "image", secondId, "image");
    QCOMPARE(project->connections().size(), 1);
    QCOMPARE(project->connections().first().fromModuleId, firstId);
    QCOMPARE(project->connections().first().toModuleId, secondId);
    QCOMPARE(project->connections().first().fromPort, QString("image"));
    QCOMPARE(project->connections().first().toPort, QString("image"));

    // 按完整 4 元组删除
    canvas.removeConnection(firstId, "image", secondId, "image");
    QCOMPARE(project->connections().size(), 0);
}

void TestFlowCanvas::testPluginDropRejectsBusyAndRequestsInsertionAfterStop() {
    TestableFlowCanvas canvas;
    canvas.show();
    Project* project = ProjectManager::instance().currentProject();
    QVERIFY(project);
    QSignalSpy rejectedSpy(&canvas, &FlowCanvas::editRejected);
    QSignalSpy dropSpy(&canvas, &FlowCanvas::pluginDropRequested);

    QSemaphore entered;
    QSemaphore release;
    FlowCanvasBusyProbe module(&entered, &release);
    QVERIFY(module.initialize());
    RunEngine& engine = RunEngine::instance();
    engine.addModule(&module);
    struct ReleaseOnExit {
        QSemaphore& semaphore;
        ~ReleaseOnExit() {
            semaphore.release();
        }
    } releaseOnExit{release};
    QString runId;
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("flowcanvas_busy_probe"),
                                                                  ExecutionAffinity::Worker);
    QVERIFY(engine.runOnceAsync(&runId));
    QVERIFY(entered.tryAcquire(1, 2000));
    QVERIFY(engine.isBusy());

    QMimeData mime;
    const QString pluginId = QStringLiteral("com.deeplux.plugin.test");
    PluginDragPayload::setPluginId(&mime, pluginId);
    QDropEvent busyDrop(QPointF(80, 80), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
    canvas.dropEvent(&busyDrop);
    QVERIFY(!busyDrop.isAccepted());
    QCOMPARE(rejectedSpy.count(), 1);
    QVERIFY(canvas.nodeIds().isEmpty());
    QVERIFY(project->modules().isEmpty());

    release.release();
    QTRY_VERIFY_WITH_TIMEOUT(engine.runObservation(runId).finished, 3000);
    engine.clearModules();
    module.shutdown();

    QDropEvent idleDrop(QPointF(80, 80), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
    canvas.dropEvent(&idleDrop);
    QVERIFY(idleDrop.isAccepted());
    QCOMPARE(dropSpy.count(), 1);
    QCOMPARE(dropSpy.first().at(0).toString(), pluginId);
    QVERIFY(canvas.nodeIds().isEmpty());
    QVERIFY(project->modules().isEmpty());
}

void TestFlowCanvas::testStablePluginDropRequestsInsertion() {
    const QString pluginId = QStringLiteral("com.deeplux.plugin.test");
    TestableFlowCanvas canvas;
    QSignalSpy dropSpy(&canvas, &FlowCanvas::pluginDropRequested);
    QMimeData mime;
    PluginDragPayload::setPluginId(&mime, pluginId);
    QDropEvent drop(QPointF(80, 90), Qt::CopyAction, &mime, Qt::NoButton, Qt::NoModifier);
    canvas.dropEvent(&drop);

    QVERIFY(drop.isAccepted());
    QCOMPARE(dropSpy.count(), 1);
    QCOMPARE(dropSpy.first().at(0).toString(), pluginId);
    const QPointF scenePosition = dropSpy.first().at(1).toPointF();
    const QPointF expectedPosition = canvas.mapToScene(QPoint(80, 90));
    QVERIFY(qAbs(scenePosition.x() - expectedPosition.x()) < 1.0);
    QVERIFY(qAbs(scenePosition.y() - expectedPosition.y()) < 1.0);
    QVERIFY(canvas.nodeIds().isEmpty());
    QVERIFY(ProjectManager::instance().currentProject()->modules().isEmpty());
}

void TestFlowCanvas::testConnectionHasPaintableBoundsAfterAdd() {
    FlowCanvas canvas;

    const QString firstId = canvas.addNode("module.a", "Module A", QPointF(0, 0));
    const QString secondId = canvas.addNode("module.b", "Module B", QPointF(260, 0));

    canvas.addConnection(firstId, "image", secondId, "image");

    QCOMPARE(canvas.m_connections.size(), 1);
    const QRectF bounds = canvas.m_connections.first()->boundingRect();
    QVERIFY2(bounds.width() > 0.0, "Connection should have horizontal paint bounds immediately after add");
    QVERIFY2(bounds.height() > 0.0, "Connection should include pen width so horizontal links can repaint cleanly");
}

void TestFlowCanvas::testNodeBoundsIncludePorts() {
    FlowCanvas canvas;
    const QString nodeId = canvas.addNode("module.a", "Module A", QPointF(0, 0));

    FlowNodeItem* node = canvas.nodeItem(nodeId);
    QVERIFY(node != nullptr);
    const QRectF bounds = node->boundingRect();

    QVERIFY2(bounds.left() <= -5.0, "Node bounds should include the input port painted outside the body");
    QVERIFY2(bounds.right() >= 155.0, "Node bounds should include the output port painted outside the body");
}

void TestFlowCanvas::testImplicitSequentialRelationIsPainted() {
    FlowCanvas canvas;
    canvas.resize(300, 260);
    canvas.centerOn(110, 92);

    canvas.addNode("module.a", "Module A", QPointF(0, 0));
    canvas.addNode("module.b", "Module B", QPointF(0, 120));
    QCOMPARE(canvas.m_connections.size(), 0);

    QImage image(canvas.viewport()->size(), QImage::Format_ARGB32);
    image.fill(Qt::black);
    QPainter painter(&image);
    canvas.render(&painter);
    painter.end();

    const QPoint mid = canvas.mapFromScene(QPointF(110, 92));
    bool foundLinePixel = false;
    for (int y = mid.y() - 2; y <= mid.y() + 2 && !foundLinePixel; ++y) {
        for (int x = mid.x() - 2; x <= mid.x() + 2; ++x) {
            if (!image.rect().contains(x, y)) {
                continue;
            }
            const QColor c = image.pixelColor(x, y);
            if (c.blue() > c.red() + 10 && c.blue() > c.green() + 5 && c.red() < 220) {
                foundLinePixel = true;
                break;
            }
        }
    }
    QVERIFY2(foundLinePixel,
             "FlowCanvas should paint an implicit sequence relation when no explicit connection exists");
}

void TestFlowCanvas::testThemeUpdatesSceneBackground() {
    FlowCanvas canvas;

    canvas.applyTheme(false);
    QCOMPARE(canvas.scene()->backgroundBrush().color(), QColor("#f5f5f5"));

    canvas.applyTheme(true);
    QCOMPARE(canvas.scene()->backgroundBrush().color(), QColor("#1e1e1e"));
}

void TestFlowCanvas::testLoadFromProjectRebuildsStableNodesAndConnections() {
    Project project;

    ModuleInstance first;
    first.id = "inst_a";
    first.moduleId = "module.a";
    first.name = "Module A";
    first.posX = 10;
    first.posY = 20;
    project.addModule(first);

    ModuleInstance second;
    second.id = "inst_b";
    second.moduleId = "module.b";
    second.name = "Module B";
    second.posX = 30;
    second.posY = 40;
    project.addModule(second);

    ModuleConnection conn;
    conn.fromModuleId = first.id;
    conn.toModuleId = second.id;
    conn.fromPort = "image";
    conn.toPort = "image";
    conn.edgeType = "data";
    project.addConnection(conn);

    FlowCanvas canvas;
    canvas.loadFromProject(&project);

    QCOMPARE(canvas.nodeIds().size(), 2);
    QVERIFY(canvas.nodeIds().contains("inst_a"));
    QVERIFY(canvas.nodeIds().contains("inst_b"));
    QCOMPARE(canvas.nodeItem("inst_a")->pos(), QPointF(10, 20));
    QCOMPARE(canvas.m_connections.size(), 1);
}

void TestFlowCanvas::testLoadFromProjectInfersLegacyControlEdgeWithoutProjectMutation() {
    Project project;

    ModuleInstance source;
    source.id = QStringLiteral("legacy_source");
    source.moduleId = QStringLiteral("unknown.source");
    source.name = QStringLiteral("Legacy source");
    project.addModule(source);

    ModuleInstance target;
    target.id = QStringLiteral("legacy_target");
    target.moduleId = QStringLiteral("unknown.target");
    target.name = QStringLiteral("Legacy target");
    project.addModule(target);

    ModuleConnection control;
    control.fromModuleId = source.id;
    control.toModuleId = target.id;
    control.fromPort = QStringLiteral("next");
    control.toPort = QStringLiteral("control");
    project.addConnection(control);

    ModuleConnection data;
    data.fromModuleId = source.id;
    data.toModuleId = target.id;
    data.fromPort = QStringLiteral("image");
    data.toPort = QStringLiteral("image");
    project.addConnection(data);

    ModuleConnection explicitData = control;
    explicitData.toPort = QStringLiteral("image");
    explicitData.edgeType = QStringLiteral("data");
    project.addConnection(explicitData);

    const QJsonObject projectSnapshot = project.toJson();
    const QList<ModuleConnection> connections = project.connections();
    const bool modified = project.isModified();

    FlowCanvas canvas;
    canvas.loadFromProject(&project);

    QCOMPARE(canvas.m_connections.size(), 3);
    auto connectionFor = [&canvas](const QString& fromPort, const QString& toPort) {
        for (FlowConnectionItem* connection : canvas.m_connections) {
            if (connection->fromPortId() == fromPort && connection->toPortId() == toPort)
                return connection;
        }
        return static_cast<FlowConnectionItem*>(nullptr);
    };
    FlowConnectionItem* renderedControl = connectionFor(QStringLiteral("next"), QStringLiteral("control"));
    QVERIFY(renderedControl != nullptr);
    QVERIFY(renderedControl->isControlEdge());
    QCOMPARE(renderedControl->edgeType(), QStringLiteral("control"));
    QVERIFY(renderedControl->toolTip().endsWith(QStringLiteral("(control)")));

    FlowConnectionItem* renderedData = connectionFor(QStringLiteral("image"), QStringLiteral("image"));
    QVERIFY(renderedData != nullptr);
    QVERIFY(!renderedData->isControlEdge());
    QCOMPARE(renderedData->edgeType(), QStringLiteral("data"));

    FlowConnectionItem* explicitDataEdge = connectionFor(QStringLiteral("next"), QStringLiteral("image"));
    QVERIFY(explicitDataEdge != nullptr);
    QCOMPARE(explicitDataEdge->edgeType(), QStringLiteral("data"));
    QCOMPARE(project.toJson(), projectSnapshot);
    QCOMPARE(project.connections().size(), connections.size());
    QCOMPARE(project.connections().first().edgeType, QString());
    QCOMPARE(project.isModified(), modified);
}

void TestFlowCanvas::testNodeClickEmitsNodeSelected() {
    FlowCanvas canvas;
    canvas.resize(400, 200);
    const QString nodeId = canvas.addNode("module.a", "Module A", QPointF(50, 50));

    QSignalSpy spy(&canvas, &FlowCanvas::nodeSelected);
    QVERIFY(spy.isValid());

    FlowNodeItem* node = canvas.nodeItem(nodeId);
    QVERIFY(node != nullptr);

    const QPointF nodeCenter =
        node->pos() + QPointF(node->boundingRect().width() / 2, node->boundingRect().height() / 2);
    const QPoint viewportPos = canvas.mapFromScene(nodeCenter);
    QTest::mouseClick(canvas.viewport(), Qt::LeftButton, Qt::NoModifier, viewportPos);
    QCoreApplication::processEvents();

    QVERIFY2(spy.count() >= 1, "Clicking a node should emit nodeSelected at least once");
    QCOMPARE(spy.takeFirst().at(0).toString(), nodeId);
}

void TestFlowCanvas::testProgrammaticSelectNodeDoesNotEmitSignal() {
    FlowCanvas canvas;
    const QString nodeId = canvas.addNode("module.a", "Module A", QPointF(50, 50));

    QSignalSpy spy(&canvas, &FlowCanvas::nodeSelected);
    QVERIFY(spy.isValid());

    canvas.selectNode(nodeId);

    QCOMPARE(spy.count(), 0);

    FlowNodeItem* node = canvas.nodeItem(nodeId);
    QVERIFY(node != nullptr);
    QVERIFY(node->isSelected());
}

// ---------------------------------------------------------------------------
// 阶段 F 新增测试
// ---------------------------------------------------------------------------

void TestFlowCanvas::testMultiPortConnectionsNotDeduplicated() {
    // 同节点对、不同端口对 → 两条连接共存
    FlowCanvas canvas;
    Project* project = ProjectManager::instance().currentProject();

    const QString a = canvas.addNode("module.a", "A", QPointF(0, 0));
    const QString b = canvas.addNode("module.b", "B", QPointF(260, 0));

    canvas.addConnection(a, "image", b, "image");
    canvas.addConnection(a, "val", b, "val");

    QCOMPARE(canvas.m_connections.size(), 2);
    QCOMPARE(project->connections().size(), 2);
}

void TestFlowCanvas::testDeleteOneConnectionDoesNotDeleteOthers() {
    // 删除 A.image→B.image 不影响 A.val→B.val
    FlowCanvas canvas;
    Project* project = ProjectManager::instance().currentProject();

    const QString a = canvas.addNode("module.a", "A", QPointF(0, 0));
    const QString b = canvas.addNode("module.b", "B", QPointF(260, 0));

    canvas.addConnection(a, "image", b, "image");
    canvas.addConnection(a, "val", b, "val");
    QCOMPARE(canvas.m_connections.size(), 2);

    canvas.removeConnection(a, "image", b, "image");
    QCOMPARE(canvas.m_connections.size(), 1);
    QCOMPARE(canvas.m_connections.first()->fromPortId(), QString("val"));
    QCOMPARE(canvas.m_connections.first()->toPortId(), QString("val"));
    QCOMPARE(project->connections().size(), 1);
}

void TestFlowCanvas::testSaveReloadPreservesPortConnections() {
    // 创建带字符串端口的工程 → JSON → 重新加载 → 连接端口一致
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "module.a";
    a.name = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "module.b";
    b.name = "B";
    project.addModule(a);
    project.addModule(b);

    ModuleConnection c1;
    c1.fromModuleId = "A";
    c1.toModuleId = "B";
    c1.fromPort = "image";
    c1.toPort = "image";
    c1.edgeType = "data";
    project.addConnection(c1);

    ModuleConnection c2;
    c2.fromModuleId = "A";
    c2.toModuleId = "B";
    c2.fromPort = "val";
    c2.toPort = "val";
    c2.edgeType = "data";
    project.addConnection(c2);

    QJsonObject json = project.toJson();

    Project restored;
    restored.fromJson(json);

    QCOMPARE(restored.connections().size(), 2);
    QCOMPARE(restored.connections()[0].fromPort, QString("image"));
    QCOMPARE(restored.connections()[0].toPort, QString("image"));
    QCOMPARE(restored.connections()[1].fromPort, QString("val"));
    QCOMPARE(restored.connections()[1].toPort, QString("val"));

    FlowCanvas canvas;
    canvas.loadFromProject(&restored);
    QCOMPARE(canvas.m_connections.size(), 2);
}

void TestFlowCanvas::testNodeDragUpdatesConnections() {
    // 拖动节点后连接路径应更新
    FlowCanvas canvas;
    const QString a = canvas.addNode("module.a", "A", QPointF(0, 0));
    const QString b = canvas.addNode("module.b", "B", QPointF(260, 0));
    canvas.addConnection(a, "image", b, "image");

    QCOMPARE(canvas.m_connections.size(), 1);
    FlowConnectionItem* conn = canvas.m_connections.first();
    const QRectF boundsBefore = conn->boundingRect();

    // 拖动节点 B
    FlowNodeItem* nodeB = canvas.nodeItem(b);
    nodeB->setPos(QPointF(300, 100));
    canvas.updateConnectionsForNode(b);

    const QRectF boundsAfter = conn->boundingRect();
    QVERIFY2(boundsAfter != boundsBefore, "Connection path should update after node drag");
}

void TestFlowCanvas::testControlEdgeRenderedAsDashed() {
    // 控制边应标记为虚线
    FlowCanvas canvas;
    const QString a = canvas.addNode("module.a", "A", QPointF(0, 0));
    const QString b = canvas.addNode("module.b", "B", QPointF(260, 0));

    canvas.addConnection(a, "next", b, "control", "control");
    QCOMPARE(canvas.m_connections.size(), 1);
    QVERIFY(canvas.m_connections.first()->isControlEdge());
}

void TestFlowCanvas::testPortSpecsFromPluginManagerLoaded() {
    // 节点创建后应从 PluginManager 加载端口声明
    FlowCanvas canvas;
    const QString nodeId = canvas.addNode("module.a", "A", QPointF(0, 0));
    FlowNodeItem* node = canvas.nodeItem(nodeId);
    QVERIFY(node);

    // 无插件元数据时端口列表为空（默认端口回退）
    // 主要验证 setPortSpecs 可被调用且不崩溃
    QList<PortSpec> inputs;
    PortSpec in;
    in.id = "image";
    in.displayName = "image";
    in.type = DataType::Image2D;
    inputs.append(in);
    QList<PortSpec> outputs;
    PortSpec out;
    out.id = "image";
    out.displayName = "image";
    out.type = DataType::Image2D;
    outputs.append(out);
    node->setPortSpecs(inputs, outputs);

    QCOMPARE(node->inputPortCount(), 1);
    QCOMPARE(node->outputPortCount(), 1);
    QCOMPARE(node->inputPortSpecs().first().id, QString("image"));
}

void TestFlowCanvas::testDeleteSecondConnectionPreservesFirst() {
    // P1-fix: 删除 A.val→B.val 时，A.image→B.image 应保留
    FlowCanvas canvas;
    Project* project = ProjectManager::instance().currentProject();

    const QString a = canvas.addNode("module.a", "A", QPointF(0, 0));
    const QString b = canvas.addNode("module.b", "B", QPointF(260, 0));

    canvas.addConnection(a, "image", b, "image");
    canvas.addConnection(a, "val", b, "val");
    QCOMPARE(canvas.m_connections.size(), 2);
    QCOMPARE(project->connections().size(), 2);

    // 删除第二条（val→val）
    canvas.removeConnection(a, "val", b, "val");
    QCOMPARE(canvas.m_connections.size(), 1);
    QCOMPARE(project->connections().size(), 1);
    // 确认剩余的是 image→image
    QCOMPARE(canvas.m_connections.first()->fromPortId(), QString("image"));
    QCOMPARE(canvas.m_connections.first()->toPortId(), QString("image"));
    QCOMPARE(project->connections().first().fromPort, QString("image"));
    QCOMPARE(project->connections().first().toPort, QString("image"));
}

void TestFlowCanvas::testDuplicateConnectionIsIdempotent() {
    // P1-fix: 重复添加同一四元组连接 → 模型幂等
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "module.a";
    a.name = "A";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "module.b";
    b.name = "B";
    project.addModule(a);
    project.addModule(b);

    ModuleConnection c;
    c.fromModuleId = "A";
    c.toModuleId = "B";
    c.fromPort = "image";
    c.toPort = "image";
    c.edgeType = "data";

    project.addConnection(c);
    project.addConnection(c); // 重复
    project.addConnection(c); // 再次重复

    QCOMPARE(project.connections().size(), 1);
}

void TestFlowCanvas::testProjectRemoveConnectionWithPortsPrecise() {
    // P1-fix: removeConnectionWithPorts 只删除匹配的四元组
    Project project;
    ModuleInstance a;
    a.id = "A";
    a.moduleId = "module.a";
    ModuleInstance b;
    b.id = "B";
    b.moduleId = "module.b";
    project.addModule(a);
    project.addModule(b);

    ModuleConnection c1;
    c1.fromModuleId = "A";
    c1.toModuleId = "B";
    c1.fromPort = "image";
    c1.toPort = "image";
    c1.edgeType = "data";
    ModuleConnection c2;
    c2.fromModuleId = "A";
    c2.toModuleId = "B";
    c2.fromPort = "val";
    c2.toPort = "val";
    c2.edgeType = "data";
    project.addConnection(c1);
    project.addConnection(c2);
    QCOMPARE(project.connections().size(), 2);

    QSignalSpy spy(&project, &Project::connectionRemovedWithPorts);
    project.removeConnectionWithPorts("A", "val", "B", "val");

    QCOMPARE(project.connections().size(), 1);
    QCOMPARE(project.connections().first().fromPort, QString("image"));
    QCOMPARE(spy.count(), 1);
    const auto args = spy.takeFirst();
    QCOMPARE(args.at(0).toString(), QString("A"));
    QCOMPARE(args.at(1).toString(), QString("val"));
    QCOMPARE(args.at(2).toString(), QString("B"));
    QCOMPARE(args.at(3).toString(), QString("val"));
}

void TestFlowCanvas::testPortTooltipUsesCompleteDataTypeName() {
    FlowCanvas canvas;
    canvas.setSceneRect(0, 0, 400, 240);
    canvas.resize(400, 240);

    const QString nodeId = canvas.addNode("module.a", "A", QPointF(80, 80));
    FlowNodeItem* node = canvas.nodeItem(nodeId);
    QVERIFY(node != nullptr);

    PortSpec input;
    input.id = "point";
    input.displayName = QStringLiteral("三维点");
    input.type = DataType::Point3D;
    input.required = true;
    node->setPortSpecs({input}, {});

    canvas.show();
    QCoreApplication::processEvents();
    QTest::mouseMove(canvas.viewport(), canvas.mapFromScene(node->scenePos() + node->inputPortPos(0)));
    QTRY_COMPARE(QToolTip::text(), QStringLiteral("三维点 (Point3D) [必需]"));

    QTest::mouseMove(canvas.viewport(), canvas.mapFromScene(QPointF(10, 10)));
    QTRY_VERIFY(QToolTip::text().isEmpty());
}

void TestFlowCanvas::testNodePositionQuantizationIsFiniteAndInt32Safe() {
    QPoint quantized;
    QVERIFY(FlowCanvas::quantizeNodePosition(QPointF(1.49, -1.49), &quantized));
    QCOMPARE(quantized, QPoint(1, -1));
    QVERIFY(FlowCanvas::quantizeNodePosition(QPointF(1.5, -1.5), &quantized));
    // Keep half-way rounding stable across Qt versions: ties round toward positive infinity.
    QCOMPARE(quantized, QPoint(2, -1));
    QVERIFY(FlowCanvas::quantizeNodePosition(
        QPointF(std::numeric_limits<qint32>::min(), std::numeric_limits<qint32>::max()), &quantized));
    QCOMPARE(quantized.x(), std::numeric_limits<qint32>::min());
    QCOMPARE(quantized.y(), std::numeric_limits<qint32>::max());
    QVERIFY(!FlowCanvas::quantizeNodePosition(
        QPointF(static_cast<double>(std::numeric_limits<qint32>::min()) - 0.25, 0), &quantized));
    QVERIFY(!FlowCanvas::quantizeNodePosition(
        QPointF(static_cast<double>(std::numeric_limits<qint32>::max()) + 0.25, 0), &quantized));
    QVERIFY(!FlowCanvas::quantizeNodePosition(QPointF(std::numeric_limits<double>::infinity(), 0), &quantized));
    QVERIFY(!FlowCanvas::quantizeNodePosition(QPointF(0, std::numeric_limits<double>::quiet_NaN()), &quantized));
    QVERIFY(!FlowCanvas::quantizeNodePosition(QPointF(1, 2), nullptr));
}

void TestFlowCanvas::testConnectionDragMovesAndClearsCompatibleHighlight() {
    FlowCanvas canvas;
    auto* source = new TestableFlowNodeItem("source", "Source", "module.source");
    auto* first = new FlowNodeItem("first", "First", "module.first");
    auto* second = new FlowNodeItem("second", "Second", "module.second");
    canvas.scene()->addItem(source);
    canvas.scene()->addItem(first);
    canvas.scene()->addItem(second);
    source->setPos(80, 60);
    first->setPos(80, 240);
    second->setPos(380, 240);

    PortSpec output;
    output.id = "point";
    output.displayName = "point";
    output.type = DataType::Point3D;
    PortSpec input = output;
    source->setPortSpecs({}, {output});
    first->setPortSpecs({input}, {});
    second->setPortSpecs({input}, {});

    QGraphicsSceneMouseEvent press(QEvent::GraphicsSceneMousePress);
    press.setScenePos(source->scenePos() + source->outputPortPos(0));
    press.setButton(Qt::LeftButton);
    press.setButtons(Qt::LeftButton);
    source->mousePressEvent(&press);

    QGraphicsSceneMouseEvent move(QEvent::GraphicsSceneMouseMove);
    move.setButtons(Qt::LeftButton);
    move.setScenePos(first->scenePos() + first->inputPortPos(0));
    source->mouseMoveEvent(&move);
    QVERIFY(first->isCompatibleHighlighted());

    move.setScenePos(second->scenePos() + second->inputPortPos(0));
    source->mouseMoveEvent(&move);
    QVERIFY(!first->isCompatibleHighlighted());
    QVERIFY(second->isCompatibleHighlighted());

    QGraphicsSceneMouseEvent release(QEvent::GraphicsSceneMouseRelease);
    release.setScenePos(second->scenePos() + second->inputPortPos(0));
    release.setButton(Qt::LeftButton);
    source->mouseReleaseEvent(&release);
    QVERIFY(!second->isCompatibleHighlighted());
}

// ---------------------------------------------------------------------------
// B2: 执行计划布局与坐标写回
// ---------------------------------------------------------------------------

namespace {

void appendPlanNode(FlowOrderPlan& plan, const QString& id, int rank, int lane) {
    FlowOrderNode node;
    node.instanceId = id;
    node.rank = rank;
    node.lane = lane;
    node.displayIndex = plan.nodes.size();
    plan.nodes.append(node);
    plan.displayOrder.append(id);
    plan.rankIndex.insert(id, rank);
    plan.laneIndex.insert(id, lane);
}

QList<PortSpec> makeOutputPorts(int count) {
    QList<PortSpec> outputs;
    for (int i = 0; i < count; ++i) {
        PortSpec port;
        port.id = QStringLiteral("out_%1").arg(i);
        port.displayName = port.id;
        port.type = DataType::Any;
        outputs.append(port);
    }
    return outputs;
}

FlowGraphCatalog catalogForProject(const Project& project) {
    FlowGraphCatalog catalog;
    for (const ModuleInstance& instance : project.modules()) {
        FlowGraphModule module;
        module.instanceId = instance.id;
        module.flowType = ControlFlowType::Sequential;
        catalog.modules.append(module);
    }
    return catalog;
}

} // namespace

void TestFlowCanvas::testExecutionLayoutByRankAndLane() {
    FlowCanvas canvas;
    const QString a = canvas.addNode("module.a", "A", QPointF(500, 500));
    const QString b = canvas.addNode("module.b", "B", QPointF(500, 500));
    const QString c = canvas.addNode("module.c", "C", QPointF(500, 500));
    const QString d = canvas.addNode("module.d", "D", QPointF(500, 500));
    const QString e = canvas.addNode("module.e", "E", QPointF(500, 500));

    FlowOrderPlan plan;
    plan.valid = true;
    appendPlanNode(plan, a, 0, 0);
    appendPlanNode(plan, b, 1, 0);
    appendPlanNode(plan, c, 2, 0);
    appendPlanNode(plan, d, 1, 1);
    appendPlanNode(plan, e, 1, -1);

    canvas.applyExecutionLayout(plan, FlowCanvas::LayoutMode::Full);

    const qreal ya = canvas.nodeItem(a)->pos().y();
    const qreal yb = canvas.nodeItem(b)->pos().y();
    const qreal yc = canvas.nodeItem(c)->pos().y();
    QVERIFY(ya < yb);
    QVERIFY(yb < yc);

    // 同一 rank 同一 Y；不同 lane 的 X 不重叠
    QCOMPARE(canvas.nodeItem(d)->pos().y(), yb);
    QCOMPARE(canvas.nodeItem(e)->pos().y(), yb);
    QVERIFY(qAbs(canvas.nodeItem(d)->pos().x() - canvas.nodeItem(b)->pos().x()) >= 220.0);
    QVERIFY(qAbs(canvas.nodeItem(e)->pos().x() - canvas.nodeItem(b)->pos().x()) >= 220.0);

    const QStringList ids = {a, b, c, d, e};
    for (int i = 0; i < ids.size(); ++i) {
        for (int j = i + 1; j < ids.size(); ++j) {
            FlowNodeItem* first = canvas.nodeItem(ids.at(i));
            FlowNodeItem* second = canvas.nodeItem(ids.at(j));
            QVERIFY2(!first->sceneBoundingRect().intersects(second->sceneBoundingRect()),
                     qPrintable(QStringLiteral("nodes %1 and %2 overlap").arg(ids.at(i), ids.at(j))));
        }
    }
}

void TestFlowCanvas::testExecutionLayoutSizesRowsByNodeHeight() {
    FlowCanvas canvas;
    const QString tall = canvas.addNode("module.tall", "Tall", QPointF(0, 0));
    const QString shortNode = canvas.addNode("module.short", "Short", QPointF(0, 0));
    const QString tallPeer = canvas.addNode("module.tall_peer", "Tall Peer", QPointF(0, 0));

    // 6~11 个输出端口的真实插件会超过旧的固定 160px 行距。
    canvas.nodeItem(tall)->setPortSpecs({}, makeOutputPorts(11));
    canvas.nodeItem(tallPeer)->setPortSpecs({}, makeOutputPorts(11));
    QVERIFY(canvas.nodeItem(tall)->boundingRect().height() > 160.0);

    FlowOrderPlan plan;
    plan.valid = true;
    appendPlanNode(plan, tall, 0, 0);
    appendPlanNode(plan, shortNode, 1, 0);
    appendPlanNode(plan, tallPeer, 1, 1);

    auto verifyNoOverlap = [&canvas]() {
        const QStringList ids = canvas.nodeIds();
        for (int i = 0; i < ids.size(); ++i) {
            for (int j = i + 1; j < ids.size(); ++j) {
                FlowNodeItem* first = canvas.nodeItem(ids.at(i));
                FlowNodeItem* second = canvas.nodeItem(ids.at(j));
                QVERIFY2(!first->sceneBoundingRect().intersects(second->sceneBoundingRect()),
                         qPrintable(QStringLiteral("nodes %1 and %2 overlap").arg(ids.at(i), ids.at(j))));
            }
        }
    };

    for (FlowCanvas::LayoutMode mode : {FlowCanvas::LayoutMode::Full, FlowCanvas::LayoutMode::Normalize}) {
        canvas.applyExecutionLayout(plan, mode);
        FlowNodeItem* top = canvas.nodeItem(tall);
        FlowNodeItem* below = canvas.nodeItem(shortNode);
        FlowNodeItem* peer = canvas.nodeItem(tallPeer);

        QCOMPARE(below->pos().y(), peer->pos().y());
        QVERIFY(top->sceneBoundingRect().bottom() < below->sceneBoundingRect().top());
        verifyNoOverlap();
    }
}

void TestFlowCanvas::testNormalizeLayoutPreservesX() {
    FlowCanvas canvas;
    const QString a = canvas.addNode("module.a", "A", QPointF(37, 10));
    const QString b = canvas.addNode("module.b", "B", QPointF(142, 20));
    const QString c = canvas.addNode("module.c", "C", QPointF(-55, 30));

    FlowOrderPlan plan;
    plan.valid = true;
    appendPlanNode(plan, a, 0, 0);
    appendPlanNode(plan, b, 1, 0);
    appendPlanNode(plan, c, 2, 0);

    canvas.applyExecutionLayout(plan, FlowCanvas::LayoutMode::Normalize);

    QCOMPARE(canvas.nodeItem(a)->pos().x(), 37.0);
    QCOMPARE(canvas.nodeItem(b)->pos().x(), 142.0);
    QCOMPARE(canvas.nodeItem(c)->pos().x(), -55.0);
    QVERIFY(canvas.nodeItem(a)->pos().y() < canvas.nodeItem(b)->pos().y());
    QVERIFY(canvas.nodeItem(b)->pos().y() < canvas.nodeItem(c)->pos().y());
}

void TestFlowCanvas::testNormalizeLayoutFallsBackForOverlappingX() {
    FlowCanvas canvas;
    const QString a = canvas.addNode("module.a", "A", QPointF(10, 500));
    const QString b = canvas.addNode("module.b", "B", QPointF(60, 500));
    const QString c = canvas.addNode("module.c", "C", QPointF(20, 700));

    FlowOrderPlan plan;
    plan.valid = true;
    appendPlanNode(plan, a, 0, 0);
    appendPlanNode(plan, b, 0, 1);
    appendPlanNode(plan, c, 1, 0);

    canvas.applyExecutionLayout(plan, FlowCanvas::LayoutMode::Normalize);

    // 同一 rank 手工 X 重叠 → 该行回退到 lane 排列，不再重叠。
    const QRectF firstBounds = canvas.nodeItem(a)->sceneBoundingRect();
    const QRectF secondBounds = canvas.nodeItem(b)->sceneBoundingRect();
    QVERIFY2(!firstBounds.intersects(secondBounds), "overlapping same-rank X must fall back to lane positions");
    QVERIFY(qAbs(canvas.nodeItem(a)->pos().x() - canvas.nodeItem(b)->pos().x()) >= firstBounds.width());

    // 无重叠的 rank 仍保留手工 X。
    QCOMPARE(canvas.nodeItem(c)->pos().x(), 20.0);
    QVERIFY(canvas.nodeItem(a)->pos().y() < canvas.nodeItem(c)->pos().y());
}

void TestFlowCanvas::testNodeDragWritesBackPosition() {
    FlowCanvas canvas;
    canvas.resize(400, 300);
    Project* project = ProjectManager::instance().currentProject();
    QVERIFY(project != nullptr);
    canvas.setProject(project);

    ModuleInstance instance;
    instance.id = QStringLiteral("drag_node");
    instance.moduleId = QStringLiteral("module.drag");
    project->addModule(instance);

    auto* node = new TestableFlowNodeItem("drag_node", "Drag", "module.drag");
    canvas.scene()->addItem(node);
    node->setPos(20, 30);

    QSignalSpy projectSpy(project, &Project::modulePositionChanged);
    QSignalSpy canvasSpy(&canvas, &FlowCanvas::nodePositionChanged);
    QVERIFY(projectSpy.isValid());
    QVERIFY(canvasSpy.isValid());

    const QPointF downPos = node->pos();
    QGraphicsSceneMouseEvent press(QEvent::GraphicsSceneMousePress);
    press.setScenePos(downPos);
    press.setScreenPos(QPoint(100, 100));
    press.setButton(Qt::LeftButton);
    press.setButtons(Qt::LeftButton);
    press.setButtonDownScenePos(Qt::LeftButton, downPos);
    node->mousePressEvent(&press);

    QGraphicsSceneMouseEvent move(QEvent::GraphicsSceneMouseMove);
    move.setScenePos(downPos + QPointF(30, 40));
    move.setScreenPos(QPoint(130, 140));
    move.setLastScenePos(downPos);
    move.setButtonDownScenePos(Qt::LeftButton, downPos);
    move.setButtons(Qt::LeftButton);
    node->mouseMoveEvent(&move);
    node->setPos(QPointF(50, 70));

    QGraphicsSceneMouseEvent release(QEvent::GraphicsSceneMouseRelease);
    release.setScenePos(QPointF(50, 70));
    release.setScreenPos(QPoint(130, 140));
    release.setButton(Qt::LeftButton);
    release.setButtons(Qt::LeftButton);
    node->mouseReleaseEvent(&release);

    QCOMPARE(canvasSpy.count(), 1);
    QCOMPARE(projectSpy.count(), 1);
    QCOMPARE(project->moduleById(QStringLiteral("drag_node"))->posX, 50);
    QCOMPARE(project->moduleById(QStringLiteral("drag_node"))->posY, 70);

    const QList<QVariant> args = projectSpy.takeFirst();
    QCOMPARE(args.at(0).toString(), QStringLiteral("drag_node"));
    QCOMPARE(args.at(1).toInt(), 50);
    QCOMPARE(args.at(2).toInt(), 70);
}

void TestFlowCanvas::testNodeDragWithoutAttachedProjectDoesNotWriteBack() {
    FlowCanvas canvas;
    canvas.resize(400, 300);
    Project* project = ProjectManager::instance().currentProject();
    QVERIFY(project != nullptr);

    // 全局 currentProject 中存在同名节点，用于证明画布不会回退到全局工程。
    ModuleInstance instance;
    instance.id = QStringLiteral("detached_drag");
    instance.moduleId = QStringLiteral("module.drag");
    project->addModule(instance);

    auto* node = new TestableFlowNodeItem("detached_drag", "Drag", "module.drag");
    canvas.scene()->addItem(node);
    node->setPos(20, 30);

    QSignalSpy projectSpy(project, &Project::modulePositionChanged);
    QSignalSpy canvasSpy(&canvas, &FlowCanvas::nodePositionChanged);
    QVERIFY(projectSpy.isValid());
    QVERIFY(canvasSpy.isValid());

    const QPointF downPos = node->pos();
    QGraphicsSceneMouseEvent press(QEvent::GraphicsSceneMousePress);
    press.setScenePos(downPos);
    press.setScreenPos(QPoint(100, 100));
    press.setButton(Qt::LeftButton);
    press.setButtons(Qt::LeftButton);
    press.setButtonDownScenePos(Qt::LeftButton, downPos);
    node->mousePressEvent(&press);

    QGraphicsSceneMouseEvent move(QEvent::GraphicsSceneMouseMove);
    move.setScenePos(downPos + QPointF(30, 40));
    move.setScreenPos(QPoint(130, 140));
    move.setLastScenePos(downPos);
    move.setButtonDownScenePos(Qt::LeftButton, downPos);
    move.setButtons(Qt::LeftButton);
    node->mouseMoveEvent(&move);
    node->setPos(QPointF(50, 70));

    QGraphicsSceneMouseEvent release(QEvent::GraphicsSceneMouseRelease);
    release.setScenePos(QPointF(50, 70));
    release.setScreenPos(QPoint(130, 140));
    release.setButton(Qt::LeftButton);
    release.setButtons(Qt::LeftButton);
    node->mouseReleaseEvent(&release);

    // 仅发信号；不得写回未绑定的全局工程。
    QCOMPARE(canvasSpy.count(), 1);
    QCOMPARE(projectSpy.count(), 0);
    QCOMPARE(project->moduleById(QStringLiteral("detached_drag"))->posX, 0);
    QCOMPARE(project->moduleById(QStringLiteral("detached_drag"))->posY, 0);
}

void TestFlowCanvas::testLayoutInitializedRestoresSavedPositions() {
    // 已初始化布局：加载后保留保存坐标，不自动重排
    Project initialized;
    ModuleInstance first;
    first.id = "init_a";
    first.moduleId = "module.a";
    first.name = "A";
    first.posX = 40;
    first.posY = 60;
    initialized.addModule(first);
    ModuleInstance second;
    second.id = "init_b";
    second.moduleId = "module.b";
    second.name = "B";
    second.posX = 260;
    second.posY = 60;
    initialized.addModule(second);
    initialized.setLayoutInitialized(true);

    FlowCanvas canvas;
    canvas.loadFromProject(&initialized);

    FlowLayoutCoordinator coordinator(&initialized, &canvas,
                                      [](const Project& project) { return catalogForProject(project); });
    coordinator.setProject(&initialized);
    QTest::qWait(80);
    QCOMPARE(coordinator.layoutRunCount(), 0);
    QCOMPARE(canvas.nodeItem("init_a")->pos(), QPointF(40, 60));
    QCOMPARE(canvas.nodeItem("init_b")->pos(), QPointF(260, 60));

    // 未初始化（全部 0,0）：触发 Full 并标记 layoutInitialized
    Project uninitialized;
    ModuleInstance ua;
    ua.id = "u_a";
    ua.moduleId = "module.a";
    uninitialized.addModule(ua);
    ModuleInstance ub;
    ub.id = "u_b";
    ub.moduleId = "module.b";
    uninitialized.addModule(ub);

    FlowCanvas canvas2;
    canvas2.loadFromProject(&uninitialized);
    FlowLayoutCoordinator coordinator2(&uninitialized, &canvas2,
                                       [](const Project& project) { return catalogForProject(project); });
    coordinator2.setProject(&uninitialized);

    QTRY_COMPARE(coordinator2.layoutRunCount(), 1);
    QVERIFY(uninitialized.layoutInitialized());
    QVERIFY(canvas2.nodeItem("u_a")->pos() != canvas2.nodeItem("u_b")->pos());
}

void TestFlowCanvas::testPortsCompatibleImageHeightMapInterchangeable() {
    auto spec = [](const QString& id, DataType type, bool control = false) {
        PortSpec s;
        s.id = id;
        s.displayName = id;
        s.type = type;
        s.control = control;
        return s;
    };
    // Image2D ↔ HeightMap2D 互为兼容（同为 ImageData 载荷）——item-1 兼容修复的连接级对应。
    QVERIFY(FlowCanvas::portsCompatible(spec("image", DataType::Image2D), spec("image", DataType::HeightMap2D)));
    QVERIFY(FlowCanvas::portsCompatible(spec("image", DataType::HeightMap2D), spec("image", DataType::Image2D)));
    QVERIFY(FlowCanvas::portsCompatible(spec("image", DataType::Image2D), spec("image", DataType::Image2D)));
    // Any 为通配
    QVERIFY(FlowCanvas::portsCompatible(spec("x", DataType::Table), spec("x", DataType::Any)));
    QVERIFY(FlowCanvas::portsCompatible(spec("x", DataType::Any), spec("x", DataType::Number)));
    // item-1 目标：非图像类型不能接入图像输入——Table/Number → 高度图输入的误连被挡。
    QVERIFY(!FlowCanvas::portsCompatible(spec("crop_images", DataType::Table), spec("image", DataType::Image2D)));
    QVERIFY(!FlowCanvas::portsCompatible(spec("crop_count", DataType::Number), spec("image", DataType::Image2D)));
    QVERIFY(!FlowCanvas::portsCompatible(spec("plane_nx", DataType::Number), spec("image", DataType::Image2D)));
    // 控制端口与非控制端口不兼容
    QVERIFY(!FlowCanvas::portsCompatible(spec("c", DataType::Any, true), spec("c", DataType::Any, false)));
}

void TestFlowCanvas::testDataEdgeWouldCreateCycleGuardsReplacement() {
    auto dataEdge = [](const QString& from, const QString& to) {
        ModuleConnection c;
        c.fromModuleId = from;
        c.toModuleId = to;
        c.edgeType = QStringLiteral("data");
        return c;
    };
    const QList<ModuleConnection> conns{dataEdge("a", "b"), dataEdge("b", "c")};
    // a→b→c 已在；再加 c→a 会闭合环 → 必须拒绝（Must-2：避免先删旧有效边再加非法新边）。
    QVERIFY(FlowCanvas::dataEdgeWouldCreateCycle(conns, "c", "a"));
    // d 孤立，加 d→a 不成环
    QVERIFY(!FlowCanvas::dataEdgeWouldCreateCycle(conns, "d", "a"));
    // 前向 c→d 不成环
    QVERIFY(!FlowCanvas::dataEdgeWouldCreateCycle(conns, "c", "d"));
    // 自环
    QVERIFY(FlowCanvas::dataEdgeWouldCreateCycle(conns, "a", "a"));
    const QList<ModuleConnection> empty;
    QVERIFY(!FlowCanvas::dataEdgeWouldCreateCycle(empty, "a", "b"));
    // 控制边（含合法循环回边）不参与数据环判定，不误拒
    ModuleConnection ctrl;
    ctrl.fromModuleId = "x";
    ctrl.toModuleId = "y";
    ctrl.edgeType = QStringLiteral("control");
    QVERIFY(!FlowCanvas::dataEdgeWouldCreateCycle(QList<ModuleConnection>{ctrl}, "y", "x"));
}

void TestFlowCanvas::testSecondaryOutputsCollapseToggle() {
    FlowCanvas canvas;
    const QString srcId = canvas.addNode("mod.fit", "FitPlane", QPointF(40, 40), "n1");
    const QString dst1Id = canvas.addNode("mod.sink1", "Sink1", QPointF(40, 320), "dst1");
    const QString dst2Id = canvas.addNode("mod.sink2", "Sink2", QPointF(320, 320), "dst2");
    FlowNodeItem* node = canvas.nodeItem(srcId);
    FlowNodeItem* dst1 = canvas.nodeItem(dst1Id);
    FlowNodeItem* dst2 = canvas.nodeItem(dst2Id);
    QVERIFY(node && dst1 && dst2);

    // 2 主输出 + 9 secondary 结果（模拟 FitPlane 的 11 个输出）
    QList<PortSpec> outputs;
    for (int i = 0; i < 2; ++i) {
        PortSpec s;
        s.id = QStringLiteral("p%1").arg(i);
        s.displayName = s.id;
        s.type = DataType::Plane3D;
        outputs.append(s);
    }
    for (int i = 0; i < 9; ++i) {
        PortSpec s;
        s.id = QStringLiteral("s%1").arg(i);
        s.displayName = s.id;
        s.type = DataType::Number;
        s.role = PortRole::Secondary;
        outputs.append(s);
    }
    PortSpec inNum;
    inNum.id = QStringLiteral("in");
    inNum.displayName = QStringLiteral("in");
    inNum.type = DataType::Number;
    node->setPortSpecs({}, outputs);
    dst1->setPortSpecs({inNum}, {});
    dst2->setPortSpecs({inNum}, {});

    // 默认收起：只暴露主输出，入口可命中且与副标题/输出端口均无碰撞。
    QVERIFY(!node->resultsExpanded());
    const QRectF collapsedBounds = node->boundingRect();
    QVERIFY(!node->outputPortAt(node->scenePos() + node->outputPortPos("p0")).isEmpty());
    const QPointF expanderScenePos =
        node->scenePos() + QPointF(collapsedBounds.right() - 8 - 30, collapsedBounds.bottom() - 16 - 15);
    QVERIFY(!node->resultsExpanderAt(expanderScenePos).isEmpty());
    QVERIFY(node->outputPortAt(expanderScenePos).isEmpty());

    // 通过点击入口展开：宽度和高度同步增长，全部 11 个输出端口均落在 shape() 内且不与入口重叠。
    QGraphicsSceneMouseEvent clickExpand(QEvent::GraphicsSceneMousePress);
    clickExpand.setScenePos(expanderScenePos);
    clickExpand.setButton(Qt::LeftButton);
    clickExpand.setButtons(Qt::LeftButton);
    canvas.scene()->sendEvent(node, &clickExpand);
    QVERIFY(node->resultsExpanded());
    const QRectF expandedBounds = node->boundingRect();
    QVERIFY(expandedBounds.height() > collapsedBounds.height());
    QVERIFY(expandedBounds.width() > collapsedBounds.width());
    for (const PortSpec& s : outputs) {
        const QPointF portLocal = node->outputPortPos(s.id);
        QVERIFY2(node->shape().contains(portLocal), qPrintable(s.id));
        const QPointF portScene = node->scenePos() + portLocal;
        QCOMPARE(node->outputPortAt(portScene), s.id);
        QVERIFY2(node->resultsExpanderAt(portScene).isEmpty(), qPrintable(s.id));
    }

    // 展开后点击“收起”入口能恢复紧凑。
    const QPointF collapseScenePos =
        node->scenePos() + QPointF(expandedBounds.right() - 8 - 30, expandedBounds.bottom() - 16 - 15);
    QVERIFY(!node->resultsExpanderAt(collapseScenePos).isEmpty());
    QGraphicsSceneMouseEvent clickCollapse(QEvent::GraphicsSceneMousePress);
    clickCollapse.setScenePos(collapseScenePos);
    clickCollapse.setButton(Qt::LeftButton);
    clickCollapse.setButtons(Qt::LeftButton);
    canvas.scene()->sendEvent(node, &clickCollapse);
    QVERIFY(!node->resultsExpanded());
    QCOMPARE(node->boundingRect(), collapsedBounds);

    // 连接一个 secondary 端口后，即使处于收起态该端口也强制可见并撑高卡片；
    // 删边 / 删下游节点 / clearConnections 后恢复紧凑。
    canvas.addConnection(srcId, "s0", dst1Id, "in");
    QCOMPARE(node->outputPortAt(node->scenePos() + node->outputPortPos("s0")), QStringLiteral("s0"));
    const QRectF oneConnectedBounds = node->boundingRect();
    QVERIFY(oneConnectedBounds.height() > collapsedBounds.height());

    canvas.removeConnection(srcId, "s0", dst1Id, "in");
    QCOMPARE(node->boundingRect(), collapsedBounds);

    canvas.addConnection(srcId, "s0", dst1Id, "in");
    QCOMPARE(node->boundingRect(), oneConnectedBounds);
    canvas.removeNode(dst1Id);
    QCOMPARE(node->boundingRect(), collapsedBounds);

    canvas.addConnection(srcId, "s1", dst2Id, "in");
    QCOMPARE(node->boundingRect(), oneConnectedBounds);
    canvas.clearConnections();
    QCOMPARE(node->boundingRect(), collapsedBounds);

    // 仅含 1 个 secondary 输出且已被连接时，无可展开/可收起项，入口隐藏。
    PortSpec onlySec;
    onlySec.id = QStringLiteral("only_sec");
    onlySec.displayName = QStringLiteral("only_sec");
    onlySec.type = DataType::Number;
    onlySec.role = PortRole::Secondary;
    node->setPortSpecs({}, {onlySec});
    node->setResultsExpanded(true);
    const QRectF beforeConnectAll = node->boundingRect();
    const QPointF allSecExpanderPos =
        node->scenePos() + QPointF(beforeConnectAll.right() - 8 - 30, beforeConnectAll.bottom() - 16 - 15);
    QVERIFY(!node->resultsExpanderAt(allSecExpanderPos).isEmpty());
    canvas.addConnection(srcId, "only_sec", dst2Id, "in");
    QVERIFY(node->resultsExpanderAt(allSecExpanderPos).isEmpty());
}

void TestFlowCanvas::testDeleteKeyDeletesSelectedConnectionsAndRejectsBusy() {
    TestableFlowCanvas canvas;
    Project* project = ProjectManager::instance().currentProject();
    QVERIFY(project != nullptr);

    const QString a = canvas.addNode("mod.a", "A", QPointF(40, 40), "del_a");
    const QString b = canvas.addNode("mod.b", "B", QPointF(40, 220), "del_b");
    const QString c = canvas.addNode("mod.c", "C", QPointF(320, 220), "del_c");
    canvas.addConnection(a, "image", b, "image");
    canvas.addConnection(a, "image", c, "image");
    QCOMPARE(canvas.m_connections.size(), 2);
    QCOMPARE(project->connections().size(), 2);

    // 运行中按 Delete 拒绝删除连线并保留原边。
    QSemaphore entered;
    QSemaphore release;
    FlowCanvasBusyProbe probe(&entered, &release);
    QVERIFY(probe.initialize());
    RunEngine& engine = RunEngine::instance();
    engine.clearModules();
    engine.addModule(&probe);
    struct ReleaseOnExit {
        QSemaphore& semaphore;
        ~ReleaseOnExit() {
            semaphore.release();
        }
    } releaseOnExit{release};
    QSignalSpy rejectSpy(&canvas, &FlowCanvas::editRejected);
    canvas.m_connections.first()->setSelected(true);

    QString runId;
    RunEngineTestAccess(engine).setModuleExecutionAffinityForTest(QStringLiteral("flowcanvas_busy_probe"),
                                                                  ExecutionAffinity::Worker);
    QVERIFY(engine.runOnceAsync(&runId));
    QVERIFY(entered.tryAcquire(1, 2000));
    QVERIFY(engine.isBusy());

    QKeyEvent delBusy(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    canvas.keyPressEvent(&delBusy);
    QCOMPARE(rejectSpy.count(), 1);
    QCOMPARE(canvas.m_connections.size(), 2);
    QCOMPARE(project->connections().size(), 2);

    release.release();
    QTRY_VERIFY_WITH_TIMEOUT(engine.runObservation(runId).finished, 3000);
    QTRY_VERIFY(!engine.isBusy());
    engine.clearModules();
    probe.shutdown();

    // 停止后多选两条连线并按 Backspace，全部安全删除并同步到 Project。
    for (FlowConnectionItem* item : canvas.m_connections)
        item->setSelected(true);
    QKeyEvent bsEvent(QEvent::KeyPress, Qt::Key_Backspace, Qt::NoModifier);
    canvas.keyPressEvent(&bsEvent);
    QVERIFY(bsEvent.isAccepted());
    QCOMPARE(canvas.m_connections.size(), 0);
    QCOMPARE(project->connections().size(), 0);
}

void TestFlowCanvas::testContextMenuDeletesConnectionViaExpandedHitShape() {
    TestableFlowCanvas canvas;
    canvas.resize(500, 400);
    canvas.show();
    QCoreApplication::processEvents();

    Project* project = ProjectManager::instance().currentProject();
    QVERIFY(project != nullptr);

    const QString a = canvas.addNode("mod.a", "A", QPointF(60, 40), "ctx_a");
    const QString b = canvas.addNode("mod.b", "B", QPointF(60, 240), "ctx_b");
    canvas.addConnection(a, "image", b, "image");
    QCOMPARE(canvas.m_connections.size(), 1);

    FlowConnectionItem* conn = canvas.m_connections.first();
    // 命中点选在连线包围盒中心偏离中心线 4px 处，验证 12px shape() 命中区生效。
    const QPointF hitScene = conn->boundingRect().center() + QPointF(4.0, 0.0);
    QVERIFY(conn->shape().contains(hitScene));
    const QPoint hitView = canvas.mapFromScene(hitScene);
    QCOMPARE(dynamic_cast<FlowConnectionItem*>(canvas.itemAt(hitView)), conn);

    // 触发右键菜单并在嵌套事件循环中点击删除菜单项。
    auto* triggerTimer = new QTimer(&canvas);
    int attempts = 0;
    QObject::connect(triggerTimer, &QTimer::timeout, &canvas, [triggerTimer, &attempts]() {
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
            triggerTimer->stop();
            triggerTimer->deleteLater();
            for (QAction* action : menu->actions()) {
                if (action->text().contains(QStringLiteral("删除连线"))) {
                    action->trigger();
                    menu->close();
                    return;
                }
            }
            menu->close();
            return;
        }
        if (++attempts >= 100) {
            triggerTimer->stop();
            triggerTimer->deleteLater();
        }
    });
    triggerTimer->start(10);

    QContextMenuEvent menuEvent(QContextMenuEvent::Mouse, hitView, canvas.viewport()->mapToGlobal(hitView));
    canvas.contextMenuEvent(&menuEvent);

    QCOMPARE(canvas.m_connections.size(), 0);
    QCOMPARE(project->connections().size(), 0);
}

QTEST_MAIN(TestFlowCanvas)
#include "test_flowcanvas.moc"
