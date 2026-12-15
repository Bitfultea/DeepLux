#include "GrabImagePlugin.h"

#include "core/common/ConfigWidgetHelper.h"
#include "core/common/Logger.h"
#include "core/device/CameraManager.h"
#include "core/geometry/MeasurementData.h"
#include "core/interface/ICamera.h"
#include "core/io/TiffLoader.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QLineEdit>
#include <QStyle>
#include <QThread>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/imgcodecs.hpp>
#include <opencv2/opencv.hpp>
#include <opencv2/videoio.hpp>
#endif

namespace DeepLux {

GrabImagePlugin::GrabImagePlugin(QObject* parent)
    : ModuleBase(parent), m_grabTimer(new QTimer(this)), m_grabTimedOut(false), m_grabSuccess(false) {
    m_defaultParams = QJsonObject{
        {"cameraId", ""},         {"filePath", ""},          {"folderPath", ""},
        {"folderLoop", true},     {"exposureTime", 10000.0}, {"gain", 1.0},
        {"grabSource", "Camera"}, {"grabTimeout", 5000} // camera grab timeout in ms
    };
    m_params = m_defaultParams;

    m_grabTimer->setSingleShot(true);
    connect(m_grabTimer, &QTimer::timeout, this, &GrabImagePlugin::onCameraGrabTimeout);
}

GrabImagePlugin::~GrabImagePlugin() {}

bool GrabImagePlugin::initialize() {
    if (!ModuleBase::initialize()) {
        return false;
    }
    return true;
}

void GrabImagePlugin::shutdown() {
#ifdef DEEPLUX_HAS_OPENCV
    if (m_capture.isOpened()) {
        m_capture.release();
    }
#endif
    ModuleBase::shutdown();
}

void GrabImagePlugin::onCameraGrabTimeout() {
    m_grabTimedOut = true;
    m_grabSuccess = false;
}

bool GrabImagePlugin::process(const ImageData& input, ImageData& output) {
    Q_UNUSED(input)

    // 从 m_params 读取图像源
    QJsonObject params = currentParams();
    QString sourceStr = params["grabSource"].toString();
    const QString filePath = params["filePath"].toString().trimmed();
    const QFileInfo pathInfo(filePath);

    if (sourceStr == QStringLiteral("Path") || sourceStr == QStringLiteral("File") ||
        sourceStr == QStringLiteral("Folder")) {
        sourceStr = pathInfo.isDir() ? QStringLiteral("Folder") : QStringLiteral("File");
    }

    Logger::instance().debug(QString("GrabImage::process - grabSource: %1, filePath: %2").arg(sourceStr).arg(filePath),
                             "GrabImage");

    GrabSource source = GrabSource::Demo; // 默认演示模式
    if (sourceStr == "File") {
        source = GrabSource::File;
    } else if (sourceStr == "Folder") {
        source = GrabSource::Folder;
    } else if (sourceStr == "Camera") {
        source = GrabSource::Camera;
    }

    bool success = false;
    switch (source) {
    case GrabSource::File:
        success = grabFromFile(output);
        break;
    case GrabSource::Folder:
        success = grabFromFolder(output);
        break;
    case GrabSource::Demo:
        success = grabDemo(output);
        break;
    case GrabSource::Camera:
    default:
        success = grabFromCamera(output);
        break;
    }
    if (success)
        output.establishCoordinateSource();
    return success;
}

bool GrabImagePlugin::grabFromCamera(ImageData& output) {
    QJsonObject params = currentParams();
    QString cameraId = params["cameraId"].toString();
    int grabTimeoutMs = params["grabTimeout"].toInt(5000);

    // ========== 方案 A：通过 CameraManager / ICamera 取图 ==========
    CameraManager& cm = CameraManager::instance();

    QString asyncCameraId = cameraId;
    if (asyncCameraId.isEmpty()) {
        for (const CameraStatus& status : cm.knownCameras()) {
            if ((status.state == CameraState::Connected || status.state == CameraState::Grabbing) &&
                cm.hasAsyncCameraSession(status.deviceId)) {
                asyncCameraId = status.deviceId;
                break;
            }
        }
    }
    if (!asyncCameraId.isEmpty() && cm.hasAsyncCameraSession(asyncCameraId)) {
        const double exposureTime = params["exposureTime"].toDouble(10000.0);
        const double gain = params["gain"].toDouble(1.0);
        const CameraCaptureResult result = cm.captureAsyncSessionImage(asyncCameraId, exposureTime, gain, grabTimeoutMs,
                                                                       [this]() { return isCancellationRequested(); });
        if (!result.success()) {
            const QString message =
                tr("异步相机采集失败 (%1): %2")
                    .arg(asyncCameraId,
                         result.errorCode.isEmpty() ? QStringLiteral("CAMERA_FRAME_EMPTY") : result.errorCode);
            emit errorOccurred(message);
            Logger::instance().warning(message, "GrabImage");
            return false;
        }
        output.setQImage(result.image);
        Logger::instance().info(QString("从 Agent 异步相机 %1 采集图像成功: %2x%3")
                                    .arg(asyncCameraId)
                                    .arg(result.image.width())
                                    .arg(result.image.height()),
                                "GrabImage");
        return true;
    }

    // 1. 查找目标相机（先找已连接的）
    CameraLease targetCamera;

    if (!cameraId.isEmpty()) {
        targetCamera = cm.acquireCamera(cameraId);
        // 未连接则尝试连接
        if (!targetCamera) {
            if (cm.connectCamera(cameraId)) {
                targetCamera = cm.acquireCamera(cameraId);
            }
        }
    } else {
        for (const CameraStatus& status : cm.knownCameras()) {
            if (status.state == CameraState::Connected || status.state == CameraState::Grabbing) {
                targetCamera = cm.acquireCamera(status.deviceId);
                if (targetCamera)
                    break;
            }
        }
        if (!targetCamera) {
            QList<CameraStatus> discovered = cm.discoverCameras();
            for (const CameraStatus& status : discovered) {
                if (cm.connectCamera(status.deviceId)) {
                    targetCamera = cm.acquireCamera(status.deviceId);
                    if (targetCamera)
                        break;
                }
            }
        }
    }

    if (targetCamera) {
        const QString connectedCameraId = targetCamera->deviceId();
        // 应用曝光和增益参数
        double exposureTime = params["exposureTime"].toDouble(10000.0);
        double gain = params["gain"].toDouble(1.0);
        cm.noteCameraParameterChanged(connectedCameraId);
        targetCamera->setExposureTime(exposureTime);
        cm.noteCameraParameterChanged(connectedCameraId);
        targetCamera->setGain(gain);
        Logger::instance().debug(
            QString("GrabImage set camera params: exposure=%1, gain=%2").arg(exposureTime).arg(gain), "GrabImage");

        // 确保开始采集
        if (!targetCamera->isAcquiring()) {
            cm.noteCameraParameterChanged(connectedCameraId);
            targetCamera->setTriggerMode(TriggerMode::Software);
            if (!targetCamera->startAcquisition()) {
                emit errorOccurred(tr("相机开始采集失败: %1").arg(targetCamera->deviceId()));
                return false;
            }
        }

        m_grabTimedOut = false;
        m_grabSuccess = false;
        m_grabTimer->start(grabTimeoutMs);

        // 软触发取图
        if (!targetCamera->triggerSoftware()) {
            m_grabTimer->stop();
            emit errorOccurred(tr("软触发失败: %1").arg(targetCamera->deviceId()));
            return false;
        }

        // 轮询等待图像
        QElapsedTimer pollTimer;
        pollTimer.start();
        const int pollIntervalMs = 50;
        QImage frame;

        while (!m_grabTimedOut && pollTimer.elapsed() < grabTimeoutMs) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, pollIntervalMs);
            frame = targetCamera->lastImage();
            if (!frame.isNull()) {
                m_grabTimer->stop();
                m_grabSuccess = true;
                break;
            }
            QThread::msleep(pollIntervalMs);
        }

