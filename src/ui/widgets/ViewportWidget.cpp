#include "ViewportWidget.h"

#include "../ThemeManager.h"
#include "AppIconProvider.h"
#include "HImageWidget.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QMessageBox>
#include <QPalette>
#include <QScopedValueRollback>
#include <QStandardPaths>
#include <QToolButton>
#include <QUuid>
#include <QVBoxLayout>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

#include "core/display/DisplayData.h"
#include "ui/display/3d/Viewport3DContent.h"

namespace DeepLux {

namespace {
ImageCoordinateProvenance newImageCoordinateSource(const QSize& size) {
    ImageCoordinateProvenance provenance;
    if (size.width() > 0 && size.height() > 0) {
        provenance.sourceImageId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        provenance.sourceSize = size;
    }
    return provenance;
}
} // namespace

ViewportWidget::ViewportWidget(const QString& id, QWidget* parent)
    : QFrame(parent), m_viewportId(id), m_title(tr("Viewport")), m_imageWidget(nullptr), m_3dContent(nullptr),
      m_toolbar(nullptr), m_displayMode(DisplayMode::Auto2D) {
    setFrameStyle(QFrame::NoFrame);
    setupUi();
    createActions();
    applyTheme(false); // 默认浅色主题，MainWindow 会在后续调 applyTheme(m_isDarkTheme)
}

ViewportWidget::~ViewportWidget() {}

void ViewportWidget::setupUi() {
    // Main layout
    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    // Title bar container — 独立 widget 以支持整行背景和底边框
    QWidget* titleBarWidget = new QWidget();
    titleBarWidget->setObjectName("ViewportTitleBar");
    QHBoxLayout* titleLayout = new QHBoxLayout(titleBarWidget);
    titleLayout->setContentsMargins(10, 4, 6, 4);
    titleLayout->setSpacing(4);

    m_titleBar = new QLabel(m_title);
    m_titleBar->setObjectName("ViewportTitle");

    titleLayout->addWidget(m_titleBar);
    m_contentInfoLabel = new QLabel();
    m_contentInfoLabel->setObjectName("ViewportContentInfo");
    titleLayout->addWidget(m_contentInfoLabel);
    titleLayout->addStretch();

    m_toolbar = new QToolBar(titleBarWidget);
    m_toolbar->setObjectName("ViewportToolBar");
    m_toolbar->setIconSize(QSize(18, 18));
    m_toolbar->setToolButtonStyle(Qt::ToolButtonIconOnly);

    m_zoomOutAction =
        new QAction(AppIconProvider::icon(AppIconProvider::Icon::ZoomOut, 18, QColor("#6B7280")), tr("缩小"), this);
    m_zoomOutAction->setObjectName("ViewportZoomOutAction");
    m_zoomOutAction->setToolTip(tr("缩小"));
    m_toolbar->addAction(m_zoomOutAction);
    connect(m_zoomOutAction, &QAction::triggered, this, &ViewportWidget::onZoomOut);

    m_zoomInAction =
        new QAction(AppIconProvider::icon(AppIconProvider::Icon::ZoomIn, 18, QColor("#6B7280")), tr("放大"), this);
    m_zoomInAction->setObjectName("ViewportZoomInAction");
    m_zoomInAction->setToolTip(tr("放大"));
    m_toolbar->addAction(m_zoomInAction);
    connect(m_zoomInAction, &QAction::triggered, this, &ViewportWidget::onZoomIn);

    m_zoomLabel = new QLabel(tr("100%"));
    m_zoomLabel->setObjectName("ViewportZoomLabel");
    m_zoomLabel->setAlignment(Qt::AlignCenter);
    m_zoomLabel->setMinimumWidth(52);
    m_zoomLabelAction = m_toolbar->addWidget(m_zoomLabel);

    m_fitWindowAction =
        new QAction(AppIconProvider::icon(AppIconProvider::Icon::FitWindow, 18, QColor("#6B7280")), tr("适应"), this);
    m_fitWindowAction->setObjectName("ViewportFitAction");
    m_fitWindowAction->setToolTip(tr("适应窗口"));
    m_toolbar->addAction(m_fitWindowAction);
    connect(m_fitWindowAction, &QAction::triggered, this, &ViewportWidget::onFitWindow);

    m_actualSizeAction = new QAction(AppIconProvider::icon(AppIconProvider::Icon::ActualSize, 18, QColor("#6B7280")),
                                     tr("实际大小"), this);
    m_actualSizeAction->setObjectName("ViewportActualSizeAction");
    m_actualSizeAction->setToolTip(tr("实际像素大小 (1:1)"));
    m_toolbar->addAction(m_actualSizeAction);
    connect(m_actualSizeAction, &QAction::triggered, this, &ViewportWidget::onActualSize);

    QWidget* pointSizeControl = new QWidget(m_toolbar);
    pointSizeControl->setObjectName("ViewportPointSizeControl");
    QHBoxLayout* pointSizeLayout = new QHBoxLayout(pointSizeControl);
    pointSizeLayout->setContentsMargins(0, 0, 14, 0);
    pointSizeLayout->setSpacing(3);

    m_pointSizeSpinBox = new QDoubleSpinBox(pointSizeControl);
    m_pointSizeSpinBox->setObjectName("ViewportPointSizeSpinBox");
    m_pointSizeSpinBox->setRange(1.0, 8.0);
    m_pointSizeSpinBox->setSingleStep(0.5);
    m_pointSizeSpinBox->setDecimals(1);
    m_pointSizeSpinBox->setValue(2.0);
    m_pointSizeSpinBox->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_pointSizeSpinBox->setAlignment(Qt::AlignCenter);
    m_pointSizeSpinBox->setFixedSize(60, 28);
    QLabel* pointSizeUnit = new QLabel(QStringLiteral("px"), pointSizeControl);
    pointSizeUnit->setObjectName("ViewportPointSizeUnit");
    pointSizeLayout->addWidget(m_pointSizeSpinBox);
    pointSizeLayout->addWidget(pointSizeUnit);
    pointSizeControl->setToolTip(tr("点大小（可直接输入或滚轮调整）"));
    m_pointSizeAction = m_toolbar->addWidget(pointSizeControl);
    m_pointSizeAction->setObjectName("ViewportPointSizeAction");
    connect(m_pointSizeSpinBox, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        if (m_3dContent) {
            m_3dContent->setPointSize(static_cast<float>(value));
        }
    });

