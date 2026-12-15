#include <QLineF>
#include <QMouseEvent>
#include <QSignalSpy>
#include <QWheelEvent>
#include <QtTest/QtTest>
#include <cmath>
#include <ui/display/3d/CameraController.h>
#include <ui/display/3d/PointCloudLODBuffer.h>
#include <ui/display/3d/PointCloudRendererOpenGL.h>
#include <ui/display/3d/Viewport3DContent.h>

using namespace DeepLux;

class Test3DInteraction : public QObject {
    Q_OBJECT

private slots:
    void interactionModeKeepsCoarseLodUntilReleased();
    void draggingWithinBudgetKeepsFullPointDensity();
    void draggingAboveThresholdUsesGentleInteractionLod();
    void clickingDoesNotChangeLod();
    void currentPointBudgetCapsRenderedCloud();
    void tiffSizedCloudUsesRelativeInitialLod();
    void lodSamplingDistributesOrganizedCloudSpatially();
    void heightRangeUsesFullObjectSpaceData();
    void heightShaderUsesObjectSpaceZ();
    void blinnPhongFragmentShaderUsesTwoSidedNormalsAndCircularSplats();
    void projectedPickReturnsOriginalWorldPointAfterCameraTransforms();
    void cancelledAndReplacedPointCloudDropsLateRelease();
    void displayDataRefreshesOverlayMatrix();
    void zoomOutKeepsCloudInsideDynamicFrustum();
    void middleDragZoomScalesSmoothlyForLargeCloud();
    void lodLevel0ReusesOriginalWithoutCopyAndLazyEnableWorks();
};

static PointCloudData makePickCloud(const QVector3D& center) {
    PointCloudData cloud;
    const QList<QVector3D> points{center,
                                  center + QVector3D(2.0f, 0.0f, 0.0f),
                                  center - QVector3D(2.0f, 0.0f, 0.0f),
                                  center + QVector3D(0.0f, 2.0f, 0.0f),
                                  center - QVector3D(0.0f, 2.0f, 0.0f),
                                  center + QVector3D(0.0f, 0.0f, 2.0f),
                                  center - QVector3D(0.0f, 0.0f, 2.0f)};
    for (const QVector3D& point : points)
        cloud.points.emplace_back(point.x(), point.y(), point.z());
    return cloud;
}

static DisplayData displayDataForCloud(PointCloudData cloud) {
    DisplayData data;
    data.variant() = cloud;
    return data;
}

static QPointF projectedWidgetPoint(const CameraController& camera, const QVector3D& point, const QSize& size) {
    const QMatrix4x4 projection = camera.projectionMatrix(static_cast<float>(size.width()) / size.height());
    const QVector3D projected =
        point.project(camera.viewMatrix(), projection, QRect(0, 0, size.width(), size.height()));
    return QPointF(projected.x(), size.height() - projected.y());
}

void Test3DInteraction::interactionModeKeepsCoarseLodUntilReleased() {
    PointCloudGPUBuffer buffer;
    for (int i = 0; i < 1000; ++i) {
        buffer.positions.push_back(static_cast<float>(i));
        buffer.positions.push_back(0.0f);
        buffer.positions.push_back(0.0f);
    }

    PointCloudRendererOpenGL renderer;
    renderer.setPointCloud(buffer, true);
    QCOMPARE(renderer.currentLODLevel(), 0);

    renderer.updateLODForDistance(10000.0f);
    QCOMPARE(renderer.currentLODLevel(), LODController::MAX_LOD_LEVELS - 1);
    const size_t restingPointCount = renderer.currentPointCount();

    renderer.setInteractionActive(true);
    QVERIFY(renderer.isInteractionActive());
    QVERIFY(renderer.currentLODLevel() >= LODController::MAX_LOD_LEVELS - 1);
    QVERIFY(renderer.currentPointCount() <= restingPointCount);
    const int interactionLevel = renderer.currentLODLevel();

    renderer.updateLODForDistance(0.2f);
    QCOMPARE(renderer.currentLODLevel(), interactionLevel);

    renderer.setInteractionActive(false);
    QVERIFY(!renderer.isInteractionActive());
    renderer.updateLODForDistance(0.2f);
    QCOMPARE(renderer.currentLODLevel(), 0);
    QCOMPARE(renderer.currentPointCount(), size_t(1000));
}

