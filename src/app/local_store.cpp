#include "app/local_store.hpp"

#include <QJsonDocument>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>
#include <QVariant>

#include <stdexcept>

namespace lingxi {
namespace {

void require(bool success, const char* code) {
    if (!success) {
        throw std::runtime_error(code);
    }
}

void statement(QSqlDatabase database, const QString& sql) {
    QSqlQuery query(database);
    require(query.exec(sql), "storageInitializationFailed");
}

void execute(QSqlQuery& query, const QString& sql, const QVariantList& bindings) {
    require(query.prepare(sql), "storagePrepareFailed");
    for (const auto& binding : bindings) {
        query.addBindValue(binding);
    }
    require(query.exec(), "storageWriteFailed");
}

QString normalized(const QString& value) {
    return value.simplified().normalized(QString::NormalizationForm_KC).toCaseFolded();
}

} // namespace

LocalStore::LocalStore(const QString& path)
    : connection_(QUuid::createUuid().toString(QUuid::WithoutBraces)),
      recordsDirectory_(QFileInfo(path).absoluteDir().filePath(QStringLiteral("resume-test-records"))),
      database_(QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection_)) {
    try {
        require(QDir().mkpath(recordsDirectory_), "targetRecordsPathFailed");
        database_.setDatabaseName(path);
        require(database_.open(), "storageOpenFailed");
        statement(database_, QStringLiteral("PRAGMA synchronous=FULL"));
        statement(database_, QStringLiteral("PRAGMA foreign_keys=ON"));
        statement(database_, QStringLiteral(
            "CREATE TABLE IF NOT EXISTS workflows (id TEXT PRIMARY KEY, name TEXT NOT NULL, match_key TEXT UNIQUE NOT NULL,"
            " steps TEXT NOT NULL)"));
        statement(database_, QStringLiteral(
            "CREATE TABLE IF NOT EXISTS desktop_workflows (id TEXT PRIMARY KEY REFERENCES workflows(id),"
            " definition TEXT NOT NULL, labels TEXT NOT NULL)"));
        statement(database_, QStringLiteral(
            "CREATE TABLE IF NOT EXISTS desktop_inspections (id TEXT PRIMARY KEY REFERENCES desktop_workflows(id))"));
        statement(database_, QStringLiteral(
            "CREATE TABLE IF NOT EXISTS form_runs (id TEXT PRIMARY KEY, workflow_id TEXT NOT NULL REFERENCES workflows(id),"
            " status TEXT NOT NULL, started_at TEXT DEFAULT CURRENT_TIMESTAMP, finished_at TEXT)"));
        statement(database_, QStringLiteral(
            "CREATE TABLE IF NOT EXISTS form_run_steps (run_id TEXT NOT NULL REFERENCES form_runs(id), step_id TEXT NOT NULL,"
            " dispatch_state TEXT NOT NULL, started_at TEXT DEFAULT CURRENT_TIMESTAMP, PRIMARY KEY(run_id, step_id))"));
        statement(database_, QStringLiteral(
            "UPDATE form_runs SET status='interrupted', finished_at=CURRENT_TIMESTAMP WHERE status='running'"));
    } catch (...) {
        database_ = {};
        QSqlDatabase::removeDatabase(connection_);
        throw;
    }
}

LocalStore::~LocalStore() {
    database_ = {};
    QSqlDatabase::removeDatabase(connection_);
}

QList<SavedForm> LocalStore::workflows() const {
    QSqlQuery query(database_);
    require(query.exec(QStringLiteral("SELECT id, name, steps FROM workflows WHERE id NOT IN "
        "(SELECT id FROM desktop_workflows) ORDER BY name")), "storageReadFailed");
    QList<SavedForm> forms;
    while (query.next()) {
        const auto json = QJsonDocument::fromJson(query.value(2).toByteArray());
        require(json.isArray(), "invalidSavedWorkflow");
        forms.append({query.value(0).toString(), query.value(1).toString(), json.array()});
    }
    return forms;
}