    // 2D/3D 切换
    m_toggleViewAction = new QAction(tr("3D"), this);
    m_toggleViewAction->setObjectName("ViewportToggleViewAction");
    m_toggleViewAction->setToolTip(tr("切换到 3D 视图"));
    m_toggleViewAction->setVisible(false);
    m_toolbar->addAction(m_toggleViewAction);
    if (auto* button = qobject_cast<QToolButton*>(m_toolbar->widgetForAction(m_toggleViewAction))) {
        button->setObjectName("ViewportToggleViewButton");
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
    }
    connect(m_toggleViewAction, &QAction::triggered, this, &ViewportWidget::onToggleView);

    m_contentSeparatorAction = m_toolbar->addSeparator();

    m_snapshotAction =
        new QAction(AppIconProvider::icon(AppIconProvider::Icon::Camera, 18, QColor("#0891B2")), tr("保存快照"), this);
    m_snapshotAction->setObjectName("ViewportSnapshotAction");
    m_snapshotAction->setToolTip(tr("保存当前视图快照"));
    m_toolbar->addAction(m_snapshotAction);
    connect(m_snapshotAction, &QAction::triggered, this, &ViewportWidget::onSaveSnapshot);

    m_closeAction =
        new QAction(AppIconProvider::icon(AppIconProvider::Icon::Close, 18, QColor("#6B7280")), tr("关闭"), this);
    m_closeAction->setObjectName("ViewportCloseAction");
    m_closeAction->setToolTip(tr("关闭"));
    m_toolbar->addAction(m_closeAction);
    connect(m_closeAction, &QAction::triggered, this, &ViewportWidget::onCloseClicked);

    // Add title bar to main layout
    mainLayout->addWidget(titleBarWidget);
    mainLayout->setStretch(0, 0);

    // HImageWidget for image display (2D mode)
    // 设计稿 v2.5：工具条不再是标题栏里的横排，而是画布右上角的浮动条（.vp-tools）。
    // 图像控件必须直接挂在视口自己的布局里（既有契约：布局里要能找到 imageWidget），
    // 浮层因此改为视口的直接子控件、按图像区域手动定位并 raise 到图像之上。
    m_imageWidget = new HImageWidget();
    m_imageWidget->setStyleSheet(QStringLiteral("background-color: #12151a; border: none;"));
    mainLayout->addWidget(m_imageWidget);

    mainLayout->setStretch(1, 1);
    setupCanvasOverlays();

    // Forward 2D image clicks for coordinate picking
    connect(m_imageWidget, &HImageWidget::imageClicked, this, [this](const QPointF& point) {
        emit point2DClicked(point);
        const auto sourcePoint = m_imageCoordinateProvenance.mapLocalToSource(point);
        emit point2DSourceClicked(point, sourcePoint.value_or(QPointF()), m_imageCoordinateProvenance.sourceImageId,
                                  sourcePoint.has_value());
    });
    connect(m_imageWidget, &HImageWidget::imageLoaded, this, [this](const QImage& image) {
        if (m_synchronizingImageWidget)
            return;
        advanceContentGeneration();
        m_cachedImage = image;
        m_hasCachedImage = !image.isNull();
        m_cachedCloudData = DisplayData();
        m_hasCachedCloud = false;
        m_imageCoordinateProvenance = m_imageWidget->coordinateProvenance();
        switchTo2D();
        m_contentInfoLabel->setText(tr("%1 × %2").arg(image.width()).arg(image.height()));
        updateFrameRate();
        updateMetaOverlay();
        updateReadoutOverlay();
        updateCanvasStatus();
        emit imageDisplayed();
        updateToggleAction();
    });
    connect(m_imageWidget, &HImageWidget::imageCleared, this, [this]() {
        if (m_synchronizingImageWidget)
            return;
        advanceContentGeneration();
        m_cachedImage = QImage();
        m_hasCachedImage = false;
        m_cachedCloudData = DisplayData();
        m_hasCachedCloud = false;
        m_imageCoordinateProvenance = ImageCoordinateProvenance();
        m_contentInfoLabel->clear();
        m_hasCursorPoint = false;
        updateMetaOverlay();
        updateReadoutOverlay();
        updateCanvasStatus();
        updateToggleAction();
    });
    connect(m_imageWidget, &HImageWidget::zoomChanged, this, &ViewportWidget::updateZoomLabel);
    connect(m_imageWidget, &HImageWidget::mouseMoved, this, &ViewportWidget::onCursorMoved);
    updateToolbarState();
}

