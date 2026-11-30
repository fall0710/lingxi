#pragma once

#include "app/local_store.hpp"
#include "automation/windows/window_identity.hpp"

#include <QProcess>
#include <QTimer>
#include <QWidget>

class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;

namespace lingxi {

class DesktopWindow final : public QWidget {
public:
    explicit DesktopWindow(LocalStore& store);
    ~DesktopWindow() override;

private:
    enum class Job { idle, capture, inspect, validate, run };
    void chooseTarget();
    void startCapture(bool visual);
    void showDraft(const QJsonArray& draft);
    void saveDraft();
    void preview();
    void inspectCurrent();
    void planTask();
    void prepareDetectedForm(const QJsonArray& fields);
    void populateParameters();
    void attach(bool semantic);
    void bindAttachment();
    void bindSemanticAttachment(const QJsonObject& reply);
    void run();
    void runDefinition(const QJsonObject& definition, const QJsonObject& values);
    void launch(Job job, QJsonObject request);
    void readWorker();
    void accept(const QJsonObject& event);
    void cancel();
    void editOrder(int offset);
    void send(QJsonObject message);
    void finish(const QString& message, const QString& status = {});
    void reload();
    void refresh();
    QJsonObject targetApplication() const;
    QJsonObject liveTarget() const;

    LocalStore& store_;
    QProcess worker_;
    QProcess attachment_;
    QTimer watchdog_;
    QTimer attachmentTimeout_;
    Job job_{Job::idle};
    bool picking_{};
    HWND handle_{};
    HWND inspectedHandle_{};
    std::optional<WindowIdentity> target_;
    QJsonObject recordedApplication_;
    QJsonArray draft_;
    std::optional<SavedDesktop> saving_;
    std::optional<SavedDesktop> prepared_;
    QJsonObject request_;
    QByteArray buffer_;
    QString session_;
    QString requestId_;
    QStringList expectedSteps_;
    qsizetype index_{};
    bool confirmedDispatch_{};
    bool cancelRequested_{};
    QString lastCode_;
    QString pendingReview_;
    QString attachmentPath_;
    QString attachedFor_;
    QString attachmentRequestId_;
    QByteArray attachmentRequest_;
    bool semanticAttachment_{};
    bool taskRun_{};
    bool observeAgain_{};
    QString taskInstruction_;
    QJsonObject taskWindow_;
    QString taskProgress_;
    QString taskRound_;

    QListWidget* library_{};
    QLabel* targetLabel_{};
    QLabel* notice_{};
    QLabel* selectedWorkflow_{};
    QLabel* attachmentLabel_{};
    QPlainTextEdit* taskResults_{};
    QLineEdit* title_{};
    QLineEdit* instruction_{};
    QTableWidget* steps_{};
    QTableWidget* parameters_{};
    QPushButton* pick_{};
    QPushButton* record_{};
    QPushButton* recordVisual_{};
    QPushButton* stop_{};
    QPushButton* save_{};
    QPushButton* preview_{};
    QPushButton* inspect_{};
    QPushButton* plan_{};
    QPushButton* attach_{};
    QPushButton* semantic_{};
    QPushButton* execute_{};
    QPushButton* reviewed_{};
};

} // namespace lingxi
