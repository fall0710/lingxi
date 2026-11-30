#pragma once

#include "app/local_store.hpp"

#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QWidget>

#include <optional>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;

namespace lingxi {

class AgentWindow final : public QWidget {
public:
    explicit AgentWindow(LocalStore& store);
    ~AgentWindow() override;

private:
    enum class Mode { idle, recording, replaying };

    void refresh();
    void reloadWorkflows();
    void capture();
    void save();
    void stop();
    void preview();
    void run();
    void startFixture();
    void bootWorker();
    void startWorkerSession();
    void readWorker();
    void acceptEvent(const QJsonObject& event);
    void send(QJsonObject request);
    void finish(QString message, QString state = {});
    void clearPreview();
    void readDocument();
    bool targetRecordMatches() const;
    void loadPendingReview();

    LocalStore& store_;
    QProcess fixture_;
    QProcess worker_;
    QProcess reader_;
    QTimer watchdog_;
    QTimer readerWatchdog_;
    Mode mode_{Mode::idle};
    bool restartFixture_{};
    QString session_;
    QString requestId_;
    QByteArray buffer_;
    QJsonArray captured_;
    std::optional<SavedForm> pendingPreview_;
    std::optional<SavedForm> prepared_;
    std::optional<SavedForm> activeForm_;
    QJsonObject runParameters_;
    QStringList runSteps_;
    qsizetype stepIndex_{};
    bool waitingForResult_{};
    bool submitOutcomeUnknown_{};
    QString pendingReview_;

    QListWidget* workflows_{};
    QLineEdit* workflowName_{};
    QLineEdit* instruction_{};
    QLineEdit* attachment_{};
    QLineEdit* name_{};
    QLineEdit* email_{};
    QLineEdit* phone_{};
    QLabel* notice_{};
    QLabel* matchedWorkflow_{};
    QPushButton* record_{};
    QPushButton* save_{};
    QPushButton* stop_{};
    QPushButton* preview_{};
    QPushButton* run_{};
    QPushButton* review_{};
};

} // namespace lingxi
