#include "DataSourceDisplayController.h"

#include "../display/DisplayManager.h"
#include "../widgets/ViewportWidget.h"
#include "core/model/DataSource.h"
#include "core/model/Project.h"

#include <QPainter>

namespace DeepLux {

DataSourceDisplayController::DataSourceDisplayController(DisplayManager* displayManager)
    : m_displayManager(displayManager) {}

bool DataSourceDisplayController::hasData(const QString& id) const {
    return m_displayData.contains(id);
}

const DisplayData* DataSourceDisplayController::data(const QString& id) const {
    auto it = m_displayData.constFind(id);
    return it == m_displayData.cend() ? nullptr : &it.value();
}

QImage DataSourceDisplayController::preview(const QString& id) const {
    return m_previewImages.value(id);
}

bool DataSourceDisplayController::isHidden(const QString& id) const {
    return m_hiddenIds.contains(id);
}

QString DataSourceDisplayController::viewportId(const QString& id) const {
    return m_viewportIds.value(id);
}

QStringList DataSourceDisplayController::dedicatedViewportIds() const {
    return m_viewportIds.values();
}

void DataSourceDisplayController::setData(const QString& id, DisplayData data, const QImage& previewImage) {
    m_displayData.insert(id, std::move(data));
    if (previewImage.isNull())
        m_previewImages.remove(id);
    else
        m_previewImages.insert(id, previewImage);
}

void DataSourceDisplayController::setHidden(const QString& id, bool hidden) {
    if (hidden)
        m_hiddenIds.insert(id);
    else
        m_hiddenIds.remove(id);
}

void DataSourceDisplayController::forgetSource(const QString& id) {
    m_hiddenIds.remove(id);
    m_displayData.remove(id);
    m_previewImages.remove(id);
    const QString viewport = m_viewportIds.take(id);
    if (m_displayManager && m_displayManager->viewport(viewport))
        m_displayManager->destroyViewport(viewport);
}

void DataSourceDisplayController::forgetViewport(const QString& viewportId) {
    for (auto it = m_viewportIds.begin(); it != m_viewportIds.end();) {
        if (it.value() == viewportId)
            it = m_viewportIds.erase(it);
        else
            ++it;
    }
}

ViewportWidget* DataSourceDisplayController::primaryViewport() {
    if (!m_displayManager)
        return nullptr;
    if (!m_primaryViewportId.isEmpty()) {
        if (ViewportWidget* viewport = m_displayManager->viewport(m_primaryViewportId))
            return viewport;
    }
    const QStringList dedicated = m_viewportIds.values();
    for (ViewportWidget* viewport : m_displayManager->allViewports()) {
        if (viewport && !dedicated.contains(viewport->viewportId())) {
            m_primaryViewportId = viewport->viewportId();
            return viewport;
        }
    }
    return nullptr;
}

QString DataSourceDisplayController::ensureViewport(const QString& dataSourceId, const QString& title) {
    if (!m_displayManager || dataSourceId.isEmpty())
        return {};
    const QString existingId = m_viewportIds.value(dataSourceId);
    if (!existingId.isEmpty() && m_displayManager->viewport(existingId))
        return existingId;

    const QString id = m_displayManager->createViewport(title);
    if (ViewportWidget* viewport = m_displayManager->viewport(id)) {
        viewport->setTitle(title);
        viewport->setVisible(true);
    }
    m_viewportIds.insert(dataSourceId, id);
    return id;
}

bool DataSourceDisplayController::displayInDedicatedViewport(const QString& id, const QString& title,
                                                             QString* viewportIdOut, bool* created) {
    const QString previousId = m_viewportIds.value(id);
    const bool didCreate = previousId.isEmpty() || !m_displayManager || !m_displayManager->viewport(previousId);
    const QString newId = ensureViewport(id, title);
    ViewportWidget* viewport = m_displayManager ? m_displayManager->viewport(newId) : nullptr;
    if (!viewport) {
        if (didCreate && !newId.isEmpty()) {
            m_viewportIds.remove(id);
            m_displayManager->destroyViewport(newId);
        }
        return false;
    }

    const DisplayData* displayData = data(id);
    if (!displayData)
        return false;
    const QImage previewImage = preview(id);
    if (displayData->pointCloudData() && !previewImage.isNull())
        viewport->setDualData(previewImage, *displayData);
    else
        viewport->displayData(*displayData);
    viewport->setVisible(true);
    if (viewportIdOut)
        *viewportIdOut = newId;
    if (created)
        *created = didCreate;
    return true;
}

void DataSourceDisplayController::rebuildPrimary(
    Project* project, const QString& title, const std::function<void()>& updateRenderMode,
    const std::function<void(const PointCloudData&)>& updatePointCloudRenderMode) {
    ViewportWidget* viewport = primaryViewport();
    if (!viewport || !project)
        return;

    QList<QImage> images;
    bool hasImageData = false;
    QVector<const PointCloudData*> pointClouds;
    for (const DataSource& source : project->dataSources()) {
        if (isHidden(source.id))
            continue;
        const DisplayData* sourceData = data(source.id);
        if (!sourceData)
            continue;
        if (const ImageData* image = sourceData->imageData()) {
            const QImage value = image->toQImage();
            if (!value.isNull()) {
                images.append(value);
                hasImageData = true;
            }
        }
        if (const QImage previewImage = preview(source.id); !previewImage.isNull())
            images.append(previewImage);
        if (const PointCloudData* cloud = sourceData->pointCloudData(); cloud && !cloud->isEmpty())
            pointClouds.append(cloud);
    }

    if (images.isEmpty() && pointClouds.isEmpty()) {
        viewport->clearDisplay();
        viewport->setTitle(title);
        if (updateRenderMode)
            updateRenderMode();
        return;
    }

    QImage compositeImage;
    if (images.size() == 1) {
        compositeImage = images.constFirst();
    } else if (!images.isEmpty()) {
        int width = 0;
        int height = 0;
        for (const QImage& image : images) {
            width = qMax(width, image.width());
            height = qMax(height, image.height());
        }
        compositeImage = QImage(width, height, QImage::Format_ARGB32_Premultiplied);
        compositeImage.fill(Qt::black);
        QPainter painter(&compositeImage);
        painter.setOpacity(1.0 / images.size());
        for (const QImage& image : images)
            painter.drawImage(0, 0, image);
    }

    if (!pointClouds.isEmpty()) {
        PointCloudData merged;
        size_t pointCount = 0;
        bool keepColors = true;
        bool keepNormals = true;
        bool keepIntensities = true;
        bool keepLabels = true;
        for (const PointCloudData* cloud : pointClouds) {
            pointCount += cloud->size();
            keepColors = keepColors && cloud->hasColors();
            keepNormals = keepNormals && cloud->hasNormals();
            keepIntensities = keepIntensities && cloud->intensities.size() == cloud->size();
            keepLabels = keepLabels && cloud->hasLabels();
        }
        merged.points.reserve(pointCount);
        if (keepColors)
            merged.colors.reserve(pointCount);
        if (keepNormals)
            merged.normals.reserve(pointCount);
        if (keepIntensities)
            merged.intensities.reserve(pointCount);
        if (keepLabels)
            merged.labels.reserve(pointCount);
        for (const PointCloudData* cloud : pointClouds) {
            merged.points.insert(merged.points.end(), cloud->points.begin(), cloud->points.end());
            if (keepColors)
                merged.colors.insert(merged.colors.end(), cloud->colors.begin(), cloud->colors.end());
            if (keepNormals)
                merged.normals.insert(merged.normals.end(), cloud->normals.begin(), cloud->normals.end());
            if (keepIntensities)
                merged.intensities.insert(merged.intensities.end(), cloud->intensities.begin(),
                                          cloud->intensities.end());
            if (keepLabels)
                merged.labels.insert(merged.labels.end(), cloud->labels.begin(), cloud->labels.end());
        }
        DisplayData mergedData;
        mergedData.variant() = std::move(merged);
        mergedData.setMetadata(QVariantMap{{"dataSourceName", title}});
        if (updatePointCloudRenderMode)
            updatePointCloudRenderMode(*mergedData.pointCloudData());
        if (compositeImage.isNull())
            viewport->displayData(mergedData);
        else
            viewport->setDualData(compositeImage, mergedData,
                                  hasImageData ? ViewportWidget::DisplayMode::Auto2D
                                               : ViewportWidget::DisplayMode::Auto3D);
    } else {
        viewport->displayImage(compositeImage);
        if (updateRenderMode)
            updateRenderMode();
    }
    viewport->setTitle(title);
    viewport->setVisible(true);
}

void DataSourceDisplayController::clearViewports(const QString& primaryTitle,
                                                 const std::function<void()>& updateRenderMode) {
    ViewportWidget* primary = primaryViewport();
    if (m_displayManager) {
        const QStringList viewportIds = m_viewportIds.values();
        for (const QString& id : viewportIds) {
            if (m_displayManager->viewport(id))
                m_displayManager->destroyViewport(id);
        }
    }
    if (primary) {
        primary->clearDisplay();
        primary->setTitle(primaryTitle);
        primary->setVisible(true);
    }
    m_viewportIds.clear();
    m_displayData.clear();
    m_previewImages.clear();
    m_hiddenIds.clear();
    m_primaryViewportId = primary ? primary->viewportId() : QString();
    if (updateRenderMode)
        updateRenderMode();
}

} // namespace DeepLux