void Test3DInteraction::clickingDoesNotChangeLod() {
    Viewport3DContent viewport;
    viewport.resize(640, 480);
    viewport.displayData(displayDataForCloud(makePickCloud(QVector3D(1.0f, 2.0f, 3.0f))));
    QCOMPARE(viewport.currentLODLevel(), 0);

    const QPoint position = viewport.rect().center();
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &press);
    QCOMPARE(viewport.currentLODLevel(), 0);

    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(position), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &release);
    QCOMPARE(viewport.currentLODLevel(), 0);
}

void Test3DInteraction::displayDataRefreshesOverlayMatrix() {
    Viewport3DContent viewport;
    viewport.resize(640, 480);

    viewport.displayData(displayDataForCloud(makePickCloud(QVector3D(1.0f, 2.0f, 3.0f))));
    const QMatrix4x4 smallView = viewport.overlayProjectionState().view;

    // 换一幅范围大得多的点云：displayData 内部 frameData 会重新取景
    PointCloudData bigCloud;
    bigCloud.points.emplace_back(0.0, 0.0, 0.0);
    bigCloud.points.emplace_back(1000.0, 1000.0, 1000.0);
    bigCloud.points.emplace_back(-1000.0, -1000.0, -1000.0);
    viewport.displayData(displayDataForCloud(bigCloud));
    const QMatrix4x4 bigView = viewport.overlayProjectionState().view;

    // 修复前矩阵只在 paintGL 更新，这里仍是旧取景（相等）→ 叠加层与点云错位；
    // 修复后 displayData 立即刷新矩阵，叠加层与点云保持同一投影。
    QVERIFY2(!(smallView == bigView), "overlay projection matrix must follow the new camera framing immediately");
}

void Test3DInteraction::currentPointBudgetCapsRenderedCloud() {
    PointCloudGPUBuffer buffer;
    for (int i = 0; i < 10000; ++i) {
        buffer.positions.push_back(static_cast<float>(i % 100));
        buffer.positions.push_back(static_cast<float>(i / 100));
        buffer.positions.push_back(static_cast<float>((i * 17) % 73));
    }

    PointCloudRendererOpenGL renderer;
    renderer.lodController().setPointBudget(2048);
    renderer.setPointCloud(buffer, true);
    QCOMPARE(renderer.currentLODLevel(), 0);
    QVERIFY(renderer.currentPointCount() <= 2048);
}

void Test3DInteraction::tiffSizedCloudUsesRelativeInitialLod() {
    PointCloudGPUBuffer buffer;
    constexpr int width = 625;
    constexpr int height = 645;
    buffer.positions.reserve(width * height * 3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            buffer.positions.push_back(static_cast<float>(x));
            buffer.positions.push_back(static_cast<float>(y));
            buffer.positions.push_back(static_cast<float>((x + y) % 37));
        }
    }

    CameraController camera;
    camera.frameData(QVector3D(0.0f, 0.0f, 0.0f),
                     QVector3D(static_cast<float>(width - 1), static_cast<float>(height - 1), 36.0f));
    PointCloudRendererOpenGL renderer;
    renderer.setPointCloud(buffer, true);
    renderer.updateLODForDistance(camera.distance());

    QCOMPARE(renderer.currentLODLevel(), 0);
    QCOMPARE(renderer.currentPointCount(), size_t(width * height));
}

void Test3DInteraction::draggingWithinBudgetKeepsFullPointDensity() {
    PointCloudData cloud;
    constexpr int count = 20000;
    cloud.points.reserve(count);
    for (int i = 0; i < count; ++i) {
        cloud.points.emplace_back(static_cast<double>(i % 200), static_cast<double>(i / 200),
                                  static_cast<double>((i * 13) % 50));
    }

    Viewport3DContent viewport;
    viewport.resize(640, 480);
    viewport.displayData(displayDataForCloud(cloud));
    QCOMPARE(viewport.currentLODLevel(), 0);

    const QPoint start(200, 200);
    const QPoint end(280, 240);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(start), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &press);
    QMouseEvent move(QEvent::MouseMove, QPointF(end), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &move);
    QTest::qWait(25);

    // 常规点数在交互阈值内：拖动交互期间保持 LOD 0 全密度，不出现肉眼可见的点云抽稀
    QCOMPARE(viewport.currentLODLevel(), 0);

    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(end), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &release);
    QCOMPARE(viewport.currentLODLevel(), 0);
}

