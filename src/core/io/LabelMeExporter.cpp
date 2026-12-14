#include "LabelMeExporter.h"

#include "model/Annotation.h"

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace DeepLux {

bool LabelMeExporter::exportToFile(const AnnotationSession& session, const QString& outputPath, QString* error) {
    const QByteArray bytes = toJsonString(session).toUtf8();

    QSaveFile file(outputPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        if (error)
            *error = QStringLiteral("Cannot create file: %1 (%2)").arg(outputPath, file.errorString());
        return false;
    }

    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        if (error)
            *error = QStringLiteral("Failed to write file: %1 (%2)").arg(outputPath, file.errorString());
        return false;
    }

    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("Failed to commit file: %1 (%2)").arg(outputPath, file.errorString());
        return false;
    }
    return true;
}

QString LabelMeExporter::toJsonString(const AnnotationSession& session) {
    QJsonObject root;
    root["version"] = QStringLiteral("5.0.0");
    root["flags"] = QJsonObject();

    QJsonArray shapes;
    for (const AnnotationObject& obj : session.annotations) {
        QJsonObject shape;
        shape["label"] = obj.label;
        shape["group_id"] = QJsonValue::Null;

        QJsonArray points;
        for (const QPointF& p : obj.polygon) {
            QJsonArray pt;
            pt.append(p.x());
            pt.append(p.y());
            points.append(pt);
        }
        shape["points"] = points;
        shape["shape_type"] = QStringLiteral("polygon");
        shape["flags"] = QJsonObject();

        shapes.append(shape);
    }
    root["shapes"] = shapes;

    // imagePath 使用文件名（LabelMe 约定使用相对路径）
    QFileInfo fi(session.imagePath);
    root["imagePath"] = fi.fileName();
    root["imageData"] = QJsonValue::Null;
    root["imageHeight"] = session.imageHeight;
    root["imageWidth"] = session.imageWidth;

    QJsonDocument doc(root);
    return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
}

} // namespace DeepLux
