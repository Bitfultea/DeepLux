# DeepLux UI 改进架构方案（设计稿 v2.5 → Qt Widgets 落地）

- 方案版本：v1.0（架构师 高见远 / Gao）
- 基准设计稿：`docs/design/deeplux-ui-redesign-v2.html`（v2.5 定稿：深色+浅色、6px 等距、8px 外卷弧）
- 代码基线：`/home/charles/Data/Repo/DeepLux`，分支 `main`（**工作区有他人未提交改动，实现工作树待拍板，见 §9.1**）
- 技术栈：C++17 + Qt Widgets（`-DUSE_QT6=ON`，同时保持 Qt 5.15.3+ 可编译）

---

## 1. 实现方案总览

**一句话思路**：把设计稿 v2.5 的视觉规则收敛成 `ThemeManager` 中唯一的 token 真源，用 QSS 完成 95% 的改观（双主题、圆角、6px 间隙、Tab/徽标/读数/焦点），只对 QSS 表达能力之外的「顶栏两端外卷弧」新增一个自绘 `QWidget`，挂接在 MainWindow 上并在主题切换/resize 时重定位重绘；**不重构三层 Splitter 与面板层级**。

### 三层改动

| 层次 | 改动内容 | 侵入度 | 关键文件 |
| --- | --- | --- | --- |
| **样式层** | 新增 `ThemeTokens`；`buildBaseStyleSheet()` 改为 token 驱动，一次性替换深/浅两套色板；统一 8/6/4 圆角、6px 间隙、圆角选中 Tab、3px 焦点环、日志徽标、流程四态色点、读数样式；画布两主题恒深色 | 中（局部重写函数内部，不动接口签名） | `ThemeManager.h/.cpp`, `app/main.cpp` |
| **布局层** | `LayoutMetrics` 增补 `panelRadius/controlRadius/badgeRadius/arcRadius/focusWidth`；移除 Splitter handle 上的实心黑边规则，改为「workspace 色 6px 间隙」；各面板加 1px 柔和边框 + 8px 圆角；统一 layout margin = 6px；保存 `m_mainToolbar` 成员供自绘挂接 | 低（只增删 QSS 规则 + 少量成员/几何代码） | `MainWindow.h/.cpp`, `widgets/ViewportWidget.cpp` |
| **自绘层** | 新增 `TopArcDecoration`：透明 overlay 子控件，`QPainterPath::arcTo` 画两端 8px 外卷脚；`applyTheme()` 注入 panel 色、`resizeEvent/showEvent` 重算几何 | 低（**唯一新增类**，不改 menubar cornerWidget / toolbar 结构） | `widgets/TopArcDecoration.h/.cpp`, `ui/CMakeLists.txt` |

**第三方依赖：无新增。** 仅使用 Qt Core/Gui/Widgets 自带的 `QPainter`、`QPainterPath`、`QTransform`、`QColor`（Qt 4 起 API 稳定，Qt5/6 完全一致）。字体资源为可选项（见 §9.3）。

---

## 2. 文件清单

