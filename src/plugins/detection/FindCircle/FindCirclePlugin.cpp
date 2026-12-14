#include "FindCirclePlugin.h"

#include "common/Logger.h"
#include "core/display/DisplayData.h"

#include <QDoubleSpinBox>
#include <QLabel>
#include <QVBoxLayout>
#include <cmath>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

FindCirclePlugin::FindCirclePlugin(QObject* parent) : ModuleBase(parent) {
    m_defaultParams = QJsonObject{{"minRadius", 10.0}, {"maxRadius", 500.0}, {"param1", 50.0}, {"param2", 30.0}};
    m_params = m_defaultParams;
}

FindCirclePlugin::~FindCirclePlugin() {}

bool FindCirclePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "FindCirclePlugin initialized";
    return true;
}

void FindCirclePlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    m_gray.release();
#endif
    ModuleBase::shutdown();
}

bool FindCirclePlugin::process(const ImageData& input, ImageData& output) {
    output = input;

#ifdef DEEPLUX_HAS_OPENCV
    // 获取图像
    cv::Mat mat;
    if (input.hasMat()) {
        mat = input.toMat();
    } else {
        mat = qImageToMat(input.toQImage());
    }

    if (mat.empty()) {
        emit errorOccurred(tr("输入图像无效"));
        return false;
    }

    QJsonObject params = currentParams();
    m_minRadius = params.value("minRadius").toDouble(m_minRadius);
    m_maxRadius = params.value("maxRadius").toDouble(m_maxRadius);
    m_param1 = params.value("param1").toDouble(m_param1);
    m_param2 = params.value("param2").toDouble(m_param2);

    // 转换为 8-bit 灰度图（单通道先 clone，避免原地 GaussianBlur 篡改调用方共享像素缓冲）
    cv::Mat mat8;
    if (mat.depth() == CV_8U) {
        mat8 = mat;
    } else {
        cv::normalize(mat, mat8, 0, 255, cv::NORM_MINMAX, CV_8UC(mat.channels()));
    }
    if (mat8.channels() == 3) {
        cvtColor(mat8, m_gray, cv::COLOR_BGR2GRAY);
    } else if (mat8.channels() == 4) {
        cvtColor(mat8, m_gray, cv::COLOR_BGRA2GRAY);
    } else if (mat8.channels() == 1) {
        m_gray = mat8.clone();
    } else {
        emit errorOccurred(tr("不支持的图像通道数：%1").arg(mat8.channels()));
        return false;
    }

    // 应用高斯模糊减少噪声
    GaussianBlur(m_gray, m_gray, cv::Size(9, 9), 2, 2);

    double centerX, centerY, radius;
    bool success = findCircleHough(m_gray, centerX, centerY, radius);

    if (!success) {
        emit errorOccurred(tr("未检测到圆"));
        return false;
    }

    m_resultCenterX = centerX;
    m_resultCenterY = centerY;
    m_resultRadius = radius;
    m_resultScore = 1.0; // Hough变换返回的是最佳圆的得分

    // 设置输出数据
    cv::Mat resultMat;
    if (mat.channels() == 1) {
        cv::cvtColor(mat, resultMat, cv::COLOR_GRAY2BGR);
    } else {
        resultMat = mat.clone();
    }
    cv::Point center(static_cast<int>(std::round(m_resultCenterX)), static_cast<int>(std::round(m_resultCenterY)));
    cv::circle(resultMat, center, static_cast<int>(std::round(m_resultRadius)), cv::Scalar(0, 0, 255), 2, cv::LINE_AA);
    cv::drawMarker(resultMat, center, cv::Scalar(0, 255, 255), cv::MARKER_CROSS, 32, 1, cv::LINE_AA);
    output.setMat(resultMat);
    output.setData("circle_center_x", m_resultCenterX);
    output.setData("circle_center_y", m_resultCenterY);
    output.setData("circle_radius", m_resultRadius);
    output.setData("circle_score", m_resultScore);

    // 步4: 端口式强类型输出 Circle2D
    Circle2D circle;
    circle.centerX = m_resultCenterX;
    circle.centerY = m_resultCenterY;
    circle.radius = m_resultRadius;
    circle.score = m_resultScore;
    output.setData("circle", QVariant::fromValue(circle));

    QString result =
        QString("圆: 中心(%1, %2), 半径=%3").arg(centerX, 0, 'f', 1).arg(centerY, 0, 'f', 1).arg(radius, 0, 'f', 1);
    Logger::instance().debug(result, "FindCircle");

    return true;
#else
    Q_UNUSED(input);
    emit errorOccurred(tr("OpenCV未启用"));
    return false;
#endif
}

