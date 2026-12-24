#include "CropImagePlugin.h"

#include "common/Logger.h"
#include "core/geometry/MeasurementData.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMetaType>
#include <QPoint>
#include <QPointer>
#include <QSet>
#include <QSize>
#include <QVBoxLayout>
#include <QVariant>
#include <cmath>
#include <optional>
#include <vector>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

namespace {
constexpr int kMaxRects = 64;  // 单次执行的旋转矩形数上限（防参数数组失控）
constexpr int kRectFields = 5; // [cx, cy, l1, l2, deg]

// 点云处理模式：旧工程参数里没有 mode 键时按 auto 处理
constexpr char kModeAuto[] = "auto"; // 无点云按 2D；一一对应的栅格点云按 3D 同步裁剪
constexpr char kMode2D[] = "2d";     // 只裁剪图像，裁剪结果不携带点云
constexpr char kMode3D[] = "3d";     // 要求输入携带栅格点云

bool isCropModeValue(const QString& value) {
    return value == QLatin1String(kModeAuto) || value == QLatin1String(kMode2D) || value == QLatin1String(kMode3D);
}

QList<PortSpec> defaultCropBaseOutputs() {
    PortSpec imageOut{QStringLiteral("image"), QStringLiteral("输出"), DataType::Image2D, false, false, false};
    PortSpec countOut{
        QStringLiteral("crop_count"), QStringLiteral("有效裁剪数"), DataType::Number, false, false, false};
    countOut.role = PortRole::Secondary;
    PortSpec tableOut{QStringLiteral("crop_images"), QStringLiteral("裁剪图组"), DataType::Table, false, false, false};
    tableOut.role = PortRole::Secondary;
    PortSpec regionsOut{QStringLiteral("regions"), QStringLiteral("区域集合"), DataType::Image2D, false, true, false};
    regionsOut.role = PortRole::Secondary;
    return {imageOut, countOut, tableOut, regionsOut};
}

struct CropRectSpec {
    double cx = 0.0;
    double cy = 0.0;
    double l1 = 0.0;
    double l2 = 0.0;
    double deg = 0.0;
    int x0 = 0;
    int y0 = 0;
    int w = 0;
    int h = 0;
    bool valid = false;
};
} // namespace

CropImagePlugin::CropImagePlugin(QObject* parent) : ModuleBase(parent) {
    // 默认不预置裁剪框，避免未配置时在无关尺寸图像上错误裁剪；执行前需由用户框选或配置。
    m_defaultParams = QJsonObject{{"rectangles", QJsonArray{}}, {"outputFirstAsImage", true}, {"mode", kModeAuto}};
    m_params = m_defaultParams;
}

CropImagePlugin::~CropImagePlugin() {}

bool CropImagePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "CropImagePlugin initialized";
    return true;
}

void CropImagePlugin::shutdown() {
    ModuleBase::shutdown();
}

QList<CropImagePlugin::CropRegionSpec> CropImagePlugin::resolvedRegionSpecs(const QJsonObject& params) {
    const QJsonArray rects = params.value(QLatin1String("rectangles")).toArray();
    const QJsonArray explicitSpecs = params.value(QLatin1String("regionSpecs")).toArray();
    QList<CropRegionSpec> result;
    result.reserve(rects.size());
    QSet<QString> usedIds;
    for (int i = 0; i < rects.size(); ++i) {
        CropRegionSpec spec;
        if (i < explicitSpecs.size() && explicitSpecs.at(i).isObject()) {
            const QJsonObject obj = explicitSpecs.at(i).toObject();
            spec.id = obj.value(QLatin1String("id")).toString().trimmed();
            spec.label = obj.value(QLatin1String("label")).toString().trimmed();
        }
        if (spec.id.isEmpty() || usedIds.contains(spec.id)) {
            int suffix = i;
            do {
                spec.id = QStringLiteral("rect_%1").arg(suffix++);
            } while (usedIds.contains(spec.id));
        }
        usedIds.insert(spec.id);
        if (spec.label.isEmpty()) {
            spec.label = QStringLiteral("区域 %1").arg(i + 1);
        }
        result.append(std::move(spec));
    }
    return result;
}

