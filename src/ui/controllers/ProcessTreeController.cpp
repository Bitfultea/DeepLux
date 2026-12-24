#include "ProcessTreeController.h"

#include "../widgets/AppIconProvider.h"
#include "core/base/ModuleBase.h"
#include "core/common/Logger.h"
#include "core/engine/RunEngine.h"
#include "core/interface/IModule.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/model/Project.h"
#include "ui/ThemeManager.h"

#include <QAction>
#include <QHash>
#include <QLabel>
#include <QMenu>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace DeepLux {

ProcessTreeController::ProcessTreeController(QTreeWidget* tree, QObject* parent) : QObject(parent), m_tree(tree) {
    if (m_tree) {
        connect(m_tree, &QTreeWidget::customContextMenuRequested, this, &ProcessTreeController::onContextMenu);
    }
}

ProcessTreeController::~ProcessTreeController() {
    if (m_hintLabel) {
        m_hintLabel->deleteLater();
        m_hintLabel = nullptr;
    }
}

void ProcessTreeController::setFlowModules(QMap<QString, IModule*>* modules) {
    m_flowModules = modules;
}

void ProcessTreeController::setModulesNeedSyncFlag(bool* flag) {
    m_modulesNeedSync = flag;
}

void ProcessTreeController::setMeasurementPickMaps(QMap<QString, int>* cursor, QMap<QString, int>* count) {
    m_measurementPickCursor = cursor;
    m_measurementPickCount = count;
}

void ProcessTreeController::setToolDisplayNameCallback(
    std::function<QString(const QString&, const QString&)> callback) {
    m_toolDisplayNameCallback = std::move(callback);
}

void ProcessTreeController::setClearMeasurementOverlaysCallback(std::function<void()> callback) {
    m_clearMeasurementOverlaysCallback = std::move(callback);
}

// ========== 主要操作 ==========

void ProcessTreeController::addModule(const ModuleInstance& inst) {
    if (m_instanceItemMap.contains(inst.id))
        return; // 已存在，防止重复

    hideHintLabel();

    QString displayName = inst.name;
    if (displayName.trimmed().isEmpty() && m_toolDisplayNameCallback)
        displayName = m_toolDisplayNameCallback(inst.moduleId, inst.name);

    QTreeWidgetItem* newItem = new QTreeWidgetItem();
    newItem->setFlags((newItem->flags() | Qt::ItemIsDragEnabled) & ~Qt::ItemIsDropEnabled);
    newItem->setText(0, displayName);
    m_tree->addTopLevelItem(newItem);

    m_usedNames.insert(inst.id);

    if (m_flowModules) {
        PluginManager& pm = PluginManager::instance();
        IModule* module = pm.createModule(inst.moduleId);
        if (module) {
            newItem->setIcon(0, module->icon());
            if (!inst.params.isEmpty()) {
                module->setParams(inst.params);
            }
            if (module->initialize()) {
                m_flowModules->insert(inst.id, module);
                if (!module->icon().isNull()) {
                    newItem->setIcon(0, module->icon());
                }
            } else {
                if (!pm.destroyModule(module))
                    delete module;
                module = nullptr;
                Logger::instance().warning(QObject::tr("模块初始化失败：%1").arg(inst.moduleId), "Flow");
            }
        } else {
            Logger::instance().warning(QObject::tr("模块不支持克隆，无法创建运行时实例：%1").arg(inst.moduleId),
                                       "Flow");
        }
    }

    newItem->setData(0, Qt::UserRole, "flow_item");
    newItem->setData(0, Qt::UserRole + 1, inst.id);
    newItem->setData(0, Qt::UserRole + 2, inst.moduleId);

    m_instanceItemMap.insert(inst.id, newItem);
    markModulesNeedSync();
}

