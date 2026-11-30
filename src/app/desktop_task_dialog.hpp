#pragma once

#include <QDialog>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

class QLabel;
class QPlainTextEdit;
class QPushButton;

namespace lingxi {

struct DesktopTaskPlan {
    QJsonArray steps;
    QJsonObject parameters;
    QString summary;
    bool observeAgain{};
};

class DesktopTaskDialog final : public QDialog {
public:
    DesktopTaskDialog(QJsonObject target, QString task, QString key, QString progress, QWidget* parent);
    ~DesktopTaskDialog() override;
    const DesktopTaskPlan& plan() const { return plan_; }

private:
    void start(const QString& program, const QStringList& arguments, QJsonObject body, int timeout);
    void receive(int exitCode, QProcess::ExitStatus exitStatus);
    void showPlan(const QJsonObject& reply);
    void fail(const QString& message);

    QProcess process_;
    QTimer timeout_;
    QByteArray input_;
    QByteArray output_;
    QString requestId_;
    QString session_;
    QString key_;
    QString task_;
    QString progress_;
    QJsonArray controls_;
    DesktopTaskPlan plan_;
    bool planning_{};
    bool failed_{};
    QLabel* status_{};
    QPlainTextEdit* preview_{};
    QPushButton* execute_{};
};

} // namespace lingxi