QList<PortSpec> CropImagePlugin::outputPorts() const {
    QList<PortSpec> ports = ModuleBase::outputPorts();
    if (ports.isEmpty()) {
        ports = defaultCropBaseOutputs();
    }
    const QList<CropRegionSpec> specs = resolvedRegionSpecs(currentParams());
    for (const CropRegionSpec& region : specs) {
        const QString portId = QStringLiteral("region:%1").arg(region.id);
        bool exists = false;
        for (const PortSpec& existing : ports) {
            if (existing.id == portId) {
                exists = true;
                break;
            }
        }
        if (!exists) {
            PortSpec regionPort;
            regionPort.id = portId;
            regionPort.displayName = region.label;
            regionPort.type = DataType::Image2D;
            regionPort.required = false;
            regionPort.multiple = false;
            regionPort.control = false;
            regionPort.role = PortRole::Primary;
            ports.append(regionPort);
        }
    }
    return ports;
}

bool CropImagePlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    error.clear();
    if (!params[QLatin1String("outputFirstAsImage")].isBool()) {
        error = tr("outputFirstAsImage 必须为布尔");
        return false;
    }
    const QJsonValue modeValue = params[QLatin1String("mode")];
    if (!modeValue.isUndefined() && !modeValue.isString()) {
        error = tr("mode 必须为字符串 auto / 2d / 3d");
        return false;
    }
    if (modeValue.isString() && !isCropModeValue(modeValue.toString())) {
        error = tr("mode 必须为 auto / 2d / 3d，收到 \"%1\"").arg(modeValue.toString());
        return false;
    }
    const QJsonValue rectsVal = params[QLatin1String("rectangles")];
    if (!rectsVal.isArray()) {
        error = tr("rectangles 必须为数组 [[cx,cy,l1,l2,deg],...]");
        return false;
    }
    const QJsonArray rects = rectsVal.toArray();
    if (rects.size() > kMaxRects) {
        error = tr("rectangles 数量必须为[0,%1]").arg(kMaxRects);
        return false;
    }
    for (int i = 0; i < rects.size(); ++i) {
        if (!rects[i].isArray()) {
            error = tr("rectangles[%1] 必须为 5 元数值数组").arg(i);
            return false;
        }
        const QJsonArray r = rects[i].toArray();
        if (r.size() != kRectFields) {
            error = tr("rectangles[%1] 必须恰含 5 个数值 [cx,cy,半长1,半长2,deg]").arg(i);
            return false;
        }
        for (int k = 0; k < kRectFields; ++k) {
            if (!r[k].isDouble() || !std::isfinite(r[k].toDouble())) {
                error = tr("rectangles[%1][%2] 必须为有限数").arg(i).arg(k);
                return false;
            }
        }
        const double cx = r[0].toDouble();
        const double cy = r[1].toDouble();
        const double l1 = r[2].toDouble();
        const double l2 = r[3].toDouble();
        const double deg = r[4].toDouble();
        if (cx < -1e6 || cx > 1e6 || cy < -1e6 || cy > 1e6) {
            error = tr("rectangles[%1] 中心必须为[-1e6,1e6]有限数").arg(i);
            return false;
        }
        if (!(l1 > 0.0) || l1 > 1e6 || !(l2 > 0.0) || l2 > 1e6) {
            error = tr("rectangles[%1] 半长必须为(0,1e6]（整边长=2×半长）").arg(i);
            return false;
        }
        if (deg < -360.0 || deg > 360.0) {
            error = tr("rectangles[%1] 角度必须为[-360,360]").arg(i);
            return false;
        }
    }
    if (params.contains(QLatin1String("regionSpecs"))) {
        const QJsonValue specsVal = params.value(QLatin1String("regionSpecs"));
        if (!specsVal.isArray()) {
            error = tr("regionSpecs 必须为数组");
            return false;
        }
        const QJsonArray specArr = specsVal.toArray();
        if (specArr.size() > kMaxRects) {
            error = tr("regionSpecs 数量不能超过 %1").arg(kMaxRects);
            return false;
        }
        QSet<QString> seenIds;
        for (int i = 0; i < specArr.size(); ++i) {
            if (!specArr[i].isObject()) {
                error = tr("regionSpecs[%1] 必须为对象").arg(i);
                return false;
            }
            const QString id = specArr[i].toObject().value(QLatin1String("id")).toString().trimmed();
            if (id.isEmpty()) {
                error = tr("regionSpecs[%1].id 不能为空").arg(i);
                return false;
            }
            if (seenIds.contains(id)) {
                error = tr("regionSpecs 存在重复 id: %1").arg(id);
                return false;
            }
            seenIds.insert(id);
        }
    }
    return true;
}