void ProcessTreeController::applyExecutionOrder(const QStringList& displayOrder) {
    if (!m_tree) {
        return;
    }

    // 重排期间屏蔽树信号：避免 takeTopLevelItem/insertTopLevelItem 产生
    // currentItemChanged(nullptr) 之类的瞬态通知干扰检查器与运行结果显示。
    const QSignalBlocker blocker(m_tree);

    QTreeWidgetItem* savedCurrent = m_tree->currentItem();
    const QList<QTreeWidgetItem*> savedSelection = m_tree->selectedItems();
    const int savedScroll = m_tree->verticalScrollBar() ? m_tree->verticalScrollBar()->value() : 0;
    QHash<QTreeWidgetItem*, bool> savedExpanded;
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_tree->topLevelItem(i);
        savedExpanded.insert(item, item->isExpanded());
    }

    // 先取出全部顶层项，避免插入时索引漂移；指针在整个过程中保持有效。
    QList<QTreeWidgetItem*> items;
    items.reserve(m_tree->topLevelItemCount());
    while (m_tree->topLevelItemCount() > 0) {
        items.append(m_tree->takeTopLevelItem(0));
    }

    QHash<QString, QTreeWidgetItem*> byId;
    for (QTreeWidgetItem* item : items) {
        const QString id = item->data(0, Qt::UserRole + 1).toString();
        if (!id.isEmpty() && !byId.contains(id)) {
            byId.insert(id, item);
        }
    }

    QList<QTreeWidgetItem*> orderedItems;
    QSet<QString> placed;
    orderedItems.reserve(items.size());
    for (const QString& id : displayOrder) {
        QTreeWidgetItem* item = byId.value(id, nullptr);
        if (!item || placed.contains(id)) {
            continue; // 计划中的未知 id 或重复 id 不产生节点
        }
        orderedItems.append(item);
        placed.insert(id);
    }
    // 防御：不在计划中的节点追加末尾，保证不丢节点。
    for (QTreeWidgetItem* item : items) {
        const QString id = item->data(0, Qt::UserRole + 1).toString();
        if (!id.isEmpty() && placed.contains(id)) {
            continue;
        }
        orderedItems.append(item);
        if (!id.isEmpty()) {
            placed.insert(id);
        }
    }

    for (int index = 0; index < orderedItems.size(); ++index) {
        QTreeWidgetItem* item = orderedItems.at(index);
        m_tree->insertTopLevelItem(index, item);
        item->setData(0, Qt::UserRole + 6, index);
        item->setExpanded(savedExpanded.value(item, false));
    }

    // 恢复选中/当前项/滚动位置（信号仍被屏蔽，最终状态与重排前一致）。
    if (savedCurrent && orderedItems.contains(savedCurrent)) {
        m_tree->setCurrentItem(savedCurrent);
    } else {
        m_tree->setCurrentItem(nullptr);
    }
    m_tree->clearSelection();
    for (QTreeWidgetItem* item : savedSelection) {
        if (item && orderedItems.contains(item)) {
            item->setSelected(true);
        }
    }
    if (m_tree->verticalScrollBar()) {
        m_tree->verticalScrollBar()->setValue(savedScroll);
    }

    // m_instanceItemMap 以实例 ID 为键，与行顺序无关，无需重建。
}

void ProcessTreeController::removeModule(const QString& instanceId) {
    if (RunEngine::instance().isBusy()) {
        Logger::instance().warning(QObject::tr("流程运行中，无法删除模块"), "Flow");
        return;
    }
    QTreeWidgetItem* item = m_instanceItemMap.value(instanceId);
    if (item) {
        int idx = m_tree->indexOfTopLevelItem(item);
        if (idx >= 0) {
            m_tree->takeTopLevelItem(idx);
        }
        delete item;
        m_instanceItemMap.remove(instanceId);
    }

    bool removedMeasurementInput = false;
    if (m_flowModules && m_flowModules->contains(instanceId)) {
        IModule* module = m_flowModules->take(instanceId);
        if (module) {
            removedMeasurementInput = module->moduleId() == QStringLiteral("com.deeplux.plugin.measurementinput");
            module->shutdown();
            if (!PluginManager::instance().destroyModule(module))
                delete module;
        }
    }

    m_usedNames.remove(instanceId);
    m_pendingInsertionTokens.remove(instanceId);
    if (m_measurementPickCursor) {
        m_measurementPickCursor->remove(instanceId);
    }
    if (m_measurementPickCount) {
        m_measurementPickCount->remove(instanceId);
    }
    if (removedMeasurementInput && m_clearMeasurementOverlaysCallback) {
        m_clearMeasurementOverlaysCallback();
    }
    markModulesNeedSync();

    if (m_tree->topLevelItemCount() == 0 && !m_hintLabel) {
        showHintLabel();
    }
}

void ProcessTreeController::insertPendingInsertion(const QString& instanceId, QTreeWidgetItem* item,
                                                   const QString& token) {
    insertInstanceItem(instanceId, item);
    m_pendingInsertionTokens.insert(instanceId, token);
}

bool ProcessTreeController::isPendingInsertion(const QString& instanceId, QTreeWidgetItem* item,
                                               const QString& token) const {
    if (!m_tree || !item || m_instanceItemMap.value(instanceId) != item ||
        m_pendingInsertionTokens.value(instanceId) != token || token.isEmpty()) {
        return false;
    }
    const int row = m_tree->indexOfTopLevelItem(item);
    return row >= 0 && item->data(0, Qt::UserRole + 3).toString() == token;
}

void ProcessTreeController::completePendingInsertion(const QString& instanceId, const QString& token) {
    if (m_pendingInsertionTokens.value(instanceId) == token)
        m_pendingInsertionTokens.remove(instanceId);
}

