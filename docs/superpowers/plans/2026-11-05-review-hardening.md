# 评审整改与加固实施计划（R0–R5）

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** 收口 2026-11-04 全面评审发现的 P1/P2 问题：并发与退出安全、worker 亲和可强制契约、验收证据链可信度、构建/部署门禁、文档单一事实源；为已合入的执行顺序布局（B1–B5）补上安全与验证边界。

**来源与责任边界：** 本计划由主理人汇编，技术内容分别来自已采信的三份成员产出——架构评审（高见远，2026-11-04）、测试与 CI 验证计划（严过关，2026-11-05）、文档与仓库治理计划（许清楚，2026-11-05）。批次划分与依赖为编排结论；各任务细化到文件/行号与验收判据，代码级伪码在实施各批次时按任务展开。

**修订记录：**
- **v1.15（2026-11-10，T2.6 P2 整改：真实窗口用例判别性；仅改测试，仍未收口）**：① **评审 P2**：`test_mainwindow.cpp:4815` 及迟到通知后的断言只比较图像内容，五次任务输出完全相同 —— 即使错误接受迟到通知也只是重新显示最新槽位中的同一张图；评审用临时故障库强制实际 `matchesIdentity()` 恒返回 `true`，该用例仍通过（`actualJob=5 expectedJob=1 runMatches=0 return=true`、`Totals: 3 passed, 0 failed`），复现日志 `/tmp/deeplux-4fe4ede-review.doqBRX/mainwindow-bypass.log`（评审侧提供，本沙箱不可访问）。**这是测试缺口，不是基线产品缺陷的 NF 证据**；裁定最小修正、仅改测试、不新增信号参数、不做生产修复、不制造 NF 红灯；其余审核项已确认通过。② **判别性补齐**：探针增加 `distinctImages` 开关与 `runs` 计数，第 k 次输出 `QColor(min(255,20k),40,60)` 并把 `k` 写入 run 级快照 `t26_k`，断言「画面/槽位帧来自最后任务、且不等于第 1 个 job」；用 `QSignalSpy` 观察真实 `DisplayManager::dataDisplayed`，记录 `displayedBeforeLate` 并断言迟到通知后**渲染事件数不变**（身份校验失效时该计数变 6 而失败）。`distinctImages` 默认 `false`；探针的**历史填色行 `image.fill(QColor("#22C55E"))` 原样保留**（`a902a0d` 引入、早于 T2.6），开启时仅在其后覆盖。③ **补丁版本更正（如实记录）**：v1 补丁（sha256 `5c7f174e…` / 107 行）虽在独立工作树三段式已证判别性，但落地时发现**删除了 1 行早于 T2.6 的历史代码**（`PRE_T26_HISTORICAL_DELETIONS=1`）且链式 `value().value().toInt()` 断行**未过 clang-format**（`FMT_ADDED_rc=1`），故**未提交**；v2 补丁（sha256 `1450f5b6…` / 102 行，`41 insertions(+), 3 deletions(-)`）改为历史行原样 + 一行 `QVariantMap lastSnapshot`，`PRE_T26_HISTORICAL_DELETIONS=0`、`FMT_ADDED_rc=0`、`git clang-format` 无 diff、`DIFFCHECK_rc=0`，**交付树实际 diff 与之逐字节一致**（`cmp` 返回 0）。④ **三段式负验证（v2 交付态代码）**：独立工作树 `/var/tmp/t26-p2-v2-wt`（detached `4fe4ede`）+ 独立构建 `/var/tmp/t26-p2-v2-build`；脚本 `/var/tmp/t26-p2-v2-verify.sh`（sha256 `173db427…`）；生产旁路补丁 `/var/tmp/t26-p2-inject.patch`（sha256 `8eb8a849…` / 21 行，**仅独立工作树**）；`ldd` 三次均指向独立 `libdeeplux_{core,ui}.so.1`。结果：A 旧测试+旁路 **5/5 通过**（缺口独立复现）、B v2 测试+旁路 **0/5**（`displayedSpy.count(): 6 vs 5`，`Loc: test_mainwindow.cpp(4861)`）、C v2 测试+恢复生产 **5/5 通过且 `bypass=0`**；`B_FAIL_ASSERT_LINES=5`、交付工作树全程未切换缺陷态。⑤ **交付门禁（提交态 `37903c9`、`STATUS=[]`、`PROD_DIFF=[]`）**：脚本 `/var/tmp/t26-p2-delivery-gate-v2.sh`（sha256 `9c4e1486…`）自含全部命令，日志 `/var/tmp/t26-p2-gate-out/`；`FMT_CONTRACT_rc=0` / `FMT_MW_ADDED_rc=0` / `GIT_CLANG_FORMAT_DIFF=[clang-format did not modify any files]` / `DIFFCHECK_rc=0`；**全新工作区外构建目录** `/var/tmp/t26-p2-gate-build` 下 `CONFIGURE_rc=0`、`BUILD_rc=0`、`[100%] Built target DeepLux`；相关套件 **4/4**（契约 5 passed、mainwindow 86 passed / 1 基线既有 QSKIP、coalescer 19 passed、service 22 passed）；**一次全量 CTest `100% tests passed, 0 tests failed out of 97`**（`CTEST_rc=0`）；四用例各 ×20 = **80/80**；`FAIL_KEYWORD_STRICT_FILES=0`。**attempt 1 如实记录**：首次门禁在交付树内 `build/` 增量目录上 CMake **Generate** 阶段报 `Cannot open file for write … progress.make.tmpa8769` / `Inappropriate ioctl for device`，`CONFIGURE_rc=1`（而 `BUILD_rc=0`、97/97 通过），日志保全于 `/var/tmp/t26-p2-gate-attempt1/`；为不携带未解释的非零退出码送审，正式门禁改用全新目录完整重跑。**十轮连续门禁仍留作 R2 整批验收，本轮未执行**。⑥ **交付两提交**（测试与处置记录分提交、工作树干净、零生产改动）：`37903c9`（`test: make T2.6 real-MainWindow regression discriminate an identity bypass`，1 文件 / +41 −3）、`221ec3f`（`docs: record T2.6 P2 discriminating-gap remediation`，1 文件 / +61）；链 `… → 42ed898 → 4fe4ede → 37903c9 → 221ec3f`。⑦ **状态**：**T2.6 仍不算收口**，待评审对本 P2 整改的收口复审，通过后再进入 `T2.5`；结论措辞仍为「已覆盖时序中未观察到显示错配，尚未证实计划中的缺陷；内部回读偏差已记录」；T2.7 WIP `be90921` 未合入、不作硬前置；**R2 整批未完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.14（2026-11-09，T2.6 裁定②实施；仅测试＋处置记录，尚未收口）**：① **裁定**：采用②，允许进入「仅测试＋处置记录」的实施，**不新增信号参数、不做生产修复、不制造 NF 红灯**；当前尚不算 T2.6 收口。起点与顺序固定 `T2.6 → T2.5 → T2.8 → T2.9`，T2.7 继续隔离、共享执行路径暂不并行改生产代码。基线 `e548c10`。② **前提核实的三处证据边界修正（评审指出，已全部如实更正）**：(a) A 变体放行后仅泵有限轮事件、`finishedNotifies=4 renders=0`，`validDropped=0` 不能证明第 5 任务有效帧未丢 → v3 探针（`/var/tmp/t26-probe-v3.patch` sha256 `fd8f5ffb…` / 686 行）改为确定性等待 `completed==5` + 消费最终通知直到 `finishedNotifyCount==5 && renderedFrames` 非空，并把最后任务渲染身份 / 图像像素 / `snapshotK==5` / `lateAccepted=0` / `validDropped=0` 固化为断言，日志 `T26-SUMMARY … batch=2 … finishedNotifies=5 renders=1 … completed=5 lastRenderedJob=5`；(b) 撤回「结构上互斥、必然覆盖后果」过强结论 —— `RunEngine.cpp:2574-2578` 的 `m_displayJobId.store()` 与随后加锁 `clearLatestDisplayFrames()` 是**两步非原子转换**，中间窗口存在但**不等于已证实造成显示缺陷**，A/B 只覆盖两种特定交错、不能推广为所有交错均安全；(c) `T26-STATIC-ENUM.md:57`「传 0 保留高水位」为事实错误 —— `setExpectedIdentity()` 的 `m_jobId = jobId;` 无条件执行，传 0 会**清零**高水位，保留高水位的是 `clearExpectedIdentity()`，主报告与静态报告已统一。③ **结论口径**：「**已覆盖时序中未观察到显示错配，尚未证实计划中的缺陷；内部回读偏差已记录**」；「新增信号参数导致基线编译失败」按裁定**不算 NF 红灯**，原计划 `:147` 的 `jobSerial` 信号负载方案本轮不实施。④ **交付链固化（纯测试，`+786` 行、零生产改动）**：新增 `tests/test_flowidentitycontract.cpp`（621 行，A/B 两变体 + 帧身份参数判别 3 用例）、`tests/test_mainwindow.cpp`（+164 行，`testDelayedQueueThroughRealMainWindowConnections` 走 `MainWindow.cpp` 自身真实连接、不复制槽逻辑）、`tests/CMakeLists.txt`（+1 行注册）。冻结为断言：连续 ≥5 短 job + GUI 延迟队列后最后任务实际渲染身份 / 图像首像素 / run-level 快照、`lateAccepted=0`、`validDropped=0`、`displayFrameReady` 参数 + `matchesIdentity()` 为身份事实源；**不固化**当前错配次数（`mismatch`/`hwWrong`/`identityDrops` 只 log）与当前信号签名。收尾 guard 沿用「未 join 时 `finish()` 绝不返回」不变量。预验证补丁 `/var/tmp/t26-contract-tests.patch`（sha256 `01e78ca…` / 828 行）→ 交付补丁 `/var/tmp/t26-delivery-tests.patch`（sha256 `6bdec72a…` / 835 行），差异**仅 clang-format 排版**（既有 `test_mainwindow.cpp` 全文件本有 19747 行历史格式违规，只格式化新增行范围、历史行零改动）。⑤ **验证**：`/var/tmp/t26-delivery-gate.sh` 自含全部检查命令，环境 `unset DISPLAY` + `QT_QPA_PLATFORM=offscreen` + `TMPDIR=/var/tmp/deeplux-ctest-tmp`；三次执行全绿且日志全保留（落地预验证 / 脚本计数口径修正重跑 / 提交态正式门禁）。正式门禁 `HEAD=42ed898`、`STATUS=` 干净：`FMT_CONTRACT_rc=0`、`FMT_MW_ADDED_rc=0`、`DIFFCHECK_rc=0`、`CONFIGURE_rc=0`、`BUILD_rc=0`；相关套件 **4/4**（契约 5 passed、mainwindow 86 passed / 1 基线既有 QSKIP、coalescer 19 passed、service 22 passed）；**一次全量 CTest `100% tests passed, 0 tests failed out of 97`**（`tests/CMakeLists.txt:463` 自动 `add_test` 使基线 96 → **97**，不得沿用「96/96」）；新增用例 4×20 = **80/80**；`FAIL_KEYWORD_STRICT_FILES=0`。批次 1 的 `CTEST_REGISTERED=88` 为**脚本计数口径缺陷**（CTest `#1`–`#9` 输出 `Test  #` 双空格，`grep '^  Test #'` 漏计 9），修正后 `CTEST_LISTED=97`；`FAIL_KEYWORD_FILES=2` 为 `Disabled` 字面误报（configure 配置说明 + 测试函数名），严格扫描 0。**十轮连续门禁仍留作 R2 整批验收，本轮按裁定未执行**；80 次单用例为附加稳定性证据、不冒充十轮门禁。日志 `/var/tmp/t26-delivery-gate-out{,-v2,-final}/`，证据 `r2-nf-evidence.md` 第 9 节。⑥ **交付两提交**（测试与处置记录分提交、工作树干净、零生产改动）：`42ed898`（`test: add T2.6 frame-identity behavior-contract regressions`，3 文件 / +786）、`4fe4ede`（`docs: record T2.6 frame-identity behavior-contract disposition`，1 文件 / +106）；链 `… → e548c10 → 42ed898 → 4fe4ede`；纯文档提交按 `a0ad393`/`e548c10` 先例不重跑门禁。⑦ **状态**：**当前尚不算 T2.6 收口**，待评审收口复审，通过后再进入 `T2.5`；T2.7 WIP `be90921` 未合入、不作硬前置；**R2 整批未完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.13（2026-11-09，复核批准；R2 局部收口）**：评审复核 `94658ca → 1ab8787` **通过，P1 / P2 均可关闭，未发现新的阻塞项**。① **P1 闭合**：`tests/test_flowexecutionservice.cpp:335` 的 guard 仅在成功 join 后解除保护；评审独立验证实际 guard 的显式收尾与析构路径，超过 15 秒后均等待到 `active=0` / `joined=1` 才返回；缩短阈值的等价探针也验证了无法退出时直接终止进程。② **P2 闭合**：证据文档已更正执行来源（7.7），新门禁脚本 `/var/tmp/t26-final-gate.sh` 确实包含格式检查、构建及回归命令。③ **验证通过**（评审独立实跑与逐项核对）：服务套件 **22/22**；整改后原始日志逐项核对 **10 × 96/96**、服务套件 **10/10**、契约专项 **80/80**；格式与差异检查通过、交付工作树干净、**零生产代码改动**。④ **裁定**：**批准 T2.3 guard 整改及 T2.4 方案二本轮收口**，可继续 R2 剩余任务；**T2.7 仍保持隔离**（`be90921` 未合入、不作硬前置），**R2 整批尚未完成** —— 本轮仅为 T2.3 / T2.4 局部收口，批次验收门禁（本文件 `:156`：`git revert` 抽查、整批连续 10 次门禁等）待整批完成后执行。⑤ **R2 剩余任务清单**（T2.1 / T2.2 见证据文档第 1 / 2 节已收口；T2.3 / T2.4 本轮收口）：`T2.5` worker 异常兜底（P2）、`T2.6` 帧身份随信号携带（**P1**）、`T2.8` `CancellationToken` 语义（P2）、`T2.9` runId 跨线程 snapshot（P2）；`T2.7` 保持隔离不推进。起点与顺序待评审指定（建议按 P1 优先从 `T2.6` 起，或继续沿用计划顺序）。⑥ 交付提交 `e548c10`（`docs: record review approval of T2.3 guard fix and T2.4 closure`，1 文件 / +16 −2，纯文档状态入档，按 `a0ad393` 先例不重跑门禁）；链 `… → 94658ca → 1ab8787 → e548c10`。证据 `r2-nf-evidence.md` 8.7。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.12（2026-11-09，按 `57f8438` 复核的二次整改；整体收口仍待批准）**：① 评审复核 `57f8438` 后裁定「仍有 1 项 P1，**暂不批准本轮整体收口**」；助手上一轮提出的两点复核说明均可接受。两点裁定：**接受独立工作树探针对 `pending withdrawn` 的本次核验**（已核对补丁哈希、隔离库路径、两分支各 20 次日志、独立重跑两探针通过），但**它不是交付链的持续 CI 覆盖**，后续修改相关路径需重新验证；**接受完整重跑的十轮门禁**（已逐份核对当前全部 96 项无缺项，不是沿用 `BkMXrt` 首次 `run-1`；服务套件 10 轮、契约用例 80 次与原始日志一致）。② **P1（评审独立复现）**：`tests/test_flowexecutionservice.cpp:258` 在 `finish()` 开头即 `armed=false`，有界诊断（10s+15s）超时后返回 false；析构兜底只 `qFail()` 后返回 —— 两条路径都让栈继续展开而 worker 仍在途。评审输出 `ACTUAL-GUARD-DEADLINE finished=0 active=1 armed=0` / `ACTUAL-GUARD-DESTRUCTOR returned=1 active=1`。③ **最小修正**：不变量改为「**未 join 时 `finish()` 绝不返回**」——`armed` 仅在成功 join 后清除；诊断超时只发 `qWarning`，随后无界等待实际退出（由外层 watchdog：CTest `TIMEOUT` / `timeout -k` 限时）；60s 硬上限仍未 join 则 `qCritical` + `std::abort()` 直接终止进程、不栈展开；析构改为 `(void)finish()`；四个正常路径恒真 `QVERIFY2(guard.finish(), ...)` 改为显式 `guard.finish();`。④ **负验证（独立工作树 `/var/tmp/t25-guard-p1-wt`，detached `57f8438` + 独立构建，patch `/var/tmp/t25-guard-p1-probe.patch` 440 行 sha256 `1e720d12c332be53…` 不进交付链）**：旧/新 guard 定义均**逐字提取**自受审提交与整改后交付源码，仅把三个 deadline 字面量换成运行期 getter；另设一组直接实例化 `57f8438` 中**原封不动**的 `ServiceContractCleanupGuard` 用真实 10s/15s 阈值。结果：A 实际 guard **1/1** 逐字复现 `finished=0 active=1 armed=0`；B 旧 guard 快速阈值 **20/20** 同值；C 旧 guard 析构 **20/20** `returned=1 active=1` / `rc=1`；D 新 `finish()` **20/20** `active=0 joined=1 diagHit=1 earlyReturn=0`；E 新析构 **20/20** 同值（证明不提前返回）；F worker 永不退出 **20/20 `rc=134`**、日志含 `terminating the test process`，`P1-ABORT-UNREACHABLE` 出现 **0** 次（无栈展开）。⑤ **P2 更正**：证据文档 7.7 把格式/差异/全量构建归入 `gate2.sh a` 不符（`gate2.sh` 不含这三条命令）；已增补「执行来源更正」并在表格三行标注——三项来自初版 `t24-final-gate.sh:19,21,25`（中断、不采信）与重跑时调用 `gate2.sh a` **之前的外层独立命令**（`build2.log`）。**十轮 CTest 结论不变**。⑥ **整改后全量回归（不沿用上一轮）**：`/var/tmp/t26-final-gate.sh` 把全部命令收在脚本内、分 a/b 两个前台批次；`FMT_rc=0` / `DIFFCHECK_rc=0` / `BUILD_rc=0`、全量连续 10 次 CTest **10/10**（每轮 `0 tests failed out of 96`）、服务套件 **10/10**（`22 passed`）、四个契约用例各 ×20 **80/80**；独立扫描 100 份日志无 `FAIL!`/`Not Run`/`Disabled`，`GATE10_NONZERO=0`/`SUITE_NONZERO=0`/`CASES_NONZERO=0`。⑦ **交付两提交**（测试与处置记录分提交、工作树干净）：`94658ca`（`test: never unwind the stack while the service worker is still active`，1 文件 / +70 −22）、`1ab8787`（`docs: record P1 stack-unwind fix, P2 gate-source correction and post-fix gate`，1 文件 / +91 −4）；链 `… → 57f8438 → 94658ca → 1ab8787`；零生产改动。证据 `r2-nf-evidence.md` 第 8 节。⑧ **本轮整体收口仍待评审复核**（不改写为已批准）；T2.7 WIP `be90921` 未合入、不作硬前置；**R2 整批未完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.11（2026-11-06，T2.3 guard P1 修正 + T2.4 方案二收口）**：① **裁定**：T2.4 采用第二种，固化为 Service 层行为契约，不做生产修复、不制造 NF 红灯；但先补齐 T2.3 收尾 P1 —— 评审独立复现 `stateAfterGuard=Idle` 而 `activeAfterGuard=true`，证明只等 `state()==Idle` 的 guard 在「job 已出队、state 仍 Idle」的启动窗口会析构而 worker 仍在途，被捕获的栈变量不安全；要求以「实际任务结束」及必要时 `shutdown()` 成功 join 为收尾依据。顺序为：修正 guard 并验证失败路径 → 固化 T2.4 契约 → 重跑相关套件与全量回归。② **口径更正（按裁定）**：v1.10 与工作日志中「三项全部成立，缺少 `m_startSettled=true; m_startOk=false` 赋值不构成可复现缺陷，不需要生产修复」一类表述，后续统一按裁定写为 **「三项预期行为已满足，尚未证实计划中的缺陷」**，不得写成「缺陷前提成立」；历史文字原样保留、本条为更正说明。③ **T2.3 guard P1（测试提交 `1a76293`，1 文件 / +48 −13）**：初版 guard 改为统一 `finish()` —— 断连 → 无条件放行屏障/清钩子 → 回收启动线程 → `stop()` → 有界等待 `!isActive()`（覆盖启动窗口）→ 循环 `shutdown()` 直到成功 join → 返回 `joined && !isActive()`；正常路径 `QVERIFY2(guard.finish(), ...)`，失败路径析构兜底 `QTest::qFail`。独立工作树 `/var/tmp/t23-guard-verify-wt`（detached `b3927af`）+ 独立构建 `/var/tmp/t23-guard-verify-build`，patch `/var/tmp/t23-guard-verify-probe.patch`（163 行，不进交付链），后台任务 `DYaTRN`：旧 guard **20/20** `stateAfterGuard=0 activeAfterGuard=1 joined=0`（P1 精确复现）、修正后逻辑 **20/20** `activeAfterGuard=0 joined=1`、强制断言提前返回 **20/20** `rc=1 / FAIL=1` 且 guard 仍安全 join。④ **T2.4 分支覆盖探针（独立工作树，test-only 注入，不进交付链）**：`/var/tmp/t24-branch-probe-wt`（detached `1a76293`）+ `/var/tmp/t24-branch-probe-build`；`ldd` 指向独立 `libdeeplux_core.so.1`；patch `/var/tmp/t24-branch-probe.patch`（538 行，sha256 `d2fd9b878877dfd2…`），含 `FlowExecutionService.{h,cpp}` 的 **test-only pre-dequeue barrier**（仅独立工作树存在）与两个分支探针。以 **进入/放行/完成屏障** 替代固定 600ms 延迟；用 `Logger::logs("Service")` 的日志计数增量做机器可核验的分支断言。结果：全套（含探针）`Totals: 24 passed, 0 failed, 0 skipped, 0 blacklisted`；`testT24ProbePendingWithdrawn`（`withdrawn=true`，pending 尚未出队）**20/20 `rc=0`**，`testT24ProbeStopRequested`（`withdrawn=false`，已出队）**20/20 `rc=0`**，`NONZERO_RUNS=0`，外部 `timeout -k 5 60` 未触发；两份探针 20/20 恒为 `startResult=0 hookRuns=1 oldRuns=0 restartRuns=1 state=0 active=0` —— 即撤回、恢复启动、旧任务不执行三项均成立。40 份日志独立扫描 FAIL/skipped/Not Run 均 0，每份 `3 passed, 0 failed`。⑤ **交付链覆盖边界（如实记录）**：交付链仅能用现有 `setStartHandshakeHookForTest`（位于 `runJob()`，即 `workerLoop()` 出队之后）确定性覆盖 `stop requested`；`pending withdrawn` 需要出队前注入点，而 `FlowExecutionService` 无公开测试钩子可在此处插入。按「不做生产修复、仅提交测试与处置记录」**未在交付链新增生产注入点**，该分支由独立工作树探针覆盖并存档。⑥ **交付链固化（仅 `tests/test_flowexecutionservice.cpp`）**：guard 泛化重命名为 `ServiceContractCleanupGuard`（新增 `barrierRelease` / `clearHooks` / `starter` 统一 join，T2.3 与 T2.4 共用同一收尾），新增 `testStartHandshakeTimeoutStopsDequeuedJobBeforeModulesRun()` 与 `testHandshakeTimeoutDoesNotLeaveResidualPendingState()`；有效断言覆盖 `startSingle()` 在 100ms 上限内返回 false 且不阻塞调用方、job 已出队进入启动协议、旧任务模块 0 次执行、`jobFinished(stopped=true)`、`!isActive()` / `state()==Idle`、超时期间第二次启动被拒（无排队 pending）、清除钩子后恢复启动成功、连续两次启动均成功（`m_startSettled/m_startOk` 残留不污染）。⑦ **最终门禁全绿**：`FMT_rc=0` / `DIFFCHECK_rc=0` / `BUILD_rc=0` / 全量连续 10 次 CTest **10/10**（每轮 `100% tests passed, 0 tests failed out of 96`，70.31–80.27s）/ 服务套件 ×10 **10/10**（每轮 `22 passed, 0 failed`）/ 四个契约用例各 ×20 **80/80 `rc=0`**；`GATE10_NONZERO=0`、`SUITE_NONZERO=0`、`CASES_NONZERO=0`；独立扫描 10 + 10 + 80 份日志无 `FAIL!` / `Not Run` / `Disabled`，80 份单用例日志每份 `3 passed, 0 failed`。初版后台门禁 `BkMXrt` 在 `run-1` 后被会话切换中断、部分结果**不采信**，改用 `/var/tmp/t24-final-gate2.sh` 分 a/b 两个**前台批次**重跑完整 10 轮（如实记录于 7.7）。日志 `/var/tmp/t24-final-gate-out/`，证据 `r2-nf-evidence.md` 7.7 节。**交付三提交**（测试与处置记录分提交、工作树干净）：`1a76293`（T2.3 guard P1 修正，1 文件 / +48 −13）、`1769ad6`（T2.4 契约测试，1 文件 / +186 −13）、`57f8438`（第 7 节处置记录，1 文件 / +120 −3）；链 `… → b3927af → 1a76293 → 1769ad6 → 57f8438`。⑧ **T2.7 WIP（`be90921`）继续独立保留、未合入（`merge-base --is-ancestor` = NO）、不作为硬前置；R2 整批未完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.10（2026-11-06，T2.4 前提核实完成）**：① 按裁定先实证三项行为，**结论：三项全部成立，缺少 `m_startSettled=true; m_startOk=false` 赋值不构成可复现缺陷，不需要生产修复**。静态依据：`enqueue()` 超时 `return false` 时两标志残留 false/false，但下一次 `enqueue()` 的 `:106`–`:107` 会重置二者，残留值不污染下一次握手；旧 job 迟到的 `settleStart(true)` 发生于 `runJob()` 内，此时 `currentJob()!=None`，任何并发 `enqueue()` 被 `:100` 拒绝，等旧 job 收尾清零 `m_job` + `commitState(Idle)` 后新 `enqueue()` 才可能成功且会自行重置握手标志，故不存在「迟到 settle 污染下一次握手」的可达窗口；超时分支设的 `m_stopRequested=true` 在 worker 取走 job（清标志）之后，旧 job 醒来后 `runSingleJob()` `:413` 在模块边界前检查并 `stopped=true` 返回，模块一次都不执行。② 动态实证（严格隔离）：独立工作树 `/var/tmp/t24-probe-wt`（detached `b3927af`）+ 独立构建 `/var/tmp/t24-probe-build`，`ldd` 指向该目录 `libdeeplux_core.so.1`，脚本 `/var/tmp/t24-probe-build.sh`，patch 存档 `/var/tmp/t24-probe-precondition.patch`（152 行，不进交付链）；两个探针用例各 20 次共 **40/40 `rc=0`**、`NONZERO_RUNS=0`、外部 `timeout -k 5 60` 未触发；全套（含探针）`22 passed, 0 failed`。③ 三项证据：`testT24ProbeTimeoutLeavesNoResidualJob` 20/20 恒为 `elapsedMs=100 immediateRestart=false runs=0 finishedCount=1 state=0(Idle) isActive=false`（① 超时后无残留任务）；`testT24ProbeRestartAfterTimeoutAndNoLateExecution` 20/20 恒为 `runs=1 finishedCount=2 state=0 isActive=false`（② 下一次启动正常、③ 旧任务不会迟到执行：两次 400ms 迟到观察窗口后执行次数仍分别为 0 与 1）。日志 `/var/tmp/t24-probe-out/`。④ 探针确定性覆盖 `enqueue` 超时的「stop requested」分支；「pending withdrawn」分支依赖 worker 调度延迟 >100ms，无法确定性构造，其逻辑为 `m_pendingJob=None` 后 worker 醒来无 job 继续等待，静态等价于无残留任务，**不制造不可复现红灯**。⑤ **未做生产修复、未写 NF 红灯、未在交付工作树切换任何状态**；交付分支仍为 `b3927af`、工作树干净、`git diff --check rc=0`；`be90921`（T2.7 WIP）仅在 `wip/t2.7-wake-channels-do-not-merge`，非 HEAD 祖先、未合入。⑥ **待用户裁定 T2.4 收口方式**（判定「三项前提成立、无需改动」直接收口／或像 T2.3 一样固化为行为契约回归用例／其他）；**R2 整批未完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.9（2026-11-06，T2.3 方案一收口）**：① **前提核实**：`FlowExecutionService::commitState()` 从 `acd29e8` / `96e02fa` / `a0ad393` 一直是 `m_state.store(atomic) + 锁外 emit`，5 个调用点全在锁块外；`waitForResumeOrStop()`（`:526`–`:546`）在独立锁块清 `m_pauseRequested` 后锁外 `commitState(Paused)`，再进入 `m_wake.wait` 谓词循环；`continueRun()` 用锁内谓词 `m_resumeRequested` 保存恢复请求 —— 计划所述「持锁 emit 导致 DirectConnection 自死锁／暂停提交窗口丢恢复」**前提不成立**。独立工作树 `/var/tmp/t23-probe-wt` + 独立构建 `/var/tmp/t23-probe-build` 两个探针各 20 次、**40/40 全绿**（`NONZERO_RUNS=0`，外部 `timeout -k 5 60` 未触发，`ldd` 指向独立 `libdeeplux_core.so.1`），用户核对汇总并独立复跑通过。② **评审裁定方案一**：T2.3 改为「行为契约／回归保护」，不做生产重构、不制造 NF 红灯、**无生产修复提交**，仅提交测试与处置记录。③ 固化：`tests/test_flowexecutionservice.cpp` 新增 RAII `T23ContractCleanupGuard`（任何断言提前返回时先断连、`stop()`、有界等待 Idle，避免槽引用已销毁栈变量）与两个契约用例（恢复被接受、模块继续执行、`jobFinished(stopped=true)`、状态回 Idle）。④ 重跑验证全绿：格式 `FMT_rc=0`、`git diff --check rc=0`、全量构建 `BUILD_rc=0`、全量 CTest `100% tests passed, 0 tests failed out of 96`（89.91s）、服务套件 ×10 每轮 `20 passed`、两新用例各 ×20 共 **40/40 `rc=0`**、`NONZERO_LINES=0`；独立扫描原始日志无 FAIL/skipped/Not Run。证据 `r2-nf-evidence.md` 第 6 节、`/var/tmp/t23-gate-out/`。⑤ 交付两提交（测试与记录分提交）：`1798f08`（test，1 文件 / +111）、`b3927af`（docs，1 文件 / +72 −1），工作树干净；链 `… → a0ad393 → 1798f08 → b3927af`。⑥ **T2.4 待核实**：按裁定先实证「超时后无残留任务／下一次启动正常／旧任务不会迟到执行」，再决定是否修复；缺少 `m_startSettled=true; m_startOk=false` 赋值本身不构成缺陷证据。⑦ T2.7 WIP（`be90921`）继续独立保留、未合入；**R2 整批未完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.8（2026-11-06，#5 P2 记录更正与 R2 裁定）**：① 评审指出 1 项 P2（无阻塞性代码问题）：`r2-nf-evidence.md` 5.5 节把 #5 NF 缺陷变体记为「临时工作树」，但 `/var/tmp/t21-fix-verify.sh:4` 实际为 `cd /home/charles/Data/Repo/DeepLux-hardening`，**在交付工作树内**改写源码、在交付 `build/` 重编、跑 60 次、再从备份 `cp` 恢复；5.1 / 5.3 / 5.4 同类诊断表述同样不实。已如实更正四处并新增 5.5.1「隔离纪律偏差」记录（事实、性质、影响评估、后续禁令），文件开头「约定」补显式禁令：**以后不得在交付工作树切换缺陷态**，缺陷态／诊断态一律在独立临时工作树或工作区外副本 + 独立构建目录内进行，记录须写明实际工作树路径与脚本行号。② 该偏差未污染交付链（`567b363`、门禁 `AvKq6Y` 均基于修复版 sha256 `8c7ede…`，`git diff --check` 通过、工作树干净），按裁定**纯文档更正不重跑十轮**。③ 评审其余核验通过（十份原始日志均含当前清单 96 个唯一测试且全部通过、修复版 49/49、真实单像素差异仍被拒绝、独立 Qt 探针复现相同异常签名且 `/tmp` 副本恢复逐行哈希后新回归准确失败退出码 1、格式与 `diff --check` 通过、`be90921` 确未合入）；**裁定 #5 技术修复及本轮十次回归门禁通过，允许继续 T2.3/T2.4**。本轮仅提交文档更正，未启动 T2.3/T2.4。④ **T2.7 WIP（`be90921`）继续独立保留、未合入；这不代表 R2 整批已完成**。本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.7（2026-11-06，#5 门禁收口）**：① #5 最小修复后重新执行全量连续 10 次 CTest 门禁（固定 `unset DISPLAY` + `QT_QPA_PLATFORM=offscreen` + `TMPDIR=/var/tmp/deeplux-ctest-tmp`，`ctest --test-dir build -j4 --output-on-failure`），**10/10 全通过、每轮 `0 tests failed out of 96`、`NONZERO_RUNS=0`**；逐轮日志无跳过/排除、未放宽严格比较强度、未授予门禁豁免（证据 `r2-nf-evidence.md` 5.6 节、`/var/tmp/t21-gate10/summary.tsv`）。② 4.2/4.4 节 8/10 历史记录原样保留，与本轮 10/10 分开记录；T2.1 专项结论（`e92fcd4`）与门禁结论继续独立记录、不互相替代。③ `tests/test_workerpluginconsistency.cpp::imageSignature()` 最小修复（聚合一次 `addData`）与新增稳定性/敏感性负验证用例随 NF 证据文档一同提交送审，源码 sha256 `8c7ede528728ad44…`。④ **T2.3/T2.4 仍暂缓、T2.7 WIP（`be90921`）继续独立保留未合入**；本文件仍为未跟踪文件，仅写盘、不作为交付提交。
- **v1.6（2026-11-06，#5 图像一致性门禁归因与修复）**：① 按外部评审裁定把 `docs/superpowers/plans/2026-11-05-r2-nf-evidence.md` 4.3 节确定性归因降级为「归因未完成」，并把 T2.1 专项结果与全量连续 10 次门禁分开记录；本轮用干净构建对照（`96e02fa` 5/30 vs 当前提交 3/30，同一测试源码 sha256、同一插件集合、同一环境）重新确定归因——**#5 在 `96e02fa` 已存在，非 T2.1 引入**，4.3 节升为「归因已完成」。② 根因定位到 Qt 5.15.3 上 `test_workerpluginconsistency.cpp::imageSignature()` 的「`convertToFormat` 输出 + 多次分块 `QCryptographicHash::addData`」组合（独立 Qt 探针复现同一签名对、图像字节 FNV 校验和恒定证明内容稳定）；最小修复为聚合一次 `addData`，喂入 SHA256 的字节序列逐字节等价、严格比较强度不变，并新增稳定性/敏感性负验证用例。③ **T2.3/T2.4 仍暂缓，T2.7 WIP（`be90921`）继续独立保留、不合入**。④ 门禁不授予豁免，修复后重跑全量连续 10 次 CTest。
- **v1.5（2026-11-06，外部评审裁定）**：① **撤回 T2.1「注入 0ms 确定性触发」验收结论**，状态改为待整改——`setShutdownDeadlineForTest(0)` 后 `joinWorkerThread` 的 `wait(0)` 可能成功（worker 正常退出），不应强制产生诊断；外部单跑 30 次有 17 次失败于同一断言，生产 join 未被证明有缺陷。整改要求：退出屏障保证 worker 在诊断发生前不能退出、独立控制线程放行、屏障等待不持有服务互斥锁、断言本轮诊断计数增量 / 放行前 shutdown 未返回 / worker 真正退出后 shutdown 才返回、失败路径安全回收线程、重做两个缺陷变体 NF。② **R0 归因纠正**：该不稳定用例由 R2 的 `e28e223` 新增，R0 不含它，不得据此否定 R0。③ **T2.7 任务性质修正**：撤回「已证实 `wakeOne` 唤错等待者」——旧实现 `settleStart` 用 `wakeAll()` 广播，共 3 个等待点、1 个 `wakeOne`、9 个 `wakeAll`，该缺陷不可复现；改为**预防性重构／唤醒通道契约**，旧实现通过功能测试是允许的，不应制造 NF 红灯；**T2.7 不再自动作为 T2.3/T2.4 的硬前置**，若保留拆分须先有稳定契约测试，否则延后，优先处理已证实问题。④ T2.7 WIP 独立保存（标注 DO NOT MERGE、无稳定契约测试），不批准无测试的生产改动直接合入。
- **v1.4（2026-11-05）**：文档一致性收口（2 P2）——① T2.7 删除与纪律「ABI 红线（精确化）」冲突的「Pimpl/尾部追加保持偏移」备选，改为「外部依赖布局类型的布局变更统一移入 R4」；② R1 Files 补 `scripts/sync-plugins.ps1`、`tests/CMakeLists.txt`、`.github/workflows/ci.yml`，提交拆分建议补 T1.8。**本版未实施。**
- **v1.3（2026-11-05）**：按外部评审追加 4 条意见（2 P1 + 2 P2）修订——① 隔离环境：两同步脚本实际写死真实 `${HOME}`/`$env:USERPROFILE`、不读 `DEEPLUX_APP_DATA_DIR`，新增 T1.8 改脚本为「显式参数 > `DEEPLUX_APP_DATA_DIR` > 默认」并加 R0 守卫，隔离 HOME/USERPROFILE 设为必选，修正 PowerShell 持久化用 `$env:GITHUB_ENV`；② T3.2 补批内重复模块：`RunEngine.cpp:137-140` 不去重，`executeParallel({"A","A"})` 会派发两个任务，新增派发前去重生产修复 + NF 用例（start 次数=0），不依赖 `m_state`；③ ABI 红线删除「Pimpl/尾部追加」通用豁免——外部分配/继承类型尾部追加仍改 `sizeof`、首次 Pimpl 亦改布局，统一进 R4 重建；④ T4.1 符号归属改为加载时强制（`dladdr`/`GetModuleHandleEx` 判定宿主、两个函数都须归属候选插件），新增「依赖库提供同名导出」拒绝夹具。**本版未实施，待确认后开工。**
- **v1.2（2026-11-05）**：按外部评审追加 8 条意见（5 P1 + 3 P2）修订——① T2.1 删除 detach 选项，明确 Service/Engine/module 必须 outlive worker 任务、析构前必须 `wait()` 真正结束、诊断阈值与测试 watchdog 解耦（注入短阈值）；② T2.2 增加 Pending/Running/Finished/Cancelled 显式状态机，已开始执行的回调必须保持 module+lease 至真正完成，新增「回调已进入→超时→清除/重跑被拒→回调退出」用例；③ T3.2 同实例排他改由 RunEngine 排他入口验证，不再把非原子的 `m_state` 当锁；④ T4.1 改为每插件独立编译辅助源导出符号（非 core 库内 ModuleBase），明确指纹格式与符号归属校验（插件自身句柄须解析到自身定义的符号）；⑤ T2.3 拆分 commitState 为「加锁提交 / 无锁通知」，屏障钩子不得持锁等待主线程，新增直接回调 resume/stop 回归；⑥ ABI 红线精确化：R0 枚举 DEEPLUX_API 导出类并判定跨 .so 边界，T2.7/T3.4 的布局改动要么证明类非跨边界（安全）要么移入 R4 并调整依赖；⑦ 提交纪律澄清「测试+修复分提交」优先，负验证在临时校验工作树进行（交付分支不留 revert 缺陷态）；⑧ 隔离环境给出 Linux/Windows 可执行命令，确保 sync+test 同目录、CI 跨步骤持久化环境变量。**本版未实施，待确认后开工。**
- **v1.1（2026-11-05）**：按外部评审 9 条意见修订——① T2.1 取消 `terminate()` 强杀，改协作取消+异步关闭；② T2.2 补迟到回调生命周期（任务所有权/撤销/租约）；③ T3.2/T3.3 真并发改独立实例、同实例排他单独验证、删除 qFatal 线程断言；④ T4.1 修正符号解析 API（QLibrary::resolve）、无导出旧插件一律拒绝；⑤ 负验证改为「测试与修复分提交、仅 revert 修复提交」；⑥ T2.8 不删导出类成员（布局红线）；⑦ 基线更新至 `1554cb9`（execution-order B1–B5 已实施、`FlowGraphAnalyzer` 已存在、CTest 96 项 NATIVE_SAM=ON）、隔离流程改为「构建→sync-plugins→CTest」；⑧ T3.1 lint 按执行路径界定，配置页方法排除；⑨ T3.4 符号检查对象改为核心库与发布产物。**本版未实施，待确认后开工。**
- v1.0（2026-11-05）：初稿（基线 `8078a63`，已被 v1.1 取代）。