| 相对路径 | 性质 | 改动要点（函数 / 行号区间） |
| --- | --- | --- |
| `docs/design/deeplux-ui-redesign-v2.html` | 只读基准 | 不改；作为 token 与截图的唯一比对源 |
| `src/ui/ThemeManager.h` | 改 | ① `ThemePalette`（7–34）增 `panelColor`、`splitterColor` 字段（追加在末尾，保持聚合初始化顺序兼容需同步 `palette()`）；② `LayoutMetrics`（42–85）增 `controlRadius=6 / badgeRadius=4 / arcRadius=8 / focusWidth=3`，`panelRadius` 由 4 改 8；③ 新增 `struct ThemeTokens`（全部 CSS token 对应字段）；④ `ThemeManager`（87–92）增 `static ThemeTokens tokens(bool)`、`sansFamily()`、`monoFamily()`；**保留** `styleSheet(bool)/palette(bool)/layoutMetrics()` 签名 |
| `src/ui/ThemeManager.cpp` | 改 | ① 新增 `tokens(bool isDark)`（放在匿名命名空间之前或之后均可）：两主题色板集中定义一次；② `buildBaseStyleSheet()`（17–425）：把 53–201 的散落色值改为从 `tokens()` 取值；删除 313–319 三条 Splitter 实心 handle 规则，改为单一 `QSplitter::handle { background: workspace; border: none; }`；369–386 的 Tab 规则统一为「圆角选中底+主色文字」，删掉 `ProcessTabWidget` 的下划线特例（384）；300–311 按钮/输入圆角改 6、焦点环 3px；增补日志徽标/读数/流程节点样式；③ `palette()`（433–451）从 `tokens()` 派生新字段；④ `layoutMetrics()`（5–7）返回更新后的 `LayoutMetrics{}` |
| `src/ui/views/MainWindow.h` | 改 | 成员区（约 270–275 主题段 / 381–384 splitter 段）新增 `QToolBar* m_mainToolbar = nullptr;`、`TopArcDecoration* m_topArcDecoration = nullptr;`；声明 `void updateTopArcGeometry();`；前置声明 `class TopArcDecoration;` |
| `src/ui/views/MainWindow.cpp` | 改 | ① `setupToolBar()`（1481–1523）：`mainToolbar` 局部变量提升保存到 `m_mainToolbar`；② `setupMainLayout()`（1559–2648）：`outerGutter` 已为 6（1572–1574 保留），确认所有 layout margin 用 `metrics.baseSpacing`；不改三层 Splitter 的 addWidget 顺序；③ `applyTheme()`（6601–6725）：末尾增 `m_topArcDecoration->setTheme(ThemeManager::tokens(m_isDarkTheme), metrics)`；把 6616–6623、6663–6673、6679–6686 的局部硬编码 QSS 改为 token 化或 `setStyleSheet(QString())` 交给全局 QSS；④ `resizeEvent` / `showEvent`（声明见 .h:203–204）：在调用基类后调 `updateTopArcGeometry()`；⑤ 新增 `updateTopArcGeometry()`：用 `m_mainToolbar->mapTo(this, QPoint(0, m_mainToolbar->height())).y()` 求底边，`setGeometry(0, bottomY, width(), metrics.arcRadius + 1)` + `raise()` |
| `src/ui/widgets/TopArcDecoration.h` | 新增 | 自绘 overlay；`enum class ArcMode { Outward, Round, Off }`；接口见 §5 |
| `src/ui/widgets/TopArcDecoration.cpp` | 新增 | `paintEvent()` 用 `QPainterPath::arcTo` 画左右卷脚；`setTheme()`/`setMode()`/`placeAt()` 实现，见 §4.4 |
| `src/ui/CMakeLists.txt` | 改 | `UI_SOURCES`（3–50）加 `widgets/TopArcDecoration.cpp`；`UI_HEADERS`（55–103）加 `widgets/TopArcDecoration.h` |
| `src/ui/widgets/ViewportWidget.cpp` | 改 | `applyTheme()`（625–692）：`m_imageWidget` 的 `QPalette::Window` 与 styleSheet 在 isDark=false 时也使用 `tokens(false).canvas`（#12151a）；浮条/元信息/读数配色固定为设计稿给出的深色常量（不随主题变亮）；图标 `toolColor` 保留现状 |
| `src/app/main.cpp` | 改 | `setupStyleSheet()`（42–105）：删除/大幅精简硬编码 `#2b2b2b` 全局 QSS（避免浅色主题下非 MainWindow 子对话框仍为深色）；若需保留兜底，改为读取 `ThemeManager::tokens(false)`；在 `app` 构造（200 行附近）后设置字体 fallback（§5.4） |
| `tests/test_agent_set_theme.cpp` | 改（**待拍板**） | 68/74/80/88/101/107/109/164/188 行的哨兵 `#f5f5f5`/`#1e1e1e` 须与新 QSS 真值同步；**只换哨兵，不删断言、不降强度**；见 §8 与 §9.2 |
| `tests/test_toparcdecoration.cpp` | 新增（可选，建议） | 纯契约测试：`arcRadius/spacing` getter、`ArcMode` 切换、`setTheme()` 后颜色 getter；不依赖像素比对，offscreen 可跑；遵循「hook/探针先行」 |
| `tests/CMakeLists.txt` | 改（若加上面测试） | `TEST_SOURCES` 增加 `test_toparcdecoration.cpp` |
| `docs/system_design.md` / `docs/class-diagram.mermaid` / `docs/sequence-diagram.mermaid` | 新增 | 本方案（设计文档，非代码） |

> 明确不改：`MainWindow` 的 `menuBar()->setCornerWidget(appHeader, Qt::TopLeftCorner)`（1477）、QDockWidget 的创建与 addWidget 顺序、ProcessTreeController / DisplayManager 的信号接线。

---

## 3. 样式 token 映射表（设计稿 CSS 变量 → ThemeManager QSS）

> QSS 中 rgba 可直接写 `rgba(r,g,b,a)`（Qt5/6 均支持）；`accent-dim` 等用于焦点环时建议转成一个**预混好的实色** `focusRing`，避免不同平台 alpha 合成差异。品牌渐变用 QSS `qlineargradient(...)` 表达，`--canvas` 两主题取同值。

