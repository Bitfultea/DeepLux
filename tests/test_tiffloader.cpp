#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <core/io/TiffLoader.h>
#include <limits>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#endif

using namespace DeepLux;

class TestTiffLoader : public QObject {
    Q_OBJECT

private slots:
    void testRgb16TiffKeepsColorDepth();
    void testFloatTiffFiltersNoDataWithoutChangingGeometry();
    void testNegativeAndFlatHeightsRemainValid();
    void testExplicitValidRange();
    void testExplicitInvalidValueQuantizedToFloat();
    void testConfigNonFiniteRejected();
    void testNoDataGapFloorConfigurable();
    void testAmbiguousNoDataFailsLoad();
    void testFromMatMatchesLoadAndSinglePassNoData();
};

void TestTiffLoader::testRgb16TiffKeepsColorDepth() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("rgb16.tiff");
    cv::Mat img(1, 1, CV_16UC3);
    img.at<cv::Vec<unsigned short, 3>>(0, 0) = cv::Vec<unsigned short, 3>(0, 32768, 65535);
    QVERIFY(cv::imwrite(path.toStdString(), img));

    PointCloudData data;
    QString error;
    QVERIFY2(TiffLoader::load(path, data, error), qPrintable(error));

    QCOMPARE(static_cast<int>(data.points.size()), 1);
    QVERIFY(data.hasColors());
    QCOMPARE(static_cast<int>(data.colors.size()), 1);

    QVERIFY(qAbs(data.colors[0].x() - 1.0) < 1e-6);
    QVERIFY(qAbs(data.colors[0].y() - (32768.0 / 65535.0)) < 1e-6);
    QVERIFY(qAbs(data.colors[0].z()) < 1e-6);
#endif
}

void TestTiffLoader::testFloatTiffFiltersNoDataWithoutChangingGeometry() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("height_with_nodata.tiff");
    cv::Mat img(5, 5, CV_32F);
    const float noData = -21474836.0f;
    const float values[] = {noData, noData, noData, noData, noData,
                            noData, noData, noData, noData, noData,
                            noData, noData, noData, noData, noData,
                            noData, noData, 1.0f,   2.0f,   3.0f,
                            4.0f,   5.0f,   6.0f,   7.0f,   std::numeric_limits<float>::quiet_NaN()};
    std::copy(std::begin(values), std::end(values), img.ptr<float>());
    QVERIFY(cv::imwrite(path.toStdString(), img));

    TiffLoader::Config config;
    config.scaleX = 2.0f;
    config.scaleY = 3.0f;
    config.scaleZ = 2.0f;
    config.offsetZ = 10.0f;

    PointCloudData data;
    QString error;
    QVERIFY2(TiffLoader::load(path, data, error, config), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 7);
    QCOMPARE(data.points.front(), Eigen::Vector3d(4.0, 9.0, 12.0));
    QCOMPARE(data.points.back(), Eigen::Vector3d(6.0, 12.0, 24.0));
#endif
}

void TestTiffLoader::testNegativeAndFlatHeightsRemainValid() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString negativePath = dir.filePath("negative.tiff");
    cv::Mat negative(1, 4, CV_32F);
    const float negativeValues[] = {-4.0f, -3.0f, -2.0f, -1.0f};
    std::copy(std::begin(negativeValues), std::end(negativeValues), negative.ptr<float>());
    QVERIFY(cv::imwrite(negativePath.toStdString(), negative));

    PointCloudData data;
    QString error;
    QVERIFY2(TiffLoader::load(negativePath, data, error), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 4);
    QCOMPARE(data.points.front().z(), -4.0);
    QCOMPARE(data.points.back().z(), -1.0);

    const QString flatPath = dir.filePath("flat.tiff");
    cv::Mat flat(2, 2, CV_32F, cv::Scalar(-7.5f));
    QVERIFY(cv::imwrite(flatPath.toStdString(), flat));
    QVERIFY2(TiffLoader::load(flatPath, data, error), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 4);
    QCOMPARE(data.points.front().z(), -7.5);

    const QString sparseExtremePath = dir.filePath("sparse_extreme.tiff");
    cv::Mat sparseExtreme(1, 20, CV_32F);
    for (int x = 0; x < sparseExtreme.cols; ++x) {
        sparseExtreme.at<float>(0, x) = static_cast<float>(x);
    }
    sparseExtreme.at<float>(0, 0) = -100000000.0f;
    QVERIFY(cv::imwrite(sparseExtremePath.toStdString(), sparseExtreme));
    QVERIFY2(TiffLoader::load(sparseExtremePath, data, error), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 20);
    QCOMPARE(data.points.front().z(), -100000000.0);
