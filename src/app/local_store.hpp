#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QStringList>

namespace lingxi {

struct SavedForm {
    QString id;
    QString name;
    QJsonArray steps;
};

struct SavedDesktop {
    QString id;
    QString name;
    QJsonObject definition;
    QJsonObject parameterLabels;
};

class LocalStore {
public:
    explicit LocalStore(const QString& path);
    ~LocalStore();

    QList<SavedForm> workflows() const;
    void save(const SavedForm& form);
    QList<SavedDesktop> desktopWorkflows() const;
    void saveDesktop(const SavedDesktop& workflow, bool listed = true);
    void beginRun(const QString& session, const SavedForm& form);
    bool beforeDispatch(const QString& session, const QString& step);
    void stepResult(const QString& session, const QString& step, const QString& state);
    void finishRun(const QString& session, const QString& status);
    QString pendingSubmission() const;
    QString pendingDesktopAction(QString* description = nullptr) const;
    void markReviewed(const QString& session);
    const QString& recordsDirectory() const { return recordsDirectory_; }
    QString recordPath(const QString& session) const;

private:
    const QString connection_;
    const QString recordsDirectory_;
    QSqlDatabase database_;
};

QList<SavedForm> matchWorkflows(const QString& instruction, const QList<SavedForm>& forms);

} // namespace lingxi