| 设计稿变量 | 深色 QSS 值（isDark=true） | 浅色 QSS 值（isDark=false） | 主要落点 / 备注 |
| --- | --- | --- | --- |
| `--page` | `#0b0d11` | `#eef1f6` | `QMainWindow` 最外层背景（注意：现有测试哨兵 `#1e1e1e/#f5f5f5` 需同步） |
| `--ws` | `#14161b` | `#e4e9f0` | `QWidget#MainContentWidget`、`QSplitter::handle`（6px 底板色间隙） |
| `--panel` | `#1a1e25` | `#ffffff` | QDockWidget / 面板 / menubar / toolbar / statusbar / 外卷弧填充色 |
| `--raised` | `#232936` | `#f3f6fa` | 输入框、检查器 group、Tab 计数徽标 |
| `--hover` | `#2a313e` | `#edf2f8` | item:hover / toolButton:hover |
| `--active` | `#323b4a` | `#e2eaf4` | :pressed |
| `--border` | `#2d3542` | `#dce3ec` | 面板 1px 边框、输入边框 |
| `--border-soft` | `#252c37` | `#e7edf3` | 分隔线（phead / tabbar / statusbar 上边） |
| `--text-1` | `#e8ebf1` | `#1f2733` | 正文，浅色对白 ≈14:1 |
| `--text-2` | `#9aa4b3` | `#55606f` | 次级文字，浅色对白 ≈6.5:1（≥4.5） |
| `--text-3` | `#6f7887` | `#7b8493` | 辅助/时间戳；浅色约 3.9:1，**仅用于弱提示**，符合设计稿意图 |
| `--accent` | `#6ea8fe` | `#2f6fd6` | 选中/Tab 主色/焦点文字；浅色加深，对白 ≈4.6:1 |
| `--accent-dim` | `rgba(110,168,254,.14)` | `rgba(47,111,214,.10)` | 选中底、focus 底色 |
| `--accent-border` | `rgba(110,168,254,.45)` | `rgba(47,111,214,.45)` | 选中 1px 描边 |
| `--amber` | `#e6a844` | `#b57708` | 测量读数、耗时数字、品牌 mark |
| `--amber-border` | `rgba(230,168,68,.32)` | `rgba(181,119,8,.35)` | 结果卡片边框 |
| `--green` | `#46b585` | `#157a52` | 成功/运行/色点/OK 徽标 |
| `--green-dim` | `rgba(70,181,133,.14)` | `rgba(21,122,82,.10)` | OK 徽标底、运行按钮 hover 底 |
| `--green-border` | `rgba(70,181,133,.35)` | `rgba(21,122,82,.32)` | OK 徽标边 |
| `--red` | `#e06c75` | `#c8484f` | 失败/NG/停止 |
| `--red-dim` | `rgba(224,108,117,.13)` | `rgba(200,72,79,.10)` | ERROR 徽标底 |
| `--warn` | `#d9a13b` | `#a06a00` | WARN 徽标 |
| `--warn-dim` | `rgba(217,161,59,.14)` | `rgba(160,106,0,.12)` | WARN 徽标底 |
| `--run-btn-bg` | `#46b585`（深绿字 `#0c1512`） | `#157a52`（**白字**） | 主运行按钮：浅色深绿+白字保对比度 |
| `--run-btn-hover` | `#54c795` | `#1b9163` | 主按钮 hover |
| `--track` | `#333b48` | `#d6dde8` | slider 轨道 |
| `--brand-bg` | `qlineargradient(0,0→1,1, #33405a→#1a2233)` | `qlineargradient(0,0→1,1, #e9eefb→#dde6f6)` | 品牌 mark / avatar |
| `--brand-border` | `#3a4a6b` | `#c9d8f2` | 品牌 mark 边框 |
| `--brand-fg` | `#cfe0ff` | `#2f4d86` | avatar 文字 |
| `--canvas` | `#12151a` | **`#12151a`（恒定，不随浅色变白）** | `ImageDisplayWidget` / `m_imageWidget` / 浮条容器；保护图像判读 |
| 浮条底（vp-tools） | `rgba(24,28,35,.92)` | 同左（恒深） | 视口悬浮工具条 |
| 浮条字（vp-meta/read） | `#9aa4b3` / 读数 `#e6a844` | 同左（恒深） | 画布上的等宽读数 |
| 画布 OK 徽标 | `#46b585` | **`#46b585`（恒亮绿，不随浅色加深）** | 设计稿明确：画布徽标固定亮绿 |
| `--r-panel` | `8px` | `8px` | `LayoutMetrics::panelRadius` |
| `--r-ctrl` | `6px` | `6px` | `LayoutMetrics::controlRadius` |
| `--r-badge` | `4px` | `4px` | `LayoutMetrics::badgeRadius` |
| 圆形 | `50%` | `50%` | 色点、avatar |
| 间距 | `6px` | `6px` | `baseSpacing` = `splitterHandleWidth` = layout margin |
| 焦点 | `3px` 钢蓝描边 | `3px` 钢蓝描边 | `focusWidth=3`；底色取 `focusRing`（panel 与 accent 按 10% 预混实色） |
| 字号阶梯 | 11 / 12 / 13 / 16 | 同左 | QSS `font-size` 用整数 px：设计稿 12.5px → **13px**（QSS 小数 px 支持不稳） |
| 字体族 | `IBM Plex Sans, Noto Sans CJK SC, PingFang SC, Microsoft YaHei, sans-serif` | 同左 | `ThemeManager::sansFamily()` |
| 等宽族 | `IBM Plex Mono, SF Mono, JetBrains Mono, Consolas, monospace` | 同左 | `ThemeManager::monoFamily()`；用于耗时/读数/坐标/时间戳/Tab 计数 |

**关键映射陷阱（务必遵守）**：
1. **画布恒深**：现有 `ThemeManager.cpp:179` 与 `ViewportWidget.cpp:635,683` 在浅色主题设为 `#ffffff`，与设计稿冲突，必须改为 `#12151a`；浮条同理不能变亮。
2. **Splitter 黑缝**：现有 `ThemeManager.cpp:313–319` 的 `handle` 有 `background:#30363d/#e4e8ed` + 左右/上下 border，就是设计稿要去掉的「5px 实心黑分隔条」；改为 workspace 实色 6px，无 border。
3. **Tab**：现有 `ThemeManager.cpp:384` 的 `ProcessTabWidget::tab:selected { color:#0078D7; border-bottom-color:#0078D7; }` 是下划线式，必须删除并统一到圆角选中底；`m_processTabWidget->setDocumentMode(true)`（MainWindow.cpp:1805）若不产生圆角，改为 `false` 后再统一 QSS。
4. **测试哨兵**：`test_agent_set_theme.cpp` 以 `#f5f5f5`/`#1e1e1e` 判断主题是否生效，必须与 QSS 真值同步（见 §9.2）。

---

## 4. 顶栏外卷弧实现决策（重点）

### 4.1 设计稿到底画的是什么

CSS 关键片段：

```css
.topframe{position:relative;background:var(--panel)}
.topframe::before,.topframe::after{content:"";position:absolute;bottom:-8px;width:8px;height:8px}
.topframe::before{left:0;background:radial-gradient(circle at 100% 100%,transparent 7.4px,var(--panel) 8px)}
.topframe::after{right:0;background:radial-gradient(circle at 0 100%,transparent 7.4px,var(--panel) 8px)}
```

