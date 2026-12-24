# Agent Session Persistence, Multi-Session Restore & Input History Plan

- Date: 2026-12-23
- Scope:
  1. Multi-session conversation archive/list/switch/delete (`AgentSessionStore` + `AgentController` + `MainWindowLayout`)
  2. Workspace fallback (`_workspace`) for manual save/restore/switch without a saved `.dproj`, while keeping auto-save/auto-restore scoped to saved `.dproj` projects (preserving existing zero-side-effect and project-isolation invariants)
  3. Best-effort auto-save on `abortCurrentTurn()`, `MainWindow::closeEvent()`, and `ProjectManager::projectSaved` (only when `hasConversationHistory()` is true)
  4. Assistant `reasoningContent` restoration in `AgentChatPanel::restoreMessages()`
  5. Multi-line safe `Up`/`Down` input history recall with draft preservation, `@`/`#`/`$` mention popup priority, session-restore merge, and atomic cross-restart persistence (`input_history.json`)

## Worker Slices (Sequential Local Claude Execution + Orchestrator Diff Audit)

### Slice 1 — `AgentSessionStore` (`src/core/agent/AgentSessionStore.{h,cpp}`)
- Add `SessionSummary { sessionId, title, updatedAt, messageCount, promptTokens }`.
- Add `workspaceScopeKey()` (`"_workspace"`) and `scopeKeyFor(const Project*, bool allowGlobalFallback = false)`.
- Add key-based APIs:
  - `saveSessionForKey`, `loadSessionForKey`
  - `listSessionsForKey` / `listSessions` (newest `updatedAt` first, derives `title` from first non-internal `user` message ≤60 chars, includes legacy `session.json` fallback)
  - `loadSessionByIdForKey` / `loadSessionById` (rejects `/`, `\`, `..`, empty)
  - `deleteSessionForKey` / `deleteSession` (path-traversal guarded; removes active `session.json` if matching `sessionId`)
- `saveSessionForKey` writes `<scopeKey>/session.json` AND archives non-empty conversations to `<scopeKey>/sessions/<sanitizedSessionId>.json` (keeping up to 50 archives per scope).
- Add input history persistence under `<AppData>/agent_sessions/input_history.json`:
  - `inputHistoryFilePath()`, `loadInputHistory(int maxCount = 100)`, `saveInputHistory(const QStringList&, int maxCount = 100)` (atomic `QSaveFile`, trims, drops empty, collapses consecutive duplicates, caps to `maxCount`).

### Slice 2 — `AgentController` (`src/core/agent/AgentController.{h,cpp}`)
- Extend `saveSessionForCurrentProject(bool allowGlobalFallback = false) const` and `restoreSessionForCurrentProject(bool allowGlobalFallback = false)`.
- Add `currentSessionId() const`, `listSavedSessions(bool allowGlobalFallback = false) const`, `switchToSavedSession(const QString& sessionId, bool allowGlobalFallback = false)`, `deleteSavedSession(const QString& sessionId, bool allowGlobalFallback = false)`.
- `switchToSavedSession`: saves non-empty current session if different id, cancels in-flight LLM/compaction state, restores messages + `repairOrphanToolGroups()` + plan + tokens + active `session.json`, resets pending tools/confirmations/activated tools, emits `planUpdated`, `usageStatsUpdated`, `sessionRestored`.
- `abortCurrentTurn()`: auto-saves for saved projects when `sessionPersistence` is enabled and `hasConversationHistory()` is true.

### Slice 3 — `AgentChatPanel` (`src/ui/widgets/AgentChatPanel.{h,cpp}`)
- Add `kMaxInputHistory = 100`, `inputHistory()`, `setInputHistory(...)`, `setInputHistoryPersistenceEnabled(bool)`.
- Load persisted input history read-only in constructor; persist on non-empty user message send (`onSendClicked`).
- Implement multi-line safe `Key_Up`/`Key_Down` navigation in `eventFilter`:
  - Priority: `m_mentionPopup` visible > IME `m_composing` / modifiers > visual first/last line check (plus smooth paging when already browsing an unedited history item).
  - Preserves unsent draft in `m_pendingDraft` and restores it when navigating past the newest entry.
  - Guarded by `m_applyingHistory` so `onInputChanged` resets history index on manual edits and skips mention popup during history fill.
- In `restoreMessages`: restore `msg.reasoningContent` via `setLastAgentReasoning(...)` and merge restored user prompts into `m_inputHistory` in memory (no disk write).

### Slice 4 — `MainWindow` Lifecycle & Menu (`src/ui/views/MainWindowLayout.cpp`, `src/ui/views/MainWindow.cpp`)
- `checkpointMenuRequested` menu:
  - Manual save/restore pass `allowGlobalFallback = true`.
  - "新建/清空对话" archives non-empty conversation before clearing (when `sessionPersistence` enabled).
  - Add "历史会话" submenu showing saved sessions with active `✓` marker, title, message count, timestamp, click-to-switch, plus delete confirmation or direct switch.
- `MainWindow`: connect `ProjectManager::projectSaved` and hook `closeEvent()` (before `saveSettings()`) to auto-save named-project conversations when `sessionPersistence` is enabled and `hasConversationHistory()` is true.

### Slice 5 — Unit Tests (`tests/test_agentsession_history.cpp`, `tests/CMakeLists.txt`)
- Register `test_agentsession_history.cpp` in `TEST_SOURCES` and `FAST_TESTS` (labels: `agent;fast`).
- Cover multi-session archive/list/switch/delete, path traversal guard, workspace fallback vs saved-project isolation, input history round-trip, `↑`/`↓` draft preservation & multi-line cursor boundaries, `@` mention priority, reasoning + history restoration, and abort auto-save.

## Verification Gates
- `cmake --build build -j$(nproc)`
- `ctest --test-dir build -R "test_agentsession_history|test_agentcontroller|test_agenteval|test_agent_draft_restore|test_agent_sam_annotator_handoff|test_agentstreamui|test_agentclosedloop" --output-on-failure`
- Full `ctest --test-dir build -j$(nproc) --output-on-failure`
- `clang-format --dry-run --Werror` on all touched C++ files + `git diff --check`
- `scripts/check_docs_status.py --base origin/main` & `scripts/check_ctest_skips.py`