bool FindCirclePlugin::findCircleHough(const cv::Mat& gray, double& centerX, double& centerY, double& radius) {
#ifdef DEEPLUX_HAS_OPENCV
    std::vector<cv::Vec3f> circles;

    // Hough圆变换（minDist 至少为 1.0，避免小图 rows < 8 触发 OpenCV 异常）
    const double minDist = qMax(1.0, static_cast<double>(gray.rows) / 8.0);
    cv::HoughCircles(gray, circles, cv::HOUGH_GRADIENT, 1, minDist,
                     m_param1,                       // Canny高阈值
                     m_param2,                       // 累加器阈值
                     static_cast<int>(m_minRadius),  // 最小半径
                     static_cast<int>(m_maxRadius)); // 最大半径

    if (circles.empty()) {
        return false;
    }

    // 选择最佳的圆
    const cv::Vec3f& bestCircle = circles[0];
    centerX = bestCircle[0];
    centerY = bestCircle[1];
    radius = bestCircle[2];

    return true;
#else
    Q_UNUSED(gray);
    Q_UNUSED(centerX);
    Q_UNUSED(centerY);
    Q_UNUSED(radius);
    return false;
#endif
}

bool FindCirclePlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    double minR = params["minRadius"].toDouble();
    double maxR = params["maxRadius"].toDouble();

    if (minR <= 0) {
        error = tr("最小半径必须大于0");
        return false;
    }

    if (maxR <= minR) {
        error = tr("最大半径必须大于最小半径");
        return false;
    }

    return true;
}

QWidget* FindCirclePlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(widget);

    layout->addWidget(new QLabel(tr("最小半径 (像素):")));
    QDoubleSpinBox* minRadiusSpin = new QDoubleSpinBox();
    minRadiusSpin->setRange(1.0, 1000.0);
    minRadiusSpin->setValue(m_params["minRadius"].toDouble());
    minRadiusSpin->setSingleStep(1.0);
    layout->addWidget(minRadiusSpin);

    layout->addWidget(new QLabel(tr("最大半径 (像素):")));
    QDoubleSpinBox* maxRadiusSpin = new QDoubleSpinBox();
    maxRadiusSpin->setRange(1.0, 2000.0);
    maxRadiusSpin->setValue(m_params["maxRadius"].toDouble());
    maxRadiusSpin->setSingleStep(1.0);
    layout->addWidget(maxRadiusSpin);

    layout->addWidget(new QLabel(tr("边缘阈值 (Canny):")));
    QDoubleSpinBox* param1Spin = new QDoubleSpinBox();
    param1Spin->setRange(1.0, 200.0);
    param1Spin->setValue(m_params["param1"].toDouble());
    param1Spin->setSingleStep(5.0);
    layout->addWidget(param1Spin);

    layout->addWidget(new QLabel(tr("累加器阈值:")));
    QDoubleSpinBox* param2Spin = new QDoubleSpinBox();
    param2Spin->setRange(1.0, 200.0);
    param2Spin->setValue(m_params["param2"].toDouble());
    param2Spin->setSingleStep(1.0);
    layout->addWidget(param2Spin);

    layout->addStretch();

    connect(minRadiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { setParam("minRadius", value); });

    connect(maxRadiusSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { setParam("maxRadius", value); });

    connect(param1Spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { setParam("param1", value); });

    connect(param2Spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { setParam("param2", value); });

    return widget;
}

IModule* FindCirclePlugin::cloneImpl() const {
    FindCirclePlugin* clone = new FindCirclePlugin();
    return clone;
}

} // namespace DeepLux
