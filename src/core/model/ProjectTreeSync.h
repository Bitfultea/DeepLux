#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

namespace DeepLux {

class Project;

struct ProjectTreeModuleRecord {
    QString id;
    QString moduleId;
    QString name;
    int posX = 0;
    int posY = 0;
    QJsonObject params;
};

/**
 * @brief Repair modules that exist in the process tree but are missing from Project::modules().
 *
 * Returns the number of modules appended to the project. The function is idempotent and
 * never overwrites an existing ModuleInstance.
 */
int reconcileProjectModulesFromTree(Project* project, const QList<ProjectTreeModuleRecord>& treeModules);

} // namespace DeepLux
