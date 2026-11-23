# DeepLux UI v2.5 效果验收清单

本清单逐条对应 `docs/system_design.md` §10 的 14 条判据，设计稿唯一真源为
`docs/design/deeplux-ui-redesign-v2.html`（v2.5）。「当前结论」以
`build-sam-integration/qa-v25-probe/QA_REPORT.md`（QA Round 1，HEAD `91f897d`）为基线，
并如实标注工程师随后修复、尚待 QA Round 2 复验的项目；不夸大、不把未复验项写为 PASS。

| # | 判据 | 设计稿位置 | 验证方式 | 当前结论 |
| --- | --- | --- | --- | --- |
| 1 | 深色 + 浅色两套主题结构完全一致，仅色值不同；切换无残留重影 | §双主题（`deeplux-ui-redesign-v2.html:15-62` token 定义） | 同一窗口两主题各截图一张比对布局 | QA Round 1：代码审查 PASS（未做截图）。`MainWindow::applyTheme()` 统一走 `ThemeManager::styleSheet()`，无残留局部深色标题栏；截图比对仍待 Round 2 |
| 2 | 浅色强调色已加深：钢蓝 `#2f6fd6`、琥珀 `#b57708`、绿 `#157a52`、红 `#c8484f`、警告 `#a06a00` | 卡片④（`deeplux-ui-redesign-v2.html:54-58`） | 取色器核对选中 Tab / 读数 / NG / WARN | QA Round 1：PASS。探针 5 项 token 断言全部命中（`qa_v25_probe.out`） |
| 3 | **画布两主题均 `#12151a` 深色**；浮条、元信息、读数不随浅色变白；画布 OK 徽标恒 `#46b585` | 卡片⑤（`deeplux-ui-redesign-v2.html:62` `--canvas:#12151a`） | 浅色主题下截图，画布区域取色 | QA Round 1：PASS。`ThemeManager::tokens().canvas` 与 QSS 双主题断言通过，`ViewportWidget::applyTheme()` 浅色白底分支已删除；截图取色仍待 Round 2 |
| 4 | 无 5px 黑缝；Splitter 间隙为 6px workspace 色；四周留白 6px | 卡片①（`deeplux-ui-redesign-v2.html:88` `--arc:8px` 与 `.main` 6px 留白） | 测量相邻面板像素间距 = 6px | QA Round 1：PASS。`LayoutMetrics::splitterHandleWidth = 6`、QSS handle 色断言、无 `background-color: #000`；像素测量仍待 Round 2 |
| 5 | 面板 1px 柔和边框 + 8px 圆角；控件/Tab/树行 6px；徽标 4px | 卡片②（`deeplux-ui-redesign-v2.html:15` `--r-panel/--r-ctrl/--r-badge`） | 放大截图量圆角像素 | QA Round 1：PASS（探针 metrics 断言 `8/6/4`）；截图放大测量仍待 Round 2 |
| 6 | **顶栏底边两端各 8px 向下向外外卷弧脚**，与下方 8px 面板圆角同曲率、弧线平行；可切正弧/直角对比 | 卡片① v2.5（`deeplux-ui-redesign-v2.html:107-119` `.topframe::before/::after`、arc-round、no-arc） | 深色+浅色各一张顶栏放大图；切换 ArcMode 对比 | QA Round 1：PASS。像素探针验证 Outward 双脚绘制/中部透明、Round 圆角带、Off 全透明，`WA_TransparentForMouseEvents` 生效；契约用例 `test_toparcdecoration` 6/6 |
| 7 | 所有 Tab（流程/画布、视口、检查器、日志）统一「圆角选中底 + 主色文字」，无下划线式 | 卡片②（`deeplux-ui-redesign-v2.html:177-179` `.tab.on`） | 逐个 Tab 截图 | QA Round 1：PASS。探针解析全部 `QTabBar::tab:selected` 规则，无 `border-bottom`/`underline`；逐 Tab 截图仍待 Round 2 |
| 8 | 流程节点四态色点（绿/蓝/红/灰）+ 运行中高亮 + 等宽耗时右对齐 + 底部图例 | 卡片⑥（`deeplux-ui-redesign-v2.html:138-139` 四态色点、`:203-204` `.legend`） | 流程面板截图 | QA Round 1：部分 PASS（色点/等宽耗时/tooltip 已实现，**底部图例未实现，运行中无可见文字**）。本轮已补运行中右列可见文字「运行中」（该行不显示耗时）与四态图例（色点+文字双编码），定向用例 `test_mainwindow::testProcessTreeShowsVisibleRunningStatusAndLegend` 3 passed、`test_processtreeorder` 7 passed；**待 Round 2 截图复验** |
| 9 | 测量读数 22px 等宽琥珀 + 公差 `12.000–12.800` + OK/NG 同组 | 卡片⑥（`deeplux-ui-redesign-v2.html:247-251` `.result`，示例公差值仅作版式参考） | 检查器结果区截图 | QA Round 1：FAIL（仅 22px 等宽琥珀，缺公差/OK/NG）。**已修复待 Round 2 复验**：`ModuleInspectorPanel::refreshResults()` 接入真实 `specUpperLimit` 与 `is_pass`，无真实数据时不显示、未编造示例值；`test_moduleinspectorpanel` 16/16 passed（修复前红灯） |
| 10 | 日志级别彩色徽标（INFO/OK/WARN/ERROR）+ 时间戳 `#7b8493` 弱化 + 数字等宽 | 卡片⑥（`deeplux-ui-redesign-v2.html` 日志面板徽标样式） | 日志面板截图 | QA Round 1：PASS。`MainWindow::onLogAdded`、`AgentActionLogWidget` 均实现级别文字+底色+等宽字体、时间戳 text3 + mono；截图仍待 Round 2 |
| 11 | 输入框/控件聚焦时 3px 钢蓝描边 | 卡片⑥（`deeplux-ui-redesign-v2.html:239` `.input.focus` 3px accent 环） | Tab 键聚焦截图 | QA Round 1：FAIL（`focusRing` 深 `#263143` / 浅 `#eaf0fb`，对比度 1.13:1 / 1.05:1 < 3:1）。**已修复待 Round 2 复验**：`t.focusRing = t.accent` 从 accent 派生，无新硬编码色；探针复测浅 3.67:1 / 深 5.40:1、`PROBE_FAILURES=0`，3px 宽度断言仍通过 |
| 12 | 正文对比度 ≥4.5:1（text1/text2）；状态不只靠颜色（色点+文字/图标） | 卡片⑤（对比度 token）、卡片⑥（状态色点+文字） | 对比度计算 + 灰度截图仍可辨状态 | QA Round 1：正文 PASS（深 14.00/6.63，浅 15.04/6.39）；状态部分 PASS（流程树状态仅 tooltip）。本轮运行中「运行中」可见文字与四态图例文字已补齐，灰度截图复验仍待 Round 2 |
| 13 | 既有 97 项 CTest 全绿（或更多），无掉测试、无降强度；offscreen 下无自绘 widget 告警 | 约束 2 | `ctest` 输出 + 证据留档 | QA Round 1：未达成。135/135 执行、9 failed（`/dev/fd/63` 进程替换、PTY 缺失、`QLocalServer` EINVAL、相机 SDK、预存陈旧断言）；无排除用例、无降低断言强度。`test_agent_set_theme` 的 37 条 `QVERIFY` 未减。待 QA Round 2 统一门禁 |
| 14 | Qt5 与 Qt6（`-DUSE_QT6=ON`）均可编译通过 | 约束 3 | 两套 configure/build 日志 | QA Round 1：仅 Qt5 验证。本机无 Qt6，`-DUSE_QT6=ON` 触发 CMake 回退 Qt5.15.3 警告，Qt6 编译未验证；本轮增量编译同样在 Qt5.15.3 `build-sam-integration` 完成 |

## 备注

- Round 1 全量 CTest 与探针证据目录：`build-sam-integration/`（`qa-v25-ctest1.log`、`qa-v25-build1.log`、`qa-v25-build2.log`、`qa-clangformat.log`、`qa-v25-probe/`）。
- 本轮定向验证不等于全量门禁通过；最终结论以 QA Round 2 报告为准。
- QA Round 1 指出的 `docs/acceptance-checklist.md` 缺失项由本文件补齐。
