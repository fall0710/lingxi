#include "app/desktop_window.hpp"
#include "app/attachment_plan.hpp"
#include "app/desktop_task_dialog.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSplitter>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTableWidget>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

namespace lingxi {
namespace {

QString id() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }

QString binary(const QString& name) {
    return QDir(QCoreApplication::applicationDirPath()).filePath(name);
}

QString normalized(const QString& value) {
    return value.simplified().normalized(QString::NormalizationForm_KC).toCaseFolded();
}

QString selectorText(const QJsonObject& locator) {
    const auto autom = locator.value(QStringLiteral("automationId")).toString();
    return autom.isEmpty() ? locator.value(QStringLiteral("name")).toString() : QStringLiteral("#") + autom;
}

QTableWidgetItem* readonly(const QString& text) {
    auto* cell = new QTableWidgetItem(text);
    cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
    return cell;
}

void setupTable(QTableWidget* table, const QStringList& headers) {
    table->setColumnCount(static_cast<int>(headers.size()));
    table->setHorizontalHeaderLabels(headers);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->verticalHeader()->setVisible(false);
    table->setAlternatingRowColors(true);
}

} // namespace

DesktopWindow::DesktopWindow(LocalStore& store) : store_(store) {
    setWindowTitle(QStringLiteral("灵犀"));
    setMinimumSize(900, 540);
    setStyleSheet(QStringLiteral(
        "QWidget { color:#24334a; }"
        "QLabel#product { color:#24334a; font-size:25px; font-weight:700; }"
        "QLabel#notice { color:#304b70; padding:6px; }"
        "QPushButton { padding:5px 10px; }"
        "QLineEdit { padding:5px; }"
        "QTableWidget { gridline-color:#dde4f0; alternate-background-color:#f3f6fa; }"));
    auto* surface = new QVBoxLayout(this);
    auto* heading = new QLabel(QStringLiteral("灵犀  工作流"));
    heading->setObjectName(QStringLiteral("product"));
    surface->addWidget(heading);
    auto* targetRow = new QHBoxLayout;
    pick_ = new QPushButton(QStringLiteral("选择目标窗口 · 3 秒"));
    pick_->setObjectName(QStringLiteral("pickTarget"));
    targetLabel_ = new QLabel(QStringLiteral("尚未选择窗口"));
    targetLabel_->setObjectName(QStringLiteral("targetWindow"));
    targetLabel_->setTextFormat(Qt::PlainText);
    targetRow->addWidget(pick_);
    targetRow->addWidget(targetLabel_, 1);
    surface->addLayout(targetRow);
    auto* split = new QSplitter;
    auto* catalog = new QWidget;
    auto* catalogLayout = new QVBoxLayout(catalog);
    catalogLayout->addWidget(new QLabel(QStringLiteral("已保存流程")));
    library_ = new QListWidget;
    catalogLayout->addWidget(library_);
    split->addWidget(catalog);
    auto* tabs = new QTabWidget;
    tabs->setObjectName(QStringLiteral("workflowTabs"));
    auto* author = new QWidget;
    auto* authorLayout = new QVBoxLayout(author);
    auto* authorActions = new QHBoxLayout;
    record_ = new QPushButton(QStringLiteral("开始录制"));
    recordVisual_ = new QPushButton(QStringLiteral("视觉录制"));
    recordVisual_->setObjectName(QStringLiteral("startVisualCapture"));
    recordVisual_->setToolTip(QStringLiteral("用所选窗口画面录制鼠标点击和页面变化，画面特征保存在本机。"));
    stop_ = new QPushButton(QStringLiteral("停止"));
    record_->setObjectName(QStringLiteral("startCapture"));
    stop_->setObjectName(QStringLiteral("stopCapture"));
    authorActions->addWidget(record_);
    authorActions->addWidget(recordVisual_);
    authorActions->addWidget(stop_);
    auto* moveUp = new QPushButton(QStringLiteral("上移步骤"));
    auto* moveDown = new QPushButton(QStringLiteral("下移步骤"));
    auto* remove = new QPushButton(QStringLiteral("移除步骤"));
    authorActions->addWidget(moveUp);
    authorActions->addWidget(moveDown);
    authorActions->addWidget(remove);
    authorActions->addStretch();
    authorLayout->addLayout(authorActions);
    steps_ = new QTableWidget;
    steps_->setObjectName(QStringLiteral("recordedSteps"));
    setupTable(steps_, {QStringLiteral("动作"), QStringLiteral("控件"), QStringLiteral("参数名称"),
        QStringLiteral("验证控件"), QStringLiteral("成功提示包含")});
    authorLayout->addWidget(steps_, 1);
    auto* nameRow = new QHBoxLayout;
    title_ = new QLineEdit;
    title_->setObjectName(QStringLiteral("workflowName"));
    title_->setMaxLength(64);
    title_->setPlaceholderText(QStringLiteral("流程名称，例如 客户资料登记"));
    save_ = new QPushButton(QStringLiteral("验证并保存"));
    save_->setObjectName(QStringLiteral("saveWorkflow"));
    nameRow->addWidget(title_, 1);
    nameRow->addWidget(save_);
    authorLayout->addLayout(nameRow);
    tabs->addTab(author, QStringLiteral("录制与编辑"));

    auto* use = new QWidget;
    auto* useLayout = new QVBoxLayout(use);
    instruction_ = new QLineEdit;
    instruction_->setObjectName(QStringLiteral("desktopInstruction"));
    instruction_->setMaxLength(1000);
    instruction_->setPlaceholderText(QStringLiteral("描述要完成的操作，或输入已保存的流程名"));
    auto* taskRow = new QHBoxLayout;
    plan_ = new QPushButton(QStringLiteral("AI 规划操作"));
    plan_->setObjectName(QStringLiteral("planDesktopTask"));
    taskRow->addWidget(instruction_, 1);
    taskRow->addWidget(plan_);
    useLayout->addLayout(taskRow);
    auto* runActions = new QHBoxLayout;
    preview_ = new QPushButton(QStringLiteral("匹配流程"));
    preview_->setObjectName(QStringLiteral("matchWorkflow"));
    inspect_ = new QPushButton(QStringLiteral("识别当前表单"));
    inspect_->setObjectName(QStringLiteral("inspectDesktopForm"));
    semantic_ = new QPushButton(QStringLiteral("AI 理解附件"));
    semantic_->setObjectName(QStringLiteral("analyzeAttachment"));
    attach_ = new QPushButton(QStringLiteral("按同名字段读取"));
    auto* cancelRun = new QPushButton(QStringLiteral("取消运行"));
    runActions->addWidget(preview_);
    runActions->addWidget(inspect_);
    runActions->addWidget(semantic_);
    runActions->addWidget(attach_);
    runActions->addWidget(cancelRun);
    runActions->addStretch();
    useLayout->addLayout(runActions);
    selectedWorkflow_ = new QLabel;
    selectedWorkflow_->setTextFormat(Qt::PlainText);
    useLayout->addWidget(selectedWorkflow_);
    attachmentLabel_ = new QLabel;
    attachmentLabel_->setTextFormat(Qt::PlainText);
    useLayout->addWidget(attachmentLabel_);
    parameters_ = new QTableWidget;
    parameters_->setObjectName(QStringLiteral("desktopParameters"));
    setupTable(parameters_, {QStringLiteral("参数"), QStringLiteral("本次输入"), QStringLiteral("来源")});
    useLayout->addWidget(parameters_, 1);
    taskResults_ = new QPlainTextEdit;
    taskResults_->setObjectName(QStringLiteral("desktopTaskResults"));
    taskResults_->setReadOnly(true);
    taskResults_->setAccessibleName(QStringLiteral("目标窗口读取结果"));
    taskResults_->setMaximumBlockCount(120);
    taskResults_->setMaximumHeight(130);
    taskResults_->hide();
    useLayout->addWidget(taskResults_);
    execute_ = new QPushButton(QStringLiteral("确认并运行"));
    execute_->setObjectName(QStringLiteral("desktopExecute"));
    useLayout->addWidget(execute_);
    reviewed_ = new QPushButton(QStringLiteral("已核对上次动作"));
    useLayout->addWidget(reviewed_);
    tabs->addTab(use, QStringLiteral("运行流程"));
    split->addWidget(tabs);
    split->setSizes({210, 690});
    surface->addWidget(split, 1);
    notice_ = new QLabel(QStringLiteral("先选择目标窗口。然后演示操作并确认可观察的成功条件。"));
    notice_->setObjectName(QStringLiteral("notice"));
    notice_->setTextFormat(Qt::PlainText);
    notice_->setWordWrap(true);
    surface->addWidget(notice_);

    for (auto* process : {&worker_, &attachment_}) {
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove(QStringLiteral("DEEPSEEK_API_KEY"));
        process->setProcessEnvironment(environment);
        process->setStandardErrorFile(QProcess::nullDevice());
    }
    worker_.setProgram(binary(QStringLiteral("lingxi-worker.exe")));
    attachment_.setProgram(qEnvironmentVariable("LINGXI_PYTHON", QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE)));
    watchdog_.setSingleShot(true);
    attachmentTimeout_.setSingleShot(true);

    connect(pick_, &QPushButton::clicked, this, &DesktopWindow::chooseTarget);
    connect(record_, &QPushButton::clicked, this, [this] { startCapture(false); });
    connect(recordVisual_, &QPushButton::clicked, this, [this] { startCapture(true); });
    connect(stop_, &QPushButton::clicked, this, &DesktopWindow::cancel);
    connect(cancelRun, &QPushButton::clicked, this, [this] { if (job_ == Job::run) cancel(); });
    connect(moveUp, &QPushButton::clicked, this, [this] { editOrder(-1); });
    connect(moveDown, &QPushButton::clicked, this, [this] { editOrder(1); });
    connect(remove, &QPushButton::clicked, this, [this] { editOrder(0); });
    connect(save_, &QPushButton::clicked, this, &DesktopWindow::saveDraft);
    connect(preview_, &QPushButton::clicked, this, &DesktopWindow::preview);
    connect(inspect_, &QPushButton::clicked, this, &DesktopWindow::inspectCurrent);
    connect(plan_, &QPushButton::clicked, this, &DesktopWindow::planTask);
    connect(attach_, &QPushButton::clicked, this, [this] { attach(false); });
    connect(semantic_, &QPushButton::clicked, this, [this] { attach(true); });
    connect(parameters_, &QTableWidget::cellChanged, this, [this](int row, int column) {
        if (column == 1 && parameters_->item(row, 2)) {
            parameters_->item(row, 2)->setText(parameters_->item(row, 1)->text().isEmpty() ?
                QString{} : QStringLiteral("手工填写"));
        }
    });
    connect(execute_, &QPushButton::clicked, this, &DesktopWindow::run);
    connect(reviewed_, &QPushButton::clicked, this, [this] {
        try {
            store_.markReviewed(pendingReview_);
            QString description;
            pendingReview_ = store_.pendingDesktopAction(&description);
            notice_->setText(pendingReview_.isEmpty() ? QStringLiteral("已登记人工核对。") :
                QStringLiteral("%1的结果仍需核对。").arg(description));
        } catch (const std::exception&) {
            notice_->setText(QStringLiteral("无法写入核对记录。"));
        }
        refresh();
    });
    connect(instruction_, &QLineEdit::textChanged, this, [this] {
        prepared_.reset();
        inspectedHandle_ = {};
        parameters_->setRowCount(0);
        selectedWorkflow_->clear();
        attachmentLabel_->clear();
        refresh();
    });
    connect(library_, &QListWidget::itemDoubleClicked, this, [this, tabs](QListWidgetItem* item) {
        if (job_ != Job::idle || attachment_.state() != QProcess::NotRunning) return;
        instruction_->setText(QStringLiteral("使用「%1」").arg(item->text()));
        tabs->setCurrentIndex(1);
        preview();
    });
    connect(&worker_, &QProcess::started, this, [this] {
        if (job_ != Job::idle && !cancelRequested_) send(request_);
        request_ = {};
    });
    connect(&worker_, &QProcess::readyReadStandardOutput, this, &DesktopWindow::readWorker);
    connect(&worker_, &QProcess::finished, this, [this] {
        if (job_ != Job::idle) finish(QStringLiteral("执行器已中断，请到目标窗口核对最后一步。"), QStringLiteral("interrupted"));
        refresh();
    });
    connect(&worker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) finish(QStringLiteral("无法启动执行器。"), QStringLiteral("failed"));
    });
    connect(&watchdog_, &QTimer::timeout, this, [this] {
        finish(QStringLiteral("运行超时。先核对目标窗口的状态。"), QStringLiteral("interrupted"));
        worker_.kill();
    });
    connect(&attachment_, &QProcess::finished, this, &DesktopWindow::bindAttachment);
    connect(&attachment_, &QProcess::started, this, [this] {
        if (semanticAttachment_) attachment_.write(attachmentRequest_);
        attachmentRequest_.clear();
        attachment_.closeWriteChannel();
    });
    connect(&attachment_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart) return;
        attachmentTimeout_.stop();
        attachmentRequest_.clear();
        auto environment = attachment_.processEnvironment();
        environment.remove(QStringLiteral("DEEPSEEK_API_KEY"));
        attachment_.setProcessEnvironment(environment);
        notice_->setText(QStringLiteral("无法启动本机附件解析程序。"));
        refresh();
    });
    connect(&attachmentTimeout_, &QTimer::timeout, this, [this] { attachment_.kill(); });
    reload();
    QString description;
    pendingReview_ = store_.pendingDesktopAction(&description);
    if (!pendingReview_.isEmpty()) notice_->setText(QStringLiteral("%1的结果待核对。请查看目标后登记核对。").arg(description));
    refresh();
}

