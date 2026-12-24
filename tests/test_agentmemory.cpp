#include "core/agent/AgentActor.h"
#include "core/agent/AgentController.h"
#include "core/agent/AgentMemoryStore.h"
#include "core/agent/ToolSchema.h"
#include "core/common/UserManager.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Project.h"
#include "ui/widgets/AgentMemoryDialog.h"

#include <QCheckBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <memory>

using namespace DeepLux;

class TestAgentMemory : public QObject {
    Q_OBJECT

private:
    std::unique_ptr<QTemporaryDir> m_appDataDir;
    bool m_hadAppData = false;
    QByteArray m_prevAppData;

private slots:
    void initTestCase() {
        ToolSchema::instance().registerDefaultTools();
        AgentController::instance().initialize();
        QVERIFY(UserManager::instance().login(QStringLiteral("developer"), QString()));
    }

    void init() {
        m_hadAppData = qEnvironmentVariableIsSet("DEEPLUX_APP_DATA_DIR");
        m_prevAppData = qgetenv("DEEPLUX_APP_DATA_DIR");
        m_appDataDir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_appDataDir->isValid());
        qputenv("DEEPLUX_APP_DATA_DIR", m_appDataDir->path().toUtf8());
        AgentMemoryStore::clearPendingObservations();
        AgentController::instance().clearConversation();
        AgentController::instance().setPermissionLevel(AgentController::PermissionLevel::Autopilot);
        ProjectManager::instance().closeProject();
    }

    void cleanup() {
        AgentMemoryStore::clearPendingObservations();
        AgentController::instance().clearConversation();
        AgentController::instance().setPermissionLevel(AgentController::PermissionLevel::Autopilot);
        ProjectManager::instance().closeProject();
        if (m_hadAppData)
            qputenv("DEEPLUX_APP_DATA_DIR", m_prevAppData);
        else
            qunsetenv("DEEPLUX_APP_DATA_DIR");
        m_appDataDir.reset();
    }

    void testScopedPersistenceAndProjectIsolation() {
        QTemporaryDir projDir;
        QVERIFY(projDir.isValid());

        Project projA;
        projA.setName(QStringLiteral("StationA"));
        QVERIFY(projA.save(projDir.filePath(QStringLiteral("station_a.dproj"))));

        Project projB;
        projB.setName(QStringLiteral("StationB"));
        QVERIFY(projB.save(projDir.filePath(QStringLiteral("station_b.dproj"))));

        AgentMemoryEntry pRule;
        pRule.scope = MemoryScope::Project;
        pRule.kind = MemoryKind::Preference;
        pRule.rule = QStringLiteral("StationA threshold stays 85");
        pRule.source = QStringLiteral("explicit");
        QString pId;
        QVERIFY(AgentMemoryStore::upsertEntry(&projA, pRule, &pId));
        QVERIFY(pId.startsWith(QStringLiteral("mem_")));

        AgentMemoryEntry dRule;
        dRule.scope = MemoryScope::Domain;
        dRule.kind = MemoryKind::WorkflowRecipe;
        dRule.rule = QStringLiteral("3D flatness uses HymsonPlanarDegree after CropImage");
        dRule.source = QStringLiteral("explicit");
        QVERIFY(AgentMemoryStore::upsertEntry(&projA, dRule));

        AgentMemoryEntry uRule;
        uRule.scope = MemoryScope::User;
        uRule.kind = MemoryKind::Preference;
        uRule.rule = QStringLiteral("Keep responses concise in Chinese");
        uRule.source = QStringLiteral("explicit");
        QVERIFY(AgentMemoryStore::upsertEntry(&projA, uRule));

        // Project B must NEVER see Project A's project-scoped rule.
        QCOMPARE(AgentMemoryStore::listEntries(&projB, MemoryScope::Project).size(), 0);
        // Domain and User rules are shared across projects.
        QCOMPARE(AgentMemoryStore::listEntries(&projB, MemoryScope::Domain).size(), 1);
        QCOMPARE(AgentMemoryStore::listEntries(&projB, MemoryScope::User).size(), 1);

        // Project A persists cleanly on disk.
        const QList<AgentMemoryEntry> aEntries = AgentMemoryStore::listEntries(&projA, MemoryScope::Project);
        QCOMPARE(aEntries.size(), 1);
        QCOMPARE(aEntries.first().id, pId);
        QCOMPARE(aEntries.first().rule, QStringLiteral("StationA threshold stays 85"));
    }

    void testEvidencePromotionAndConflictSupersede() {
        Project proj;
        proj.setName(QStringLiteral("PromoteTest"));

        AgentMemoryEntry cand;
        cand.scope = MemoryScope::Project;
        cand.kind = MemoryKind::Correction;
        cand.status = MemoryStatus::Candidate;
        cand.conflictKey = QStringLiteral("CropImage:Mode");
        cand.rule = QStringLiteral("Use 3d mode for point clouds");
        cand.source = QStringLiteral("post_edit_override");

        QString firstId;
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, cand, &firstId));
        auto list = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().status, MemoryStatus::Candidate);
        QCOMPARE(list.first().evidenceCount, 1);

        // Second identical observation promotes Candidate -> Active automatically.
        QString secondId;
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, cand, &secondId));
        QCOMPARE(secondId, firstId);
        list = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().status, MemoryStatus::Active);
        QCOMPARE(list.first().evidenceCount, 2);

        // Conflicting rule with explicit source supersedes prior Active rule.
        AgentMemoryEntry newer;
        newer.scope = MemoryScope::Project;
        newer.kind = MemoryKind::Correction;
        newer.status = MemoryStatus::Active;
        newer.conflictKey = QStringLiteral("cropimage:mode");
        newer.rule = QStringLiteral("Use 2d mode for grayscale camera");
        newer.source = QStringLiteral("explicit");
        QString newerId;
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, newer, &newerId));
        QVERIFY(newerId != firstId);

        const QList<AgentMemoryEntry> activeOnly = AgentMemoryStore::listEntries(&proj, MemoryScope::Project, false);
        QCOMPARE(activeOnly.size(), 1);
        QCOMPARE(activeOnly.first().id, newerId);

        const QList<AgentMemoryEntry> allEntries = AgentMemoryStore::listEntries(&proj, MemoryScope::Project, true);
        QCOMPARE(allEntries.size(), 2);
        bool sawSuperseded = false;
        for (const AgentMemoryEntry& e : allEntries) {
            if (e.id == firstId) {
                QCOMPARE(e.status, MemoryStatus::Superseded);
                QCOMPARE(e.supersededBy, newerId);
                sawSuperseded = true;
            }
        }
        QVERIFY(sawSuperseded);

        // Pin newer rule; non-explicit conflicting entry must NOT supersede Pinned rule.
        QVERIFY(AgentMemoryStore::setEntryStatus(&proj, newerId, MemoryStatus::Pinned, MemoryScope::Project));
        AgentMemoryEntry implicitConflict;
        implicitConflict.scope = MemoryScope::Project;
        implicitConflict.kind = MemoryKind::Correction;
        implicitConflict.status = MemoryStatus::Active;
        implicitConflict.conflictKey = QStringLiteral("cropimage:mode");
        implicitConflict.rule = QStringLiteral("Use auto mode");
        implicitConflict.source = QStringLiteral("post_edit_override");
        QString conflictId;
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, implicitConflict, &conflictId));

        const QList<AgentMemoryEntry> afterPin = AgentMemoryStore::listEntries(&proj, MemoryScope::Project, true);
        bool pinnedIntact = false;
        bool conflictDemoted = false;
        for (const AgentMemoryEntry& e : afterPin) {
            if (e.id == newerId && e.status == MemoryStatus::Pinned)
                pinnedIntact = true;
            if (e.id == conflictId && e.status == MemoryStatus::Candidate)
                conflictDemoted = true;
        }
        QVERIFY2(pinnedIntact, "Non-explicit conflict must never supersede a Pinned rule");
        QVERIFY2(conflictDemoted, "Conflicting non-explicit entry against Pinned rule must be demoted to Candidate");
    }

    void testBilingualSearchRecallBudgetAndPrune() {
        Project proj;
        proj.setName(QStringLiteral("SearchTest"));

        AgentMemoryEntry cn;
        cn.scope = MemoryScope::Project;
        cn.kind = MemoryKind::Preference;
        cn.status = MemoryStatus::Pinned;
        cn.rule = QStringLiteral("平面度检测保持 3D 点云裁剪区域半长不超过 150");
        cn.plugins = QStringList{QStringLiteral("HymsonPlanarDegree"), QStringLiteral("CropImage")};
        cn.source = QStringLiteral("explicit");
        QString cnId;
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, cn, &cnId));

        AgentMemoryEntry disabled;
        disabled.scope = MemoryScope::Project;
        disabled.kind = MemoryKind::Preference;
        disabled.status = MemoryStatus::Disabled;
        disabled.rule = QStringLiteral("点云裁剪已禁用旧规则");
        disabled.source = QStringLiteral("explicit");
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, disabled));

        const QList<AgentMemoryEntry> hits =
            AgentMemoryStore::searchEntries(&proj, QStringLiteral("点云裁剪"), {QStringLiteral("CropImage")}, 5);
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.first().id, cnId);

        const QString recalled = AgentMemoryStore::recallForContext(&proj, QStringLiteral("点云裁剪"),
                                                                    {QStringLiteral("CropImage")}, 5, 100);
        QVERIFY(!recalled.isEmpty());
        QVERIFY(recalled.size() <= 100);
        QVERIFY(recalled.contains(cnId));

        // recallForContext must persist hitCount and lastHitAt.
        const QList<AgentMemoryEntry> reloaded = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(reloaded.size(), 1);
        QCOMPARE(reloaded.first().hitCount, 1);
        QVERIFY(!reloaded.first().lastHitAt.isEmpty());

        // Stale candidate pruning preserves Active/Pinned entries.
        AgentMemoryEntry staleCand;
        staleCand.scope = MemoryScope::Project;
        staleCand.kind = MemoryKind::Correction;
        staleCand.status = MemoryStatus::Candidate;
        staleCand.rule = QStringLiteral("Old unconfirmed candidate");
        staleCand.source = QStringLiteral("undo");
        staleCand.createdAt = QDateTime::currentDateTimeUtc().addDays(-45).toString(Qt::ISODate);
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, staleCand));
        QCOMPARE(AgentMemoryStore::listEntries(&proj, MemoryScope::Project).size(), 2);

        const int pruned = AgentMemoryStore::pruneStaleCandidates(&proj, 30);
        QCOMPARE(pruned, 1);
        const QList<AgentMemoryEntry> afterPrune = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(afterPrune.size(), 1);
        QCOMPARE(afterPrune.first().id, cnId);
    }

    void testMemoryToolsAndStaticPromptCacheInvariant() {
        AgentController& ctrl = AgentController::instance();
        QCOMPARE(ctrl.handleToolCall(QStringLiteral("create_project"), QJsonObject{{"name", "MemToolProj"}})
                     .value(QStringLiteral("status"))
                     .toString(),
                 QStringLiteral("created"));

        const QString staticBefore = ctrl.staticSystemPrompt();

        // Reject empty rule.
        const QJsonObject bad = ctrl.handleToolCall(QStringLiteral("remember_rule"), QJsonObject{{"rule", "   "}});
        QVERIFY(bad.contains(QStringLiteral("error")));

        const QJsonObject rem =
            ctrl.handleToolCall(QStringLiteral("remember_rule"), QJsonObject{{"rule", "本产线圆形测量阈值固定为 88"},
                                                                             {"scope", "project"},
                                                                             {"kind", "correction"},
                                                                             {"conflictKey", "MeasureCircle:threshold"},
                                                                             {"plugins", QJsonArray{"MeasureCircle"}},
                                                                             {"pinned", true}});
        QCOMPARE(rem.value(QStringLiteral("status")).toString(), QStringLiteral("remembered"));
        const QString memId = rem.value(QStringLiteral("id")).toString();
        QVERIFY(!memId.isEmpty());

        const QJsonObject found =
            ctrl.handleToolCall(QStringLiteral("search_memory"), QJsonObject{{"query", "圆形测量"}, {"scope", "all"}});
        QCOMPARE(found.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QVERIFY(found.value(QStringLiteral("total")).toInt() >= 1);

        // Prompt Cache invariant: staticSystemPrompt MUST stay byte-identical; dynamicStateContext carries memory!
        QCOMPARE(ctrl.staticSystemPrompt(), staticBefore);
        const QString dynamicCtx = ctrl.dynamicStateContext(-1);
        QVERIFY(dynamicCtx.contains(QStringLiteral("## Relevant Learned Memory")));
        QVERIFY(dynamicCtx.contains(QStringLiteral("本产线圆形测量阈值固定为 88")));

        // promote_memory -> disabled hides from search; forget_memory deletes.
        const QJsonObject dis =
            ctrl.handleToolCall(QStringLiteral("promote_memory"), QJsonObject{{"id", memId}, {"status", "disabled"}});
        QCOMPARE(dis.value(QStringLiteral("status")).toString(), QStringLiteral("updated"));
        const QJsonObject afterDis = ctrl.handleToolCall(QStringLiteral("search_memory"),
                                                         QJsonObject{{"query", "圆形测量"}, {"scope", "project"}});
        QCOMPARE(afterDis.value(QStringLiteral("total")).toInt(), 0);

        const QJsonObject forgot = ctrl.handleToolCall(QStringLiteral("forget_memory"), QJsonObject{{"id", memId}});
        QCOMPARE(forgot.value(QStringLiteral("status")).toString(), QStringLiteral("forgotten"));

        // Verify strictToolSchema validity for all 4 new memory tools.
        for (const QString& toolName : {QStringLiteral("search_memory"), QStringLiteral("remember_rule"),
                                        QStringLiteral("forget_memory"), QStringLiteral("promote_memory")}) {
            const ToolDefinition def = ToolSchema::instance().findTool(toolName);
            QVERIFY2(!def.name.isEmpty(), qPrintable(toolName));
            const QJsonObject fn = def.toOpenAIFunction(true).value(QStringLiteral("function")).toObject();
            QCOMPARE(fn.value(QStringLiteral("strict")).toBool(), true);
            QCOMPARE(fn.value(QStringLiteral("parameters"))
                         .toObject()
                         .value(QStringLiteral("additionalProperties"))
                         .toBool(),
                     false);
        }
    }

    void testImplicitRejectAndUndoCapture() {
        AgentController& ctrl = AgentController::instance();
        QCOMPARE(ctrl.handleToolCall(QStringLiteral("create_project"), QJsonObject{{"name", "ImplicitProj"}})
                     .value(QStringLiteral("status"))
                     .toString(),
                 QStringLiteral("created"));
        Project* proj = ProjectManager::instance().currentProject();
        QVERIFY(proj != nullptr);

        // 1) Confirmation rejection -> confirm_reject candidate memory.
        ctrl.setPermissionLevel(AgentController::PermissionLevel::Advisor);
        const QJsonObject pending = ctrl.handleToolCall(QStringLiteral("save_project"), QJsonObject{});
        QCOMPARE(pending.value(QStringLiteral("status")).toString(), QStringLiteral("pending_confirmation"));
        const QString confirmId =
            pending.value(QStringLiteral("confirmation")).toObject().value(QStringLiteral("confirmationId")).toString();
        QVERIFY(!confirmId.isEmpty());
        QVERIFY(ctrl.rejectPendingTools(confirmId));

        bool foundRejectMemory = false;
        for (const AgentMemoryEntry& e : AgentMemoryStore::listEntries(proj, MemoryScope::Project)) {
            if (e.source == QLatin1String("confirm_reject") && e.tools.contains(QStringLiteral("save_project"))) {
                QCOMPARE(e.status, MemoryStatus::Candidate);
                foundRejectMemory = true;
            }
        }
        QVERIFY2(foundRejectMemory, "rejectPendingTools must record a confirm_reject candidate memory");

        // 2) Undo capture -> undo candidate memory (unconditional: plugin-independent rename_module).
        ctrl.setPermissionLevel(AgentController::PermissionLevel::Autopilot);
        ModuleInstance node;
        node.id = QStringLiteral("mod_undo_1");
        node.moduleId = QStringLiteral("StubPlugin");
        node.name = QStringLiteral("orig_name");
        proj->addModule(node);
        const QJsonObject renamed = ctrl.handleToolCall(
            QStringLiteral("rename_module"), QJsonObject{{"instanceId", "mod_undo_1"}, {"name", "renamed_node"}});
        QVERIFY2(!renamed.contains(QStringLiteral("error")),
                 qPrintable(renamed.value(QStringLiteral("error")).toString()));
        QVERIFY2(ctrl.undoLastAgentAction(), "undoLastAgentAction must succeed after rename_module");
        bool foundUndoMemory = false;
        for (const AgentMemoryEntry& e : AgentMemoryStore::listEntries(proj, MemoryScope::Project)) {
            if (e.source == QLatin1String("undo")) {
                QCOMPARE(e.status, MemoryStatus::Candidate);
                foundUndoMemory = true;
            }
        }
        QVERIFY2(foundUndoMemory, "undoLastAgentAction must record an undo candidate memory");
    }

    void testPostEditOverrideNoiseFilterAndPromotion() {
        Project proj;
        proj.setName(QStringLiteral("OverrideProj"));
        ModuleInstance mod;
        mod.id = QStringLiteral("crop_1");
        mod.moduleId = QStringLiteral("CropImage");
        mod.name = QStringLiteral("crop_1");
        proj.addModule(mod);

        AgentMemoryStore::recordAgentParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"mode", "2d"}}, 10000);

        // Unverified noisy drags must NOT write any memory yet.
        AgentMemoryStore::observeUserParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"mode", "2d"}}, QJsonObject{{"mode", "auto"}}, 12000);
        AgentMemoryStore::observeUserParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"mode", "auto"}}, QJsonObject{{"mode", "3d"}}, 15000);
        QCOMPARE(AgentMemoryStore::listEntries(&proj, MemoryScope::Project).size(), 0);

        // Verification commits only the converged final value ("3d") as Candidate.
        QCOMPARE(AgentMemoryStore::onFlowVerified(&proj, 20000, 300000), 1);
        auto list = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().source, QStringLiteral("post_edit_override"));
        QCOMPARE(list.first().status, MemoryStatus::Candidate);
        QCOMPARE(list.first().conflictKey, QStringLiteral("cropimage:mode"));
        QVERIFY(list.first().rule.contains(QStringLiteral("3d")));
        QVERIFY(list.first().rationale.contains(QStringLiteral("2d")));

        // Repeat override promotes Candidate -> Active.
        AgentMemoryStore::recordAgentParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"mode", "2d"}}, 25000);
        AgentMemoryStore::observeUserParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"mode", "2d"}}, QJsonObject{{"mode", "3d"}}, 26000);
        QCOMPARE(AgentMemoryStore::onFlowVerified(&proj, 30000, 300000), 1);
        list = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().status, MemoryStatus::Active);
        QCOMPARE(list.first().evidenceCount, 2);

        // Expired override window creates NO new memory.
        AgentMemoryStore::recordAgentParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"padding", 5}}, 10000);
        AgentMemoryStore::observeUserParamEdit(&proj, QStringLiteral("crop_1"), QStringLiteral("CropImage"),
                                               QJsonObject{{"padding", 5}}, QJsonObject{{"padding", 20}}, 500000);
        QCOMPARE(AgentMemoryStore::onFlowVerified(&proj, 500000, 300000), 0);
    }

    void testDistillWorkflowRecipeAndPlaybookExport() {
        Project proj;
        proj.setName(QStringLiteral("DualRegionStation"));
        proj.setViewportLayout(ViewportLayoutPreset::Split2);

        ModuleInstance grab;
        grab.id = QStringLiteral("grab");
        grab.moduleId = QStringLiteral("GrabImage");
        ModuleInstance crop;
        crop.id = QStringLiteral("crop");
        crop.moduleId = QStringLiteral("CropImage");
        ModuleInstance circle;
        circle.id = QStringLiteral("circle");
        circle.moduleId = QStringLiteral("MeasureCircle");
        proj.addModule(grab);
        proj.addModule(crop);
        proj.addModule(circle);

        ModuleConnection c1;
        c1.fromModuleId = QStringLiteral("grab");
        c1.fromPort = QStringLiteral("image");
        c1.toModuleId = QStringLiteral("crop");
        c1.toPort = QStringLiteral("image");
        ModuleConnection c2;
        c2.fromModuleId = QStringLiteral("crop");
        c2.fromPort = QStringLiteral("region:rect_0");
        c2.toModuleId = QStringLiteral("circle");
        c2.toPort = QStringLiteral("image");
        proj.addConnection(c1);
        proj.addConnection(c2);

        const QString recipeId =
            AgentMemoryStore::distillWorkflowRecipe(&proj, QStringLiteral("双区域圆测量"), MemoryScope::Project);
        QVERIFY(!recipeId.isEmpty());
        const QList<AgentMemoryEntry> list = AgentMemoryStore::listEntries(&proj, MemoryScope::Project);
        QCOMPARE(list.size(), 1);
        QCOMPARE(list.first().kind, MemoryKind::WorkflowRecipe);
        QVERIFY(list.first().rule.contains(QStringLiteral("region:rect_0")));
        QVERIFY(list.first().rule.contains(QStringLiteral("Split2")));
        QVERIFY(list.first().plugins.contains(QStringLiteral("CropImage")));

        // Export to userKnowledgeDir and confirm read_documentation retrieves it via BM25/CJK.
        QString err;
        const QString mdPath =
            AgentMemoryStore::exportPlaybookToUserKnowledge(&proj, recipeId, AgentActor::userKnowledgeDir(), &err);
        QVERIFY2(!mdPath.isEmpty(), qPrintable(err));
        QVERIFY(QFileInfo::exists(mdPath));
        QVERIFY(QFileInfo(mdPath).canonicalFilePath().startsWith(
            QFileInfo(AgentActor::userKnowledgeDir()).canonicalFilePath()));

        AgentActor actor;
        const QJsonObject doc =
            actor.executeTool(QStringLiteral("read_documentation"), QJsonObject{{"topic", "双区域圆测量"}});
        QVERIFY2(!doc.contains(QStringLiteral("error")), qPrintable(doc.value(QStringLiteral("error")).toString()));
        QVERIFY(doc.value(QStringLiteral("content")).toString().contains(QStringLiteral("region:rect_0")));
    }

    void testAdaptiveToolUsageRanking() {
        Project proj;
        proj.setName(QStringLiteral("UsageRankProj"));

        for (int i = 0; i < 4; ++i)
            AgentMemoryStore::recordToolUsage(&proj, QStringLiteral("set_viewport_binding"),
                                              QStringLiteral("viewport"));
        AgentMemoryStore::recordToolUsage(&proj, QStringLiteral("read_documentation"), QStringLiteral("core"));

        const QHash<QString, int> counts = AgentMemoryStore::toolUsageCounts(&proj);
        QCOMPARE(counts.value(QStringLiteral("set_viewport_binding")), 4);

        const QStringList topCats = AgentMemoryStore::topToolCategories(&proj, 2);
        QVERIFY(topCats.contains(QStringLiteral("viewport")));
        QVERIFY(!topCats.contains(QStringLiteral("core")));

        const QList<ToolDefinition> boosted =
            ToolSchema::instance().searchTools(QStringLiteral("viewport"), QString(), 10, counts);
        QVERIFY(!boosted.isEmpty());
        QCOMPARE(boosted.first().name, QStringLiteral("set_viewport_binding"));
    }

    void testAgentMemoryDialogCrud() {
        Project proj;
        proj.setName(QStringLiteral("DialogProj"));
        ModuleInstance mod;
        mod.id = QStringLiteral("m1");
        mod.moduleId = QStringLiteral("CropImage");
        proj.addModule(mod);

        AgentMemoryEntry e1;
        e1.scope = MemoryScope::Project;
        e1.kind = MemoryKind::Preference;
        e1.rule = QStringLiteral("Project rule one");
        e1.source = QStringLiteral("explicit");
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, e1));

        AgentMemoryEntry e2;
        e2.scope = MemoryScope::User;
        e2.kind = MemoryKind::Preference;
        e2.rule = QStringLiteral("Global user rule");
        e2.source = QStringLiteral("explicit");
        QVERIFY(AgentMemoryStore::upsertEntry(&proj, e2));

        AgentMemoryDialog dlg(&proj);
        QCOMPARE(dlg.displayedEntryCount(), 2);

        auto* table = dlg.findChild<QTableWidget*>(QStringLiteral("MemoryTable"));
        QVERIFY(table != nullptr);
        table->selectRow(0);
        const QString selectedId = dlg.selectedEntryId();
        QVERIFY(!selectedId.isEmpty());

        QVERIFY(dlg.pinSelectedEntry());
        table->selectRow(0);
        QVERIFY(dlg.toggleEnableSelectedEntry());
        // Disabled entry disappears when ShowInactiveCheck is unchecked.
        QCOMPARE(dlg.displayedEntryCount(), 1);

        auto* showInactive = dlg.findChild<QCheckBox*>(QStringLiteral("ShowInactiveCheck"));
        QVERIFY(showInactive != nullptr);
        showInactive->setChecked(true);
        QCOMPARE(dlg.displayedEntryCount(), 2);

        const QString distilledId = dlg.distillCurrentWorkflow(QStringLiteral("UI测试配方"));
        QVERIFY(!distilledId.isEmpty());
        QCOMPARE(dlg.displayedEntryCount(), 3);

        table->selectRow(0);
        QVERIFY(dlg.deleteSelectedEntry());
        QCOMPARE(dlg.displayedEntryCount(), 2);
    }
};

QTEST_MAIN(TestAgentMemory)
#include "test_agentmemory.moc"