        m_grabTimer->stop();

        if (m_grabTimedOut || frame.isNull()) {
            emit errorOccurred(tr("相机 %1 采集图像超时 (%2ms)").arg(connectedCameraId).arg(grabTimeoutMs));
            return false;
        }

        output.setQImage(frame);
        Logger::instance().info(
            QString("从相机 %1 采集图像成功: %2x%3").arg(connectedCameraId).arg(frame.width()).arg(frame.height()),
            "GrabImage");
        return true;
    }

    bool cameraIndexOk = cameraId.isEmpty();
    const int requestedCameraIndex = cameraId.isEmpty() ? 0 : cameraId.toInt(&cameraIndexOk);
    if (!cameraIndexOk) {
        emit errorOccurred(tr("无法通过 CameraManager 连接相机: %1").arg(cameraId));
        return false;
    }

    // ========== 方案 B：回退到 OpenCV VideoCapture ==========
#ifdef DEEPLUX_HAS_OPENCV
    const int cameraIndex = requestedCameraIndex;

    if (!m_capture.isOpened()) {
        if (!openFallbackCamera(cameraIndex) || !m_capture.isOpened()) {
            emit errorOccurred(tr("无法打开相机: %1").arg(cameraIndex));
            return false;
        }
    }

    // 设置相机参数
    double exposure = params["exposureTime"].toDouble();
    double gain = params["gain"].toDouble();
    m_capture.set(cv::CAP_PROP_EXPOSURE, exposure / 1000.0); // 转换为秒
    m_capture.set(cv::CAP_PROP_GAIN, gain);

    m_grabTimedOut = false;
    m_grabSuccess = false;
    m_grabTimer->start(grabTimeoutMs);

    if (!m_capture.grab()) {
        m_grabTimer->stop();
        emit errorOccurred(tr("相机 %1 采集图像失败").arg(cameraIndex));
        return false;
    }

    QElapsedTimer pollTimer;
    pollTimer.start();
    const int pollIntervalMs = 50;

    while (!m_grabTimedOut && pollTimer.elapsed() < grabTimeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, pollIntervalMs);
        if (m_grabTimer->isActive()) {
            if (m_capture.retrieve(m_frame)) {
                m_grabTimer->stop();
                m_grabSuccess = true;
                break;
            }
        }
        QThread::msleep(pollIntervalMs);
    }

    m_grabTimer->stop();

    if (m_grabTimedOut) {
        emit errorOccurred(tr("相机 %1 采集图像超时 (%2ms)").arg(cameraIndex).arg(grabTimeoutMs));
        return false;
    }

    if (m_frame.empty()) {
        emit errorOccurred(tr("采集图像失败"));
        return false;
    }

    output.setMat(m_frame);
    Logger::instance().info(
        QString("从相机 %1 (OpenCV) 采集图像成功: %2x%3").arg(cameraIndex).arg(m_frame.cols).arg(m_frame.rows),
        "GrabImage");
    return true;