DesktopWindow::~DesktopWindow() {
    for (auto* process : {&worker_, &attachment_}) {
        disconnect(process, nullptr, this, nullptr);
        if (process->state() != QProcess::NotRunning) {
            process->kill();
            process->waitForFinished(1500);
        }
    }
}

void DesktopWindow::reload() {
    library_->clear();
    for (const auto& workflow : store_.desktopWorkflows()) library_->addItem(workflow.name);
}

void DesktopWindow::refresh() {
    const bool idle = job_ == Job::idle && worker_.state() == QProcess::NotRunning &&
        attachment_.state() == QProcess::NotRunning && !picking_;
    pick_->setEnabled(idle);
    record_->setEnabled(idle && target_.has_value());
    recordVisual_->setEnabled(record_->isEnabled());
    stop_->setEnabled(job_ == Job::capture);
    save_->setEnabled(idle && !draft_.isEmpty());
    preview_->setEnabled(idle);
    inspect_->setEnabled(idle && target_.has_value());
    plan_->setEnabled(idle && target_.has_value() && pendingReview_.isEmpty());
    attach_->setEnabled(idle && prepared_.has_value() && parameters_->rowCount() != 0);
    semantic_->setEnabled(attach_->isEnabled());
    execute_->setEnabled(idle && pendingReview_.isEmpty() && prepared_.has_value() && target_.has_value());
    execute_->setText(inspectedHandle_ ? QStringLiteral("确认并填写") : QStringLiteral("确认并运行"));
    reviewed_->setVisible(!pendingReview_.isEmpty());
    reviewed_->setEnabled(idle);
    instruction_->setReadOnly(!idle);
    library_->setEnabled(idle);
    parameters_->setEnabled(idle);
    steps_->setEnabled(idle);
    title_->setReadOnly(!idle);
}