**Tech Stack:** C++17、Qt 5.15/6、Qt Test、CMake、现有 OpenCV / ONNX Runtime 插件体系（不引入新依赖）。

**关联计划：** `docs/superpowers/plans/2026-11-03-execution-order-layout.md` 的 **B1–B5 已实施并合入主线**（`bbf9dca`…`81dde8f` + `bb46550`/`83fb693`/`1554cb9` 验收文档），`FlowGraphAnalyzer`/`FlowLayoutCoordinator` 及测试已存在。本计划基于该新基线（**`1554cb9`，实施 R0 时以届时最新 main 为准并记录 commit**）。后续若 execution-order 线有修订，与 R2 共享 `RunEngine`/`FlowExecutionService` 的改动**按文件串行协调**（先到者先行，后者 rebase），不得并行修改同一文件。

---

## 执行纪律与回退方式

- 从当前 `main` 在隔离工作树新建分支：`git worktree add ../DeepLux-hardening -b feature/review-hardening`。每批开始前记录 `BATCH_BASE=$(git rev-parse HEAD)`。
- **提交拆分纪律（统一口径，高于「每批一提交」旧表述）**：每个修复任务拆为**两个提交**——① 测试提交（NF 用例，独立可编译）；② 修复提交（仅生产代码）。**「测试+修复分提交」优先于「每批/每任务单提交」**，旧版「实现与测试同提交」表述作废。两提交均落在交付分支，提交后 `git status --short` 必须为空、`git show --stat` 与本批 Files 一致。
- **负验证纪律（全部竞态修复统一质量门）**：验收三步：(a) ①提交上 NF 用例失败于预期断言（在未修复代码上运行并**在预期断言处失败**，失败证据入库）；(b) ②合入后全量 `ctest -j4` 连续 10 次通过；(c) **在独立的临时校验工作树**（`git worktree add ../DeepLux-nf-check`）上 `git revert <②>`（保留 ①）后构建并复跑——NF 用例必须确实执行并**重新失败于同一断言**，仍通过即判定用例无效并返工；校验完成后 `git worktree remove` 丢弃该工作树，**交付分支始终保持 ①+② 的最终（通过）态，绝不遗留 revert 缺陷态**。禁止把测试与修复混在同一提交后再整体 revert（会连用例一起撤销，无法证明缺陷复现），也禁止直接在交付分支上 revert 后不还原。
- 竞态测试只用确定性屏障（`QSemaphore`、测试钩子、`QSignalSpy`、`QTRY_*_WITH_TIMEOUT ≤ 2s`），禁止 `qWait`/裸 sleep 构造顺序；每用例配 CTest 层超时。
- **跨平台隔离环境（可执行命令，必选隔离 HOME/USERPROFILE）**：**两个同步脚本当前都写死真实目录**——`scripts/sync-plugins.sh:19` 用 `${HOME}/.deeplux/plugins`、`scripts/sync-plugins.ps1:20` 用 `$env:USERPROFILE\.deeplux\plugins`，**均不读 `DEEPLUX_APP_DATA_DIR`**。因此只设 `DEEPLUX_APP_DATA_DIR` 并不能隔离同步，R0 仍会写真实插件目录。采取「双保险」：
  - **① 改脚本读取 `DEEPLUX_APP_DATA_DIR`（R1 任务 T1.8）**：两脚本的插件目录解析改为「显式参数（`--plugins-home`/`-PluginsHome`）> `DEEPLUX_APP_DATA_DIR`（若设，取其下 `plugins/`）> 默认 `$HOME`/`$env:USERPROFILE`」，与应用 `PathUtils::pluginPath()` 取值同源，杜绝互污。
  - **② 隔离 HOME/USERPROFILE 设为必选**：即便脚本已改，隔离环境仍要求把 `HOME`（Linux/macOS）/`USERPROFILE`（Windows）指向临时目录，作为脚本与任何未改造路径的兜底。
  - **Linux/macOS（bash）**：`export DEEPLUX_APP_DATA_DIR="$(mktemp -d)/.deeplux"; export HOME="$(dirname "$DEEPLUX_APP_DATA_DIR")"`；随后 `cmake --build build --target sync-plugins`、`ctest` 继承同变量。
  - **Windows（PowerShell）**：`$tmp = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ("deeplux-ci-" + [guid]::NewGuid())); $env:DEEPLUX_APP_DATA_DIR = Join-Path $tmp.FullName ".deeplux"; $env:USERPROFILE = $tmp.FullName`（**不可用 `HOME=$(mktemp -d)` 这类 bash 赋值**，PowerShell 用 `$env:` 前缀；Windows 对应变量是 `USERPROFILE`）。
  - **CI 跨步骤持久化（PowerShell 必须用 `$env:GITHUB_ENV`）**：PowerShell 步骤 `echo "DEEPLUX_APP_DATA_DIR=$env:DEEPLUX_APP_DATA_DIR" >> $env:GITHUB_ENV` **并**追加 `USERPROFILE`；bash 步骤 `echo "DEEPLUX_APP_DATA_DIR=$DEEPLUX_APP_DATA_DIR" >> "$GITHUB_ENV"` **并**追加 `HOME`。确保同 job 的 `sync-plugins` 与 `ctest` 继承同一目录；不得各步骤各自 `mktemp`。
  - **R0 守卫（阻断）**：sync 前后断言 `DEEPLUX_APP_DATA_DIR` 非空、插件目录位于本次 `mktemp` 根下、且不等于真实 `~/.deeplux/plugins`/`USERPROFILE\.deeplux\plugins`；不满足即中止且不执行任何 `cp`。
  - 不触碰真实 `~/.deeplux/plugins`、`USERPROFILE\.deeplux`、真实工程与 API Key。
