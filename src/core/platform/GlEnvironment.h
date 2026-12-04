#pragma once

#include <QByteArray>
#include <QString>

namespace DeepLux {

enum class GlVendorMode {
    Auto,   ///< Probe the system default first, then fall back to Mesa on Linux.
    System, ///< Leave __GLX_VENDOR_LIBRARY_NAME unset.
    Mesa,   ///< Force the Mesa GLX vendor library.
    Custom  ///< Use an explicitly named GLX vendor library.
};

struct GlVendorDecision {
    GlVendorMode mode = GlVendorMode::Auto;
    QByteArray vendor;
    QString reason;
};

/**
 * @brief Decide which GLX vendor policy should be applied.
 *
 * The function is intentionally side-effect free so it can be unit tested in
 * isolation. @p explicitVendor comes from DEEPLUX_GL_VENDOR and
 * @p existingVendor from __GLX_VENDOR_LIBRARY_NAME.
 */
GlVendorDecision decideLinuxGlVendor(const QByteArray& explicitVendor, const QByteArray& existingVendor);

/**
 * @brief Apply a decision to the current process environment.
 */
void applyLinuxGlVendor(const GlVendorDecision& decision);

} // namespace DeepLux
