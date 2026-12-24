# DeepLux Embedded Agent Self-Evolution Execution Plan (Phase 1–3)

- Date: 2026-12-23
- Scope: DeepLux C++17 / Qt Embedded Agent (`src/core/agent`, `src/ui/widgets`, `src/ui/views`, `tests`, `scripts`)
- Design Principles:
  1. **Externalized Structured Memory**: Never mutate `staticSystemPrompt()`; preserve 90%+ Prompt Cache prefix hit rate.
  2. **Scoped Isolation**: Strict separation across `Project` (per-project hash), `Domain` (cross-project plugin/vision playbooks), and `User` (global interaction preferences).
  3. **Evidence-Driven Promotion & Conflict Resolution**: Single implicit signal → `Candidate`; repeated (`>= 2`) or explicit → `Active` / `Pinned`; same `conflictKey` automatically marks older rule `Superseded`.
  4. **Security Invariant**: Self-evolution NEVER weakens `ToolSchema` `dangerous`/`readOnly` policies, confirmation gates, or file-output authorization.
  5. **Human-in-the-Loop Control**: Full visibility, editing, pinning, disabling, deletion, and auditability in GUI and tools.

---

## Data Model (`src/core/agent/AgentMemoryStore.h`)

```cpp
enum class MemoryScope { Project, Domain, User };
enum class MemoryKind { Correction, Preference, FailureLesson, WorkflowRecipe };
enum class MemoryStatus { Candidate, Active, Pinned, Superseded, Disabled };

struct AgentMemoryEntry {
    QString id;                // "mem_<12-hex>"
    MemoryScope scope = MemoryScope::Project;
    MemoryKind kind = MemoryKind::Preference;
    MemoryStatus status = MemoryStatus::Active;
    QString conflictKey;       // optional normalized key, e.g. "CropImage:mode"
    QString rule;              // concise actionable instruction (<= 1000 chars)
    QString rationale;         // optional evidence detail (agent_did -> user_fixed_to)
    QString source;            // explicit | confirm_reject | undo | post_edit_override | tune_rollback | workflow_distill
    QStringList plugins;       // trigger plugin IDs/names
    QStringList tools;         // trigger tool names
    QStringList keywords;      // trigger Chinese/English keywords
    int evidenceCount = 1;
    int hitCount = 0;
    QString createdAt;         // ISO-8601 UTC
    QString updatedAt;         // ISO-8601 UTC
    QString lastHitAt;         // ISO-8601 UTC
    QString supersededBy;      // newer entry id when status == Superseded
};
```

Storage paths (respecting `PathUtils::appDataPath()` and `DEEPLUX_APP_DATA_DIR`):
- `Project`: `<AppData>/agent_sessions/<projectKey>/memory.json`
- `Domain`: `<AppData>/agent_memory/domain_memory.json`
- `User`: `<AppData>/agent_memory/user_prefs.json`
- Usage stats (Phase 3): `<AppData>/agent_memory/tool_usage.json`
- All writes MUST use `QSaveFile` with `setDirectWriteFallback(false)` (atomic commit).

---

## Phase 1: Scoped Memory Store + Tools + Implicit Hooks + Cache-Safe Recall

### Files
- **New**: `src/core/agent/AgentMemoryStore.h`, `src/core/agent/AgentMemoryStore.cpp`
- **Edit**: `src/core/CMakeLists.txt` (register `AgentMemoryStore.{h,cpp}`)
- **Edit**: `src/core/agent/ToolSchema.cpp` (register `remember_rule`, `search_memory`, `forget_memory`, `promote_memory`)
- **Edit**: `src/core/agent/AgentActor.h`, `src/core/agent/AgentActor.cpp`, `src/core/agent/AgentActorKnowledgeAndSam.cpp` (implement tool handlers + `tune_node_with_rollback` rollback lesson capture)
- **Edit**: `src/core/agent/AgentController.cpp` (`undoLastAgentAction` capture + `dynamicStateContext` Top-K memory injection), `src/core/agent/AgentControllerLoop.cpp` (`rejectPendingTools` negative-constraint capture)
- **New**: `tests/test_agentmemory.cpp`, **Edit**: `tests/CMakeLists.txt`

