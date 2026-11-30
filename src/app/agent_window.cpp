#include "app/agent_window.hpp"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QVBoxLayout>
#include <QUuid>
#include <QUrl>

namespace lingxi {
namespace {

QString id() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString binary(const QString& name) {
    return QDir(QCoreApplication::applicationDirPath()).filePath(name);
}

QProcessEnvironment localEnvironment() {
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove(QStringLiteral("DEEPSEEK_API_KEY"));
    return environment;
}

QString python() {
    return qEnvironmentVariable("LINGXI_PYTHON", QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE));
}

QString labelForStep(const QString& step) {
    if (step == QStringLiteral("focus-form")) return QStringLiteral("激活录入窗口");
    if (step == QStringLiteral("fill-name")) return QStringLiteral("填写姓名");
    if (step == QStringLiteral("fill-email")) return QStringLiteral("填写电子邮箱");
    if (step == QStringLiteral("fill-phone")) return QStringLiteral("填写联系电话");
    if (step == QStringLiteral("submit-form")) return QStringLiteral("保存候选人");
    return step;
}

} // namespace

AgentWindow::AgentWindow(LocalStore& store) : store_(store) {
    setWindowTitle(QStringLiteral("灵犀"));
    setMinimumSize(820, 460);
    setStyleSheet(QStringLiteral(
        "AgentWindow { background: #f1f3f7; }"
        "QFrame#panel { background: #ffffff; border: 1px solid #dde3ed; border-radius: 10px; }"
        "QLabel#title { font-size: 24px; font-weight: 700; color: #192540; }"
        "QLabel#section { font-size: 16px; font-weight: 700; color: #192540; }"
        "QLabel#notice { color: #324872; padding: 7px; }"
        "QLineEdit, QListWidget { border: 1px solid #b9c5d9; border-radius: 5px; padding: 6px; }"
        "QLineEdit:focus, QListWidget:focus { border: 2px solid #3656a3; }"
        "QPushButton { padding: 6px 12px; border: 1px solid #aebbd0; border-radius: 5px; }"
        "QPushButton:focus { border: 2px solid #3656a3; }"
        "QPushButton#run:enabled { background: #314c94; color: white; }"
        "QPushButton:disabled { color: #70798c; }"));
    auto outer = new QVBoxLayout(this);
    outer->setContentsMargins(22, 18, 22, 14);
    auto title = new QLabel(QStringLiteral("灵犀  本地流程"));
    title->setObjectName(QStringLiteral("title"));
    outer->addWidget(title);
    auto columns = new QHBoxLayout;
    outer->addLayout(columns, 1);
    auto library = new QFrame;
    auto task = new QFrame;
    library->setObjectName(QStringLiteral("panel"));
    task->setObjectName(QStringLiteral("panel"));
    columns->addWidget(library, 2);
    columns->addWidget(task, 3);
    auto left = new QVBoxLayout(library);
    auto right = new QVBoxLayout(task);
    left->setContentsMargins(14, 14, 14, 14);
    right->setContentsMargins(14, 14, 14, 14);
    const auto section = [](const QString& text, QVBoxLayout* layout) {
        auto label = new QLabel(text);
        label->setObjectName(QStringLiteral("section"));
        layout->addWidget(label);
    };
    section(QStringLiteral("已保存的流程"), left);
    workflows_ = new QListWidget;
    workflows_->setObjectName(QStringLiteral("workflows"));
    left->addWidget(workflows_, 1);
    workflowName_ = new QLineEdit;
    workflowName_->setObjectName(QStringLiteral("workflowName"));
    workflowName_->setPlaceholderText(QStringLiteral("输入新流程名称"));
    workflowName_->setMaxLength(50);
    left->addWidget(workflowName_);
    record_ = new QPushButton(QStringLiteral("演示简历录入"));
    record_->setObjectName(QStringLiteral("record"));
    stop_ = new QPushButton(QStringLiteral("停止"));
    stop_->setObjectName(QStringLiteral("stop"));
    save_ = new QPushButton(QStringLiteral("保存录制"));
    save_->setObjectName(QStringLiteral("save"));
    left->addWidget(record_);
    left->addWidget(stop_);
    left->addWidget(save_);

    section(QStringLiteral("运行已保存流程"), right);
    auto input = new QFormLayout;
    right->addLayout(input);
    instruction_ = new QLineEdit;
    instruction_->setObjectName(QStringLiteral("instruction"));
    instruction_->setMaxLength(400);
    instruction_->setPlaceholderText(QStringLiteral("使用简历录入，把这份简历录入系统"));
    input->addRow(QStringLiteral("任务"), instruction_);
    auto attachments = new QHBoxLayout;
    attachment_ = new QLineEdit;
    attachment_->setObjectName(QStringLiteral("attachment"));
    attachments->addWidget(attachment_, 1);
    auto browse = new QPushButton(QStringLiteral("选择 PDF"));
    attachments->addWidget(browse);
    input->addRow(QStringLiteral("附件"), attachments);
    preview_ = new QPushButton(QStringLiteral("解析并预览"));
    preview_->setObjectName(QStringLiteral("preview"));
    right->addWidget(preview_);
    matchedWorkflow_ = new QLabel;
    right->addWidget(matchedWorkflow_);
    auto fields = new QFormLayout;
    right->addLayout(fields);
    name_ = new QLineEdit;
    email_ = new QLineEdit;
    phone_ = new QLineEdit;
    name_->setObjectName(QStringLiteral("name"));
    email_->setObjectName(QStringLiteral("email"));
    phone_->setObjectName(QStringLiteral("phone"));
    name_->setMaxLength(80);
    email_->setMaxLength(120);
    phone_->setMaxLength(32);
    fields->addRow(QStringLiteral("姓名"), name_);
    fields->addRow(QStringLiteral("电子邮箱"), email_);
    fields->addRow(QStringLiteral("联系电话"), phone_);
    run_ = new QPushButton(QStringLiteral("确认并录入测试系统"));
    run_->setObjectName(QStringLiteral("run"));
    right->addStretch();
    right->addWidget(run_);
    auto records = new QPushButton(QStringLiteral("打开测试系统记录"));
    right->addWidget(records);
    review_ = new QPushButton(QStringLiteral("已核对上次提交"));
    right->addWidget(review_);
    notice_ = new QLabel(QStringLiteral("用测试录入窗口演示一次，再换一份 PDF 运行。"));
    notice_->setObjectName(QStringLiteral("notice"));
    notice_->setWordWrap(true);
    outer->addWidget(notice_);

    connect(browse, &QPushButton::clicked, this, [this] {
        if (!preview_->isEnabled()) return;
        const auto path = QFileDialog::getOpenFileName(this, QStringLiteral("选择简历"), {}, QStringLiteral("PDF (*.pdf)"));
        if (!path.isEmpty()) attachment_->setText(path);
    });
    connect(workflowName_, &QLineEdit::textChanged, this, &AgentWindow::refresh);
    for (auto field : {name_, email_, phone_}) {
        connect(field, &QLineEdit::textChanged, this, &AgentWindow::refresh);
    }
    connect(instruction_, &QLineEdit::textChanged, this, &AgentWindow::clearPreview);
    connect(attachment_, &QLineEdit::textChanged, this, &AgentWindow::clearPreview);
    connect(record_, &QPushButton::clicked, this, &AgentWindow::capture);
    connect(save_, &QPushButton::clicked, this, &AgentWindow::save);
    connect(stop_, &QPushButton::clicked, this, &AgentWindow::stop);
    connect(preview_, &QPushButton::clicked, this, &AgentWindow::preview);
    connect(run_, &QPushButton::clicked, this, &AgentWindow::run);
    connect(records, &QPushButton::clicked, this, [this] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(store_.recordsDirectory()));
    });
    connect(review_, &QPushButton::clicked, this, [this] {
        try {
            store_.markReviewed(pendingReview_);
            loadPendingReview();
            if (pendingReview_.isEmpty()) {
                notice_->setText(QStringLiteral("已登记人工核对，可以开始下一次操作。"));
            }
        } catch (const std::exception&) {
            notice_->setText(QStringLiteral("无法写入核对记录。"));
        }
        refresh();
    });

    for (auto* process : {&fixture_, &worker_, &reader_}) {
        process->setProcessEnvironment(localEnvironment());
        process->setStandardErrorFile(QProcess::nullDevice());
    }
    fixture_.setParent(this);
    fixture_.setObjectName(QStringLiteral("fixture"));
    fixture_.setProgram(binary(QStringLiteral("lingxi-resume-fixture.exe")));
    worker_.setProgram(binary(QStringLiteral("lingxi-worker.exe")));
    reader_.setProgram(python());
    watchdog_.setSingleShot(true);
    readerWatchdog_.setSingleShot(true);
    connect(&fixture_, &QProcess::started, this, &AgentWindow::bootWorker);
    connect(&fixture_, &QProcess::finished, this, [this] {
        if (restartFixture_) {
            restartFixture_ = false;
            fixture_.start();
        }
    });
    connect(&worker_, &QProcess::readyReadStandardOutput, this, &AgentWindow::readWorker);
    connect(&worker_, &QProcess::started, this, &AgentWindow::startWorkerSession);
    connect(&worker_, &QProcess::finished, this, [this] {
        if (mode_ != Mode::idle) {
            finish(QStringLiteral("执行进程已中断。提交结果未知时请先在目标系统核对。"), QStringLiteral("interrupted"));
        }
        refresh();
    });
    for (auto* process : {&worker_, &fixture_}) {
        connect(process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && mode_ != Mode::idle) {
                finish(QStringLiteral("无法启动本地程序，请检查安装目录。"), QStringLiteral("failed"));
            }
        });
    }
    connect(&watchdog_, &QTimer::timeout, this, [this] {
        finish(QStringLiteral("操作超时。请在目标窗口核对是否已保存。"), QStringLiteral("interrupted"));
        worker_.kill();
    });
    connect(&reader_, &QProcess::finished, this, &AgentWindow::readDocument);
    connect(&reader_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            pendingPreview_.reset();
            notice_->setText(QStringLiteral("无法启动 PDF 解析程序，请检查 Python 路径。"));
            refresh();
        }
    });
    connect(&readerWatchdog_, &QTimer::timeout, this, [this] {
        pendingPreview_.reset();
        reader_.kill();
        notice_->setText(QStringLiteral("PDF 解析超时，请更换附件。"));
    });
    reloadWorkflows();
    loadPendingReview();
    refresh();
}