以左脚本为例：在 `8×8` 方块内，圆心位于**右下角 (8,8)**，半径 <7.4px 为透明、≥8px 为 panel 色。于是可见部分是方块内**左上角的月牙状区域**（圆弧从方块上边 (8,0) 连到左边 (0,8)，圆心在 (8,8)），它与上方顶栏的 panel 实色连成一体，形成「向下向外翻卷的小脚」，凹弧与下方 8px 圆角面板的凸弧**同半径、相平行**。右脚本是水平镜像（圆心在左下角）。

### 4.2 QSS 为什么做不到（逐条）

| CSS 能力 | QSS 现状 | 结论 |
| --- | --- | --- |
| `::before` / `::after` 伪元素 | QSS 只支持固定的子控制符（`::item`/`::tab`/`::handle`/`::title` 等），**不支持任意伪元素** | 无法凭空添加两个装饰元素 |
| `radial-gradient(... transparent ... panel)` 作遮罩 | QSS 的 `qradialgradient` 是**颜色值**，只能赋给 `background-color` 等；不能作为带硬透明边界的 mask 去"挖掉"一个widget的一角 | 无法表达月牙形 |
| `border-radius` 做外卷 | border-radius 只会**内切** widget 背景，产生常规凸圆角；无法产生凹弧，也无法画到 widget 下边界之外 | 无法做外卷脚 |
| 顶栏整体容器 | QMainWindow 的 menubar 与 toolbar 是各自独立的子控件，没有一个现成的 `.topframe` 父 widget；要造 wrapper 必须改 `setMenuBar`/`addToolBar` 结构 | 侵入大，违背最小变更 |

### 4.3 候选方案对比

| 方案 | 视觉保真 | Qt5/6 兼容 | 对现有结构侵入 | 主题切换 | resize | 风险 / 成本 | 结论 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **A. 透明 overlay + QPainterPath 自绘** | ★★★ 矢量精确，可抗锯齿 | ★★★ 全是 Qt4 起稳定 API | ★★ 只加一个子控件 + 保存 toolbar 成员 | `setTheme()` 注入 panel 色即重绘 | `resizeEvent/showEvent` 重算几何 | 低；唯一难点是几何时序 | ✅ **推荐** |
| B. 自绘 wrapper 容器包住 menubar+toolbar | ★★★ | ★★（`setMenuWidget` 仅 Qt 6.5+，Qt5 需 `setMenuBar` 重挂） | ★★★★ 要动 QMainWindow 布局与 cornerWidget | 同 A | 由布局自动 | 高，易回归 | ❌ |
| C. 自定义 `QGraphicsEffect` 做遮罩 | ★★ | ★★ 各版本 effect 合成行为有差异，offscreen 下易出问题 | ★★★ 需给工具栏设 effect | 需重建 effect | 需重设 effect 区域 | 中高，收益不明确 | ❌ |
| D. 预生成带 alpha 的 8×8 PNG + QLabel/边框图 | ★★ 到位但位图在高 DPI 下发虚 | ★★★ | ★★ 同 A，但需资源与 DPI 适配 | 需换两套图 | 需重设宽度 | 中；多了二进制资产 | ⚠ 备选 |
| E. 降级为正弧/直角（QSS `border-radius`） | ★ 不是外卷 | ★★★ | ★ | 自动 | 自动 | 最低，但不满足设计稿 | ⚠ 仅作故障降级 |

**推荐 A**，并把 E 做成 `ArcMode::Round/Off` 开关，既对应设计稿右上角的「外卷/正弧/直角」对比，也给 CI/低版本提供一键降级。

### 4.4 推荐方案细节（伪代码 / 关键 Qt API）

```cpp
// TopArcDecoration.h —— 透明、鼠标穿透的覆盖层
class TopArcDecoration : public QWidget {
    Q_OBJECT
public:
    enum class ArcMode { Outward, Round, Off };
    explicit TopArcDecoration(QWidget* parent);
    void setTheme(const ThemeTokens& t, const LayoutMetrics& m); // 取 panel / arcRadius / baseSpacing
    void placeAt(int bottomY, int left, int width);
    void setMode(ArcMode mode);
protected:
    void paintEvent(QPaintEvent*) override;
private:
    QPainterPath leftFootPath() const;   // 圆心 (r,r)，半径 r=arcRadius(8)
    QPainterPath rightFootPath() const;  // 圆心 (width-r, r)，镜像
    QColor m_panelColor;
    int m_arc = 8, m_spacing = 6;
    ArcMode m_mode = ArcMode::Outward;
};

// TopArcDecoration.cpp（构造）
setAttribute(Qt::WA_TransparentForMouseEvents, true); // 不改变 splitter 拖拽/按钮命中
setAutoFillBackground(false);                         // 不擦掉下方 workspace

// 左卷脚：8×8 方块内，圆心 (r,r)，弧从 (r,0) 逆时针到 (0,r)
QPainterPath TopArcDecoration::leftFootPath() const {
    QPainterPath p;
    p.moveTo(0, 0);
    p.lineTo(m_arc, 0);
    p.arcTo(QRectF(0, 0, 2*m_arc, 2*m_arc), -90, -90); // sweep=-90 → 逆时针，得到外凸凹弧
    p.lineTo(0, 0);
    p.closeSubpath();
    return p;
}
// 右卷脚：同形状水平镜像
QPainterPath TopArcDecoration::rightFootPath() const {
    QTransform mirror;
    mirror.translate(width(), 0).scale(-1, 1);
    return mirror.map(leftFootPath());
}

void TopArcDecoration::paintEvent(QPaintEvent*) {
    if (m_mode == ArcMode::Off) return;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(m_panelColor);
    if (m_mode == ArcMode::Round) {                       // 设计稿备选：正弧
        QPainterPath r;
        r.addRoundedRect(QRectF(0, 0, width(), m_arc), 0, 0); // 简化：由 QSS border-radius 承担
        p.fillPath(r, m_panelColor);
        return;
    }
    p.fillPath(leftFootPath(),  m_panelColor);            // Outward：两端月牙
    p.fillPath(rightFootPath(), m_panelColor);
}
```

