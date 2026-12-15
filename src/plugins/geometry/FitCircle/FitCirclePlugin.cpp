#include "FitCirclePlugin.h"

#include "common/Logger.h"
#include "core/deeplux/DataContract.h"

#include <QDoubleSpinBox>
#include <QLabel>
#include <QVBoxLayout>
#include <cmath>
#include <random>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

FitCirclePlugin::FitCirclePlugin(QObject* parent) : ModuleBase(parent) {
    m_defaultParams = QJsonObject{{"threshold", 2.0}, {"iterations", 100}, {"minRadius", 1.0}, {"maxRadius", 1000.0}};
    m_params = m_defaultParams;
}

FitCirclePlugin::~FitCirclePlugin() {}

bool FitCirclePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "FitCirclePlugin initialized";
    return true;
}

void FitCirclePlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    m_pointsMat.release();
#endif
    ModuleBase::shutdown();
}

bool FitCirclePlugin::process(const ImageData& input, ImageData& output) {
    output = input;
    const bool imageCoordinateFrame =
        input.data(QStringLiteral("coordinate_frame")).toString() == QStringLiteral("ImageLocalPixel");
    if (!imageCoordinateFrame)
        output.removeData(QStringLiteral("circle"));

    // 阶段 3: 从 currentParams() 读取参数到局部变量
    QJsonObject params = currentParams();
    const double threshold = params["threshold"].toDouble(2.0);
    const int iterations = params["iterations"].toInt(100);
    const double minRadius = params["minRadius"].toDouble(1.0);
    const double maxRadius = params["maxRadius"].toDouble(1000.0);

    // 获取输入点集
    QVariant pointsVar = input.data("fit_points");
    if (!pointsVar.isValid()) {
        emit errorOccurred(tr("未提供拟合点集，请先使用ROI或特征点提取模块"));
        return false;
    }

    QVector<QPointF> points;
    if (pointsVar.canConvert<QVector<QPointF>>()) {
        points = pointsVar.value<QVector<QPointF>>();
    } else {
        QList<QVariant> pointsList = pointsVar.toList();
        for (const QVariant& v : pointsList) {
            QPointF p = v.toPointF();
            points.append(p);
        }
    }

    if (points.size() < 3) {
        emit errorOccurred(tr("拟合点数量不足，至少需要3个点"));
        return false;
    }

    double centerX, centerY, radius;
    bool success = fitCircleRANSAC(points, centerX, centerY, radius, threshold, iterations, minRadius, maxRadius);

    if (!success) {
        emit errorOccurred(tr("圆拟合失败"));
        return false;
    }

    m_resultCenterX = centerX;
    m_resultCenterY = centerY;
    m_resultRadius = radius;

    // 计算拟合误差
    double totalError = 0.0;
    for (const QPointF& p : points) {
        double dist = sqrt(pow(p.x() - centerX, 2) + pow(p.y() - centerY, 2));
        totalError += fabs(dist - radius);
    }
    m_resultError = totalError / points.size();

    // 设置输出数据
    output.setData("circle_center_x", m_resultCenterX);
    output.setData("circle_center_y", m_resultCenterY);
    output.setData("circle_radius", m_resultRadius);
    output.setData("circle_error", m_resultError);
    if (imageCoordinateFrame) {
        Circle2D circle;
        circle.centerX = m_resultCenterX;
        circle.centerY = m_resultCenterY;
        circle.radius = m_resultRadius;
        output.setData(QStringLiteral("circle"), QVariant::fromValue(circle));
    }

    QString result = QString("圆: 中心(%1, %2), 半径=%3, 误差=%4")
                         .arg(m_resultCenterX, 0, 'f', 2)
                         .arg(m_resultCenterY, 0, 'f', 2)
                         .arg(m_resultRadius, 0, 'f', 2)
                         .arg(m_resultError, 0, 'f', 3);
    Logger::instance().debug(result, "FitCircle");

    return true;
}