AgentWindow::~AgentWindow() {
    for (auto* process : {&reader_, &worker_, &fixture_}) {
        disconnect(process, nullptr, this, nullptr);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(2000);
        }
    }
}

void AgentWindow::reloadWorkflows() {
    workflows_->clear();
    for (const auto& form : store_.workflows()) workflows_->addItem(form.name);
}

void AgentWindow::refresh() {
    const bool idle = mode_ == Mode::idle && worker_.state() == QProcess::NotRunning &&
        reader_.state() == QProcess::NotRunning;
    record_->setEnabled(idle && pendingReview_.isEmpty());
    stop_->setEnabled(mode_ != Mode::idle);
    save_->setEnabled(idle && !captured_.isEmpty() && !workflowName_->text().trimmed().isEmpty());
    preview_->setEnabled(idle);
    instruction_->setReadOnly(!idle);
    attachment_->setReadOnly(!idle);
    for (auto* field : {name_, email_, phone_}) field->setReadOnly(!idle);
    review_->setVisible(!pendingReview_.isEmpty());
    review_->setEnabled(idle);
    run_->setEnabled(idle && pendingReview_.isEmpty() && prepared_ && !name_->text().trimmed().isEmpty() &&
        !email_->text().trimmed().isEmpty() && !phone_->text().trimmed().isEmpty());
}

