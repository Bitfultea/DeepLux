#include "GlStartup.h"
#include "core/agent/SamNativeSettings.h"
#include "core/common/CLIHandler.h"
#include "core/manager/ConfigManager.h"
#include "core/manager/PluginManager.h"
#include "core/manager/ProjectManager.h"
#include "core/platform/PathUtils.h"
#include "core/platform/Platform.h"
#include "ui/ThemeManager.h"
#include "ui/views/MainWindow.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QFont>
#include <QIcon>
#include <QMessageBox>
#include <QSurfaceFormat>
#include <QTimer>
#include <cstring>

#ifdef DEEPLUX_HAS_OPENCV
#include <opencv2/opencv.hpp>
#endif

using namespace DeepLux;

void initAppDirectories() {
    PathUtils::ensureDirExists(PathUtils::appDataPath());
    PathUtils::ensureDirExists(PathUtils::configPath());
    PathUtils::ensureDirExists(PathUtils::pluginPath());
    PathUtils::ensureDirExists(PathUtils::logPath());
    PathUtils::ensureDirExists(PathUtils::projectPath());
}

bool checkOpenCV() {
#ifdef DEEPLUX_HAS_OPENCV
    qDebug() << "OpenCV version:" << CV_VERSION;
    return true;
#else
    qDebug() << "OpenCV not available, running in demo mode";
    return true;
#endif
}

void setupStyleSheet(QApplication& app) {
    // 应用级兜底样式：只覆盖无 MainWindow 父级的独立对话框。MainWindow 自身的
    // setStyleSheet(ThemeManager::styleSheet(...)) 优先级更高，负责主窗口全部主题切换。
    const ThemeTokens t = ThemeManager::tokens(false);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    const QString style =
        QString("QMainWindow { background-color: %1; color: %2; }"
                "QWidget { background-color: %3; color: %2; font-family: %4; font-size: %5px; }"
                "QDialog { background-color: %3; color: %2; }"
                "QPushButton, QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { border-radius: %6px; }"
                "QLineEdit:focus, QComboBox:focus, QPushButton:focus "
                "{ border: %7px solid %8; outline: none; }")
            .arg(t.page, t.text1, t.panel, ThemeManager::sansFamily(), QString::number(metrics.baseFontSize),
                 QString::number(metrics.controlRadius), QString::number(metrics.focusWidth), t.focusRing);
    app.setStyleSheet(style);
}

int runCLI(const QStringList& args) {
    CLIHandler& cli = CLIHandler::instance();

    if (!cli.parse(args)) {
        fprintf(stderr, "Error: %s\n\n%s\n", qPrintable(cli.errorString()), qPrintable(cli.helpText()));
        return 1;
    }

    if (cli.command().isEmpty()) {
        // 无命令，显示帮助
        printf("%s\n", qPrintable(cli.helpText()));
        return 0;
    }

    CommandContext ctx;
    ctx.setGuiMode(false);

    ICommand* cmd = cli.findCommand(cli.command());
    if (!cmd) {
        fprintf(stderr, "Error: Command '%s' not found\n", qPrintable(cli.command()));
        return 1;
    }

    int result = cmd->execute(cli.commandArgs(), ctx);

    if (ctx.hasError()) {
        fprintf(stderr, "Error: %s\n", qPrintable(ctx.errorString()));
        return 1;
    }

    return result;
}

int main(int argc, char* argv[]) {
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--gl-probe") == 0) {
            return DeepLux::runGlProbeMode(argc, argv);
        }
    }

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif

    // 构建参数列表
    QStringList args;
    for (int i = 0; i < argc; ++i) {
        args << QString::fromLocal8Bit(argv[i]);
    }

    // 检查是否为纯 CLI 模式
    bool forceCLI = args.contains("--cli") || args.contains("-c");

    // 检查是否有任何 CLI 选项（这些都会触发 CLI 模式）
    bool hasCLIOptions =
        forceCLI || args.contains("--help") || args.contains("-h") || args.contains("--version") || args.contains("-V");

    // 检查是否有子命令
    bool hasCommand = false;
    for (int i = 1; i < args.size(); ++i) {
        QString a = args[i];
        if (a != "--cli" && a != "-c" && a != "--gui" && a != "-g" && a != "--verbose" && a != "-v" && a != "--help" &&
            a != "-h" && a != "--version" && a != "-V") {
            hasCommand = true;
            break;
        }
    }

    // 如果有 CLI 选项或子命令且不是强制 GUI 模式，使用 CLI
    if ((hasCLIOptions || hasCommand) && !args.contains("--gui") && !args.contains("-g")) {
        QCoreApplication app(argc, argv);
        app.setApplicationName("DeepLux");
#ifdef Q_OS_WIN
        // Windows 上让 CLI/GUI 共享同一 QSettings 位置；Linux 保持既有 CLI 行为。
        app.setOrganizationName("DeepLux");
#endif
        // 初始化必要的管理器
        initAppDirectories();
        ProjectManager::instance();
        PluginManager::instance().initialize();

        return runCLI(args);
    }

    // 否则启动 GUI 模式
    const GlStartupResult glStartup = configureLinuxGlStartup();

    QSurfaceFormat glFormat;
    glFormat.setVersion(2, 1);
    glFormat.setProfile(QSurfaceFormat::NoProfile);
    glFormat.setDepthBufferSize(24);
    QSurfaceFormat::setDefaultFormat(glFormat);

    QApplication app(argc, argv);
    const LayoutMetrics metrics = ThemeManager::layoutMetrics();
    app.setFont(QFont(ThemeManager::sansFamily(), metrics.baseFontSize));

    app.setApplicationName("DeepLux");
    app.setApplicationVersion(DEEPLUX_VERSION_STRING);
    app.setOrganizationName("DeepLux");
    const QIcon appIcon(QStringLiteral(":/icons/deeplux_app.png"));
    app.setWindowIcon(appIcon);

    qDebug() << "DeepLux Vision" << DEEPLUX_VERSION_STRING;
    qDebug() << "Platform:" << DEEPLUX_PLATFORM_NAME;

    initAppDirectories();

    // 初始化管理器
    DeepLux::ConfigManager::instance().initialize();
    DeepLux::SamNativeSettings::initialize();
    DeepLux::ProjectManager::instance();

    if (!checkOpenCV()) {
        QMessageBox::critical(nullptr, QObject::tr("OpenCV 错误"), QObject::tr("OpenCV 初始化失败"));
        return -1;
    }

    setupStyleSheet(app);

    MainWindow mainWindow;
    mainWindow.setWindowIcon(appIcon);
    mainWindow.setWindowTitle("DeepLux Vision");
    mainWindow.resize(1600, 900);
    mainWindow.show();

    if (!glStartup.glUsable) {
        QTimer::singleShot(0, &mainWindow, [&mainWindow, message = glStartup.message]() {
            QMessageBox::warning(&mainWindow, QObject::tr("OpenGL 不可用"), message);
        });
    }

    return app.exec();
}