bool FitCirclePlugin::fitCircleRANSAC(const QVector<QPointF>& points, double& centerX, double& centerY, double& radius,
                                      double threshold, int iterations, double minRadius, double maxRadius) {
#ifdef DEEPLUX_HAS_OPENCV
    if (points.size() < 3) {
        return false;
    }

    auto fitAlgebraic = [](const QVector<QPointF>& fitPoints, double& fittedCenterX, double& fittedCenterY,
                           double& fittedRadius) {
        if (fitPoints.size() < 3) {
            return false;
        }
        double sumX = 0.0;
        double sumY = 0.0;
        for (const QPointF& p : fitPoints) {
            sumX += p.x();
            sumY += p.y();
        }
        const double n = static_cast<double>(fitPoints.size());
        const double mx = sumX / n;
        const double my = sumY / n;

        double sxx = 0.0, sxy = 0.0, sx1 = 0.0;
        double syy = 0.0, sy1 = 0.0;
        double sxb = 0.0, syb = 0.0, sb1 = 0.0;
        for (const QPointF& p : fitPoints) {
            const double x = p.x() - mx;
            const double y = p.y() - my;
            const double b = x * x + y * y;
            sxx += x * x;
            sxy += x * y;
            sx1 += x;
            syy += y * y;
            sy1 += y;
            sxb += x * b;
            syb += y * b;
            sb1 += b;
        }

        const cv::Matx33d atA(sxx, sxy, sx1, sxy, syy, sy1, sx1, sy1, n);
        const cv::Vec3d atB(sxb, syb, sb1);
        cv::Mat C;
        if (!cv::solve(cv::Mat(atA), cv::Mat(atB), C, cv::DECOMP_SVD)) {
            return false;
        }
        const double localCx = C.at<double>(0, 0) * 0.5;
        const double localCy = C.at<double>(1, 0) * 0.5;
        const double radiusSquared = localCx * localCx + localCy * localCy + C.at<double>(2, 0);
        if (radiusSquared <= 0.0) {
            return false;
        }
        fittedCenterX = localCx + mx;
        fittedCenterY = localCy + my;
        fittedRadius = std::sqrt(radiusSquared);
        return std::isfinite(fittedRadius);
    };

    int bestCount = 0;
    double bestCx = 0.0;
    double bestCy = 0.0;
    double bestR = 0.0;
    std::mt19937 random(0xC1AC1Eu);
    std::uniform_int_distribution<int> pick(0, points.size() - 1);
    for (int attempt = 0; attempt < iterations; ++attempt) {
        const QPointF first = points[pick(random)];
        const QPointF second = points[pick(random)];
        const QPointF third = points[pick(random)];
        const double determinant = 2.0 * (first.x() * (second.y() - third.y()) + second.x() * (third.y() - first.y()) +
                                          third.x() * (first.y() - second.y()));
        if (std::abs(determinant) < 1e-9) {
            continue;
        }

        const double firstSquared = first.x() * first.x() + first.y() * first.y();
        const double secondSquared = second.x() * second.x() + second.y() * second.y();
        const double thirdSquared = third.x() * third.x() + third.y() * third.y();
        const double candidateCenterX =
            (firstSquared * (second.y() - third.y()) + secondSquared * (third.y() - first.y()) +
             thirdSquared * (first.y() - second.y())) /
            determinant;
        const double candidateCenterY =
            (firstSquared * (third.x() - second.x()) + secondSquared * (first.x() - third.x()) +
             thirdSquared * (second.x() - first.x())) /
            determinant;
        const double candidateRadius = std::hypot(first.x() - candidateCenterX, first.y() - candidateCenterY);
        if (!std::isfinite(candidateRadius)) {
            continue;
        }

        const double minR = std::max(0.0, candidateRadius - threshold);
        const double maxR = candidateRadius + threshold;
        const double minR2 = minR * minR;
        const double maxR2 = maxR * maxR;
        int inlierCount = 0;
        for (const QPointF& point : points) {
            const double dx = point.x() - candidateCenterX;
            const double dy = point.y() - candidateCenterY;
            const double d2 = dx * dx + dy * dy;
            if (d2 >= minR2 && d2 <= maxR2) {
                ++inlierCount;
            }
        }
        if (inlierCount > bestCount) {
            bestCount = inlierCount;
            bestCx = candidateCenterX;
            bestCy = candidateCenterY;
            bestR = candidateRadius;
        }
    }
    if (bestCount < 3) {
        return false;
    }
    QVector<QPointF> bestInliers;
    bestInliers.reserve(bestCount);
    const double minR = std::max(0.0, bestR - threshold);
    const double maxR = bestR + threshold;
    const double minR2 = minR * minR;
    const double maxR2 = maxR * maxR;
    for (const QPointF& point : points) {
        const double dx = point.x() - bestCx;
        const double dy = point.y() - bestCy;
        const double d2 = dx * dx + dy * dy;
        if (d2 >= minR2 && d2 <= maxR2) {
            bestInliers.append(point);
        }
    }
    if (bestInliers.size() < 3 || !fitAlgebraic(bestInliers, centerX, centerY, radius)) {
        return false;
    }

    if (radius < minRadius || radius > maxRadius) {
        return false;
    }
    return true;
#else
    Q_UNUSED(points);
    Q_UNUSED(centerX);
    Q_UNUSED(centerY);
    Q_UNUSED(radius);
    Q_UNUSED(threshold);
    Q_UNUSED(iterations);
    Q_UNUSED(minRadius);
    Q_UNUSED(maxRadius);
    return false;
#endif
}