#endif
}

void TestTiffLoader::testExplicitValidRange() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("valid_range.tiff");
    cv::Mat img(1, 5, CV_16U);
    const unsigned short values[] = {0, 10, 20, 30, 65535};
    std::copy(std::begin(values), std::end(values), img.ptr<unsigned short>());
    QVERIFY(cv::imwrite(path.toStdString(), img));

    TiffLoader::Config config;
    config.validMin = 10.0;
    config.validMax = 30.0;

    PointCloudData data;
    QString error;
    QVERIFY2(TiffLoader::load(path, data, error, config), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 3);
    QCOMPARE(data.points.front().z(), 10.0);
    QCOMPARE(data.points.back().z(), 30.0);
#endif
}

// 阶7 批3复核三轮（P2-5）：显式 Config.invalidValue 按源图存储精度量化——
// 非整数哨兵 -21474.8359 写入 CV_32F 后实为 -21474.8359375，旧版 double
// 精确比较失配、哨兵像素混入点云
void TestTiffLoader::testExplicitInvalidValueQuantizedToFloat() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("sentinel.tiff");
    cv::Mat img(1, 3, CV_32F);
    img.at<float>(0, 0) = static_cast<float>(-21474.8359);
    img.at<float>(0, 1) = 1.0f;
    img.at<float>(0, 2) = 2.0f;
    QVERIFY(cv::imwrite(path.toStdString(), img));

    TiffLoader::Config config;
    config.autoDetectNoData = false; // 隔离显式哨兵路径
    config.invalidValue = -21474.8359;

    PointCloudData data;
    QString error;
    QVERIFY2(TiffLoader::load(path, data, error, config), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 2);
    QVERIFY(qAbs(data.points[0].z() - 1.0) < 1e-6);
    QVERIFY(qAbs(data.points[1].z() - 2.0) < 1e-6);
#endif
}

// 阶7 批3复核四轮（P2-3）：显式 invalidValue/validMin/validMax 非有限必须在
// 读取图像前失败关闭——invalidValue=NaN 会阻止自动检测且后续比较全部恒假
void TestTiffLoader::testConfigNonFiniteRejected() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("plain.tiff");
    cv::Mat img(1, 2, CV_32F, cv::Scalar(1.0f));
    QVERIFY(cv::imwrite(path.toStdString(), img));

    PointCloudData data;
    QString error;
    TiffLoader::Config nanInvalid;
    nanInvalid.invalidValue = std::numeric_limits<double>::quiet_NaN();
    QVERIFY2(!TiffLoader::load(path, data, error, nanInvalid), "NaN invalidValue must fail");
    QVERIFY(error.contains(QLatin1String("finite")));

    TiffLoader::Config infMin;
    infMin.validMin = -std::numeric_limits<double>::infinity();
    QVERIFY2(!TiffLoader::load(path, data, error, infMin), "-Inf validMin must fail");
    QVERIFY(error.contains(QLatin1String("finite")));

    TiffLoader::Config nanMax;
    nanMax.validMax = std::numeric_limits<double>::quiet_NaN();
    QVERIFY2(!TiffLoader::load(path, data, error, nanMax), "NaN validMax must fail");
    QVERIFY(error.contains(QLatin1String("finite")));
#endif
}