void AgentWindow::startFixture() {
    session_ = id();
    requestId_ = id();
    fixture_.setArguments({QStringLiteral("--record"), store_.recordPath(session_)});
    buffer_.clear();
    watchdog_.start(9000);
    if (fixture_.state() == QProcess::NotRunning) {
        fixture_.start();
    } else {
        restartFixture_ = true;
        fixture_.kill();
    }
    refresh();
}

void AgentWindow::capture() {
    captured_ = {};
    mode_ = Mode::recording;
    notice_->setText(QStringLiteral("正在启动测试录入。看到录制提示后，请在测试窗口填写并保存一次。"));
    startFixture();
}

void AgentWindow::save() {
    try {
        store_.save({id(), workflowName_->text().simplified(), captured_});
        captured_ = {};
        reloadWorkflows();
        notice_->setText(QStringLiteral("流程已保存在本机。可用自然语言指定它，并选择新的 PDF。"));
    } catch (const std::exception&) {
        notice_->setText(QStringLiteral("无法保存流程。请检查名称是否重复及本地数据库是否可写。"));
    }
    refresh();
}

void AgentWindow::stop() {
    if (worker_.state() != QProcess::Running) {
        finish(QStringLiteral("启动已取消。"), QStringLiteral("cancelled"));
        return;
    }
    const auto command = mode_ == Mode::recording ? QStringLiteral("stopCapture") : QStringLiteral("cancelRun");
    send({{QStringLiteral("command"), command}});
}