void Test3DInteraction::draggingAboveThresholdUsesGentleInteractionLod() {
    PointCloudGPUBuffer buffer;
    constexpr int count = 2000;
    buffer.positions.reserve(count * 3);
    for (int i = 0; i < count; ++i) {
        buffer.positions.push_back(static_cast<float>(i % 50));
        buffer.positions.push_back(static_cast<float>(i / 50));
        buffer.positions.push_back(static_cast<float>(i % 10));
    }

    PointCloudRendererOpenGL renderer;
    renderer.setInteractionLODThreshold(500);
    renderer.setPointCloud(buffer, true);
    QCOMPARE(renderer.currentLODLevel(), 0);
    QCOMPARE(renderer.currentPointCount(), size_t(count));

    renderer.setInteractionActive(true);
    QCOMPARE(renderer.currentLODLevel(), 1);
    QCOMPARE(renderer.currentPointCount(), size_t(count / 2));

    renderer.setInteractionActive(false);
    QCOMPARE(renderer.currentLODLevel(), 0);
    QCOMPARE(renderer.currentPointCount(), size_t(count));
}

void Test3DInteraction::lodSamplingDistributesOrganizedCloudSpatially() {
    constexpr int width = 100;
    constexpr int height = 80;
    PointCloudGPUBuffer input;
    input.positions.reserve(width * height * 3);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            input.positions.push_back(static_cast<float>(x));
            input.positions.push_back(static_cast<float>(y));
            input.positions.push_back(0.0f);
            input.colors.push_back(static_cast<float>(x));
            input.colors.push_back(static_cast<float>(y));
            input.colors.push_back(0.0f);
            input.intensities.push_back(static_cast<float>(y));
        }
    }

    PointCloudLODBuffer lod;
    LODController controller;
    lod.setData(input, controller);
    const PointCloudGPUBuffer* coarse = lod.getLevel(3);
    QVERIFY(coarse);
    QCOMPARE(coarse->pointCount(), size_t(1000));

    std::array<size_t, 8> xResidueCounts{};
    for (size_t i = 0; i < coarse->pointCount(); ++i) {
        const int x = static_cast<int>(coarse->positions[i * 3]);
        const int y = static_cast<int>(coarse->positions[i * 3 + 1]);
        ++xResidueCounts[static_cast<size_t>(x % 8)];
        QCOMPARE(coarse->colors[i * 3], coarse->positions[i * 3]);
        QCOMPARE(coarse->colors[i * 3 + 1], coarse->positions[i * 3 + 1]);
        QCOMPARE(coarse->intensities[i], static_cast<float>(y));
    }
    for (size_t count : xResidueCounts) {
        QVERIFY(count > 50);
    }
}

void Test3DInteraction::heightRangeUsesFullObjectSpaceData() {
    PointCloudGPUBuffer buffer;
    for (int i = 0; i < 1000; ++i) {
        buffer.positions.push_back(static_cast<float>(i));
        buffer.positions.push_back(0.0f);
        buffer.positions.push_back(static_cast<float>(i - 500));
    }

    PointCloudRendererOpenGL renderer;
    renderer.setPointCloud(buffer, true);
    QCOMPARE(renderer.heightMinimum(), -500.0f);
    QCOMPARE(renderer.heightMaximum(), 499.0f);

    renderer.updateLODForDistance(5000.0f);
    QVERIFY(renderer.currentLODLevel() > 0);
    QCOMPARE(renderer.heightMinimum(), -500.0f);
    QCOMPARE(renderer.heightMaximum(), 499.0f);
}

void Test3DInteraction::heightShaderUsesObjectSpaceZ() {
    const QString shader = QString::fromUtf8(POINT_CLOUD_VERTEX_SHADER);
    QVERIFY(shader.contains("heightColor(aPosition.z)"));
    QVERIFY(!shader.contains("heightColor(worldPos.z)"));
}

