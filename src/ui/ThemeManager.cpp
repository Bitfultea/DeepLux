#include "ThemeManager.h"

namespace DeepLux {

LayoutMetrics ThemeManager::layoutMetrics() {
    return LayoutMetrics{};
}

ThemeTokens ThemeManager::tokens(bool isDark) {
    ThemeTokens t;
    if (isDark) {
        t.page = QStringLiteral("#0b0d11");
        t.workspace = QStringLiteral("#14161b");
        t.panel = QStringLiteral("#1a1e25");
        t.raised = QStringLiteral("#232936");
        t.hover = QStringLiteral("#2a313e");
        t.active = QStringLiteral("#323b4a");
        t.border = QStringLiteral("#2d3542");
        t.borderSoft = QStringLiteral("#252c37");
        t.text1 = QStringLiteral("#e8ebf1");
        t.text2 = QStringLiteral("#9aa4b3");
        t.text3 = QStringLiteral("#6f7887");
        t.accent = QStringLiteral("#6ea8fe");
        t.accentDim = QStringLiteral("rgba(110,168,254,.14)");
        t.accentBorder = QStringLiteral("rgba(110,168,254,.45)");
        t.amber = QStringLiteral("#e6a844");
        t.amberBorder = QStringLiteral("rgba(230,168,68,.32)");
        t.green = QStringLiteral("#46b585");
        t.greenDim = QStringLiteral("rgba(70,181,133,.14)");
        t.greenBorder = QStringLiteral("rgba(70,181,133,.35)");
        t.red = QStringLiteral("#e06c75");
        t.redDim = QStringLiteral("rgba(224,108,117,.13)");
        t.warn = QStringLiteral("#d9a13b");
        t.warnDim = QStringLiteral("rgba(217,161,59,.14)");
        t.runBtnBg = QStringLiteral("#46b585");
        t.runBtnFg = QStringLiteral("#0c1512");
        t.runBtnHover = QStringLiteral("#54c795");
        t.track = QStringLiteral("#333b48");
        t.brandFrom = QStringLiteral("#33405a");
        t.brandTo = QStringLiteral("#1a2233");
        t.brandBorder = QStringLiteral("#3a4a6b");
        t.brandFg = QStringLiteral("#cfe0ff");
        t.focusRing = QStringLiteral("#263143");
        t.toolOverlayBg = QStringLiteral("rgba(24,28,35,.92)");
        t.toolOverlayFg = QStringLiteral("#9aa4b3");
    } else {
        t.page = QStringLiteral("#eef1f6");
        t.workspace = QStringLiteral("#e4e9f0");
        t.panel = QStringLiteral("#ffffff");
        t.raised = QStringLiteral("#f3f6fa");
        t.hover = QStringLiteral("#edf2f8");
        t.active = QStringLiteral("#e2eaf4");
        t.border = QStringLiteral("#dce3ec");
        t.borderSoft = QStringLiteral("#e7edf3");
        t.text1 = QStringLiteral("#1f2733");
        t.text2 = QStringLiteral("#55606f");
        t.text3 = QStringLiteral("#7b8493");
        t.accent = QStringLiteral("#2f6fd6");
        t.accentDim = QStringLiteral("rgba(47,111,214,.10)");
        t.accentBorder = QStringLiteral("rgba(47,111,214,.45)");
        t.amber = QStringLiteral("#b57708");
        t.amberBorder = QStringLiteral("rgba(181,119,8,.35)");
        t.green = QStringLiteral("#157a52");
        t.greenDim = QStringLiteral("rgba(21,122,82,.10)");
        t.greenBorder = QStringLiteral("rgba(21,122,82,.32)");
        t.red = QStringLiteral("#c8484f");
        t.redDim = QStringLiteral("rgba(200,72,79,.10)");
        t.warn = QStringLiteral("#a06a00");
        t.warnDim = QStringLiteral("rgba(160,106,0,.12)");
        t.runBtnBg = QStringLiteral("#157a52");
        t.runBtnFg = QStringLiteral("#ffffff");
        t.runBtnHover = QStringLiteral("#1b9163");
        t.track = QStringLiteral("#d6dde8");
        t.brandFrom = QStringLiteral("#e9eefb");
        t.brandTo = QStringLiteral("#dde6f6");
        t.brandBorder = QStringLiteral("#c9d8f2");
        t.brandFg = QStringLiteral("#2f4d86");
        t.focusRing = QStringLiteral("#eaf0fb");
        t.toolOverlayBg = QStringLiteral("rgba(24,28,35,.92)");
        t.toolOverlayFg = QStringLiteral("#9aa4b3");
    }
    // 设计稿明确：图像画布两主题恒深，保护图像判读。
    t.canvas = QStringLiteral("#12151a");
    return t;
}

QString ThemeManager::sansFamily() {
    return QStringLiteral("\"IBM Plex Sans\",\"Noto Sans CJK SC\",\"PingFang SC\",\"Microsoft YaHei\",sans-serif");
}

QString ThemeManager::monoFamily() {
    return QStringLiteral("\"IBM Plex Mono\",\"SF Mono\",\"JetBrains Mono\",Consolas,monospace");
}

namespace {

/// 辅助函数：将整数转字符串并附加 "px"
inline QString px(int v) {
    return QString::number(v) + "px";
}

/// 构建深/浅色主题的通用样式块（不含 ModuleInspector 专用样式）
QString buildBaseStyleSheet(bool isDark, const LayoutMetrics& m) {
    // 通用尺寸常量
    const QString baseFont = px(m.baseFontSize);
    const QString headerFont = px(m.headerFontSize);
    const QString borderW = px(m.borderWidth);
    const QString splitterW = px(m.splitterHandleWidth);
    const QString baseSpacing = px(m.baseSpacing);
    const QString toolbarContentHeight = px(m.toolbarHeight - m.borderWidth);

    // 深色 / 浅色色组
    QString mainWindowBg, splitterBg;
    QString dockBg, dockTitleBg, dockTitleFg, dockTitleBorder, dockTitleHover;
    QString treeBg, treeFg, treeHover;
    QString tableBg, tableFg, tableItemBorder;
    QString headerBg, headerFg;
    QString scrollBg, scrollHandle, scrollHandleHover;
    QString toolBarBg, toolBarBorder;
    QString toolBtnFg, toolBtnHoverBg, toolBtnHoverBorder, toolBtnCheckedBg, toolBtnCheckedBorder;
    QString menuBarBg, menuBarFg, menuBg, menuFg, menuSelBg, menuSelFg, menuBorder;
    QString statusBg, statusFg;
    QString btnBg, btnFg, btnHoverBg, btnDisabledBg, btnDisabledFg;
    QString inputBg, inputFg, inputBorder;
    QString splitterHandleMainBg;
    QString splitterHandleTopBg, splitterHandleTopLeftBorder, splitterHandleTopRightBorder;
    QString splitterHandleVerBg, splitterHandleVerTopBorder, splitterHandleVerBottomBorder;
    QString processPanelBg, processPanelRightBorder;
    QString imageDisplayBg, imageDisplayLeftBorder;
    QString logDockBorderTop;
    QString labelFg, scrollAreaBg, frameBg;
    QString dialogBg, groupBoxBorder, tableAltBg;
    QString tabPaneBg, tabBarBg;
    QString tabBarTabBg, tabBarTabFg, tabBarTabSelBg, tabBarTabHoverBg;
    QString inspectorPanelBg, inspectorHeaderBg, inspectorHeaderFg, inspectorHeaderBorder;
    QString inspectorEmptyFg;
    QString inspectorTabSelBg, inspectorTabHoverBg;

    if (isDark) {
        mainWindowBg = "#1e1e1e";
        splitterBg = "#1e1e1e";
        dockBg = "#252525";
        dockTitleBg = "#2d2d2d";
        dockTitleFg = "#ffffff";
        dockTitleBorder = "#444444";
        dockTitleHover = "#333333";
        treeBg = "#252525";
        treeFg = "#ffffff";
        treeHover = "#3a3a3a";
        tableBg = "#252525";
        tableFg = "#ffffff";
        tableItemBorder = "#333";
        headerBg = "#333333";
        headerFg = "#ffffff";
        scrollBg = "#252525";
        scrollHandle = "#555555";
        scrollHandleHover = "#666666";
        toolBarBg = "#252525";
        toolBarBorder = "#444444";
        toolBtnFg = "#ffffff";
        toolBtnHoverBg = "#3a3a3a";
        toolBtnHoverBorder = "#555555";
        toolBtnCheckedBg = "#0e7490";
        toolBtnCheckedBorder = "#06b6d4";
        menuBarBg = "#252525";
        menuBarFg = "#ffffff";
        menuBg = "#252525";
        menuFg = "#ffffff";
        menuSelBg = "#0078d7";
        menuSelFg = "#ffffff";
        menuBorder = "#333";
        statusBg = "#252525";
        statusFg = "#ffffff";
        btnBg = "#0078d7";
        btnFg = "white";
        btnHoverBg = "#1e8ad6";
        btnDisabledBg = "#555555";
        btnDisabledFg = "#999999";
        inputBg = "#333333";
        inputFg = "white";
        inputBorder = "#555";
        splitterHandleMainBg = "#1e1e1e";
        splitterHandleTopBg = "#30363d";
        splitterHandleTopLeftBorder = "#3f4750";
        splitterHandleTopRightBorder = "#252b31";
        splitterHandleVerBg = "#30363d";
        splitterHandleVerTopBorder = "#3f4750";
        splitterHandleVerBottomBorder = "#252b31";
        processPanelBg = "#252525";
        processPanelRightBorder = "#3b4148";
        imageDisplayBg = "#1e1e1e";
        imageDisplayLeftBorder = "#3b4148";
        logDockBorderTop = "#3b4148";
        labelFg = "#ffffff";
        scrollAreaBg = "#252525";
        frameBg = "transparent";
        dialogBg = "#252525";
        groupBoxBorder = "#444444";
        tableAltBg = "#2d2d2d";
        tabPaneBg = "#252525";
        tabBarBg = "#252525";
        tabBarTabBg = "#333333";
        tabBarTabFg = "#ffffff";
        tabBarTabSelBg = "#444444";
        tabBarTabHoverBg = "#3a3a3a";
        inspectorPanelBg = "#252525";
        inspectorHeaderBg = "#2d2d2d";
        inspectorHeaderFg = "#ffffff";
        inspectorHeaderBorder = "#3b4148";
        inspectorEmptyFg = "#888888";
        inspectorTabSelBg = "#444444";
        inspectorTabHoverBg = "#3a3a3a";
    } else {
        mainWindowBg = "#f5f5f5";
        splitterBg = "#f5f5f5";
        dockBg = "#ffffff";
        dockTitleBg = "#e8e8e8";
        dockTitleFg = "#212121";
        dockTitleBorder = "#cccccc";
        dockTitleHover = "#d0d0d0";
        treeBg = "#ffffff";
        treeFg = "#212121";
        treeHover = "#e5f3ff";
        tableBg = "#ffffff";
        tableFg = "#212121";
        tableItemBorder = "#eeeeee";
        headerBg = "#f0f0f0";
        headerFg = "#212121";
        scrollBg = "#f0f0f0";
        scrollHandle = "#c0c0c0";
        scrollHandleHover = "#a0a0a0";
        toolBarBg = "#f8f8f8";
        toolBarBorder = "#dddddd";
        toolBtnFg = "#212121";
        toolBtnHoverBg = "#e5f3ff";
        toolBtnHoverBorder = "#0078d7";
        toolBtnCheckedBg = "#CCEBF2";
        toolBtnCheckedBorder = "#0891B2";
        menuBarBg = "#f8f8f8";
        menuBarFg = "#212121";
        menuBg = "#ffffff";
        menuFg = "#212121";
        menuSelBg = "#0078d7";
        menuSelFg = "#ffffff";
        menuBorder = "#cccccc";
        statusBg = "#f8f8f8";
        statusFg = "#212121";
        btnBg = "#0078d7";
        btnFg = "white";
        btnHoverBg = "#1e8ad6";
        btnDisabledBg = "#cccccc";
        btnDisabledFg = "#999999";
        inputBg = "#ffffff";
        inputFg = "#212121";
        inputBorder = "#cccccc";
        splitterHandleMainBg = "#f5f5f5";
        splitterHandleTopBg = "#e4e8ed";
        splitterHandleTopLeftBorder = "#d2d8e0";
        splitterHandleTopRightBorder = "#f7f8fa";
        splitterHandleVerBg = "#e4e8ed";
        splitterHandleVerTopBorder = "#d2d8e0";
        splitterHandleVerBottomBorder = "#f7f8fa";
        processPanelBg = "#ffffff";
        processPanelRightBorder = "#dce2e8";
        imageDisplayBg = "#ffffff";
        imageDisplayLeftBorder = "#dce2e8";
        logDockBorderTop = "#dce2e8";
        labelFg = "#212121";
        scrollAreaBg = "#ffffff";
        frameBg = "transparent";
        dialogBg = "#ffffff";
        groupBoxBorder = "#cccccc";
        tableAltBg = "#f8f8f8";
        tabPaneBg = "#ffffff";
        tabBarBg = "#ffffff";
        tabBarTabBg = "#e8e8e8";
        tabBarTabFg = "#212121";
        tabBarTabSelBg = "#f5f5f5";
        tabBarTabHoverBg = "#d0d0d0";
        inspectorPanelBg = "#ffffff";
        inspectorHeaderBg = "#e8e8e8";
        inspectorHeaderFg = "#212121";
        inspectorHeaderBorder = "#dce2e8";
        inspectorEmptyFg = "#666666";
        inspectorTabSelBg = "#f5f5f5";
        inspectorTabHoverBg = "#d0d0d0";
    }

    QString s;
    s.reserve(8000);

    s +=
        QString("QMainWindow { background-color: %1; color: %2; font-size: %3; }").arg(mainWindowBg, labelFg, baseFont);
    s += QString("QWidget#MainContentWidget { background-color: %1; }").arg(mainWindowBg);
    s += QString("QSplitter#MainSplitter { background-color: %1; }").arg(splitterBg);
    s += QString("QSplitter::handle { width: %1; }").arg(splitterW);

    s += QString("QDockWidget { background-color: %1; color: %2; border: none; }").arg(dockBg, labelFg);
    s += QString("QDockWidget::title { background-color: %1; color: %2; font-weight: bold; "
                 "font-size: %3; padding: 8px 10px; border-bottom: %4 solid %5; }")
             .arg(dockTitleBg, dockTitleFg, baseFont, borderW, dockTitleBorder);
    s += QString("QDockWidget::title:hover { background-color: %1; }").arg(dockTitleHover);

    s += QString("QTreeWidget { background-color: %1; color: %2; border: none; font-size: %3; }")
             .arg(treeBg, treeFg, baseFont);
    s += "QTreeWidget::item { height: 28px; padding-left: 2px; padding-right: 2px; }";
    s += QString("QTreeWidget::item:hover { background-color: %1; }").arg(treeHover);
    // P2: 工具箱和流程树使用不同的选中色
    s += QString("QTreeWidget#ToolBoxTree::item:selected { background-color: %1; color: %2; }").arg(treeHover, treeFg);
    s += "QTreeWidget#ProcessTree::item:selected { background-color: #0078d7; }";

    s += QString("QTableWidget { background-color: %1; alternate-background-color: %2; color: %3; border: none; "
                 "gridline-color: %4; font-size: %5; }")
             .arg(tableBg, tableAltBg, tableFg, tableItemBorder, baseFont);
    s += QString("QTableWidget::item { border-bottom: %1 solid %2; }").arg(borderW, tableItemBorder);
    s += "QTableWidget::item:selected { background-color: #0078d7; }";
    s += QString("QHeaderView::section { background-color: %1; color: %2; padding: 5px; border: none; "
                 "font-size: %3; }")
             .arg(headerBg, headerFg, baseFont);
    s += QString("QTableCornerButton::section { background-color: %1; border: none; }").arg(headerBg);

    s += QString("QScrollBar:vertical { background-color: %1; width: 12px; border: none; }").arg(scrollBg);
    s += QString("QScrollBar::handle:vertical { background-color: %1; min-height: 20px; border-radius: 6px; }")
             .arg(scrollHandle);
    s += QString("QScrollBar::handle:vertical:hover { background-color: %1; }").arg(scrollHandleHover);
    s += "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }";
    s += QString("QScrollBar:horizontal { background-color: %1; height: 12px; border: none; }").arg(scrollBg);
    s += QString("QScrollBar::handle:horizontal { background-color: %1; min-width: 20px; border-radius: 6px; }")
             .arg(scrollHandle);
    s += QString("QScrollBar::handle:horizontal:hover { background-color: %1; }").arg(scrollHandleHover);
    s += "QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }";

    s += QString("QToolBar { background-color: %1; border: none; spacing: %2; padding: 0; }")
             .arg(toolBarBg, baseSpacing);
    s += QString("QToolBar#MainToolBar { min-height: %1; max-height: %1; border-bottom: %2 solid %3; "
                 "padding: 0 8px; spacing: 4px; }")
             .arg(toolbarContentHeight, borderW, toolBarBorder);
    s += QString(
             "QToolBar QToolButton { background-color: transparent; color: %1; min-height: 34px; padding: 4px 8px 2px; "
             "border: none; border-bottom: 2px solid transparent; }")
             .arg(toolBtnFg);
    s += QString("QToolBar QToolButton:hover { background-color: %1; border-bottom-color: %2; }")
             .arg(toolBtnHoverBg, toolBtnHoverBorder);
    s += QString("QToolBar QToolButton:pressed { background-color: %1; border-bottom-color: %2; }")
             .arg(toolBtnCheckedBg, toolBtnCheckedBorder);
    s += QString("QToolBar QToolButton:checked { background-color: %1; color: #ffffff; border-bottom-color: %2; }")
             .arg(toolBtnCheckedBg, toolBtnCheckedBorder);
    s += QString("QToolBar#ViewportToolBar { background-color: transparent; border: none; spacing: 2px; padding: 0; }");
    s += QString("QToolBar#ViewportToolBar QToolButton { min-width: %1; max-width: %1; min-height: %1; "
                 "max-height: %1; padding: 0; }")
             .arg(px(m.compactIconButtonSize));
    s += QString("QLabel#ViewportZoomLabel { min-height: %1; max-height: %1; padding: 0 6px; "
                 "background-color: %2; color: %3; border: %4 solid %5; }")
             .arg(px(m.compactIconButtonSize), inputBg, inputFg, borderW, inputBorder);
    s += QString("QWidget#ViewportPointSizeControl { background-color: transparent; }"
                 "QLabel#ViewportPointSizeUnit { color: %1; padding: 0; }")
             .arg(inputFg);
    s += QString("QLabel#ViewportContentInfo { color: %1; font-size: %2; padding-left: 6px; }")
             .arg(inspectorEmptyFg, baseFont);

    s += QString("QMenuBar { background-color: %1; color: %2; min-height: 32px; border-bottom: %3 solid %4; }")
             .arg(menuBarBg, menuBarFg, borderW, menuBorder);
    s += QString("QMenuBar::item { padding: 5px 8px; background: transparent; }");
    s += QString("QMenuBar::item:selected { background-color: %1; }").arg(treeHover);
    s += QString("QMenu { background-color: %1; color: %2; border: %3 solid %4; }")
             .arg(menuBg, menuFg, borderW, menuBorder);
    s += QString("QMenu::item:selected { background-color: %1; color: %2; }").arg(menuSelBg, menuSelFg);

    s += QString("QStatusBar { background-color: %1; color: %2; font-size: %3; min-height: 28px; "
                 "border-top: %4 solid %5; }")
             .arg(statusBg, statusFg, baseFont, borderW, menuBorder);
    s += QString("QStatusBar QLabel { padding: 0 %1; }").arg(baseSpacing);
    s += QString("QLabel#RunStatusLabel, QLabel#UserStatusLabel, QLabel#TimeStatusLabel { "
                 "border-left: %1 solid %2; min-height: 20px; }")
             .arg(borderW, menuBorder);

    s += QString("QWidget#AppBrandHeader { background-color: transparent; border-right: %1 solid %2; }")
             .arg(borderW, menuBorder);
    s += QString("QLabel#AppBrandName { color: %1; font-size: %2; font-weight: 700; }").arg(menuBarFg, headerFont);
    s += QString("QFrame#AppBrandDivider { background-color: %1; max-width: %2; }").arg(menuBorder, borderW);
    s += QString("QWidget#ProjectBreadcrumb { background-color: transparent; }");
    s += QString("QLabel#ProjectBreadcrumbLabel { color: %1; font-size: %2; font-weight: 600; }")
             .arg(menuBarFg, baseFont);
    s += QString("QLabel#ProjectBreadcrumbIcon { background-color: transparent; }");

    s += QString("QPushButton { background-color: %1; color: %2; min-height: %3; padding: 3px 12px; "
                 "border: %4 solid transparent; border-radius: 4px; }")
             .arg(btnBg, btnFg, px(m.controlHeight), borderW);
    s += QString("QPushButton:hover { background-color: %1; }").arg(btnHoverBg);
    s += QString("QPushButton:disabled { background-color: %1; color: %2; }").arg(btnDisabledBg, btnDisabledFg);

    s += QString("QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { background-color: %1; color: %2; min-height: %3; "
                 "border: %4 solid %5; border-radius: 4px; padding: 2px 6px; }")
             .arg(inputBg, inputFg, px(m.controlHeight), borderW, inputBorder);
    s += QString("QDoubleSpinBox#ViewportPointSizeSpinBox { min-height: 26px; max-height: 26px; padding: 0 6px; }"
                 "QDoubleSpinBox#ViewportPointSizeSpinBox QLineEdit { min-height: 0; max-height: 24px; "
                 "padding: 0; border: none; background-color: transparent; }");

    s += QString("QSplitter#MainSplitter::handle { background-color: %1; border: none; }").arg(splitterHandleMainBg);
    s += QString("QSplitter#RightTopSplitter::handle:horizontal { background-color: %1; "
                 "border-left: %2 solid %3; border-right: %2 solid %4; }")
             .arg(splitterHandleTopBg, borderW, splitterHandleTopLeftBorder, splitterHandleTopRightBorder);
    s += QString("QSplitter#RightSplitter::handle:vertical { background-color: %1; "
                 "border-top: %2 solid %3; border-bottom: %2 solid %4; }")
             .arg(splitterHandleVerBg, borderW, splitterHandleVerTopBorder, splitterHandleVerBottomBorder);

    s += QString("QWidget#ToolPanelWidget, QWidget#ProcessPanelWidget { background-color: %1; }").arg(processPanelBg);
    s += QString("QWidget#ImageDisplayWidget { background-color: %1; }").arg(imageDisplayBg);
    s += QString("QDockWidget#LogDock { border-top: %1 solid %2; }").arg(borderW, logDockBorderTop);
    s += QString("QWidget#LogCornerActions { background-color: %1; }").arg(tabBarBg);
    s += QString("QToolButton#ClearLogButton, QToolButton#CollapseLogButton { background-color: transparent; "
                 "border: none; padding: 4px; }");
    s += QString("QToolButton#ClearLogButton:hover, QToolButton#CollapseLogButton:hover { background-color: %1; }")
             .arg(treeHover);
    s += QString("QWidget#ToolTitleWidget { background-color: %1; border-bottom: %2 solid %3; }")
             .arg(dockTitleBg, borderW, dockTitleBorder);
    s += QString("QLabel#ToolTitleLabel { color: %1; font-size: %2; font-weight: 600; }").arg(dockTitleFg, headerFont);
    s += QString("QToolButton#ToolCloseBtn { background-color: transparent; color: %1; border: none; "
                 "min-width: %2; min-height: %2; max-width: %2; max-height: %2; }")
             .arg(dockTitleFg, px(m.compactIconButtonSize));
    s += QString("QToolButton#ToolCloseBtn:hover { background-color: %1; }").arg(treeHover);
    s += QString("QScrollArea#ToolCategoryScroll, QScrollArea#ToolCategoryScroll > QWidget > QWidget { "
                 "background-color: %1; border: none; }")
             .arg(scrollAreaBg);
    s += QString("QWidget#ProcessControlBar { background-color: %1; border-bottom: %2 solid %3; }")
             .arg(processPanelBg, borderW, processPanelRightBorder);
    s += QString("QWidget#ProcessControlBar QToolButton { color: %1; background-color: transparent; min-height: 30px; "
                 "padding: 3px 3px; border: %2 solid transparent; border-radius: 4px; }")
             .arg(toolBtnFg, borderW);
    s += QString("QWidget#ProcessControlBar QToolButton:hover { background-color: %1; border-color: %2; }")
             .arg(toolBtnHoverBg, toolBtnHoverBorder);
    s += QString("QWidget#ProcessStatusBar { background-color: %1; border-top: %2 solid %3; }")
             .arg(processPanelBg, borderW, processPanelRightBorder);

    s += QString("QLabel { color: %1; }").arg(labelFg);
    s += QString("QScrollArea { background-color: %1; }").arg(scrollAreaBg);
    s += QString("QFrame { background-color: %1; }").arg(frameBg);

    // ===== 对话框通用样式 =====
    // 以 MainWindow 为 parent 的设置对话框（相机/通讯/硬件/Agent/全局变量等）自动继承，
    // 跟随主题切换；自带样式表的对话框（SAM 标注、插件高级配置）优先级更高，不受影响。
    s += QString("QDialog { background-color: %1; color: %2; font-size: %3; }").arg(dialogBg, labelFg, baseFont);
    s += QString("QGroupBox { border: %1 solid %2; border-radius: 6px; margin-top: 10px; padding-top: 10px; "
                 "color: %3; background-color: transparent; }")
             .arg(borderW, groupBoxBorder, labelFg);
    s += "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 5px; }";
    s += QString("QCheckBox, QRadioButton { color: %1; background-color: transparent; spacing: 6px; }").arg(labelFg);
    s += QString("QComboBox QAbstractItemView { background-color: %1; color: %2; border: %3 solid %4; "
                 "selection-background-color: %5; selection-color: %6; }")
             .arg(inputBg, inputFg, borderW, inputBorder, menuSelBg, menuSelFg);
    s += QString("QTextEdit, QPlainTextEdit { background-color: %1; color: %2; border: %3 solid %4; "
                 "border-radius: 4px; }")
             .arg(inputBg, inputFg, borderW, inputBorder);

    s += QString("QTabWidget::pane { border: none; background-color: %1; }").arg(tabPaneBg);
    s += QString("QTabBar { background-color: %1; }").arg(tabBarBg);
    s += QString("QTabBar::tab { background-color: %1; color: %2; font-size: %3; font-weight: 500; "
                 "min-height: 26px; padding: 3px 10px; border: none; }")
             .arg(tabBarTabBg, tabBarTabFg, baseFont);
    s += QString("QTabBar::tab:selected { background-color: %1; }").arg(tabBarTabSelBg);
    s += QString("QTabBar::tab:hover:!selected { background-color: %1; }").arg(tabBarTabHoverBg);
    s += QString("QTabWidget#ProcessTabWidget::pane { border: none; border-top: 2px solid %1; "
                 "background-color: %2; }")
             .arg(dockTitleBorder, processPanelBg);
    s += "QTabWidget#ProcessTabWidget::tab-bar { left: 8px; }";
    s += QString("QTabWidget#ProcessTabWidget QTabBar::tab { background-color: transparent; color: %1; "
                 "font-size: %2; font-weight: 600; min-height: 30px; min-width: 56px; padding: 5px 14px; "
                 "border: none; border-bottom: 2px solid transparent; margin-right: 4px; }")
             .arg(tabBarTabFg, headerFont);
    s += "QTabWidget#ProcessTabWidget QTabBar::tab:selected { color: #0078D7; border-bottom-color: #0078D7; }";
    s += QString("QTabWidget#ProcessTabWidget QTabBar::tab:hover:!selected { color: %1; background-color: %2; }")
             .arg(tabBarTabFg, dockTitleHover);
    s += QString("QWidget#ProcessTabContent, QTabWidget#ProcessTabWidget QTreeWidget { background-color: %1; }")
             .arg(processPanelBg);
    s += QString("QLabel#ProcessTreeHintLabel { color: %1; }").arg(inspectorEmptyFg);

    // ===== ModuleInspector 专用样式 =====
    s += QString("QWidget#ModuleInspectorPanel { background-color: %1; }").arg(inspectorPanelBg);
    s += QString("QFrame#InspectorHeader { background-color: %1; border-bottom: %2 solid %3; "
                 "min-height: %4; max-height: %4; }")
             .arg(inspectorHeaderBg, borderW, inspectorHeaderBorder, px(m.collapsedHeaderHeight));
    s += QString("QLabel#InspectorModuleName { color: %1; font-size: %2; font-weight: 600; }")
             .arg(inspectorHeaderFg, headerFont);
    s += QString("QLabel#InspectorStatus { font-size: %1; }").arg(baseFont);
    s += QString("QLabel#InspectorElapsed { font-size: %1; color: %2; }").arg(baseFont, inspectorHeaderFg);
    s += QString("QToolButton#InspectorPinBtn, QToolButton#InspectorCollapseBtn, "
                 "QToolButton#InspectorCloseBtn { "
                 "background-color: transparent; border: none; padding: 2px; "
                 "min-width: %1; min-height: %1; max-width: %1; max-height: %1; }")
             .arg(px(m.compactIconButtonSize));
    s += QString("QToolButton#InspectorPinBtn:hover, QToolButton#InspectorCollapseBtn:hover, "
                 "QToolButton#InspectorCloseBtn:hover { background-color: rgba(128,128,128,40); }");
    s += QString("QTabWidget#InspectorTabs::pane { border: none; background-color: %1; }").arg(inspectorPanelBg);
    s += QString("QTabBar::tab { background-color: %1; color: %2; font-size: %3; font-weight: 500; "
                 "min-height: 26px; padding: 3px 10px; border: none; }")
             .arg(tabBarTabBg, tabBarTabFg, baseFont);
    s += QString("QTabBar::tab:selected { background-color: %1; }").arg(inspectorTabSelBg);
    s += QString("QTabBar::tab:hover:!selected { background-color: %1; }").arg(inspectorTabHoverBg);
    s += QString("QWidget#InspectorEmptyState { background-color: %1; }").arg(inspectorPanelBg);
    s += QString("QLabel#InspectorEmptyLabel { color: %1; font-size: %2; }").arg(inspectorEmptyFg, baseFont);
    s += QString("QWidget#InspectorBottomBar { background-color: %1; border-top: %2 solid %3; }")
             .arg(inspectorPanelBg, borderW, inspectorHeaderBorder);
    s += QString("QPushButton#InspectorRerunBtn { min-height: %1; padding: 4px 12px; font-weight: 600; }")
             .arg(px(m.controlHeight));
    s += QString("QToolButton#InspectorMoreBtn { min-width: %1; max-width: %1; min-height: %1; max-height: %1; "
                 "background-color: transparent; border: %2 solid %3; }")
             .arg(px(m.controlHeight), borderW, inspectorHeaderBorder);
    s += QString("QToolButton#InspectorMoreBtn:hover { background-color: %1; }").arg(inspectorTabHoverBg);

    return s;
}

} // namespace

QString ThemeManager::styleSheet(bool isDark) {
    return buildBaseStyleSheet(isDark, layoutMetrics());
}

ThemePalette ThemeManager::palette(bool isDark) {
    if (isDark) {
        return {
            QStringLiteral("#2d2d2d"), QStringLiteral("#444444"), QStringLiteral("#ffffff"), QStringLiteral("#ffffff"),
            QStringLiteral("#252525"), QStringLiteral("#ffffff"), QStringLiteral("#3a3a3a"), QStringLiteral("#252525"),
            QStringLiteral("#3b4148"), QStringLiteral("#3a3a3a"), QStringLiteral("#ffffff"), QStringLiteral("#4a4a4a"),
            QStringLiteral("#555555"), QStringLiteral("#252525"), QStringLiteral("#333333"), QStringLiteral("#ffffff"),
            QStringLiteral("#3b4148"), QStringLiteral("#3a3a3a"), QStringLiteral("#252525"), QStringLiteral("#a0a0a0"),
            QStringLiteral("#252525"), QStringLiteral("#333333"), QStringLiteral("#d1d5db"), QStringLiteral("#ffffff"),
            QStringLiteral("#3a3a3a"), QStringLiteral("#1e1e1e")};
    }
    return {QStringLiteral("#e8e8e8"), QStringLiteral("#cccccc"), QStringLiteral("#212121"), QStringLiteral("#212121"),
            QStringLiteral("#ffffff"), QStringLiteral("#212121"), QStringLiteral("#e5f3ff"), QStringLiteral("#ffffff"),
            QStringLiteral("#dce2e8"), QStringLiteral("#e0e0e0"), QStringLiteral("#212121"), QStringLiteral("#d0d0d0"),
            QStringLiteral("#cccccc"), QStringLiteral("#ffffff"), QStringLiteral("#f0f0f0"), QStringLiteral("#212121"),
            QStringLiteral("#dce2e8"), QStringLiteral("#e0e0e0"), QStringLiteral("#ffffff"), QStringLiteral("#666666"),
            QStringLiteral("#ffffff"), QStringLiteral("#e8e8e8"), QStringLiteral("#4b5563"), QStringLiteral("#212121"),
            QStringLiteral("#dce2e8"), QStringLiteral("#ffffff")};
}

} // namespace DeepLux