- 不提交 `.workbuddy/`、`docs/superpowers/plans/2026-11-03-execution-order-layout.md`；不得用 `-DDEEPLUX_NATIVE_SAM=OFF` 绕过本机 SAM 验证。
- 改动 C++ 提交前 `clang-format -i <files>`；`git diff --check` 通过。
- 失败回退：提交前 `git restore --staged --worktree -- <本批 Files>` 并删除新建文件；提交后 `git revert --no-edit <hash>`。禁止 `git reset --hard`。
- **ABI 红线（精确化）**：仅 R4-T4.1 主动变更 ABI（需全量重建 + sync-plugins）。**R1–R3 原则上不改 ABI，但 T2.7（向 `FlowExecutionService` 增三个条件变量成员）、T2.8（保留 `CancellationToken::m_mutex`）、T3.4（从 `RunEngine`/`FlowExecutionService` 移出钩子成员）均触及导出类布局，须受红线约束**：红线判据不是「是否 `DEEPLUX_API` 关键字」，而是「该类的实例是否跨 .so 边界被另一模块分配/使用」。`DEEPLUX_API` 仅控制符号导出，真正决定布局兼容性的跨边界使用才是风险源。
  - **R0 须先枚举并裁定**：在 `src/core` 全量 `grep -rn "class DEEPLUX_API"`（含 `RunEngine`/`FlowExecutionService`/`CancellationToken`/其他），逐类判定：(a) 仅 core 内部实例化、插件只通过 `IModule`/接口指针接触、且从不 `sizeof`/栈分配/继承 → 非跨边界，增删成员安全，记录结论；(b) 实例跨 .so（被插件 `#include` 头后 `new`/`sizeof`/栈分配/继承）→ **布局改动（含增删成员、尾部追加、首次 Pimpl 化）一律不得豁免**：对由外部代码分配或继承的类型，**尾部追加仍改变 `sizeof`、首次改 Pimpl 亦改变既有布局**，属 ABI 破坏。此类统一进入 ABI 重建批次（R4）并调整依赖顺序（R4 先行）；**唯一例外是已证明外部完全不依赖其布局**（仅经不透明指针/接口访问，证据写入工作日志）。**不得以「Pimpl/尾部追加」作为通用兼容捷径。**
  - 已确认跨边界的 `CancellationToken`（`DEEPLUX_API` 且被插件持有）→ T2.8 保留 `m_mutex`，清理归入 R4。**布局类改动一律不得静默落入 R2/R3；若 R0 判定某类跨边界，相关成员变更立即移入 R4 并重新排序依赖。**

