#include "MatchingPlugin.h"

#include "common/Logger.h"
#include "core/deeplux/PayloadTypes.h"

#include <QDoubleSpinBox>
#include <QLabel>
#include <QSpinBox>
#include <QVBoxLayout>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

MatchingPlugin::MatchingPlugin(QObject* parent) : ModuleBase(parent) {
    m_defaultParams = QJsonObject{{"matchThreshold", 0.8}, {"maxMatches", 10}};
    m_params = m_defaultParams;
}

MatchingPlugin::~MatchingPlugin() {}

bool MatchingPlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "MatchingPlugin initialized";
    return true;
}

void MatchingPlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    m_template.release();
    m_resultMat.release();
#endif
    ModuleBase::shutdown();
}

bool MatchingPlugin::process(const ImageData& input, ImageData& output) {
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

    // 获取模板
    // 通过QImage传递模板（QImage可以直接存储在QVariant中）
    // 模板可以通过其他插件（如GrabImage）设置到ImageData的元数据中
    QVariant templateQImageVar = input.data("template_qimage");

    if (templateQImageVar.isValid()) {
        // 将QImage转换为cv::Mat
        QImage templateQImage = templateQImageVar.value<QImage>();
        if (!templateQImage.isNull()) {
            m_template = qImageToMat(templateQImage);
        }
    }

    // 如果没有指定模板，使用图像的一部分作为示例
    if (m_template.empty()) {
        // 使用图像中心区域作为默认模板
        int centerX = image.cols / 2;
        int centerY = image.rows / 2;
        int templateSize = qMin(image.cols, image.rows) / 4;
        m_template =
            image(cv::Rect(centerX - templateSize / 2, centerY - templateSize / 2, templateSize, templateSize)).clone();
    }

    QJsonObject params = currentParams();
    m_matchThreshold = params["matchThreshold"].toDouble();
    m_maxMatches = params["maxMatches"].toInt();

    // 执行模板匹配（无匹配时不克隆整图）
    const std::vector<MatchResult> matches = matchTemplate(image, m_template, m_matchThreshold);

    if (matches.empty()) {
        emit errorOccurred(tr("未找到匹配区域"));
        return false;
    }

    m_resultMat = image.clone();
    m_matchCount = static_cast<int>(matches.size());

    // 绘制匹配结果
    for (size_t i = 0; i < matches.size() && i < static_cast<size_t>(m_maxMatches); ++i) {
        cv::rectangle(m_resultMat, matches[i].rect, cv::Scalar(0, 255, 0), 1, cv::LINE_AA);

        QString label = QString("Match %1").arg(i + 1);
        cv::putText(m_resultMat, label.toUtf8().constData(), cv::Point(matches[i].rect.x, matches[i].rect.y - 5),
                    cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar(0, 255, 0), 1, cv::LINE_AA);
    }

    output.setMat(m_resultMat);
    output.setData("match_count", m_matchCount);
    output.setData("match_threshold", m_matchThreshold);

    // 返回第一个匹配的位置
    if (!matches.empty()) {
        output.setData("match_x", matches[0].rect.x);
        output.setData("match_y", matches[0].rect.y);
        output.setData("match_width", matches[0].rect.width);
        output.setData("match_height", matches[0].rect.height);
        output.setData("match_score", matches[0].score);
    }

    // P2-6: 端口式强类型输出 DetectionList（Matching 作为生产者）
    DetectionList detections;
    for (size_t i = 0; i < matches.size() && i < static_cast<size_t>(m_maxMatches); ++i) {
        Detection d;
        d.x = matches[i].rect.x;
        d.y = matches[i].rect.y;
        d.width = matches[i].rect.width;
        d.height = matches[i].rect.height;
        d.score = matches[i].score;
        d.label = QString("Match %1").arg(i + 1);
        detections.items.append(d);
    }
    output.setData("detections", QVariant::fromValue(detections));

    Logger::instance().debug(QString("模板匹配: 找到%1个匹配, 阈值=%2").arg(m_matchCount).arg(m_matchThreshold),
                             "Matching");

    return true;
#else
    Q_UNUSED(input);
    emit errorOccurred(tr("OpenCV未启用"));
    return false;
#endif
}

