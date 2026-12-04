#include "ProjectTreeSync.h"

#include "Project.h"

#include <QSet>

namespace DeepLux {

int reconcileProjectModulesFromTree(Project* project, const QList<ProjectTreeModuleRecord>& treeModules) {
    if (!project) {
        return 0;
    }

    QSet<QString> existingIds;
    const QList<ModuleInstance> modules = project->modules();
    for (const ModuleInstance& module : modules) {
        existingIds.insert(module.id);
    }

    int added = 0;
    for (const ProjectTreeModuleRecord& record : treeModules) {
        if (record.id.isEmpty() || record.moduleId.isEmpty() || existingIds.contains(record.id)) {
            continue;
        }

        ModuleInstance instance;
        instance.id = record.id;
        instance.moduleId = record.moduleId;
        instance.name = record.name;
        instance.posX = record.posX;
        instance.posY = record.posY;
        instance.params = record.params;
        project->addModule(instance);
        existingIds.insert(record.id);
        ++added;
    }
    return added;
}

} // namespace DeepLux