void DesktopWindow::chooseTarget() {
    picking_ = true;
    refresh();
    showMinimized();
    QTimer::singleShot(3000, this, [this] {
        handle_ = GetForegroundWindow();
        target_ = identifyWindow(handle_);
        if (target_ && target_->processId == GetCurrentProcessId()) target_.reset();
        if (inspectedHandle_ && inspectedHandle_ != handle_) {
            prepared_.reset();
            inspectedHandle_ = {};
            parameters_->setRowCount(0);
            selectedWorkflow_->clear();
            attachmentLabel_->clear();
        }
        picking_ = false;
        showNormal();
        if (target_) {
            targetLabel_->setText(QStringLiteral("%1  ·  %2").arg(QString::fromStdWString(target_->title),
                QFileInfo(QString::fromStdWString(target_->image)).fileName()));
            notice_->setText(QStringLiteral("已选定窗口。可以录制、运行已保存的流程，或描述任务并生成操作计划。"));
        } else {
            targetLabel_->setText(QStringLiteral("尚未选择窗口"));
            notice_->setText(QStringLiteral("请再次选择，并在三秒内切换到已打开的目标应用。"));
        }
        refresh();
    });
}

QJsonObject DesktopWindow::targetApplication() const {
    return {{QStringLiteral("image"), QString::fromStdWString(target_->image)},
        {QStringLiteral("className"), QString::fromStdWString(target_->className)}};
}

QJsonObject DesktopWindow::liveTarget() const {
    return {{QStringLiteral("processId"), static_cast<qint64>(target_->processId)},
        {QStringLiteral("windowHandle"), QString::number(reinterpret_cast<quintptr>(handle_))}};
}

void DesktopWindow::startCapture(bool visual) {
    recordedApplication_ = targetApplication();
    auto message = liveTarget();
    message.insert(QStringLiteral("command"), visual ? QStringLiteral("captureVisual") : QStringLiteral("captureDesktop"));
    message.insert(QStringLiteral("application"), recordedApplication_);
    showDraft({});
    launch(Job::capture, message);
    notice_->setText(visual ? QStringLiteral("请切到选定窗口，等画面稳定后开始点击。灵犀正在连接窗口画面。") :
        QStringLiteral("正在连接录制器。出现「正在录制」后，切到选定窗口演示。"));
}

void DesktopWindow::showDraft(const QJsonArray& draft) {
    draft_ = draft;
    steps_->setRowCount(static_cast<int>(draft.size()));
    for (qsizetype row = 0; row < draft.size(); ++row) {
        const auto step = draft[row].toObject();
        const auto action = step.value(QStringLiteral("action")).toString();
        const int index = static_cast<int>(row);
        if (action == QStringLiteral("visualClick")) {
            const auto anchor = step.value(QStringLiteral("visual")).toObject();
            steps_->setItem(index, 0, readonly(QStringLiteral("视觉点击")));
            steps_->setItem(index, 1, readonly(QStringLiteral("窗口内第 %1、%2 像素")
                .arg(anchor.value(QStringLiteral("x")).toInt()).arg(anchor.value(QStringLiteral("y")).toInt())));
            steps_->setItem(index, 2, readonly({}));
            steps_->setItem(index, 3, readonly(QStringLiteral("选定窗口")));
            steps_->setItem(index, 4, readonly(QStringLiteral("匹配演示后的画面")));
            continue;
        }
        const auto target = step.value(QStringLiteral("target")).toObject();
        const auto label = step.value(QStringLiteral("label")).toString();
        const bool button = action == QStringLiteral("invoke");
        const bool toggle = action == QStringLiteral("toggle");
        const auto actionLabel = button ? QStringLiteral("点击") :
            toggle ? (step.value(QStringLiteral("checked")).toBool() ? QStringLiteral("开启开关") : QStringLiteral("关闭开关")) :
            action == QStringLiteral("selectItem") ? QStringLiteral("选择列表项") : QStringLiteral("填写");
        steps_->setItem(index, 0, readonly(actionLabel));
        steps_->setItem(index, 1, readonly(label + QStringLiteral(" ") + selectorText(target)));
        const auto savedLabel = step.value(QStringLiteral("parameterLabel")).toString(label.isEmpty() ? selectorText(target) : label);
        steps_->setItem(index, 2, button || toggle ? readonly({}) : new QTableWidgetItem(savedLabel));
        if (button) {
            auto* observed = new QComboBox;
            const auto candidates = step.value(QStringLiteral("observations")).toArray();
            for (const auto& candidate : candidates) {
                observed->addItem(selectorText(candidate.toObject()), candidate.toObject());
            }
            if (observed->count() == 0) observed->addItem(QStringLiteral("未观察到文字变化"));
            observed->setCurrentIndex(step.value(QStringLiteral("observationIndex")).toInt());
            steps_->setCellWidget(index, 3, observed);
            steps_->setItem(index, 4, new QTableWidgetItem(step.value(QStringLiteral("successText")).toString()));
        } else {
            steps_->setItem(index, 3, readonly({}));
            steps_->setItem(index, 4, readonly({}));
        }
    }
    refresh();
}