### Interfaces & Contracts
- `AgentMemoryStore`:
  - `upsertEntry(const Project* project, AgentMemoryEntry entry, QString* outId = nullptr)`
    - If `conflictKey` is non-empty and an existing `Candidate`/`Active` entry in the same scope has the same `conflictKey` and same normalized `rule`: increment `evidenceCount` and auto-promote `Candidate` → `Active` when `evidenceCount >= 2`.
    - If same `conflictKey` with a DIFFERENT `rule`: mark prior active/candidate entry `Superseded` with `supersededBy = newId` (never supersede `Pinned` unless `source == "explicit"`).
  - `listEntries(const Project* project, std::optional<MemoryScope> scopeFilter = std::nullopt, bool includeInactive = false)`
  - `searchEntries(const Project* project, const QString& query, const QStringList& activePlugins, int limit = 5)` — BM25 + CJK 2-gram + plugin/tool trigger match + status weight (`Pinned > Active > Candidate`, excluding `Superseded`/`Disabled`).
  - `recallForContext(const Project* project, const QString& recentQuery, int maxEntries = 5, int maxChars = 1200)` — formats compact bullet list, increments `hitCount` & `lastHitAt`.
  - `setEntryStatus(const Project* project, const QString& id, MemoryStatus status)` / `removeEntry(const Project* project, const QString& id)` / `pruneStaleCandidates(const Project* project, int maxAgeDays = 30)`.
- Tools (`ToolSchema.cpp`):
  - `search_memory` (`readOnly`, `core`): `{query?: string, scope?: enum(all|project|domain|user), limit?: integer}`
  - `remember_rule` (write, non-dangerous, `core`): `{rule: string, scope?: enum(project|domain|user), kind?: enum(correction|preference|failure_lesson|workflow_recipe), conflictKey?: string, plugins?: string_array, keywords?: string_array, pinned?: boolean}`
  - `forget_memory` (write, non-dangerous, `knowledge`): `{id: string, scope?: enum(all|project|domain|user)}`
  - `promote_memory` (write, non-dangerous, `knowledge`): `{id: string, status: enum(active|pinned|disabled), scope?: enum(all|project|domain|user)}`

### Unit Test Acceptance (`tests/test_agentmemory.cpp`)
1. `testScopedPersistenceAndProjectIsolation`: Project A memory never leaks into Project B; User/Domain memory shared cleanly; `DEEPLUX_APP_DATA_DIR` isolated.
2. `testEvidencePromotionAndConflictSupersede`: Same `conflictKey`+same rule increments `evidenceCount` and promotes `Candidate` → `Active` at 2; different rule supersedes older entry while preserving `Pinned` against non-explicit overwrites.
3. `testBilingualSearchAndRecallBudget`: Chinese + English CJK 2-gram + plugin trigger recall respects `maxEntries`/`maxChars` and skips `Disabled`/`Superseded`.
4. `testMemoryToolsAndStaticPromptCacheInvariant`: `remember_rule`/`search_memory`/`promote_memory`/`forget_memory` end-to-end; `staticSystemPrompt()` is byte-identical before and after adding memories while `dynamicStateContext()` includes top recalled rule.
5. `testImplicitRejectUndoAndTuneRollbackCapture`: `rejectPendingTools` creates `confirm_reject` candidate, `undoLastAgentAction` creates `undo` candidate, `tune_node_with_rollback` rollback creates `FailureLesson`.

---

## Phase 2: Implicit User Learning (Post-Edit Override + Workflow Distillation) & UI Memory Dialog

### Files
- **Edit**: `src/core/agent/AgentMemoryStore.h`, `src/core/agent/AgentMemoryStore.cpp` (add `recordAgentParamEdit`, `observeUserParamEdit`, `onFlowVerified`, `distillWorkflowRecipe`)
- **Edit**: `src/core/agent/AgentController.h`, `src/core/agent/AgentController.cpp`, `src/core/agent/AgentControllerLoop.cpp` (record recent agent `set_module_params`/`tune_node_with_rollback` writes; expose `observeUserParamEdit(...)`, `distillRecentWorkflow(...)`, `memoryChanged()` signal)
- **Edit**: `src/ui/views/MainWindowLayout.cpp` (wire inspector `paramsChanged` → `AgentController::observeUserParamEdit`, wire `RunEngine::runFinished(success)` / `ProjectManager::projectSaved` → `onFlowVerified`, add "记忆管理…" & "记住当前流程配方" actions in `AgentChatPanel` menu)
- **New**: `src/ui/widgets/AgentMemoryDialog.h`, `src/ui/widgets/AgentMemoryDialog.cpp`, **Edit**: `src/ui/CMakeLists.txt`
- **Edit**: `tests/test_agentmemory.cpp`

