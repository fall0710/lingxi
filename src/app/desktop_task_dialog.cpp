#include "app/desktop_task_dialog.hpp"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QHash>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QUuid>
#include <QVBoxLayout>

namespace lingxi {
namespace {
using namespace Qt::StringLiterals;

QString id() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

QString binary(const QString& name) {
    return QDir(QCoreApplication::applicationDirPath()).filePath(name);
}

QJsonObject compileAction(const QJsonObject& proposed, const QHash<QString, QJsonObject>& byId,
                          int index, QJsonObject& parameters, QString& description) {
    const auto action = proposed.value(u"action"_s).toString();
    const auto control = byId.value(proposed.value(u"controlId"_s).toString());
    const auto label = control.value(u"label"_s).toString();
    const auto role = control.value(u"role"_s).toString();
    const auto locator = control.value(u"target"_s).toObject();
    if (label.isEmpty() || locator.isEmpty()) return {};
    QJsonObject step{{u"id"_s, u"task-%1"_s.arg(index)}, {u"target"_s, locator}};
    if (action == u"select" && role == u"list") {
        const auto optionId = proposed.value(u"optionId"_s).toString();
        for (const auto& item : control.value(u"options"_s).toArray()) {
            const auto option = item.toObject();
            if (option.value(u"id"_s).toString() != optionId) continue;
            const auto value = option.value(u"label"_s).toString();
            if (value.isEmpty()) return {};
            const auto parameter = u"option-%1"_s.arg(index);
            parameters.insert(parameter, value);
            step.insert(u"parameter"_s, parameter);
            step.insert(u"action"_s, u"selectItem"_s);
            description = u"在「%1」中选择「%2」"_s.arg(label, value);
            return step;
        }
        return {};
    }
    if (action == u"toggle" && role == u"toggle" && proposed.value(u"checked"_s).isBool()) {
        const bool checked = proposed.value(u"checked"_s).toBool();
        step.insert(u"action"_s, u"toggle"_s);
        step.insert(u"checked"_s, checked);
        description = u"%1「%2」"_s.arg(checked ? u"开启"_s : u"关闭"_s, label);
        return step;
    }
    const auto conditionField = proposed.value(u"contains"_s);
    const auto condition = conditionField.toString();
    if (!conditionField.isUndefined() && (condition.trimmed().isEmpty() || condition.size() > 128 ||
        condition.contains(QChar::Null))) return {};
    if (action == u"read" && role == u"text") {
        if (!condition.isEmpty() && !locator.contains(u"automationId"_s)) return {};
        step.insert(u"action"_s, u"readText"_s);
        description = u"读取当前显示「%1」的控件"_s.arg(label);
    } else if (action == u"invoke" && role == u"button" && !condition.isEmpty()) {
        const auto evidence = byId.value(proposed.value(u"observeId"_s).toString());
        const auto observed = evidence.value(u"target"_s).toObject();
        if (evidence.value(u"role"_s).toString() != u"text" || !observed.contains(u"automationId"_s) ||
            evidence.value(u"label"_s).toString().contains(condition)) return {};
        step.insert(u"action"_s, u"invoke"_s);
        step.insert(u"observation"_s, observed);
        description = u"点击「%1」，检查「%2」是否更新"_s.arg(label, evidence.value(u"label"_s).toString());
    } else {
        return {};
    }
    if (!condition.isEmpty()) {
        step.insert(u"contains"_s, condition);
        description += u"，等待出现「%1」"_s.arg(condition);
    }
    return step;
}

} // namespace

DesktopTaskDialog::DesktopTaskDialog(QJsonObject target, QString task, QString key, QString progress, QWidget* parent)
    : QDialog(parent), session_(id()), key_(std::move(key)), task_(std::move(task)), progress_(std::move(progress)) {
    setWindowTitle(u"AI 操作计划"_s);
    resize(640, 400);
    auto* layout = new QVBoxLayout(this);
    status_ = new QLabel(u"正在读取选定窗口的可访问控件…"_s);
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    layout->addWidget(status_);
    preview_ = new QPlainTextEdit;
    preview_->setObjectName(u"desktopTaskPreview"_s);
    preview_->setReadOnly(true);
    layout->addWidget(preview_, 1);
    auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel);
    execute_ = actions->addButton(u"确认并执行"_s, QDialogButtonBox::AcceptRole);
    execute_->setObjectName(u"confirmDesktopTask"_s);
    execute_->setEnabled(false);
    layout->addWidget(actions);
    connect(actions, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(execute_, &QPushButton::clicked, this, &QDialog::accept);
    process_.setStandardErrorFile(QProcess::nullDevice());
    connect(&process_, &QProcess::started, this, [this] {
        process_.write(input_);
        input_.clear();
        process_.closeWriteChannel();
    });
    connect(&process_, &QProcess::readyReadStandardOutput, this, [this] {
        output_ += process_.readAllStandardOutput();
        if (output_.size() > 65536) fail(u"响应超过大小限制。"_s);
    });
    connect(&process_, &QProcess::finished, this, &DesktopTaskDialog::receive);
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            fail(planning_ ? u"无法启动本机 AI 适配器。"_s : u"无法启动执行器。"_s);
        }
    });
    timeout_.setSingleShot(true);
    connect(&timeout_, &QTimer::timeout, this, [this] { fail(u"计划生成超时。"_s); });
    target.insert(u"sessionId"_s, session_);
    target.insert(u"command"_s, u"observeDesktop"_s);
    start(binary(u"lingxi-worker.exe"_s), {}, std::move(target), 12000);
}