bool CropImagePlugin::process(const ImageData& input, ImageData& output) {
    const QJsonObject params = currentParams();
    QString perr;
    if (!doValidateParams(params, perr)) {
        output = input;
        emit errorOccurred(perr);
        return false;
    }
    const QJsonArray rects = params["rectangles"].toArray();
    if (rects.isEmpty()) {
        output = input;
        emit errorOccurred(tr("未设置裁剪区域，请先在主视窗框选或添加至少一个裁剪矩形"));
        return false;
    }
    const bool outputFirst = params["outputFirstAsImage"].toBool();

#ifdef DEEPLUX_HAS_OPENCV
    cv::Mat src = input.toMat();
    if (src.empty()) {
        output = input;
        emit errorOccurred(tr("输入图像为空"));
        return false;
    }

    // 2.5D 栅格输入（TIFF 高度图）：零拷贝只读访问输入点云，避免整幅百万点云在裁剪前被深拷贝。
    // 图像与点云必须同裁同留，任何情况下都不把 "裁剪后的图像 + 未裁剪的整幅点云" 传给下游。
    const QString resolvedMode = params.contains(QLatin1String("mode")) ? params[QLatin1String("mode")].toString()
                                                                        : QString::fromLatin1(kModeAuto);
    const QString pointCloudKey = QString::fromLatin1(MeasurementKeys::PointCloud);
    const QVariant cloudVar = input.data(pointCloudKey);
    std::optional<PointCloudData> convertedCloud;
    const PointCloudData* cloud = nullptr;
    if (cloudVar.isValid()) {
        if (cloudVar.userType() == qMetaTypeId<PointCloudData>()) {
            cloud = static_cast<const PointCloudData*>(cloudVar.constData());
        } else if (cloudVar.canConvert<PointCloudData>()) {
            convertedCloud = cloudVar.value<PointCloudData>();
            cloud = &(*convertedCloud);
        }
    }
    if (!cloud && resolvedMode == QLatin1String(kMode3D)) {
        output = input;
        emit errorOccurred(tr("mode=3d 需要输入携带与图像一一对应的栅格点云（如 TIFF 高度图），"
                              "当前输入只有图像；请改用 auto 或 2d"));
        return false;
    }

    std::optional<MeasurementData::RasterGridFit> grid;
    bool cropCloud = false;
    if (cloud) {
        grid = MeasurementData::fitRasterGrid(*cloud, QSize(src.cols, src.rows));
        if (!grid &&
            (resolvedMode == QLatin1String(kMode3D) || (resolvedMode == QLatin1String(kModeAuto) && outputFirst))) {
            output = input;
            emit errorOccurred(tr("输入携带点云，但点云与图像不是一一对应的栅格（每个像素中心各有一个有效点），"
                                  "无法同步裁剪；如只需裁剪图像，请将 mode 设为 2d"));
            return false;
        }
        cropCloud = grid.has_value() && resolvedMode != QLatin1String(kMode2D);
        if (!cropCloud) {
            Logger::instance().warning(
                tr("图像裁剪: 输入点云未随裁剪输出（mode=%1，%2）")
                    .arg(resolvedMode, grid.has_value() ? tr("已按 2d 模式处理") : tr("点云与图像不是一一对应的栅格")),
                "CropImage");
        }
    }

    // 预解析全部旋转矩形的包含式包围盒（|ux|+|vx| 半宽；下界 floor、上界 ceil）
    std::vector<CropRectSpec> specs;
    specs.reserve(static_cast<size_t>(rects.size()));
    std::vector<size_t> validSpecIndices;
    validSpecIndices.reserve(static_cast<size_t>(rects.size()));
    for (int i = 0; i < rects.size(); ++i) {
        const QJsonArray r = rects[i].toArray();
        CropRectSpec spec;
        spec.cx = r[0].toDouble();
        spec.cy = r[1].toDouble();
        spec.l1 = r[2].toDouble();
        spec.l2 = r[3].toDouble();
        spec.deg = r[4].toDouble();
        const double theta = spec.deg * M_PI / 180.0;
        // 阶7 批4复核三轮（P1-3）：l1/l2 为半长——与冻结契约的旧版 HALCON
        // GenRectangle2 Length1/Length2 口径一致
        const double halfUx = std::abs(std::cos(theta)) * spec.l1;
        const double halfUy = std::abs(std::sin(theta)) * spec.l1;
        const double halfVx = std::abs(std::sin(theta)) * spec.l2;
        const double halfVy = std::abs(std::cos(theta)) * spec.l2;
        spec.x0 = qMax(0, static_cast<int>(std::floor(spec.cx - halfUx - halfVx)));
        spec.y0 = qMax(0, static_cast<int>(std::floor(spec.cy - halfUy - halfVy)));
        const int x1 = qMin(src.cols, static_cast<int>(std::ceil(spec.cx + halfUx + halfVx)));
        const int y1 = qMin(src.rows, static_cast<int>(std::ceil(spec.cy + halfUy + halfVy)));
        spec.w = x1 - spec.x0;
        spec.h = y1 - spec.y0;
        spec.valid = (spec.w > 0 && spec.h > 0);
        if (spec.valid) {
            validSpecIndices.push_back(static_cast<size_t>(i));
        }
        specs.push_back(spec);
    }

    if (validSpecIndices.empty()) {
        output = input;
        emit errorOccurred(tr("所有裁剪矩形与图像无交集（%1 个矩形全部无效）").arg(rects.size()));
        return false;
    }

    // 单遍遍历点云直接分流并预分配各有效裁剪框的子点云（省去 pointColumns/pointRows 辅助数组与多次遍历）
    std::vector<PointCloudData> croppedClouds;
    if (cropCloud && cloud && grid) {
        croppedClouds.resize(specs.size());
        for (size_t idx : validSpecIndices) {
            const CropRectSpec& spec = specs[idx];
            const size_t estimated =
                std::min(cloud->points.size(), static_cast<size_t>(spec.w) * static_cast<size_t>(spec.h));
            croppedClouds[idx].points.reserve(estimated);
        }
        const double originX = grid->originX;
        const double originY = grid->originY;
        const double invStepX = 1.0 / grid->stepX;
        const double invStepY = 1.0 / grid->stepY;
        const int gridCols = grid->columns;
        const int gridRows = grid->rows;
        if (validSpecIndices.size() == 1) {
            const size_t onlyIdx = validSpecIndices.front();
            const CropRectSpec& spec = specs[onlyIdx];
            const int x0 = spec.x0;
            const int x1 = spec.x0 + spec.w;
            const int y0 = spec.y0;
            const int y1 = spec.y0 + spec.h;
            auto& dstPoints = croppedClouds[onlyIdx].points;
            for (const Eigen::Vector3d& pt : cloud->points) {
                const double x = pt.x();
                const double y = pt.y();
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(pt.z()))
                    continue;
                const int col = static_cast<int>(std::round((x - originX) * invStepX));
                if (col < x0 || col >= x1 || col < 0 || col >= gridCols)
                    continue;
                const int row = static_cast<int>(std::round((y - originY) * invStepY));
                if (row < y0 || row >= y1 || row < 0 || row >= gridRows)
                    continue;
                dstPoints.push_back(pt);
            }
        } else {
            for (const Eigen::Vector3d& pt : cloud->points) {
                const double x = pt.x();
                const double y = pt.y();
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(pt.z()))
                    continue;
                const int col = static_cast<int>(std::round((x - originX) * invStepX));
                if (col < 0 || col >= gridCols)
                    continue;
                const int row = static_cast<int>(std::round((y - originY) * invStepY));
                if (row < 0 || row >= gridRows)
                    continue;
                for (size_t idx : validSpecIndices) {
                    const CropRectSpec& spec = specs[idx];
                    if (col >= spec.x0 && col < spec.x0 + spec.w && row >= spec.y0 && row < spec.y0 + spec.h) {
                        croppedClouds[idx].points.push_back(pt);
                    }
                }
            }
        }
    }

    QVariantList cropRows;
    cropRows.reserve(static_cast<int>(specs.size()));
    QVariantList regionImages;
    const QList<CropRegionSpec> regionSpecs = resolvedRegionSpecs(params);
    QList<QPair<QString, ImageData>> namedRegionOutputs;
    namedRegionOutputs.reserve(static_cast<int>(specs.size()));
    cv::Mat firstCrop;
    QPoint firstCropOrigin;
    QVariant firstCropCloudVariant;
    const bool inputHasProvenance = input.hasCoordinateProvenance();
    const ImageCoordinateProvenance inputProvenance =
        inputHasProvenance ? input.coordinateProvenance() : ImageCoordinateProvenance();

    int cropCount = 0;
    for (size_t i = 0; i < specs.size(); ++i) {
        const CropRectSpec& spec = specs[i];
        const CropRegionSpec& regionSpec = regionSpecs.at(static_cast<int>(i));
        QVariantMap row;
        row.insert(QStringLiteral("index"), static_cast<int>(i));
        row.insert(QStringLiteral("region_id"), regionSpec.id);
        row.insert(QStringLiteral("region_label"), regionSpec.label);
        row.insert(QStringLiteral("valid"), spec.valid);
        row.insert(QStringLiteral("center_x"), spec.cx);
        row.insert(QStringLiteral("center_y"), spec.cy);
        row.insert(QStringLiteral("length1"), spec.l1);
        row.insert(QStringLiteral("length2"), spec.l2);
        row.insert(QStringLiteral("angle_deg"), spec.deg);
        row.insert(QStringLiteral("crop_x"), spec.valid ? spec.x0 : 0);
        row.insert(QStringLiteral("crop_y"), spec.valid ? spec.y0 : 0);
        row.insert(QStringLiteral("crop_width"), spec.valid ? spec.w : 0);
        row.insert(QStringLiteral("crop_height"), spec.valid ? spec.h : 0);
        if (spec.valid) {
            const cv::Mat crop = src(cv::Rect(spec.x0, spec.y0, spec.w, spec.h)).clone();
            ImageData cropData(crop);
            cropData.setData(QStringLiteral("region_id"), regionSpec.id);
            cropData.setData(QStringLiteral("region_label"), regionSpec.label);
            if (inputHasProvenance) {
                ImageCoordinateProvenance provenance = inputProvenance;
                if (provenance.offsetLocalOrigin(QPointF(spec.x0, spec.y0)))
                    cropData.setCoordinateProvenance(provenance);
                else
                    cropData.invalidateCoordinateProvenance();
            } else {
                cropData.invalidateCoordinateProvenance();
            }
            QVariant subCloudVar;
            if (cropCloud && !croppedClouds[i].points.empty()) {
                // 隐式共享：子图与主输出共享同一份 move 构造后的子点云，避免深拷贝
                subCloudVar = MeasurementData::makePointCloudVariant(std::move(croppedClouds[i]));
                cropData.setData(pointCloudKey, subCloudVar);
            }
            if (firstCrop.empty()) {
                firstCrop = crop;
                firstCropOrigin = QPoint(spec.x0, spec.y0);
                firstCropCloudVariant = subCloudVar;
            }
            const QVariant cropVariant = QVariant::fromValue(cropData);
            namedRegionOutputs.append({QStringLiteral("region:%1").arg(regionSpec.id), cropData});
            regionImages.append(cropVariant);
            row.insert(QStringLiteral("image"), QVariant::fromValue(std::move(cropData)));
            ++cropCount;
        }
        cropRows.append(std::move(row));
    }

    // 旧版 IsOutputCropImage 对应物：为真时 image 端口输出首个有效裁剪图，
    // 供下游测量模块直接消费；否则原样透传输入。
    // 主输出换成子图时直接以 firstCrop 构造，避免先整幅深拷贝输入点云再 removeData 删除。
    if (outputFirst) {
        output = ImageData(firstCrop);
        output.setTimestamp(input.timestamp());
        if (inputHasProvenance) {
            ImageCoordinateProvenance provenance = inputProvenance;
            if (provenance.offsetLocalOrigin(QPointF(firstCropOrigin.x(), firstCropOrigin.y())))
                output.setCoordinateProvenance(provenance);
            else
                output.invalidateCoordinateProvenance();
        } else {
            output.invalidateCoordinateProvenance();
        }
        const QMap<QString, QVariant> meta = input.allData();
        for (auto it = meta.constBegin(); it != meta.constEnd(); ++it) {
            if (it.key() != pointCloudKey) {
                output.setData(it.key(), it.value());
            }
        }
        if (cropCloud && firstCropCloudVariant.isValid()) {
            output.setData(pointCloudKey, firstCropCloudVariant);
        }
    } else {
        output = input;
    }
    output.setData("crop_count", static_cast<double>(cropCount));
    output.setData("crop_images", cropRows);
    output.setData("regions", regionImages);
    output.setData("crop_mode", cropCloud ? QStringLiteral("3d") : QStringLiteral("2d"));
    for (const auto& entry : namedRegionOutputs) {
        output.setData(entry.first, QVariant::fromValue(entry.second));
    }
    Logger::instance().debug(QString("图像裁剪: %1/%2 个矩形有效，首裁剪 %3x%4")
                                 .arg(cropCount)
                                 .arg(rects.size())
                                 .arg(firstCrop.cols)
                                 .arg(firstCrop.rows),
                             "CropImage");
    return true;
