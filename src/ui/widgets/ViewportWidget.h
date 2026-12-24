#pragma once

#include "core/display/DisplayData.h"
#include "core/display/ViewportBinding.h"
#include "core/geometry/MeasurementData.h"

#include <QAction>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QPolygonF>
#include <QString>
#include <QToolBar>
#include <QToolButton>
#include <QVector3D>
#include <functional>
#include <optional>

namespace DeepLux {

class HImageWidget;
class Viewport3DContent;
class Viewport3DHost;
struct DisplayData;

/**
 * @brief ViewportWidget - Container for display viewport
 *
 * A QFrame-based container that supports both 2D and 3D content:
 * - Title bar with viewport name and close button
 * - HImageWidget for 2D display
 * - Viewport3DContent for 3D display (created on demand)
 * - Basic controls (zoom, pan mode, ROI mode for 2D)
 *
 * Display mode is automatically determined by the data type:
 * - ImageData → 2D mode (HImageWidget)
 * - PointCloudData → 3D mode (Viewport3DContent)
 */
class ViewportWidget : public QFrame {
    Q_OBJECT

public:
    explicit ViewportWidget(const QString& id, QWidget* parent = nullptr);
    ~ViewportWidget() override;

    // Viewport identity
    QString viewportId() const {
        return m_viewportId;
    }
    QString title() const {
        return m_title;
    }
    quint64 contentGeneration() const {
        return m_contentGeneration;
    }
    void setTitle(const QString& title);

    // Access the underlying widgets
    HImageWidget* imageWidget() const {
        return m_imageWidget;
    }
    Viewport3DContent* viewport3D() const {
        return m_3dContent;
    }
    QImage currentImage() const;
    QImage captureRenderSnapshot() const;
    ImageCoordinateProvenance imageCoordinateProvenance() const {
        return m_imageCoordinateProvenance;
    }

    // Display unified data (auto-routes to appropriate renderer)
    // preserveView：后台/周期刷新保留用户视图；首次显示与显式操作传 false（设计 §7.4）。
    void displayData(const DisplayData& data, bool preserveView = false);

    // Display image to this viewport (2D mode)
    void displayImage(const QImage& image, bool preserveView = false,
                      const ImageCoordinateProvenance& provenance = ImageCoordinateProvenance());

    // Clear the display
    void clearDisplay();

    // 确保 3D 渲染器已创建（测试需预置 3D 叠加以验证清除路径时调用）
    void ensure3DContent();

    // Current display mode
    enum class DisplayMode { Auto2D, Auto3D };
    DisplayMode displayMode() const {
        return m_displayMode;
    }
    bool hasCachedImage() const {
        return m_hasCachedImage && !m_cachedImage.isNull();
    }
    // 视口里当前缓存的点云（可能为空）；没有点云时返回 nullptr。
    const PointCloudData* cachedPointCloud() const {
        return m_cachedCloudData.pointCloudData();
    }
    bool hasCachedPointCloud() const {
        const PointCloudData* cloud = m_cachedCloudData.pointCloudData();
        return m_hasCachedCloud && cloud && !cloud->isEmpty();
    }
    bool setDisplayMode(DisplayMode mode);

    // Zoom controls (2D only)
    void zoomIn();
    void zoomOut();
    void fitToWindow();
    void actualSize();

    // Apply theme
    void applyTheme(bool isDark);

    // 3D 渲染模式
    void setRenderMode(int mode);
    int renderMode() const;
    // 3D 点云着色方式的浮条按钮：菜单项由主窗口的渲染模式动作提供（与「视图」菜单是同一组
    // QAction，可用与勾选状态自动同步）。只在视口以 3D 显示点云时出现。
    void setRenderModeMenu(QMenu* menu, const QStringList& modeNames);

    // 3D 拾取模式（左键直接拾取，不需要 Ctrl）
    void setPickMode(bool enabled);

    // ===== 栅格框选与区域叠加 =====
    // 框选模式按当前显示模式自动切换：2D 视图拖出精确的像素矩形；3D 视图（TIFF 等 2.5D
    // 双数据）拖出屏幕矩形后换算为落在其中的栅格像素的轴对齐包围盒。拖一次发出一次
    // regionSelected（缓存图像的像素坐标）；isRasterBounds 标明后者是近似包围盒。
    // 不能框选时返回 false 并给出原因（无图像，或点云不是与图像一一对应的栅格）。
    bool canStartRegionSelect(QString* reason) const;
    void setRegionSelectMode(bool enabled);
    bool regionSelectMode() const {
        return m_regionSelectMode;
    }
    // 图像像素坐标的多边形叠加（裁剪矩形预览）：2D 视图画在图像上，3D 视图贴在点云表面。
    void setRegionPolygons(const QList<QPolygonF>& polygons);
    QList<QPolygonF> regionPolygons() const {
        return m_regionPolygons;
    }
    // 当前内容身份：图像缓存键与点云数据地址。2D/3D 视图切换不改变它，内容替换才改变，
    // 框选会话据此判断"视口里显示的还是不是同一幅图"。
    struct ContentIdentity {
        qint64 imageCacheKey = 0;
        const void* cloudData = nullptr;
        bool operator==(const ContentIdentity& other) const {
            return imageCacheKey == other.imageCacheKey && cloudData == other.cloudData;
        }
        bool operator!=(const ContentIdentity& other) const {
            return !(*this == other);
        }
    };
    ContentIdentity contentIdentity() const;

