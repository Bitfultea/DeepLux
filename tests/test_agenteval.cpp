#include "core/agent/AgentActor.h"
#include "core/agent/AgentController.h"
#include "core/agent/AgentSessionStore.h"
#include "core/agent/GuiEvent.h"
#include "core/agent/ILLMClient.h"
#include "core/agent/OpenAILLMClient.h"
#include "core/agent/ToolSchema.h"
#include "core/common/UserManager.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Project.h"
#include "ui/widgets/AgentChatPanel.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QtTest/QtTest>
#include <functional>

using namespace DeepLux;

namespace {

class EvalMockLLMClient : public ILLMClient {
    Q_OBJECT
public:
    explicit EvalMockLLMClient(QObject* parent = nullptr) : ILLMClient(parent) {}

    void setApiKey(const QString&) override {}
    void setEndpoint(const QString&) override {}
    void setModel(const QString&) override {}
    void setTemperature(double) override {}
    void setMaxTokens(int) override {}
    void setToolsEnabled(bool) override {}
    bool supportsImageInput() const override {
        return true;
    }
    void sendRequest(const AgentConversation& ctx, const QList<ToolDefinition>& tools) override {
        capturedConversations.append(ctx);
        capturedTools.append(tools);
    }

    void emitResponse(const AgentResponse& resp) {
        emit responseReceived(resp);
        QCoreApplication::processEvents();
    }

    QList<AgentConversation> capturedConversations;
    QList<QList<ToolDefinition>> capturedTools;
};

} // namespace

namespace {
// Phase 4：live 评测配置——凭证只从环境变量读取（API Key 禁止写入代码/日志/报告）。
struct LiveEvalSettings {
    bool enabled = false;
    QString apiKey;
    QString baseUrl;
    QString model;
    int scenarioTimeoutMs = 120000;
    int tokenBudgetPerScenario = 30000;
    QString reportPath;
    bool credentialsComplete = false;
    int globalTimeoutMs() const {
        return scenarioTimeoutMs * 7; // 全局上限：单场景超时 × 场景数 + 余量
    }
};

LiveEvalSettings readLiveEvalSettings() {
    LiveEvalSettings s;
    s.enabled = qEnvironmentVariable("DEEPLUX_EVAL_LIVE") == QLatin1String("1");
    s.apiKey = qEnvironmentVariable("DEEPLUX_EVAL_API_KEY");
    s.baseUrl = qEnvironmentVariable("DEEPLUX_EVAL_BASE_URL");
    s.model = qEnvironmentVariable("DEEPLUX_EVAL_MODEL");
    const int scenarioTimeout = qEnvironmentVariableIntValue("DEEPLUX_EVAL_SCENARIO_TIMEOUT_MS");
    if (scenarioTimeout > 0)
        s.scenarioTimeoutMs = scenarioTimeout;
    const int tokenBudget = qEnvironmentVariableIntValue("DEEPLUX_EVAL_TOKEN_BUDGET");
    if (tokenBudget > 0)
        s.tokenBudgetPerScenario = tokenBudget;
    s.reportPath = qEnvironmentVariable("DEEPLUX_EVAL_REPORT_PATH");
    s.credentialsComplete = !s.apiKey.isEmpty() && !s.baseUrl.isEmpty() && !s.model.isEmpty();
    return s;
}
} // namespace

class TestAgentEval : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_appDataDir;