void DesktopWindow::editOrder(int offset) {
    const int current = steps_->currentRow();
    const int destination = current + offset;
    if (job_ != Job::idle || current < 0 || destination < 0 || destination >= steps_->rowCount()) return;
    QJsonArray updated;
    for (int row = 0; row < steps_->rowCount(); ++row) {
        if (offset == 0 && row == current) continue;
        const int source = offset == 0 ? row : row == current ? destination : row == destination ? current : row;
        auto step = draft_[source].toObject();
        if (auto* combo = qobject_cast<QComboBox*>(steps_->cellWidget(source, 3))) {
            step.insert(QStringLiteral("observationIndex"), combo->currentIndex());
            step.insert(QStringLiteral("successText"), steps_->item(source, 4)->text());
        } else if (step.value(QStringLiteral("action")).toString() == QStringLiteral("setValue") ||
                   step.value(QStringLiteral("action")).toString() == QStringLiteral("selectItem")) {
            step.insert(QStringLiteral("parameterLabel"), steps_->item(source, 2)->text());
        }
        updated.append(step);
    }
    steps_->setRowCount(0);
    showDraft(updated);
    if (offset != 0) steps_->setCurrentCell(destination, 0);
}

void DesktopWindow::saveDraft() {
    const auto name = title_->text().simplified();
    if (name.isEmpty()) {
        notice_->setText(QStringLiteral("请给流程命名。"));
        return;
    }
    QJsonArray steps;
    QJsonObject labels;
    QJsonObject examples;
    for (qsizetype row = 0; row < draft_.size(); ++row) {
        const auto raw = draft_[row].toObject();
        const auto action = raw.value(QStringLiteral("action")).toString();
        const auto key = QStringLiteral("step-%1").arg(row + 1);
        QJsonObject step{{QStringLiteral("id"), key}, {QStringLiteral("action"), action}};
        if (action == QStringLiteral("visualClick")) {
            step.insert(QStringLiteral("visual"), raw.value(QStringLiteral("visual")));
            steps.append(step);
            continue;
        }
        step.insert(QStringLiteral("target"), raw.value(QStringLiteral("target")));
        const auto index = static_cast<int>(row);
        if (action == QStringLiteral("invoke")) {
            const auto observed = qobject_cast<QComboBox*>(steps_->cellWidget(index, 3))->currentData().toJsonObject();
            const auto expected = steps_->item(index, 4)->text().trimmed();
            if (observed.isEmpty() || expected.isEmpty() || expected.size() > 128) {
                notice_->setText(QStringLiteral("第 %1 步需要选定变化的文字控件，并填写可核对的成功提示。").arg(row + 1));
                return;
            }
            step.insert(QStringLiteral("observation"), observed);
            step.insert(QStringLiteral("contains"), expected);
        } else if (action == QStringLiteral("toggle")) {
            step.insert(QStringLiteral("checked"), raw.value(QStringLiteral("checked")));
        } else {
            const auto label = steps_->item(index, 2)->text().simplified();
            if (label.isEmpty() || label.size() > 80) {
                notice_->setText(QStringLiteral("请填写第 %1 步的参数名称，最多 80 字符。").arg(row + 1));
                return;
            }
            const auto parameter = QStringLiteral("p%1").arg(row + 1);
            step.insert(QStringLiteral("parameter"), parameter);
            labels.insert(parameter, label);
            examples.insert(parameter, QStringLiteral("example"));
        }
        steps.append(step);
    }
    const auto version = id();
    const QJsonObject definition{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("versionId"), version},
        {QStringLiteral("window"), QStringLiteral("desktop-window")}, {QStringLiteral("application"), recordedApplication_},
        {QStringLiteral("steps"), steps}};
    saving_ = SavedDesktop{version, name, definition, labels};
    launch(Job::validate, {{QStringLiteral("command"), QStringLiteral("validateWorkflow")},
        {QStringLiteral("workflow"), definition}, {QStringLiteral("parameters"), examples}});
}

void DesktopWindow::preview() {
    prepared_.reset();
    inspectedHandle_ = {};
    parameters_->setRowCount(0);
    const auto command = normalized(instruction_->text());
    QList<SavedDesktop> matches;
    try {
        if (!command.contains(QStringLiteral("不要")) && !command.contains(QStringLiteral("不用")) &&
            !command.startsWith(QStringLiteral("别"))) {
            const auto quotation = command.indexOf(QStringLiteral("「"));
            const auto end = command.indexOf(QStringLiteral("」"), quotation + 1);
            const auto explicitName = quotation >= 0 && end > quotation ?
                command.mid(quotation + 1, end - quotation - 1).trimmed() : QString{};
            for (const auto& workflow : store_.desktopWorkflows()) {
                const auto name = normalized(workflow.name);
                if ((quotation >= 0 ? explicitName == name : command.contains(name))) matches.append(workflow);
            }
        }
    } catch (const std::exception&) {
        notice_->setText(QStringLiteral("无法读取本地流程库。"));
        refresh();
        return;
    }
    if (matches.size() != 1) {
        if (matches.isEmpty() && command.contains(QStringLiteral("当前窗口")) && target_ &&
            !command.contains(QStringLiteral("不要")) && !command.contains(QStringLiteral("不用"))) {
            inspectCurrent();
            return;
        }
        selectedWorkflow_->clear();
        notice_->setText(matches.isEmpty() ? QStringLiteral("没有匹配的流程。请在任务中写明已保存的名称。") :
            QStringLiteral("匹配了多个流程，请使用左侧的流程名称明确选择。"));
        refresh();
        return;
    }
    prepared_ = matches.front();
    populateParameters();
    notice_->setText(QStringLiteral("可让 AI 理解附件并预填参数。核对值和出处后，再确认运行。"));
    refresh();
}

void DesktopWindow::inspectCurrent() {
    if (!target_) return;
    prepared_.reset();
    inspectedHandle_ = {};
    selectedWorkflow_->clear();
    parameters_->setRowCount(0);
    attachmentLabel_->clear();
    auto request = liveTarget();
    request.insert(QStringLiteral("application"), targetApplication());
    request.insert(QStringLiteral("command"), QStringLiteral("inspectDesktop"));
    launch(Job::inspect, request);
    notice_->setText(QStringLiteral("正在读取选定窗口的字段和标签。"));
}

