# Agent Multimodal Display-Driven Parameter Tuning Plan (Phase A → B → C)

- Date: 2026-12-24
- Goal: Enable DeepLux's multimodal Agent to accurately inspect 2D/3D visual outputs, quantitatively diagnose image/point-cloud distributions, rapidly compare parameter sweeps via Contact Sheets, tune parameters with atomic Before/After visual comparison and rollback, leverage family-specific plugin tuning hints, and persist converged tuning recipes into scoped memory.

## Architecture Overview

Pure CPU visual/statistical/profile primitives live in a dedicated core module `src/core/agent/VisualTuningHelpers.{h,cpp}` (zero GUI dependency, 100% headless/offscreen testable), wired into `ToolSchema`, `AgentActor`, `AgentControllerSnapshot`, `DEEPLUX.md`, and `AgentController::defaultSystemPrompt()`.

## Sequential Local-Claude Worker Slices (+ Orchestrator Diff Audit)

### Slice 1 — Pure Core Visual Tuning Engine (`src/core/agent/VisualTuningHelpers.{h,cpp}`, `src/core/CMakeLists.txt`)
Covers pure CPU helpers shared by Phase A, B, and C:
- **Phase A**:
  - `parseCropRect(const QJsonValue& val, QRect* outRect, QString* outError)` — validates `[x, y, w, h]` (`w > 0, h > 0`, finite integers).
  - `applyCropAndGrid(const QImage& src, const QRect& cropRect, bool annotateGrid, int gridStepPx = 0, QRect* outAppliedCrop = nullptr)`:
    - Clamps `cropRect` to `src.rect()` (returns null if disjoint).
    - When `annotateGrid`, draws semi-transparent pixel grid with original-image coordinate labels (`appliedCrop.x() + dx`, `appliedCrop.y() + dy`) and a compact dimension/crop badge.
  - `composeBeforeAfterComparison(const QImage& beforeImg, const QImage& afterImg, const QString& beforeLabel, const QString& afterLabel, bool includeDiffHighlight = false)`:
    - Side-by-side comparison (`Before` | `After` [| `Diff` when `includeDiffHighlight && sameSize`]), each panel scaled to ≤640px wide with crisp dark header bars and diff ratio badge.
  - `composePointCloudMultiView(const PointCloudData& cloud, int cellW = 480, int cellH = 360, QString* outErrorCode = nullptr, QString* outErrorText = nullptr)`:
    - 2×2 composite: `TopZ`, `FrontY`, `SideX` (via `PointCloudProjection::project`) + 4th cell rendering a 3D Stats & Z-Histogram summary card.
- **Phase B**:
  - `analyzeImageRegionStats(const QImage& image, const QRect& roi = QRect())`:
    - Returns JSON: `width`, `height`, `roi`, `grayscale` (`min`, `max`, `mean`, `stddev`, `p5`, `p25`, `p50`, `p75`, `p95`, `otsuThreshold`, `peaks`, `nonZeroRatio`), `meanGradient`, and optional `rgbMean` (`r`, `g`, `b`).
  - `analyzePointCloudStats(const PointCloudData& cloud)`:
    - Returns JSON: `totalPoints`, `finitePoints`, `bounds` (`minX..maxZ`, `spanX/Y/Z`), `zStats` (`mean`, `stddev`, `p1`, `p5`, `p25`, `p50`, `p75`, `p95`, `p99`, `outlierRatio`), `zHistogram` (10 bins).
  - `composeParameterSweepSheet(const QList<SweepCell>& cells, const QString& headerTitle, int cellW = 420, int cellH = 320)`:
    - `2×1` / `2×2` / `3×2` Contact Sheet with parameter + metric header bars and green/red status borders.
- **Phase C**:
  - `tuningHintsForPlugin(const QString& pluginName, const QString& category)`:
    - Classifies into 5 families (`roi_geometry`, `preprocess_segmentation`, `measurement_caliper`, `sam_ai`, `pointcloud_3d`, plus `general` fallback) and returns `{family, recommendedCapture, recommendedTools, symptomToParam}` tailored for high-frequency DeepLux plugins.