---

## 批次总览

| 批次 | 内容 | 预估 | 独立提交 |
|---|---|---|---|
| R0 | 基线、事实采集、分支 | 0.5 d | 无代码提交 |
| R1 | 低风险快修：脚本/导出/冒烟/卫生 | 1.5 d | `fix: tighten plugin sync, export atomicity and smoke gate` 等 3~4 个 |
| R2 | 并发安全网（退出/暂停/握手/异常/帧身份） | 4 d | 每任务两提交（NF 测试 + 修复，共 16 个） |
| R3 | worker 契约强制 + 测试钩子隔离 | 3 d | 3~4 个提交 |
| R4 | ABI 门禁 + 并行契约 + CI 扩充 | 4 d | 4~5 个提交 |
| R5 | 架构演进（后置，另立项） | 另立项 | — |
| D1–D5 | 文档与治理（与 R1 并行起） | 6.5 d | 见 PM 计划 D01–D14 |

合计（不含 R5）：约 **19.5 人日**。依赖：`R0 → R1 → R2 → R3 → R4`；文档 D 线与 R1 起并行，D3（验收闭环）依赖 R2 验收数据。

```mermaid
flowchart LR
    R0[R0 基线@1554cb9+] --> R1[R1 快修] --> R2[R2 并发安全网] --> R3[R3 worker 契约] --> R4[R4 ABI/CI] --> R5[R5 架构演进]
    R1 -.并行.-> D1[D 文档口径]
    D1 --> D3[D3 验收闭环]
    R2 -.验收数据.-> D3
    R3 --> TS[TSan 转正条件] --> R5
    EO[execution-order 后续修订] -.文件串行协调.-> R2
```