void Test3DInteraction::blinnPhongFragmentShaderUsesTwoSidedNormalsAndCircularSplats() {
    const QString frag = QString::fromUtf8(POINT_CLOUD_FRAGMENT_SHADER);
    QVERIFY(frag.contains("gl_PointCoord"));
    QVERIFY(frag.contains("dot(normal, viewDir) < 0.0"));
}

void Test3DInteraction::projectedPickReturnsOriginalWorldPointAfterCameraTransforms() {
    Viewport3DContent viewport;
    viewport.resize(640, 480);
    viewport.setPickMode(true);

    const QVector3D center(5.0f, -3.0f, 2.0f);
    const QVector3D target = center + QVector3D(2.0f, 0.0f, 0.0f);
    const PointCloudData cloud = makePickCloud(center);
    viewport.displayData(displayDataForCloud(cloud));
    QList<QVector3D> cloudPoints{center,
                                 center + QVector3D(2.0f, 0.0f, 0.0f),
                                 center - QVector3D(2.0f, 0.0f, 0.0f),
                                 center + QVector3D(0.0f, 2.0f, 0.0f),
                                 center - QVector3D(0.0f, 2.0f, 0.0f),
                                 center + QVector3D(0.0f, 0.0f, 2.0f),
                                 center - QVector3D(0.0f, 0.0f, 2.0f)};

    CameraController expectedCamera;
    expectedCamera.frameData(center - QVector3D(2.0f, 2.0f, 2.0f), center + QVector3D(2.0f, 2.0f, 2.0f));
    const QSize viewportSize = viewport.size();
    QSignalSpy pickSpy(&viewport, &Viewport3DContent::point3DClicked);
    QSignalSpy worldPickSpy(&viewport, &Viewport3DContent::point3DWorldClicked);
    auto pickAt = [&](const QPointF& screenPoint) {
        const QPoint position = screenPoint.toPoint();
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(position), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &press);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(position), Qt::LeftButton, Qt::NoButton,
                            Qt::NoModifier);
        QApplication::sendEvent(&viewport, &release);
    };
    const auto verifyTargetPick = [&](const QPointF& expectedPosition) {
        for (const QVector3D& other : cloudPoints) {
            if (other == target)
                continue;
            QVERIFY(QLineF(expectedPosition, projectedWidgetPoint(expectedCamera, other, viewportSize)).length() >
                    12.0);
        }
        const int previousCount = pickSpy.count();
        const int previousWorldCount = worldPickSpy.count();
        pickAt(expectedPosition);
        QCOMPARE(pickSpy.count(), previousCount + 1);
        QCOMPARE(worldPickSpy.count(), previousWorldCount + 1);
        const QVector3D picked = pickSpy.last().first().value<QVector3D>();
        QVERIFY(QLineF(QPointF(picked.x(), picked.y()), QPointF(target.x(), target.y())).length() < 1e-6);
        QVERIFY(std::abs(picked.z() - target.z()) < 1e-6f);
        const QList<QVariant> world = worldPickSpy.last();
        QCOMPARE(world.at(0).toDouble(), static_cast<double>(target.x()));
        QCOMPARE(world.at(1).toDouble(), static_cast<double>(target.y()));
        QCOMPARE(world.at(2).toDouble(), static_cast<double>(target.z()));
    };

    const QPointF initialTargetPosition = projectedWidgetPoint(expectedCamera, target, viewportSize);
    verifyTargetPick(initialTargetPosition);

    QWheelEvent wheel(QPointF(viewport.rect().center()), viewport.mapToGlobal(viewport.rect().center()), QPoint(),
                      QPoint(0, 480), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(&viewport, &wheel);
    expectedCamera.zoom(0.6f);
    const QPointF zoomedTargetPosition = projectedWidgetPoint(expectedCamera, target, viewportSize);
    QVERIFY(QLineF(initialTargetPosition, zoomedTargetPosition).length() > 2.0);
    verifyTargetPick(zoomedTargetPosition);

    const QPoint dragStart(100, 100);
    const QPoint dragEnd = dragStart + QPoint(120, 70);
    QMouseEvent orbitPress(QEvent::MouseButtonPress, QPointF(dragStart), Qt::LeftButton, Qt::LeftButton,
                           Qt::NoModifier);
    QApplication::sendEvent(&viewport, &orbitPress);
    QMouseEvent orbitMove(QEvent::MouseMove, QPointF(dragEnd), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &orbitMove);
    QTest::qWait(20);
    QMouseEvent orbitRelease(QEvent::MouseButtonRelease, QPointF(dragEnd), Qt::LeftButton, Qt::NoButton,
                             Qt::NoModifier);
    QApplication::sendEvent(&viewport, &orbitRelease);
    expectedCamera.orbit(120.0f * 0.005f, -70.0f * 0.005f);
    const QPointF orbitedTargetPosition = projectedWidgetPoint(expectedCamera, target, viewportSize);
    QVERIFY(QLineF(zoomedTargetPosition, orbitedTargetPosition).length() > 2.0);
    verifyTargetPick(orbitedTargetPosition);
}

