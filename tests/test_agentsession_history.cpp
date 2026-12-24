#include "core/agent/AgentController.h"
#include "core/agent/AgentSessionStore.h"
#include "core/agent/ILLMClient.h"
#include "core/agent/ToolSchema.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Project.h"
#include "ui/widgets/AgentChatPanel.h"
#include "ui/widgets/AgentMessageBubble.h"

#include <QDir>
#include <QFile>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QtTest>

using namespace DeepLux;

namespace {

class ScopedAppDataDir {
public:
    ScopedAppDataDir()
        : m_wasSet(qEnvironmentVariableIsSet("DEEPLUX_APP_DATA_DIR")), m_oldValue(qgetenv("DEEPLUX_APP_DATA_DIR")) {
        if (m_dir.isValid())
            qputenv("DEEPLUX_APP_DATA_DIR", m_dir.path().toUtf8());
    }
    ~ScopedAppDataDir() {
        AgentController::instance().clearConversation();
        ProjectManager::instance().closeProject();
        if (m_wasSet)
            qputenv("DEEPLUX_APP_DATA_DIR", m_oldValue);
        else
            qunsetenv("DEEPLUX_APP_DATA_DIR");
    }
    bool isValid() const {
        return m_dir.isValid();
    }

private:
    QTemporaryDir m_dir;
    bool m_wasSet = false;
    QByteArray m_oldValue;
};

class HangingLLMClient final : public ILLMClient {
    Q_OBJECT

public:
    explicit HangingLLMClient(QObject* parent = nullptr) : ILLMClient(parent) {}

    void setApiKey(const QString&) override {}
    void setEndpoint(const QString&) override {}
    void setModel(const QString&) override {}
    void setTemperature(double) override {}
    void setMaxTokens(int) override {}
    void setToolsEnabled(bool) override {}
    void sendRequest(const AgentConversation&, const QList<ToolDefinition>&) override {
        ++sendCount;
    }
    void cancelRequest() override {
        ++cancelCount;
    }

    int sendCount = 0;
    int cancelCount = 0;
};

} // namespace

class TestAgentSessionHistory : public QObject {
    Q_OBJECT

private slots:
    void testMultiSessionArchiveListSwitchDelete() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        QTemporaryDir projDir;
        QVERIFY(projDir.isValid());
        QVERIFY(ProjectManager::instance().newProject());
        Project* proj = ProjectManager::instance().currentProject();
        QVERIFY(proj != nullptr);
        QVERIFY(proj->save(projDir.filePath(QStringLiteral("multi.dproj"))));

        AgentSessionStore::SessionData sessA;
        sessA.sessionId = QStringLiteral("sess-a");
        sessA.promptTokens = 120;
        AgentMessage uA;
        uA.role = QStringLiteral("user");
        uA.content = QStringLiteral("第一条 A 需求\n第二行补充说明");
        AgentMessage aA;
        aA.role = QStringLiteral("assistant");
        aA.content = QStringLiteral("A 回复");
        sessA.messages = {uA, aA};
        QVERIFY(AgentSessionStore::saveSession(proj, sessA));

        QTest::qWait(10);

        AgentSessionStore::SessionData sessB;
        sessB.sessionId = QStringLiteral("sess-b");
        sessB.promptTokens = 250;
        AgentMessage uB;
        uB.role = QStringLiteral("user");
        uB.content = QStringLiteral("第二条 B 需求");
        AgentMessage aB;
        aB.role = QStringLiteral("assistant");
        aB.content = QStringLiteral("B 回复");
        sessB.messages = {uB, aB};
        QVERIFY(AgentSessionStore::saveSession(proj, sessB));