void AgentWindow::clearPreview() {
    prepared_.reset();
    pendingPreview_.reset();
    for (auto field : {name_, email_, phone_}) field->clear();
    matchedWorkflow_->clear();
    refresh();
}

void AgentWindow::preview() {
    clearPreview();
    QList<SavedForm> matches;
    try {
        matches = matchWorkflows(instruction_->text(), store_.workflows());
    } catch (const std::exception&) {
        notice_->setText(QStringLiteral("无法读取本地流程。"));
        return;
    }
    if (matches.size() != 1) {
        notice_->setText(matches.isEmpty() ? QStringLiteral("没有匹配的流程，请指定已保存的流程名。") :
            QStringLiteral("找到多个流程，请在任务中写明其中一个流程名。"));
        return;
    }
    const QFileInfo file(attachment_->text().trimmed());
    if (!file.isFile() || file.suffix().compare(QStringLiteral("pdf"), Qt::CaseInsensitive) != 0) {
        notice_->setText(QStringLiteral("请选择一份 PDF 简历。"));
        return;
    }
    pendingPreview_ = matches.front();
    reader_.setArguments({binary(QStringLiteral("read_resume.py")), file.absoluteFilePath()});
    reader_.start();
    readerWatchdog_.start(12000);
    notice_->setText(QStringLiteral("正在本机解析 PDF。"));
    refresh();
}

void AgentWindow::readDocument() {
    readerWatchdog_.stop();
    const auto response = QJsonDocument::fromJson(reader_.readAllStandardOutput()).object();
    if (pendingPreview_) {
        const auto status = response.value(QStringLiteral("status")).toString();
        if (reader_.exitCode() == 0 && status == QStringLiteral("ok")) {
            const auto fields = response.value(QStringLiteral("fields")).toObject();
            prepared_ = pendingPreview_;
            name_->setText(fields.value(QStringLiteral("name")).toString());
            email_->setText(fields.value(QStringLiteral("email")).toString());
            phone_->setText(fields.value(QStringLiteral("phone")).toString());
            matchedWorkflow_->setText(QStringLiteral("将运行「%1」，目标为本机测试录入窗口。").arg(prepared_->name));
            notice_->setText(QStringLiteral("请核对附件字段。提取不到或有多个候选值的字段可以手工填写。"));
        } else {
            notice_->setText(status == QStringLiteral("noText") ? QStringLiteral("PDF 没有可提取的文本，请选择文字版简历。") :
                QStringLiteral("无法读取这份 PDF，请检查文件及本机 Python PDF 依赖。"));
        }
        pendingPreview_.reset();
    }
    refresh();
}