void ViewportWidget::createActions() {
    // Actions are created in setupUi() and connections made there
}

void ViewportWidget::setupCanvasOverlays() {
    if (!m_imageWidget) {
        return;
    }
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();

    // ---- 浮动工具条 .vp-tools：从标题栏横排搬到画布右上角 ----
    m_toolbar->setParent(this);
    m_toolbar->setObjectName(QStringLiteral("ViewportToolBar"));
    m_toolbar->setIconSize(QSize(18, 18));
    m_toolbar->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_toolbar->setMovable(false);
    m_toolbar->setFloatable(false);
    m_toolbar->adjustSize();
    m_toolbar->show();

    // ---- CAM 元信息 .vp-meta：左上角两行富文本 ----
    // 用单个 QLabel 承载两行：嵌套 layout 的浮层在未显示时 sizeHint 会塌成空块，
    // 单 QLabel 的 sizeHint 只取决于文本，尺寸天然可靠。
    m_viewportMeta = new QLabel(this);
    m_viewportMeta->setObjectName(QStringLiteral("ViewportMetaOverlay"));
    m_viewportMeta->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    m_viewportMeta->setTextFormat(Qt::RichText);
    m_viewportMeta->setAlignment(Qt::AlignLeft | Qt::AlignTop);

    // ---- 读数条 .vp-read：左下角 ----
    m_viewportReadout = new QWidget(this);
    m_viewportReadout->setObjectName(QStringLiteral("ViewportReadoutOverlay"));
    m_viewportReadout->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    QHBoxLayout* readoutLayout = new QHBoxLayout(m_viewportReadout);
    readoutLayout->setContentsMargins(9, 5, 9, 5);
    readoutLayout->setSpacing(10);
    readoutLayout->setSizeConstraint(QLayout::SetFixedSize);
    m_readoutValueLabel = new QLabel(m_viewportReadout);
    m_readoutValueLabel->setObjectName(QStringLiteral("ViewportReadoutValue"));
    m_readoutVerdictLabel = new QLabel(m_viewportReadout);
    m_readoutVerdictLabel->setObjectName(QStringLiteral("ViewportReadoutVerdict"));
    m_readoutVerdictLabel->hide();
    readoutLayout->addWidget(m_readoutValueLabel);
    readoutLayout->addWidget(m_readoutVerdictLabel);
    m_viewportReadout->hide(); // 没有真实测量结果时不占位

    // ---- 底部状态条 .vp-status ----
    m_viewportStatus = new QWidget(this);
    m_viewportStatus->setObjectName(QStringLiteral("ViewportStatusBar"));
    m_viewportStatus->setFixedHeight(27);
    QHBoxLayout* statusLayout = new QHBoxLayout(m_viewportStatus);
    statusLayout->setContentsMargins(12, 0, 12, 0);
    statusLayout->setSpacing(16);
    m_statusZoomLabel = new QLabel(m_viewportStatus);
    m_statusCursorLabel = new QLabel(m_viewportStatus);
    m_statusGrayLabel = new QLabel(m_viewportStatus);
    m_statusFpsLabel = new QLabel(m_viewportStatus);
    QLabel* statusItems[] = {m_statusZoomLabel, m_statusCursorLabel, m_statusGrayLabel, m_statusFpsLabel};
    for (QLabel* label : statusItems) {
        label->setObjectName(QStringLiteral("ViewportStatusItem"));
        label->setFont(QFont(ThemeManager::monoFamily(), qMax(10, metrics.baseFontSize - 2)));
    }
    statusLayout->addWidget(m_statusZoomLabel);
    statusLayout->addWidget(m_statusCursorLabel);
    statusLayout->addWidget(m_statusGrayLabel);
    statusLayout->addStretch();
    statusLayout->addWidget(m_statusFpsLabel);
    if (QVBoxLayout* mainLayout = qobject_cast<QVBoxLayout*>(layout())) {
        mainLayout->addWidget(m_viewportStatus);
        mainLayout->setStretch(2, 0);
    }

    m_imageWidget->installEventFilter(this);

    updateMetaOverlay();
    updateCanvasStatus();
    layoutCanvasOverlays();
}

void ViewportWidget::layoutCanvasOverlays() {
    if (!m_imageWidget) {
        return;
    }
    // 画布区域取「当前可见的内容控件」的几何：2D 时是图像控件，3D 时是渲染器。
    // 浮层本身挂在视口下而不是图像控件下 —— 3D 模式会隐藏图像控件，
    // 挂在其下会连浮动条/读数一起消失。
    QRect area = rect();
    if (m_imageWidget && m_imageWidget->isVisible()) {
        area = m_imageWidget->geometry();
    } else if (m_3dContent && m_3dContent->isVisible()) {
        area = m_3dContent->geometry();
    }
    const int edge = 12;

    if (m_toolbar && m_toolbar->isVisible()) {
        // 宽度不能只认 sizeHint：浮条里的缩放标签有 minimumWidth，
        // sizeHint 偏小时会把标签压成几条横线。取两者的较大值再按画布宽度收敛。
        const QSize hint = m_toolbar->sizeHint();
        const int needWidth = qMax(hint.width(), m_toolbar->minimumSizeHint().width());
        const int width = qMin(needWidth, qMax(1, area.width() - 2 * edge));
        m_toolbar->setGeometry(area.right() - edge - width + 1, area.top() + edge, width, hint.height());
        m_toolbar->raise();
    }
    // 浮层用 sizeHint 定尺寸：adjustSize() 在 layout 尚未 activate 时会得到 0 尺寸，
    // 表现为画布左上角只剩一个空色块。
    if (m_viewportMeta) {
        // 尺寸由 SetFixedSize 布局约束维护，这里只摆位置。
        m_viewportMeta->move(area.left() + 16, area.top() + 14);
        m_viewportMeta->raise();
    }
    if (m_viewportReadout && m_viewportReadout->isVisible()) {
        m_viewportReadout->move(area.left() + 16, area.bottom() - 14 - m_viewportReadout->height() + 1);
        m_viewportReadout->raise();
    }
}