void DesktopWindow::prepareDetectedForm(const QJsonArray& fields) {
    QJsonObject labels;
    QJsonArray steps;
    for (const auto& value : fields) {
        const auto field = value.toObject();
        const auto label = field.value(QStringLiteral("label")).toString();
        const auto action = field.value(QStringLiteral("action")).toString();
        const auto target = field.value(QStringLiteral("target")).toObject();
        if (label.isEmpty() || label.size() > 80 || target.value(QStringLiteral("automationId")).toString().isEmpty() ||
            (action != QStringLiteral("setValue") && action != QStringLiteral("selectItem"))) continue;
        const auto key = QStringLiteral("detected-%1").arg(steps.size() + 1);
        labels.insert(key, label);
        QJsonObject step{{QStringLiteral("id"), key}, {QStringLiteral("action"), action},
            {QStringLiteral("target"), target}, {QStringLiteral("parameter"), key}};
        if (field.value(QStringLiteral("kind")).toString() == QStringLiteral("integer") && action == QStringLiteral("setValue")) {
            step.insert(QStringLiteral("kind"), QStringLiteral("integer"));
        }
        steps.append(step);
    }
    if (steps.isEmpty()) return;
    const auto version = id();
    const QJsonObject definition{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("versionId"), version},
        {QStringLiteral("window"), QStringLiteral("desktop-window")}, {QStringLiteral("application"), targetApplication()},
        {QStringLiteral("steps"), steps}};
    prepared_ = SavedDesktop{version, QStringLiteral("当前窗口表单"), definition, labels};
    inspectedHandle_ = handle_;
    populateParameters();
}

void DesktopWindow::populateParameters() {
    parameters_->setRowCount(0);
    selectedWorkflow_->setText(QStringLiteral("「%1」  ·  目标 %2").arg(prepared_->name,
        QFileInfo(prepared_->definition.value(QStringLiteral("application")).toObject().value(QStringLiteral("image")).toString()).fileName()));
    for (const auto& step : prepared_->definition.value(QStringLiteral("steps")).toArray()) {
        const auto entry = step.toObject();
        const auto key = entry.value(QStringLiteral("parameter")).toString();
        if (key.isEmpty()) continue;
        const auto row = parameters_->rowCount();
        parameters_->insertRow(row);
        auto* label = readonly(prepared_->parameterLabels.value(key).toString());
        label->setData(Qt::UserRole, key);
        const auto kind = entry.value(QStringLiteral("action")).toString() == QStringLiteral("selectItem") ?
            QStringLiteral("choice") : entry.value(QStringLiteral("kind")).toString(QStringLiteral("text"));
        label->setData(Qt::UserRole + 1, kind);
        parameters_->setItem(row, 0, label);
        parameters_->setItem(row, 1, new QTableWidgetItem);
        parameters_->setItem(row, 2, readonly({}));
    }
}

void DesktopWindow::attach(bool semantic) {
    if (!prepared_ || attachment_.state() != QProcess::NotRunning) return;
    const auto file = QFileDialog::getOpenFileName(this, QStringLiteral("选择附件"), {}, QStringLiteral("文档 (*.pdf *.txt *.json)"));
    if (file.isEmpty()) return;
    auto environment = attachment_.processEnvironment();
    environment.remove(QStringLiteral("DEEPSEEK_API_KEY"));
    if (semantic) {
        const auto consent = QMessageBox::question(this, QStringLiteral("用 DeepSeek 理解附件"),
            QStringLiteral("允许将通用字段名、字段类型和临时引用发送给 DeepSeek？"
                "原始附件、实际值和内部字段留在本机，匹配结果会先显示在本地预览中。"),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (consent != QMessageBox::Yes) return;
        auto key = qEnvironmentVariable("DEEPSEEK_API_KEY").trimmed();
        if (key.isEmpty()) {
            bool accepted{};
            key = QInputDialog::getText(this, QStringLiteral("DeepSeek API 密钥"),
                QStringLiteral("输入本次分析使用的密钥"), QLineEdit::Password, {}, &accepted).trimmed();
            if (!accepted || key.isEmpty()) return;
        }
        environment.insert(QStringLiteral("DEEPSEEK_API_KEY"), key);
        attachmentRequestId_ = id();
        QJsonArray slotDefinitions;
        for (int row = 0; row < parameters_->rowCount(); ++row) {
            const auto* item = parameters_->item(row, 0);
            slotDefinitions.append(QJsonObject{{QStringLiteral("id"), item->data(Qt::UserRole).toString()},
                {QStringLiteral("label"), item->text()}, {QStringLiteral("kind"), item->data(Qt::UserRole + 1).toString()}});
        }
        const QJsonObject request{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("requestId"), attachmentRequestId_},
            {QStringLiteral("command"), QStringLiteral("planAttachment")}, {QStringLiteral("slots"), slotDefinitions}};
        attachmentRequest_ = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
    }
    attachmentPath_ = file;
    attachedFor_ = prepared_->id;
    semanticAttachment_ = semantic;
    attachment_.setProcessEnvironment(environment);
    attachment_.setArguments({binary(semantic ? QStringLiteral("plan_attachment.py") : QStringLiteral("read_attachment.py")), file});
    attachment_.start();
    attachmentTimeout_.start(semantic ? 35000 : 15000);
    notice_->setText(semantic ? QStringLiteral("AI 正在分析附件和表单参数。") : QStringLiteral("正在读取本地附件。"));
    refresh();
}

void DesktopWindow::bindAttachment() {
    attachmentTimeout_.stop();
    const auto reply = QJsonDocument::fromJson(attachment_.readAllStandardOutput()).object();
    auto environment = attachment_.processEnvironment();
    environment.remove(QStringLiteral("DEEPSEEK_API_KEY"));
    attachment_.setProcessEnvironment(environment);
    if (!prepared_ || prepared_->id != attachedFor_) { refresh(); return; }
    if (semanticAttachment_) {
        bindSemanticAttachment(reply);
        refresh();
        return;
    }
    if (attachment_.exitCode() != 0 || reply.value(QStringLiteral("status")).toString() != QStringLiteral("ok")) {
        notice_->setText(QStringLiteral("无法读取附件字段。可选择文字版 PDF、UTF-8 文本或 JSON。"));
        refresh();
        return;
    }
    const auto values = reply.value(QStringLiteral("fields")).toObject();
    const QSignalBlocker blocker(parameters_);
    int bound{};
    for (int row = 0; row < parameters_->rowCount(); ++row) {
        const auto name = normalized(parameters_->item(row, 0)->text());
        const auto value = values.value(name).toString();
        parameters_->item(row, 1)->setText(value);
        parameters_->item(row, 2)->setText(value.isEmpty() ? QStringLiteral("待填写") : QStringLiteral("附件同名字段"));
        if (!value.isEmpty()) ++bound;
    }
    attachmentLabel_->setText(QFileInfo(attachmentPath_).fileName());
    notice_->setText(QStringLiteral("已填入 %1 个匹配参数。请补全其余参数并核对内容。").arg(bound));
    refresh();
}

