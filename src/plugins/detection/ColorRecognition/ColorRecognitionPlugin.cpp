#include "ColorRecognitionPlugin.h"

#include "common/Logger.h"

#include <QComboBox>
#include <QLabel>
#include <QSet>
#include <QVBoxLayout>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

ColorRecognitionPlugin::ColorRecognitionPlugin(QObject* parent) : ModuleBase(parent) {
    m_defaultParams = QJsonObject{{"targetColor", "红色"}};
    m_params = m_defaultParams;
}

ColorRecognitionPlugin::~ColorRecognitionPlugin() {}

bool ColorRecognitionPlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "ColorRecognitionPlugin initialized";
    return true;
}

void ColorRecognitionPlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    m_resultMat.release();
    m_mask.release();
#endif
    ModuleBase::shutdown();
}

bool ColorRecognitionPlugin::process(const ImageData& input, ImageData& output) {
    output = input;

#ifdef DEEPLUX_HAS_OPENCV
    // 获取图像
    cv::Mat image;
    if (input.hasMat()) {
        image = input.toMat();
    } else {
        image = qImageToMat(input.toQImage());
    }

    if (image.empty()) {
        emit errorOccurred(tr("输入图像无效"));
        return false;
    }

    QJsonObject params = currentParams();
    m_targetColor = params["targetColor"].toString();

    // 定义颜色范围。红色跨越色相环两端（低 0–10 与高 170–179），需要两段并集，
    // 否则高色相的深红/品红偏红会被漏检。
    std::vector<ColorRange> colorRanges = {{"红色", cv::Scalar(0, 100, 100), cv::Scalar(10, 255, 255)}, // 低色相端
                                           {"红色", cv::Scalar(170, 100, 100), cv::Scalar(179, 255, 255)}, // 高色相端
                                           {"绿色", cv::Scalar(35, 100, 100), cv::Scalar(85, 255, 255)},
                                           {"蓝色", cv::Scalar(100, 100, 100), cv::Scalar(130, 255, 255)},
                                           {"黄色", cv::Scalar(15, 100, 100), cv::Scalar(35, 255, 255)},
                                           {"橙色", cv::Scalar(10, 100, 100), cv::Scalar(25, 255, 255)},
                                           {"紫色", cv::Scalar(130, 100, 100), cv::Scalar(170, 255, 255)}};

    // 统一转为 8-bit 3 通道 BGR 再转 HSV，避免 1/4 通道或非 8U 输入抛 cv::Exception。
    cv::Mat bgr;
    {
        cv::Mat img8;
        if (image.depth() == CV_8U) {
            img8 = image;
        } else {
            cv::normalize(image, img8, 0, 255, cv::NORM_MINMAX, CV_8UC(image.channels()));
        }
        if (img8.channels() == 3) {
            bgr = img8;
        } else if (img8.channels() == 4) {
            cv::cvtColor(img8, bgr, cv::COLOR_BGRA2BGR);
        } else if (img8.channels() == 1) {
            cv::cvtColor(img8, bgr, cv::COLOR_GRAY2BGR);
        } else {
            emit errorOccurred(tr("不支持的图像通道数：%1").arg(img8.channels()));
            return false;
        }
    }
    cv::Mat hsv;
    cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);

    // 收集目标颜色对应的全部 HSV 区间（红色为两段）。阶段 2：未知颜色失败关闭，
    // 不再静默回退到默认红色。
    std::vector<ColorRange> selectedRanges;
    for (const auto& range : colorRanges) {
        if (range.name == m_targetColor)
            selectedRanges.push_back(range);
    }
    if (selectedRanges.empty()) {
        emit errorOccurred(tr("不支持的目标颜色：%1").arg(m_targetColor));
        return false;
    }

    // 检测颜色
    double area = 0;
    detectColor(hsv, selectedRanges, m_mask, area);

    if (area < 100) {
        emit errorOccurred(tr("未检测到目标颜色"));
        return false;
    }

    // 仅保留命中掩码区域：先零初始化目标图，避免未命中像素残留原图。
    m_resultMat = cv::Mat::zeros(bgr.size(), bgr.type());
    cv::bitwise_and(bgr, bgr, m_resultMat, m_mask);

    // 找轮廓
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(m_mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);

    // 绘制最大轮廓
    if (!contours.empty()) {
        double maxArea = 0;
        std::vector<cv::Point> maxContour;

        for (const auto& contour : contours) {
            double a = cv::contourArea(contour);
            if (a > maxArea) {
                maxArea = a;
                maxContour = contour;
            }
        }

        if (!maxContour.empty()) {
            cv::Rect boundingRect = cv::boundingRect(maxContour);
            cv::rectangle(m_resultMat, boundingRect, cv::Scalar(0, 255, 0), 1, cv::LINE_AA);

            // 计算中心点
            cv::Moments moments = cv::moments(maxContour);
            int centerX = static_cast<int>(moments.m10 / moments.m00);
            int centerY = static_cast<int>(moments.m01 / moments.m00);

            output.setData("color_center_x", centerX);
            output.setData("color_center_y", centerY);
            output.setData("color_center", QPointF(centerX, centerY));
        }
    }

    m_colorCount = static_cast<int>(contours.size());

    output.setMat(m_resultMat);
    output.setData("color_name", m_targetColor);
    output.setData("color_area", area);
    output.setData("color_count", m_colorCount);

    Logger::instance().debug(QString("颜色识别: %1, 面积=%2, 数量=%3").arg(m_targetColor).arg(area).arg(m_colorCount),
                             "ColorRecognition");

    return true;