    // 设置 2D/3D 双数据（用于 TIFF 等 depth-map 数据）
    void setDualData(const QImage& image, const DisplayData& cloudData, DisplayMode initialMode = DisplayMode::Auto3D,
                     bool preserveView = false);

    // Save the current 2D/3D view through the native file dialog. The optional
    // framebuffer provider is a deterministic seam for offscreen tests.
    QJsonObject saveSnapshotForUser(const std::function<QImage()>& framebufferCaptureOverride = {},
                                    bool showFailureDialogs = false,
                                    const std::function<QString()>& savePathProvider = {},
                                    const std::function<bool(const QString&)>& overwriteConfirmationProvider = {},
                                    bool fallbackToImageWhenFramebufferUnavailable = false);

    /**
     * @brief 设置画布左下读数条的判定徽标（设计稿 .vp-read 的 OK/NG 徽标）。
     *
     * 只有调用方拿到真实的模块判定时才会调用；传空字符串表示隐藏徽标，绝不显示推断结论。
     */
    void setReadoutVerdict(const QString& text, bool ok);

    // ===== 来源绑定入口（Phase 2） =====
    // 工具栏左侧的紧凑下拉按钮（objectName = ViewportSourceButton_<id>）：
    // 跟随选中 / 全流概览 / 固定模块·区域（动态菜单由 provider 提供）。
    // 用户选择后发出 bindingRequested，由 MainWindow 统一更新绑定、持久化并重渲染。
    void setSourceEntriesProvider(std::function<QList<ViewportSourceEntry>()> provider);
    // 用当前绑定刷新按钮文案（跟随/概览/节点 (区域)）与菜单勾选态。
    void updateSourceBindingUi(const ViewportBinding& binding);
    QToolButton* sourceButton() const {
        return m_sourceButton;
    }

    // ===== 临时单格放大（Phase 3） =====
    // 浮动工具条上的专用按钮（objectName = ViewportMaximizeBtn_<id>）：点击发出
    // soloRequested，由 MainWindow 转 DisplayManager::toggleSoloViewport；
    // setSoloButtonChecked 由 MainWindow 按 soloViewportChanged 回填权威状态。
    void setSoloButtonChecked(bool checked);
    QToolButton* soloButton() const {
        return m_soloButton;
    }

    // ===== 弹出独立窗口 / 归位（Phase 4） =====
    // 工具条按钮（objectName = ViewportPopOutBtn_<id>）：点击发出 popOutToggled，
    // 由 MainWindow 负责 reparent 到 DetachableHostWindow（弹出）或归位；
    // setPoppedOut 切换按钮文案（弹出 ⇄ 归位）。
    void setPoppedOut(bool poppedOut);

    // 跨顶层窗口 reparent 后的 GL 兜底：按缓存点云重投递（渲染器 CPU 侧缓冲
    // 在新上下文上惰性重上传 VBO/Shader，防止黑屏）。
    void refresh3DContentAfterReparent();

signals:
    void bindingRequested(const QString& viewportId, const ViewportBinding& binding);
    void soloRequested(const QString& viewportId);
    void popOutToggled(const QString& viewportId);
    void viewportClosed(const QString& viewportId);
    void titleChanged(const QString& viewportId, const QString& title);
    void imageDisplayed();
    void contentGenerationChanged(quint64 generation);
    void point2DClicked(const QPointF& point);
    void point2DSourceClicked(const QPointF& imageLocalPoint, const QPointF& sourceImagePoint,
                              const QString& sourceImageId, bool sourceCoordinateAvailable);
    void point3DClicked(const QVector3D& point);
    void point3DWorldClicked(double x, double y, double z);
    void regionSelected(const QRectF& imageRect, bool isRasterBounds);
    void regionEdited(int index, const QPolygonF& imagePolygon);
    // 3D 视图里框住的屏幕范围内没有任何栅格点
    void regionSelectionEmpty();
    void contentWidgetCreated(QWidget* widget); // 高: 延迟创建的子控件通知

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    // 布局收敛后重新摆放画布浮层：只在子控件 Resize 上定位会用到布局前的陈旧几何，
    // 浮动工具条会被算到画布左上角去。
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;
    // 跨顶层窗口 reparent（Phase 4 弹出/归位）：GL 上下文可能重建，触发内容兜底重投递。
    void changeEvent(QEvent* event) override;

private slots:
    void onCloseClicked();
    void onZoomIn();
    void onZoomOut();
    void onFitWindow();
    void onActualSize();
    void onToggleView();
    void onSaveSnapshot();
    void updateZoomLabel(double factor);
    void onCursorMoved(const QPointF& imagePoint);

private:
    void advanceContentGeneration();
    void setupUi();
    void createActions();
    // 按 provider 提供的模块/区域列表重建「固定模块/区域」子菜单（aboutToShow 与
    // updateSourceBindingUi 时都会重建，保证标签最新）。
    void rebuildSourcePinMenu();
    void switchTo2D();
    void switchTo3D();
    void updateToggleAction();
    void updateToolbarState();
    void updateColorModeButton();
    void setImageWidgetImage(const QImage& image, bool preserveView = false);
    void clearImageWidget();
    void setupCanvasOverlays();
    void layoutCanvasOverlays();
    void updateCanvasStatus();
    void updateReadoutOverlay();
    void updateMetaOverlay();
    void updateFrameRate();
    // 内容（图像/点云）被替换后调用：清掉区域叠加、按当前显示模式重新挂接框选模式。
    void onRegionContentReplaced();
    // 把 m_regionPolygons 画到当前可见的内容控件上（2D 图像或 3D 表面）。
    void refreshRegionOverlay();
    void rearmRegionSelect();
    std::optional<MeasurementData::RasterGridFit> cachedRasterGrid() const;