void LocalStore::save(const SavedForm& form) {
    QSqlQuery query(database_);
    execute(query, QStringLiteral("INSERT INTO workflows(id, name, match_key, steps) VALUES(?, ?, ?, ?)"),
        {form.id, form.name, normalized(form.name), QString::fromUtf8(QJsonDocument(form.steps).toJson(QJsonDocument::Compact))});
}

QList<SavedDesktop> LocalStore::desktopWorkflows() const {
    QSqlQuery query(database_);
    require(query.exec(QStringLiteral("SELECT work.id, work.name, desktop.definition, desktop.labels "
        "FROM workflows AS work JOIN desktop_workflows AS desktop ON work.id=desktop.id "
        "WHERE desktop.id NOT IN (SELECT id FROM desktop_inspections) ORDER BY work.name")),
        "storageReadFailed");
    QList<SavedDesktop> results;
    while (query.next()) {
        const auto definition = QJsonDocument::fromJson(query.value(2).toByteArray());
        const auto labels = QJsonDocument::fromJson(query.value(3).toByteArray());
        require(definition.isObject() && labels.isObject(), "invalidSavedWorkflow");
        results.append({query.value(0).toString(), query.value(1).toString(), definition.object(), labels.object()});
    }
    return results;
}

void LocalStore::saveDesktop(const SavedDesktop& workflow, bool listed) {
    require(database_.transaction(), "storageWriteFailed");
    try {
        save({workflow.id, workflow.name, {}});
        QSqlQuery query(database_);
        execute(query, QStringLiteral("INSERT INTO desktop_workflows (id, definition, labels) VALUES (?, ?, ?)"),
            {workflow.id, QString::fromUtf8(QJsonDocument(workflow.definition).toJson(QJsonDocument::Compact)),
                QString::fromUtf8(QJsonDocument(workflow.parameterLabels).toJson(QJsonDocument::Compact))});
        if (!listed) {
            QSqlQuery hidden(database_);
            execute(hidden, QStringLiteral("INSERT INTO desktop_inspections(id) VALUES (?)"), {workflow.id});
        }
        require(database_.commit(), "storageWriteFailed");
    } catch (...) {
        database_.rollback();
        throw;
    }
}

void LocalStore::beginRun(const QString& session, const SavedForm& form) {
    QSqlQuery query(database_);
    execute(query, QStringLiteral("INSERT INTO form_runs(id, workflow_id, status) VALUES(?, ?, 'running')"),
        {session, form.id});
}

bool LocalStore::beforeDispatch(const QString& session, const QString& step) {
    QSqlQuery query(database_);
    execute(query, QStringLiteral(
        "INSERT INTO form_run_steps (run_id, step_id, dispatch_state) VALUES(?, ?, 'outcomeUnknown')"
        " ON CONFLICT(run_id, step_id) DO NOTHING"), {session, step});
    return query.numRowsAffected() == 1;
}

void LocalStore::stepResult(const QString& session, const QString& step, const QString& state) {
    QSqlQuery query(database_);
    execute(query, QStringLiteral(
        "INSERT INTO form_run_steps (run_id, step_id, dispatch_state) VALUES(?, ?, ?)"
        " ON CONFLICT(run_id, step_id) DO UPDATE SET dispatch_state=excluded.dispatch_state"), {session, step, state});
}

void LocalStore::finishRun(const QString& session, const QString& status) {
    QSqlQuery query(database_);
    execute(query, QStringLiteral("UPDATE form_runs SET status=?, finished_at=CURRENT_TIMESTAMP WHERE id=?"),
        {status, session});
}

QString LocalStore::pendingSubmission() const {
    QSqlQuery query(database_);
    require(query.exec(QStringLiteral(
        "SELECT run.id FROM form_runs AS run JOIN form_run_steps AS step ON step.run_id=run.id "
        "WHERE step.step_id='submit-form' AND step.dispatch_state='outcomeUnknown' "
        "AND run.status IN ('interrupted', 'needsReview') ORDER BY run.started_at LIMIT 1")), "storageReadFailed");
    return query.next() ? query.value(0).toString() : QString{};
}