void ProcessTreeController::discardPendingInsertion(const QString& instanceId, QTreeWidgetItem* item,
                                                    const QString& token) {
    if (!item || token.isEmpty() || m_pendingInsertionTokens.value(instanceId) != token ||
        m_instanceItemMap.value(instanceId) != item) {
        return;
    }
    m_instanceItemMap.remove(instanceId);
    m_pendingInsertionTokens.remove(instanceId);
    m_usedNames.remove(instanceId);
    if (m_tree) {
        const int row = m_tree->indexOfTopLevelItem(item);
        if (row >= 0 && item->data(0, Qt::UserRole + 3).toString() == token)
            delete m_tree->takeTopLevelItem(row);
    }
    if (m_tree && m_tree->topLevelItemCount() == 0 && !m_hintLabel)
        showHintLabel();
}

void ProcessTreeController::removeFlowModule(const QString& instanceId) {
    if (instanceId.isEmpty()) {
        return;
    }
    if (RunEngine::instance().isBusy()) {
        Logger::instance().warning(QObject::tr("流程运行中，无法删除模块"), "Flow");
        return;
    }

    // Fix: 删除当前选中模块时，先通知 MainWindow 清空检查器和撤销栈
    emit moduleBeingRemoved(instanceId);

    Project* project = ProjectManager::instance().currentProject();
    if (project && project->findModule(instanceId)) {
        project->removeModule(instanceId);
        return;
    }

    removeModule(instanceId);
}

void ProcessTreeController::clear() {
    if (m_flowModules) {
        const QList<IModule*> modules = m_flowModules->values();
        m_flowModules->clear();
        for (IModule* module : modules) {
            if (module) {
                module->shutdown();
                if (!PluginManager::instance().destroyModule(module))
                    delete module;
            }
        }
    }
    m_usedNames.clear();
    m_instanceItemMap.clear();
    m_pendingInsertionTokens.clear();
    if (m_measurementPickCursor) {
        m_measurementPickCursor->clear();
    }
    if (m_measurementPickCount) {
        m_measurementPickCount->clear();
    }
    if (m_clearMeasurementOverlaysCallback) {
        m_clearMeasurementOverlaysCallback();
    }
    m_tree->clear();

    if (!m_hintLabel) {
        showHintLabel();
    }
    markModulesNeedSync();
    emit modulesCleared();
}

// ========== 树控件访问 ==========

QTreeWidget* ProcessTreeController::tree() const {
    return m_tree;
}

QTreeWidgetItem* ProcessTreeController::currentItem() const {
    return m_tree->currentItem();
}

void ProcessTreeController::setCurrentItem(QTreeWidgetItem* item) {
    m_tree->setCurrentItem(item);
}

int ProcessTreeController::topLevelItemCount() const {
    return m_tree->topLevelItemCount();
}

QTreeWidgetItem* ProcessTreeController::topLevelItem(int index) const {
    return m_tree->topLevelItem(index);
}

int ProcessTreeController::indexOfTopLevelItem(QTreeWidgetItem* item) const {
    return m_tree->indexOfTopLevelItem(item);
}

void ProcessTreeController::insertTopLevelItem(int index, QTreeWidgetItem* item) {
    m_tree->insertTopLevelItem(index, item);
}

QTreeWidgetItem* ProcessTreeController::takeTopLevelItem(int index) {
    return m_tree->takeTopLevelItem(index);
}

QList<QTreeWidgetItem*> ProcessTreeController::selectedItems() const {
    return m_tree->selectedItems();
}

void ProcessTreeController::clearSelection() {
    m_tree->clearSelection();
}

// ========== 实例映射访问 ==========

QTreeWidgetItem* ProcessTreeController::instanceItem(const QString& instanceId) const {
    return m_instanceItemMap.value(instanceId, nullptr);
}

bool ProcessTreeController::containsInstance(const QString& instanceId) const {
    return m_instanceItemMap.contains(instanceId);
}

void ProcessTreeController::insertInstanceItem(const QString& instanceId, QTreeWidgetItem* item) {
    m_instanceItemMap.insert(instanceId, item);
}

void ProcessTreeController::setInstanceItem(const QString& instanceId, QTreeWidgetItem* item) {
    m_instanceItemMap[instanceId] = item;
}

void ProcessTreeController::clearInstanceItemMap() {
    QMap<QString, QTreeWidgetItem*> pendingItems;
    for (auto it = m_pendingInsertionTokens.cbegin(); it != m_pendingInsertionTokens.cend(); ++it) {
        QTreeWidgetItem* item = m_instanceItemMap.value(it.key(), nullptr);
        if (item && m_tree && m_tree->indexOfTopLevelItem(item) >= 0 &&
            item->data(0, Qt::UserRole + 3).toString() == it.value()) {
            pendingItems.insert(it.key(), item);
        }
    }
    m_instanceItemMap = std::move(pendingItems);
}