#else
    Q_UNUSED(requestedCameraIndex);
    Q_UNUSED(output);
    emit errorOccurred(tr("无可用相机且 OpenCV 未启用"));
    return false;
#endif
}

bool GrabImagePlugin::openFallbackCamera(int cameraIndex) {
#ifdef DEEPLUX_HAS_OPENCV
    return m_capture.open(cameraIndex);
#else
    Q_UNUSED(cameraIndex);
    return false;
#endif
}

bool GrabImagePlugin::grabFromFile(ImageData& output) {
    QJsonObject params = currentParams();
    QString filePath = params["filePath"].toString();

    Logger::instance().debug(QString("GrabImage::grabFromFile - filePath: '%1'").arg(filePath), "GrabImage");

    if (filePath.isEmpty()) {
        Logger::instance().error("GrabImage::grabFromFile - filePath is EMPTY!", "GrabImage");
        emit errorOccurred(tr("未指定图像文件路径"));
        return false;
    }

    // 检查文件是否存在
    QFileInfo fileInfo(filePath);
    Logger::instance().debug(
        QString("GrabImage::grabFromFile - file exists: %1, isFile: %2").arg(fileInfo.exists()).arg(fileInfo.isFile()),
        "GrabImage");
    if (!fileInfo.exists()) {
        emit errorOccurred(QString("文件不存在: %1").arg(filePath));
        return false;
    }

    if (!loadImageFile(filePath, output)) {
        return false;
    }
    output.setData(QStringLiteral("source_path"), fileInfo.absoluteFilePath());
    output.setData(QStringLiteral("source_file_name"), fileInfo.fileName());
    return true;
}

