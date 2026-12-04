#include "ThemeManager.h"

#include <QColor>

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
        t.focusRing = t.accent;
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
        t.focusRing = t.accent;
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
    const QString focusW = px(m.focusWidth);
    const QString controlRadius = px(m.controlRadius);
    const QString badgeRadius = px(m.badgeRadius);
    const QString panelRadius = px(m.panelRadius);
    const QString baseSpacing = px(m.baseSpacing);
    // 页签条左侧让位：设计稿 .tabs{padding:0 8px} + 面板 1px 边框。
    // 这个值同时是圆角覆盖层的缺口宽度——页签贴边就会被缺口啃掉左上角的描边。
    const QString tabBarInset = px(m.panelRadius + m.borderWidth);
    // 页签条顶部让位：设计稿 .tabs 高 37px、页签约 30px，上下各留 3~4px。
    // 不让位的话页签会压在面板顶边的 1px 描边上，轮廓在页签处断一截。
    const QString tabBarTopInset = px(m.borderWidth + 3);
    const QString toolbarContentHeight = px(m.toolbarHeight - m.borderWidth);

    // 所有色值唯一来源：设计稿 v2.5 的 token 真源。
    const ThemeTokens t = ThemeManager::tokens(isDark);
    // 日志页签选中态：设计稿用 --accent-dim，本机实测与未选中页签的 --raised 对比偏弱，
    // 这里只把 alpha 略提一档（浅 .10→.16 / 深 .14→.22），描边 .45→.65，仍取自同一 accent。
    const QColor logAccent(t.accent);
    QColor logSelBg = logAccent;
    logSelBg.setAlphaF(isDark ? 0.22 : 0.16);
    QColor logSelBorder = logAccent;
    logSelBorder.setAlphaF(0.65);
    const QString logSelectedBg = logSelBg.name(QColor::HexArgb);
    const QString logSelectedBorder = logSelBorder.name(QColor::HexArgb);
    const QString onAccent = isDark ? t.page : QStringLiteral("#ffffff");

    const QString mainWindowBg = t.page;
    const QString splitterBg = t.workspace;
    const QString dockBg = t.panel;
    const QString dockTitleBg = t.panel;
    const QString dockTitleFg = t.text1;
    const QString dockTitleBorder = t.borderSoft;
    const QString dockTitleHover = t.hover;
    const QString treeBg = t.panel;
    const QString treeFg = t.text1;
    const QString treeHover = t.hover;
    const QString tableBg = t.panel;
    const QString tableFg = t.text1;
    const QString tableItemBorder = t.borderSoft;
    const QString headerBg = t.raised;
    const QString headerFg = t.text2;
    const QString scrollBg = t.workspace;
    const QString scrollHandle = t.border;
    const QString scrollHandleHover = t.hover;
    const QString toolBarBg = t.panel;
    const QString toolBarBorder = t.borderSoft;
    const QString toolBtnFg = t.text2;
    const QString toolBtnHoverBg = t.hover;
    const QString toolBtnHoverBorder = t.accentBorder;
    const QString toolBtnCheckedBg = t.accentDim;
    const QString toolBtnCheckedBorder = t.accentBorder;
    const QString menuBarBg = t.panel;
    const QString menuBarFg = t.text1;
    const QString menuBg = t.panel;
    const QString menuFg = t.text1;
    const QString menuSelBg = t.accent;
    const QString menuSelFg = onAccent;
    const QString menuBorder = t.borderSoft;
    const QString statusBg = t.panel;
    const QString statusFg = t.text2;
    const QString btnBg = t.accent;
    const QString btnFg = onAccent;
    const QString btnHoverBg = t.accent;
    const QString btnDisabledBg = t.raised;
    const QString btnDisabledFg = t.text3;
    const QString inputBg = t.raised;
    const QString inputFg = t.text1;
    const QString inputBorder = t.border;
    const QString processPanelBg = t.panel;
    const QString processPanelRightBorder = t.borderSoft;
    const QString imageDisplayBg = t.canvas;
    const QString imageDisplayLeftBorder = t.borderSoft;
    // 与圆角覆盖层使用同一描边色，避免 Dock 顶边和圆角弧线在浅色主题下断成两种近似色。
    const QString logDockBorderTop = t.border;
    const QString labelFg = t.text1;
    const QString scrollAreaBg = t.panel;
    const QString frameBg = QStringLiteral("transparent");
    const QString dialogBg = t.panel;
    const QString groupBoxBorder = t.border;
    const QString tableAltBg = t.hover;
    const QString tabPaneBg = t.panel;
    const QString tabBarBg = t.panel;
    const QString tabBarTabBg = t.raised;
    const QString tabBarTabFg = t.text2;
    const QString tabBarTabSelBg = t.accentDim;
    const QString tabBarTabHoverBg = t.hover;
    const QString inspectorPanelBg = t.panel;
    const QString inspectorHeaderBg = t.panel;
    const QString inspectorHeaderFg = t.text1;
    const QString inspectorHeaderBorder = t.borderSoft;
    const QString inspectorEmptyFg = t.text3;
    const QString inspectorTabSelBg = t.accentDim;
    const QString inspectorTabHoverBg = t.hover;

    QString s;
    s.reserve(8000);

    s += QString("QMainWindow { background-color: %1; color: %2; font-size: %3; font-family: %4; }")
             .arg(mainWindowBg, labelFg, baseFont, ThemeManager::sansFamily());
    s += QString("QWidget#MainContentWidget { background-color: %1; }").arg(splitterBg);
    s += QString("QSplitter#MainSplitter { background-color: %1; }").arg(splitterBg);
    s += QString("QSplitter::handle { width: %1; height: %1; background-color: %2; border: none; margin: 0; }")
             .arg(splitterW, splitterBg);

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
    // 设计稿 .node.sel：选中是主色淡底 + 主色文字 + 左侧 2px 竖条（竖条由 ProcessNodeDelegate 自绘）。
    s += QString("QTreeWidget#ProcessTree::item:selected { background-color: %1; color: %2; }")
             .arg(t.accentDim, t.accent);
    s += QString("QTreeWidget#ProcessTree::item { padding-left: 0px; }");

    s += QString("QTableWidget { background-color: %1; alternate-background-color: %2; color: %3; border: none; "
                 "gridline-color: %4; font-size: %5; }")
             .arg(tableBg, tableAltBg, tableFg, tableItemBorder, baseFont);
    s += QString("QTableWidget::item { border-bottom: %1 solid %2; }").arg(borderW, tableItemBorder);
    s += QString("QTableWidget::item:selected { background-color: %1; color: %2; }").arg(t.accent, onAccent);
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
    s += QString("QToolBar QToolButton { background-color: transparent; color: %1; min-height: 30px; "
                 "padding: 2px 8px; border: 1px solid transparent; border-radius: %2; }")
             .arg(toolBtnFg, controlRadius);
    s += QString("QToolBar QToolButton:hover { background-color: %1; border-color: %2; }")
             .arg(toolBtnHoverBg, toolBtnHoverBorder);
    s += QString("QToolBar QToolButton:pressed { background-color: %1; border-color: %2; }")
             .arg(toolBtnCheckedBg, toolBtnCheckedBorder);
    s += QString("QToolBar QToolButton:checked { background-color: %1; color: %2; border-color: %3; }")
             .arg(toolBtnCheckedBg, t.accent, toolBtnCheckedBorder);
    // 设计稿 .tbtn.primary：运行是主操作，用实心运行色把它从一排次要按钮里区分出来。
    s += QString("QToolBar#MainToolBar QToolButton#RunOnceButton { background-color: %1; color: %2; "
                 "border: %3 solid %1; font-weight: 600; padding: 2px 14px; }")
             .arg(t.runBtnBg, t.runBtnFg, borderW);
    s += QString("QToolBar#MainToolBar QToolButton#RunOnceButton:hover { background-color: %1; border-color: %1; }")
             .arg(t.runBtnHover);
    s += QString("QToolBar#MainToolBar QToolButton#RunOnceButton:pressed { background-color: %1; border-color: %1; }")
             .arg(t.runBtnBg);
    s += QString("QToolBar#MainToolBar QToolButton#RunOnceButton:disabled { background-color: %1; color: %2; "
                 "border-color: %3; }")
             .arg(t.raised, t.text3, t.border);
    // 运行态按钮：单步瞬时高亮、循环持续高亮，深色底白字与单次运行主操作区分。
    s += "QToolBar#MainToolBar QToolButton#RunStepButton[runState=\"active\"] { background-color: #0F766E; "
         "color: #F8FAFC; border-color: #0F766E; font-weight: 600; }";
    s += "QToolBar#MainToolBar QToolButton#RunCycleButton[runState=\"active\"] { background-color: #1D4ED8; "
         "color: #F8FAFC; border-color: #1D4ED8; font-weight: 600; }";
    // 设计稿 .runstate：圆角胶囊。高度固定后用一个足够大的半径得到完整半圆两端。
    s += QString("QFrame#RunStateChip { background-color: %1; border: %2 solid %3; border-radius: 13px; "
                 "min-height: 24px; max-height: 24px; }")
             .arg(t.raised, borderW, t.border);
    s += QString("QLabel#RunStateText { color: %1; font-size: %2; background: transparent; }")
             .arg(t.text2, px(qMax(11, m.baseFontSize - 1)));
    s += QString("QLabel#RunStateDot { background: transparent; }");
    s += QString("QToolBar#ViewportToolBar { background-color: transparent; border: none; spacing: 2px; padding: 0; }");
    s += QString("QToolBar#ViewportToolBar QToolButton { min-width: %1; max-width: %1; min-height: %1; "
                 "max-height: %1; padding: 0; }")
             .arg(px(m.compactIconButtonSize));
    s += QString("QToolBar#ViewportToolBar QToolButton[viewportTextButton=\"true\"] { "
                 "min-width: %1; max-width: 96px; padding: 0 6px; }")
             .arg(px(m.compactIconButtonSize + 4));
    s += QString("QLabel#ViewportZoomLabel { min-height: %1; max-height: %1; padding: 0 6px; "
                 "background-color: %2; color: %3; border: %4 solid %5; }")
             .arg(px(m.compactIconButtonSize), inputBg, inputFg, borderW, inputBorder);
    s += QString("QLabel#ViewportContentInfo { color: %1; font-size: %2; padding-left: 6px; }")
             .arg(inspectorEmptyFg, baseFont);

    s += QString("QMenuBar { background-color: %1; color: %2; min-height: 32px; border-bottom: %3 solid %4; "
                 "font-family: %5; }")
             .arg(menuBarBg, menuBarFg, borderW, menuBorder, ThemeManager::sansFamily());
    s += QString("QMenuBar::item { padding: 5px 8px; background: transparent; }");
    s += QString("QMenuBar::item:selected { background-color: %1; }").arg(treeHover);
    s += QString("QMenu { background-color: %1; color: %2; border: %3 solid %4; }")
             .arg(menuBg, menuFg, borderW, menuBorder);
    s += QString("QMenu::item:selected { background-color: %1; color: %2; }").arg(menuSelBg, menuSelFg);

    s += QString("QStatusBar { background-color: %1; color: %2; font-size: %3; min-height: 28px; "
                 "border-top: %4 solid %5; }")
             .arg(statusBg, statusFg, baseFont, borderW, menuBorder);
    s += QString("QStatusBar QLabel { padding: 0 %1; }").arg(baseSpacing);
    s += QString("QLabel#RunStatusLabel, QLabel#UserStatusLabel, QLabel#TimeStatusLabel, "
                 "QLabel#CameraStatusLabel { border-left: %1 solid %2; min-height: 20px; }")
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
                 "border: %4 solid transparent; border-radius: %5; }")
             .arg(btnBg, btnFg, px(m.controlHeight), borderW, controlRadius);
    s += QString("QPushButton:hover { background-color: %1; }").arg(btnHoverBg);
    s += QString("QPushButton:disabled { background-color: %1; color: %2; }").arg(btnDisabledBg, btnDisabledFg);

    s += QString("QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { background-color: %1; color: %2; min-height: %3; "
                 "border: %4 solid %5; border-radius: %6; padding: 2px 6px; }")
             .arg(inputBg, inputFg, px(m.controlHeight), borderW, inputBorder, controlRadius);
    s += QString("QPushButton:focus, QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, "
                 "QTextEdit:focus, QPlainTextEdit:focus, QTreeWidget:focus, QTableWidget:focus "
                 "{ border: %1 solid %2; outline: none; }")
             .arg(focusW, t.focusRing);
    s += QString("QDoubleSpinBox#ViewportPointSizeSpinBox { min-height: 26px; max-height: 26px; padding: 0 6px; }"
                 "QDoubleSpinBox#ViewportPointSizeSpinBox QLineEdit { min-height: 0; max-height: 24px; "
                 "padding: 0; border: none; background-color: transparent; }");

    // 设计稿 v2.5：Splitter 不再有实心黑缝，统一为 6px workspace 色间隙。
    s += QString("QSplitter#MainSplitter::handle, QSplitter#RightSplitter::handle, "
                 "QSplitter#RightTopSplitter::handle { background-color: %1; border: none; }")
             .arg(splitterBg);

    s += QString("QWidget#ToolPanelWidget, QWidget#ProcessPanelWidget, QWidget#ModuleInspectorPanel "
                 "{ background-color: %1; border: %2 solid %3; border-radius: %4; }")
             .arg(processPanelBg, borderW, t.border, panelRadius);
    // 设计稿 v2.5 的 .panel 内部没有第二层卡片：.tabs / .ctrlbar / .tree 直接摞在面板里，
    // 只用发丝线分隔。这里再给页签内容描一圈 8px 边框就变成「框套框」，
    // 而且内框四角是直角，和外框圆角打架。
    s += QString("QWidget#ProcessTabContent { background-color: %1; border: none; border-radius: 0; }")
             .arg(processPanelBg);
    s += QString("QWidget#ImageDisplayWidget { background-color: %1; }").arg(imageDisplayBg);
    s += QString("QDockWidget#LogDock { background-color: %1; border-top: %2 solid %3; }")
             .arg(dockBg, borderW, logDockBorderTop);
    s += QString("QTabWidget#LogTerminalTabs QTabBar::tab:selected { background-color: %1; "
                 "border-color: %2; color: %3; font-weight: 600; }")
             .arg(logSelectedBg, logSelectedBorder, t.accent);
    // 页签条的 9/4px 让位走外层容器（见 MainWindowLayout），不能只挪 ::tab-bar：
    // 那会让 QStackedWidget 页面区仍按原矩形起算，终端不透明内容压到页签上。
    // corner widget 覆盖在 QTabWidget 原生右上角区域；显式使用面板色，避免漏出系统默认灰底。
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
                 "padding: 3px 3px; border: %2 solid transparent; border-radius: %3; }")
             .arg(toolBtnFg, borderW, controlRadius);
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
    s += QString("QGroupBox { border: %1 solid %2; border-radius: %3; margin-top: 10px; padding-top: 10px; "
                 "color: %4; background-color: transparent; }")
             .arg(borderW, groupBoxBorder, controlRadius, labelFg);
    s += "QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 5px; }";
    s += QString("QCheckBox, QRadioButton { color: %1; background-color: transparent; spacing: 6px; }").arg(labelFg);
    s += QString("QComboBox QAbstractItemView { background-color: %1; color: %2; border: %3 solid %4; "
                 "selection-background-color: %5; selection-color: %6; }")
             .arg(inputBg, inputFg, borderW, inputBorder, menuSelBg, menuSelFg);
    s += QString("QTextEdit, QPlainTextEdit { background-color: %1; color: %2; border: %3 solid %4; "
                 "border-radius: %5; }")
             .arg(inputBg, inputFg, borderW, inputBorder, controlRadius);

    s += QString("QTabWidget::pane { border: none; background-color: %1; }").arg(tabPaneBg);
    s += QString("QTabBar { background-color: %1; }").arg(tabBarBg);
    s += QString("QTabBar::tab { background-color: %1; color: %2; font-size: %3; font-weight: 500; "
                 "min-height: 26px; padding: 3px 10px; border: 1px solid transparent; border-radius: %4; "
                 "font-family: %5; }")
             .arg(tabBarTabBg, tabBarTabFg, baseFont, controlRadius, ThemeManager::sansFamily());
    s += QString("QTabBar::tab:selected { background-color: %1; color: %2; border-color: %3; font-weight: 600; }")
             .arg(tabBarTabSelBg, t.accent, t.accentBorder);
    s += QString("QTabBar::tab:hover:!selected { background-color: %1; }").arg(tabBarTabHoverBg);
    s += QString("QTabWidget#ProcessTabWidget::pane { border: none; background-color: %1; }").arg(processPanelBg);
    s += QString("QTabWidget#ProcessTabWidget::tab-bar { left: %1; top: %2; }").arg(tabBarInset, tabBarTopInset);
    s += QString("QTabWidget#ProcessTabWidget QTabBar::tab { background-color: transparent; color: %1; "
                 "font-size: %2; font-weight: 600; min-height: 30px; min-width: 56px; padding: 5px 14px; "
                 "border: 1px solid transparent; border-radius: %3; margin-right: %4; }")
             .arg(tabBarTabFg, headerFont, controlRadius, baseSpacing);
    s += QString("QTabWidget#ProcessTabWidget QTabBar::tab:selected { color: %1; background-color: %2; "
                 "border-color: %3; }")
             .arg(t.accent, tabBarTabSelBg, t.accentBorder);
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
    s += QString("QLabel#InspectorElapsed { font-size: %1; color: %2; font-family: %3; }")
             .arg(baseFont, t.amber, ThemeManager::monoFamily());
    s += QString("QToolButton#InspectorPinBtn, QToolButton#InspectorCollapseBtn, "
                 "QToolButton#InspectorCloseBtn { "
                 "background-color: transparent; border: none; padding: 2px; "
                 "min-width: %1; min-height: %1; max-width: %1; max-height: %1; }")
             .arg(px(m.compactIconButtonSize));
    s += QString("QToolButton#InspectorPinBtn:hover, QToolButton#InspectorCollapseBtn:hover, "
                 "QToolButton#InspectorCloseBtn:hover { background-color: %1; border-radius: %2; }")
             .arg(t.hover, badgeRadius);
    s += QString("QTabWidget#InspectorTabs::pane { border: none; background-color: %1; }").arg(inspectorPanelBg);
    // 与流程/日志面板同一口径：检查器的「参数 / 结果」页签同样不贴左上角。
    s += QString("QTabWidget#InspectorTabs::tab-bar { left: %1; top: %2; }").arg(tabBarInset, tabBarTopInset);
    s += QString("QTabWidget#InspectorTabs QTabBar::tab:selected { background-color: %1; color: %2; "
                 "border: 1px solid %3; border-radius: %4; }")
             .arg(inspectorTabSelBg, t.accent, t.accentBorder, controlRadius);
    s += QString("QTabWidget#InspectorTabs QTabBar::tab:hover:!selected { background-color: %1; }")
             .arg(inspectorTabHoverBg);
    s += QString("QWidget#InspectorEmptyState { background-color: %1; }").arg(inspectorPanelBg);
    s += QString("QLabel#InspectorEmptyLabel { color: %1; font-size: %2; }").arg(inspectorEmptyFg, baseFont);
    s += QString("QWidget#InspectorBottomBar { background-color: %1; border-top: %2 solid %3; }")
             .arg(inspectorPanelBg, borderW, inspectorHeaderBorder);
    // 检查器最小宽度 280px 下五个控件必须排成一行（实测合计约 272px）：主按钮左右内边距
    // 10px、三个图标按钮用与标题栏一致的 28px 紧凑尺寸、间距 3px。改这三项前先核对合计宽度。
    s += QString("QPushButton#InspectorRerunBtn { min-height: %1; padding: 4px 10px; font-weight: 600; }")
             .arg(px(m.controlHeight));
    s += QString("QToolButton#InspectorMoreBtn, QToolButton#InspectorBreakpointBtn, QToolButton#InspectorNoteBtn { "
                 "min-width: %1; max-width: %1; min-height: %1; max-height: %1; "
                 "background-color: transparent; border: %2 solid %3; }")
             .arg(px(m.compactIconButtonSize), borderW, inspectorHeaderBorder);
    s += QString("QToolButton#InspectorMoreBtn:hover, QToolButton#InspectorBreakpointBtn:hover, "
                 "QToolButton#InspectorNoteBtn:hover { background-color: %1; }")
             .arg(inspectorTabHoverBg);
    // 状态开关的选中态：断点/备注用主色描边与浅底，与「更多」这类无状态按钮区分。
    s += QString("QToolButton#InspectorBreakpointBtn:checked, QToolButton#InspectorNoteBtn:checked { "
                 "border-color: %1; background-color: %2; }")
             .arg(t.accentBorder, t.accentDim);
    // 按需展开的备注编辑行：贴在操作行下方，与操作行同宽。
    s += QString("QFrame#InspectorNoteRow { background-color: %1; border: %2 solid %3; border-radius: %4; }"
                 "QLabel#InspectorNoteCaption { color: %5; padding-left: 8px; background: transparent; }"
                 "QLineEdit#InspectorNoteEdit { background-color: transparent; border: none; "
                 "padding: 4px 6px 4px 0; }")
             .arg(t.raised, borderW, t.borderSoft, controlRadius, t.text3);

    // 结果读数 / 日志徽标 / 流程节点底色：QSS 能表达的部分统一在此声明。
    s += QString("QLabel#InspectorResultValue { color: %1; font-family: %2; font-size: %3px; font-weight: 600; }")
             .arg(t.amber, ThemeManager::monoFamily(), QString::number(22));
    s += QString("QLabel#InspectorTolerance, QLabel#LogTimeLabel { color: %1; font-family: %2; }")
             .arg(t.text3, ThemeManager::monoFamily());
    s += QString("QWidget#ProcessStatusWidget { background-color: %1; border-top: %2 solid %3; }")
             .arg(t.panel, borderW, t.borderSoft);
    s += QString("QTableWidget#LogTable { font-family: %1; }").arg(ThemeManager::sansFamily());
    // 设计稿 .log{padding:3px 14px}：日志行文字离面板左缘 14px。
    // 默认 item 只有 2px 文字边距，时间戳几乎贴着面板边缘，和页签内缩 9px 的行文也不齐。
    s += QString("QTableWidget#LogTable::item { padding-left: %1; padding-right: 4px; "
                 "border-bottom: %2 solid %3; }")
             .arg(px(14), borderW, tableItemBorder);

    // 流程面板四态图例：文案用次级文字色；色点的颜色由 MainWindow::refreshLegendDots()
    // 逐点写局部样式表 —— 这几个 QLabel 的全局背景规则实测不渲染（QSS 里
    // QLabel#ProcessLegendDot* 从未画出底色），改用与 RunStateDot 相同的局部路径。
    s += QString("QLabel#ProcessLegendText { color: %1; font-size: %2px; }")
             .arg(t.text2, QString::number(m.baseFontSize - 1));

    return s;
}

} // namespace

