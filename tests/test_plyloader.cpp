#include <QDataStream>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtTest/QtTest>
#include <core/io/PlyLoader.h>

using namespace DeepLux;

class TestPlyLoader : public QObject {
    Q_OBJECT

private slots:
    void testAsciiRgbPropertiesPopulateColors();
    void testTruncatedAsciiFailsWithoutPartialCloud();
    void testTruncatedBinaryFailsWithoutPartialCloud();
    void testCompleteBinaryLoads();
    void testMalformedNonVertexElementIsRejected();
    void testFloat32OverflowIsRejected();
    void testTrailingElementPayloadMustBeComplete();
    void testLargeAsciiAndBinaryWithNormalsAndTrailingFace();
};

void TestPlyLoader::testAsciiRgbPropertiesPopulateColors() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const QString path = dir.filePath("rgb.ply");
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));

    QTextStream out(&file);
    out << "ply\n"
        << "format ascii 1.0\n"
        << "element vertex 2\n"
        << "property float x\n"
        << "property float y\n"
        << "property float z\n"
        << "property uchar red\n"
        << "property uchar green\n"
        << "property uchar blue\n"
        << "end_header\n"
        << "0 1 2 255 128 0\n"
        << "3 4 5 0 64 255\n";
    file.close();

    PointCloudData data;
    QString error;
    QVERIFY2(PlyLoader::load(path, data, error), qPrintable(error));

    QCOMPARE(static_cast<int>(data.points.size()), 2);
    QVERIFY(data.hasColors());
    QCOMPARE(static_cast<int>(data.colors.size()), 2);

    QVERIFY(qAbs(data.colors[0].x() - 1.0) < 1e-6);
    QVERIFY(qAbs(data.colors[0].y() - (128.0 / 255.0)) < 1e-6);
    QVERIFY(qAbs(data.colors[0].z()) < 1e-6);
    QVERIFY(qAbs(data.colors[1].x()) < 1e-6);
    QVERIFY(qAbs(data.colors[1].y() - (64.0 / 255.0)) < 1e-6);
    QVERIFY(qAbs(data.colors[1].z() - 1.0) < 1e-6);
}

void TestPlyLoader::testTruncatedAsciiFailsWithoutPartialCloud() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("truncated-ascii.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("ply\nformat ascii 1.0\nelement vertex 2\nproperty float x\nproperty float y\nproperty float z\n"
               "end_header\n0 1 2\n");
    file.close();

    PointCloudData data;
    data.points.push_back(Eigen::Vector3d(99, 99, 99));
    QString error;
    QVERIFY(!PlyLoader::load(path, data, error));
    QVERIFY(error.contains(QStringLiteral("truncated")));
    QVERIFY(data.points.empty());
}

void TestPlyLoader::testTruncatedBinaryFailsWithoutPartialCloud() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("truncated-binary.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("ply\nformat binary_little_endian 1.0\nelement vertex 2\nproperty float x\nproperty float y\n"
               "property float z\nend_header\n");
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream << 1.0f << 2.0f << 3.0f << 4.0f;
    file.close();

    PointCloudData data;
    data.points.push_back(Eigen::Vector3d(99, 99, 99));
    QString error;
    QVERIFY(!PlyLoader::load(path, data, error));
    QVERIFY(error.contains(QStringLiteral("truncated")));
    QVERIFY(data.points.empty());
}

void TestPlyLoader::testCompleteBinaryLoads() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("complete-binary.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("ply\nformat binary_little_endian 1.0\nelement vertex 2\nproperty float x\nproperty float y\n"
               "property float z\nend_header\n");
    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
    stream << 1.0f << 2.0f << 3.0f << 4.0f << 5.0f << 6.0f;
    file.close();

    PointCloudData data;
    QString error;
    QVERIFY2(PlyLoader::load(path, data, error), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 2);
    QCOMPARE(data.points[0].x(), 1.0);
    QCOMPARE(data.points[1].z(), 6.0);
}

void TestPlyLoader::testMalformedNonVertexElementIsRejected() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("malformed-element.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("ply\nformat ascii 1.0\nelement vertex 1\nproperty float x\nproperty float y\nproperty float z\n"
               "element face nope\nproperty list uchar int vertex_indices\nend_header\n0 1 2\n");
    file.close();

    PointCloudData data;
    QString error;
    QVERIFY(!PlyLoader::load(path, data, error));
    QVERIFY(error.contains(QStringLiteral("element")));
    QVERIFY(data.points.empty());
}

void TestPlyLoader::testFloat32OverflowIsRejected() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("float32-overflow.ply"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
    file.write("ply\nformat ascii 1.0\nelement vertex 1\nproperty float32 x\nproperty float y\nproperty float z\n"
               "end_header\n1e300 1 2\n");
    file.close();

    PointCloudData data;
    QString error;
    QVERIFY(!PlyLoader::load(path, data, error));
    QVERIFY(error.contains(QStringLiteral("invalid scalar")));
    QVERIFY(data.points.empty());
}

