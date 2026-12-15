#include <QtTest/QtTest>
#include <core/model/ImageData.h>
#include <limits>

using namespace DeepLux;

class TestImageData : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void cleanupTestCase();

    void testDefaultConstructor();
    void testQImageConstructor();
    void testCopyConstructor();
    void testMoveConstructor();
    void testCopyAssignment();
    void testMoveAssignment();
    void testImageDimensions();
    void testMetadata();
    void testTimestamp();
    void testSerialization();
    void testToQImage();
    void testIsValid();
    void testIsEmpty();
    void testMovedFromAndClearSafe();

#ifdef DEEPLUX_HAS_OPENCV
    void testMatConstructor();
    void testToMat();
    void testHasMat();
    void testToQImageHandles16BitSignedAndNonFinite();
    void testToQImageFormatsAndLazySetQImage();
#endif

private:
};

void TestImageData::initTestCase() {
    qDebug() << "=== TestImageData Start ===";
}

void TestImageData::cleanupTestCase() {
    qDebug() << "=== TestImageData End ===";
}

void TestImageData::testDefaultConstructor() {
    ImageData img;
    QVERIFY(!img.isValid());
    QVERIFY(img.isEmpty());
    QVERIFY(img.width() == 0);
    QVERIFY(img.height() == 0);
}

void TestImageData::testQImageConstructor() {
    QImage img(100, 200, QImage::Format_Grayscale8);
    img.fill(Qt::black);

    ImageData imageData(img);

    QVERIFY(imageData.isValid());
    QVERIFY(!imageData.isEmpty());
    QVERIFY(imageData.width() == 100);
    QVERIFY(imageData.height() == 200);
}

void TestImageData::testCopyConstructor() {
    QImage img(50, 50, QImage::Format_Grayscale8);
    img.fill(Qt::white);

    ImageData original(img);
    original.setData("key", "value");
    original.setTimestamp(12345);

    ImageData copy(original);

    QVERIFY(copy.isValid());
    QVERIFY(copy.width() == original.width());
    QVERIFY(copy.height() == original.height());
    QVERIFY(copy.data("key").toString() == "value");
    QVERIFY(copy.timestamp() == 12345);
}

void TestImageData::testMoveConstructor() {
    QImage img(50, 50, QImage::Format_Grayscale8);
    img.fill(Qt::red);

    ImageData original(img);
    original.setData("key", "value");

    ImageData moved(std::move(original));

    QVERIFY(moved.isValid());
    QVERIFY(moved.width() == 50);
    QVERIFY(moved.data("key").toString() == "value");

    // 移动后的源对象仍可安全查询、拷贝与复用（不得空解引用 m_impl）。
    QVERIFY(!original.isValid());
    QVERIFY(original.isEmpty());
    QCOMPARE(original.width(), 0);
    QVERIFY(original.toQImage().isNull());
    ImageData copyFromMoved(original);
    QVERIFY(!copyFromMoved.isValid());
    original.setData("reused", 7);
    QCOMPARE(original.data("reused").toInt(), 7);
}

void TestImageData::testMovedFromAndClearSafe() {
    ImageData rgb(16, 12, 3);
    QVERIFY(rgb.isValid());
    QCOMPARE(rgb.channels(), 3);
    rgb.setQImage(QImage());
    QVERIFY(!rgb.isValid());
#ifdef DEEPLUX_HAS_OPENCV
    QVERIFY(!rgb.hasMat());
    QVERIFY(rgb.toMat().empty());
#endif
}

void TestImageData::testCopyAssignment() {
    QImage img(75, 75, QImage::Format_Grayscale8);
    img.fill(Qt::blue);

    ImageData original(img);
    original.setData("testKey", "testValue");

    ImageData copy;
    copy = original;

    QVERIFY(copy.isValid());
    QVERIFY(copy.width() == 75);
    QVERIFY(copy.height() == 75);
    QVERIFY(copy.data("testKey").toString() == "testValue");
}

void TestImageData::testMoveAssignment() {
    QImage img(80, 80, QImage::Format_Grayscale8);
    img.fill(Qt::green);

    ImageData original(img);
    original.setData("moveKey", "moveValue");

    ImageData moved;
    moved = std::move(original);

    QVERIFY(moved.isValid());
    QVERIFY(moved.width() == 80);
    QVERIFY(moved.data("moveKey").toString() == "moveValue");
}

