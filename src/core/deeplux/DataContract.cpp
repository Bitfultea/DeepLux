#include "DataContract.h"

#include "core/common/CancellationToken.h"
#include "core/display/DisplayData.h"
#include "core/model/ImageData.h"

#include <QCoreApplication>
#include <QMutex>
#include <QMutexLocker>
#include <cmath>

namespace DeepLux {

bool ExecutionContext::isCancelled() const {
    return cancellationToken && cancellationToken->isCancelledFast();
}

QString dataTypeName(DataType type) {
    switch (type) {
    case DataType::Image2D:
        return QStringLiteral("Image2D");
    case DataType::HeightMap2D:
        return QStringLiteral("HeightMap2D");
    case DataType::PointCloud3D:
        return QStringLiteral("PointCloud3D");
    case DataType::Mask2D:
        return QStringLiteral("Mask2D");
    case DataType::Region2D:
        return QStringLiteral("Region2D");
    case DataType::Point2D:
        return QStringLiteral("Point2D");
    case DataType::Point3D:
        return QStringLiteral("Point3D");
    case DataType::PointSet2D:
        return QStringLiteral("PointSet2D");
    case DataType::Line2D:
        return QStringLiteral("Line2D");
    case DataType::Circle2D:
        return QStringLiteral("Circle2D");
    case DataType::Ellipse2D:
        return QStringLiteral("Ellipse2D");
    case DataType::Plane3D:
        return QStringLiteral("Plane3D");
    case DataType::Transform2D:
        return QStringLiteral("Transform2D");
    case DataType::DetectionList:
        return QStringLiteral("DetectionList");
    case DataType::ClassScores:
        return QStringLiteral("ClassScores");
    case DataType::Number:
        return QStringLiteral("Number");
    case DataType::Integer:
        return QStringLiteral("Integer");
    case DataType::Boolean:
        return QStringLiteral("Boolean");
    case DataType::String:
        return QStringLiteral("String");
    case DataType::Binary:
        return QStringLiteral("Binary");
    case DataType::Table:
        return QStringLiteral("Table");
    case DataType::Any:
        return QStringLiteral("Any");
    }
    return QStringLiteral("Unknown");
}

bool dataTypeFromString(const QString& name, DataType& out) {
    static const QHash<QString, DataType> map = {
        {QStringLiteral("Image2D"), DataType::Image2D},
        {QStringLiteral("HeightMap2D"), DataType::HeightMap2D},
        {QStringLiteral("PointCloud3D"), DataType::PointCloud3D},
        {QStringLiteral("Mask2D"), DataType::Mask2D},
        {QStringLiteral("Region2D"), DataType::Region2D},
        {QStringLiteral("Point2D"), DataType::Point2D},
        {QStringLiteral("Point3D"), DataType::Point3D},
        {QStringLiteral("PointSet2D"), DataType::PointSet2D},
        {QStringLiteral("Line2D"), DataType::Line2D},
        {QStringLiteral("Circle2D"), DataType::Circle2D},
        {QStringLiteral("Ellipse2D"), DataType::Ellipse2D},
        {QStringLiteral("Plane3D"), DataType::Plane3D},
        {QStringLiteral("Transform2D"), DataType::Transform2D},
        {QStringLiteral("DetectionList"), DataType::DetectionList},
        {QStringLiteral("ClassScores"), DataType::ClassScores},
        {QStringLiteral("Number"), DataType::Number},
        {QStringLiteral("Integer"), DataType::Integer},
        {QStringLiteral("Boolean"), DataType::Boolean},
        {QStringLiteral("String"), DataType::String},
        {QStringLiteral("Binary"), DataType::Binary},
        {QStringLiteral("Table"), DataType::Table},
        {QStringLiteral("Any"), DataType::Any},
    };
    auto it = map.constFind(name);
    if (it == map.constEnd())
        return false;
    out = it.value();
    return true;
}

bool isSupportedPortType(DataType type) {
    // 失败关闭：显式列出支持类型；未列出的枚举值（含非法值与
    // 未来新增但尚未实现的类型）一律判定为不支持。
    switch (type) {
    case DataType::Image2D:
    case DataType::HeightMap2D:
    case DataType::PointCloud3D:
    case DataType::Point2D:
    case DataType::Point3D:
    case DataType::PointSet2D:
    case DataType::Line2D:
    case DataType::Circle2D:
    case DataType::Ellipse2D:
    case DataType::Plane3D:
    case DataType::DetectionList:
    case DataType::Region2D: // SAM 批1：Region2D 载荷契约 + SamPredict 生产者落地
    case DataType::Number:
    case DataType::Integer:
    case DataType::Boolean:
    case DataType::String:
    case DataType::Binary:
    case DataType::Table:
    case DataType::Any:
        return true;
    case DataType::Mask2D:
    case DataType::Transform2D:
    case DataType::ClassScores:
    default:
        return false; // 尚无载荷契约与生产者插件（或非法枚举值），禁止声明为可运行端口
    }
}

namespace {

bool isNumeric(const QVariant& value) {
    if (value.userType() == QMetaType::Float)
        return true;
    switch (value.type()) {
    case QVariant::Int:
    case QVariant::UInt:
    case QVariant::LongLong:
    case QVariant::ULongLong:
    case QVariant::Double:
        return true;
    default:
        return false;
    }
}

bool isNumericList(const QVariant& value, int expectedSize) {
    if (value.type() != QVariant::List)
        return false;
    const QVariantList values = value.toList();
    if (values.size() != expectedSize)
        return false;
    for (const QVariant& item : values) {
        if (!isNumeric(item))
            return false;
    }
    return true;
}

// P2-6: PointSet2D 逐元素校验（QPointF 或 2 数值列表），拒绝任意标量列表
bool isPointSet2D(const QVariant& value) {
    if (value.canConvert<QVector<QPointF>>())
        return true;
    if (value.type() != QVariant::List)
        return false;
    const QVariantList list = value.toList();
    for (const QVariant& item : list) {
        if (item.type() != QVariant::PointF && !isNumericList(item, 2))
            return false;
    }
    return true;
}

// SAM 批1 复核二轮（P2-1）：有限值防护——isNumeric/isNumericList 仅查类型，
// NaN/Inf 会放行（score=NaN 因 [0,1] 区间比较两端均为假而通过），Region2D
// 契约对全部数值分量额外要求 std::isfinite，非有限载荷失败关闭。
bool isFiniteNumericList(const QVariant& value, int expectedSize) {
    if (!isNumericList(value, expectedSize))
        return false;
    const QVariantList values = value.toList();
    for (const QVariant& item : values) {
        if (!std::isfinite(item.toDouble()))
            return false;
    }
    return true;
}

bool isFinitePoint(const QPointF& p) {
    return std::isfinite(p.x()) && std::isfinite(p.y());
}

bool isFiniteRect(const QRectF& r) {
    return std::isfinite(r.x()) && std::isfinite(r.y()) && std::isfinite(r.width()) && std::isfinite(r.height());
}

// SAM 批1：Region2D 校验（强类型 Region2D 或 polygon+bbox 完整 map；map 形态
// 必须同时含 polygon 与 bbox 字段，bbox 为 [x,y,w,h] 4 有限数值）。polygon
// 元素为 QPointF 或 2 数值列表（与 PointSet2D 元素口径一致）；maskRle/label/
// score 可选但类型受控；score 两种形态统一要求有限且在 [0,1]。
bool isRegion2D(const QVariant& value) {
    if (value.canConvert<Region2D>()) {
        const Region2D region = value.value<Region2D>();
        if (!region.isValid())
            return false;
        for (const QPointF& p : region.polygon) {
            if (!isFinitePoint(p))
                return false;
        }
        // 批3 复核二轮（P2-6）：无条件有限性检查——NaN 宽/高的 bbox 因 isValid()
        // 为假会跳过条件式检查，但载荷仍携带非有限值（消费者直读 bbox 即泄漏
        // NaN）；默认构造 QRectF(0,0,0,0) 各分量有限，polygon-only 形态不受影响
        if (!isFiniteRect(region.bbox))
            return false;
        if (!std::isfinite(region.score) || region.score < 0.0 || region.score > 1.0)
            return false;
        return true;
    }
    if (value.type() != QVariant::Map)
        return false;
    const QVariantMap m = value.toMap();
    const QVariant poly = m.value(QStringLiteral("polygon"));
    if (poly.type() != QVariant::List)
        return false;
    const QVariantList polyList = poly.toList();
    for (const QVariant& item : polyList) {
        if (item.type() == QVariant::PointF) {
            if (!isFinitePoint(item.toPointF()))
                return false;
        } else if (!isFiniteNumericList(item, 2)) {
            return false;
        }
    }
    const QVariant bb = m.value(QStringLiteral("bbox"));
    if (!isFiniteNumericList(bb, 4))
        return false;
    if (polyList.size() < 3 && (bb.toList()[2].toDouble() <= 0.0 || bb.toList()[3].toDouble() <= 0.0))
        return false; // polygon 与 bbox 至少其一有效
    const QVariant score = m.value(QStringLiteral("score"));
    if (score.isValid() &&
        (!isNumeric(score) || !std::isfinite(score.toDouble()) || score.toDouble() < 0.0 || score.toDouble() > 1.0))
        return false;
    const QVariant rle = m.value(QStringLiteral("maskRle"));
    if (rle.isValid() && rle.type() != QVariant::String)
        return false;
    const QVariant label = m.value(QStringLiteral("label"));
    if (label.isValid() && label.type() != QVariant::String)
        return false;
    return true;
}

bool isValidDetection(double x, double y, double width, double height, double score) {
    return std::isfinite(x) && std::isfinite(y) && std::isfinite(width) && std::isfinite(height) &&
           std::isfinite(score) && width >= 0.0 && height >= 0.0 && score >= 0.0 && score <= 1.0;
}

// P2-6: DetectionList 校验（强类型或完整 map），拒绝字段缺失和无效数值
bool isDetectionList(const QVariant& value) {
    if (value.canConvert<DetectionList>()) {
        const DetectionList detections = value.value<DetectionList>();
        for (const Detection& detection : detections.items) {
            if (!isValidDetection(detection.x, detection.y, detection.width, detection.height, detection.score))
                return false;
        }
        return true;
    }
    if (value.type() != QVariant::List)
        return false;
    const QVariantList list = value.toList();
    for (const QVariant& item : list) {
        if (item.type() != QVariant::Map)
            return false;
        const QVariantMap m = item.toMap();
        if (!isNumeric(m.value("x")) || !isNumeric(m.value("y")) || !isNumeric(m.value("width")) ||
            !isNumeric(m.value("height")) || !isNumeric(m.value("score")) ||
            !isValidDetection(m.value("x").toDouble(), m.value("y").toDouble(), m.value("width").toDouble(),
                              m.value("height").toDouble(), m.value("score").toDouble()))
            return false;
        if (m.contains("label") && m.value("label").type() != QVariant::String)
            return false;
    }
    return true;
}

} // namespace

bool portValueMatchesType(const QVariant& value, DataType type) {
    if (!value.isValid())
        return false;

    if (type == DataType::Any)
        return true;

    switch (type) {
    case DataType::Image2D:
    case DataType::HeightMap2D:
        return value.canConvert<ImageData>();
    case DataType::PointCloud3D: {
        if (value.canConvert<PointCloudData>())
            return true;
        if (!value.canConvert<ImageData>())
            return false;
        // 仅存在 point_cloud 键不够：键值必须可转换为 PointCloudData，
        // 否则 setData("point_cloud", "invalid") 这类错误载荷会被误判合法。
        const ImageData image = value.value<ImageData>();
        const QVariant cloud = image.data(QStringLiteral("point_cloud"));
        return cloud.isValid() && cloud.canConvert<PointCloudData>();
    }
    case DataType::Point2D:
        return value.type() == QVariant::PointF || isNumericList(value, 2);
    case DataType::Point3D:
        return isNumericList(value, 3);
    case DataType::PointSet2D:
        return isPointSet2D(value);
    case DataType::Line2D:
        return isNumericList(value, 4);
    case DataType::Plane3D:
        return isNumericList(value, 9);
    case DataType::Number:
        return isNumeric(value);
    case DataType::Integer:
        return value.type() == QVariant::Int || value.type() == QVariant::UInt || value.type() == QVariant::LongLong ||
               value.type() == QVariant::ULongLong;
    case DataType::Boolean:
        return value.type() == QVariant::Bool;
    case DataType::String:
        return value.type() == QVariant::String;
    case DataType::Binary:
        return value.type() == QVariant::ByteArray;
    case DataType::Table:
        return value.type() == QVariant::Map || value.type() == QVariant::List;
    case DataType::Circle2D:
        // 步4: 优先强类型 Circle2D（须通过有限值与正半径校验）；过渡期接受数值列表 [cx,cy,r]
        if (value.userType() == qMetaTypeId<Circle2D>())
            return value.value<Circle2D>().isValid();
        return isNumericList(value, 3);
    case DataType::DetectionList:
        // P2-6: 强类型 DetectionList 或逐元素完整 map
        return isDetectionList(value);
    case DataType::Region2D:
        // SAM 批1: 强类型 Region2D 或 polygon+bbox 完整 map
        return isRegion2D(value);
    case DataType::Ellipse2D:
        return value.userType() == qMetaTypeId<Ellipse2D>() && value.value<Ellipse2D>().isValid();
    case DataType::Mask2D:
    case DataType::Transform2D:
    case DataType::ClassScores:
        return false; // No producing plugin or dedicated payload contract exists yet.
    case DataType::Any:
        return true;
    }
    return false;
}

bool dataTypesCompatible(DataType outType, DataType inType) {
    if (outType == DataType::Any || inType == DataType::Any)
        return true;
    if (outType == inType)
        return true;
    // Image2D 与 HeightMap2D 同为 ImageData 载荷（portValueMatchesType 对其等同校验），
    // 连接级亦互为兼容，与运行期值级校验保持一致——避免「画布/加载拒绝、运行期却接受」的分叉。
    const auto imageLike = [](DataType t) { return t == DataType::Image2D || t == DataType::HeightMap2D; };
    return imageLike(outType) && imageLike(inType);
}

void registerDataContractMetaTypes() {
    static bool registered = false;
    static QMutex mutex;
    QMutexLocker locker(&mutex);
    if (registered)
        return;
    registered = true;

    qRegisterMetaType<DataType>("DeepLux::DataType");
    qRegisterMetaType<ControlJoinPolicy>("DeepLux::ControlJoinPolicy");
    qRegisterMetaType<PortRole>("DeepLux::PortRole");
    qRegisterMetaType<PortSpec>("DeepLux::PortSpec");
    qRegisterMetaType<PortValueMap>("DeepLux::PortValueMap");
    qRegisterMetaType<ExecutionResult>("DeepLux::ExecutionResult");
    qRegisterMetaType<QVector<QPointF>>("QVector<QPointF>");
    qRegisterMetaType<Circle2D>("DeepLux::Circle2D");
    qRegisterMetaType<Ellipse2D>("DeepLux::Ellipse2D");
    qRegisterMetaType<Detection>("DeepLux::Detection");
    qRegisterMetaType<DetectionList>("DeepLux::DetectionList");
    qRegisterMetaType<Region2D>("DeepLux::Region2D");
}

} // namespace DeepLux