void AgentWindow::run() {
    if (!prepared_) return;
    runParameters_ = {{QStringLiteral("name"), name_->text().trimmed()},
        {QStringLiteral("email"), email_->text().trimmed()}, {QStringLiteral("phone"), phone_->text().trimmed()}};
    const auto address = runParameters_.value(QStringLiteral("email")).toString();
    const auto number = runParameters_.value(QStringLiteral("phone")).toString();
    static const QRegularExpression emailPattern(QStringLiteral(R"(^[^\s@]+@[^\s@]+\.[^\s@.]+$)"));
    static const QRegularExpression phonePattern(QStringLiteral(R"(^\+?[0-9][0-9 ()-]{6,30}[0-9]$)"));
    if (!emailPattern.match(address).hasMatch() || !phonePattern.match(number).hasMatch()) {
        notice_->setText(QStringLiteral("请检查邮箱和电话号码格式。"));
        return;
    }
    runSteps_ = {QStringLiteral("focus-form")};
    for (const auto& step : prepared_->steps) {
        const auto key = step.toString();
        runSteps_.append(key == QStringLiteral("submit") ? QStringLiteral("submit-form") : QStringLiteral("fill-") + key);
    }
    stepIndex_ = 0;
    waitingForResult_ = false;
    submitOutcomeUnknown_ = false;
    activeForm_ = prepared_;
    mode_ = Mode::replaying;
    notice_->setText(QStringLiteral("正在打开测试录入窗口。"));
    startFixture();
}

void AgentWindow::bootWorker() {
    if (mode_ == Mode::idle) return;
    if (mode_ == Mode::replaying) {
        try {
            store_.beginRun(session_, *activeForm_);
        } catch (const std::exception&) {
            finish(QStringLiteral("无法创建执行记录。"));
            return;
        }
    }
    worker_.start();
}

void AgentWindow::startWorkerSession() {
    QJsonObject message{{QStringLiteral("processId"), fixture_.processId()}};
    if (mode_ == Mode::recording) {
        message.insert(QStringLiteral("command"), QStringLiteral("captureForm"));
    } else if (mode_ == Mode::replaying && activeForm_) {
        message.insert(QStringLiteral("command"), QStringLiteral("startRun"));
        message.insert(QStringLiteral("parameters"), runParameters_);
        message.insert(QStringLiteral("workflow"), QJsonObject{
            {QStringLiteral("schemaVersion"), 1}, {QStringLiteral("versionId"), activeForm_->id},
            {QStringLiteral("window"), QStringLiteral("resume-window")}, {QStringLiteral("steps"), activeForm_->steps}});
    } else {
        worker_.closeWriteChannel();
        return;
    }
    message.insert(QStringLiteral("requestId"), requestId_);
    send(message);
}

void AgentWindow::send(QJsonObject request) {
    request.insert(QStringLiteral("schemaVersion"), 1);
    request.insert(QStringLiteral("sessionId"), session_);
    if (!request.contains(QStringLiteral("requestId"))) request.insert(QStringLiteral("requestId"), id());
    worker_.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
}

void AgentWindow::readWorker() {
    buffer_ += worker_.readAllStandardOutput();
    qsizetype end{};
    while ((end = buffer_.indexOf('\n')) >= 0) {
        const auto line = buffer_.first(end);
        buffer_.remove(0, end + 1);
        acceptEvent(QJsonDocument::fromJson(line).object());
    }
    if (buffer_.size() > 65536) {
        finish(QStringLiteral("执行器返回了无效消息。"), QStringLiteral("interrupted"));
        worker_.kill();
    }
}