void TestImageData::testImageDimensions() {
    QImage img(320, 240, QImage::Format_RGB32);
    ImageData imageData(img);

    QVERIFY(imageData.width() == 320);
    QVERIFY(imageData.height() == 240);
}

void TestImageData::testMetadata() {
    ImageData img;

    // Test setData and data
    img.setData("stringKey", "stringValue");
    img.setData("intKey", 42);
    img.setData("doubleKey", 3.14);

    QVERIFY(img.hasData("stringKey"));
    QVERIFY(img.hasData("intKey"));
    QVERIFY(img.hasData("doubleKey"));

    QCOMPARE(img.data("stringKey").toString(), QString("stringValue"));
    QCOMPARE(img.data("intKey").toInt(), 42);
    QVERIFY(qAbs(img.data("doubleKey").toDouble() - 3.14) < 0.001);

    // Test removeData
    img.removeData("stringKey");
    QVERIFY(!img.hasData("stringKey"));

    // Test allData
    QMap<QString, QVariant> allData = img.allData();
    QVERIFY(allData.contains("intKey"));
    QVERIFY(allData.contains("doubleKey"));

    // Test clearData
    img.clearData();
    QVERIFY(img.allData().isEmpty());
}

void TestImageData::testTimestamp() {
    ImageData img;

    qint64 testTimestamp = 1234567890;
    img.setTimestamp(testTimestamp);

    QVERIFY(img.timestamp() == testTimestamp);
}

void TestImageData::testSerialization() {
    QImage img(100, 100, QImage::Format_Grayscale8);
    img.fill(Qt::white);

    ImageData original(img);
    original.setData("meta", "test");

    QByteArray serialized = original.toByteArray();
    QVERIFY(!serialized.isEmpty());

    ImageData restored = ImageData::fromByteArray(serialized);
    QVERIFY(restored.isValid());
    QVERIFY(restored.width() == original.width());
    QVERIFY(restored.height() == original.height());
}

void TestImageData::testToQImage() {
    QImage img(150, 150, QImage::Format_Grayscale8);
    img.fill(Qt::gray);

    ImageData imageData(img);
    QImage converted = imageData.toQImage();

    QVERIFY(!converted.isNull());
    QVERIFY(converted.width() == 150);
    QVERIFY(converted.height() == 150);
}

void TestImageData::testIsValid() {
    ImageData emptyImg;
    QVERIFY(!emptyImg.isValid());

    QImage validImg(10, 10, QImage::Format_Grayscale8);
    ImageData validImageData(validImg);
    QVERIFY(validImageData.isValid());
}

void TestImageData::testIsEmpty() {
    ImageData emptyImg;
    QVERIFY(emptyImg.isEmpty());

    QImage validImg(10, 10, QImage::Format_Grayscale8);
    ImageData validImageData(validImg);
    QVERIFY(!validImageData.isEmpty());
}

#ifdef DEEPLUX_HAS_OPENCV
void TestImageData::testMatConstructor() {
    cv::Mat mat(100, 200, CV_8UC1, cv::Scalar(128));

    ImageData imageData(mat);

    QVERIFY(imageData.isValid());
    QVERIFY(imageData.width() == 200);
    QVERIFY(imageData.height() == 100);
}

void TestImageData::testToMat() {
    QImage img(100, 100, QImage::Format_Grayscale8);
    img.fill(Qt::white);

    ImageData imageData(img);
    cv::Mat mat = imageData.toMat();

    QVERIFY(!mat.empty());
    QVERIFY(mat.cols == 100);
    QVERIFY(mat.rows == 100);
}

void TestImageData::testHasMat() {
    ImageData emptyImg;
    QVERIFY(!emptyImg.hasMat());

    QImage img(50, 50, QImage::Format_Grayscale8);
    ImageData imageData(img);
    QVERIFY(imageData.hasMat());
}

void TestImageData::testToQImageHandles16BitSignedAndNonFinite() {
    cv::Mat u16(4, 4, CV_16UC1, cv::Scalar(1000));
    u16.at<quint16>(0, 0) = 60000;
    const QImage q16 = ImageData(u16).toQImage();
    QVERIFY(!q16.isNull());
    QCOMPARE(q16.width(), 4);
    QCOMPARE(q16.height(), 4);

    cv::Mat s16(4, 4, CV_16SC1, cv::Scalar(-200));
    s16.at<qint16>(1, 1) = 400;
    const QImage qs16 = ImageData(s16).toQImage();
    QVERIFY(!qs16.isNull());

    cv::Mat f32(4, 4, CV_32FC1, cv::Scalar(10.0f));
    f32.at<float>(0, 0) = std::numeric_limits<float>::quiet_NaN();
    f32.at<float>(0, 1) = std::numeric_limits<float>::infinity();
    f32.at<float>(1, 1) = 20.0f;
    const QImage qf32 = ImageData(f32).toQImage();
    QVERIFY(!qf32.isNull());
}