### Behavioral Contracts
1. **Noise Filtering**: Pending user param edits in inspector are buffered per `(projectKey, instanceId, paramKey)` and ONLY committed to memory when verified (`RunFinished(success=true)` or `ProjectSaved`). Unverified slider drags are discarded on project close or overwritten by later edits.
2. **Post-Edit Override Detection**: When an Agent edit on `(instanceId, paramKey -> agentValue)` is followed within `300s` (configurable/injectable clock for tests) by a verified user edit on the same `(instanceId, paramKey -> userValue)` with `userValue != agentValue`, create a `Correction` memory (`source: "post_edit_override"`, `conflictKey: "<pluginId>:<paramKey>"`, `rationale: "Agent set <agentValue>; user corrected to <userValue>"`).
3. **Workflow Recipe Distillation**: Extracts active flow's module sequence (`pluginId`), key connections (including `region:*` ports), and viewport layout preset into a `WorkflowRecipe` entry (`Project` or `Domain` scope).
4. **UI Memory Dialog (`AgentMemoryDialog`)**: Scope tabs/filter (`全部/当前工程/领域配方/全局偏好`), search box, table showing Rule / Kind / Status / Source / Hits, buttons for `置顶(Pin)`, `启用/禁用`, `编辑`, `删除`, and `提炼当前流程为配方`.

### Unit Test Acceptance
1. `testPostEditOverrideCreatesAndPromotesCorrection`: Agent sets param → user overrides in window → verified run creates `Candidate` correction → second override promotes to `Active`; unverified edit without run/save creates zero memories.
2. `testDistillWorkflowRecipe`: Multi-module project with dynamic `region:rect_0` connection distills into searchable `WorkflowRecipe`.
3. `testAgentMemoryDialogCrud`: Instantiates `AgentMemoryDialog` offscreen, verifies list display, filter, pin/disable/delete mutations persist to `AgentMemoryStore`.

---

## Phase 3: Playbook Export to Knowledge Base + Adaptive Tool Ranking + Eval Flywheel

### Files
- **Edit**: `src/core/agent/AgentMemoryStore.h`, `src/core/agent/AgentMemoryStore.cpp` (add `recordToolUsage`, `toolUsageCounts`, `topToolCategories`, `exportPlaybookToUserKnowledge`)
- **Edit**: `src/core/agent/ToolSchema.h`, `src/core/agent/ToolSchema.cpp` (`searchTools` accepts optional `QHash<QString, int>` usage boost map; bounded bonus `<= 12` so exact-name/category relevance always wins)
- **Edit**: `src/core/agent/AgentController.cpp`, `src/core/agent/AgentControllerLoop.cpp` (record successful non-core tool usage; pre-activate top project categories capped at 2; pass usage boosts when searching)
- **New**: `scripts/export_audit_to_eval.py`, `scripts/test_export_audit_to_eval.py`
- **Edit**: `tests/test_agentmemory.cpp`, `docs/STATUS.md`

### Behavioral Contracts
1. **Playbook Export**: `exportPlaybookToUserKnowledge(project, entryId)` writes a clean Markdown file `playbook_<sanitized_id>.md` into `AgentActor::userKnowledgeDir()` (strictly checking canonical path stays inside `userKnowledgeDir()`, no path traversal), immediately searchable by `read_documentation` via BM25/CJK.
2. **Adaptive Tool Ranking**: Only successful tool calls increment usage counts; ranking boost is strictly capped (`qMin(12, count * 2)`) and never bypasses `ToolSchema` permissions or empty-query guard.
3. **Offline Eval Flywheel (`scripts/export_audit_to_eval.py`)**:
   - Reads `agent-audit-*.jsonl` and optional `memory.json`, groups recurring errors / rejections / corrections, redacts secrets (API keys `sk-*`, `Bearer *`, absolute home paths `/home/<user>` / `C:\Users\<user>`), and outputs valid `agent-eval-scenarios.json`-compatible JSON.
   - Covered by `scripts/test_export_audit_to_eval.py` asserting schema validity and zero secret/path leakage.

---

## Verification Gate Checklist (All Phases)
- `clang-format --dry-run --Werror` on all new/modified `.h`/`.cpp`
- `cmake --build build -j$(nproc)` & `cmake --build build --target sync-plugins`
- `ctest --test-dir build -j$(nproc) --output-on-failure` (100% pass, including new `test_agentmemory`)
- `python3 scripts/test_export_audit_to_eval.py`
- `python3 scripts/check_ctest_skips.py build/Testing/Temporary/LastTest.log`
- `python3 scripts/check_plugin_abi_exports.py --build-dir build`
- `python3 scripts/check_plugin_affinity.py`
- `python3 scripts/check_docs_status.py --base origin/main`
