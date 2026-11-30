#include "app/agent_window.hpp"
#include "app/desktop_window.hpp"
#include "app/skill_window.hpp"

#include <QApplication>
#include <QDir>
#include <QLockFile>
#include <QMessageBox>
#include <QStandardPaths>
#include <QTabWidget>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("Lingxi"));
    const QDir directory(qEnvironmentVariable("LINGXI_DATA_DIR", QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)));
    if (!QDir().mkpath(directory.absolutePath())) {
        QMessageBox::critical(nullptr, QStringLiteral("灵犀"), QStringLiteral("无法创建本地数据目录。"));
        return 1;
    }
    QLockFile lock(directory.filePath(QStringLiteral("agent.lock")));
    if (!lock.tryLock()) {
        QMessageBox::warning(nullptr, QStringLiteral("灵犀"), QStringLiteral("灵犀已在运行。"));
        return 1;
    }
    try {
        lingxi::LocalStore store(directory.filePath(QStringLiteral("workflows.sqlite3")));
        if (app.arguments().contains(QStringLiteral("--resume-demo"))) {
            lingxi::AgentWindow window(store);
            window.show();
            return app.exec();
        }
        if (app.arguments().contains(QStringLiteral("--legacy-desktop"))) {
            lingxi::DesktopWindow window(store);
            window.show();
            return app.exec();
        }
        QTabWidget window;
        window.setWindowTitle(QStringLiteral("灵犀"));
        window.addTab(new lingxi::SkillWindow(directory.filePath(QStringLiteral("skills.sqlite3"))), QStringLiteral("Skills"));
        window.addTab(new lingxi::DesktopWindow(store), QStringLiteral("本地工作流"));
        window.resize(1120, 740);
        window.show();
        return app.exec();
    } catch (const std::exception&) {
        QMessageBox::critical(nullptr, QStringLiteral("灵犀"), QStringLiteral("无法打开本地流程数据库。"));
        return 1;
    }
}