void ProcessTreeController::rebuildInstanceItemMap() {
    m_instanceItemMap.clear();
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_tree->topLevelItem(i);
        QString instanceName = item->data(0, Qt::UserRole + 1).toString();
        if (!instanceName.isEmpty()) {
            m_instanceItemMap[instanceName] = item;
        }
    }
}

// ========== 已用名称管理 ==========

bool ProcessTreeController::isUsedName(const QString& name) const {
    return m_usedNames.contains(name);
}

void ProcessTreeController::insertUsedName(const QString& name) {
    m_usedNames.insert(name);
}

void ProcessTreeController::removeUsedName(const QString& name) {
    m_usedNames.remove(name);
}

void ProcessTreeController::clearUsedNames() {
    m_usedNames.clear();
}

// ========== 提示标签 ==========

void ProcessTreeController::showHintLabel() {
    if (m_hintLabel) {
        return;
    }
    QWidget* parentWidget = m_tree->parentWidget();
    if (!parentWidget) {
        return;
    }
    QVBoxLayout* layout = qobject_cast<QVBoxLayout*>(parentWidget->layout());
    if (!layout) {
        return;
    }
    m_hintLabel = new QLabel(QObject::tr("← 从左侧拖拽工具"));
    m_hintLabel->setAlignment(Qt::AlignCenter);
    m_hintLabel->setStyleSheet(
        QStringLiteral("color: %1; padding: %2px;")
            .arg(ThemeManager::tokens(false).text3, QString::number(ThemeManager::layoutMetrics().baseSpacing)));
    m_hintLabel->setObjectName("ProcessTreeHintLabel");
    int index = layout->indexOf(m_tree);
    layout->insertWidget(index, m_hintLabel);
}

void ProcessTreeController::hideHintLabel() {
    if (m_hintLabel) {
        m_hintLabel->setVisible(false);
        m_hintLabel->deleteLater();
        m_hintLabel = nullptr;
    }
}

bool ProcessTreeController::hasHintLabel() const {
    return m_hintLabel != nullptr;
}

// ========== 同步标志 ==========

void ProcessTreeController::markModulesNeedSync() {
    if (m_modulesNeedSync) {
        *m_modulesNeedSync = true;
    }
}

// ========== 私有槽 ==========

void ProcessTreeController::onContextMenu(const QPoint& pos) {
    QTreeWidgetItem* item = m_tree->itemAt(pos);
    if (!item || item->data(0, Qt::UserRole).toString() != "flow_item") {
        return;
    }
    // 在进入 menu.exec() 嵌套事件循环前提取实例名，避免菜单期间工程清空/切工程导致 item 悬空。
    const QString instanceName = item->data(0, Qt::UserRole + 1).toString();

    QMenu menu(m_tree);
    QAction* deleteAction = menu.addAction(QObject::tr("删除"));
    deleteAction->setIcon(AppIconProvider::icon(AppIconProvider::Icon::Delete, 18, QColor("#DC2626")));

    QAction* selectedAction = menu.exec(m_tree->mapToGlobal(pos));
    if (selectedAction == deleteAction) {
        removeFlowModule(instanceName);
    }
}

void ProcessTreeController::onModuleAddedFromProject(const ModuleInstance& module) {
    const bool preInserted = m_instanceItemMap.contains(module.id);
    addModule(module);
    if (!preInserted) {
        if (Project* project = ProjectManager::instance().currentProject()) {
            const QList<ModuleInstance> modules = project->modules();
            QTreeWidgetItem* item = m_instanceItemMap.value(module.id);
            for (int i = 0; item && i < modules.size(); ++i) {
                if (modules[i].id == module.id) {
                    const int row = m_tree->indexOfTopLevelItem(item);
                    if (row >= 0 && row != i) {
                        m_tree->takeTopLevelItem(row);
                        m_tree->insertTopLevelItem(i, item);
                    }
                    break;
                }
            }
        }
    }
    emit moduleAdded(module);
}

void ProcessTreeController::onModuleRemovedFromProject(const QString& instanceId) {
    removeModule(instanceId);
    emit moduleRemoved(instanceId);
}

void ProcessTreeController::onModuleMovedFromProject(const QString& instanceId, int newIndex) {
    QTreeWidgetItem* item = m_instanceItemMap.value(instanceId, nullptr);
    const int oldIndex = item ? m_tree->indexOfTopLevelItem(item) : -1;
    if (oldIndex < 0 || oldIndex == newIndex)
        return;
    m_tree->takeTopLevelItem(oldIndex);
    m_tree->insertTopLevelItem(newIndex, item);
    markModulesNeedSync();
}

} // namespace DeepLux