#ifdef DEEPLUX_HAS_OPENCV
std::vector<MatchingPlugin::MatchResult> MatchingPlugin::matchTemplate(const cv::Mat& image, const cv::Mat& templ,
                                                                       double threshold) {
    std::vector<MatchResult> results;
    cv::Mat gray, templGray;

    // 转灰度
    if (image.channels() == 3) {
        cvtColor(image, gray, cv::COLOR_BGR2GRAY);
    } else {
        gray = image;
    }

    if (templ.channels() == 3) {
        cvtColor(templ, templGray, cv::COLOR_BGR2GRAY);
    } else {
        templGray = templ;
    }

    // 模板匹配
    cv::Mat result;
    cv::matchTemplate(gray, templGray, result, cv::TM_CCOEFF_NORMED);

    if (m_maxMatches <= 0) {
        return results;
    }

    if (m_maxMatches == 1 || templ.cols < 4 || templ.rows < 4) {
        while (true) {
            double minVal = 0.0, maxVal = 0.0;
            cv::Point minLoc, maxLoc;
            cv::minMaxLoc(result, &minVal, &maxVal, &minLoc, &maxLoc);

            if (maxVal >= threshold) {
                results.push_back({cv::Rect(maxLoc.x, maxLoc.y, templ.cols, templ.rows), qBound(0.0, maxVal, 1.0)});
                cv::Rect suppressRegion(std::max(0, maxLoc.x - templ.cols / 2), std::max(0, maxLoc.y - templ.rows / 2),
                                        templ.cols * 2, templ.rows * 2);
                suppressRegion &= cv::Rect(0, 0, result.cols, result.rows);
                cv::Mat(result, suppressRegion) = cv::Scalar(0);
            } else {
                break;
            }

            if (static_cast<int>(results.size()) >= m_maxMatches) {
                break;
            }
        }
        return results;
    }

    // 单趟分块极大值提取 + 贪心 NMS：每块宽 templ.cols/2、高 templ.rows/2 严格落在抑制框内部，
    // 每块至多一个极大值能通过 NMS，等价于全图贪心 minMaxLoc 抑制且无需每轮扫描整幅响应图。
    const int tileW = std::max(1, templ.cols / 2);
    const int tileH = std::max(1, templ.rows / 2);
    const int tilesX = (result.cols + tileW - 1) / tileW;
    const int tilesY = (result.rows + tileH - 1) / tileH;
    struct Candidate {
        double score = -1.0;
        int x = 0;
        int y = 0;
        bool valid = false;
    };
    std::vector<Candidate> tiles(static_cast<size_t>(tilesX) * static_cast<size_t>(tilesY));
    const double thresh = threshold;
    for (int y = 0; y < result.rows; ++y) {
        const float* row = result.ptr<float>(y);
        const int ty = y / tileH;
        const size_t tileRowBase = static_cast<size_t>(ty) * static_cast<size_t>(tilesX);
        for (int x = 0; x < result.cols; ++x) {
            const double val = static_cast<double>(row[x]);
            if (val < thresh) {
                continue;
            }
            Candidate& cell = tiles[tileRowBase + static_cast<size_t>(x / tileW)];
            if (!cell.valid || val > cell.score) {
                cell.score = val;
                cell.x = x;
                cell.y = y;
                cell.valid = true;
            }
        }
    }

    std::vector<Candidate> candidates;
    candidates.reserve(tiles.size() / 4 + 16);
    for (const Candidate& c : tiles) {
        if (c.valid) {
            candidates.push_back(c);
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.score != b.score)
            return a.score > b.score;
        if (a.y != b.y)
            return a.y < b.y;
        return a.x < b.x;
    });

    std::vector<cv::Rect> suppressRects;
    suppressRects.reserve(static_cast<size_t>(m_maxMatches));
    for (const Candidate& cand : candidates) {
        const cv::Point pt(cand.x, cand.y);
        bool suppressed = false;
        for (const cv::Rect& sr : suppressRects) {
            if (sr.contains(pt)) {
                suppressed = true;
                break;
            }
        }
        if (suppressed) {
            continue;
        }
        results.push_back({cv::Rect(cand.x, cand.y, templ.cols, templ.rows), qBound(0.0, cand.score, 1.0)});
        if (static_cast<int>(results.size()) >= m_maxMatches) {
            break;
        }
        cv::Rect suppressRegion(std::max(0, cand.x - templ.cols / 2), std::max(0, cand.y - templ.rows / 2),
                                templ.cols * 2, templ.rows * 2);
        suppressRegion &= cv::Rect(0, 0, result.cols, result.rows);
        suppressRects.push_back(suppressRegion);
    }
    return results;
}
#endif

bool MatchingPlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    double threshold = params["matchThreshold"].toDouble();
    if (threshold <= 0 || threshold > 1) {
        error = tr("匹配阈值必须在0到1之间");
        return false;
    }
    return true;
}

QWidget* MatchingPlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(widget);

    layout->addWidget(new QLabel(tr("匹配阈值 (0-1):")));
    QDoubleSpinBox* threshSpin = new QDoubleSpinBox();
    threshSpin->setRange(0.1, 1.0);
    threshSpin->setSingleStep(0.05);
    threshSpin->setValue(m_params["matchThreshold"].toDouble());
    layout->addWidget(threshSpin);

    layout->addWidget(new QLabel(tr("最大匹配数:")));
    QSpinBox* maxSpin = new QSpinBox();
    maxSpin->setRange(1, 100);
    maxSpin->setValue(m_params["maxMatches"].toInt());
    layout->addWidget(maxSpin);

    layout->addStretch();

    connect(threshSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [this](double value) { setParam("matchThreshold", value); });

    connect(maxSpin, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [this](int value) { setParam("maxMatches", value); });

    return widget;
}

IModule* MatchingPlugin::cloneImpl() const {
    MatchingPlugin* clone = new MatchingPlugin();
    clone->setParams(currentParams());
    return clone;
}

} // namespace DeepLux