**挂接几何（MainWindow 内）**：

```cpp
void MainWindow::updateTopArcGeometry() {
    if (!m_topArcDecoration || !m_mainToolbar) return;
    // toolbar 是 QMainWindow 直接子控件，mapTo 得到相对主窗口的底边 y（Qt5/6 一致）
    const int bottomY = m_mainToolbar->mapTo(this, QPoint(0, m_mainToolbar->height())).y();
    const int h = ThemeManager::layoutMetrics().arcRadius + 1; // 8 + 1 抗锯齿余量
    m_topArcDecoration->setGeometry(0, bottomY, width(), h);
    m_topArcDecoration->raise();          // 盖在 centralWidget 的 workspace 之上
    m_topArcDecoration->update();
}
```

- **挂接时机**：`setupToolBar()` 末尾创建（此时 geometry 尚未稳定）；在 `showEvent()`、`resizeEvent()` 之后调用 `updateTopArcGeometry()`；`applyTheme()` 里调 `setTheme()` 后再 `update()`。三处均通过同一个 `updateTopArcGeometry()` 收敛，避免几何逻辑散落。
- **6px 如何保证**：弧脚高度 = `arcRadius=8`，向下伸入 workspace 顶部的 `baseSpacing=6` 间隙并多出 2px，正好与下方 8px 圆角面板的顶角衔接；workspace 顶边距由 `MainContentLayout::setContentsMargins(6,6,6,6)`（MainWindow.cpp:1572–1574，已正确）提供；Splitter handle 同为 6px 的 workspace 实色。`arcRadius` 与 `panelRadius` 在 `LayoutMetrics` 中**同值同源**（都是 8），从代码层面保证"同曲率、弧线平行"。
- **深浅主题**：`setTheme(tokens, metrics)` 取 `tokens(isDark).panel`：深色 `#1a1e25`、浅色 `#ffffff`，与 menubar/toolbar 背景完全一致，切换时 `applyTheme()` 内一次调用即同步。
- **为什么 Qt5/6 都能工作**：`QPainterPath::arcTo(QRectF,startAngle,sweepLength)`（角度制语义两版未变）、`QPainter::fillPath`、`QTransform::scale/map`、`QWidget::mapTo`、`WA_TransparentForMouseEvents`、`QWidget::raise()` 均为 Qt4 起存在且未改签名的公共 API；不涉及 `QGuiApplication::highDpiScaleFactorRoundingPolicy` 等版本差异项；`QMainWindow` 对"非托管子 widget 使用手工 geometry"的支持在两版一致；CTest 的 `QT_QPA_PLATFORM=offscreen` 下 paintEvent 正常执行、无额外告警。
- **风险与兜底**：若某些平台样式（Windows Fusion 之外的原生样式）使 toolbar 底边 y 与预期差 1–2px，可在 `ArcMode::Off` 一键关闭，视觉退化为设计稿允许的"直角"选项；不影响任何交互逻辑。

---

## 5. 数据结构与接口

### 5.1 类图

见 `docs/class-diagram.mermaid`（同内容摘要如下）：

- `ThemeTokens`：**新增**，承载设计稿全部 CSS token（34 个 QString 字段），由 `ThemeManager::tokens(bool)` 生成。
- `LayoutMetrics`：**扩展**，`panelRadius 4→8`，新增 `controlRadius=6 / badgeRadius=4 / arcRadius=8 / focusWidth=3`。
- `ThemePalette`：**扩展**两个字段（`panelColor`、`splitterColor`），其余 25 个字段保持不变，避免触碰调用方。
- `ThemeManager`：**保留全部静态接口签名**，仅新增 `tokens()/sansFamily()/monoFamily()`。
- `TopArcDecoration`：**新增**，继承 `QWidget`，组合 `ArcMode`。
- `MainWindow`：新增两个成员 + `updateTopArcGeometry()`；`resizeEvent/showEvent` 覆写扩展。

### 5.2 主题切换接口如何扩展

**结论：不引入主题枚举、不引入信号。** 现有体系是「`m_isDarkTheme` (bool) + `applyTheme()` 手动扇出」，被 97 项 CTest（尤其 `test_agent_set_theme.cpp` 的路径/权限/持久化断言）与多个子控件的 `applyTheme(bool)` 深度绑定。改成枚举或 `themeChanged` 信号会波及：
- `AgentController` 的 `set_theme` 工具契约（枚举字符串 light/dark 与 bool 的映射）；
- `ConfigManager` 的 `appearance.darkTheme` 布尔持久化；
- `DisplayManager / FlowCanvas / ModuleInspectorPanel / AgentChatPanel / SamAnnotatorDialog` 的 `applyTheme(bool)` 签名。