bool FitCirclePlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    error.clear();

    if (params["threshold"].toDouble() <= 0.0) {
        error = tr("阈值必须大于0");
        return false;
    }

    if (params["iterations"].toInt() <= 0) {
        error = tr("迭代次数必须大于0");
        return false;
    }

    const double minRadius = params["minRadius"].toDouble();
    const double maxRadius = params["maxRadius"].toDouble();
    if (minRadius <= 0.0) {
        error = tr("最小半径必须大于0");
        return false;
    }

    if (maxRadius <= minRadius) {
        error = tr("最大半径必须大于最小半径");
        return false;
    }

    return true;
}

QWidget* FitCirclePlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(widget);

    layout->addWidget(new QLabel(tr("最小半径:")));
    QDoubleSpinBox* minRadiusSpin = new QDoubleSpinBox();
    minRadiusSpin->setRange(1.0, 5000.0);
    minRadiusSpin->setValue(m_params["minRadius"].toDouble());
    minRadiusSpin->setSingleStep(1.0);
    layout->addWidget(minRadiusSpin);

    layout->addWidget(new QLabel(tr("最大半径:")));
    QDoubleSpinBox* maxRadiusSpin = new QDoubleSpinBox();
    maxRadiusSpin->setRange(1.0, 10000.0);
    maxRadiusSpin->setValue(m_params["maxRadius"].toDouble());
    maxRadiusSpin->setSingleStep(1.0);
    layout->addWidget(maxRadiusSpin);

    layout->addWidget(new QLabel(tr("迭代次数:")));
    QDoubleSpinBox* iterSpin = new QDoubleSpinBox();
    iterSpin->setRange(10, 1000);
    iterSpin->setValue(m_params["iterations"].toDouble());
    iterSpin->setSingleStep(10);
    layout->addWidget(iterSpin);

    layout->addStretch();

    connect(minRadiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { m_params["minRadius"] = value; });

    connect(maxRadiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { m_params["maxRadius"] = value; });

    connect(iterSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { m_params["iterations"] = value; });

    return widget;
}

IModule* FitCirclePlugin::cloneImpl() const {
    FitCirclePlugin* clone = new FitCirclePlugin();
    clone->setParams(currentParams());
    return clone;
}

} // namespace DeepLux