void Test3DInteraction::cancelledAndReplacedPointCloudDropsLateRelease() {
    Viewport3DContent viewport;
    viewport.resize(640, 480);
    viewport.setPickMode(true);
    viewport.displayData(displayDataForCloud(makePickCloud(QVector3D(5.0f, -3.0f, 2.0f))));
    QSignalSpy pickSpy(&viewport, &Viewport3DContent::point3DClicked);
    const QPoint center = viewport.rect().center();

    auto sendPress = [&]() {
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(center), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &press);
    };
    auto sendRelease = [&]() {
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(center), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&viewport, &release);
    };

    sendPress();
    viewport.setPickMode(false);
    viewport.setPickMode(true);
    sendRelease();
    QCOMPARE(pickSpy.count(), 0);
    sendPress();
    sendRelease();
    QCOMPARE(pickSpy.count(), 1);

    sendPress();
    viewport.displayData(displayDataForCloud(makePickCloud(QVector3D(-4.0f, 6.0f, 3.0f))));
    sendRelease();
    QCOMPARE(pickSpy.count(), 1);
    sendPress();
    sendRelease();
    QCOMPARE(pickSpy.count(), 2);
    const QVector3D picked = pickSpy.last().first().value<QVector3D>();
    QCOMPARE(picked, QVector3D(-4.0f, 6.0f, 3.0f));

    viewport.clearDisplay();
    sendPress();
    sendRelease();
    QCOMPARE(pickSpy.count(), 2);
}

void Test3DInteraction::zoomOutKeepsCloudInsideDynamicFrustum() {
    const QVector3D bboxMin(0.0f, 0.0f, 0.0f);
    const QVector3D bboxMax(100.0f, 100.0f, 20.0f);
    const QVector3D center = (bboxMin + bboxMax) * 0.5f;
    const float diagonal = (bboxMax - bboxMin).length();
    const float radius = diagonal * 0.5f;

    CameraController camera;
    camera.frameData(bboxMin, bboxMax);
    const QRect viewportRect(0, 0, 800, 600);
    const auto assertVisible = [&](const QVector3D& pt) {
        const QMatrix4x4 proj = camera.projectionMatrix(800.0f / 600.0f);
        const QVector3D projected = pt.project(camera.viewMatrix(), proj, viewportRect);
        QVERIFY2(std::isfinite(projected.z()) && projected.z() > 0.0f && projected.z() < 1.0f,
                 qPrintable(QString("point depth clipped: z=%1, dist=%2, near=%3, far=%4")
                                .arg(projected.z())
                                .arg(camera.distance())
                                .arg(camera.nearPlane())
                                .arg(camera.farPlane())));
    };

    // 退远超过原先固定远平面 4 * diagonal（连续退远到 10x、30x 初始距离），点云必须仍完整处于视锥内
    for (int step = 0; step < 8; ++step) {
        camera.zoom(-5.0f);
        QVERIFY(camera.farPlane() > camera.distance() + radius);
        QVERIFY(camera.farPlane() / camera.nearPlane() <= 20000.0f);
        assertVisible(center);
        assertVisible(bboxMin);
        assertVisible(bboxMax);
    }
    QVERIFY(camera.distance() > diagonal * 10.0f);

    // 大幅平移后再检验，远裁剪面同样跟随点云距离扩展
    camera.pan(200.0f, 150.0f);
    assertVisible(center);

    // 手动覆盖 near/far 仍可生效，reset() 恢复自动裁剪面
    camera.setNearPlane(1.25f);
    camera.setFarPlane(250.0f);
    QCOMPARE(camera.nearPlane(), 1.25f);
    QCOMPARE(camera.farPlane(), 250.0f);
    camera.reset();
    QVERIFY(camera.farPlane() >= diagonal * 4.0f);
}

