#include "BashProcess.h"
#include "PtyImpl.h"

#include <QDebug>
#include <QFileInfo>
#include <QSocketNotifier>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <vector>

extern char** environ;

#if defined(Q_OS_LINUX)
#include <pty.h>
#include <unistd.h>
#elif defined(Q_OS_FREEBSD)
#include <libutil.h>
#include <unistd.h>
#elif defined(Q_OS_MACOS) || defined(Q_OS_DARWIN)
#include <unistd.h>
#include <util.h>
#endif

namespace DeepLux {

// Linux POSIX PTY 实现
class LinuxPtyImpl : public PtyImpl {
public:
    LinuxPtyImpl() : m_masterFd(-1), m_pid(-1), m_notifier(nullptr) {}

    ~LinuxPtyImpl() override {
        kill();
    }

    bool start(const QString& shell, const QStringList& args) override {
        Q_UNUSED(args);

        // 确保 CLI wrapper 文件存在
        BashProcess::instance().createCliWrapper();
        QString wrapperPath = BashProcess::instance().cliWrapperPath();

        // 打开 PTY master
        m_masterFd = ::open("/dev/ptmx", O_RDWR | O_NOCTTY);
        if (m_masterFd < 0) {
            emit errorOccurred("Failed to open /dev/ptmx: " + QString::fromUtf8(strerror(errno)));
            return false;
        }

        // 解锁 PTY
        if (grantpt(m_masterFd) < 0 || unlockpt(m_masterFd) < 0) {
            emit errorOccurred("Failed to grant/unlock PTY");
            ::close(m_masterFd);
            m_masterFd = -1;
            return false;
        }

        // 在 fork() 之前完成全部堆分配、路径/环境变量构建与 ptsname 查询，确保子进程内仅调用 async-signal-safe API。
        const char* rawSlaveName = ptsname(m_masterFd);
        if (!rawSlaveName) {
            emit errorOccurred("Failed to resolve PTY slave name");
            ::close(m_masterFd);
            m_masterFd = -1;
            return false;
        }
        const QByteArray slaveNameBuf(rawSlaveName);
        const QByteArray shellUtf8 = shell.toUtf8();
        const QByteArray wrapperUtf8 = wrapperPath.toUtf8();

        std::vector<QByteArray> envStorage;
        bool hasTerm = false;
        if (environ) {
            for (char** ep = environ; *ep != nullptr; ++ep) {
                if (std::strncmp(*ep, "TERM=", 5) == 0) {
                    envStorage.emplace_back("TERM=xterm-256color");
                    hasTerm = true;
                } else {
                    envStorage.emplace_back(*ep);
                }
            }
        }
        if (!hasTerm) {
            envStorage.emplace_back("TERM=xterm-256color");
        }
        std::vector<char*> envp;
        envp.reserve(envStorage.size() + 1);
        for (QByteArray& entry : envStorage) {
            envp.push_back(entry.data());
        }
        envp.push_back(nullptr);

        long maxFd = sysconf(_SC_OPEN_MAX);
        if (maxFd < 0 || maxFd > 65536) {
            maxFd = 4096;
        }

        // Fork
        pid_t pid = fork();
        if (pid < 0) {
            emit errorOccurred("Fork failed: " + QString::fromUtf8(strerror(errno)));
            ::close(m_masterFd);
            m_masterFd = -1;
            return false;
        }

        if (pid == 0) {
            ::close(m_masterFd);

            int slaveFd = ::open(slaveNameBuf.constData(), O_RDWR);
            if (slaveFd < 0) {
                _exit(1);
            }

            // 创建新的会话，使子进程成为会话首领
            setsid();

            // 设置控制终端
            ioctl(slaveFd, TIOCSCTTY, 0);

            // 重定向标准文件描述符
            ::dup2(slaveFd, STDIN_FILENO);
            ::dup2(slaveFd, STDOUT_FILENO);
            ::dup2(slaveFd, STDERR_FILENO);

            if (slaveFd > STDERR_FILENO) {
                ::close(slaveFd);
            }

            // 关闭所有继承的文件描述符（保留 stdin/stdout/stderr）
            for (int fd = 3; fd < static_cast<int>(maxFd); ++fd) {
                ::close(fd);
            }

            // 执行 shell with CLI wrapper（不触发子进程内堆分配）
            char* const childArgv[] = {const_cast<char*>("bash"), const_cast<char*>("--rcfile"),
                                       const_cast<char*>(wrapperUtf8.constData()), const_cast<char*>("-i"), nullptr};
            ::execve(shellUtf8.constData(), childArgv, envp.data());
            _exit(1);
        }

        // 父进程
        m_pid = pid;
        m_shell = shell;

        // 设置非阻塞
        int flags = fcntl(m_masterFd, F_GETFL, 0);
        fcntl(m_masterFd, F_SETFL, flags | O_NONBLOCK);

        // 设置 socketNotifier 监听输出
        m_notifier = new QSocketNotifier(m_masterFd, QSocketNotifier::Read, this);
        connect(m_notifier, &QSocketNotifier::activated, this, &LinuxPtyImpl::onReadyRead);

        return true;
    }