// 阶7 批3复核五轮（P2-2）：自动检测是原始像素单位启发式——小幅值哨兵 -32768
// 与有效值 0..2 的间隙 32768 低于默认下限 1e6，默认永不检出；noDataMinGap
// 调低下限后可检出（固定阈值定位为"声明格式默认值 + 可调参数"）
void TestTiffLoader::testNoDataGapFloorConfigurable() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("small_sentinel.tiff");
    cv::Mat img(10, 10, CV_32F);
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < 10; ++x) {
            img.at<float>(y, x) = (x < 7) ? -32768.0f : static_cast<float>(x - 7); // 70% 哨兵 + 0..2
        }
    }
    QVERIFY(cv::imwrite(path.toStdString(), img));

    PointCloudData data;
    QString error;
    TiffLoader::Config defaults;
    QVERIFY2(TiffLoader::load(path, data, error, defaults), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 100); // 默认下限：间隙 32768 < 1e6 → 不检出

    TiffLoader::Config tuned;
    tuned.noDataMinGap = 1000.0;
    QVERIFY2(TiffLoader::load(path, data, error, tuned), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 30); // 下限调低：哨兵剔除

    TiffLoader::Config badFloor;
    badFloor.noDataMinGap = std::numeric_limits<double>::quiet_NaN();
    QVERIFY2(!TiffLoader::load(path, data, error, badFloor), "non-finite floor must fail");
    QVERIFY(error.contains(QLatin1String("noDataMinGap")));

    // 阶7 批3复核六轮（P2-2）：公开 detectNoData 对非法阈值返回 InvalidConfig
    // （失败关闭，外部调用方不得将非法配置误读为"无 NoData"的 None）
    const cv::Mat probe(4, 4, CV_32F, cv::Scalar(1.0f));
    QVERIFY(TiffLoader::detectNoData(probe, std::numeric_limits<double>::quiet_NaN()).status ==
            TiffLoader::NoDataStatus::InvalidConfig);
    QVERIFY(TiffLoader::detectNoData(probe, -1.0).status == TiffLoader::NoDataStatus::InvalidConfig);
    QVERIFY(TiffLoader::detectNoData(probe, 1000.0).status == TiffLoader::NoDataStatus::None);
#endif
}

// 阶7 批3复核五轮（P1-1）：双侧极值同满足判据（两值图）——load 必须失败关闭
// 并提示显式哨兵，不得按分布猜测；显式 invalidValue 解除歧义
void TestTiffLoader::testAmbiguousNoDataFailsLoad() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("two_value.tiff");
    cv::Mat img(10, 10, CV_32F);
    for (int y = 0; y < 10; ++y) {
        for (int x = 0; x < 10; ++x) {
            img.at<float>(y, x) = (x < 5) ? 0.0f : 3000000.0f; // 50/50 两值，间隙 3e6 > 1e6
        }
    }
    QVERIFY(cv::imwrite(path.toStdString(), img));

    PointCloudData data;
    QString error;
    TiffLoader::Config config;
    QVERIFY2(!TiffLoader::load(path, data, error, config), "ambiguous must fail load");
    QVERIFY(error.contains(QLatin1String("Ambiguous")));

    TiffLoader::Config explicitCfg;
    explicitCfg.invalidValue = 0.0; // 显式哨兵解除歧义
    QVERIFY2(TiffLoader::load(path, data, error, explicitCfg), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 50);
#endif
}

void TestTiffLoader::testFromMatMatchesLoadAndSinglePassNoData() {
#ifndef DEEPLUX_HAS_OPENCV
    QSKIP("OpenCV not available");
#else
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path32 = dir.filePath("nodata_reversed.tiff");
    cv::Mat f32(5, 5, CV_32F);
    const float noData = -21474836.0f;
    // 最大值、次小值先出现，哨兵在中间出现，验证单趟极值+次极值统计正确性
    for (int i = 0; i < 25; ++i) {
        f32.at<float>(i / 5, i % 5) = (i >= 5 && i < 22) ? noData : static_cast<float>(25 - i);
    }
    QVERIFY(cv::imwrite(path32.toStdString(), f32));

    PointCloudData fromDisk;
    PointCloudData fromMemory;
    QString error;
    QVERIFY2(TiffLoader::load(path32, fromDisk, error), qPrintable(error));
    QVERIFY2(TiffLoader::fromMat(f32, fromMemory, error), qPrintable(error));
    QCOMPARE(fromMemory.points.size(), fromDisk.points.size());
    QCOMPARE(fromMemory.points.size(), size_t(8));
    QCOMPARE(fromMemory.points.front(), fromDisk.points.front());
    QCOMPARE(fromMemory.points.back(), fromDisk.points.back());

    cv::Mat rgb16(2, 2, CV_16UC3, cv::Scalar(100, 20000, 65535));
    const QString pathRgb16 = dir.filePath("rgb16_from_mat.tiff");
    QVERIFY(cv::imwrite(pathRgb16.toStdString(), rgb16));
    QVERIFY2(TiffLoader::load(pathRgb16, fromDisk, error), qPrintable(error));
    QVERIFY2(TiffLoader::fromMat(rgb16, fromMemory, error), qPrintable(error));
    QCOMPARE(fromMemory.points.size(), fromDisk.points.size());
    QCOMPARE(fromMemory.colors.size(), fromDisk.colors.size());
    QVERIFY((fromMemory.colors.front() - fromDisk.colors.front()).norm() < 1e-6);
#endif
}

QTEST_MAIN(TestTiffLoader)
#include "test_tiffloader.moc"