DesktopTaskDialog::~DesktopTaskDialog() {
    disconnect(&process_, nullptr, this, nullptr);
    if (process_.state() != QProcess::NotRunning) {
        process_.kill();
        process_.waitForFinished(1500);
    }
}

void DesktopTaskDialog::start(const QString& program, const QStringList& arguments, QJsonObject body, int timeout) {
    requestId_ = id();
    body.insert(u"schemaVersion"_s, 1);
    body.insert(u"requestId"_s, requestId_);
    input_ = QJsonDocument(body).toJson(QJsonDocument::Compact) + '\n';
    output_.clear();
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove(u"DEEPSEEK_API_KEY"_s);
    if (planning_) environment.insert(u"DEEPSEEK_API_KEY"_s, key_);
    if (planning_) key_.clear();
    process_.setProcessEnvironment(environment);
    timeout_.start(timeout);
    process_.start(program, arguments);
}

void DesktopTaskDialog::receive(int exitCode, QProcess::ExitStatus exitStatus) {
    timeout_.stop();
    if (failed_) return;
    output_ += process_.readAllStandardOutput();
    if (exitCode != 0 || exitStatus != QProcess::NormalExit || output_.size() > 65536) {
        fail(u"无法取得有效响应。"_s);
        return;
    }
    const auto reply = QJsonDocument::fromJson(output_.trimmed()).object();
    if (reply.value(u"schemaVersion"_s).toInt() != 1 || reply.value(u"requestId"_s).toString() != requestId_) {
        fail(u"响应校验失败。"_s);
        return;
    }
    if (planning_) {
        process_.setProcessEnvironment(QProcessEnvironment{});
        showPlan(reply);
        return;
    }
    const auto code = reply.value(u"code"_s).toString();
    if (reply.value(u"event"_s).toString() != u"desktopObserved" || reply.value(u"sessionId"_s).toString() != session_ || code != u"ok") {
        fail(code == u"protectedContentVisible" ? u"当前页面显示凭据相关控件。请切到任务页面后再规划。"_s :
            u"无法读取选定窗口的可用控件（%1）。"_s.arg(code));
        return;
    }
    controls_ = reply.value(u"controls"_s).toArray();
    QJsonArray shared;
    for (const auto& control : controls_) {
        auto entry = control.toObject();
        entry.remove(u"target"_s);
        shared.append(entry);
    }
    planning_ = true;
    status_->setText(u"DeepSeek 正在根据任务和当前窗口生成操作计划…"_s);
    const auto python = qEnvironmentVariable("LINGXI_PYTHON", QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE));
    QJsonObject request{{u"command"_s, u"planDesktop"_s}, {u"task"_s, task_}, {u"controls"_s, shared}};
    if (!progress_.isEmpty()) request.insert(u"progress"_s, progress_);
    start(python, {binary(u"plan_desktop.py"_s)}, request, 35000);
}

void DesktopTaskDialog::showPlan(const QJsonObject& reply) {
    if (reply.value(u"event"_s).toString() != u"desktopPlanned" || !reply.value(u"requiresConfirmation"_s).toBool()) {
        const auto code = reply.value(u"code"_s).toString();
        fail(u"AI 未生成可用计划（%1）。"_s.arg(code));
        return;
    }
    const auto proposed = reply.value(u"plan"_s).toObject();
    const auto steps = proposed.value(u"steps"_s).toArray();
    const auto after = proposed.value(u"after"_s).toString();
    if (after == u"needsInput" && steps.isEmpty()) {
        fail(u"当前窗口的可用控件不足以继续。可以先打开相关页面，再生成计划。"_s);
        return;
    }
    if (steps.isEmpty() || steps.size() > 8 || (after != u"finish" && after != u"observeAgain")) {
        fail(u"计划校验失败。"_s);
        return;
    }
    QHash<QString, QJsonObject> byId;
    for (const auto& entry : controls_) {
        const auto control = entry.toObject();
        byId.insert(control.value(u"id"_s).toString(), control);
    }
    QStringList lines;
    DesktopTaskPlan compiled;
    int index = 0;
    bool changedUi = false;
    for (const auto& entry : steps) {
        QString description;
        const auto step = compileAction(entry.toObject(), byId, ++index, compiled.parameters, description);
        const bool read = step.value(u"action"_s).toString() == u"readText";
        if (step.isEmpty() || (read && changedUi && !step.contains(u"contains"_s))) {
            fail(u"第 %1 步无法绑定到可执行控件或验证条件。"_s.arg(index));
            return;
        }
        changedUi |= !read;
        compiled.steps.append(step);
        lines.append(u"%1. %2"_s.arg(index).arg(description));
    }
    compiled.observeAgain = after == u"observeAgain";
    compiled.summary = lines.join(u'\n');
    plan_ = std::move(compiled);
    status_->setText(plan_.observeAgain ? u"请核对本轮操作。执行后可观察更新的页面并继续任务。"_s :
        u"请核对以下操作。确认后将在选定的窗口中执行。"_s);
    preview_->setPlainText(plan_.summary);
    execute_->setEnabled(true);
    preview_->setFocus();
}

void DesktopTaskDialog::fail(const QString& message) {
    failed_ = true;
    timeout_.stop();
    execute_->setEnabled(false);
    status_->setText(message);
    key_.clear();
    if (process_.state() != QProcess::NotRunning) process_.kill();
}

} // namespace lingxi