    void write(const QByteArray& data) override {
        if (m_masterFd >= 0) {
            ::write(m_masterFd, data.constData(), data.size());
        }
    }

    QByteArray read() override {
        QByteArray buffer;
        if (m_masterFd >= 0) {
            char buf[4096];
            ssize_t n = ::read(m_masterFd, buf, sizeof(buf));
            if (n > 0) {
                buffer.append(buf, static_cast<int>(n));
            }
        }
        return buffer;
    }

    void resize(int cols, int rows) override {
        if (m_masterFd >= 0) {
            struct winsize ws;
            ws.ws_col = static_cast<unsigned short>(cols);
            ws.ws_row = static_cast<unsigned short>(rows);
            ioctl(m_masterFd, TIOCSWINSZ, &ws);
        }
    }

    void kill() override {
        if (m_notifier) {
            m_notifier->setEnabled(false);
            delete m_notifier;
            m_notifier = nullptr;
        }
        if (m_masterFd >= 0) {
            ::close(m_masterFd);
            m_masterFd = -1;
        }
        if (m_pid > 0) {
            ::kill(m_pid, SIGTERM);
            int status = 0;
            ::waitpid(m_pid, &status, WNOHANG);
            m_pid = -1;
        }
    }

    bool isRunning() const override {
        if (m_pid <= 0)
            return false;
        return ::kill(m_pid, 0) == 0;
    }

private slots:
    void onReadyRead() {
        if (m_masterFd < 0)
            return;
        char buf[4096];
        const ssize_t n = ::read(m_masterFd, buf, sizeof(buf));
        if (n > 0) {
            emit outputReady(QByteArray(buf, static_cast<int>(n)));
            return;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            return;
        }
        // EOF 或 EIO（子进程退出关闭 PTY slave）：立即停用监听并回收子进程，避免 GUI 线程 100% 空转与僵尸进程。
        // onReadyRead 由 m_notifier 的信号触发，必须用 deleteLater() 避免在发送者信号回调内同步 delete。
        if (m_notifier) {
            m_notifier->setEnabled(false);
            m_notifier->deleteLater();
            m_notifier = nullptr;
        }
        ::close(m_masterFd);
        m_masterFd = -1;
        int exitCode = 0;
        if (m_pid > 0) {
            int status = 0;
            const pid_t reaped = ::waitpid(m_pid, &status, WNOHANG);
            if (reaped > 0) {
                if (WIFEXITED(status))
                    exitCode = WEXITSTATUS(status);
                else if (WIFSIGNALED(status))
                    exitCode = 128 + WTERMSIG(status);
            }
            m_pid = -1;
        }
        emit finished(exitCode);
    }

private:
    int m_masterFd;
    pid_t m_pid;
    QString m_shell;
    QSocketNotifier* m_notifier = nullptr;
};

} // namespace DeepLux