void DesktopWindow::bindSemanticAttachment(const QJsonObject& reply) {
    QSet<QString> parameterIds;
    for (int row = 0; row < parameters_->rowCount(); ++row) {
        parameterIds.insert(parameters_->item(row, 0)->data(Qt::UserRole).toString());
    }
    const auto verified = checkedAttachmentPlan(reply, attachmentRequestId_, parameterIds);
    if (attachment_.exitCode() != 0 || !verified) {
        const auto reason = reply.value(QStringLiteral("code")).toString();
        QString detail = QStringLiteral("AI 分析未完成，本次未更新参数。");
        if (reason == QStringLiteral("providerAuthFailed") || reason == QStringLiteral("apiKeyInvalid")) {
            detail = QStringLiteral("DeepSeek 密钥未通过验证，本次未更新参数。");
        } else if (reason == QStringLiteral("invalidProposal")) {
            detail = QStringLiteral("AI 提案无法在附件中核验，本次未更新参数。");
        } else if (reason == QStringLiteral("noText") || reason == QStringLiteral("noUsableText")) {
            detail = QStringLiteral("附件缺少可分析的文本，本次未更新参数。");
        }
        notice_->setText(detail);
        return;
    }
    const QSignalBlocker blocker(parameters_);
    for (int row = 0; row < parameters_->rowCount(); ++row) {
        const auto id = parameters_->item(row, 0)->data(Qt::UserRole).toString();
        const auto binding = std::ranges::find(*verified, id, &AttachmentBinding::parameterId);
        const bool found = binding != verified->end();
        parameters_->item(row, 1)->setText(found ? binding->value : QString{});
        parameters_->item(row, 2)->setText(found ? QStringLiteral("DeepSeek · 提取文本第 %1 行").arg(binding->line) :
            QStringLiteral("待填写"));
    }
    attachmentLabel_->setText(QFileInfo(attachmentPath_).fileName());
    notice_->setText(QStringLiteral("AI 建议了 %1 项填值，%2 项待填写。核对值和来源后再运行。")
        .arg(verified->size()).arg(parameters_->rowCount() - verified->size()));
}