void ViewportWidget::resizeEvent(QResizeEvent* event) {
    QFrame::resizeEvent(event);
    // 先把布局跑到稳态，再按最终几何摆浮层；否则读到的是上一轮的尺寸。
    if (QLayout* mainLayout = layout()) {
        mainLayout->activate();
    }
    layoutCanvasOverlays();
}

void ViewportWidget::showEvent(QShowEvent* event) {
    QFrame::showEvent(event);
    if (QLayout* mainLayout = layout()) {
        mainLayout->activate();
    }
    layoutCanvasOverlays();
}

bool ViewportWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_imageWidget && event->type() == QEvent::Resize) {
        layoutCanvasOverlays();
    }
    if (watched == m_imageWidget && event->type() == QEvent::Show) {
        layoutCanvasOverlays();
    }
    return QFrame::eventFilter(watched, event);
}

void ViewportWidget::updateMetaOverlay() {
    if (!m_viewportMeta) {
        return;
    }
    // 颜色写在 HTML 里：富文本默认取 widget palette，QSS 的 color 在这条路径上不参与
    // 富文本上色，浅色主题下会退化成深字压深底。token 仍取恒深的 canvas 一组。
    const ThemeTokens canvasTokens = ThemeManager::tokens(true);
    const QString cameraName = m_title.toHtmlEscaped();
    QString sizeText = tr("无图像");
    if (m_imageWidget && m_imageWidget->hasImage()) {
        sizeText = QStringLiteral("%1 × %2").arg(m_imageWidget->imageWidth()).arg(m_imageWidget->imageHeight());
    }
    m_viewportMeta->setText(QStringLiteral("<span style=\"color:%1\"><b>%2</b></span><br>"
                                           "<span style=\"color:%3\">%4</span>")
                                .arg(canvasTokens.text1, cameraName, canvasTokens.text2, sizeText));
    m_viewportMeta->adjustSize();
}

void ViewportWidget::updateReadoutOverlay() {
    if (!m_viewportReadout || !m_readoutValueLabel) {
        return;
    }
    // 读数只取画面上真实存在的测量标注，绝不按设计稿示例值编造数字。
    QString label;
    if (m_imageWidget) {
        const QList<MeasurementOverlayLine> lines = m_imageWidget->measurementLines();
        for (const MeasurementOverlayLine& line : lines) {
            if (!line.label.trimmed().isEmpty()) {
                label = line.label.trimmed();
                break;
            }
        }
    }
    if (label.isEmpty()) {
        m_viewportReadout->hide();
    } else {
        m_readoutValueLabel->setText(label);
        m_viewportReadout->show();
    }
    layoutCanvasOverlays();
}

void ViewportWidget::setReadoutVerdict(const QString& text, bool ok) {
    if (!m_readoutVerdictLabel || !m_viewportReadout) {
        return;
    }
    if (text.isEmpty()) {
        m_readoutVerdictLabel->clear();
        m_readoutVerdictLabel->hide();
        return;
    }
    const ThemeTokens canvasTokens = ThemeManager::tokens(true);
    const QString fg = ok ? canvasTokens.green : canvasTokens.red;
    m_readoutVerdictLabel->setText(text);
    m_readoutVerdictLabel->setStyleSheet(
        QStringLiteral("color: %1; border: 1px solid %1; border-radius: %2px; padding: 1px 7px; font-size: 11px;")
            .arg(fg, QString::number(ThemeManager::layoutMetrics().badgeRadius)));
    m_readoutVerdictLabel->show();
    m_viewportReadout->show();
    layoutCanvasOverlays();
}

void ViewportWidget::updateFrameRate() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_fpsWindowStartMs <= 0) {
        m_fpsWindowStartMs = now;
        m_fpsWindowFrames = 0;
        return;
    }
    ++m_fpsWindowFrames;
    const qint64 elapsed = now - m_fpsWindowStartMs;
    if (elapsed >= 1000) {
        m_currentFps = static_cast<double>(m_fpsWindowFrames) * 1000.0 / static_cast<double>(elapsed);
        m_fpsWindowStartMs = now;
        m_fpsWindowFrames = 0;
    }
    updateCanvasStatus();
}

