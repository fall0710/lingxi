#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QWidget>

#include <functional>

class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;

namespace lingxi {

class SkillEditor;

class SkillWindow final : public QWidget {
public:
    explicit SkillWindow(QString databasePath, QWidget* parent = nullptr);
    ~SkillWindow() override;

private:
    using Reply = std::function<void(bool, const QJsonObject&)>;

    QWidget* buildRecorder();
    QWidget* buildEditor();
    QWidget* buildRunner();
    void startBridge();
    void disconnectBridge(const QString& message);
    void request(const QString& method, QJsonObject args, Reply done);
    void readBridge();
    void refreshWindows();
    void openBrowser();
    void startRecording();
    void stopRecording();
    void reloadSkills();
    void filterLibrary();
    void loadDocument(const QJsonObject& row);
    void documentChanged();
    void saveDocument();
    void attachDocuments();
    void reloadRuns();
    void startRun();
    void continueRun(const QString& decision);
    void acceptRun(const QJsonObject& run, bool show);
    void renderRun();
    void updateActions();

    QString databasePath_;
    QByteArray responseBuffer_;
    QProcess bridge_;
    QTimer poll_;
    QHash<QString, Reply> pending_;
    QJsonArray skills_;
    QJsonArray runs_;
    QJsonObject run_;
    QJsonObject selectionDefaults_;
    QJsonObject documentDefaults_;
    QString skillId_;
    QString busyRunId_;
    QJsonObject loadedDocument_;
    QStringList attachments_;
    bool serviceReady_{};
    bool recording_{};
    bool browserOpened_{};
    bool editingRequest_{};
    bool runRequest_{};
    bool pollingRun_{};
    bool stopping_{};

    QTabWidget* tabs_{};
    QWidget* editorTab_{};
    QWidget* runnerTab_{};
    QLabel* notice_{};
    QPushButton* reconnect_{};
    QLineEdit* browserUrl_{};
    QPushButton* openBrowser_{};
    QListWidget* windows_{};
    QCheckBox* useBrowser_{};
    QLineEdit* recordingName_{};
    QPushButton* record_{};
    QPushButton* stop_{};
    QListWidget* library_{};
    QLineEdit* librarySearch_{};
    QLabel* libraryEmpty_{};
    SkillEditor* editor_{};
    QCheckBox* confirmDefaults_{};
    QLabel* saveHint_{};
    QPushButton* save_{};
    QPushButton* runSaved_{};
    QComboBox* skillChoice_{};
    QPlainTextEdit* instruction_{};
    QLabel* attachmentList_{};
    QPushButton* start_{};
    QListWidget* history_{};
    QLabel* runStatus_{};
    QLabel* approvalTarget_{};
    QFormLayout* reviewFields_{};
    QHash<QString, QLineEdit*> reviewInputs_;
    QPushButton* review_{};
    QPushButton* approve_{};
    QPushButton* retry_{};
    QPushButton* foreground_{};
    QPushButton* cancel_{};
};

} // namespace lingxi