#else
    output = input;
    Q_UNUSED(rects);
    Q_UNUSED(outputFirst);
    emit errorOccurred(tr("CropImage 需要 OpenCV 支持"));
    return false;
#endif
}

// 阶7 批4复核（P1-2）：rectangles 为数组参数，独立配置页提供整表 JSON 编辑
// （MeasurementInput 先例，加入高级配置名单）。合法写入走 validateParams+setParams
// （批1结论：配置页不得绕过验证）；非法编辑把非法状态写入草稿（setParam 直写），
// 由外层"确定"的统一校验阻止关闭（复核三轮 P1-2）。
// 阶7 批4复核四轮（P1）：窗口说明/表单标签/占位文本必须明示 l1/l2 为半长
// （HALCON Length1/Length2 口径），否则用户按整边长输入会得到两倍尺寸裁剪。
// 检查器参数区另有逐项直接编辑与主视窗框选入口；本页适合整表粘贴与批量修改。
QWidget* CropImagePlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    auto* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);
    layout->addWidget(
        new QLabel(tr("旋转矩形批量裁剪——矩形数组 [[cx,cy,半长1,半长2,deg],...]（cx/cy 为当前输入图像局部像素中心；"
                      "半长1/2 为像素；deg 为度；1..%1 个）\n"
                      "半长1/半长2 为 HALCON Length1/Length2 口径：整边长 = 2×半长")
                       .arg(kMaxRects),
                   widget));

    auto* form = new QFormLayout();
    auto* rectsEdit = new QLineEdit(widget);
    rectsEdit->setObjectName(QStringLiteral("CropImageRectanglesEdit"));
    rectsEdit->setText(
        QString::fromUtf8(QJsonDocument(m_params["rectangles"].toArray()).toJson(QJsonDocument::Compact)));
    rectsEdit->setPlaceholderText(QStringLiteral("[[cx,cy,半长1,半长2,deg],...] 如 [[320,240,100,50,0]]"));
    form->addRow(tr("矩形数组（输入图像局部像素，半长为像素）"), rectsEdit);

    auto* modeCombo = new QComboBox(widget);
    modeCombo->setObjectName(QStringLiteral("CropImageModeCombo"));
    modeCombo->addItem(tr("自动（按输入切换 2D/3D）"), QString::fromLatin1(kModeAuto));
    modeCombo->addItem(tr("2D（只裁剪图像）"), QString::fromLatin1(kMode2D));
    modeCombo->addItem(tr("3D（图像与栅格点云同步裁剪）"), QString::fromLatin1(kMode3D));
    modeCombo->setCurrentIndex(qMax(0, modeCombo->findData(m_params["mode"].toString(kModeAuto))));
    form->addRow(tr("点云模式"), modeCombo);

    auto* firstCheck = new QCheckBox(tr("image 端口输出首个裁剪图"), widget);
    firstCheck->setObjectName(QStringLiteral("CropImageOutputFirstCheck"));
    firstCheck->setChecked(m_params["outputFirstAsImage"].toBool(true));
    form->addRow(QString(), firstCheck);
    layout->addLayout(form);

    auto* status = new QLabel(widget);
    status->setObjectName(QStringLiteral("CropImageConfigStatus"));
    status->setWordWrap(true);
    layout->addWidget(status);
    layout->addStretch();

    QPointer<CropImagePlugin> pluginPtr(this);
    const auto apply = [pluginPtr, rectsEdit, modeCombo, firstCheck, status]() {
        if (!pluginPtr) {
            return;
        }
        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(rectsEdit->text().toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !doc.isArray()) {
            status->setText(tr("JSON 解析失败：%1").arg(parseError.errorString()));
            // 阶7 批4复核三轮（P1-2）：非法编辑状态写入草稿（setParam 直写不验证），
            // 使外层"确定"的统一校验（validateParams(draft->currentParams())）阻止
            // 关闭弹窗——用户的错误输入不被静默丢弃
            pluginPtr->setParam(QStringLiteral("rectangles"), rectsEdit->text());
            return;
        }
        QJsonObject merged = pluginPtr->currentParams();
        merged["rectangles"] = doc.array();
        merged["outputFirstAsImage"] = firstCheck->isChecked();
        merged["mode"] = modeCombo->currentData().toString();
        // setParams 为 void（内部验证合并、非法拒绝并保留旧值），先经 validateParams
        // 取得可读错误再写入
        QString verr;
        if (!pluginPtr->validateParams(merged, verr)) {
            status->setText(verr.isEmpty() ? tr("参数非法") : verr);
            // 语义非法数组同样写入草稿，交由外层"确定"校验阻止关闭
            pluginPtr->setParam(QStringLiteral("rectangles"), doc.array().toVariantList());
            pluginPtr->setParam(QStringLiteral("outputFirstAsImage"), firstCheck->isChecked());
            pluginPtr->setParam(QStringLiteral("mode"), modeCombo->currentData().toString());
            return;
        }
        pluginPtr->setParams(merged);
        status->setText(tr("已应用 %1 个矩形").arg(doc.array().size()));
    };
    connect(rectsEdit, &QLineEdit::textChanged, widget, apply);
    connect(modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), widget, [apply](int) { apply(); });
    connect(firstCheck, &QCheckBox::toggled, widget, apply);
    return widget;
}

IModule* CropImagePlugin::cloneImpl() const {
    CropImagePlugin* clone = new CropImagePlugin();
    clone->setParams(currentParams());
    return clone;
}

} // namespace DeepLux