#else
    Q_UNUSED(input);
    emit errorOccurred(tr("OpenCV未启用"));
    return false;
#endif
}

bool ColorRecognitionPlugin::detectColor(const cv::Mat& hsv, const std::vector<ColorRange>& ranges, cv::Mat& mask,
                                         double& area) {
#ifdef DEEPLUX_HAS_OPENCV
    mask = cv::Mat::zeros(hsv.size(), CV_8UC1);
    cv::Mat single;
    for (const auto& range : ranges) {
        cv::inRange(hsv, range.lower, range.upper, single);
        cv::bitwise_or(mask, single, mask);
    }

    // 形态学操作去噪
    cv::Mat kernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(5, 5));
    cv::morphologyEx(mask, mask, cv::MORPH_OPEN, kernel);
    cv::morphologyEx(mask, mask, cv::MORPH_CLOSE, kernel);

    // 计算面积
    area = cv::countNonZero(mask);

    return area > 0;
#else
    Q_UNUSED(hsv);
    Q_UNUSED(ranges);
    Q_UNUSED(mask);
    Q_UNUSED(area);
    return false;
#endif
}

bool ColorRecognitionPlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    // 阶段 2：颜色枚举严格校验，非法值拒绝（失败关闭），不再静默回退默认色
    static const QSet<QString> validColors{QStringLiteral("红色"), QStringLiteral("绿色"), QStringLiteral("蓝色"),
                                           QStringLiteral("黄色"), QStringLiteral("橙色"), QStringLiteral("紫色")};
    const QString color = params.value("targetColor").toString();
    if (!validColors.contains(color)) {
        error = tr("不支持的目标颜色：%1").arg(color);
        return false;
    }
    error.clear();
    return true;
}

QWidget* ColorRecognitionPlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(widget);

    layout->addWidget(new QLabel(tr("目标颜色:")));
    QComboBox* colorCombo = new QComboBox();
    colorCombo->addItem("红色", "红色");
    colorCombo->addItem("绿色", "绿色");
    colorCombo->addItem("蓝色", "蓝色");
    colorCombo->addItem("黄色", "黄色");
    colorCombo->addItem("橙色", "橙色");
    colorCombo->addItem("紫色", "紫色");

    int idx = colorCombo->findData(m_params["targetColor"].toString());
    if (idx >= 0)
        colorCombo->setCurrentIndex(idx);
    layout->addWidget(colorCombo);

    layout->addStretch();

    connect(colorCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, colorCombo](int) { setParam("targetColor", colorCombo->currentData().toString()); });

    return widget;
}

IModule* ColorRecognitionPlugin::cloneImpl() const {
    ColorRecognitionPlugin* clone = new ColorRecognitionPlugin();
    return clone;
}

} // namespace DeepLux
