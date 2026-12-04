#include "GlEnvironment.h"

#include <QDebug>

namespace DeepLux {

GlVendorDecision decideLinuxGlVendor(const QByteArray& explicitVendor, const QByteArray& existingVendor) {
    GlVendorDecision decision;

    if (!explicitVendor.isEmpty()) {
        const QByteArray normalized = explicitVendor.trimmed().toLower();
        if (normalized == QByteArrayLiteral("auto")) {
            decision.mode = GlVendorMode::Auto;
            decision.reason = QStringLiteral("DEEPLUX_GL_VENDOR=auto: probe system, then Mesa");
        } else if (normalized == QByteArrayLiteral("system")) {
            decision.mode = GlVendorMode::System;
            decision.reason = QStringLiteral("DEEPLUX_GL_VENDOR=system: keep system default");
        } else if (normalized == QByteArrayLiteral("mesa")) {
            decision.mode = GlVendorMode::Mesa;
            decision.vendor = QByteArrayLiteral("mesa");
            decision.reason = QStringLiteral("DEEPLUX_GL_VENDOR=mesa: explicit compatibility mode");
        } else {
            decision.mode = GlVendorMode::Custom;
            decision.vendor = explicitVendor;
            decision.reason =
                QStringLiteral("DEEPLUX_GL_VENDOR=%1: explicit vendor").arg(QString::fromLatin1(explicitVendor));
        }
        return decision;
    }

    if (!existingVendor.isEmpty()) {
        decision.mode = GlVendorMode::Custom;
        decision.vendor = existingVendor;
        decision.reason = QStringLiteral("preserve existing __GLX_VENDOR_LIBRARY_NAME");
        return decision;
    }

    decision.mode = GlVendorMode::Auto;
    decision.reason = QStringLiteral("no vendor configured: probe system, then Mesa");
    return decision;
}

void applyLinuxGlVendor(const GlVendorDecision& decision) {
    switch (decision.mode) {
    case GlVendorMode::System:
    case GlVendorMode::Auto:
        qunsetenv("__GLX_VENDOR_LIBRARY_NAME");
        break;
    case GlVendorMode::Mesa:
    case GlVendorMode::Custom:
        if (!decision.vendor.isEmpty()) {
            qputenv("__GLX_VENDOR_LIBRARY_NAME", decision.vendor);
        } else {
            qunsetenv("__GLX_VENDOR_LIBRARY_NAME");
        }
        break;
    }
}

} // namespace DeepLux
