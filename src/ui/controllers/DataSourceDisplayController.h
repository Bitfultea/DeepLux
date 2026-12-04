#pragma once

#include "core/display/DisplayData.h"

#include <QImage>
#include <QMap>
#include <QSet>
#include <QString>
#include <functional>

namespace DeepLux {

class DisplayManager;
class Project;
class ViewportWidget;

class DataSourceDisplayController {
public:
    explicit DataSourceDisplayController(DisplayManager* displayManager);

    bool hasData(const QString& id) const;
    const DisplayData* data(const QString& id) const;
    QImage preview(const QString& id) const;
    bool isHidden(const QString& id) const;
    QString viewportId(const QString& id) const;
    QStringList dedicatedViewportIds() const;
    void setData(const QString& id, DisplayData data, const QImage& preview = QImage());
    void setHidden(const QString& id, bool hidden);
    void forgetSource(const QString& id);
    void forgetViewport(const QString& viewportId);

    ViewportWidget* primaryViewport();
    QString ensureViewport(const QString& dataSourceId, const QString& title);
    bool displayInDedicatedViewport(const QString& dataSourceId, const QString& title, QString* viewportId,
                                    bool* created);
    void rebuildPrimary(Project* project, const QString& title, const std::function<void()>& updateRenderMode,
                        const std::function<void(const PointCloudData&)>& updatePointCloudRenderMode);
    void clearViewports(const QString& primaryTitle, const std::function<void()>& updateRenderMode);

private:
    DisplayManager* m_displayManager = nullptr;
    QMap<QString, QString> m_viewportIds;
    QMap<QString, DisplayData> m_displayData;
    QMap<QString, QImage> m_previewImages;
    QSet<QString> m_hiddenIds;
    QString m_primaryViewportId;
};

} // namespace DeepLux
