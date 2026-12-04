#include <QtTest/QtTest>
#include <core/platform/GlEnvironment.h>

using namespace DeepLux;

class TestGlEnvironment : public QObject {
    Q_OBJECT

private slots:
    void testAutoWhenNoVendorConfigured();
    void testExistingVendorIsPreserved();
    void testExplicitMesaOverridesExistingVendor();
    void testExplicitSystemClearsVendor();
    void testExplicitCustomVendor();
    void testApplyUpdatesEnvironment();
};

void TestGlEnvironment::testAutoWhenNoVendorConfigured() {
    const GlVendorDecision decision = decideLinuxGlVendor(QByteArray(), QByteArray());
    QCOMPARE(static_cast<int>(decision.mode), static_cast<int>(GlVendorMode::Auto));
    QVERIFY(decision.vendor.isEmpty());
    QVERIFY(!decision.reason.isEmpty());
}

void TestGlEnvironment::testExistingVendorIsPreserved() {
    const GlVendorDecision decision = decideLinuxGlVendor(QByteArray(), QByteArrayLiteral("mesa"));
    QCOMPARE(static_cast<int>(decision.mode), static_cast<int>(GlVendorMode::Custom));
    QCOMPARE(decision.vendor, QByteArrayLiteral("mesa"));
}

void TestGlEnvironment::testExplicitMesaOverridesExistingVendor() {
    const GlVendorDecision decision = decideLinuxGlVendor(QByteArrayLiteral("mesa"), QByteArrayLiteral("nvidia"));
    QCOMPARE(static_cast<int>(decision.mode), static_cast<int>(GlVendorMode::Mesa));
    QCOMPARE(decision.vendor, QByteArrayLiteral("mesa"));
}

void TestGlEnvironment::testExplicitSystemClearsVendor() {
    const GlVendorDecision decision = decideLinuxGlVendor(QByteArrayLiteral("system"), QByteArrayLiteral("mesa"));
    QCOMPARE(static_cast<int>(decision.mode), static_cast<int>(GlVendorMode::System));
    QVERIFY(decision.vendor.isEmpty());
}

void TestGlEnvironment::testExplicitCustomVendor() {
    const GlVendorDecision decision = decideLinuxGlVendor(QByteArrayLiteral("nvidia"), QByteArray());
    QCOMPARE(static_cast<int>(decision.mode), static_cast<int>(GlVendorMode::Custom));
    QCOMPARE(decision.vendor, QByteArrayLiteral("nvidia"));
}

void TestGlEnvironment::testApplyUpdatesEnvironment() {
    const QByteArray original = qgetenv("__GLX_VENDOR_LIBRARY_NAME");
    const bool hadOriginal = !original.isEmpty();

    GlVendorDecision decision;
    decision.mode = GlVendorMode::Mesa;
    decision.vendor = QByteArrayLiteral("mesa");
    applyLinuxGlVendor(decision);
    QCOMPARE(qgetenv("__GLX_VENDOR_LIBRARY_NAME"), QByteArrayLiteral("mesa"));

    decision.mode = GlVendorMode::System;
    decision.vendor.clear();
    applyLinuxGlVendor(decision);
    QVERIFY(qgetenv("__GLX_VENDOR_LIBRARY_NAME").isEmpty());

    if (hadOriginal) {
        qputenv("__GLX_VENDOR_LIBRARY_NAME", original);
    } else {
        qunsetenv("__GLX_VENDOR_LIBRARY_NAME");
    }
}

QTEST_MAIN(TestGlEnvironment)
#include "test_glenvironment.moc"