**扩展方式**：只加**只读** `ThemeManager::tokens(bool)`，让样式生成与自绘共享同一 token 真源；`applyTheme()` 末尾增加一次 `m_topArcDecoration->setTheme(...)`。这样主题切换路径完全是现有路径的延长，测试契约不变（仅哨兵色值需同步，见 §9.2）。若未来确需三主题，再以**重载**形式增加 `styleSheet(Theme)` 而保留 `styleSheet(bool)`，不破坏现有 ABI。

### 5.3 字体如何落地

**现状**：全仓无任何字体资源（`find` 只见 `icons.qrc` / `agent_resources.qrc`），无 `QFontDatabase::addApplicationFont`、无 `QApplication::setFont`；`main.cpp::setupStyleSheet()` 只设颜色不设字体。

**方案（分步）**：
1. **必做（零资产）**：在 `ThemeManager` 增 `sansFamily()` / `monoFamily()` 返回设计稿 fallback 字符串；在 `main.cpp` 的 `QApplication app(argc, argv)` 之后调用 `app.setFont(QFont(ThemeManager::sansFamily(), 13))` 作为全局默认；在 QSS 的关键规则（`QMainWindow`、`QMenuBar`、`QTabBar::tab`、`QTreeWidget::item`、日志表）显式写 `font-family: <sansFamily>`；对**读数、耗时、坐标、时间戳、Tab 计数**用 `QFont(ThemeManager::monoFamily(), 11)` 在 `ModuleInspectorPanel` 读数标签、`ProcessTree` 第 1 列 delegate、`LogTable` 时间列、`ViewportWidget` 读数/状态标签上设置。Qt 的 font family fallback 会逐 glyph 选择系统中第一个可用 family，即使没装 IBM Plex 也会落到 Noto/PingFang/YaHei/系统默认，不崩溃。
2. **可选（像素级一致，待拍板）**：把 IBM Plex Sans/Mono（OFL）与 Noto Sans CJK SC（OFL，体积大，可只放常用子集/依赖系统）放进 `src/ui/resources/fonts/`，新增 `fonts.qrc`，在 `main.cpp` 用 `QFontDatabase::addApplicationFont(":/fonts/...")` 注册后再 `setFont`。注意：新增资源需加入 CMake（qrc 自动处理），并遵守许可证随附；浅色/深色不改变字体。
3. **字号阶梯**：11（辅助/徽标/时间戳）、12（次级）、13（正文，对应设计稿 12.5）、16（栏目标题/读数大号用 22px 特例）。QSS 避免 `12.5px`（支持不稳），统一 13px。

---

## 6. 调用流程

见 `docs/sequence-diagram.mermaid`，覆盖四条关键路径：

1. **启动/初始化**：构造 MainWindow → `setupToolBar()` 保存 `m_mainToolbar` → `setupMainLayout()` → 创建 `TopArcDecoration` → 从 ConfigManager 读 `darkTheme` → `applyTheme()` → `ThemeManager::styleSheet/tokens/palette` → `setStyleSheet` + `TopArcDecoration::setTheme/setGeometry/raise` → `ViewportWidget::applyTheme()`（画布恒深）。
2. **主题切换到重绘**：菜单/Agent `set_theme`/配置回填 → 更新 `m_isDarkTheme` → `applyTheme()` → ConfigWidgetHelper → ThemeManager 三件套 → 全局 QSS 应用 → 自绘组件注入新 panel 色并 `update()` → 子控件局部样式同步 → 日志。
3. **窗口 resize 到外卷弧重绘**：`resizeEvent/showEvent` → 基类处理 → `updateTopArcGeometry()` → `m_mainToolbar->mapTo()` 求底边 → `setGeometry/raise/update` → `paintEvent()` 用 `QPainterPath::arcTo` 画两端月牙。
4. **配置/Agent 回填**：与路径 2 复用同一个 `applyTheme()`，保证行为一致。

---

## 7. 任务列表（≤5 个，按依赖顺序）

| ID | 任务名 | 源文件 | 依赖 | 优先级 | 验收点 |
| --- | --- | --- | --- | --- | --- |
| **T01** | 主题 token 单一真源 + 全局样式改造 | `src/ui/ThemeManager.h`, `src/ui/ThemeManager.cpp`, `src/app/main.cpp`, `src/ui/CMakeLists.txt` | — | P0 | ① `ThemeTokens`/扩展 `LayoutMetrics` 编译通过；② `styleSheet(true/false)` 输出含 token 色值，深色画布/浅色画布均为 `#12151a`；③ 旧 Splitter 黑缝规则与下划线 Tab 规则已删除；④ 独立编译、不破坏 97 项 CTest 的编译基线；⑤ clang-format 通过 |
| **T02** | 顶栏外卷弧自绘组件 | `src/ui/widgets/TopArcDecoration.h`, `src/ui/widgets/TopArcDecoration.cpp`, `tests/test_toparcdecoration.cpp`, `tests/CMakeLists.txt` | T01 | P0 | ① 三种 `ArcMode` 可切换；② `setTheme()` 后 panel 色与 getter 一致；③ offscreen 下 `paintEvent` 无告警；④ 契约测试可独立编译运行（hook 先行）；⑤ Qt5/6 均无版本专属 API |
| **T03** | MainWindow 布局与主题挂接 | `src/ui/views/MainWindow.h`, `src/ui/views/MainWindow.cpp`, `src/ui/widgets/ViewportWidget.cpp` | T01, T02 | P0 | ① 外卷弧出现在工具栏底边两端、深/浅主题 panel 色一致；② 拖动 splitter / resize 窗口弧脚贴合不脱离；③ 6px 间隙与 8px 面板圆角目视一致；④ 浅色下视口画布与浮条仍深色；⑤ cornerWidget / dock 结构未变、交互无回归 |
| **T04** | 组件级视觉状态落地 | `src/ui/widgets/ModuleInspectorPanel.cpp/.h`, `src/ui/controllers/ProcessTreeController.cpp`, `src/ui/widgets/AgentActionLogWidget.cpp` | T01 | P1 | ① 流程四态色点 + 运行中高亮 + 等宽耗时右对齐；② 测量读数 22px 等宽琥珀 + 公差 + OK/NG；③ 日志级别彩色徽标 + 时间戳弱化 + 等宽数字；④ 焦点 3px 描边；⑤ 状态不依赖单一颜色（文案/图标并存） |
| **T05** | 契约同步、回归与证据固化 | `tests/test_agent_set_theme.cpp`, `tests/test_mainwindow.cpp`, `docs/acceptance-checklist.md`, `tests/CMakeLists.txt` | T01, T02, T03, T04 | P0 | ① 哨兵色值同步但断言条数不减；② 全量 CTest 97/97（或更多）+ 三关键套件通过；③ 十轮门禁口径达标（若用户要求）；④ 截图比对见 §10；⑤ 证据含工作树路径/命令/退出码 |