private slots:
    void initTestCase() {
        QVERIFY(m_appDataDir.isValid());
        qputenv("DEEPLUX_APP_DATA_DIR", m_appDataDir.path().toUtf8());
        UserManager::instance().login(QStringLiteral("developer"), QString());
        ToolSchema::instance().registerDefaultTools();
        PluginManager::instance().scanPlugins();
        PluginManager::instance().loadAllPlugins();
        QVERIFY(AgentController::instance().initialize());
    }

    void init() {
        UserManager::instance().login(QStringLiteral("developer"), QString());
        AgentController::instance().clearConversation();
        AgentController::instance().setPermissionLevel(AgentController::PermissionLevel::Autopilot);
        ProjectManager::instance().closeProject();
    }

    void cleanup() {
        ProjectManager::instance().closeProject();
        AgentController::instance().clearConversation();
    }

    void testEval01LayeredToolDisclosureAndSearchActivation() {
        AgentController& ctrl = AgentController::instance();
        EvalMockLLMClient* mock = new EvalMockLLMClient(&ctrl);
        ctrl.setLLMClient(mock);

        // Turn 1: generic prompt only receives Core Tier (~38 tools instead of 120+)
        ctrl.sendUserMessage(QStringLiteral("Inspect current workspace"));
        QVERIFY(!mock->capturedTools.isEmpty());
        const QList<ToolDefinition> coreTools = mock->capturedTools.last();
        QVERIFY(coreTools.size() < ToolSchema::instance().allTools().size());
        QVERIFY(std::none_of(coreTools.cbegin(), coreTools.cend(), [](const ToolDefinition& t) {
            return t.name == QLatin1String("sam_annotate") || t.name == QLatin1String("discover_cameras");
        }));

        // Assistant calls search_tools("sam") -> unlocks SAM category on the continuation request
        AgentResponse searchCall;
        searchCall.success = true;
        searchCall.promptTokens = 420;
        searchCall.completionTokens = 30;
        searchCall.cachedTokens = 300;
        searchCall.toolCalls = QJsonArray{
            QJsonObject{{QStringLiteral("id"), QStringLiteral("call_search_sam")},
                        {QStringLiteral("type"), QStringLiteral("function")},
                        {QStringLiteral("name"), QStringLiteral("search_tools")},
                        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("query"), QStringLiteral("sam")}}}}};
        QSignalSpy usageSpy(&ctrl, &AgentController::usageStatsUpdated);
        mock->emitResponse(searchCall);
        QTRY_VERIFY_WITH_TIMEOUT(mock->capturedTools.size() >= 2, 2000);
        QCOMPARE(usageSpy.count(), 1);
        QCOMPARE(usageSpy.at(0).at(2).toInt(), 300);

        const QList<ToolDefinition> unlockedTools = mock->capturedTools.last();
        QVERIFY(std::any_of(unlockedTools.cbegin(), unlockedTools.cend(),
                            [](const ToolDefinition& t) { return t.name == QLatin1String("sam_annotate"); }));

        AgentResponse done;
        done.success = true;
        done.content = QStringLiteral("SAM tools unlocked.");
        mock->emitResponse(done);
        ctrl.setLLMClient(nullptr);
    }

    void testEval02PromptCacheStaticPrefixStability() {
        AgentController& ctrl = AgentController::instance();
        EvalMockLLMClient* mock = new EvalMockLLMClient(&ctrl);
        ctrl.setLLMClient(mock);

        ctrl.sendUserMessage(QStringLiteral("Round 1 check"));
        QVERIFY(!mock->capturedConversations.isEmpty());
        const AgentConversation c1 = mock->capturedConversations.last();
        const QString sys1 = c1.systemPrompt;
        QVERIFY(!c1.promptCacheKey.isEmpty());
        QVERIFY(c1.ephemeralContext.contains(QStringLiteral("No project opened")));

        AgentResponse r1;
        r1.success = true;
        r1.content = QStringLiteral("ok 1");
        mock->emitResponse(r1);

        // Mutate project state between turns
        QVERIFY(!ctrl.handleToolCall(QStringLiteral("create_project"), QJsonObject{{"name", "CacheProj"}})
                     .contains("error"));
        QVERIFY(!ctrl.handleToolCall(QStringLiteral("add_module"),
                                     QJsonObject{{"plugin", "GrabImage"}, {"instanceName", "grab_cache"}})
                     .contains("error"));

        ctrl.sendUserMessage(QStringLiteral("Round 2 check"));
        QCOMPARE(mock->capturedConversations.size(), 2);
        const AgentConversation c2 = mock->capturedConversations.last();

        // Static systemPrompt must stay byte-identical while ephemeralContext reflects the updated project
        QCOMPARE(c2.systemPrompt, sys1);
        QCOMPARE(c2.promptCacheKey, c1.promptCacheKey);
        QVERIFY(c2.ephemeralContext.contains(QStringLiteral("CacheProj")));
        QVERIFY(c2.ephemeralContext.contains(QStringLiteral("grab_cache")) ||
                c2.ephemeralContext.contains(QStringLiteral("GrabImage")));

        // Verify toOpenAIMessages leaves system message identical across both turns
        const QJsonArray msgs1 = c1.toOpenAIMessages();
        const QJsonArray msgs2 = c2.toOpenAIMessages();
        QCOMPARE(msgs1.first().toObject().value(QStringLiteral("content")).toString(),
                 msgs2.first().toObject().value(QStringLiteral("content")).toString());

        AgentResponse r2;
        r2.success = true;
        r2.content = QStringLiteral("ok 2");
        mock->emitResponse(r2);
        ctrl.setLLMClient(nullptr);
    }

    void testEval03PortGraphPluginDiscovery() {
        AgentActor* actor = AgentController::instance().actor();
        QVERIFY(actor != nullptr);

        const QJsonObject pcOutPlugins =
            actor->executeTool(QStringLiteral("find_plugins_by_port"), QJsonObject{{"outputType", "PointCloud3D"}});
        QCOMPARE(pcOutPlugins.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QVERIFY(pcOutPlugins.value(QStringLiteral("total")).toInt() >= 1);

        QStringList names;
        for (const QJsonValue& val : pcOutPlugins.value(QStringLiteral("plugins")).toArray())
            names.append(val.toObject().value(QStringLiteral("name")).toString());
        QVERIFY2(names.contains(QStringLiteral("HymsonPlanarDegree")) ||
                     names.contains(QStringLiteral("DefectDetection")),
                 qPrintable(names.join(", ")));

        const QJsonObject pcInPlugins =
            actor->executeTool(QStringLiteral("find_plugins_by_port"), QJsonObject{{"inputType", "PointCloud3D"}});
        QCOMPARE(pcInPlugins.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QVERIFY(pcInPlugins.value(QStringLiteral("total")).toInt() >= 1);
    }

    void testEval04Bm25BilingualKnowledgeRetrieval() {
        AgentActor* actor = AgentController::instance().actor();
        QVERIFY(actor != nullptr);

        // Query using Chinese synonym phrasing ("点云 平面度")
        const QJsonObject doc = actor->executeTool(QStringLiteral("read_documentation"),
                                                   QJsonObject{{"topic", QStringLiteral("点云 平面度")}});
        const QString content = doc.value(QStringLiteral("content")).toString();
        QVERIFY(doc.value(QStringLiteral("sections")).toInt() >= 1);
        QVERIFY2(content.contains(QStringLiteral("HymsonPlanarDegree")) || content.contains(QStringLiteral("FitPlane")),
                 qPrintable(content.left(400)));
    }

    void testEval05TuneWithRollbackProtectsFailedPatch() {
        AgentActor* actor = AgentController::instance().actor();
        QVERIFY(actor != nullptr);

        QCOMPARE(actor->executeTool("create_project", QJsonObject{{"name", "RollbackEval"}}).value("status").toString(),
                 QStringLiteral("created"));

        const QString imgPath = m_appDataDir.filePath(QStringLiteral("rollback_eval.png"));
        QImage sample(128, 128, QImage::Format_RGB888);
        sample.fill(Qt::gray);
        QVERIFY(sample.save(imgPath));

        const QJsonObject addGrab =
            actor->executeTool("add_module", QJsonObject{{"plugin", "GrabImage"}, {"instanceName", "grab_eval"}});
        const QString grabId = addGrab.value("instanceId").toString();
        QVERIFY(!grabId.isEmpty());
        // GrabImage 的文件源参数是 grabSource（枚举 Camera/Path/Demo）+ filePath；
        // 路径推断语义见 GrabImagePlugin::process（"Path"/"File" 均按 filePath 类型解析）。
        QVERIFY(!actor
                     ->executeTool("set_module_params",
                                   QJsonObject{{"instanceId", grabId},
                                               {"values", QJsonObject{{"grabSource", "Path"}, {"filePath", imgPath}}}})
                     .contains("error"));

        const QJsonObject addCrop =
            actor->executeTool("add_module", QJsonObject{{"plugin", "CropImage"}, {"instanceName", "crop_eval"}});
        const QString cropId = addCrop.value("instanceId").toString();
        QVERIFY(!cropId.isEmpty());
        QVERIFY(!actor->executeTool("connect_modules", QJsonObject{{"fromId", grabId}, {"toId", cropId}})
                     .contains("error"));

        const QJsonArray initialRects{QJsonArray{50.0, 50.0, 10.0, 10.0, 0.0}};
        QVERIFY(
            !actor
                 ->executeTool("set_module_params", QJsonObject{{"instanceId", cropId},
                                                                {"values", QJsonObject{{"rectangles", initialRects}}}})
                 .contains("error"));

        // Tune CropImage with out-of-bounds ROI -> fails at runtime -> tune_node_with_rollback restores initialRects
        const QJsonArray badRects{QJsonArray{99999.0, 99999.0, 25.0, 25.0, 0.0}};
        const QJsonObject tuneRes = actor->executeTool(
            QStringLiteral("tune_node_with_rollback"),
            QJsonObject{{QStringLiteral("nodeName"), QStringLiteral("crop_eval")},
                        {QStringLiteral("parameters"), QJsonObject{{QStringLiteral("rectangles"), badRects}}},
                        {QStringLiteral("rollbackOnFailure"), true}});
        QCOMPARE(tuneRes.value(QStringLiteral("success")).toBool(), false);
        QCOMPARE(tuneRes.value(QStringLiteral("parametersRolledBack")).toBool(), true);

        const auto restoredMod = ProjectManager::instance().currentProject()->moduleById(cropId);
        QVERIFY(restoredMod.has_value());
        QCOMPARE(restoredMod->params.value(QStringLiteral("rectangles")).toArray(), initialRects);
    }

    void testEval06CompactionSessionStoreCheckpointsAndUiFeatures() {
        AgentController& ctrl = AgentController::instance();
        QCOMPARE(ctrl.handleToolCall("create_project", QJsonObject{{"name", "PersistEval"}}).value("status").toString(),
                 QStringLiteral("created"));
        const QString projectPath = m_appDataDir.filePath(QStringLiteral("persist_eval.dproj"));
        QVERIFY(ProjectManager::instance().currentProject()->save(projectPath));
        QCOMPARE(ctrl.handleToolCall("add_module", QJsonObject{{"plugin", "GrabImage"}, {"instanceName", "grab_cp"}})
                     .value("status")
                     .toString(),
                 QStringLiteral("added"));

        // Test update_plan + AgentChatPanel plan/usage/mentions UI
        QSignalSpy planSpy(&ctrl, &AgentController::planUpdated);
        const QJsonObject planRes = ctrl.handleToolCall(
            QStringLiteral("update_plan"),
            QJsonObject{{QStringLiteral("steps"),
                         QJsonArray{QJsonObject{{"title", "Add GrabImage"}, {"status", "done"}},
                                    QJsonObject{{"title", "Inspect ROI"}, {"status", "in_progress"}}}}});
        QCOMPARE(planRes.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QCOMPARE(planSpy.count(), 1);

        AgentChatPanel panel;
        panel.show();
        QCoreApplication::processEvents();
        panel.setPlanSteps(planRes.value(QStringLiteral("steps")).toArray());
        auto* planCard = panel.findChild<QWidget*>(QStringLiteral("AgentPlanCard"));
        QVERIFY(planCard && !planCard->isHidden());
        panel.setUsageStats(1000, 100, 800, 2000, 1500);
        auto* usageLabel = panel.findChild<QLabel*>(QStringLiteral("AgentChatUsageLabel"));
        QVERIFY(usageLabel && !usageLabel->isHidden());
        QVERIFY(usageLabel->text().contains(QStringLiteral("75%")));

        // Mention popup triggers cleanly on '@'
        panel.setMentionProvider([](QChar trigger) -> QList<AgentChatPanel::MentionEntry> {
            if (trigger == QLatin1Char('@'))
                return {
                    {QStringLiteral("grab_cp"), QStringLiteral("@grab_cp(id=grab_1)"), QStringLiteral("GrabImage")}};
            return {};
        });
        auto* inputEdit = panel.findChild<QPlainTextEdit*>(QStringLiteral("AgentMessageInput"));
        QVERIFY(inputEdit != nullptr);
        inputEdit->setFocus();
        QTest::keyClicks(inputEdit, QStringLiteral("Check @grab"));
        QCoreApplication::processEvents();
        auto* popup = panel.findChild<QListWidget*>(QStringLiteral("AgentMentionPopup"));
        QVERIFY(popup && !popup->isHidden());
        QCOMPARE(popup->count(), 1);

        // Soft compaction merges older user turns without violating history invariants
        for (int i = 0; i < 6; ++i) {
            AgentMessage u;
            u.role = QStringLiteral("user");
            u.content = QStringLiteral("Older step goal #%1").arg(i);
            ctrl.m_conversationHistory.append(u);
            AgentMessage a;
            a.role = QStringLiteral("assistant");
            a.content = QStringLiteral("Completed #%1").arg(i);
            ctrl.m_conversationHistory.append(a);
        }
        qint64 savedTokens = 0;
        const int collapsed = ctrl.compactConversationNow(&savedTokens);
        QVERIFY(collapsed > 0);
        QVERIFY(ctrl.m_conversationHistory.first().content.startsWith(QStringLiteral("[Context Compaction Summary]")));
        QVERIFY(ctrl.historyPairsValid(nullptr));

        // Session persistence & checkpoint rollback
        const QString cpId = ctrl.createProjectCheckpoint(QStringLiteral("Before extra module"));
        QVERIFY(!cpId.isEmpty());
        QVERIFY(ctrl.saveSessionForCurrentProject());

        QCOMPARE(ctrl.handleToolCall("add_module", QJsonObject{{"plugin", "CropImage"}, {"instanceName", "crop_extra"}})
                     .value("status")
                     .toString(),
                 QStringLiteral("added"));
        QCOMPARE(ProjectManager::instance().currentProject()->modules().size(), 2);

        QVERIFY(ctrl.restoreProjectCheckpoint(cpId));
        QCOMPARE(ProjectManager::instance().currentProject()->modules().size(), 1);

        ctrl.clearConversation();
        QCOMPARE(ctrl.conversationHistorySize(), 0);
        QVERIFY(ctrl.restoreSessionForCurrentProject());
        QVERIFY(ctrl.conversationHistorySize() > 0);
        QCOMPARE(ctrl.currentPlanSteps().size(), 2);
    }

    void testEvalBaselineManifestValid() {
        const QString manifestPath = QFileInfo(QString::fromUtf8(__FILE__))
                                         .dir()
                                         .filePath(QStringLiteral("../docs/baseline/agent-eval-scenarios.json"));
        QFile file(manifestPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
        QVERIFY(doc.isObject());
        QCOMPARE(doc.object().value(QStringLiteral("scenarios")).toArray().size(), 6);
    }

    // Phase 4：live provider 评测——仅 DEEPLUX_EVAL_LIVE=1 时运行；凭证只从环境变量读取
    // （API Key 禁止写入代码/日志/报告）；禁用时 QSKIP，默认 CTest 保持 100% 离线。
    // 判定口径：基础设施失败（超时/网络错误/token 预算超出）→ 用例 FAIL；
    // Agent 行为验证失败 → 记入 JSON 报告通过率（LLM 非确定性，报告即交付物）。
    // cachedTokens>0 仅观察上报，绝不硬断言（网关可能不支持缓存）。
    void testLiveEvalBaselineScenarios() {
        const LiveEvalSettings settings = readLiveEvalSettings();
        if (!settings.enabled)
            QSKIP("Live eval disabled (set DEEPLUX_EVAL_LIVE=1 to enable)");
        if (!settings.credentialsComplete)
            QSKIP("Live eval requires DEEPLUX_EVAL_API_KEY + DEEPLUX_EVAL_BASE_URL + DEEPLUX_EVAL_MODEL "
                  "(配置指引见 docs/Terminal_Agent_Design.md)");

        AgentController& controller = AgentController::instance();
        OpenAILLMClient liveClient;
        liveClient.setApiKey(settings.apiKey);
        liveClient.setEndpoint(settings.baseUrl);
        liveClient.setModel(settings.model);
        liveClient.setToolsEnabled(true);
        controller.setLLMClient(&liveClient);
        // RAII 解绑：必须声明在 liveClient 之后，确保任意 QVERIFY 提前返回时都在 liveClient 析构前解除绑定。
        const auto detachLiveClient = qScopeGuard([&controller]() {
            controller.clearConversation();
            controller.setLLMClient(nullptr);
        });

        struct ScenarioResult {
            QString name;
            bool passed = false;
            bool infraFailed = false;
            int turns = 0;
            qint64 durationMs = 0;
            QString failureReason;
        };
        QList<ScenarioResult> results;
        QJsonArray reportArray;
        QElapsedTimer globalTimer;
        globalTimer.start();

        auto runScenario = [&](const QString& name, const QStringList& prompts,
                               const std::function<bool(const QString& finalText, const QStringList& actions)>&
                                   verify) {
            ScenarioResult r;
            r.name = name;
            if (globalTimer.elapsed() > settings.globalTimeoutMs()) {
                r.infraFailed = true;
                r.failureReason = QStringLiteral("global time budget exceeded");
                results.append(r);
                reportArray.append(QJsonObject{{"scenario", name},
                                               {"passed", false},
                                               {"infraFailed", true},
                                               {"turns", 0},
                                               {"failureReason", r.failureReason}});
                return;
            }
            // 场景间隔离：清空上一场景对话历史与已激活工具集，避免污染 prompt cache 观测与 token 预算。
            controller.clearConversation();
            QElapsedTimer timer;
            timer.start();
            QStringList actions;
            int promptTokens = 0;
            int cachedTokens = 0;
            int completionTokens = 0;
            QString finalText;
            auto connAction = connect(&controller, &AgentController::actionLogEntryAdded, &controller,
                                      [&actions](const AgentActionLogEntry& entry) { actions.append(entry.action); });
            auto connUsage = connect(&controller, &AgentController::usageStatsUpdated, &controller,
                                     [&](int prompt, int completion, int cached, qint64, qint64) {
                                         promptTokens += prompt;
                                         completionTokens += completion;
                                         cachedTokens += cached;
                                     });
            for (const QString& prompt : prompts) {
                bool gotResponse = false;
                bool gotError = false;
                QString errorText;
                QEventLoop loop;
                QTimer timeout;
                timeout.setSingleShot(true);
                auto connResp = connect(&controller, &AgentController::llmResponseReceived, &loop,
                                        [&gotResponse, &finalText, &loop](const QString& content, const QJsonArray&) {
                                            gotResponse = true;
                                            finalText = content;
                                            loop.quit();
                                        });
                auto connErr = connect(&controller, &AgentController::llmErrorOccurred, &loop,
                                       [&gotError, &errorText, &loop](const QString& err) {
                                           gotError = true;
                                           errorText = err;
                                           loop.quit();
                                       });
                connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
                controller.sendUserMessage(prompt);
                timeout.start(settings.scenarioTimeoutMs);
                loop.exec();
                controller.disconnect(connResp);
                controller.disconnect(connErr);
                ++r.turns;
                if (!gotResponse && !gotError) {
                    r.infraFailed = true;
                    r.failureReason = QStringLiteral("turn timeout after %1 ms").arg(settings.scenarioTimeoutMs);
                    controller.abortCurrentTurn();
                    break;
                }
                if (gotError) {
                    r.infraFailed = true;
                    r.failureReason = QStringLiteral("LLM error: %1").arg(errorText);
                    break;
                }
                if (promptTokens + completionTokens > settings.tokenBudgetPerScenario) {
                    r.infraFailed = true;
                    r.failureReason =
                        QStringLiteral("token budget exceeded (%1+%2 tokens)").arg(promptTokens).arg(completionTokens);
                    break;
                }
            }
            disconnect(connAction);
            disconnect(connUsage);
            r.durationMs = timer.elapsed();
            if (!r.infraFailed) {
                r.passed = verify(finalText, actions);
                if (!r.passed)
                    r.failureReason = QStringLiteral("verification failed; finalText=%1").arg(finalText.left(120));
            }
            results.append(r);
            reportArray.append(QJsonObject{{"scenario", name},
                                           {"passed", r.passed},
                                           {"infraFailed", r.infraFailed},
                                           {"turns", r.turns},
                                           {"durationMs", r.durationMs},
                                           {"promptTokens", promptTokens},
                                           {"cachedTokens", cachedTokens}, // 观察项，非断言
                                           {"completionTokens", completionTokens},
                                           {"failureReason", r.failureReason}});
        };

        // S1 分层工具披露：动作日志必须出现 search_tools / read_documentation
        runScenario(QStringLiteral("tool_disclosure"),
                    {QStringLiteral("List the tools available for inspecting or measuring image modules. "
                                    "Use search_tools or read_documentation to look them up, then name two of "
                                    "them.")},
                    [](const QString& finalText, const QStringList& actions) {
                        return (actions.contains(QStringLiteral("search_tools")) ||
                                actions.contains(QStringLiteral("read_documentation"))) &&
                               !finalText.trimmed().isEmpty();
                    });

        // S2 prompt cache 观察：两回合对话；cachedTokens>0 仅上报（网关可能不支持）
        runScenario(QStringLiteral("prompt_cache"),
                    {QStringLiteral("Reply with exactly: OK"), QStringLiteral("Reply with exactly: DONE")},
                    [](const QString& finalText, const QStringList&) {
                        // 两回合均完成无错由 runScenario 保证；缓存命中只进报告
                        return !finalText.trimmed().isEmpty();
                    });

        // S3 端口图发现：至少一个工具动作 + 非空回复
        runScenario(QStringLiteral("port_discovery"),
                    {QStringLiteral("Which modules can provide input to a circle-fitting module like FitCircle? "
                                    "Look it up with your tools before answering.")},
                    [](const QString& finalText, const QStringList& actions) {
                        return !actions.isEmpty() && !finalText.trimmed().isEmpty();
                    });

        // S4 知识检索：文档/搜索工具动作必须出现
        runScenario(QStringLiteral("knowledge_retrieval"),
                    {QStringLiteral("How do I configure MeasureCircle's radius and threshold parameters? "
                                    "Use the documentation tools to check before answering.")},
                    [](const QString&, const QStringList& actions) {
                        return actions.contains(QStringLiteral("read_documentation")) ||
                               actions.contains(QStringLiteral("search_tools"));
                    });

        // S5 端到端调参：工程状态断言（独立于 LLM 措辞）
        runScenario(QStringLiteral("tune_flow"),
                    {QStringLiteral("Create a project named live-eval, add a GrabImage module named grab and a "
                                    "MeasureCircle module named measure, then connect grab's image output to "
                                    "measure.")},
                    [](const QString&, const QStringList&) {
                        Project* proj = ProjectManager::instance().currentProject();
                        if (!proj)
                            return false;
                        bool hasGrab = false;
                        bool hasMeasure = false;
                        for (const ModuleInstance& m : proj->modules()) {
                            const QString ident = m.name + QLatin1Char(' ') + m.moduleId;
                            if (ident.contains(QStringLiteral("grab"), Qt::CaseInsensitive))
                                hasGrab = true;
                            if (ident.contains(QStringLiteral("measure"), Qt::CaseInsensitive))
                                hasMeasure = true;
                        }
                        return hasGrab && hasMeasure && !proj->connections().isEmpty();
                    });
        ProjectManager::instance().closeProject(); // S5/S6 隔离

        // S6 多回合上下文连续：记数字 → 后回合回忆（文本断言，非确定 → 计入通过率）
        runScenario(
            QStringLiteral("context_continuity"),
            {QStringLiteral("Remember the number 42. Reply with exactly: ACK"),
             QStringLiteral("What number did I ask you to remember? Reply with the number only.")},
            [](const QString& finalText, const QStringList&) { return finalText.contains(QStringLiteral("42")); });

        int passedCount = 0;
        for (const ScenarioResult& r : results) {
            if (r.passed)
                ++passedCount;
        }
        // 报告不含任何凭证（仅模型名；API Key/endpoint 不落盘）
        const QJsonObject report{{"model", settings.model},
                                 {"passRate", results.isEmpty() ? 0.0 : double(passedCount) / double(results.size())},
                                 {"passed", passedCount},
                                 {"scenarios", results.size()},
                                 {"totalDurationMs", globalTimer.elapsed()},
                                 {"results", reportArray}};
        QString outPath = settings.reportPath;
        if (outPath.isEmpty()) {
            outPath =
                QDir::tempPath() + QStringLiteral("/deeplux_live_eval_%1.json")
                                       .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_hhmmss")));
        }
        QFile outFile(outPath);
        QVERIFY2(outFile.open(QIODevice::WriteOnly | QIODevice::Truncate),
                 qPrintable(QStringLiteral("Cannot write live eval report to %1").arg(outPath)));
        outFile.write(QJsonDocument(report).toJson(QJsonDocument::Indented));
        outFile.close();
        qInfo() << "[LiveEval] pass rate" << passedCount << "/" << results.size() << "report:" << outPath;

        // 基础设施失败（超时/网络/预算）→ 用例失败；行为验证失败已计入报告通过率
        for (const ScenarioResult& r : results) {
            QVERIFY2(!r.infraFailed,
                     qPrintable(QStringLiteral("Live scenario '%1' failed: %2").arg(r.name, r.failureReason)));
        }
    }
};

QTEST_MAIN(TestAgentEval)
#include "test_agenteval.moc"