void AgentWindow::acceptEvent(const QJsonObject& event) {
    if (mode_ == Mode::idle || event.value(QStringLiteral("schemaVersion")).toInt() != 1 ||
        event.value(QStringLiteral("requestId")).toString() != requestId_) return;
    const auto type = event.value(QStringLiteral("event")).toString();
    const auto code = event.value(QStringLiteral("code")).toString();
    if (type == QStringLiteral("rejected")) {
        finish(QStringLiteral("执行请求未通过验证。请检查参数和录制步骤。"), QStringLiteral("failed"));
        return;
    }
    if (event.value(QStringLiteral("sessionId")).toString() != session_) return;
    try {
        if (type == QStringLiteral("formCaptureReady") && mode_ == Mode::recording) {
            watchdog_.start(610000);
            notice_->setText(QStringLiteral("正在录制。请在测试窗口填写三个字段，然后点击保存候选人。"));
        } else if (type == QStringLiteral("formCaptured") && mode_ == Mode::recording) {
            if (code == QStringLiteral("ok")) captured_ = event.value(QStringLiteral("steps")).toArray();
            finish(captured_.isEmpty() ? QStringLiteral("录制未完成。请重新演示填写和保存。") :
                QStringLiteral("录制完成。输入流程名称并点击保存录制。"));
        } else if (mode_ == Mode::replaying) {
            const auto step = event.value(QStringLiteral("stepId")).toString();
            if (type == QStringLiteral("stepReady") && step == runSteps_.value(stepIndex_) && !step.isEmpty() &&
                store_.beforeDispatch(session_, step)) {
                waitingForResult_ = true;
                if (step == QStringLiteral("submit-form")) submitOutcomeUnknown_ = true;
                watchdog_.start(9000);
                notice_->setText(labelForStep(step));
                send({{QStringLiteral("command"), QStringLiteral("continueStep")}, {QStringLiteral("stepId"), step},
                    {QStringLiteral("token"), event.value(QStringLiteral("token"))}});
            } else if (type == QStringLiteral("stepResult") && step == runSteps_.value(stepIndex_) && !step.isEmpty()) {
                const auto state = event.value(QStringLiteral("dispatchState")).toString();
                if (state == QStringLiteral("notSent") || waitingForResult_) {
                    store_.stepResult(session_, step, state);
                    waitingForResult_ = false;
                    if (step == QStringLiteral("submit-form") && state != QStringLiteral("outcomeUnknown")) {
                        submitOutcomeUnknown_ = false;
                    }
                    if (state == QStringLiteral("confirmed")) ++stepIndex_;
                }
            } else if (type == QStringLiteral("runFinished")) {
                auto state = event.value(QStringLiteral("status")).toString();
                if (state == QStringLiteral("succeeded") && stepIndex_ == runSteps_.size()) {
                    clearPreview();
                    finish(QStringLiteral("录入成功，测试系统已确认保存。"), state);
                } else {
                    if (state == QStringLiteral("succeeded")) state = QStringLiteral("interrupted");
                    finish(QStringLiteral("录入未完成。若提交结果未知，请按测试窗口状态核对。"), state);
                }
            }
        }
    } catch (const std::exception&) {
        finish(QStringLiteral("本地记录写入失败，操作已停止。请核对目标窗口。"), QStringLiteral("interrupted"));
        worker_.kill();
    }
}

void AgentWindow::finish(QString message, QString state) {
    const auto previous = mode_;
    mode_ = Mode::idle;
    restartFixture_ = false;
    watchdog_.stop();
    worker_.closeWriteChannel();
    if (previous == Mode::replaying && !state.isEmpty()) {
        try {
            if (submitOutcomeUnknown_) {
                if (targetRecordMatches()) {
                    store_.stepResult(session_, QStringLiteral("submit-form"), QStringLiteral("confirmed"));
                    state = QStringLiteral("succeeded");
                    clearPreview();
                    message = QStringLiteral("已从测试系统记录核对到本次录入结果。");
                } else {
                    state = QStringLiteral("needsReview");
                    pendingReview_ = session_;
                    clearPreview();
                    message = QStringLiteral("上次提交结果待核对。查看测试系统记录后，再点击已核对上次提交。");
                }
            }
            store_.finishRun(session_, state);
        } catch (const std::exception&) {
            message = QStringLiteral("无法写入执行终态。请核对测试窗口。");
        }
    }
    runParameters_ = {};
    activeForm_.reset();
    notice_->setText(std::move(message));
    refresh();
}

bool AgentWindow::targetRecordMatches() const {
    QFile file(store_.recordPath(session_));
    return file.open(QIODevice::ReadOnly) && file.size() <= 4096 &&
        QJsonDocument::fromJson(file.readAll()).object() == runParameters_;
}

void AgentWindow::loadPendingReview() {
    pendingReview_ = store_.pendingSubmission();
    if (!pendingReview_.isEmpty()) {
        notice_->setText(QStringLiteral("上次提交结果待核对。查看测试系统记录后，再点击已核对上次提交。"));
    }
}

} // namespace lingxi
