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
#include <QPoint>
#include <QPointer>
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

// 取裁剪框 [x0,x0+w) × [y0,y0+h) 内的栅格点；世界坐标原样保留，图像原点偏移由
// 坐标溯源表达，下游（如平面拟合）得到的仍是同一世界坐标系下的结果。
PointCloudData rasterPointsInCrop(const PointCloudData& cloud, const std::vector<int>& pointColumns,
                                  const std::vector<int>& pointRows, int x0, int y0, int w, int h) {
    PointCloudData subCloud;
    for (size_t i = 0; i < cloud.points.size(); ++i) {
        const int column = pointColumns[i];
        const int row = pointRows[i];
        if (column >= x0 && column < x0 + w && row >= y0 && row < y0 + h) {
            subCloud.points.push_back(cloud.points[i]);
        }
    }
    return subCloud;
}
} // namespace

CropImagePlugin::CropImagePlugin(QObject* parent) : ModuleBase(parent) {
    QJsonArray rects;
    rects.append(QJsonArray{320.0, 240.0, 100.0, 100.0, 0.0}); // [[cx,cy,l1,l2,deg]]（单层嵌套）
    m_defaultParams = QJsonObject{{"rectangles", rects}, {"outputFirstAsImage", true}, {"mode", kModeAuto}};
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
    if (rects.isEmpty() || rects.size() > kMaxRects) {
        error = tr("rectangles 数量必须为[1,%1]").arg(kMaxRects);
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
    return true;
}

bool CropImagePlugin::process(const ImageData& input, ImageData& output) {
    output = input;
    const QJsonObject params = currentParams();
    QString perr;
    if (!doValidateParams(params, perr)) {
        emit errorOccurred(perr);
        return false;
    }
    const QJsonArray rects = params["rectangles"].toArray();
    const bool outputFirst = params["outputFirstAsImage"].toBool();

#ifdef DEEPLUX_HAS_OPENCV
    cv::Mat src = input.toMat();
    if (src.empty()) {
        emit errorOccurred(tr("输入图像为空"));
        return false;
    }

    // 逐旋转矩形：解析包围盒（|ux|+|vx| 半宽）→ 四舍五入半开区间 → 与图像求交
    QVariantList cropRows;
    cv::Mat firstCrop;
    QPoint firstCropOrigin;
    PointCloudData firstCropCloud;
    bool cropCloud = false;
    std::vector<int> pointColumns;
    std::vector<int> pointRows;

    // 2.5D 栅格输入（TIFF 高度图）：图像与点云必须同裁同留，任何情况下都不把
    // "裁剪后的图像 + 未裁剪的整幅点云" 传给下游。
    const QString resolvedMode = params.contains(QLatin1String("mode")) ? params[QLatin1String("mode")].toString()
                                                                        : QString::fromLatin1(kModeAuto);
    const std::optional<PointCloudData> cloud = MeasurementData::pointCloud(input, nullptr);
    if (!cloud && resolvedMode == QLatin1String(kMode3D)) {
        emit errorOccurred(tr("mode=3d 需要输入携带与图像一一对应的栅格点云（如 TIFF 高度图），"
                              "当前输入只有图像；请改用 auto 或 2d"));
        return false;
    }
    if (cloud) {
        const std::optional<MeasurementData::RasterGridFit> grid =
            MeasurementData::fitRasterGrid(*cloud, QSize(src.cols, src.rows));
        if (!grid &&
            (resolvedMode == QLatin1String(kMode3D) || (resolvedMode == QLatin1String(kModeAuto) && outputFirst))) {
            emit errorOccurred(tr("输入携带点云，但点云与图像不是一一对应的栅格（每个像素中心各有一个有效点），"
                                  "无法同步裁剪；如只需裁剪图像，请将 mode 设为 2d"));
            return false;
        }
        cropCloud = grid.has_value() && resolvedMode != QLatin1String(kMode2D);
        if (cropCloud) {
            pointColumns.assign(cloud->points.size(), -1);
            pointRows.assign(cloud->points.size(), -1);
            for (size_t i = 0; i < cloud->points.size(); ++i) {
                grid->index(cloud->points[i].x(), cloud->points[i].y(), &pointColumns[i], &pointRows[i]);
            }
        } else {
            Logger::instance().warning(
                tr("图像裁剪: 输入点云未随裁剪输出（mode=%1，%2）")
                    .arg(resolvedMode, grid.has_value() ? tr("已按 2d 模式处理") : tr("点云与图像不是一一对应的栅格")),
                "CropImage");
        }
    }

    int cropCount = 0;
    for (int i = 0; i < rects.size(); ++i) {
        const QJsonArray r = rects[i].toArray();
        const double cx = r[0].toDouble();
        const double cy = r[1].toDouble();
        const double l1 = r[2].toDouble();
        const double l2 = r[3].toDouble();
        const double deg = r[4].toDouble();
        const double theta = deg * M_PI / 180.0;
        // 阶7 批4复核三轮（P1-3）：l1/l2 为半长——与冻结契约的旧版 HALCON
        // GenRectangle2 Length1/Length2 口径一致（旧仓库 Yolo 即 Length1=Width/2
        // 直接传入），不再除以二把输入误解为整边长
        const double halfUx = std::abs(std::cos(theta)) * l1;
        const double halfUy = std::abs(std::sin(theta)) * l1;
        const double halfVx = std::abs(std::sin(theta)) * l2;
        const double halfVy = std::abs(std::cos(theta)) * l2;
        // 阶7 批4复核（P1-3）：包含式包围盒——下界 floor、上界 ceil。qRound 会把
        // 分数边界向内舍入（遗漏边缘像素），小尺寸/分数中心矩形甚至得到零宽零高
        const int x0 = qMax(0, static_cast<int>(std::floor(cx - halfUx - halfVx)));
        const int y0 = qMax(0, static_cast<int>(std::floor(cy - halfUy - halfVy)));
        const int x1 = qMin(src.cols, static_cast<int>(std::ceil(cx + halfUx + halfVx)));
        const int y1 = qMin(src.rows, static_cast<int>(std::ceil(cy + halfUy + halfVy)));
        const int w = x1 - x0;
        const int h = y1 - y0;
        const bool valid = (w > 0 && h > 0);

        QVariantMap row;
        row.insert(QStringLiteral("index"), i);
        row.insert(QStringLiteral("valid"), valid);
        row.insert(QStringLiteral("center_x"), cx);
        row.insert(QStringLiteral("center_y"), cy);
        row.insert(QStringLiteral("length1"), l1);
        row.insert(QStringLiteral("length2"), l2);
        row.insert(QStringLiteral("angle_deg"), deg);
        row.insert(QStringLiteral("crop_x"), valid ? x0 : 0);
        row.insert(QStringLiteral("crop_y"), valid ? y0 : 0);
        row.insert(QStringLiteral("crop_width"), valid ? w : 0);
        row.insert(QStringLiteral("crop_height"), valid ? h : 0);
        if (valid) {
            const cv::Mat crop = src(cv::Rect(x0, y0, w, h)).clone();
            ImageData cropData(crop);
            if (input.hasCoordinateProvenance()) {
                ImageCoordinateProvenance provenance = input.coordinateProvenance();
                if (provenance.offsetLocalOrigin(QPointF(x0, y0)))
                    cropData.setCoordinateProvenance(provenance);
                else
                    cropData.invalidateCoordinateProvenance();
            } else {
                cropData.invalidateCoordinateProvenance();
            }
            if (cropCloud) {
                const PointCloudData subCloud = rasterPointsInCrop(*cloud, pointColumns, pointRows, x0, y0, w, h);
                if (!subCloud.points.empty())
                    MeasurementData::setPointCloud(cropData, subCloud);
                if (firstCrop.empty())
                    firstCropCloud = subCloud;
            }
            if (firstCrop.empty()) {
                firstCrop = crop;
                firstCropOrigin = QPoint(x0, y0);
            }
            row.insert(QStringLiteral("image"), QVariant::fromValue(cropData));
            ++cropCount;
        }
        cropRows.append(row);
    }
    if (cropCount == 0) {
        emit errorOccurred(tr("所有裁剪矩形与图像无交集（%1 个矩形全部无效）").arg(rects.size()));
        return false;
    }

    // 旧版 IsOutputCropImage 对应物：为真时 image 端口输出首个有效裁剪图，
    // 供下游测量模块直接消费；否则原样透传输入。
    // 主输出换成子图后，输入的整幅点云随之作废：3D 模式换上同一裁剪框内的点云，
    // 否则不携带点云（下游不会拿到与图像范围不符的点云）。
    if (outputFirst) {
        output.setMat(firstCrop);
        output.offsetCoordinateOrigin(firstCropOrigin.x(), firstCropOrigin.y());
        output.removeData(QString::fromLatin1(MeasurementKeys::PointCloud));
        if (cropCloud && !firstCropCloud.points.empty())
            MeasurementData::setPointCloud(output, firstCropCloud);
    }
    output.setData("crop_count", static_cast<double>(cropCount));
    output.setData("crop_images", cropRows);
    output.setData("crop_mode", cropCloud ? QStringLiteral("3d") : QStringLiteral("2d"));
    // 裁剪不改变物理尺度；透传上游点云尺度，避免下游几何模块退回默认 1.0
    // 而与点云坐标系错位（裁剪子图的原点偏移由 provenance 单独表达）。
    for (const char* scaleKey : {"point_scale_x", "point_scale_y", "point_scale_z"}) {
        if (input.hasData(QLatin1String(scaleKey)))
            output.setData(QLatin1String(scaleKey), input.data(QLatin1String(scaleKey)));
    }
    Logger::instance().debug(QString("图像裁剪: %1/%2 个矩形有效，首裁剪 %3x%4")
                                 .arg(cropCount)
                                 .arg(rects.size())
                                 .arg(firstCrop.cols)
                                 .arg(firstCrop.rows),
                             "CropImage");
    return true;
#else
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