void DesktopWindow::planTask() {
    using namespace Qt::StringLiterals;
    const auto task = instruction_->text().trimmed();
    if (!target_ || !pendingReview_.isEmpty()) return;
    if (task.isEmpty()) {
        notice_->setText(u"先输入希望在目标窗口中完成的操作。"_s);
        instruction_->setFocus();
        return;
    }
    if (QMessageBox::question(this, u"用 DeepSeek 生成操作计划"_s,
        u"允许向 DeepSeek 发送通用控件类型和临时引用？指令、操作历史和页面原文留在本机。"
        u"计划会先在本地显示。"_s,
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
    auto key = qEnvironmentVariable("DEEPSEEK_API_KEY").trimmed();
    if (key.isEmpty()) {
        bool accepted{};
        key = QInputDialog::getText(this, u"DeepSeek API 密钥"_s, u"输入本次规划使用的密钥"_s,
                                  QLineEdit::Password, {}, &accepted).trimmed();
        if (!accepted || key.isEmpty()) return;
    }
    auto observed = liveTarget();
    const auto application = targetApplication();
    observed.insert(u"application"_s, application);
    const auto progress = taskInstruction_ == task && taskWindow_ == observed ? taskProgress_ : QString{};
    DesktopTaskDialog dialog(observed, task, std::move(key), progress, this);
    if (dialog.exec() != QDialog::Accepted) return;
    if (!SetForegroundWindow(handle_) && GetForegroundWindow() != handle_) {
        notice_->setText(u"无法激活目标窗口。请打开该窗口后重新选择。"_s);
        return;
    }
    const auto& plan = dialog.plan();
    const auto version = id();
    const QJsonObject definition{{u"schemaVersion"_s, 1}, {u"versionId"_s, version},
        {u"window"_s, u"desktop-window"_s}, {u"application"_s, application}, {u"steps"_s, plan.steps}};
    try {
        store_.saveDesktop({version, u"AI 操作计划 %1"_s.arg(version), definition, {}}, false);
    } catch (const std::exception&) {
        notice_->setText(u"无法保存本次操作计划。"_s);
        return;
    }
    taskRun_ = true;
    observeAgain_ = plan.observeAgain;
    taskInstruction_ = task;
    taskWindow_ = observed;
    taskProgress_ = progress;
    taskRound_ = plan.summary;
    runDefinition(definition, plan.parameters);
}

void DesktopWindow::run() {
    if (!prepared_ || !target_ || (inspectedHandle_ && inspectedHandle_ != handle_)) return;
    const auto application = prepared_->definition.value(QStringLiteral("application")).toObject();
    const auto selected = targetApplication();
    if (application.value(QStringLiteral("image")).toString().compare(selected.value(QStringLiteral("image")).toString(), Qt::CaseInsensitive) != 0 ||
        application.value(QStringLiteral("className")) != selected.value(QStringLiteral("className"))) {
        notice_->setText(QStringLiteral("选中的窗口和录制时的应用不匹配。请选择对应窗口后再运行。"));
        return;
    }
    QJsonObject values;
    for (int row = 0; row < parameters_->rowCount(); ++row) {
        const auto value = parameters_->item(row, 1)->text().trimmed();
        if (value.isEmpty() && inspectedHandle_) continue;
        if (value.isEmpty() || value.size() > 1000) {
            notice_->setText(QStringLiteral("请填写「%1」，最多 1000 字符。").arg(parameters_->item(row, 0)->text()));
            return;
        }
        if (parameters_->item(row, 0)->data(Qt::UserRole + 1).toString() == QStringLiteral("integer") &&
            value.contains(QRegularExpression(QStringLiteral("[^0-9]")))) {
            notice_->setText(QStringLiteral("「%1」需要整数，请核对后运行。").arg(parameters_->item(row, 0)->text()));
            return;
        }
        values.insert(parameters_->item(row, 0)->data(Qt::UserRole).toString(), value);
    }
    if (inspectedHandle_ && values.isEmpty()) {
        notice_->setText(QStringLiteral("先让 AI 分析附件，或至少填写一个字段。"));
        return;
    }
    if (!SetForegroundWindow(handle_) && GetForegroundWindow() != handle_) {
        notice_->setText(QStringLiteral("无法激活目标窗口。请打开该窗口后重新选择。"));
        return;
    }
    auto definition = prepared_->definition;
    if (inspectedHandle_) {
        QJsonArray filled;
        QJsonObject labels;
        for (const auto& step : definition.value(QStringLiteral("steps")).toArray()) {
            const auto parameter = step.toObject().value(QStringLiteral("parameter")).toString();
            if (!values.contains(parameter)) continue;
            labels.insert(parameter, prepared_->parameterLabels.value(parameter));
            filled.append(step);
        }
        const auto version = id();
        definition.insert(QStringLiteral("versionId"), version);
        definition.insert(QStringLiteral("steps"), filled);
        try {
            store_.saveDesktop({version, QStringLiteral("当前表单填写 %1").arg(version), definition, labels}, false);
        } catch (const std::exception&) {
            notice_->setText(QStringLiteral("无法保存本次填写计划。"));
            return;
        }
    }
    taskRun_ = false;
    observeAgain_ = false;
    runDefinition(definition, values);
}

void DesktopWindow::runDefinition(const QJsonObject& definition, const QJsonObject& values) {
    taskResults_->clear();
    taskResults_->hide();
    expectedSteps_ = {QStringLiteral("focus-window")};
    for (const auto& step : definition.value(QStringLiteral("steps")).toArray()) {
        expectedSteps_.append(step.toObject().value(QStringLiteral("id")).toString());
    }
    index_ = 0;
    confirmedDispatch_ = false;
    auto message = liveTarget();
    message.insert(QStringLiteral("command"), QStringLiteral("startRun"));
    message.insert(QStringLiteral("workflow"), definition);
    message.insert(QStringLiteral("parameters"), values);
    launch(Job::run, message);
}

void DesktopWindow::launch(Job job, QJsonObject request) {
    buffer_.clear();
    lastCode_.clear();
    session_ = id();
    requestId_ = id();
    if (job == Job::run) {
        try {
            const auto workflow = request.value(QStringLiteral("workflow")).toObject();
            store_.beginRun(session_, {workflow.value(QStringLiteral("versionId")).toString(), {}, {}});
        } catch (const std::exception&) {
            notice_->setText(QStringLiteral("无法写入运行记录。"));
            return;
        }
    }
    job_ = job;
    cancelRequested_ = false;
    request.insert(QStringLiteral("requestId"), requestId_);
    request_ = std::move(request);
    watchdog_.start(12000);
    worker_.start();
    refresh();
}

void DesktopWindow::cancel() {
    if (job_ != Job::capture && job_ != Job::run) return;
    cancelRequested_ = true;
    if (worker_.state() != QProcess::Running || !request_.isEmpty()) {
        finish(QStringLiteral("启动已取消。"), QStringLiteral("cancelled"));
        worker_.kill();
        return;
    }
    send({{QStringLiteral("command"), job_ == Job::capture ? QStringLiteral("stopCapture") : QStringLiteral("cancelRun")}});
}

void DesktopWindow::send(QJsonObject message) {
    if (worker_.state() != QProcess::Running) return;
    if (!message.contains(QStringLiteral("requestId"))) message.insert(QStringLiteral("requestId"), id());
    if (job_ != Job::validate) message.insert(QStringLiteral("sessionId"), session_);
    message.insert(QStringLiteral("schemaVersion"), 1);
    worker_.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
}

void DesktopWindow::readWorker() {
    buffer_ += worker_.readAllStandardOutput();
    qsizetype end{};
    while ((end = buffer_.indexOf('\n')) >= 0) {
        const auto line = buffer_.first(end);
        buffer_.remove(0, end + 1);
        if (line.size() > 65536) {
            finish(QStringLiteral("执行器响应过大。"), QStringLiteral("interrupted"));
            worker_.kill();
            return;
        }
        accept(QJsonDocument::fromJson(line).object());
    }
    if (buffer_.size() > 65536) {
        finish(QStringLiteral("执行器响应过大。"), QStringLiteral("interrupted"));
        worker_.kill();
    }
}

void DesktopWindow::accept(const QJsonObject& event) {
    if (job_ == Job::idle || event.value(QStringLiteral("schemaVersion")).toInt() != 1 ||
        event.value(QStringLiteral("requestId")).toString() != requestId_) return;
    const auto type = event.value(QStringLiteral("event")).toString();
    const auto code = event.value(QStringLiteral("code")).toString();
    if (type == QStringLiteral("rejected")) {
        finish(code == QStringLiteral("unverifiedVisualSequence") ?
            QStringLiteral("前一步的结果画面与下一步的起始画面接不上。请调整顺序或重新录制。") :
            QStringLiteral("工作流请求未通过校验（%1）。").arg(code), QStringLiteral("failed"));
        return;
    }
    if (job_ != Job::validate && event.value(QStringLiteral("sessionId")).toString() != session_) return;
    try {
        if (job_ == Job::capture && type == QStringLiteral("visualCaptureReady")) {
            watchdog_.start(610000);
            notice_->setText(QStringLiteral("正在视觉录制。切到选定窗口，演示鼠标左键点击。每次点击后等页面稳定，再做下一步。"));
        } else if (job_ == Job::capture && type == QStringLiteral("visualCaptured")) {
            const auto recorded = event.value(QStringLiteral("steps")).toArray();
            if (!recorded.isEmpty()) showDraft(recorded);
            if (code == QStringLiteral("ok")) {
                finish(QStringLiteral("已录到 %1 步视觉点击。请保持相同窗口尺寸和起始页面进行试跑。").arg(recorded.size()));
            } else if (code == QStringLiteral("targetNeverActive")) {
                finish(QStringLiteral("视觉录制期间没有切到选定窗口。"));
            } else if (code == QStringLiteral("visualFrameMissing") || code == QStringLiteral("visualCaptureUnavailable") ||
                       code == QStringLiteral("visualCaptureUnsupported")) {
                finish(QStringLiteral("无法获取该窗口的画面。请确认窗口可见，再开始视觉录制。"));
            } else if (code == QStringLiteral("visualBeforeClickFrameMissing")) {
                finish(QStringLiteral("已收到左键按下，但缺少点击前的画面。请重新录制，切到目标窗口后稍等再点击。"));
            } else if (code == QStringLiteral("visualMouseListenerUnavailable")) {
                finish(QStringLiteral("Windows 未能启动鼠标事件监听。请关闭本次录制并重试。"));
            } else if (code == QStringLiteral("visualGestureDiscarded")) {
                finish(recorded.isEmpty() ? QStringLiteral("已收到鼠标按下，但没有在同一处完成单击。请在窗口内容区按下并松开左键。") :
                    QStringLiteral("有一次手势未识别为单击，已保留 %1 个可核对的步骤。").arg(recorded.size()));
            } else if (code == QStringLiteral("visualNoClicks")) {
                finish(QStringLiteral("已读取窗口画面，但没有记录到选定窗口内容区内的一次完整左键单击。"));
            } else if (code == QStringLiteral("visualUnverifiedClick")) {
                finish(recorded.isEmpty() ? QStringLiteral("捕获到了点击，但没有观察到可区分的结果画面。请点击后等待页面变化。") :
                    QStringLiteral("后续点击的结果画面未确认，已保留前 %1 步。").arg(recorded.size()));
            } else if (code == QStringLiteral("unverifiedVisualSequence")) {
                finish(QStringLiteral("界面跳到了与上一结果不一致的页面，已保留前 %1 步。").arg(recorded.size()));
            } else {
                finish(QStringLiteral("视觉录制已停止，保留 %1 步（%2）。").arg(recorded.size()).arg(code));
            }
        } else if (job_ == Job::capture && type == QStringLiteral("desktopCaptureReady")) {
            watchdog_.start(610000);
            notice_->setText(QStringLiteral("正在录制。切到选定窗口演示填写、列表选择、开关切换或按钮点击，完成后返回并点击停止。"));
        } else if (job_ == Job::capture && type == QStringLiteral("desktopCaptured")) {
            const auto recorded = event.value(QStringLiteral("steps")).toArray();
            if (code == QStringLiteral("ok")) {
                showDraft(recorded);
                finish(QStringLiteral("已录到 %1 步。请检查步骤和按钮的成功提示。").arg(recorded.size()));
            } else if (code == QStringLiteral("targetNeverActive")) {
                finish(QStringLiteral("录制期间没有切到选定窗口。重新开始录制，等到提示「正在录制」，再切过去演示。"));
            } else if (code == QStringLiteral("noSupportedChanges")) {
                finish(QStringLiteral("已进入选定窗口，但没有捕获到可录制的控件变化。请试着实际更改一个字段、列表选项或开关，"
                    "或用鼠标点一个按钮。如果目标是游戏或自绘界面，可改用「视觉录制」。"));
            } else if (code == QStringLiteral("windowNotReady") || code == QStringLiteral("targetWindowChanged") ||
                       code == QStringLiteral("targetExited")) {
                if (!recorded.isEmpty() && recorded.size() <= 60) showDraft(recorded);
                finish(recorded.isEmpty() ? QStringLiteral("目标窗口已关闭、最小化或弹出了对话框。请重新选定可操作的主窗口。") :
                    QStringLiteral("目标窗口中途不可用，已保留前 %1 步。请核对录制结果。").arg(recorded.size()));
            } else {
                finish(QStringLiteral("录制提前结束（%1）。").arg(code));
            }
        } else if (job_ == Job::inspect && type == QStringLiteral("desktopInspected")) {
            if (code == QStringLiteral("ok")) prepareDetectedForm(event.value(QStringLiteral("fields")).toArray());
            finish(prepared_ ? QStringLiteral("识别到 %1 个字段。可用 AI 理解附件，核对后填写。").arg(parameters_->rowCount()) :
                QStringLiteral("当前窗口没有可辨认并定位的字段（%1）。").arg(code));
        } else if (job_ == Job::validate && type == QStringLiteral("workflowValidated") && saving_) {
            store_.saveDesktop(*saving_);
            reload();
            finish(QStringLiteral("流程已保存在本机。"));
        } else if (job_ == Job::run && type == QStringLiteral("runFinished")) {
            const auto status = event.value(QStringLiteral("status")).toString();
            const bool success = status == QStringLiteral("succeeded") && index_ == expectedSteps_.size();
            const auto completed = taskRun_ ?
                (observeAgain_ ? QStringLiteral("本轮操作已确认。点击「AI 规划操作」观察更新后的页面并继续。") :
                    QStringLiteral("本次计划的操作和验证已完成。")) :
                (inspectedHandle_ ? QStringLiteral("已填写，并核对了目标字段中的值。") :
                    QStringLiteral("所有步骤和成功条件均已确认。"));
            auto paused = QStringLiteral("流程停止（%1）。如果动作可能已发出，请先核对目标窗口。")
                .arg(lastCode_.isEmpty() ? status : lastCode_);
            if (lastCode_ == QStringLiteral("visualStartingPageMismatch")) {
                paused = QStringLiteral("画面和演示时的起始页面不一致，本步没有点击。请回到录制时的页面。");
            } else if (lastCode_ == QStringLiteral("visualWindowResized")) {
                paused = QStringLiteral("窗口尺寸和演示时不同，流程已暂停。请核对当前画面，再恢复录制时的窗口尺寸。");
            }
            finish(success ? completed : paused,
                success ? status : status == QStringLiteral("succeeded") ? QStringLiteral("interrupted") : status);
        } else if (job_ == Job::run) {
            const auto step = event.value(QStringLiteral("stepId")).toString();
            if (step.isEmpty() || step != expectedSteps_.value(index_)) return;
            if (type == QStringLiteral("stepReady") && !cancelRequested_ && store_.beforeDispatch(session_, step)) {
                confirmedDispatch_ = true;
                watchdog_.start(12000);
                notice_->setText(QStringLiteral("正在验证并运行第 %1 步。").arg(index_));
                send({{QStringLiteral("command"), QStringLiteral("continueStep")}, {QStringLiteral("stepId"), step},
                    {QStringLiteral("token"), event.value(QStringLiteral("token"))}});
            } else if (type == QStringLiteral("stepResult")) {
                const auto state = event.value(QStringLiteral("dispatchState")).toString();
                if (state == QStringLiteral("notSent") || confirmedDispatch_) {
                    store_.stepResult(session_, step, state);
                    confirmedDispatch_ = false;
                    lastCode_ = code;
                    if (state == QStringLiteral("confirmed")) {
                        const auto observed = event.value(QStringLiteral("observedText")).toString();
                        if (taskRun_ && !observed.isEmpty()) {
                            taskResults_->appendPlainText(observed);
                            taskResults_->show();
                        }
                        ++index_;
                    }
                }
            }
        }
    } catch (const std::exception&) {
        finish(QStringLiteral("无法写入本地状态，执行已停止。"), QStringLiteral("interrupted"));
        worker_.kill();
    }
}

void DesktopWindow::finish(const QString& message, const QString& status) {
    auto summary = message;
    const auto previous = job_;
    job_ = Job::idle;
    watchdog_.stop();
    worker_.closeWriteChannel();
    request_ = {};
    saving_.reset();
    if (previous == Job::run) {
        if (taskRun_ && status == QStringLiteral("succeeded") && observeAgain_) {
            const auto batch = taskRound_.left(1000);
            taskProgress_ = taskProgress_.isEmpty() ? batch : (taskProgress_ + QLatin1Char('\n') + batch).right(2000);
        } else {
            taskProgress_.clear();
        }
        taskRound_.clear();
        try {
            store_.finishRun(session_, status.isEmpty() ? QStringLiteral("interrupted") : status);
            QString description;
            pendingReview_ = store_.pendingDesktopAction(&description);
            if (!pendingReview_.isEmpty()) {
                summary += QStringLiteral(" 请核对%1，再点击「已核对上次动作」。").arg(description);
            }
        } catch (const std::exception&) {
            pendingReview_ = session_;
            summary = QStringLiteral("无法写入运行终态。请检查目标窗口。");
        }
    }
    notice_->setText(summary);
    refresh();
}

} // namespace lingxi
