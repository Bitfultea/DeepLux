#include "GlStartup.h"

#include <QApplication>
#include <QDebug>
#include <QOpenGLContext>
#include <QOpenGLWidget>
#include <QSurfaceFormat>
#include <QtGlobal>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#ifdef Q_OS_LINUX
#include <limits.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace DeepLux {
namespace {

bool probeOpenGLWidget(int argc, char* argv[]) {
    QApplication app(argc, argv);

    QSurfaceFormat defaultFormat;
    defaultFormat.setVersion(2, 1);
    defaultFormat.setProfile(QSurfaceFormat::NoProfile);
    defaultFormat.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(defaultFormat);

    class ProbeWidget : public QOpenGLWidget {
    public:
        explicit ProbeWidget(QWidget* parent = nullptr) : QOpenGLWidget(parent) {
            QSurfaceFormat format;
            format.setVersion(2, 1);
            format.setProfile(QSurfaceFormat::NoProfile);
            format.setDepthBufferSize(24);
            format.setStencilBufferSize(8);
            setFormat(format);
            resize(64, 64);
            show();
        }

        bool initialized() const {
            return m_initialized;
        }

    protected:
        void initializeGL() override {
            m_initialized = true;
        }
        void paintGL() override {}

    private:
        bool m_initialized = false;
    };

    ProbeWidget widget;
    for (int i = 0; i < 30; ++i) {
        app.processEvents();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    const bool usable = widget.initialized() && widget.isValid() && widget.context() && widget.context()->isValid();
    widget.hide();
    return usable;
}

#ifdef Q_OS_LINUX
bool runSelfGlProbe(const QByteArray& vendor) {
    char executablePath[PATH_MAX] = {};
    const ssize_t length = ::readlink("/proc/self/exe", executablePath, sizeof(executablePath) - 1);
    if (length <= 0) {
        return false;
    }
    executablePath[length] = '\0';

    const pid_t pid = ::fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        if (vendor.isEmpty()) {
            ::unsetenv("__GLX_VENDOR_LIBRARY_NAME");
        } else {
            ::setenv("__GLX_VENDOR_LIBRARY_NAME", vendor.constData(), 1);
        }
        std::freopen("/dev/null", "w", stdout);
        std::freopen("/dev/null", "w", stderr);
        ::execl(executablePath, executablePath, "--gl-probe", static_cast<char*>(nullptr));
        ::_exit(127);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
#endif

} // namespace

int runGlProbeMode(int argc, char* argv[]) {
    return probeOpenGLWidget(argc, argv) ? 0 : 2;
}

GlStartupResult configureLinuxGlStartup() {
    GlStartupResult result;

#ifndef Q_OS_LINUX
    result.decision.mode = GlVendorMode::System;
    result.decision.reason = QStringLiteral("OpenGL vendor selection is Linux-only");
    result.glUsable = true;
    result.message = QStringLiteral("OpenGL 使用平台默认配置。");
    return result;
#else
    result.decision = decideLinuxGlVendor(qgetenv("DEEPLUX_GL_VENDOR"), qgetenv("__GLX_VENDOR_LIBRARY_NAME"));

    if (result.decision.mode == GlVendorMode::Auto) {
        if (runSelfGlProbe(QByteArray())) {
            result.decision.mode = GlVendorMode::System;
            result.decision.vendor.clear();
            result.decision.reason = QStringLiteral("system GLX probe succeeded");
            result.glUsable = true;
        } else if (runSelfGlProbe(QByteArrayLiteral("mesa"))) {
            result.decision.mode = GlVendorMode::Mesa;
            result.decision.vendor = QByteArrayLiteral("mesa");
            result.decision.reason = QStringLiteral("system GLX probe failed; Mesa fallback succeeded");
            result.glUsable = true;
        } else {
            result.decision.mode = GlVendorMode::System;
            result.decision.vendor.clear();
            result.decision.reason = QStringLiteral("system and Mesa GLX probes both failed");
            result.glUsable = false;
        }
    } else {
        result.glUsable = runSelfGlProbe(result.decision.vendor);
    }

    applyLinuxGlVendor(result.decision);

    const QString vendorText = result.decision.vendor.isEmpty()
                                   ? QStringLiteral("system default")
                                   : QString::fromLatin1(result.decision.vendor.constData());
    if (result.glUsable) {
        result.message = QStringLiteral("OpenGL 自检通过，GLX vendor：%1。").arg(vendorText);
    } else {
        result.message = QStringLiteral("3D 视图不可用：OpenGL 上下文创建失败。2D 图像与流程运行不受影响；"
                                        "请检查显卡驱动或远程 X 的 GLX 配置，也可用 glxinfo -B 诊断。");
    }

    qDebug() << "OpenGL startup check:" << result.message << "reason:" << result.decision.reason
             << "mode:" << static_cast<int>(result.decision.mode);
    return result;
#endif
}

} // namespace DeepLux