void TestImageData::testToQImageFormatsAndLazySetQImage() {
    cv::Mat gray(3, 5, CV_8UC1);
    for (int y = 0; y < gray.rows; ++y) {
        for (int x = 0; x < gray.cols; ++x) {
            gray.at<uchar>(y, x) = static_cast<uchar>(y * 10 + x + 1);
        }
    }
    const QImage qGray = ImageData(gray).toQImage();
    QCOMPARE(qGray.format(), QImage::Format_Grayscale8);
    QCOMPARE(qGray.size(), QSize(5, 3));
    for (int y = 0; y < gray.rows; ++y) {
        const uchar* line = qGray.constScanLine(y);
        for (int x = 0; x < gray.cols; ++x) {
            QCOMPARE(line[x], gray.at<uchar>(y, x));
        }
    }

    // Odd width (5) ensures Format_RGB888 4-byte scanline padding is handled properly.
    cv::Mat bgr(2, 5, CV_8UC3, cv::Scalar(10, 20, 30)); // B=10, G=20, R=30
    bgr.at<cv::Vec3b>(1, 4) = cv::Vec3b(40, 50, 60);
    const QImage qRgb = ImageData(bgr).toQImage();
    QCOMPARE(qRgb.format(), QImage::Format_RGB888);
    QCOMPARE(qRgb.pixelColor(0, 0), QColor(30, 20, 10));
    QCOMPARE(qRgb.pixelColor(4, 1), QColor(60, 50, 40));

    // Non-continuous ROI CV_16UC1 and CV_32FC1 with NaN/Inf.
    cv::Mat u16Full(6, 6, CV_16UC1, cv::Scalar(999));
    cv::Mat u16Roi = u16Full(cv::Rect(1, 1, 4, 4));
    u16Roi.setTo(cv::Scalar(100));
    u16Roi.at<quint16>(2, 3) = 300;
    const QImage q16Roi = ImageData(u16Roi).toQImage();
    QCOMPARE(q16Roi.format(), QImage::Format_Grayscale8);
    QCOMPARE(int(q16Roi.constScanLine(0)[0]), 0);
    QCOMPARE(int(q16Roi.constScanLine(2)[3]), 255);

    cv::Mat f32Full(6, 6, CV_32FC1, cv::Scalar(999.0f));
    cv::Mat f32Roi = f32Full(cv::Rect(1, 1, 4, 4));
    f32Roi.setTo(cv::Scalar(10.0f));
    f32Roi.at<float>(0, 0) = std::numeric_limits<float>::quiet_NaN();
    f32Roi.at<float>(0, 1) = std::numeric_limits<float>::infinity();
    f32Roi.at<float>(2, 3) = 20.0f;
    const QImage qf32Roi = ImageData(f32Roi).toQImage();
    QCOMPARE(qf32Roi.format(), QImage::Format_Grayscale8);
    QCOMPARE(int(qf32Roi.constScanLine(0)[0]), 0);
    QCOMPARE(int(qf32Roi.constScanLine(0)[1]), 0);
    QCOMPARE(int(qf32Roi.constScanLine(1)[0]), 0);
    QCOMPARE(int(qf32Roi.constScanLine(2)[3]), 255);

    QImage rgbImg(5, 3, QImage::Format_RGB888);
    rgbImg.fill(QColor(12, 34, 56));
    rgbImg.setPixelColor(4, 2, QColor(200, 150, 100));
    ImageData lazyRgb(rgbImg);
    QCOMPARE(lazyRgb.format(), QStringLiteral("rgb"));
    QCOMPARE(lazyRgb.channels(), 3);
    QVERIFY(lazyRgb.hasMat());
    const cv::Mat converted = lazyRgb.toMat();
    QCOMPARE(converted.type(), CV_8UC3);
    QCOMPARE(converted.at<cv::Vec3b>(0, 0), cv::Vec3b(56, 34, 12));
    QCOMPARE(converted.at<cv::Vec3b>(2, 4), cv::Vec3b(100, 150, 200));
}
#endif

QTEST_MAIN(TestImageData)
#include "test_imagedata.moc"