void ViewportWidget::updateCanvasStatus() {
    if (!m_statusZoomLabel) {
        return;
    }
    const double zoom = m_imageWidget ? m_imageWidget->zoom() : 1.0;
    m_statusZoomLabel->setText(tr("缩放 %1%").arg(qRound(zoom * 100.0)));

    if (m_hasCursorPoint) {
        m_statusCursorLabel->setText(
            QStringLiteral("X %1  Y %2").arg(qRound(m_lastImagePoint.x())).arg(qRound(m_lastImagePoint.y())));
    } else {
        m_statusCursorLabel->setText(QStringLiteral("X —  Y —"));
    }

    bool grayShown = false;
    if (m_hasCursorPoint && m_imageWidget && m_imageWidget->hasImage()) {
        const QImage image = m_imageWidget->currentImage();
        const int x = qRound(m_lastImagePoint.x());
        const int y = qRound(m_lastImagePoint.y());
        if (x >= 0 && y >= 0 && x < image.width() && y < image.height()) {
            const QColor pixel = image.pixelColor(x, y);
            const int gray = image.isGrayscale() ? pixel.red() : qGray(pixel.rgb());
            m_statusGrayLabel->setText(tr("灰度 %1").arg(gray));
            grayShown = true;
        }
    }
    if (!grayShown) {
        m_statusGrayLabel->setText(tr("灰度 —"));
    }

    m_statusFpsLabel->setText(tr("帧率 %1 fps").arg(QString::number(m_currentFps, 'f', 1)));
}

void ViewportWidget::onCursorMoved(const QPointF& imagePoint) {
    m_lastImagePoint = imagePoint;
    m_hasCursorPoint = true;
    updateCanvasStatus();
}

void ViewportWidget::setTitle(const QString& title) {
    if (m_title != title) {
        m_title = title;
        m_titleBar->setText(title);
        updateMetaOverlay();
        emit titleChanged(m_viewportId, title);
    }
}

void ViewportWidget::advanceContentGeneration() {
    ++m_contentGeneration;
    emit contentGenerationChanged(m_contentGeneration);
}

void ViewportWidget::displayData(const DisplayData& data, bool preserveView) {
    if (data.pointCloudData() && !data.pointCloudData()->isEmpty()) {
        advanceContentGeneration();
        m_cachedImage = QImage();
        m_hasCachedImage = false;
        m_imageCoordinateProvenance = ImageCoordinateProvenance();
        m_cachedCloudData = data;
        m_hasCachedCloud = true;
        switchTo3D();
        if (m_3dContent) {
            m_3dContent->displayData(data);
        }
        m_contentInfoLabel->setText(tr("%1 点").arg(data.pointCloudData()->size()));
        QString dsName = data.metadata().value("dataSourceName").toString();
        if (!dsName.isEmpty()) {
            setTitle(dsName);
        }
    } else if (data.imageData()) {
        advanceContentGeneration();
        m_cachedCloudData = DisplayData();
        m_hasCachedCloud = false;
        m_cachedImage = data.imageData()->toQImage();
        m_hasCachedImage = true;
        m_imageCoordinateProvenance = data.imageData()->coordinateProvenance();
        switchTo2D();
        setImageWidgetImage(m_cachedImage, preserveView);
        m_contentInfoLabel->setText(tr("%1 × %2").arg(m_cachedImage.width()).arg(m_cachedImage.height()));
        emit imageDisplayed();
        QString dsName = data.metadata().value("dataSourceName").toString();
        if (!dsName.isEmpty()) {
            setTitle(dsName);
        }
    }
    updateToggleAction();
}

QImage ViewportWidget::currentImage() const {
    if (m_hasCachedImage)
        return m_cachedImage;
    return m_imageWidget ? m_imageWidget->currentImage() : QImage();
}

void ViewportWidget::displayImage(const QImage& image, bool preserveView) {
    advanceContentGeneration();
    m_cachedCloudData = DisplayData();
    m_hasCachedCloud = false;
    m_cachedImage = image;
    m_hasCachedImage = true;
    m_imageCoordinateProvenance = newImageCoordinateSource(image.size());
    switchTo2D();
    setImageWidgetImage(image, preserveView);
    m_contentInfoLabel->setText(tr("%1 × %2").arg(image.width()).arg(image.height()));
    emit imageDisplayed();
    updateToggleAction();
}

void ViewportWidget::setDualData(const QImage& image, const DisplayData& cloudData, DisplayMode initialMode,
                                 bool preserveView) {
    advanceContentGeneration();
    m_cachedImage = image;
    m_hasCachedImage = true;
    m_imageCoordinateProvenance = newImageCoordinateSource(image.size());
    m_cachedCloudData = cloudData;
    m_hasCachedCloud = true;
    if (initialMode == DisplayMode::Auto2D) {
        switchTo2D();
        setImageWidgetImage(image, preserveView);
        m_contentInfoLabel->setText(tr("%1 × %2").arg(image.width()).arg(image.height()));
        emit imageDisplayed();
    } else {
        switchTo3D();
        if (m_3dContent) {
            m_3dContent->displayData(cloudData);
        }
        if (cloudData.pointCloudData()) {
            m_contentInfoLabel->setText(tr("%1 点").arg(cloudData.pointCloudData()->size()));
        }
    }
    QString dsName = cloudData.metadata().value("dataSourceName").toString();
    if (!dsName.isEmpty()) {
        setTitle(dsName);
    }
    updateToggleAction();
}

void ViewportWidget::onToggleView() {
    setDisplayMode(m_displayMode == DisplayMode::Auto3D ? DisplayMode::Auto2D : DisplayMode::Auto3D);
}

bool ViewportWidget::setDisplayMode(DisplayMode mode) {
    if (mode == m_displayMode)
        return mode == DisplayMode::Auto2D ? hasCachedImage() : hasCachedPointCloud();
    if (!hasCachedImage() || !hasCachedPointCloud())
        return false;

    advanceContentGeneration();

    if (mode == DisplayMode::Auto2D) {
        switchTo2D();
        setImageWidgetImage(m_cachedImage);
        emit imageDisplayed();
    } else {
        switchTo3D();
        if (m_3dContent)
            m_3dContent->displayData(m_cachedCloudData);
    }
    updateToggleAction();
    return true;
}