### 任务依赖图

```mermaid
graph LR
    T01[T01 主题token+全局样式] --> T02[T02 外卷弧自绘]
    T01 --> T03[T03 MainWindow挂接]
    T01 --> T04[T04 组件状态]
    T02 --> T03
    T02 --> T05[T05 契约同步+回归]
    T03 --> T05
    T04 --> T05
```

> 说明：T02 与 T04 都只依赖 T01，可并行；T05 依赖全部实现任务。整条链无过长线性依赖，符合"尽量独立或仅依赖 T01"的约束。

---

## 8. 共享知识 / 跨文件约定

1. **单一真源**：所有颜色来自 `ThemeManager::tokens(bool)`，所有尺寸来自 `ThemeManager::layoutMetrics()`；**禁止**在 QSS、自绘类、子控件里再散落设计稿 hex。唯一例外是设计稿明确"画布恒深"的一组常量，也要作为 token（如 `toolOverlayBg/ toolOverlayFg`）定义。
2. **常量同源**：`panelRadius == arcRadius == 8`；`baseSpacing == splitterHandleWidth == 6`；`controlRadius=6`、`badgeRadius=4`、`focusWidth=3`。改动任一处须在 `LayoutMetrics` 单点修改。
3. **命名**：类 `TopArcDecoration`、成员 `m_topArcDecoration` / `m_mainToolbar`、方法 `updateTopArcGeometry()`；遵循 `.clang-format`（LLVM/4 空格/120 列/attached braces）、`lowerCamelCase` 函数、`m_` 前缀成员、`DeepLux` 命名空间。
4. **objectName 契约**：现有 `#MainSplitter/#RightSplitter/#RightTopSplitter/#ProcessTabWidget/#LogTable/#ModuleInspectorPanel` 等 objectName 被 QSS 与测试依赖，**不要改名**。
5. **主题 API 兼容**：保留 `ThemeManager::styleSheet(bool)/palette(bool)/layoutMetrics()` 与所有 `applyTheme(bool)` 签名；不引入主题枚举/信号；`set_theme` 工具的 `light/dark` 字符串契约与 `appearance.darkTheme` 布尔持久化保持不变。
6. **QSS 优先级**：`main.cpp::setupStyleSheet()` 的全局硬编码 `QWidget{background:#2b2b2b}` 会让无 MainWindow 父级的对话框在浅色主题下仍是深色，必须删除或改为 token 化；MainWindow 自身的 `setStyleSheet` 已覆盖其子控件，但对话框覆盖不到。
7. **测试纪律**：任何测试改动不得降低强度；`test_agent_set_theme.cpp` 的 9 处哨兵仅做等值替换；新增测试须遵守 MEMORY.md「hook/探针先行、测试提交可独立编译、NF 判据挂 QVERIFY2」；offscreen + 大容量 TMPDIR 跑门禁。
8. **Qt5/Qt6**：不引入 Qt6-only API；`setDocumentMode()` 变更需分别在两版实测（QSS `border-radius` 在 documentMode 下的表现有差异）；CMake `-DUSE_QT6=ON` 与 `CMakeLists.txt:84` 的 Qt5/OpenSSL 守卫均不改变。
9. **构建/验证命令要点**（不真跑）：全新目录配置需带 `-DUSE_QT6=ON -DQt5_DIR=… -DONNXRUNTIME_DIR=/home/charles/Data/onnxruntime -DOpenCV_DIR=/usr/local/lib/cmake/opencv4 -DDEEPLUX_NATIVE_SAM=ON -DENABLE_CAMERA_BASLER=OFF -DENABLE_CAMERA_HIKVISION=OFF -DENABLE_HYMSON3D=OFF`；构建前置**大容量 TMPDIR**（`/tmp` 仅 10M tmpfs），用构建目录私有 TMPDIR + `-j8`；测试 `QT_QPA_PLATFORM=offscreen ctest --test-dir <build> -j4 --output-on-failure`（unset DISPLAY）。

---

## 9. 待明确事项（需用户/团队拍板）

### 9.1 【必须】工作树归属
当前主仓 `/home/charles/Data/Repo/DeepLux` 停在 `main`，工作区有**他人未提交改动**：`.gitignore`、`ModuleIconProvider.cpp/.h`、`MainWindow.cpp`、`test_mainwindow.cpp`，以及未跟踪的两份设计稿与计划文档。**不得在主仓直接实现本方案**。

