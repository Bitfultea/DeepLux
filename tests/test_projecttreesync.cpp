#include <QtTest/QtTest>
#include <core/model/Project.h>
#include <core/model/ProjectTreeSync.h>

using namespace DeepLux;

namespace {

ModuleInstance makeInstance(const QString& id, const QString& moduleId) {
    ModuleInstance instance;
    instance.id = id;
    instance.moduleId = moduleId;
    instance.name = id;
    return instance;
}

const ModuleInstance* findModule(const Project& project, const QString& id) {
    const QList<ModuleInstance> modules = project.modules();
    for (const ModuleInstance& module : modules) {
        if (module.id == id) {
            return &module;
        }
    }
    return nullptr;
}

} // namespace

class TestProjectTreeSync : public QObject {
    Q_OBJECT

private slots:
    void testRepairsMissingTreeModule();
    void testDoesNotOverwriteExistingModule();
    void testIsIdempotentAndSkipsInvalidRecords();
};

void TestProjectTreeSync::testRepairsMissingTreeModule() {
    Project project;
    project.addModule(makeInstance(QStringLiteral("GrabImage"), QStringLiteral("GrabImage")));
    project.addModule(makeInstance(QStringLiteral("FitPlane"), QStringLiteral("FitPlane")));
    project.addModule(makeInstance(QStringLiteral("ShowImage"), QStringLiteral("ShowImage")));

    ProjectTreeModuleRecord record;
    record.id = QStringLiteral("3DPreProcessing");
    record.moduleId = QStringLiteral("3DPreProcessing");
    record.name = QStringLiteral("3D预处理");
    record.posX = 42;
    record.posY = 24;
    record.params.insert(QStringLiteral("source"), QStringLiteral("depth"));

    const int added = reconcileProjectModulesFromTree(&project, QList<ProjectTreeModuleRecord>{record});
    QCOMPARE(added, 1);
    QCOMPARE(project.modules().size(), 4);

    const ModuleInstance* repaired = findModule(project, record.id);
    QVERIFY(repaired != nullptr);
    QCOMPARE(repaired->moduleId, record.moduleId);
    QCOMPARE(repaired->name, record.name);
    QCOMPARE(repaired->posX, record.posX);
    QCOMPARE(repaired->posY, record.posY);
    QCOMPARE(repaired->params, record.params);
}

void TestProjectTreeSync::testDoesNotOverwriteExistingModule() {
    Project project;
    project.addModule(makeInstance(QStringLiteral("FitPlane"), QStringLiteral("FitPlane2")));

    ProjectTreeModuleRecord record;
    record.id = QStringLiteral("FitPlane");
    record.moduleId = QStringLiteral("FitPlane");
    record.name = QStringLiteral("should not overwrite");

    QCOMPARE(reconcileProjectModulesFromTree(&project, QList<ProjectTreeModuleRecord>{record}), 0);
    QCOMPARE(project.modules().size(), 1);
    QCOMPARE(findModule(project, QStringLiteral("FitPlane"))->moduleId, QStringLiteral("FitPlane2"));
}

void TestProjectTreeSync::testIsIdempotentAndSkipsInvalidRecords() {
    Project project;

    ProjectTreeModuleRecord valid;
    valid.id = QStringLiteral("3DPreProcessing");
    valid.moduleId = QStringLiteral("3DPreProcessing");
    valid.name = QStringLiteral("3D预处理");

    ProjectTreeModuleRecord missingModuleId;
    missingModuleId.id = QStringLiteral("broken");
    missingModuleId.moduleId.clear();

    ProjectTreeModuleRecord pending;
    pending.id.clear();
    pending.moduleId = QStringLiteral("3DPreProcessing");

    const QList<ProjectTreeModuleRecord> records{valid, missingModuleId, pending};
    QCOMPARE(reconcileProjectModulesFromTree(&project, records), 1);
    QCOMPARE(reconcileProjectModulesFromTree(&project, records), 0);
    QCOMPARE(project.modules().size(), 1);
}

QTEST_MAIN(TestProjectTreeSync)
#include "test_projecttreesync.moc"