void ViewportWidget::updateToggleAction() {
    if (m_toggleViewAction) {
        const bool canToggle = hasCachedImage() && hasCachedPointCloud();
        m_toggleViewAction->setVisible(hasCachedImage() || hasCachedPointCloud());
        m_toggleViewAction->setEnabled(canToggle);
        if (m_displayMode == DisplayMode::Auto3D) {
            m_toggleViewAction->setText(QStringLiteral("2D"));
            m_toggleViewAction->setToolTip(canToggle ? QStringLiteral("切换到 2D 视图")
                                                     : QStringLiteral("切换到 2D 需要同时有 2D 图像和 3D 点云"));
        } else {
            m_toggleViewAction->setText(QStringLiteral("3D"));
            m_toggleViewAction->setToolTip(canToggle ? QStringLiteral("切换到 3D 视图")
                                                     : QStringLiteral("切换到 3D 需要同时有 2D 图像和 3D 点云"));
        }
    }
    updateToolbarState();
}

void ViewportWidget::clearDisplay() {
    advanceContentGeneration();
    if (m_3dContent) {
        m_3dContent->clearDisplay();
    }
    clearImageWidget();
    m_cachedImage = QImage();
    m_cachedCloudData = DisplayData();
    m_hasCachedImage = false;
    m_hasCachedCloud = false;
    m_imageCoordinateProvenance = ImageCoordinateProvenance();
    m_contentInfoLabel->clear();
    updateZoomLabel(1.0);
    updateToggleAction();
}

void ViewportWidget::setImageWidgetImage(const QImage& image, bool preserveView) {
    const QScopedValueRollback<bool> guard(m_synchronizingImageWidget, true);
    m_imageWidget->setImage(image, m_imageCoordinateProvenance, preserveView);
}

void ViewportWidget::clearImageWidget() {
    const QScopedValueRollback<bool> guard(m_synchronizingImageWidget, true);
    m_imageWidget->clearImage();
}

void ViewportWidget::ensure3DContent() {
    if (m_3dContent)
        return;

    m_3dContent = new Viewport3DContent(this);
    m_3dContent->setRenderMode(static_cast<ColorMode>(m_renderMode));
    m_3dContent->setPointSize(static_cast<float>(m_pointSizeSpinBox->value()));
    m_3dContent->applyTheme(m_isDarkTheme);
    m_3dContent->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    m_3dContent->setMinimumSize(100, 100);

    connect(m_3dContent, &Viewport3DContent::point3DClicked, this, &ViewportWidget::point3DClicked);
    connect(m_3dContent, &Viewport3DContent::point3DWorldClicked, this, &ViewportWidget::point3DWorldClicked);

    // 高: 通知外部安装事件过滤器
    emit contentWidgetCreated(m_3dContent);

    // Keep both renderers in the layout; hidden widgets do not consume layout space.
    // 3D 渲染器必须与 2D 图像处在同一个布局里（视口外层布局），否则会与图像并列，
    // 尺寸被挤成 0；插到图像原来的位置以保持图像/3D 的上下顺序不变。
    QVBoxLayout* viewportLayout = qobject_cast<QVBoxLayout*>(layout());
    if (viewportLayout && m_imageWidget) {
        int index = viewportLayout->indexOf(m_imageWidget);
        if (index >= 0) {
            m_imageWidget->hide();
            viewportLayout->insertWidget(index, m_3dContent, 1);
            m_3dContent->show();
            // 3D 控件晚于浮层创建，必须重新抬升浮层，否则浮条/读数会被 3D 画面盖住。
            layoutCanvasOverlays();
        }
    }
}

void ViewportWidget::switchTo2D() {
    if (m_displayMode == DisplayMode::Auto2D && m_imageWidget->isVisible()) {
        return; // Already in 2D mode
    }

    m_displayMode = DisplayMode::Auto2D;

    if (m_3dContent) {
        m_3dContent->hide();
    }
    m_imageWidget->show();
    if (!m_cachedImage.isNull()) {
        m_contentInfoLabel->setText(tr("%1 × %2").arg(m_cachedImage.width()).arg(m_cachedImage.height()));
    }

    updateToolbarState();
}

void ViewportWidget::switchTo3D() {
    if (m_displayMode == DisplayMode::Auto3D && m_3dContent && m_3dContent->isVisible()) {
        return; // Already in 3D mode
    }

    ensure3DContent();

    m_displayMode = DisplayMode::Auto3D;

    // Switch content
    m_imageWidget->hide();
    if (m_3dContent) {
        m_3dContent->show();
    }
    if (m_cachedCloudData.pointCloudData()) {
        m_contentInfoLabel->setText(tr("%1 点").arg(m_cachedCloudData.pointCloudData()->size()));
    }

    updateToolbarState();
}