        const QList<AgentSessionStore::SessionSummary> listed = AgentSessionStore::listSessions(proj);
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed.at(0).sessionId, QStringLiteral("sess-b"));
        QCOMPARE(listed.at(0).title, QStringLiteral("第二条 B 需求"));
        QCOMPARE(listed.at(0).messageCount, 2);
        QCOMPARE(listed.at(1).sessionId, QStringLiteral("sess-a"));
        QCOMPARE(listed.at(1).title, QStringLiteral("第一条 A 需求"));
        QCOMPARE(listed.at(1).messageCount, 2);

        // 路径穿越与非法 id 必须被拒
        AgentSessionStore::SessionData dummy;
        for (const QString& badId : {QStringLiteral("../evil"), QStringLiteral("a/b"), QStringLiteral("a\\b"),
                                     QStringLiteral("."), QString()}) {
            QVERIFY(!AgentSessionStore::loadSessionById(proj, badId, &dummy));
            QVERIFY(!AgentSessionStore::deleteSession(proj, badId));
        }

        // 控制器恢复、切换、无效 ID 零副作用、删除
        AgentController& ctrl = AgentController::instance();
        QVERIFY(ctrl.restoreSessionForCurrentProject());
        QCOMPARE(ctrl.currentSessionId(), QStringLiteral("sess-b"));
        QCOMPARE(ctrl.conversationHistorySize(), 2);

        QVERIFY(ctrl.switchToSavedSession(QStringLiteral("sess-a")));
        QCOMPARE(ctrl.currentSessionId(), QStringLiteral("sess-a"));
        QCOMPARE(ctrl.conversationHistorySize(), 2);
        QVERIFY(ctrl.conversationHistory().first().content.contains(QStringLiteral("第一条 A 需求")));

        // 活动 session.json 已切至 sess-a
        AgentSessionStore::SessionData active;
        QVERIFY(AgentSessionStore::loadSession(proj, &active));
        QCOMPARE(active.sessionId, QStringLiteral("sess-a"));

        // 无效 ID 切换返回 false 且不破坏当前会话
        QVERIFY(!ctrl.switchToSavedSession(QStringLiteral("nonexistent-id")));
        QCOMPARE(ctrl.currentSessionId(), QStringLiteral("sess-a"));

        // 删除 sess-b 后仅剩 sess-a
        QVERIFY(ctrl.deleteSavedSession(QStringLiteral("sess-b")));
        const QList<AgentSessionStore::SessionSummary> afterDelete = ctrl.listSavedSessions();
        QCOMPARE(afterDelete.size(), 1);
        QCOMPARE(afterDelete.at(0).sessionId, QStringLiteral("sess-a"));
    }

    void testWorkspaceFallbackWithoutSavedProject() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        ProjectManager::instance().closeProject();
        QVERIFY(AgentSessionStore::scopeKeyFor(nullptr, false).isEmpty());
        QCOMPARE(AgentSessionStore::scopeKeyFor(nullptr, true), QStringLiteral("_workspace"));

        AgentController& ctrl = AgentController::instance();
        QVERIFY(!ctrl.saveSessionForCurrentProject(false));

        AgentSessionStore::SessionData wsData;
        wsData.sessionId = QStringLiteral("ws-1");
        AgentMessage u;
        u.role = QStringLiteral("user");
        u.content = QStringLiteral("工作区测试消息");
        AgentMessage a;
        a.role = QStringLiteral("assistant");
        a.content = QStringLiteral("工作区回复");
        wsData.messages = {u, a};
        QVERIFY(AgentSessionStore::saveSessionForKey(AgentSessionStore::workspaceScopeKey(), wsData));

        QVERIFY(!ctrl.restoreSessionForCurrentProject(false));
        QVERIFY(ctrl.restoreSessionForCurrentProject(true));
        QCOMPARE(ctrl.currentSessionId(), QStringLiteral("ws-1"));
        QCOMPARE(ctrl.conversationHistorySize(), 2);

        const QList<AgentSessionStore::SessionSummary> wsList = ctrl.listSavedSessions(true);
        QCOMPARE(wsList.size(), 1);
        QCOMPARE(wsList.at(0).sessionId, QStringLiteral("ws-1"));
    }

    void testInputHistoryPersistenceRoundTrip() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        QVERIFY(AgentSessionStore::loadInputHistory().isEmpty());
        const QStringList raw{QStringLiteral("  first  "), QString(),
                              QStringLiteral("   "),       QStringLiteral("first"),
                              QStringLiteral("second"),    QStringLiteral("second"),
                              QStringLiteral("third")};
        QVERIFY(AgentSessionStore::saveInputHistory(raw, 2));

        const QStringList expected{QStringLiteral("second"), QStringLiteral("third")};
        QCOMPARE(AgentSessionStore::loadInputHistory(10), expected);

        AgentChatPanel panel;
        QCOMPARE(panel.inputHistory(), expected);
    }

    void testChatPanelUpDownNavigationAndDraftPreservation() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        AgentChatPanel panel;
        panel.show();
        QCoreApplication::processEvents();
        auto* input = panel.findChild<QPlainTextEdit*>(QStringLiteral("AgentMessageInput"));
        QVERIFY(input != nullptr);
        input->setFocus();

        const QStringList sent{QStringLiteral("cmd 1"), QStringLiteral("cmd 2"), QStringLiteral("cmd 3")};
        for (const QString& cmd : sent) {
            input->setPlainText(cmd);
            QTest::keyClick(input, Qt::Key_Return);
        }
        QCOMPARE(panel.inputHistory(), sent);
        QCOMPARE(AgentSessionStore::loadInputHistory(), sent);

        input->setPlainText(QStringLiteral("draft in progress"));
        QTextCursor c = input->textCursor();
        c.movePosition(QTextCursor::End);
        input->setTextCursor(c);

        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 3"));
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 2"));
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 1"));
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 1"));

        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 2"));
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 3"));
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->toPlainText(), QStringLiteral("draft in progress"));

        // 历史态中手动编辑后退出历史态：按 Down 不覆盖用户修改
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 3"));
        QTest::keyClicks(input, QStringLiteral(" edited"));
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 3 edited"));
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->toPlainText(), QStringLiteral("cmd 3 edited"));
    }

    void testChatPanelMultilineCursorBoundary() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        AgentChatPanel panel;
        panel.show();
        QCoreApplication::processEvents();
        panel.setInputHistory({QStringLiteral("hist line1\nhist line2"), QStringLiteral("hist latest")});

        auto* input = panel.findChild<QPlainTextEdit*>(QStringLiteral("AgentMessageInput"));
        QVERIFY(input != nullptr);
        input->setFocus();
        input->setPlainText(QStringLiteral("draft line1\ndraft line2"));
        QTextCursor c = input->textCursor();
        c.movePosition(QTextCursor::End);
        input->setTextCursor(c);
        QCOMPARE(input->textCursor().blockNumber(), 1);

        // 光标在第二行：按 Up 只把光标上移到第一行，不抢占历史回溯
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("draft line1\ndraft line2"));
        QCOMPARE(input->textCursor().blockNumber(), 0);

        // 光标已在首行：按 Up 触发历史回溯
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("hist latest"));
        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(input->toPlainText(), QStringLiteral("hist line1\nhist line2"));

        // 未编辑的多行历史项支持连续 Down 翻页并恢复原多行草稿
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->toPlainText(), QStringLiteral("hist latest"));
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(input->toPlainText(), QStringLiteral("draft line1\ndraft line2"));
    }

    void testChatPanelMentionPopupPriorityOverHistory() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        AgentChatPanel panel;
        panel.show();
        QCoreApplication::processEvents();
        panel.setInputHistory({QStringLiteral("earlier command")});
        panel.setMentionProvider([](QChar trigger) -> QList<AgentChatPanel::MentionEntry> {
            if (trigger == QLatin1Char('@')) {
                return {{QStringLiteral("modA"), QStringLiteral("@modA(id=1)"), QStringLiteral("GrabImage")},
                        {QStringLiteral("modB"), QStringLiteral("@modB(id=2)"), QStringLiteral("CropImage")}};
            }
            return {};
        });

        auto* input = panel.findChild<QPlainTextEdit*>(QStringLiteral("AgentMessageInput"));
        auto* popup = panel.findChild<QListWidget*>(QStringLiteral("AgentMentionPopup"));
        QVERIFY(input != nullptr);
        QVERIFY(popup != nullptr);
        input->setFocus();
        QTest::keyClicks(input, QStringLiteral("@mod"));
        QCoreApplication::processEvents();
        QVERIFY(!popup->isHidden());
        QCOMPARE(popup->count(), 2);
        QCOMPARE(popup->currentRow(), 0);

        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(popup->currentRow(), 1);
        QCOMPARE(input->toPlainText(), QStringLiteral("@mod"));

        QTest::keyClick(input, Qt::Key_Up);
        QCOMPARE(popup->currentRow(), 0);
        QCOMPARE(input->toPlainText(), QStringLiteral("@mod"));
    }

    void testRestoreMessagesRestoresReasoningAndInputHistory() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        AgentChatPanel panel;
        QList<AgentMessage> history;
        AgentMessage u1;
        u1.role = QStringLiteral("user");
        u1.content = QStringLiteral("帮我检查曝光");
        history.append(u1);

        AgentMessage uInternal;
        uInternal.role = QStringLiteral("user");
        uInternal.internalAutoInjected = true;
        uInternal.content = QStringLiteral("内部注入不应该进入输入历史");
        history.append(uInternal);

        AgentMessage a1;
        a1.role = QStringLiteral("assistant");
        a1.content = QStringLiteral("已检查曝光参数");
        a1.reasoningContent = QStringLiteral("先读取相机参数，再比对阈值");
        history.append(a1);

        panel.restoreMessages(history);

        QCOMPARE(panel.inputHistory(), QStringList{QStringLiteral("帮我检查曝光")});
        QVERIFY2(!QFile::exists(AgentSessionStore::inputHistoryFilePath()),
                 "restoreMessages must not perform disk writes for input history");

        bool foundReasoning = false;
        for (AgentMessageBubble* bubble : panel.findChildren<AgentMessageBubble*>()) {
            if (bubble->text().contains(QStringLiteral("已检查曝光参数"))) {
                QCOMPARE(bubble->reasoningText(), QStringLiteral("先读取相机参数，再比对阈值"));
                foundReasoning = true;
            }
        }
        QVERIFY(foundReasoning);
    }

    void testAbortTurnAutoSavesForSavedProject() {
        ScopedAppDataDir appData;
        QVERIFY(appData.isValid());

        AgentController& ctrl = AgentController::instance();
        ctrl.initialize();
        HangingLLMClient fakeClient;
        ctrl.setLLMClient(&fakeClient);

        struct ResetClient {
            AgentController& c;
            ~ResetClient() {
                c.clearConversation();
                c.setLLMClient(nullptr);
            }
        } guard{ctrl};

        // 未保存工程：abortCurrentTurn 不得产生任何会话落盘副作用
        QVERIFY(ProjectManager::instance().newProject());
        Project* unsaved = ProjectManager::instance().currentProject();
        QVERIFY(unsaved != nullptr);
        ctrl.sendUserMessage(QStringLiteral("未保存工程消息"));
        QCOMPARE(ctrl.state(), AgentController::AgentState::Thinking);
        ctrl.abortCurrentTurn();
        QCOMPARE(ctrl.state(), AgentController::AgentState::Idle);
        QVERIFY(!QDir(AgentSessionStore::sessionDirectory()).exists());

        // 已保存工程：abortCurrentTurn 自动落盘当前对话
        QTemporaryDir projDir;
        QVERIFY(projDir.isValid());
        QVERIFY(unsaved->save(projDir.filePath(QStringLiteral("abort_save.dproj"))));
        ctrl.clearConversation();
        ctrl.sendUserMessage(QStringLiteral("已保存工程被中止的消息"));
        QCOMPARE(ctrl.state(), AgentController::AgentState::Thinking);
        ctrl.abortCurrentTurn();
        QCOMPARE(ctrl.state(), AgentController::AgentState::Idle);

        AgentSessionStore::SessionData loaded;
        QVERIFY(AgentSessionStore::loadSession(unsaved, &loaded));
        bool found = false;
        for (const AgentMessage& msg : loaded.messages) {
            if (msg.content == QStringLiteral("已保存工程被中止的消息"))
                found = true;
        }
        QVERIFY(found);
    }
};

QTEST_MAIN(TestAgentSessionHistory)
#include "test_agentsession_history.moc"