QString ThemeManager::styleSheet(bool isDark) {
    return buildBaseStyleSheet(isDark, layoutMetrics());
}

ThemePalette ThemeManager::palette(bool isDark) {
    const ThemeTokens t = ThemeManager::tokens(isDark);
    ThemePalette pal;
    pal.bgColor = t.panel;
    pal.borderColor = t.border;
    pal.textColor = t.text1;
    pal.btnColor = t.accent;
    pal.treeBgColor = t.panel;
    pal.treeTextColor = t.text1;
    pal.treeHoverColor = t.hover;
    pal.scrollBgColor = t.workspace;
    pal.panelBorderColor = t.borderSoft;
    pal.btnBgColor = t.accent;
    pal.btnTextColor = isDark ? t.page : QStringLiteral("#ffffff");
    pal.btnHoverColor = t.accent;
    pal.toolBtnBorderColor = t.accentBorder;
    pal.logTableBg = t.panel;
    pal.logHeaderBg = t.raised;
    pal.logTextColor = t.text1;
    pal.logLineColor = t.borderSoft;
    pal.processTabBorder = t.accentBorder;
    pal.processTabBg = t.raised;
    pal.processTabFg = t.text2;
    pal.logTabPaneBg = t.panel;
    pal.logTabBg = t.raised;
    pal.logTabFg = t.text2;
    pal.logTabSelFg = t.accent;
    pal.logTabHoverBg = t.hover;
    pal.imageDisplayBg = t.canvas;
    pal.panelColor = t.panel;
    pal.splitterColor = t.workspace;
    return pal;
}

} // namespace DeepLux