void ViewportWidget::updateToolbarState() {
    const bool imageMode = m_displayMode == DisplayMode::Auto2D;
    const bool cloudMode = m_displayMode == DisplayMode::Auto3D && m_hasCachedCloud;
    const bool canZoom = imageMode && m_hasCachedImage;

    m_zoomOutAction->setVisible(imageMode);
    m_zoomInAction->setVisible(imageMode);
    m_fitWindowAction->setVisible(imageMode);
    m_actualSizeAction->setVisible(imageMode);
    m_zoomLabelAction->setVisible(imageMode);
    m_pointSizeAction->setVisible(cloudMode);

    m_zoomOutAction->setEnabled(canZoom);
    m_zoomInAction->setEnabled(canZoom);
    m_fitWindowAction->setEnabled(canZoom);
    m_actualSizeAction->setEnabled(canZoom);
    m_contentSeparatorAction->setVisible(imageMode || cloudMode || m_toggleViewAction->isVisible());
    m_snapshotAction->setEnabled(m_hasCachedImage || m_hasCachedCloud);
    // 浮层工具条的按钮会随 2D/3D 增删，宽度变了要重新贴合画布右上角。
    layoutCanvasOverlays();
}

void ViewportWidget::zoomIn() {
    if (m_displayMode == DisplayMode::Auto3D)
        return;
    double currentZoom = m_imageWidget->zoom();
    m_imageWidget->setZoom(currentZoom * 1.25);
}

void ViewportWidget::zoomOut() {
    if (m_displayMode == DisplayMode::Auto3D)
        return;
    double currentZoom = m_imageWidget->zoom();
    m_imageWidget->setZoom(currentZoom / 1.25);
}

void ViewportWidget::fitToWindow() {
    if (m_displayMode == DisplayMode::Auto3D)
        return;
    m_imageWidget->fitToWindow();
}

void ViewportWidget::actualSize() {
    if (m_displayMode == DisplayMode::Auto3D)
        return;
    m_imageWidget->actualSize();
}

void ViewportWidget::onCloseClicked() {
    emit viewportClosed(m_viewportId);
}

void ViewportWidget::onZoomIn() {
    zoomIn();
}

void ViewportWidget::onZoomOut() {
    zoomOut();
}

void ViewportWidget::onFitWindow() {
    fitToWindow();
}

void ViewportWidget::onActualSize() {
    actualSize();
}

void ViewportWidget::updateZoomLabel(double factor) {
    m_zoomLabel->setText(tr("%1%").arg(qRound(factor * 100.0)));
    updateCanvasStatus();
}

void ViewportWidget::onSaveSnapshot() {
    saveSnapshotForUser({}, true, {}, {}, true);
}