### Slice 2 — Tool Schema, Image Attachment Routing & Actor Dispatch (`src/core/agent/ToolSchema.cpp`, `src/core/agent/AgentControllerSnapshot.cpp`, `src/core/agent/AgentActor.{h,cpp}`)
- Extend `capture_viewport_image`: add `annotateGrid` (boolean), `cropRect` (array `[x,y,w,h]`), and `multi_view` in `projection`.
- Extend `inspect_viewport_or_port`: add `annotateGrid` (boolean) and `cropRect` (array `[x,y,w,h]`).
- Extend `tune_node_with_rollback`: add `captureComparison` (boolean), `comparisonTarget` (object), `rememberOnSuccess` (boolean).
- Register `analyze_image_region` (`makeReadOnlyTool`, category `core`): `{viewportId?, nodeName?, port?, regionId?, rect?}`.
- Register `preview_parameter_sweep` (`makeDangerousTool`, timeout 300000ms, category `core`): `{nodeName, paramKey, values, captureTarget?, timeoutMs?}`.
- Add `tune_node_with_rollback` and `preview_parameter_sweep` to `isImageProducingTool()` in `AgentControllerSnapshot.cpp`.
- Add `analyzeImageRegion`, `previewParameterSweep`, and `m_bestTunedParams` member in `AgentActor.{h,cpp}` and dispatch both tools.

### Slice 3 — Actor Visual Tuning Implementation (`src/core/agent/AgentActorKnowledgeAndSam.cpp`)
- **Phase A**:
  - `captureViewportImage`: support `projection == "multi_view"` + `cropRect` + `annotateGrid`.
  - `inspectViewportOrPort`: support `cropRect` + `annotateGrid` on both viewport and module-port captures.
  - `tuneNodeWithRollback`: support `captureComparison` (capture before image → run trial → capture after image BEFORE rollback so failures are visible → compose side-by-side comparison PNG with param/metric headers → return `imagePath`), track `m_bestTunedParams` (best-so-far per instanceId, reported on rollback), and when `expectationMet && rememberOnSuccess`, upsert `MemoryKind::Preference` (`source: "visual_tune_converged"`) into `AgentMemoryStore`.
- **Phase B**:
  - Implement `analyzeImageRegion(params)`: resolves 2D image or 3D point cloud from viewport / node+port / regionId / last output, validates optional `rect`, returns structured JSON stats.
  - Implement `previewParameterSweep(params)`: validates `nodeName`, `paramKey`, `values` (2..6 items); saves `priorRawParams` with guaranteed RAII restore; runs each candidate, captures image + extracts compact metrics, restores original parameters, composes Contact Sheet PNG, returns `imagePath`, `candidates`, `parametersRestored: true`.

### Slice 4 — Phase C Schema Hints, Knowledge Base & Prompt (`src/core/agent/AgentActorOutputs.cpp`, `src/core/agent/knowledge/DEEPLUX.md`, `src/core/agent/AgentController.cpp`)
- Attach `tuningHints` in `AgentActor::getModuleParamsSchema` (additive field).
- Update `DEEPLUX.md` and `AgentController::defaultSystemPrompt()` with concise multimodal visual parameter tuning SOP.

### Slice 5 — Contract Update & Unit Tests (`tests/test_agenttoolcontract.cpp`, `tests/test_agent_visual_tuning.cpp`, `tests/CMakeLists.txt`)
- Update `capture_viewport_image` param count contract (`3 → 5`) in `tests/test_agenttoolcontract.cpp`.
- Add `tests/test_agent_visual_tuning.cpp` (registered in `TEST_SOURCES` & `FAST_TESTS`, labels `agent;fast`) covering all Phase A/B/C features.

## Verification Gates
- `cmake --build build -j24`
- Targeted CTest (`test_agent_visual_tuning`, `test_agenttoolcontract`, `test_toolschema`, `test_agentactor`, `test_agentcontroller`, `test_agenteval`, `test_agentmemory`)
- Full `ctest --test-dir build -j24 --output-on-failure`
- `clang-format --dry-run --Werror`, `git diff --check`, `check_ctest_skips.py`, `check_plugin_abi_exports.py`, `check_plugin_affinity.py`, `test_ci_plugin_isolation.py`, `check_docs_status.py --base origin/main`
