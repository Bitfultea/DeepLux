# Current Project Status

- Date: 2026-12-22 (Asia/Shanghai)
- Source revision: local main is ahead of remote main `7613dea` by eight commits including this status revision — `f88ed1e` (multi-region routing, inspector source selector, canvas UX), `697f1c3` (multi-viewport binding/routing, Split3/solo, detachable host windows, ShowImage targetViewport), `ff3e945` (engine single-step keep-alive and timing retention), `4cf66ad` (Agent P0–P3 upgrade), `cc2df05` (Phase 0 edge-case fixes), plus the Phase 1–4 Agent-plan commits (quantitative tune expectations + 3D point-cloud projection snapshots / LLM-summary compaction mode / gated live-provider eval) and this calibration.
- Verification: `ctest --test-dir build` passed 144/144 (Qt 5.15.2 offscreen, including the 10 agent suites, the 6-scenario offline eval harness plus the gated live-provider eval test — QSKIP by default and registered in the CI skip allowlist — and the ui_capture screenshot gate); `clang-format --dry-run --Werror` passed with zero violations across all changed files; `scripts/check_ctest_skips.py` passed against the local CTest log. Live-provider runs require `DEEPLUX_EVAL_LIVE=1` with credentials supplied only via environment variables (never committed, never written to logs or reports). Hosted CI and Windows/sanitizer results are not part of this local verification; a new hosted run remains pending.
- Evidence: [weekly report 2026-12-18](reports/weekly-2026-12-18.md) (remote CI baseline), [Agent eval scenario baseline](baseline/agent-eval-scenarios.json). Historical evidence retained: [PR integration validation](reports/pr-main-integration-validation-2026-11-18.md), [background execution acceptance](reports/background-execution-acceptance.md), [R2 negative-test evidence](superpowers/plans/2026-11-05-r2-nf-evidence.md), [R3 worker and plugin-isolation evidence](superpowers/plans/2026-11-13-r3-evidence.md), [R4 local evidence](superpowers/plans/2026-11-13-r4-evidence.md).
- OPEN-BE-01: OPEN — the representative module window was about 153 ms, below the design's >500 ms requirement; see the acceptance report §13.3.

## Plan Progress

| Workstream | Status | Evidence / remaining gate |
| --- | --- | --- |
| R0 baseline and review inventory | Complete | See the reviewed plan and R2 evidence; this status page describes the current integration candidate, not a release. |
| R1 low-risk fixes | Complete | Implemented in the integration history; final PR review and hosted CI remain part of delivery. |
| R2 concurrency safety net | Complete for the approved scope | R2 batch gate and independent review are recorded in the [R2 evidence](superpowers/plans/2026-11-05-r2-nf-evidence.md). T2.7 is explicitly deferred and isolated, not merged. |
| R3 worker contracts and build isolation | Local scope complete; integration review | T3.1-T3.5 implementation and focused evidence are reviewed; isolated Linux CTest passes 134/134. Hosted Windows and sanitizer results remain in R4. |
| R4 ABI, CI, and release gates | Local PR gates pass; hosted rerun pending | Local Linux Qt 5.15.3 build, CTest 132/132, skip gate, plugin-sync verification, format, docs-status, plugin-affinity, and ABI export scan pass. Run `44441072981` passed Qt5, Qt6, TSan, and static gates; Windows DLL staging failed due to an unnormalized `Release/..` path and is fixed in `c4b651a`. Do not call hosted acceptance complete until the next run passes. |
| D1-D4 documentation alignment | Implemented and independently reviewed | README, index, status, ABI/contribution/troubleshooting docs and historical snapshots are aligned. Phase 6 raw build evidence was not archived and is explicitly marked unavailable; final inclusion in the delivery PR remains. |
| D5 documentation discipline gate | Implemented; hosted enforcement pending | Status-policy tests pass 8/8 and an independent review passed. Confirm the hosted job is required by repository branch protection before treating the gate as enforced. |

## December 2026 Workstreams

| Workstream | Status | Evidence / remaining gate |
| --- | --- | --- |
| Multi-region routing, inspector source selector, canvas UX | Complete | Committed as `f88ed1e`; covered by full CTest. |
| Multi-viewport binding/routing, Split3/solo, detachable host windows, ShowImage targetViewport | Complete | Committed as `697f1c3`; `test_multiregion_viewport` and the viewport tests in `test_mainwindow`. Manual dual-screen smoke checklist remains user-side. |
| Engine single-step keep-alive and timing retention (incremental-edit invalidation) | Complete | Fix commit `ff3e945`; Phase 0 edge-case fixes (loop-iteration invalidation, frame/snapshot source filtering, step-cursor pipeline boundaries) with three regression tests in `test_runengine`. |
| Agent P0–P3 upgrade: progressive disclosure, prompt cache, single-source permissions, local-digest compaction, visual-in-the-loop capture, hybrid retrieval, plan/checkpoint/session persistence, contract-level eval harness | Complete | Two independent review rounds passed; agent suites and the 6-scenario / 7-test eval harness within full CTest 144/144. The four explicitly deferred items (quantitative tune expectations, 3D projection snapshots, LLM-summary compaction, live-provider eval) are completed in the Phase 1–4 row below. |
| Agent plan Phase 1–4: quantitative tune expectations (`numericBounds`/`arraySizeBounds`/`equals`/`maxElapsedMs` with structured `expectationFailures`), 3D point-cloud projection snapshots (CPU orthographic heightmaps `top_z`/`front_y`/`side_x` + `auto` GL fallback), LLM-summary compaction mode (`agent/compactionMode`, async separate request identity, silent local-digest fallback, late-callback discard), gated live-provider eval (`DEEPLUX_EVAL_LIVE=1`, env-only credentials, JSON report with pass rate) | Complete | Split into Phase 1+2 / Phase 3 / Phase 4 commits together with this status revision; agent suites (`test_agentactor`, `test_agentcontroller`, `test_agenteval`, `test_agenttoolcontract`) and full CTest green. Negative verification performed for all three phases (z-bounds swap, compaction-branch disable); the live path was smoke-tested against an unreachable endpoint (report structure complete, zero credential leakage). |

## External Acceptance

Real camera/PLC/serial hardware, Windows display and device paths, production SAM model quality, real provider quality, and sustained production-load acceptance remain outside this local CTest result. See the [external validation gates](baseline/agent-phase-8-external-validation-gates.md) for the required evidence.

This page is a snapshot. Update it in the same PR whenever a delivery gate or live project state changes. Historical reports retain their original test evidence and are not rewritten by this summary.