> execution-order B1–B5 已在基线内（`FlowGraphAnalyzer` 已存在）；R5 不再包含该分析器，见 R5 章节修订说明。

---

# R0：基线与事实采集

**修改范围：** 无代码修改。

- [ ] **Step 1: 固定基线 commit**——记录 `BASE=$(git rev-parse HEAD)`（撰写本文时为 `1554cb9`，若 main 已前移则以届时 HEAD 为准并回写本行）；核对该基线已包含 execution-order B1–B5 与 `FlowGraphAnalyzer`。后续所有行号引用以该 commit 为准，实施时逐条复核（评审期行号基于 `8078a63`，已随主线前移）。同时执行 **ABI 导出类枚举**（见纪律「ABI 红线（精确化）」）：`grep -rn "class DEEPLUX_API" src/core` 列出候选，`RunEngine`/`FlowExecutionService`/`CancellationToken` 等逐类裁定是否跨 .so 边界；结论写入本次工作日志，作为 T2.7/T2.8/T3.4 是否触及 ABI 的判定依据。
- [ ] **Step 2: 隔离工作树与分支**（命令同上）。`git status --short` 必须为空（允许 `.workbuddy/`、11-03/11-05 plan 等未跟踪文档项）。
- [ ] **Step 3: 基线构建 → 同步插件 → 全量测试**（顺序固定，不得先测后同步）：沿用已验证参数（系统 Qt 5.15.3 + `ONNXRUNTIME_DIR` + **`DEEPLUX_NATIVE_SAM=ON`**）：`cmake --build build -j4` → `cmake --build build --target sync-plugins`（临时 HOME）→ `ctest --test-dir build --output-on-failure -j4`。Expected：**`ctest -N` 枚举数与实跑通过数一致并记录**（撰写本文时枚举 **96 项，NATIVE_SAM=ON**；如需 SAM OFF 口径，须在 R0 一并实测并记录两值，门禁一律以 ON 为准——与执行纪律「不得用 SAM=OFF 绕过本机验证」保持一致）。任一步失败停止，不带病进入 R1。
- [ ] **Step 4: 事实采集（对接 PM 计划 B0）**——`find src/plugins -name metadata.json | wc -l`（应 69，分域核对，含 B1–B5 后新增插件须复核）；构建产物 SO/DLL 计数；`list-plugins` 加载数；部署冒烟 `plugins:/loaded:` 原始输出；全部记入工作日志，供 D01/D02/D04 修正与 R1-T1.5 的 `plugin-facts.json` 使用。

---

# R1：低风险快修（脚本 / 导出 / 冒烟 / 仓库卫生）

**Files:** `scripts/sync-plugins.sh`、`scripts/sync-plugins.ps1`（T1.8）、`scripts/deploy-windows.ps1`、`src/core/io/YoloSegExporter.cpp`、`src/app/CMakeLists.txt`、`.gitignore`、根 `CMakeLists.txt`（facts 生成）、`tests/test_yoloseg_exporter.cpp`、`tests/CMakeLists.txt`（T1.7 超时属性）、`.github/workflows/ci.yml`（T1.7 移除全局 `--timeout 30`）。

- [ ] **T1.1 插件同步静默失败**（架构评审 P1）
  - `scripts/sync-plugins.sh:18`：默认 `BUILD_DIR="${PROJECT_DIR}/build"`；`:65-68` 找不到 `.so` 改 `exit 1`；`:129-141` 删除「不匹配 .so」需 `--force` 显式传入。
  - 验收：无参直跑不再误报成功；错误路径下 `echo $?` 为 1；`--target sync-plugins` 行为不变（CI 兼容）。
- [ ] **T1.2 YOLO 导出原子写与失败关闭**（QA 评审 B1，P1）
  - `YoloSegExporter.cpp:19-29` 改 `QSaveFile` + `out.status()`/`commit()` 检查，失败返回 false 并写 `*error`（对齐 `CocoExporter.cpp:147-164` 口径）；`:40-42` 未知 label 从静默 `classId=0` 改为失败关闭（错误信息含 label 与 `classLabels` 期望），或要求调用方显式传入完整类别表——**采用失败关闭**（与 CocoExporter「不伪造」原则一致）。
  - 测试（`test_yoloseg_exporter.cpp` 新增）：① 写入失败不损坏既有文件（只读目录/满盘模拟）；② 未知 label 返回 false 且不产出文件；③ 正常导出字节级回归不变。
- [ ] **T1.3 `if(LINUX)` 恒假修复**（架构评审 E，P2）：`src/app/CMakeLists.txt:48` 改 `if(CMAKE_SYSTEM_NAME STREQUAL "Linux")`。验收：Linux 安装树出现 CLI wrapper。
- [ ] **T1.4 部署冒烟精确门禁**（QA 计划 §四）
  - `deploy-windows.ps1:266`：`$loaded -lt 10` 改为按 `plugins.manifest`/`plugin-facts` 计算的精确期望（预期 `loaded == 65 = 66 DLL − 1 相机插件`，以 R0 实测为准），输出每个加载失败插件名与原因；失败清单非空即 fail。
  - 验收：人为抽掉一个插件 DLL，冒烟必须失败并列出该插件。