void TestPlyLoader::testTrailingElementPayloadMustBeComplete() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QByteArray header = QByteArrayLiteral(
        "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\n"
        "element face 1\nproperty list uchar int vertex_indices\nend_header\n");
    const QString validPath = dir.filePath(QStringLiteral("complete-face.ply"));
    QFile validFile(validPath);
    QVERIFY(validFile.open(QIODevice::WriteOnly | QIODevice::Text));
    validFile.write(header + QByteArrayLiteral("0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n"));
    validFile.close();

    PointCloudData data;
    QString error;
    QVERIFY2(PlyLoader::load(validPath, data, error), qPrintable(error));
    QCOMPARE(static_cast<int>(data.points.size()), 3);

    const QString truncatedPath = dir.filePath(QStringLiteral("truncated-face.ply"));
    QFile truncatedFile(truncatedPath);
    QVERIFY(truncatedFile.open(QIODevice::WriteOnly | QIODevice::Text));
    truncatedFile.write(header + QByteArrayLiteral("0 0 0\n1 0 0\n0 1 0\n"));
    truncatedFile.close();

    QVERIFY(!PlyLoader::load(truncatedPath, data, error));
    QVERIFY(error.contains(QStringLiteral("truncated")) || error.contains(QStringLiteral("malformed")));
    QVERIFY(data.points.empty());
}

void TestPlyLoader::testLargeAsciiAndBinaryWithNormalsAndTrailingFace() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    constexpr int count = 5000;

    const QString asciiPath = dir.filePath(QStringLiteral("large_ascii.ply"));
    {
        QFile file(asciiPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QByteArray buf;
        buf.reserve(count * 48);
        buf += "ply\r\nformat ascii 1.0\r\n"
               "element vertex 5000\r\n"
               "property float x\r\nproperty float y\r\nproperty float z\r\n"
               "property float nx\r\nproperty float ny\r\nproperty float nz\r\n"
               "property uchar red\r\nproperty uchar green\r\nproperty uchar blue\r\n"
               "element face 1\r\n"
               "property list uchar int vertex_indices\r\n"
               "end_header\r\n";
        for (int i = 0; i < count; ++i) {
            buf += QByteArray("+") + QByteArray::number(i * 0.5, 'f', 2) + " " + QByteArray::number(-i * 0.25, 'f', 2) +
                   " +1.50 0 0 1 " + QByteArray::number(i % 256) + " 128 255\r\n";
        }
        buf += "3 0 1 2\r\n";
        QCOMPARE(file.write(buf), qint64(buf.size()));
    }

    PointCloudData asciiCloud;
    QString error;
    QVERIFY2(PlyLoader::load(asciiPath, asciiCloud, error), qPrintable(error));
    QCOMPARE(static_cast<int>(asciiCloud.points.size()), count);
    QVERIFY(asciiCloud.hasNormals());
    QVERIFY(asciiCloud.hasColors());
    QCOMPARE(asciiCloud.points[1234].x(), 1234 * 0.5);
    QCOMPARE(asciiCloud.points[1234].y(), -1234 * 0.25);
    QCOMPARE(asciiCloud.points[1234].z(), 1.5);
    QCOMPARE(asciiCloud.normals[1234].z(), 1.0);
    QVERIFY(qAbs(asciiCloud.colors[1234].x() - ((1234 % 256) / 255.0)) < 1e-6);
    QCOMPARE(asciiCloud.colors[1234].z(), 1.0);

    const QString binPath = dir.filePath(QStringLiteral("large_binary.ply"));
    {
        QFile file(binPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("ply\nformat binary_little_endian 1.0\n"
                   "element vertex 5000\n"
                   "property float x\nproperty float y\nproperty float z\n"
                   "property float nx\nproperty float ny\nproperty float nz\n"
                   "property uchar red\nproperty uchar green\r\nproperty uchar blue\n"
                   "element face 1\nproperty list uchar int vertex_indices\nend_header\n");
        QDataStream stream(&file);
        stream.setByteOrder(QDataStream::LittleEndian);
        stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
        for (int i = 0; i < count; ++i) {
            stream << static_cast<float>(i * 0.5f) << static_cast<float>(-i * 0.25f) << 1.5f << 0.0f << 0.0f << 1.0f
                   << static_cast<quint8>(i % 256) << static_cast<quint8>(128) << static_cast<quint8>(255);
        }
        stream << static_cast<quint8>(3) << qint32(0) << qint32(1) << qint32(2);
    }

    PointCloudData binCloud;
    QVERIFY2(PlyLoader::load(binPath, binCloud, error), qPrintable(error));
    QCOMPARE(static_cast<int>(binCloud.points.size()), count);
    QVERIFY(binCloud.hasNormals());
    QVERIFY(binCloud.hasColors());
    QCOMPARE(binCloud.points[4321], asciiCloud.points[4321]);
    QCOMPARE(binCloud.normals[4321], asciiCloud.normals[4321]);
    QVERIFY((binCloud.colors[4321] - asciiCloud.colors[4321]).norm() < 1e-6);
}

QTEST_MAIN(TestPlyLoader)
#include "test_plyloader.moc"
