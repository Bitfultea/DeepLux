#pragma once

#include "core/engine/RunSnapshot.h"

#include <QCheckBox>
#include <QLabel>
#include <QTableWidget>
#include <QWidget>

namespace DeepLux {

/**
 * @brief 底部全局测量结果总表面板
 *
 * 消费 RunSnapshot::measurements 作为单一事实源，展示跨模块与多区域的测量项、
 * 公差及 OK/NG 总判，并与流程树/画布/检查器/视口保持选中联动。
 */
class MeasurementResultsPanel : public QWidget {
    Q_OBJECT

public:
    explicit MeasurementResultsPanel(QWidget* parent = nullptr);
    ~MeasurementResultsPanel() override = default;

    void setSnapshot(const RunSnapshot& snapshot);
    void clear();
    void highlightModule(const QString& moduleId);
    void applyTheme(bool isDark);

    int visibleRowCount() const;
    QString overallStatusText() const;

signals:
    void measurementSelected(const QString& moduleId, const QString& regionId, const QString& itemId);

private:
    void setupUi();
    void rebuildTable();
    void updateOverallHeader();
    void applyRowSelectionForModule(const QString& moduleId);
    void updateBadgeStyle(const QString& stateKey);

    RunSnapshot m_snapshot;
    QString m_highlightedModuleId;
    bool m_isDarkTheme = true;

    QLabel* m_overallBadge = nullptr;
    QLabel* m_summaryLabel = nullptr;
    QCheckBox* m_ngOnlyCheck = nullptr;
    QTableWidget* m_table = nullptr;
};

} // namespace DeepLux