- [ ] **T1.5 `plugin-facts.json` 事实文件**（PM 计划 §3）：sync-plugins 后由 CMake 生成（源码 metadata 数、构建 target 数、分域计数、ABI 版本、开关值）；README/plugins.md 后续只引用该文件（D 线任务）。
- [ ] **T1.6 仓库卫生**（PM 计划 B4）：`.gitignore` 增加 `Testing/`；`git rm --cached Testing/Temporary/CTestCostData.txt`（仅移索引，本地保留，`git status` 与 `ls` 双确认）；`.workbuddy/` 入 `.gitignore`（待维护者确认项 ⑥）。
- [ ] **T1.7 测试超时下限修正**（QA §四）：`test_cameramanager` 2s→30s（改契约测试在 R3）、`test_acceptance_flows` 10s→120s、`test_flowexecutionservice`/`test_executionaffinity` 显式 60s；CI 全局 `--timeout 30` 移除、以 CTest 属性为准。
- [ ] **T1.8 同步脚本插件目录可注入（隔离一致性）**（P1，配合纪律「跨平台隔离环境」）
  - `scripts/sync-plugins.sh:19`、`scripts/sync-plugins.ps1:20`：插件目录解析改为「显式参数（`--plugins-home`/`-PluginsHome`）> `DEEPLUX_APP_DATA_DIR`（若设，取 `<dir>/plugins`）> 默认 `$HOME`/`$env:USERPROFILE`」，与应用 `PathUtils::pluginPath()` 取值同源；两脚本行为一致。
  - 验收：`DEEPLUX_APP_DATA_DIR=$(mktemp -d)` 下跑 sync，断言产物落在临时目录、真实 `~/.deeplux/plugins` 未被改动（`stat`/`find` 比对）；不设任何变量时行为与现状一致（不破坏既有 `--target sync-plugins`）。

**提交拆分建议：** T1.1+T1.3 一个、T1.2 一个、T1.4+T1.5 一个、T1.6+T1.7 一个、T1.8 一个（脚本可注入插件目录，独立可回退）。

---

# R2：并发安全网（核心批次，不改 ABI）

依据：QA §二验证设计（用例名照抄）+ 架构评审 A 节。每任务均含 NF 用例（负验证）。

- [ ] **T2.1 析构期协作关闭（禁止强杀线程 / 禁止 detach）**（P1）
  - `FlowExecutionService.cpp:40-55` / `RunEngine.cpp:80-86`：**不使用 `terminate()`**，也**不采用 `detach()`**——分离后的线程可能在 `FlowExecutionService`/`RunEngine`/被调用模块已被析构后继续访问 `this`（持锁、改模块状态、跑 ONNX 推理），造成悬空访问与二次崩溃；线程池同样不可照搬此方案。
  - **对象生命周期契约（关键）**：worker 后台任务可能访问的所有对象（Service 自身、所属 Engine、`ModuleBase` 实例、job 上下文/租约）**必须 outlive 该 worker 任务**；换言之，`FlowExecutionService` 的析构**必须先 `wait()` 直到 worker 线程真正退出**，才允许销毁上述对象，绝不允许「先销毁对象、让线程在背后裸跑」。
  - 实现：`shutdown()` 发出协作取消（置退出标志 + `m_wake.wakeAll()`）→ 有界 `wait()`；**`wait()` 不设 detach 兜底**，超时仅记录完整诊断（job 状态、当前模块、线程栈采样）并作为缺陷上报（协作取消未生效 = 需修任务侧，而非用 detach 掩盖）。诊断阈值（默认 10s，**仅作告警**，由 `setShutdownDeadlineForTest` 注入短值如 500ms 供测试）与**测试 watchdog（5s）解耦**：测试注入短阈值使其快速判定，watchdog 只兜底进程不挂死。进程退出兜底由 OS 完成，但析构路径永远在对象销毁前完成 `wait()`。
  - 测试：`test_flowexecutionservice.cpp::testShutdownDuringGuiBlockedModuleCompletesWithinDeadline`（NF）判据：注入 `setShutdownDeadlineForTest(500ms)`，模块在 GUI 阻塞下仍于 5s watchdog 内完成、诊断落盘、进程正常退出、无 UAF/泄漏告警（ASan 下复跑）；**新增 `testShutdownWithoutDetachNoDanglingAccess`**：强制 worker 在 `shutdown()` 期间仍访问 Service/模块成员，断言 `wait()` 返回后对象才析构、无悬空访问（ASan 下复跑）。
- [ ] **T2.2 GUI 回投：迟到回调生命周期、显式状态机与租约**（P1）
  - 现状（`RunEngine.cpp:2201-2213`，基线复核）：`executeInline` lambda 按引用捕获 `execResult/portOutputs/execCtx` 等**栈变量**，经 `BlockingQueuedConnection` 投递；改造为超时返回后，迟到回调不得访问已销毁数据。
  - **显式投递状态机（Pending/Running/Finished/Cancelled）**：每次 GUI 回投维护一个 dispatch 记录，状态流转 `Pending → Running → Finished`（正常）或 `Cancelled`（超时/工程切换/关闭）。关键点：**一旦回调进入 `Running`（事件循环已开始执行该槽），无论是否超时，都必须保持对 `ModuleBase` 实例与 job 租约的持有，直到回调真正 `Finished` 返回**——超时逻辑只能把该记录标为 `Cancelled`（拒绝后续重跑/清除），**绝不能**在回调仍 `Running` 时销毁模块、复用 job 资源或释放栈帧。
  - 方案要求（实施时细化）：
    1. **任务所有权**：投递体改为自持有上下文（按值/`QSharedPointer` 捕获所需数据），生命周期延长到回调实际执行或被撤销，与栈帧解耦；
    2. **超时撤销与执行租约**：超时后该次分发标记 `Cancelled` 并计入 job 世代；迟到回调先校验 job 租约/世代与状态（非 `Running` 且世代不匹配即 no-op 丢弃；`Running` 中则直到完成才释放）；
    3. `closingDown()` 仅作投递前快速路径，**不能替代**上述保护；
    4. 串行后台路径（`:141-150` 仅并行入口过滤 gui）补同等保护。
  - 测试（均 NF）：`test_executionaffinity.cpp::testGuiDispatchReturnsErrorWhenEventLoopStopped`（超时返回 `affinity_dispatch_failed`）；**新增 `testGuiDispatchTimeoutLateCallbackIsDroppedSafely`**（超时后放行迟到投递，断言 no-op、无 UAF——ASan 下复跑）；**新增 `testGuiEventLoopRecoversAfterDispatchTimeout`**（超时后 GUI 事件循环继续正常处理排队事件，无卡死/丢事件）；**新增 `testGuiDispatchEnteredThenTimeoutClearOrRerunRejectedCallbackExits`**（核心用例：令回调进入 `Running` 并持模块 → 触发超时 → 断言 job 清除或同模块重跑被拒绝（因仍 `Running`）→ 回调最终 `Finished` 退出，全程无 UAF/无重复执行/无死锁，ASan 下复跑）；`test_mainwindow.cpp::testCloseDuringGuiBoundModuleDoesNotHang`。
- [ ] **T2.3 暂停提交与 continueRun 竞态（持锁发信号死锁防护）**（P1，需时序验证）
  - `FlowExecutionService.cpp:482` 原 `commitState(Paused)`：**拆分为「加锁提交」与「无锁通知」两阶段**——阶段一在 `m_mutex` 临界区内仅更新状态字段（不 emit）；阶段二在**离开 `m_mutex` 之后**再 `emit jobStateChanged` 等信号。**禁止在持有非递归 `m_mutex` 时 emit 信号**：若信号以 `DirectConnection` 连到会回调 `continueRun()`/`stop()` 的槽，这些槽会再次尝试 `m_mutex.lock()`，非递归互斥量将立即死锁。
  - `continueRun()`（`:147-157`）同时接受「Paused 已提交」与「暂停提交中（已加锁未通知）」两态；`m_wake.wait` 增加超时兜底轮询。
  - **屏障/测试钩子约束**：`setPauseCommitHookForTest` 类钩子**不得在持有 `m_mutex` 时阻塞等待主线程回调**（主线程可能正请求 `m_mutex` 处理 resume/stop → 死锁）；钩子须先释放锁再等待，或仅做无锁标记。
  - 测试：`testContinueImmediatelyAfterPauseIsNotLost`（NF）——新增「暂停提交窗口」测试钩子（仿 `setStartHandshakeHookForTest`），在阶段一（加锁提交后、无锁通知前）阻塞、主线程 `continueRun()`、再放行；判据：恢复不丢失、`jobFinished` 到达、被暂停段下游模块各执行一次。**新增 `testPauseResumeDoesNotDeadlockUnderDirectSignal`**（回归）：以 `DirectConnection` 把 `jobStateChanged` 连到调用 `continueRun()` 的槽，触发暂停→恢复→停止序列，断言不持锁死锁（超时即失败）。
- [ ] **T2.4 启动握手撤回状态复位**（P2）
  - `FlowExecutionService.cpp:94-116`：超时/stop 撤回分支显式 `m_startSettled=true; m_startOk=false; m_wake.wakeAll();`，worker 侧按命令世代校验。
  - 测试：`testHandshakeTimeoutWithdrawalResetsStartState`（NF，现 `test_mainwindow.cpp:4194` 用例下沉 Service 层）。
- [ ] **T2.5 worker 异常兜底**（P2）
  - `FlowExecutionService.cpp:297-346`：`endExternalJob`/`clearDisplayJobId`/`commitState` 纳入 try；`WorkerThread::run()`（`:18-20`）外层 `catch(...)` 转 `jobFailed`。
  - 测试：`testExceptionInJobTeardownEmitsJobFailedNotTerminate`（NF，扩展 `setExecutionFaultInjectionForTest` 到收尾阶段）。
- [ ] **T2.6 帧身份随信号携带**（P1）
  - `jobStateChanged` 增加 `jobSerial` 负载；`MainWindow.cpp:645-655` 改为只用信号参数设 `setExpectedIdentity`，删除槽内回读 `RunEngine::instance().displayJobId()`；`FlowExecutionService.cpp:286/325/356` 时序对齐（clear 先于 jobFinished 的窗口由序号判定消除）。
  - 测试：`testStateSignalCarriesMonotonicJobSerial`（NF）+ `test_imagerefreshcoalescer.cpp::testRapidSuccessiveShortJobsDoNotMixFrames`（连发 ≥5 短 job，帧 `(jobId,runId)` 归属唯一）。
- [ ] **T2.7 等待者拆分（预防性重构／唤醒通道契约，P2；v1.5 修正）**：`m_wake` 拆 `startWake`/`commandWake`/`resumeWake` 三个条件变量（或命令世代校验），用于把唤醒**定向投递到谓词发生变化的等待者通道**。**原动机「消除 `wakeOne` 唤错等待者」已撤回**：旧实现 `settleStart` 用 `wakeAll()` 广播，3 个等待点 / 1 个 `wakeOne` / 9 个 `wakeAll`，该缺陷不可确定性复现；旧实现通过功能测试是允许的，不得制造 NF 红灯。**不再是 T2.3/T2.4 的硬前置**：若仍保留拆分，须先有稳定契约测试；否则延后，优先处理已证实问题。回归 `test_runengine*` 全量。当前三通道 WIP（`be90921`，分支 `wip/t2.7-wake-channels-do-not-merge`）**独立保存、DO NOT MERGE、无稳定契约测试**，不得混入交付链。
  - **ABI 布局约束**：向 `FlowExecutionService` 增加三个 `QWaitCondition` 成员会改变该类布局——**仅当该类确认非跨 .so 导出且外部不依赖其布局（R0 枚举结论）方可安全增员**；若 R0 判定其布局被外部依赖，则**本任务的成员变更统一移入 R4 ABI 批次**并相应调整依赖顺序（R4 的布局改动先行），**不再保留 Pimpl/尾部追加等兼容备选**（tail-append 仍改 `sizeof`、首次 Pimpl 亦改布局，见纪律「ABI 红线（精确化）」）。