QString LocalStore::pendingDesktopAction(QString* description) const {
    if (description) description->clear();
    QSqlQuery query(database_);
    require(query.exec(QStringLiteral(
        "SELECT run.id, step.step_id, desktop.definition, workflow.name FROM form_runs AS run "
        "JOIN form_run_steps AS step ON step.run_id=run.id "
        "JOIN desktop_workflows AS desktop ON desktop.id=run.workflow_id "
        "JOIN workflows AS workflow ON workflow.id=run.workflow_id "
        "WHERE step.dispatch_state='outcomeUnknown' AND run.status NOT IN ('running','reviewed') ORDER BY run.started_at")),
        "storageReadFailed");
    while (query.next()) {
        const auto identifier = query.value(1).toString();
        const auto definition = QJsonDocument::fromJson(query.value(2).toByteArray()).object();
        const auto steps = definition.value(QStringLiteral("steps")).toArray();
        for (qsizetype index = 0; index < steps.size(); ++index) {
            const auto step = steps.at(index).toObject();
            const auto action = step.value(QStringLiteral("action")).toString();
            if (step.value(QStringLiteral("id")).toString() == identifier &&
                (action == QStringLiteral("invoke") || action == QStringLiteral("toggle") ||
                 action == QStringLiteral("selectItem") || action == QStringLiteral("visualClick"))) {
                if (description) {
                    const auto application = definition.value(QStringLiteral("application")).toObject();
                    const auto executable = QFileInfo(application.value(QStringLiteral("image")).toString()).fileName();
                    *description = QStringLiteral("「%1」第 %2 步（%3）").arg(query.value(3).toString()).arg(index + 1).arg(executable);
                }
                return query.value(0).toString();
            }
        }
    }
    return {};
}

void LocalStore::markReviewed(const QString& session) {
    QSqlQuery query(database_);
    execute(query, QStringLiteral("UPDATE form_runs SET status='reviewed' WHERE id=? AND status NOT IN ('running','reviewed')"),
        {session});
}

QString LocalStore::recordPath(const QString& session) const {
    return QDir(recordsDirectory_).filePath(session + QStringLiteral(".json"));
}

QList<SavedForm> matchWorkflows(const QString& instruction, const QList<SavedForm>& forms) {
    const auto text = normalized(instruction);
    if (text.isEmpty() || text.contains(QStringLiteral("不要")) || text.contains(QStringLiteral("不用")) ||
        text.startsWith(QStringLiteral("取消")) || text.startsWith(QStringLiteral("别"))) {
        return {};
    }
    QList<SavedForm> explicitMatches;
    QList<SavedForm> mentioned;
    for (const auto& form : forms) {
        const auto name = normalized(form.name);
        const QRegularExpression command(QStringLiteral("(?:使用|用|运行|执行)\\s*(?:流程\\s*)?") +
            QRegularExpression::escape(name));
        if (text == name || text.contains(QStringLiteral("「") + name + QStringLiteral("」")) ||
            command.match(text).hasMatch()) {
            explicitMatches.append(form);
        } else if (text.contains(name)) {
            mentioned.append(form);
        }
    }
    if (!explicitMatches.isEmpty()) {
        return explicitMatches;
    }
    if (text.contains(QStringLiteral("使用")) || text.startsWith(QStringLiteral("运行")) ||
        text.startsWith(QStringLiteral("执行"))) {
        return {};
    }
    if ((text.contains(QStringLiteral("简历")) || text.contains(QStringLiteral("候选人"))) &&
        (text.contains(QStringLiteral("录入")) || text.contains(QStringLiteral("录进")) ||
         text.contains(QStringLiteral("登记")) || text.contains(QStringLiteral("填写")))) {
        return forms;
    }
    return mentioned;
}

} // namespace lingxi
