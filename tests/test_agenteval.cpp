#include "core/agent/AgentActor.h"
#include "core/agent/AgentController.h"
#include "core/agent/AgentSessionStore.h"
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
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QToolButton>
#include <QtTest/QtTest>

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
};

QTEST_MAIN(TestAgentEval)
#include "test_agenteval.moc"