- [ ] **T2.8 CancellationToken 语义（不改导出类布局）**（P2）
  - **保留 `CancellationToken.h:42` 的 `m_mutex` 成员**（该类为 `DEEPLUX_API` 导出类，删成员改变大小/布局，属 ABI 变更）——仅加注释标记保留原因；其清理（连同布局治理）列入 R4 ABI 批次可选项。本任务只改语义：`RunEngine.cpp:620-622` 取权时 `reset()` 改为**新 job 创建新 token 对象替换指针（不改类布局）**，或 reset 前校验 `m_lifecycleGeneration`，保证已置位取消不被新 job 抹除。
  - 测试：`test_runengine.cpp::testCancelNotClearedByConcurrentReset`（NF，QSemaphore 屏障）。
- [ ] **T2.9 runId 跨线程快照**（P2，需时序验证）：`RunEngine.cpp:627` 取权时把 `runId` 深拷贝进 ExecutionContext，`:2192/2510/2528` 显示帧路径全程按值传递；用插桩构建复核 TSan 报告 #3。

**R2 批次验收门禁（阻塞）：** §负验证纪律三步（测试/修复分提交版本）全部留痕；全量 CTest 连续 10 次通过（以 R0 固定的基线数为准，当前 96 项 / NATIVE_SAM=ON）；`test_executionaffinity`/`test_flowexecutionservice`/`test_mainwindow` 在 `-j4` 下稳定；无 watchdog 触发；`git revert`（仅修复提交）抽查任一任务，对应 NF 用例复败于同一断言。

---

# R3：worker 契约强制与构建隔离（不改 ABI）

- [ ] **T3.1 affinity 静态扫描门禁（按执行路径界定，不整文件误杀）**（P1）
  - 新增 CI lint（`plugin-affinity-lint`，脚本放 `scripts/`）：**规则只约束执行路径及其调用链**——对 `metadata.json` 标 `execution.affinity=worker` 的插件，扫描 `process()`/`execute()` 及其可判定调用链内是否出现禁止符号：`qApp`、`new QObject`、`new VarModel`、`moveToThread`、`deleteLater`、`QMetaObject::invokeMethod`、`GlobalVarManager` 写接口（`addVariable|setVariableValue|enqueue|dequeue`）、`RunEngine::instance().(setOutput|clearOutputs|runOnce|stop)`、可写 static/全局变量。**`createConfigWidget()` 等配置页方法内的 `QWidget`/`QPixmap` 合法，不在扫描范围**（如 `FindCirclePlugin.cpp:170`）——配置页另按「仅可从 GUI 线程构造」的 GUI 线程契约单独检查。脚本须按函数边界解析（或以「符号出现于 process/execute 函数体及其私有辅助函数」为判定），**不得以整插件白名单绕过**；白名单仅用于登记执行路径内的**锁内只读单例访问**（如 IfPlugin），条目必须附真并发用例链接。规则文件 `scripts/affinity-rules.json` 单独维护。
  - **IfPlugin 处置决策**（维护者确认项 ②）：`IfPlugin.cpp:57` 的 `RunEngine::instance().getOutput()` 属锁内只读，采纳「保留 worker + 白名单登记 + 真并发回归」；若维护者倾向与 `StrFormat` 同口径，则改回 `affinity: gui` 并在闸门偏差表记录（不掩盖——`plugins.md:46-47` 增补原因行）。
- [ ] **T3.2 真并发一致性测试（独立实例并发；同实例排他 + 批内去重由 RunEngine 保证）**（P1）
  - 契约澄清：`affinity=worker` 表示**允许后台执行**，不代表同一实例可重入。`ModuleBase.cpp:76-80` 的 `if (m_state == Running) return ...` **不是并发安全保证**——`m_state` 非原子、检查与置位无锁保护，两线程并发调用可能同时读到 `Running==false` 而双双进入执行（典型 check-then-act 竞态），因此**绝不能把该字段当作互斥锁来断言「并发安全拒绝」**。此外，此前设想的「引擎单归属入口」只覆盖**跨请求**排他，**不覆盖同一次调用内的批内重复**：`RunEngine.cpp:137-140` 仅按 `getModule(name)` 过滤、**不去重**，`executeParallel({"A","A"}, input)` 会为同一 `mod` 向线程池派发**两个任务**（`:153-170` 对 `validNames` 逐项 `start`），跨请求租约挡不住。据此：
    1. **并发主体用独立实例**：每线程 `clone()` 独立实例，N=4 线程 + `QSemaphore` 起跑屏障，迭代 ≥100；断言各实例输出与 GUI 基线一致、无跨实例污染、共享单例读值稳定；
    2. **同实例跨请求排他由 RunEngine 入口验证（不依赖 m_state 当锁）**：通过 `RunEngine` 入口对同一实例发起两次执行请求，断言第二次被引擎排他逻辑拒绝（明确「已在执行/重复请求」错误码）；并显式验证拒绝在引擎层——临时绕过 `m_state` 检查（或注入钩子令其读取恒非 Running）后仍拒绝；`-fsanitize=thread` 复跑无数据竞争；
    3. **批内重复模块必须在派发前拒绝（新增，生产修复）**：`RunEngine::executeParallel` 在构造 `validNames` 后、`start()` 之前**校验批内唯一性**，出现重复实例名即返回结构化错误（如 `duplicate_module_in_batch` + 重复名），**不得依赖 `m_state` 拦截**；新增 NF 用例 `testExecuteParallelRejectsDuplicateModuleInBatch`：`executeParallel({"A","A"}, input)` 断言返回失败、错误码为批内重复、且**没有派发任何任务**（用钩子统计池 `start` 次数为 0）。这是对 `RunEngine.cpp:137-140` 的生产代码修复，随本任务两提交（测试+修复）；
    4. GUI 线程串行执行同插件作为基线对照（worker 不排除 GUI 执行路径）。
  - 替换 `test_workerpluginconsistency.cpp:653-661` 的串行三快照；纳入 R4 的 ASan/TSan job 运行范围。
- [ ] **T3.3 执行线程观测（删除 qFatal 断言设计）**（P3）
  - **不做**「worker 模块 execute 入口断言非 GUI 线程 + qFatal」——worker 亲和不禁止 GUI 串行执行，该断言会误杀合法路径（含 T3.2 的 GUI 基线）。改为 Debug 构建**观测不阻断**：worker 线程执行模块时记录线程 id 到执行日志/审计字段，供现场诊断与 T3.1 的调用链分析；GUI 对象误用由 ASan/TSan + lint 负责拦截。
- [ ] **T3.4 测试钩子隔离**（P1）：`src/core/CMakeLists.txt:205-207` 的 `DEEPLUX_BUILD_TESTS` 由 PUBLIC 改 PRIVATE；`RunEngine.h:284-299` 的 `*ForTest` 与 `:423-426` 钩子成员、`FlowExecutionService.h:76-77` 移入新增 `deeplux_core_test_support` 静态库（仅 BUILD_TESTS=ON 构建，friend/访问器替代 public 语义）。
  - **ABI 布局约束**：将 `*ForTest` 钩子成员从 `RunEngine`/`FlowExecutionService` 移出，**实质是缩减这些类的非静态成员**，同样受 R0 导出类枚举约束——若类非跨 .so 导出则安全；若属 `DEEPLUX_API` 跨边界类，缩减成员亦属布局变更，须与 T2.7 一并评估、必要时归入 R4。本任务目标本就是「从生产导出类移除测试符号」，与红线方向一致，但仍须在 R0 确认后再落地。
  - **验收对象是核心库与发布产物，不是主可执行文件**：独立一次 `BUILD_TESTS=OFF` 干净配置构建后，检查 ① `libdeeplux_core.so`（Linux `nm -D --defined-only`）② `deeplux_core.dll`（Windows `dumpbin /exports`）③ 发布目录内全部二进制（可执行文件 + 插件 + 辅助工具）均不含 `ForTest`/fault injection/握手钩子符号；只查 `DeepLux` 可执行文件不构成通过（核心库仍可能导出）。检查脚本纳入 CI，输出扫描清单。
- [ ] **T3.5 CI 插件目录隔离**（QA §一）：`ci.yml` 各 job 的 `sync-plugins` 前置按纪律「跨平台隔离环境」设置 `DEEPLUX_APP_DATA_DIR`（Linux `export` / Windows `$env:`），并将该变量写入 `$GITHUB_ENV` 持久化，使同 job 内 `sync-plugins` 与 `ctest` 共用同一目录；冒烟前清空目标插件目录并断言插件来源路径；消除多 job/多构建目录互污。脚本须按平台分支（bash vs pwsh），不得只写 bash 赋值。

---

# R4：ABI 门禁、并行契约与 CI 扩充（含 ABI 变更）