    QString m_viewportId;
    QString m_title;

    QLabel* m_titleBar;
    QLabel* m_contentInfoLabel = nullptr;
    QLabel* m_zoomLabel = nullptr;
    QAction* m_zoomLabelAction = nullptr;
    HImageWidget* m_imageWidget;
    Viewport3DContent* m_3dContent;
    QPointer<Viewport3DHost> m_3dHost;
    QToolBar* m_toolbar;

    // 画布浮层（设计稿 .vp-tools / .vp-meta / .vp-read / .vp-status）
    QLabel* m_viewportMeta = nullptr;
    QWidget* m_viewportReadout = nullptr;
    QLabel* m_readoutValueLabel = nullptr;
    QLabel* m_readoutVerdictLabel = nullptr;
    QWidget* m_viewportStatus = nullptr;
    QLabel* m_statusZoomLabel = nullptr;
    QLabel* m_statusCursorLabel = nullptr;
    QLabel* m_statusGrayLabel = nullptr;
    QLabel* m_statusFpsLabel = nullptr;

    QPointF m_lastImagePoint;
    bool m_hasCursorPoint = false;
    qint64 m_fpsWindowStartMs = 0;
    int m_fpsWindowFrames = 0;
    double m_currentFps = 0.0;

    QAction* m_fitWindowAction;
    QAction* m_actualSizeAction;
    QAction* m_zoomInAction;
    QAction* m_zoomOutAction;
    QDoubleSpinBox* m_pointSizeSpinBox = nullptr;
    QAction* m_pointSizeAction = nullptr;
    QAction* m_contentSeparatorAction = nullptr;
    QAction* m_snapshotAction = nullptr;
    QAction* m_closeAction;
    QAction* m_toggleViewAction = nullptr;
    QToolButton* m_colorModeBtn = nullptr;
    QAction* m_colorModeAction = nullptr;
    QStringList m_renderModeNames;

    // 来源绑定入口（Phase 2）
    QToolButton* m_sourceButton = nullptr;
    QMenu* m_sourceMenu = nullptr;
    QAction* m_sourceFollowAction = nullptr;
    QAction* m_sourceOverviewAction = nullptr;
    QMenu* m_sourcePinMenu = nullptr;
    std::function<QList<ViewportSourceEntry>()> m_sourceEntriesProvider;
    ViewportBinding m_sourceBinding; // 最近一次绑定的本地缓存（菜单勾选/文案用）

    // 临时单格放大按钮（Phase 3）
    QToolButton* m_soloButton = nullptr;
    // 弹出独立窗口/归位按钮（Phase 4）
    QToolButton* m_popOutBtn = nullptr;
    bool m_poppedOut = false;

    DisplayMode m_displayMode = DisplayMode::Auto2D;
    bool m_isDarkTheme = true;
    int m_renderMode = 5;
    quint64 m_contentGeneration = 0;

    // 2D/3D 双数据缓存（用于切换）
    QImage m_cachedImage;
    bool m_hasCachedImage = false;
    DisplayData m_cachedCloudData;
    bool m_hasCachedCloud = false;
    ImageCoordinateProvenance m_imageCoordinateProvenance;
    bool m_synchronizingImageWidget = false;

    // 栅格框选与区域叠加
    bool m_regionSelectMode = false;
    QList<QPolygonF> m_regionPolygons;
    // 用单调递增的点云世代号作缓存键，避免裸指针地址 ABA 复用导致的脏缓存命中。
    quint64 m_cloudGeneration = 0;
    quint64 m_3dDisplayedCloudGeneration = 0;
    QList<QPolygonF> m_regionPolylinesSignature;
    quint64 m_regionPolylinesGeneration = 0;
    mutable std::optional<MeasurementData::RasterGridFit> m_cachedRasterGrid;
    mutable quint64 m_cachedRasterGridGeneration = 0;
};

} // namespace DeepLux