QJsonObject
ViewportWidget::saveSnapshotForUser(const std::function<QImage()>& framebufferCaptureOverride, bool showFailureDialogs,
                                    const std::function<QString()>& savePathProvider,
                                    const std::function<bool(const QString&)>& overwriteConfirmationProvider,
                                    bool fallbackToImageWhenFramebufferUnavailable) {
    QImage snapshot;
    if (m_displayMode == DisplayMode::Auto3D) {
        if (framebufferCaptureOverride)
            snapshot = framebufferCaptureOverride();
        else if (m_3dContent && m_3dContent->isValid())
            snapshot = m_3dContent->grabFramebuffer();
        if (snapshot.isNull() && fallbackToImageWhenFramebufferUnavailable && m_imageWidget &&
            m_imageWidget->hasImage())
            snapshot = m_imageWidget->grab().toImage();
    } else if (m_imageWidget && m_imageWidget->hasImage()) {
        snapshot = m_imageWidget->grab().toImage();
    }
    if (snapshot.isNull()) {
        if (showFailureDialogs)
            QMessageBox::information(this, tr("保存快照"), tr("当前视口没有可保存的内容"));
        return {{QStringLiteral("error"), QStringLiteral("The viewport has no capturable content")},
                {QStringLiteral("errorCode"), QStringLiteral("NO_SNAPSHOT")},
                {QStringLiteral("retryable"), false}};
    }

    const QString picturesDir = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    const QString defaultPath =
        QDir(picturesDir)
            .filePath(QStringLiteral("DeepLux_%1.png").arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss")));
    QString filePath;
    if (savePathProvider) {
        filePath = savePathProvider();
    } else {
        QFileDialog dialog(this, tr("保存视图快照"), defaultPath, tr("PNG 图像 (*.png)"));
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        // Let QFileDialog keep its native overwrite prompt, and apply the PNG suffix before that check.
        dialog.setDefaultSuffix(QStringLiteral("png"));
        dialog.setWindowModality(Qt::ApplicationModal);
        QEventLoop dialogLoop;
        connect(&dialog, &QDialog::finished, &dialogLoop, &QEventLoop::quit);
        dialog.open();
        dialogLoop.exec();
        if (dialog.result() == QDialog::Accepted && !dialog.selectedFiles().isEmpty())
            filePath = dialog.selectedFiles().first();
    }
    if (filePath.isEmpty())
        return {{QStringLiteral("status"), QStringLiteral("cancelled")}, {QStringLiteral("userActionRequired"), false}};
    if (!filePath.endsWith(QStringLiteral(".png"), Qt::CaseInsensitive)) {
        filePath += QStringLiteral(".png");
    }
    const bool finalTargetExists = QFileInfo::exists(filePath);
    // Production QFileDialog has already obtained explicit overwrite approval for this suffixed path.
    // The injectable path seam mirrors that decision so the exact post-suffix target can be tested.
    if (savePathProvider && finalTargetExists) {
        const bool overwrite =
            overwriteConfirmationProvider
                ? overwriteConfirmationProvider(filePath)
                : QMessageBox::question(this, tr("覆盖文件"), tr("文件已存在，是否覆盖？\n%1").arg(filePath),
                                        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
        if (!overwrite)
            return {{QStringLiteral("status"), QStringLiteral("cancelled")},
                    {QStringLiteral("userActionRequired"), false}};
    }
    if (!snapshot.save(filePath, "PNG")) {
        if (showFailureDialogs)
            QMessageBox::warning(this, tr("保存视图快照"), tr("无法保存到：%1").arg(filePath));
        return {{QStringLiteral("error"), QStringLiteral("Could not save the viewport snapshot")},
                {QStringLiteral("errorCode"), QStringLiteral("SAVE_FAILED")},
                {QStringLiteral("retryable"), false}};
    }
    return {{QStringLiteral("status"), QStringLiteral("saved")}, {QStringLiteral("userActionRequired"), false}};
}

void ViewportWidget::setRenderMode(int mode) {
    if (mode < static_cast<int>(ColorMode::Uniform) || mode > static_cast<int>(ColorMode::BlinnPhong))
        return;
    m_renderMode = mode;
    if (m_3dContent)
        m_3dContent->setRenderMode(static_cast<ColorMode>(mode));
}

int ViewportWidget::renderMode() const {
    return m_renderMode;
}

void ViewportWidget::setPickMode(bool enabled) {
    if (m_3dContent) {
        m_3dContent->setPickMode(enabled);
    }
}

void ViewportWidget::applyTheme(bool isDark) {
    m_isDarkTheme = isDark;
    const QColor toolColor = isDark ? QColor("#D1D5DB") : QColor("#4B5563");
    m_zoomOutAction->setIcon(AppIconProvider::icon(AppIconProvider::Icon::ZoomOut, 18, toolColor));
    m_zoomInAction->setIcon(AppIconProvider::icon(AppIconProvider::Icon::ZoomIn, 18, toolColor));
    m_fitWindowAction->setIcon(AppIconProvider::icon(AppIconProvider::Icon::FitWindow, 18, toolColor));
    m_actualSizeAction->setIcon(AppIconProvider::icon(AppIconProvider::Icon::ActualSize, 18, toolColor));
    m_closeAction->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Close, 18, toolColor));

    const ThemeTokens tokens = ThemeManager::tokens(isDark);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    // 画布两主题恒深，所以画布上的浮层配色固定取深色 token，浅色主题下也不会变白。
    const ThemeTokens canvasTokens = ThemeManager::tokens(true);
    const QString borderWidth = QString::number(metrics.borderWidth);
    const QString controlRadius = QString::number(metrics.controlRadius);

    // 设计稿 v2.5：画布两主题恒深 #12151a，浮条/读数不随浅色主题变白。
    QPalette imagePalette = m_imageWidget->palette();
    imagePalette.setColor(QPalette::Window, QColor(tokens.canvas));
    m_imageWidget->setPalette(imagePalette);

    QString viewportStyle =
        QString("ViewportWidget { background-color: %1; border: none; }"
                "QWidget#ViewportTitleBar { background-color: %2; border: none; border-bottom: %3px solid %4; }")
            .arg(tokens.canvas, tokens.panel, borderWidth, tokens.borderSoft);
    // 浮层：设计稿 .vp-meta / .vp-read 用 --r-ctrl（6px），.vp-tools 用 --r-panel（8px）。
    viewportStyle +=
        QString("QWidget#ViewportMetaOverlay, QWidget#ViewportReadoutOverlay { "
                "background-color: %1; border: 1px solid %2; border-radius: %3px; }"
                "QToolBar#ViewportToolBar { background-color: %1; border: 1px solid %2; border-radius: %4px; "
                "padding: 2px; spacing: 2px; }"
                "QToolBar#ViewportToolBar::separator { background-color: %2; width: 1px; margin: 5px 3px; }")
            .arg(canvasTokens.toolOverlayBg, canvasTokens.border, controlRadius, QString::number(metrics.panelRadius));
    viewportStyle += QString("QLabel#ViewportMetaOverlay { color: %3; font-family: %2; font-size: 11px; "
                             "padding: 5px 10px; }"
                             "QLabel#ViewportReadoutValue { color: %1; font-family: %2; font-size: 12px; "
                             "background: transparent; }")
                         .arg(canvasTokens.text1, ThemeManager::monoFamily(), canvasTokens.text2);
    // 缩放标签直接给局部样式表：浮层现在是图像控件的子控件，图像控件自己也有样式表，
    // 全局/祖先规则在这条链上优先级不稳定，实测浅色主题下会退回深字压深底。
    if (m_zoomLabel) {
        m_zoomLabel->setStyleSheet(
            QString("color: %1; background: transparent; border: none; min-width: 40px;").arg(canvasTokens.text1));
    }
    viewportStyle += QString("QWidget#ViewportStatusBar { background-color: %1; border-top: 1px solid %2; }"
                             "QLabel#ViewportStatusItem { color: %3; background: transparent; }")
                         .arg(tokens.panel, tokens.borderSoft, tokens.text2);
    setStyleSheet(viewportStyle);
    m_titleBar->setStyleSheet(QString("QLabel { color: %1; font-size: %2px; font-weight: 600; "
                                      "background-color: transparent; }")
                                  .arg(tokens.text1, QString::number(metrics.headerFontSize)));
    m_imageWidget->setStyleSheet(QString("background-color: %1; border: none;").arg(tokens.canvas));

    if (m_3dContent) {
        m_3dContent->applyTheme(isDark);
    }
    m_pointSizeSpinBox->setFixedSize(60, 28);
}

} // namespace DeepLux
