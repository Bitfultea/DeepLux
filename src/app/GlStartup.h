#pragma once

#include "core/platform/GlEnvironment.h"

#include <QString>

namespace DeepLux {

struct GlStartupResult {
    GlVendorDecision decision;
    bool glUsable = false;
    QString message;
};

/**
 * @brief Handle the internal `--gl-probe` child-process mode.
 *
 * Returns -1 when the current invocation is not a probe. Otherwise the
 * process calls QApplication::exit() indirectly by returning the probe result
 * from main().
 */
int runGlProbeMode(int argc, char* argv[]);

/**
 * @brief Choose and apply the Linux GLX vendor policy before QApplication.
 */
GlStartupResult configureLinuxGlStartup();

} // namespace DeepLux