bool GrabImagePlugin::grabFromFolder(ImageData& output) {
    const QJsonObject params = currentParams();
    const QString unifiedPath = params.value("filePath").toString().trimmed();
    const QString configuredPath =
        QFileInfo(unifiedPath).isDir() ? unifiedPath : params.value("folderPath").toString().trimmed();
    const QString folderPath = configuredPath.isEmpty() ? QString() : QDir::cleanPath(configuredPath);
    const bool loop = params.value("folderLoop").toBool(true);
    QDir directory(folderPath);

    if (folderPath.isEmpty() || !directory.exists()) {
        emit errorOccurred(folderPath.isEmpty() ? tr("未指定图像文件夹") : tr("文件夹不存在: %1").arg(folderPath));
        return false;
    }

    if (folderPath != m_activeFolderPath) {
        const QStringList filters = {"*.png", "*.jpg", "*.jpeg", "*.bmp", "*.tif", "*.tiff",
                                     "*.PNG", "*.JPG", "*.JPEG", "*.BMP", "*.TIF", "*.TIFF"};
        m_folderFiles = directory.entryList(filters, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
        m_activeFolderPath = folderPath;
        m_folderIndex = 0;
    }

    if (m_folderFiles.isEmpty()) {
        emit errorOccurred(tr("文件夹中没有支持的图像: %1").arg(folderPath));
        return false;
    }
    if (m_folderIndex >= m_folderFiles.size()) {
        if (!loop) {
            emit errorOccurred(tr("文件夹图像已读取完毕"));
            return false;
        }
        m_folderIndex = 0;
    }

    const int position = m_folderIndex++;
    const QString filePath = directory.absoluteFilePath(m_folderFiles.at(position));
    if (!loadImageFile(filePath, output)) {
        return false;
    }

    output.setData(QStringLiteral("source_path"), filePath);
    output.setData(QStringLiteral("source_file_name"), QFileInfo(filePath).fileName());
    output.setData(QStringLiteral("folder_path"), directory.absolutePath());
    output.setData(QStringLiteral("folder_position"), position + 1);
    output.setData(QStringLiteral("folder_count"), m_folderFiles.size());
    Logger::instance().info(tr("加载文件夹图像 %1/%2: %3").arg(position + 1).arg(m_folderFiles.size()).arg(filePath),
                            "GrabImage");
    return true;
}

bool GrabImagePlugin::loadImageFile(const QString& filePath, ImageData& output) {
#ifdef DEEPLUX_HAS_OPENCV
    const QString suffix = QFileInfo(filePath).suffix().toLower();
    const bool isTiff = (suffix == QLatin1String("tif") || suffix == QLatin1String("tiff"));
    const auto attachTiffPointCloud = [&](const cv::Mat* decodedMat) {
        if (!isTiff)
            return;
        PointCloudData cloud;
        QString error;
        const bool ok = decodedMat && !decodedMat->empty()
                            ? TiffLoader::fromMat(*decodedMat, cloud, error, TiffLoader::Config(), filePath)
                            : TiffLoader::load(filePath, cloud, error);
        if (ok) {
            MeasurementData::setPointCloud(output, std::move(cloud));
        } else {
            Logger::instance().warning(
                QString("TIFF loaded as 2D image only; height map conversion failed: %1").arg(error), "GrabImage");
        }
    };

    if (isTiff) {
        cv::Mat mat = cv::imread(filePath.toUtf8().constData(), cv::IMREAD_UNCHANGED);
        if (!mat.empty()) {
            output.setMat(mat);
            attachTiffPointCloud(&mat);
            Logger::instance().info(QString("加载图像成功(OpenCV TIFF): %1 (%2x%3, type=%4)")
                                        .arg(filePath)
                                        .arg(mat.cols)
                                        .arg(mat.rows)
                                        .arg(mat.type()),
                                    "GrabImage");
            return true;
        }
    }

    // 使用QImage加载图像（更好地处理各种格式和编码）
    QImage image;
    Logger::instance().debug("GrabImage::grabFromFile - trying QImage::load...", "GrabImage");
    if (!image.load(filePath)) {
        Logger::instance().warning("GrabImage::grabFromFile - QImage::load FAILED, trying cv::imread...", "GrabImage");
        // Fallback to cv::imread
        // 尝试 IMREAD_UNCHANGED 以支持 32 位浮点灰度 TIFF
        Logger::instance().debug("GrabImage::grabFromFile - calling cv::imread...", "GrabImage");
        cv::Mat mat = cv::imread(filePath.toUtf8().constData(), cv::IMREAD_UNCHANGED);
        Logger::instance().debug(QString("GrabImage::grabFromFile - cv::imread returned, empty=%1").arg(mat.empty()),
                                 "GrabImage");
        if (mat.empty()) {
            emit errorOccurred(QString("无法加载图像: %1\nOpenCV 不支持此格式").arg(filePath));
            return false;
        }
        output.setMat(mat);
        attachTiffPointCloud(&mat);
        Logger::instance().info(QString("加载图像成功(OpenCV): %1 (%2x%3, type=%4)")
                                    .arg(filePath)
                                    .arg(mat.cols)
                                    .arg(mat.rows)
                                    .arg(mat.type()),
                                "GrabImage");
        return true;
    }

    Logger::instance().debug(QString("GrabImage::grabFromFile - QImage loaded OK, format: %1, size: %2x%3")
                                 .arg(image.format())
                                 .arg(image.width())
                                 .arg(image.height()),
                             "GrabImage");

    output.setQImage(image);
    attachTiffPointCloud(nullptr);
    if (!output.isValid()) {
        emit errorOccurred(QString("图像数据无效: %1").arg(filePath));
        return false;
    }

    Logger::instance().info(QString("加载图像成功: %1 (%2x%3)").arg(filePath).arg(image.width()).arg(image.height()),
                            "GrabImage");
    return true;
#else
    Q_UNUSED(filePath);
    Q_UNUSED(output);
    emit errorOccurred(tr("OpenCV未启用"));
    return false;
#endif
}

bool GrabImagePlugin::grabDemo(ImageData& output) {
#ifdef DEEPLUX_HAS_OPENCV
    // 生成演示图像 - 棋盘格图案
    int width = 640;
    int height = 480;
    cv::Mat image(height, width, CV_8UC1, cv::Scalar(0));

    int blockSize = 40;
    for (int row = 0; row < height; row++) {
        for (int col = 0; col < width; col++) {
            bool isWhite = ((row / blockSize) + (col / blockSize)) % 2;
            image.at<uchar>(row, col) = isWhite ? 255 : 0;
        }
    }

    output.setMat(image.clone());
    Logger::instance().debug("生成演示图像成功", "GrabImage");
    return true;
#else
    Q_UNUSED(output);
    emit errorOccurred(tr("OpenCV未启用"));
    return false;
#endif
}

void GrabImagePlugin::setParam(const QString& key, const QVariant& value) {
    ModuleBase::setParam(key, value);
    if (key == "filePath") {
        m_filePath = value.toString().trimmed();
        if (!m_filePath.isEmpty()) {
            ModuleBase::setParam("grabSource", QStringLiteral("Path"));
        }
        m_activeFolderPath.clear();
        m_folderFiles.clear();
        m_folderIndex = 0;
    } else if (key == "folderPath") {
        m_activeFolderPath.clear();
        m_folderFiles.clear();
        m_folderIndex = 0;
    } else if (key == "cameraId") {
        m_cameraId = value.toString();
    }
}

void GrabImagePlugin::setParams(const QJsonObject& params) {
    ModuleBase::setParams(params);
    QJsonObject current = currentParams();
    QString path = current.value("filePath").toString().trimmed();
    if (path.isEmpty() && current.value("grabSource").toString() == QStringLiteral("Folder")) {
        path = current.value("folderPath").toString().trimmed();
        if (!path.isEmpty()) {
            ModuleBase::setParam("filePath", path);
        }
    }
    const QString source = current.value("grabSource").toString();
    if (!path.isEmpty() && (source == QStringLiteral("File") || source == QStringLiteral("Folder"))) {
        ModuleBase::setParam("grabSource", QStringLiteral("Path"));
    }
    m_filePath = path;
    m_activeFolderPath.clear();
    m_folderFiles.clear();
    m_folderIndex = 0;
}

QWidget* GrabImagePlugin::createConfigWidget() {
    QWidget* widget = new QWidget();
    QFormLayout* layout = new QFormLayout(widget);
    layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    layout->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    layout->setHorizontalSpacing(8);
    layout->setVerticalSpacing(8);

    const QJsonObject params = currentParams();

    // 图像源选择
    QComboBox* sourceCombo = new QComboBox();
    sourceCombo->setObjectName(QStringLiteral("ParamEditor_grabSource"));
    sourceCombo->addItem(tr("相机"), "Camera");
    sourceCombo->addItem(tr("自动路径"), "Path");
    sourceCombo->addItem(tr("演示"), "Demo");

    QString currentSource = params.value("grabSource").toString("Camera");
    int index = sourceCombo->findData(currentSource);
    if (index < 0)
        index = 0;
    sourceCombo->setCurrentIndex(index);
    layout->addRow(tr("图像源"), sourceCombo);

    // 文件路径控件
    QString imagePath = params.value("filePath").toString();
    if (imagePath.isEmpty()) {
        imagePath = params.value("folderPath").toString();
    }
    QLineEdit* filePathEdit = new QLineEdit(imagePath);
    filePathEdit->setObjectName(QStringLiteral("ParamEditor_filePath"));
    QAction* browseAction =
        filePathEdit->addAction(widget->style()->standardIcon(QStyle::SP_DirOpenIcon), QLineEdit::TrailingPosition);
    browseAction->setToolTip(tr("选择图像文件或文件夹"));
    layout->addRow(tr("图像路径"), filePathEdit);

    QCheckBox* folderLoopCheck = new QCheckBox();
    folderLoopCheck->setObjectName(QStringLiteral("ParamEditor_folderLoop"));
    folderLoopCheck->setChecked(params.value("folderLoop").toBool(true));
    folderLoopCheck->setText(folderLoopCheck->isChecked() ? tr("已开启") : tr("已关闭"));
    layout->addRow(tr("末尾循环"), folderLoopCheck);

    // 复用已缓存的发现结果，避免打开配置时再次扫描硬件
    QComboBox* cameraCombo = new QComboBox();
    cameraCombo->setObjectName(QStringLiteral("ParamEditor_cameraId"));
    cameraCombo->addItem(tr("请选择相机"), QString());
    const QList<CameraStatus> cameras = CameraManager::instance().knownCameras();
    for (const CameraStatus& cam : cameras) {
        QString label = QString("%1 (%2)").arg(cam.name).arg(cam.deviceId);
        cameraCombo->addItem(label, cam.deviceId);
    }
    QString currentCameraId = params.value("cameraId").toString();
    int camIndex = cameraCombo->findData(currentCameraId);
    if (!currentCameraId.isEmpty() && camIndex < 0) {
        cameraCombo->addItem(currentCameraId, currentCameraId);
        camIndex = cameraCombo->count() - 1;
    }
    cameraCombo->setCurrentIndex(qMax(0, camIndex));
    layout->addRow(tr("相机"), cameraCombo);

    QDoubleSpinBox* exposureSpin = new QDoubleSpinBox();
    exposureSpin->setObjectName(QStringLiteral("ParamEditor_exposureTime"));
    exposureSpin->setRange(0, 999999);
    exposureSpin->setDecimals(0);
    exposureSpin->setSingleStep(100);
    exposureSpin->setValue(params.value("exposureTime").toDouble(10000));
    layout->addRow(tr("曝光时间 (us)"), exposureSpin);

    QDoubleSpinBox* gainSpin = new QDoubleSpinBox();
    gainSpin->setObjectName(QStringLiteral("ParamEditor_gain"));
    gainSpin->setRange(0, 999999);
    gainSpin->setDecimals(2);
    gainSpin->setSingleStep(0.1);
    gainSpin->setValue(params.value("gain").toDouble(1));
    layout->addRow(tr("增益"), gainSpin);

    QDoubleSpinBox* timeoutSpin = new QDoubleSpinBox();
    timeoutSpin->setObjectName(QStringLiteral("ParamEditor_grabTimeout"));
    timeoutSpin->setRange(100, 60000);
    timeoutSpin->setDecimals(0);
    timeoutSpin->setSingleStep(100);
    timeoutSpin->setValue(params.value("grabTimeout").toDouble(5000));
    layout->addRow(tr("采集超时 (ms)"), timeoutSpin);

    connect(sourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [=](int index) {
        QString source = sourceCombo->itemData(index).toString();
        setParam("grabSource", source);
    });

    connect(browseAction, &QAction::triggered, this, [=]() {
        const QString path = ConfigWidgetHelper::selectExistingFileOrDirectory(
            widget, tr("选择图像路径"), filePathEdit->text(), tr("图像文件 (*.png *.jpg *.jpeg *.bmp *.tif *.tiff)"));
        if (!path.isEmpty()) {
            filePathEdit->setText(path);
            setParam("filePath", path);
            sourceCombo->setCurrentIndex(sourceCombo->findData(QStringLiteral("Path")));
        }
    });

    connect(filePathEdit, &QLineEdit::editingFinished, this, [=]() {
        setParam("filePath", filePathEdit->text());
        const QString source = currentParams().value("grabSource").toString();
        sourceCombo->setCurrentIndex(sourceCombo->findData(source));
    });

    connect(folderLoopCheck, &QCheckBox::toggled, this, [=](bool checked) {
        folderLoopCheck->setText(checked ? tr("已开启") : tr("已关闭"));
        setParam("folderLoop", checked);
    });

    connect(cameraCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [=](int index) { setParam("cameraId", cameraCombo->itemData(index).toString()); });

    connect(exposureSpin, &QDoubleSpinBox::editingFinished, this,
            [=]() { setParam("exposureTime", exposureSpin->value()); });
    connect(gainSpin, &QDoubleSpinBox::editingFinished, this, [=]() { setParam("gain", gainSpin->value()); });
    connect(timeoutSpin, &QDoubleSpinBox::editingFinished, this,
            [=]() { setParam("grabTimeout", timeoutSpin->value()); });

    return widget;
}

IModule* GrabImagePlugin::cloneImpl() const {
    // 创建新实例，构造函数会初始化默认参数
    GrabImagePlugin* clone = new GrabImagePlugin();
    // 拷贝参数和成员变量
    clone->m_params = this->m_params;
    clone->m_cameraId = this->m_cameraId;
    clone->m_filePath = this->m_filePath;
    clone->m_grabTimedOut = this->m_grabTimedOut;
    clone->m_grabSuccess = this->m_grabSuccess;
    return clone;
}

} // namespace DeepLux
