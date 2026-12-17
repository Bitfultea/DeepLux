#include "ShowImagePlugin.h"

#include "common/Logger.h"
#include "core/display/DisplayData.h"
#include "core/display/IDisplayPort.h"

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QSpinBox>
#include <QVBoxLayout>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

namespace DeepLux {

ShowImagePlugin::ShowImagePlugin(QObject* parent) : ModuleBase(parent) {
    // targetViewport：空 = 自动（任意可用视口）；viewport_1..4 = 直投指定视口（Phase 5）。
    m_defaultParams = QJsonObject{{"windowTitle", "Display"}, {"delay", 0}, {"targetViewport", ""}};
    m_params = m_defaultParams;
}

ShowImagePlugin::~ShowImagePlugin() {}

bool ShowImagePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    qDebug() << "ShowImagePlugin initialized";
    return true;
}

void ShowImagePlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    m_displayMat.release();
#endif
    ModuleBase::shutdown();
}

bool ShowImagePlugin::process(const ImageData& input, ImageData& output) {
    output = input;

    // Store input for display output via IDisplayPort
    m_displayData = DisplayData(input);

    // Store delay in metadata for DisplayManager to use
    QJsonObject params = currentParams();
    int delay = params["delay"].toInt();
    if (delay > 0) {
        m_displayData.metadata()["delay"] = delay;
    } else {
        m_displayData.metadata().remove("delay");
    }

#ifdef DEEPLUX_HAS_OPENCV
    if (input.hasMat()) {
        m_displayMat = input.toMat();
    } else {
        m_displayMat = qImageToMat(input.toQImage());
    }

    if (m_displayMat.empty()) {
        emit errorOccurred(tr("输入图像无效"));
        return false;
    }

    // 获取图像信息
    int width = m_displayMat.cols;
    int height = m_displayMat.rows;
    int channels = m_displayMat.channels();

    QString info = QString("图像: %1x%2, 通道: %3").arg(width).arg(height).arg(channels);
    output.setData("image_info", info);

    // 注意：OpenCV 窗口显示已在 shutdown() 中销毁
    // 如需显示图像，应使用 Qt 的 QLabel 或在独立线程中运行 OpenCV 窗口

    Logger::instance().debug(QString("显示图像: %1x%2").arg(width).arg(height), "ShowImage");
    return true;
#else
    QImage image = input.toQImage();
    if (image.isNull()) {
        emit errorOccurred(tr("输入图像无效"));
        return false;
    }

    output.setData("image_info", QString("图像: %1x%2").arg(image.width()).arg(image.height()));
    return true;
#endif
}

bool ShowImagePlugin::doValidateParams(const QJsonObject& params, QString& error) const {
    error.clear();
    // targetViewport 枚举范围：空 = 自动；否则必须是 viewport_1..viewport_4。
    static const QStringList kAllowedViewports = {QString(), QStringLiteral("viewport_1"), QStringLiteral("viewport_2"),
                                                  QStringLiteral("viewport_3"), QStringLiteral("viewport_4")};
    const QString targetViewport = params.value(QStringLiteral("targetViewport")).toString();
    if (!kAllowedViewports.contains(targetViewport)) {
        error = tr("目标视口必须是「自动」或 viewport_1..viewport_4");
        return false;
    }
    return true;
}

QWidget* ShowImagePlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    QVBoxLayout* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(12, 12, 12, 12);
    layout->setSpacing(8);

    layout->addWidget(new QLabel(tr("窗口标题:")));
    QLineEdit* titleEdit = new QLineEdit(m_params["windowTitle"].toString());
    layout->addWidget(titleEdit);

    layout->addWidget(new QLabel(tr("显示延迟 (ms):")));
    QSpinBox* delaySpin = new QSpinBox();
    delaySpin->setRange(0, 10000);
    delaySpin->setValue(m_params["delay"].toInt());
    delaySpin->setSingleStep(100);
    layout->addWidget(delaySpin);

    // 目标视口（Phase 5）：直投指定视口；与 metadata Schema 的枚举选项保持一致。
    layout->addWidget(new QLabel(tr("目标视口:")));
    QComboBox* viewportCombo = new QComboBox();
    viewportCombo->setObjectName(QStringLiteral("ShowImageTargetViewportCombo"));
    viewportCombo->addItem(tr("自动（任意可用视口）"), QString());
    for (int i = 1; i <= 4; ++i) {
        viewportCombo->addItem(tr("视口 %1").arg(i), QStringLiteral("viewport_%1").arg(i));
    }
    const int currentViewportIndex =
        viewportCombo->findData(m_params.value(QStringLiteral("targetViewport")).toString());
    viewportCombo->setCurrentIndex(currentViewportIndex >= 0 ? currentViewportIndex : 0);
    layout->addWidget(viewportCombo);

    layout->addStretch();

    // 使用 QPointer 避免悬垂指针
    QPointer<ShowImagePlugin> pluginPtr(this);
    connect(titleEdit, &QLineEdit::textChanged, [pluginPtr](const QString& text) {
        if (pluginPtr)
            pluginPtr->setParam("windowTitle", text);
    });

    QPointer<ShowImagePlugin> delayPlugin(this);
    connect(delaySpin, QOverload<int>::of(&QSpinBox::valueChanged), [delayPlugin](int value) {
        if (delayPlugin)
            delayPlugin->setParam("delay", value);
    });

    QPointer<QComboBox> comboGuard(viewportCombo);
    QPointer<ShowImagePlugin> viewportPlugin(this);
    connect(viewportCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            [comboGuard, viewportPlugin](int index) {
                if (comboGuard && viewportPlugin) {
                    viewportPlugin->setParam(QStringLiteral("targetViewport"), comboGuard->itemData(index).toString());
                }
            });

    return widget;
}

IModule* ShowImagePlugin::cloneImpl() const {
    auto* clone = new ShowImagePlugin();
    clone->setParams(currentParams());
    return clone;
}

bool ShowImagePlugin::hasDisplayOutput() const {
    return m_displayData.isValid();
}

DisplayData ShowImagePlugin::getDisplayData() const {
    DisplayData data(m_displayData);
    data.metadata()["plugin"] = QStringLiteral("ShowImagePlugin");
    data.metadata()["windowTitle"] = m_params["windowTitle"].toString();
    return data;
}

QString ShowImagePlugin::preferredViewport() const {
    // Phase 5：targetViewport 非空时引擎按 (viewportId, jobId, runId) 身份直投该视口；
    // 空 = 自动（任意可用视口，遗留 "main" 主显示流语义）。
    return m_params.value(QStringLiteral("targetViewport")).toString().trimmed();
}

} // namespace DeepLux