void Test3DInteraction::middleDragZoomScalesSmoothlyForLargeCloud() {
    PointCloudData cloud;
    cloud.points.emplace_back(0.0, 0.0, 0.0);
    cloud.points.emplace_back(1000.0, 0.0, 0.0);
    cloud.points.emplace_back(0.0, 1000.0, 0.0);
    cloud.points.emplace_back(1000.0, 1000.0, 100.0);

    Viewport3DContent viewport;
    viewport.resize(800, 600);
    viewport.displayData(displayDataForCloud(cloud));

    const QVector3D center(500.0f, 500.0f, 50.0f);
    const auto assertProjectedInside = [&](const QVector3D& pt) {
        const OverlayProjectionState state = viewport.overlayProjectionState();
        const QRect rect(QPoint(0, 0), state.viewport);
        const QVector3D projected = pt.project(state.view, state.projection, rect);
        QVERIFY(std::isfinite(projected.x()) && std::isfinite(projected.y()) && std::isfinite(projected.z()));
        QVERIFY(projected.z() > 0.0f && projected.z() < 1.0f);
    };
    assertProjectedInside(center);

    // 对大尺度毫米点云中键拖拽后退 40px，不应因距离二次放大导致一步飞出视锥
    const QPoint start(400, 300);
    const QPoint end(400, 260);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(start), Qt::MiddleButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &press);
    QMouseEvent move(QEvent::MouseMove, QPointF(end), Qt::NoButton, Qt::MiddleButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &move);
    QTest::qWait(25);
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(end), Qt::MiddleButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&viewport, &release);

    assertProjectedInside(center);
    assertProjectedInside(QVector3D(0.0f, 0.0f, 0.0f));
    assertProjectedInside(QVector3D(1000.0f, 1000.0f, 100.0f));
}

void Test3DInteraction::lodLevel0ReusesOriginalWithoutCopyAndLazyEnableWorks() {
    PointCloudGPUBuffer buffer;
    constexpr size_t count = 5000;
    buffer.positions.reserve(count * 3);
    for (size_t i = 0; i < count; ++i) {
        buffer.positions.push_back(static_cast<float>(i % 100));
        buffer.positions.push_back(static_cast<float>(i / 100));
        buffer.positions.push_back(static_cast<float>((i * 7) % 31));
    }

    LODController controller;
    controller.setPointBudget(2048);

    PointCloudLODBuffer lod;
    lod.setData(buffer, controller, false);
    // 未启用 LOD 时不预先抽稀，所有级别共享 originalBuffer
    QCOMPARE(lod.getLevel(0), &lod.originalBuffer());
    QCOMPARE(lod.getLevel(3), &lod.originalBuffer());

    // 显式触发延迟构建后，大于预算的级别生成降采样，未超预算时复用 originalBuffer
    lod.ensureLODLevels(controller);
    QCOMPARE(lod.getLevel(0)->pointCount(), size_t(2048));
    QCOMPARE(lod.getLevel(3)->pointCount(), size_t(256));
    QVERIFY(lod.getLevel(3) != &lod.originalBuffer());

    controller.setPointBudget(10000);
    lod.setData(buffer, controller, true);
    QCOMPARE(lod.getLevel(0), &lod.originalBuffer());
    QCOMPARE(lod.getLevel(1)->pointCount(), size_t(2500));
    QCOMPARE(lod.getLevel(3)->pointCount(), size_t(625));
}

QTEST_MAIN(Test3DInteraction)
#include "test_3d_interaction.moc"