- [ ] **T4.1 ABI 版本导出 + 加载前校验（每插件独立导出 / 符号归属校验）**（P1，本计划唯一 ABI 变更）
  - **导出侧（每插件独立编译，禁止由 core 库统一实现）**：新增轻量辅助源 `deeplux_module_abi_version.cpp`，**作为每个插件 CMake 目标的源文件独立编译进该插件的 `.so/.dll`**（通过各插件 `CMakeLists` 的 `target_sources` 或统一 `deeplux_plugin_abi` 接口库被每个插件 PRIVATE 链接并内联编译），**绝不可只在 `libdeeplux_core` 的 `ModuleBase.cpp` 里实现**——否则插件动态链接时该未定义符号会在运行时解析到 core 的副本，加载侧 `lib.resolve` 即便对「用旧 core 构建的旧插件」也会解析到当前 core 版本，校验形同虚设。每个插件二进制必须**自身定义（defined）**该符号，值由其构建时指纹决定。IID 字符串与 `DEEPLUX_MODULE_INTERFACE_VERSION` 由同一宏派生（杜绝漂移）。
  - **指纹格式**：`deeplux_module_abi_version()` 返回打包 `quint32`（编译器标识 8bit + Qt major 4bit + Qt minor 4bit + 接口版本 16bit，具体位域在 `ModuleAbi.h` 定义），另导出 `const char* deeplux_module_abi_fingerprint()` 返回可读串（`"gcc-13|Qt6.6|sizeof(DisplayFrame)=NN|sizeof(JobContext)=NN|IID=..."`），便于 CI 文本 diff 与人工复核。
  - **加载侧**：`QPluginLoader::instance()` 返回 `QObject*`，**不存在 `resolve()`**。正确顺序：`QPluginLoader loader(path)` → 独立 `QLibrary lib(path); lib.load()` → `lib.resolve("deeplux_module_abi_version")` 取得函数指针 → **在调用任何 `IModule` 虚函数之前**比对版本与指纹 → 通过后才 `loader.instance()` + `qobject_cast<IModule*>`。
  - **符号归属校验（加载时强制，CI 仅兜底）**：用户目录的插件不经过本仓库 CI，故**归属必须在加载时判定**；且仅靠「地址 ≠ core 同名符号」不足——符号还可能来自**其他依赖库**。要求：
    1. 从候选插件句柄 `lib.resolve` 取得 `deeplux_module_abi_version` **与** `deeplux_module_abi_fingerprint` **两个**函数指针，二者都必须成功，缺一即拒绝（`missing_abi_export`）；
    2. 对每个函数指针做**宿主归属判定**：POSIX 用 `dladdr(fn, &info)` 后 `info.dli_fname` 归一化路径必须等于候选插件自身路径；Windows 用 `GetModuleHandleEx(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, fn, &hmod)` 后 `hmod` 必须等于该插件的 `HMODULE`。地址落在 core 或其他依赖库即拒绝（`abi_symbol_not_owned`），**不以「地址不等于 core」为判据**；
    3. 归一化失败（`dladdr` 返回 0、路径不可比）保守拒绝；
    4. CI 仍用 `nm -D --defined-only`（Linux 两个符号）/ `dumpbin /exports`（Windows 导出表）双校验并输出清单，作为发布前兜底；
    5. **新增拒绝夹具**：一个「插件自身不导出该符号、但其依赖库导出同名符号」的测试插件，断言因 `abi_symbol_not_owned` 被拒绝（证明归属判定生效，而非仅「能 resolve」）。
  - **拒绝策略**：**缺少该导出符号（defined）的旧插件一律拒绝加载**（记录 `missing_abi_export` + 插件路径），不做「旧虚表回退」；错误 ABI 值同样拒绝并给出期望/实际版本。**测试夹具（真实插件）**：构建两个测试用插件：① 自身定义但导出错误 ABI 版本；② 完全不定义该符号（模拟旧插件）。断言两者均被拒绝、错误码与插件路径正确、进程不崩溃。`PluginManager` 单测 + `test_plugincontracts` 扩展。
  - 影响：全部在售插件需重建（`plugins.manifest` 全量核对，差一即 fail）；`sync-plugins` 后 `test_plugincontracts`/`test_pluginparametercontracts` 全绿。
- [ ] **T4.2 并行契约与文档对齐**（P2）：`logic/Delay` 的 `threadSafe=true` 重标（移出并行资格，与 design §3.2 一致）；`RunEngine.cpp:144-150` `executeParallel` 改「过滤后并行、其余回退串行」（消除整批 `gui_affinity_not_parallelizable`，对齐 `plugins.md:435`）；新增一条真实并行批次集成测试（两个 `threadSafe` 模块 + 屏障断言并发执行）。
- [ ] **T4.3 可选依赖默认策略（SAM 单独确认；SSL 仅交叉编译例外）**（P2）
  - `DEEPLUX_NATIVE_SAM` 默认策略**待维护者单独确认后再实施**（决策项 ③）：候选 A「找到 `ONNXRUNTIME_DIR` 自动 ON、否则 WARNING 降级」；候选 B「保持默认 ON 并在缺失时给出可操作错误」。确认前不改默认值，仅把 README 与配置期错误的措辞对齐。
  - `stage-sam-server` 与 `tools/sam_bench` 加 `EXCLUDE_FROM_ALL`。
  - Qt6 静默回退 Qt5 改显式 WARNING 输出实际版本。
  - SSL 检查：**仅在 `CMAKE_CROSSCOMPILING` 时**跳过/降级 `check_cxx_source_runs`（交叉编译结果不可信）；本机构建维持现有行为，**不得统一降级为警告**。
- [ ] **T4.4 CI 工作流扩充**（QA §四，阻塞/非阻塞按其矩阵）：
  - 新增 `windows-msvc-ctest`（offscreen，先 non-blocking 后转阻塞）、`linux-asan-ubsan`（阻塞，`-fsanitize=address,undefined`，`ctest -j2` 0 error）、`linux-tsan`（non-blocking，`setarch $(uname -m) -R`，Qt 未插桩误报分类白名单，转正条件＝连续 10 次无新增本方栈帧 + `tsan-report.md:66-75` 三条人工复核项全部有用例 + SEGV/HUAf=0）、`plugin-affinity-lint`（阻塞，T3.1）、`sam-native-cpu`（nightly/手动，模型包版本化 artifact + SHA-256，路径注入测试临时目录；不可行则在 README 显式声明「不在 CI 范围」）。
  - QSKIP 统计门禁（SKIP=0 或豁免登记）、format-gate 补 `git diff --check`、`-maxwarnings` 仅 GUI 套件放宽。
- [ ] **T4.5 测试质量整改**（QA §六，P2）：`test_3dload.cpp` 删除或改写注册（CI 增孤儿测试检测）；`test_agentpermissions.cpp:105-108` 改 `QTemporaryDir` 跨平台路径；只读工具用例改断言 `success==true`；`test_cameramanager` 改无硬件契约测试（TIMEOUT≥30s）。

**R4 验收门禁：** 干净构建 + 全量 CTest 通过（以 R0 固定基线数为准，当前 96 项 / NATIVE_SAM=ON）+ ASan/UBSan 0 error + affinity lint 0 违规 + 部署冒烟精确期望值通过 + TSan 报告归档 + 独立 `BUILD_TESTS=OFF` 构建的核心库与发布产物无测试符号。

---

# R5：架构演进（后置，另立项）

范围与理由（架构评审 C/D 节）：`engine → PluginManager` 反向依赖、`createConfigWidget()` 拆可选 `IConfigurable`、core 按 Agent/SAM/CLI 拆 target、`deeplux_agent_api` 轻量库——均为结构性重构，须在安全网（R2/R3）与 TSan 转正后进行。**`FlowGraphAnalyzer` 已在基线内（`bbf9dca` + `edccfbf` 等），不再是本线任务**；R5 以其为既成抓手，推进「切断 engine→manager」与接口拆分。

**R5 进入条件：** R2+R3 合入；TSan 转正条件达成或显式豁免记录；OPEN-BE-01 已决策（补测或降级，见 D3）；execution-order 后续修订与 R5 按文件串行协议确认。R5 不设时间承诺，另立计划。

---

# D 线：文档与治理（与 R1 并行起，任务 ID 沿用 PM 计划）

- **D1 口径修正（D01–D08）**：README 当前状态四要素化（日期/commit/命令/报告链接）、冒烟数字与差值解释、SAM 表述三处一致（README/stage5/windows-build）、plugins.md 69/67 自相矛盾修复、67 过期口径清理、windows-build 历史快照横幅、architecture 时序图与 Stopping 措辞、background-execution design 状态图回写 + §6.3 重编号 + 阈值确定化。逐文件行号级任务表见 PM 计划 §1。
- **D2 单一事实源（PM §2）**：新增 `docs/README.md`（唯一索引，五区 + 状态/日期/取代关系）、`docs/STATUS.md`（唯一实时状态页，承接 round-todo 职责）、`docs/PLUGIN_ABI.md`（契约正式化，与 T4.1 同 PR）、`CHANGELOG.md`（从下一批次累计）、`CONTRIBUTING.md`、`docs/troubleshooting.md`；生命周期规则与文档 PR 检查清单落地。
- **D3 验收闭环（PM §4）**：`reports/background-execution-acceptance.md` 增 §13 逐条状态总表、闸门偏差表（MeasureCircle/MeasureGap/ColorRecognition/QRCode/NPointCalibration/DefectDetection 未迁移原因）、**OPEN-BE-01**（>500ms 条款：补测或降级为可复现判据/现场验收，禁止以 153ms 实测冒充）、回退与降级章节（本计划只写文档，不实现开关）。
  - **执行顺序状态更正**：11-02 spec / 11-03 plan 的「设计态/未实现」标注已过时——B1–B5 已合入（`bbf9dca`…`81dde8f`，验收文档 `bb46550`/`83fb693`/`1554cb9`）。应把 spec 顶部状态改为「**已实施（B1–B5），验收以 B5 报告与 R0 基线为准**」，`architecture.md` 增补执行顺序章节（当前为现状能力），并在 docs/STATUS 记录基线 commit；不再沿用「待实施」措辞。
- **D4 生命周期清理（PM D09–D14）**：round-todo 归档横幅、phaseN/phaseH 快照横幅、hotfix「53」口径统一（脚本可复算）、roadmap §12.8 状态列、plan-v2 过期状态清除、英文 review 归档。
- **D5 纪律门禁（PM §6）**：数字四要素、主线合入同 PR 更新 STATUS、OPEN 字段固定、PR 检查清单。

---

# 决策项（需维护者确认，不阻塞 R0–R2 启动）

1. **OPEN-BE-01**：>500ms 条款补测还是降级（影响 R2 验收对外口径与 D3）。
2. **IfPlugin 处置**：白名单+真并发回归（建议）还是改回 gui（影响 T3.1/T3.2）。
3. **DEEPLUX_NATIVE_SAM 默认策略**：候选 A（找到 SDK 自动 ON，否则 WARNING 降级）或候选 B（保持默认 ON + 可操作错误）；**需单独确认后再改 T4.3**，确认前不动默认值。
4. **LICENSE** 选择与仓库是否公开（影响历史导出文件处置，PM §9①）。
5. **TSan 转正窗口**与插桩 Qt 可用性（影响 T4.4 阶段）。
6. `.workbuddy/` 入 `.gitignore`；round-todo 归档方式；SAM 模型包 artifact 存放位置。
7. 真实硬件/CUDA/LLM 供应商现场验收窗口（保持「未验证」表述直至完成，不得由 stub 替代）。

# 不在本计划范围

不实现回退开关本体（仅 D3 文档）；不做 execution-order 的后续实现（B1–B5 已在基线内，本计划只做状态更正与冲突协调）；不做性能优化承诺或未实测数字；不清理个人文件/构建目录；不指定许可证；不改动 `2026-11-03` plan 文件本体（其状态更正由 D3 文档任务在 spec/architecture 侧完成）。

# 总验收门禁（R4 完成时）

干净构建 + 全量 CTest 通过（以 R0 固定基线数为准，当前 96 项 / NATIVE_SAM=ON，`-j4` 连续 10 次）+ ASan/UBSan 0 error + affinity lint 0 违规 + 独立 `BUILD_TESTS=OFF` 构建的核心库与发布产物无测试符号 + 部署冒烟 `loaded == 精确期望` 且失败清单为空 + format-gate/`git diff --check` + SKIP=0 或豁免受控 + TSan 报告归档（未清零不标通过）+ 全部 NF 用例通过负验证三步（测试/修复分提交）+ 文档 D 线总验收清单（PM §7）逐条通过。

## 当前状态校正（2026-11-12）

- T2.6 已按行为契约／回归保护口径收口，批准记录见 `docs/superpowers/plans/2026-11-05-r2-nf-evidence.md` §9.8（提交 `1a2a02a`）。原计划中的 `jobStateChanged(jobSerial)` 生产信号改造未实施，也未证实实际帧错配；不得把此收口描述成生产竞态修复。
- 主计划 v1.15 中“T2.6 仍未收口”的状态是当时记录；T2.6 后续已有批准。R2 其他任务与批次收口状态以证据文档后续章节和最新评审裁定为准。