- **建议**：从明确的基线（main HEAD 或指定 commit）新建专用 worktree，例如：
  `git worktree add /home/charles/Data/Repo/DeepLux-ui-redesign feature/ui-redesign-v25`
  并在该 worktree 内使用独立构建目录（避开现有 `build/` 的半更新态）。
- 需拍板：① 基线 commit；② 是否把他人未提交的 `MainWindow.cpp` 改动一并带入（该文件正是本方案要改的文件，**必须先确认这些改动是否会与本方案冲突或应被纳入基线**）；③ 本方案的三份 docs 目前写在主仓 `docs/`，是否随 worktree 迁移。

### 9.2 测试哨兵色值处理
`test_agent_set_theme.cpp` 用 `#f5f5f5`/`#1e1e1e` 作为主题切换哨兵。**推荐**改为新设计中的稳定真值（如 `tokens(false).page=#eef1f6` / `tokens(true).page=#0b0d11`，或 workspace `#e4e9f0`/`#14161b`），断言条数不变。备选是让 QSS 里保留旧色值作为哨兵，但会污染 token 单一真源。**需确认由谁改测试、是否算作本批次的一部分**（涉及"测试提交可独立编译"门禁）。

### 9.3 字体资源是否入库
是否接受新增 IBM Plex Sans/Mono + Noto Sans CJK 的 OFL 字体二进制（体积、许可证、打包）？**默认按"仅 family fallback"实现**，像素级一致作为可选项。

### 9.4 外卷弧默认模式与持久化
默认开启 `Outward` 还是先用 `Round/Off` 灰度？是否新增配置项 `appearance/topArcMode` 并持久化（会牵涉 ConfigManager 与 Agent 工具契约，建议**首版不持久化**，只做代码默认）？

### 9.5 浅色下 `--text-3` 的对比度
设计稿 `#7b8493` 对白 ≈3.9:1，低于 4.5:1，但仅用于时间戳/辅助弱文本，且设计稿明确"正文 ≥4.5:1"。是否接受，或加深到 `#6b7482`（≈4.6:1）？

### 9.6 门禁强度与责任人
是否必须执行**十轮**全量 CTest（成本高，历史约 21m41s/轮 10 次），还是单轮全量 + 定向 UI 用例即可？谁提供大容量 TMPDIR 与 offscreen 环境？

---

## 10. 效果验收清单（逐条对应设计稿 v2.5，可截图比对）

| # | 判据 | 对应设计稿 | 验证方式 |
| --- | --- | --- | --- |
| 1 | 深色 + 浅色两套主题结构完全一致，仅色值不同；切换无残留重影 | §双主题 | 同一窗口两主题各截图一张比对布局 |
| 2 | 浅色强调色已加深：钢蓝 `#2f6fd6`、琥珀 `#b57708`、绿 `#157a52`、红 `#c8484f`、警告 `#a06a00` | 卡片④ | 取色器核对选中 Tab / 读数 / NG / WARN |
| 3 | **画布两主题均 `#12151a` 深色**；浮条、元信息、读数不随浅色变白；画布 OK 徽标恒 `#46b585` | 卡片⑤ | 浅色主题下截图，画布区域取色 |
| 4 | 无 5px 黑缝；Splitter 间隙为 6px workspace 色；四周留白 6px | 卡片① | 测量相邻面板像素间距 = 6px |
| 5 | 面板 1px 柔和边框 + 8px 圆角；控件/Tab/树行 6px；徽标 4px | 卡片② | 放大截图量圆角像素 |
| 6 | **顶栏底边两端各 8px 向下向外外卷弧脚**，与下方 8px 面板圆角同曲率、弧线平行；可切正弧/直角对比 | 卡片① v2.5 | 深色+浅色各一张顶栏放大图；切换 ArcMode 对比 |
| 7 | 所有 Tab（流程/画布、视口、检查器、日志）统一"圆角选中底 + 主色文字"，无下划线式 | 卡片② | 逐个 Tab 截图 |
| 8 | 流程节点四态色点（绿/蓝/红/灰）+ 运行中高亮 + 等宽耗时右对齐 + 底部图例 | 卡片⑥ | 流程面板截图 |
| 9 | 测量读数 22px 等宽琥珀 + 公差 `12.000–12.800` + OK/NG 同组 | 卡片⑥ | 检查器结果区截图 |
| 10 | 日志级别彩色徽标（INFO/OK/WARN/ERROR）+ 时间戳 `#7b8493` 弱化 + 数字等宽 | 卡片⑥ | 日志面板截图 |
| 11 | 输入框/控件聚焦时 3px 钢蓝描边 | 卡片⑥ | Tab 键聚焦截图 |
| 12 | 正文对比度 ≥4.5:1（text1/text2）；状态不只靠颜色（色点+文字/图标） | 卡片⑤ | 对比度计算 + 灰度截图仍可辨状态 |
| 13 | 既有 97 项 CTest 全绿（或更多），无掉测试、无降强度；offscreen 下无自绘 widget 告警 | 约束 2 | ctest 输出 + 证据留档 |
| 14 | Qt5 与 Qt6（`-DUSE_QT6=ON`）均可编译通过 | 约束 3 | 两套 configure/build 日志 |

---

> 本方案为架构设计产出，不含代码改动。实现请在 §9.1 拍板的工作树内进行，并严格遵守 MEMORY.md 的证据链与门禁纪律。
