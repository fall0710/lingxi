#include "app/skill_window.hpp"
#include "app/skill_editor.hpp"

#include "automation/windows/window_identity.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace lingxi {
namespace {
using namespace Qt::StringLiterals;

const auto dataRole = Qt::UserRole;
constexpr qsizetype maxBridgeBuffer = 4 * 1024 * 1024;

template<class Widget>
Widget* named(Widget* widget, const QString& name) {
    widget->setObjectName(name);
    return widget;
}

QLabel* label(const QString& text = {}) {
    auto* widget = new QLabel(text);
    widget->setTextFormat(Qt::PlainText);
    widget->setWordWrap(true);
    widget->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return widget;
}

QString jsonText(const QJsonValue& value) {
    if (value.isString()) return value.toString();
    if (value.isBool()) return value.toBool() ? u"true"_s : u"false"_s;
    if (value.isDouble()) return QString::number(value.toDouble(), 'g', 16);
    if (value.isObject()) return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    if (value.isArray()) return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    return {};
}

QString displayStatus(const QString& status) {
    if (status == u"review") return u"待补充或核对"_s;
    if (status == u"approval") return u"待确认提交"_s;
    if (status == u"blocked") return u"等待处理"_s;
    if (status == u"succeeded") return u"已完成"_s;
    if (status == u"cancelled") return u"已取消"_s;
    if (status == u"running") return u"运行中"_s;
    if (status == u"failed") return u"运行失败"_s;
    return status;
}

QJsonObject defaultsIn(const QJsonObject& document) {
    QJsonObject result;
    for (const auto& entry : document.value(u"fields"_s).toArray()) {
        const auto field = entry.toObject();
        if (field.contains(u"default"_s)) result.insert(field.value(u"id"_s).toString(), field.value(u"default"_s));
    }
    return result;
}

bool needsDefaultConfirmation(const QJsonObject& previous, const QJsonObject& current) {
    for (auto it = current.constBegin(); it != current.constEnd(); ++it) {
        if (previous.value(it.key()) != it.value()) return true;
    }
    return false;
}

BOOL CALLBACK addDesktopWindow(HWND hwnd, LPARAM argument) {
    auto* result = reinterpret_cast<QList<QJsonObject>*>(argument);
    const auto identity = identifyWindow(hwnd);
    if (!identity || identity->title.empty() || identity->processId == GetCurrentProcessId()) return TRUE;
    result->append(QJsonObject{
        {u"hwnd"_s, QString::number(static_cast<qulonglong>(reinterpret_cast<quintptr>(hwnd)))},
        {u"pid"_s, static_cast<qint64>(identity->processId)},
        {u"image"_s, QString::fromStdWString(identity->image)},
        {u"className"_s, QString::fromStdWString(identity->className)},
        {u"title"_s, QString::fromStdWString(identity->title)},
    });
    return TRUE;
}

QJsonObject rowDocument(const QJsonObject& row) {
    const auto value = row.value(u"document"_s);
    if (value.isObject()) return value.toObject();
    return QJsonDocument::fromJson(value.toString().toUtf8()).object();
}

} // namespace

SkillWindow::SkillWindow(QString databasePath, QWidget* parent)
    : QWidget(parent), databasePath_(std::move(databasePath)) {
    auto* layout = new QVBoxLayout(this);
    tabs_ = named(new QTabWidget, u"skillWorkspace"_s);
    tabs_->addTab(buildRecorder(), u"录制"_s);
    editorTab_ = buildEditor();
    tabs_->addTab(editorTab_, u"Skill 库"_s);
    runnerTab_ = buildRunner();
    tabs_->addTab(runnerTab_, u"运行与核对"_s);
    layout->addWidget(tabs_, 1);

    auto* status = new QHBoxLayout;
    notice_ = named(label(u"正在启动本地 Skill 服务…"_s), u"skillNotice"_s);
    status->addWidget(notice_, 1);
    reconnect_ = new QPushButton(u"重新连接服务"_s);
    status->addWidget(reconnect_);
    layout->addLayout(status);

    connect(reconnect_, &QPushButton::clicked, this, &SkillWindow::startBridge);
    connect(&bridge_, &QProcess::readyReadStandardOutput, this, &SkillWindow::readBridge);
    connect(&bridge_, &QProcess::readyReadStandardError, this, [this] { bridge_.readAllStandardError(); });
    connect(&bridge_, &QProcess::started, this, [this] {
        serviceReady_ = true;
        notice_->setText(u"正在读取本地 Skill 库…"_s);
        reloadSkills();
        reloadRuns();
        updateActions();
        poll_.start();
    });
    connect(&bridge_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) disconnectBridge(u"无法启动本地 Skill 服务。请检查 Python 3.12 与项目依赖。"_s);
    });
    connect(&bridge_, &QProcess::finished, this, [this] {
        if (!stopping_) disconnectBridge(u"本地 Skill 服务已退出。重新连接后，可从运行历史检查上次进度。"_s);
    });
    poll_.setInterval(1100);
    connect(&poll_, &QTimer::timeout, this, [this] {
        if (runRequest_ || pollingRun_) return;
        auto runId = busyRunId_;
        if (runId.isEmpty() && run_.value(u"status"_s).toString() == u"running") runId = run_.value(u"id"_s).toString();
        if (runId.isEmpty()) return;
        pollingRun_ = true;
        request(u"getRun"_s, {{u"runId"_s, runId}}, [this, runId](bool ok, const QJsonObject& result) {
            pollingRun_ = false;
            if (ok) {
                if (result.value(u"busy"_s).toBool()) busyRunId_ = runId;
                else if (busyRunId_ == runId) busyRunId_.clear();
                acceptRun(result.value(u"run"_s).toObject(), false);
            }
            updateActions();
        });
    });
    updateActions();
    QTimer::singleShot(0, this, &SkillWindow::startBridge);
}

SkillWindow::~SkillWindow() {
    stopping_ = true;
    if (bridge_.state() != QProcess::NotRunning) {
        bridge_.closeWriteChannel();
        if (!bridge_.waitForFinished(350)) {
            bridge_.kill();
            bridge_.waitForFinished(1000);
        }
    }
}

QWidget* SkillWindow::buildRecorder() {
    auto* page = new QWidget;
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(label(u"选择本次演示涉及的窗口。录制过程中可以在这些窗口之间切换。"_s));
    auto* browser = new QGroupBox(u"网页"_s);
    auto* browserLayout = new QFormLayout(browser);
    auto* open = new QHBoxLayout;
    browserUrl_ = named(new QLineEdit, u"skillBrowserUrl"_s);
    browserUrl_->setPlaceholderText(u"https://…"_s);
    openBrowser_ = named(new QPushButton(u"打开录制浏览器"_s), u"skillOpenBrowser"_s);
    open->addWidget(browserUrl_, 1);
    open->addWidget(openBrowser_);
    browserLayout->addRow(u"网页地址"_s, open);
    useBrowser_ = new QCheckBox(u"录制此浏览器"_s);
    browserLayout->addRow(useBrowser_);
    layout->addWidget(browser);

    auto* desktop = new QGroupBox(u"Windows 窗口"_s);
    auto* desktopLayout = new QVBoxLayout(desktop);
    auto* refresh = new QPushButton(u"刷新可选窗口"_s);
    desktopLayout->addWidget(refresh, 0, Qt::AlignLeft);
    windows_ = named(new QListWidget, u"skillRecordingWindows"_s);
    windows_->setAccessibleName(u"可选录制窗口"_s);
    desktopLayout->addWidget(windows_);
    layout->addWidget(desktop, 1);

    auto* name = new QFormLayout;
    recordingName_ = named(new QLineEdit, u"skillRecordingName"_s);
    recordingName_->setPlaceholderText(u"例如：整理采购记录"_s);
    name->addRow(u"Skill 名称（可在录制后修改）"_s, recordingName_);
    layout->addLayout(name);
    auto* actions = new QHBoxLayout;
    record_ = named(new QPushButton(u"开始录制"_s), u"skillRecord"_s);
    stop_ = named(new QPushButton(u"停止录制并检查"_s), u"skillStopRecording"_s);
    actions->addWidget(record_);
    actions->addWidget(stop_);
    actions->addStretch();
    layout->addLayout(actions);

    connect(refresh, &QPushButton::clicked, this, &SkillWindow::refreshWindows);
    connect(windows_, &QListWidget::itemChanged, this, [this] { updateActions(); });
    connect(browserUrl_, &QLineEdit::textChanged, this, [this] { updateActions(); });
    connect(openBrowser_, &QPushButton::clicked, this, &SkillWindow::openBrowser);
    connect(useBrowser_, &QCheckBox::toggled, this, [this] { updateActions(); });
    connect(record_, &QPushButton::clicked, this, &SkillWindow::startRecording);
    connect(stop_, &QPushButton::clicked, this, &SkillWindow::stopRecording);
    return page;
}

QWidget* SkillWindow::buildEditor() {
    auto* splitter = named(new QSplitter(Qt::Horizontal), u"skillLibraryPage"_s);
    splitter->setChildrenCollapsible(false);
    splitter->setStyleSheet(QStringLiteral(R"(
QWidget#skillShelf { background: #f1f5f1; border: 1px solid #d9e3dc; border-radius: 8px; }
QLabel#skillShelfTitle { color: #163e35; font-size: 16px; font-weight: 600; }
QListWidget#skillLibrary { background: #fbfcfb; border: 1px solid #d8e2db; border-radius: 6px; padding: 3px; }
QListWidget#skillLibrary::item { min-height: 34px; padding: 4px 7px; color: #213d36; }
QListWidget#skillLibrary::item:selected { background: #cce6d9; color: #153d31; border-radius: 5px; }
QPushButton#skillSave:enabled { background: #176759; color: #fff; border: 1px solid #176759; border-radius: 5px; padding: 6px 13px; font-weight: 600; }
QPushButton#skillSave:hover:enabled { background: #105447; }
QPushButton#skillSave:focus { border: 2px solid #102f43; }
QLabel#skillSaveHint { color: #4a645a; }
)"));
    auto* index = named(new QWidget, u"skillShelf"_s);
    auto* indexLayout = new QVBoxLayout(index);
    indexLayout->setContentsMargins(12, 12, 12, 12);
    indexLayout->addWidget(named(label(u"已保存的流程"_s), u"skillShelfTitle"_s));
    librarySearch_ = named(new QLineEdit, u"skillSearch"_s);
    librarySearch_->setPlaceholderText(u"搜索流程"_s);
    librarySearch_->setAccessibleName(u"搜索流程"_s);
    librarySearch_->setClearButtonEnabled(true);
    indexLayout->addWidget(librarySearch_);
    library_ = named(new QListWidget, u"skillLibrary"_s);
    library_->setAccessibleName(u"已保存的流程"_s);
    library_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    indexLayout->addWidget(library_, 1);
    libraryEmpty_ = label(u"保存流程后，它会出现在这里。"_s);
    indexLayout->addWidget(libraryEmpty_);
    auto* newRecording = new QPushButton(u"录制新流程"_s);
    indexLayout->addWidget(newRecording);
    splitter->addWidget(index);

    auto* edit = new QWidget;
    auto* layout = new QVBoxLayout(edit);
    layout->setContentsMargins(0, 0, 8, 4);
    const auto showRecorder = [this] { tabs_->setCurrentIndex(0); };
    editor_ = new SkillEditor([this] { documentChanged(); }, showRecorder);
    layout->addWidget(editor_, 1);
    saveHint_ = named(label(), u"skillSaveHint"_s);
    layout->addWidget(saveHint_);
    auto* actions = new QHBoxLayout;
    confirmDefaults_ = named(new QCheckBox(u"确认保存新增或修改的默认值"_s), u"skillConfirmDefaults"_s);
    runSaved_ = named(new QPushButton(u"去运行"_s), u"skillOpenRun"_s);
    save_ = named(new QPushButton(u"保存流程"_s), u"skillSave"_s);
    actions->addWidget(confirmDefaults_);
    actions->addStretch();
    actions->addWidget(runSaved_);
    actions->addWidget(save_);
    layout->addLayout(actions);
    splitter->addWidget(edit);
    splitter->setSizes({224, 826});
    splitter->setStretchFactor(0, 0);
    splitter->setStretchFactor(1, 1);

    connect(newRecording, &QPushButton::clicked, this, showRecorder);
    connect(librarySearch_, &QLineEdit::textChanged, this, &SkillWindow::filterLibrary);
    connect(library_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (!item) return;
        if (editingRequest_) return;
        const auto id = item->data(dataRole).toString();
        if (id == skillId_) return;
        if (editor_->document() != loadedDocument_ &&
            QInputDialog::getItem(this, u"切换流程"_s, u"当前流程有未保存的更改。"_s,
                {u"留在当前流程"_s, u"打开所选流程"_s}, 0, false) != u"打开所选流程") {
            filterLibrary();
            return;
        }
        for (const auto& entry : skills_) {
            const auto row = entry.toObject();
            if (row.value(u"id"_s).toString() == id) {
                loadDocument(row);
                return;
            }
        }
    });
    connect(confirmDefaults_, &QCheckBox::toggled, this, [this] { updateActions(); });
    connect(save_, &QPushButton::clicked, this, &SkillWindow::saveDocument);
    connect(runSaved_, &QPushButton::clicked, this, [this] {
        const auto choice = skillChoice_->findData(skillId_);
        if (choice > 0) {
            skillChoice_->setCurrentIndex(choice);
            tabs_->setCurrentWidget(runnerTab_);
            instruction_->setFocus();
        }
    });
    return splitter;
}

QWidget* SkillWindow::buildRunner() {
    auto* splitter = new QSplitter(Qt::Horizontal);
    auto* runs = new QWidget;
    auto* runListLayout = new QVBoxLayout(runs);
    runListLayout->addWidget(label(u"运行历史"_s));
    history_ = named(new QListWidget, u"skillRunHistory"_s);
    runListLayout->addWidget(history_, 1);
    auto* refresh = new QPushButton(u"刷新历史"_s);
    runListLayout->addWidget(refresh);
    splitter->addWidget(runs);

    auto* compose = new QWidget;
    auto* layout = new QVBoxLayout(compose);
    auto* input = new QFormLayout;
    skillChoice_ = new QComboBox;
    input->addRow(u"选择 Skill"_s, skillChoice_);
    instruction_ = named(new QPlainTextEdit, u"skillInstruction"_s);
    instruction_->setPlaceholderText(u"使用「整理采购记录」Skill，处理随附的数据。"_s);
    instruction_->setMaximumHeight(100);
    input->addRow(u"指令"_s, instruction_);
    auto* files = new QHBoxLayout;
    attachmentList_ = label(u"未选附件"_s);
    auto* attach = new QPushButton(u"添加 Excel 或 PDF…"_s);
    auto* clear = new QPushButton(u"清空附件"_s);
    files->addWidget(attachmentList_, 1);
    files->addWidget(attach);
    files->addWidget(clear);
    input->addRow(u"附件"_s, files);
    layout->addLayout(input);
    start_ = named(new QPushButton(u"运行 Skill"_s), u"skillStartRun"_s);
    layout->addWidget(start_, 0, Qt::AlignLeft);

    auto* reviewGroup = new QGroupBox(u"进度和核对"_s);
    auto* details = new QVBoxLayout(reviewGroup);
    runStatus_ = named(label(u"尚未选择运行记录。"_s), u"skillRunStatus"_s);
    details->addWidget(runStatus_);
    approvalTarget_ = named(label(), u"skillApprovalTarget"_s);
    details->addWidget(approvalTarget_);
    auto* scroll = new QScrollArea;
    auto* sheet = new QWidget;
    reviewFields_ = new QFormLayout(sheet);
    reviewFields_->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    scroll->setWidget(sheet);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    details->addWidget(scroll, 1);
    auto* actions = new QHBoxLayout;
    review_ = named(new QPushButton(u"确认字段并继续"_s), u"skillContinueReview"_s);
    approve_ = named(new QPushButton(u"确认并提交"_s), u"skillApproveSubmit"_s);
    retry_ = new QPushButton(u"检查后继续"_s);
    foreground_ = new QPushButton(u"允许前台执行"_s);
    cancel_ = new QPushButton(u"停止任务"_s);
    for (auto* button : {review_, approve_, retry_, foreground_, cancel_}) actions->addWidget(button);
    actions->addStretch();
    details->addLayout(actions);
    layout->addWidget(reviewGroup, 1);
    splitter->addWidget(compose);
    splitter->setStretchFactor(1, 1);

    connect(refresh, &QPushButton::clicked, this, &SkillWindow::reloadRuns);
    connect(history_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item) {
        const auto id = item->data(dataRole).toString();
        for (const auto& entry : runs_) {
            const auto row = entry.toObject();
            if (row.value(u"id"_s).toString() == id) acceptRun(row, true);
        }
    });
    connect(attach, &QPushButton::clicked, this, &SkillWindow::attachDocuments);
    connect(clear, &QPushButton::clicked, this, [this] {
        attachments_.clear();
        attachmentList_->setText(u"未选附件"_s);
    });
    connect(instruction_, &QPlainTextEdit::textChanged, this, [this] { updateActions(); });
    connect(skillChoice_, &QComboBox::currentIndexChanged, this, [this] { updateActions(); });
    connect(start_, &QPushButton::clicked, this, &SkillWindow::startRun);
    connect(review_, &QPushButton::clicked, this, [this] { continueRun(u"fill"_s); });
    connect(approve_, &QPushButton::clicked, this, [this] { continueRun(u"submit"_s); });
    connect(retry_, &QPushButton::clicked, this, [this] { continueRun(u"retry"_s); });
    connect(foreground_, &QPushButton::clicked, this, [this] { continueRun(u"foreground"_s); });
    connect(cancel_, &QPushButton::clicked, this, [this] { continueRun(u"cancel"_s); });
    return splitter;
}

void SkillWindow::startBridge() {
    if (bridge_.state() != QProcess::NotRunning) return;
    const QDir application(QCoreApplication::applicationDirPath());
    auto script = qEnvironmentVariable("LINGXI_SKILL_BRIDGE", application.filePath(u"lingxi_skill_bridge.py"_s));
    if (!QFileInfo::exists(script)) script = application.filePath(u"tools/lingxi_skill_bridge.py"_s);
    if (!QFileInfo::exists(script)) {
        disconnectBridge(u"找不到本地 Skill 服务。请重新构建或部署灵犀。"_s);
        return;
    }
    notice_->setText(u"正在启动本地 Skill 服务…"_s);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(u"PYTHONUTF8"_s, u"1"_s);
    bridge_.setProcessEnvironment(environment);
    bridge_.setWorkingDirectory(QFileInfo(script).absolutePath());
    bridge_.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* arguments) {
        arguments->flags |= CREATE_NO_WINDOW;
    });
    const auto packagedPython = application.filePath(u".venv/Scripts/python.exe"_s);
    const auto python = QFileInfo::exists(packagedPython) ? packagedPython : QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE);
    bridge_.start(qEnvironmentVariable("LINGXI_SKILL_PYTHON", python), {
        u"-u"_s, script, u"--db"_s, databasePath_, u"--worker"_s, application.filePath(u"lingxi-worker.exe"_s),
    });
    updateActions();
}

void SkillWindow::disconnectBridge(const QString& message) {
    serviceReady_ = false;
    recording_ = false;
    browserOpened_ = false;
    editingRequest_ = false;
    runRequest_ = false;
    pollingRun_ = false;
    busyRunId_.clear();
    responseBuffer_.clear();
    pending_.clear();
    poll_.stop();
    notice_->setText(message);
    updateActions();
}

void SkillWindow::request(const QString& method, QJsonObject args, Reply done) {
    if (!serviceReady_) {
        done(false, {});
        return;
    }
    const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    args.insert(u"id"_s, id);
    args.insert(u"method"_s, method);
    pending_.insert(id, std::move(done));
    if (bridge_.write(QJsonDocument(args).toJson(QJsonDocument::Compact) + '\n') < 0) {
        disconnectBridge(u"无法向本地 Skill 服务发送请求。请重新连接。"_s);
        bridge_.kill();
    }
}

void SkillWindow::readBridge() {
    responseBuffer_.append(bridge_.readAllStandardOutput());
    while (true) {
        const auto end = responseBuffer_.indexOf('\n');
        if (end < 0) break;
        const auto line = responseBuffer_.left(end);
        responseBuffer_.remove(0, end + 1);
        if (line.size() > maxBridgeBuffer) {
            disconnectBridge(u"本地 Skill 服务返回了过大的消息。请重新连接。"_s);
            bridge_.kill();
            return;
        }
        const auto envelope = QJsonDocument::fromJson(line).object();
        if (envelope.isEmpty()) continue;
        if (envelope.value(u"event"_s).toString() == u"run") {
            acceptRun(envelope.value(u"run"_s).toObject(), false);
            continue;
        }
        const auto id = envelope.value(u"id"_s).toString();
        auto callback = pending_.take(id);
        if (!callback) continue;
        const bool success = envelope.value(u"ok"_s).toBool();
        if (!success) notice_->setText(envelope.value(u"error"_s).toString(u"本地 Skill 服务拒绝了请求。"_s));
        callback(success, envelope.value(u"result"_s).toObject());
    }
    if (responseBuffer_.size() > maxBridgeBuffer) {
        disconnectBridge(u"本地 Skill 服务返回了过大的消息。请重新连接。"_s);
        bridge_.kill();
    }
}

void SkillWindow::refreshWindows() {
    if (recording_ || editingRequest_) return;
    QList<QJsonObject> checked;
    for (int i = 0; i < windows_->count(); ++i) {
        const auto* item = windows_->item(i);
        if (item->checkState() == Qt::Checked) checked.append(item->data(dataRole).toJsonObject());
    }
    QList<QJsonObject> available;
    EnumWindows(addDesktopWindow, reinterpret_cast<LPARAM>(&available));
    const QSignalBlocker windowBlocker(windows_);
    windows_->clear();
    for (const auto& target : available) {
        const auto name = target.value(u"title"_s).toString();
        const QFileInfo image(target.value(u"image"_s).toString());
        auto* item = new QListWidgetItem(u"%1  ·  %2"_s.arg(name, image.fileName()), windows_);
        item->setData(dataRole, target);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        const bool selected = std::ranges::any_of(checked, [&](const QJsonObject& prior) {
            return prior.value(u"hwnd"_s) == target.value(u"hwnd"_s) && prior.value(u"pid"_s) == target.value(u"pid"_s) &&
                prior.value(u"image"_s) == target.value(u"image"_s) && prior.value(u"className"_s) == target.value(u"className"_s);
        });
        item->setCheckState(selected ? Qt::Checked : Qt::Unchecked);
    }
    updateActions();
}

void SkillWindow::openBrowser() {
    const auto url = QUrl(browserUrl_->text().trimmed());
    if (!url.isValid() || url.host().isEmpty() || (url.scheme() != u"https" && url.scheme() != u"http") ||
        !url.userInfo().isEmpty()) {
        notice_->setText(u"请输入有效的 HTTP 或 HTTPS 网页地址。请在录制浏览器内登录。"_s);
        return;
    }
    editingRequest_ = true;
    updateActions();
    notice_->setText(u"正在打开录制浏览器…"_s);
    request(u"openBrowser"_s, {{u"url"_s, url.toString(QUrl::FullyEncoded)}}, [this](bool ok, const QJsonObject&) {
        editingRequest_ = false;
        if (ok) {
            browserOpened_ = true;
            useBrowser_->setChecked(true);
            notice_->setText(u"录制浏览器已打开。完成准备后可以开始录制。"_s);
        }
        updateActions();
    });
}

void SkillWindow::startRecording() {
    if (editor_->document() != loadedDocument_ &&
        QInputDialog::getItem(this, u"开始新录制"_s, u"当前流程有未保存的更改。"_s,
            {u"保留当前流程"_s, u"开始新录制"_s}, 0, false) != u"开始新录制") return;
    QJsonArray targets;
    for (int index = 0; index < windows_->count(); ++index) {
        const auto* item = windows_->item(index);
        if (item->checkState() == Qt::Checked) targets.append(item->data(dataRole).toJsonObject());
    }
    editingRequest_ = true;
    updateActions();
    notice_->setText(u"正在连接已选择的录制目标…"_s);
    request(u"recordStart"_s, {{u"windows"_s, targets}, {u"browser"_s, useBrowser_->isChecked()}},
        [this](bool ok, const QJsonObject& result) {
            recording_ = ok;
            editingRequest_ = false;
            if (ok) {
                QStringList messages;
                for (const auto& warning : result.value(u"warnings"_s).toArray()) messages.append(jsonText(warning));
                messages.append(u"正在录制。演示完成后回到灵犀停止录制。"_s);
                notice_->setText(messages.join(u'\n'));
            }
            updateActions();
        });
}

void SkillWindow::stopRecording() {
    editingRequest_ = true;
    updateActions();
    request(u"recordStop"_s, {{u"name"_s, recordingName_->text().trimmed()}}, [this](bool ok, const QJsonObject& result) {
        editingRequest_ = false;
        recording_ = false;
        if (ok) {
            const auto draft = rowDocument(result);
            const bool hasSteps = !draft.value(u"steps"_s).toArray().isEmpty();
            if (hasSteps) {
                loadDocument({});
                editor_->setDocument(draft);
                editor_->setSuggestions(result.value(u"suggestions"_s).toArray());
                documentChanged();
                filterLibrary();
                tabs_->setCurrentWidget(editorTab_);
            }
            QStringList notes;
            for (const auto& warning : result.value(u"warnings"_s).toArray()) notes.append(jsonText(warning));
            if (notes.isEmpty()) notes.append(!hasSteps ? u"录制结束。没有可编辑的步骤。"_s :
                u"录制已结束。检查步骤、参数和提交规则，然后保存 Skill。"_s);
            notice_->setText(notes.join(u'\n'));
        }
        updateActions();
    });
}

void SkillWindow::reloadSkills() {
    request(u"listSkills"_s, {}, [this](bool ok, const QJsonObject& result) {
        if (!ok) return;
        skills_ = result.value(u"skills"_s).toArray();
        const auto selected = skillChoice_->currentData().toString();
        const QSignalBlocker choiceBlocker(skillChoice_);
        skillChoice_->clear();
        skillChoice_->addItem(u"从指令识别 Skill"_s);
        for (const auto& entry : skills_) {
            const auto skill = entry.toObject();
            skillChoice_->addItem(skill.value(u"name"_s).toString(), skill.value(u"id"_s).toString());
        }
        skillChoice_->setCurrentIndex(qMax(0, skillChoice_->findData(selected)));
        filterLibrary();
        if (notice_->text() == u"正在读取本地 Skill 库…") notice_->setText(u"本地 Skill 服务已连接。"_s);
        updateActions();
    });
}

void SkillWindow::filterLibrary() {
    const QSignalBlocker blocked(library_);
    library_->clear();
    const auto query = librarySearch_->text().trimmed();
    for (const auto& entry : skills_) {
        const auto skill = entry.toObject();
        const auto name = skill.value(u"name"_s).toString();
        if (!name.contains(query, Qt::CaseInsensitive)) continue;
        const auto id = skill.value(u"id"_s).toString();
        auto* item = new QListWidgetItem(name, library_);
        item->setData(dataRole, id);
        item->setToolTip(u"%1 · 第 %2 版"_s.arg(name).arg(skill.value(u"version"_s).toInt()));
        if (id == skillId_) library_->setCurrentItem(item);
    }
    libraryEmpty_->setText(query.isEmpty() ? u"保存流程后，它会出现在这里。"_s : u"没有找到匹配的流程。"_s);
    libraryEmpty_->setVisible(library_->count() == 0);
}

void SkillWindow::loadDocument(const QJsonObject& row) {
    skillId_ = row.value(u"id"_s).toString();
    loadedDocument_ = rowDocument(row);
    selectionDefaults_ = defaultsIn(loadedDocument_);
    documentDefaults_ = selectionDefaults_;
    confirmDefaults_->setChecked(false);
    editor_->setDocument(loadedDocument_, row.value(u"version"_s).toInt());
    updateActions();
}

void SkillWindow::documentChanged() {
    const auto defaults = defaultsIn(editor_->document());
    if (documentDefaults_ != defaults) confirmDefaults_->setChecked(false);
    documentDefaults_ = defaults;
    updateActions();
}

void SkillWindow::saveDocument() {
    editingRequest_ = true;
    updateActions();
    const auto content = QString::fromUtf8(QJsonDocument(editor_->document()).toJson(QJsonDocument::Compact));
    QJsonObject args{{u"document"_s, content}, {u"confirmDefaults"_s, confirmDefaults_->isChecked()}};
    if (!skillId_.isEmpty()) args.insert(u"skillId"_s, skillId_);
    request(u"saveSkill"_s, args, [this](bool ok, const QJsonObject& result) {
        editingRequest_ = false;
        if (ok) {
            const auto row = result.contains(u"skill"_s) ? result.value(u"skill"_s).toObject() : result;
            loadDocument(row);
            reloadSkills();
            notice_->setText(u"已保存 %1 · v%2。"_s.arg(row.value(u"name"_s).toString()).arg(row.value(u"version"_s).toInt()));
        }
        updateActions();
    });
}

void SkillWindow::attachDocuments() {
    const auto files = QFileDialog::getOpenFileNames(this, u"选择本次任务的附件"_s, {},
        u"Excel 或 PDF (*.xlsx *.pdf)"_s);
    QStringList names;
    for (const auto& file : files) if (!attachments_.contains(file)) attachments_.append(file);
    for (const auto& file : attachments_) names.append(QFileInfo(file).fileName());
    attachmentList_->setText(names.isEmpty() ? u"未选附件"_s : names.join(u"、"_s));
}

void SkillWindow::reloadRuns() {
    request(u"listRuns"_s, {}, [this](bool ok, const QJsonObject& result) {
        if (!ok) return;
        runs_ = result.value(u"runs"_s).toArray();
        const auto selectedId = run_.value(u"id"_s).toString();
        const QSignalBlocker blocked(history_);
        history_->clear();
        QJsonObject selected;
        for (const auto& entry : runs_) {
            const auto row = entry.toObject();
            const auto id = row.value(u"id"_s).toString();
            const auto status = displayStatus(row.value(u"status"_s).toString());
            const auto name = row.value(u"skillName"_s).toString();
            auto* item = new QListWidgetItem(u"%1 · %2"_s.arg(name, status), history_);
            item->setData(dataRole, id);
            if (id == selectedId || (selectedId.isEmpty() && selected.isEmpty())) {
                selected = row;
                history_->setCurrentItem(item);
            }
        }
        if (!selected.isEmpty()) acceptRun(selected, false);
    });
}

void SkillWindow::startRun() {
    runRequest_ = true;
    updateActions();
    QJsonObject args{{u"instruction"_s, instruction_->toPlainText()}, {u"attachments"_s, QJsonArray::fromStringList(attachments_)}};
    const auto skill = skillChoice_->currentData().toString();
    if (!skill.isEmpty()) args.insert(u"skillId"_s, skill);
    request(u"startRun"_s, args, [this](bool ok, const QJsonObject& result) {
        runRequest_ = false;
        if (ok) {
            const auto snapshot = result.value(u"run"_s).toObject();
            if (result.value(u"busy"_s).toBool()) busyRunId_ = snapshot.value(u"id"_s).toString();
            acceptRun(snapshot, true);
            reloadRuns();
        }
        updateActions();
    });
}

void SkillWindow::continueRun(const QString& decision) {
    const auto runId = run_.value(u"id"_s).toString();
    if (runId.isEmpty() || runRequest_) return;
    const auto details = run_.value(u"review"_s).toObject();
    QJsonObject values;
    if (decision == u"fill") {
        for (const auto& entry : details.value(u"fields"_s).toArray()) {
            const auto field = entry.toObject();
            const auto id = field.value(u"id"_s).toString();
            const auto* input = reviewInputs_.value(id);
            if (!input) continue;
            const auto text = input->text();
            if (text.trimmed().isEmpty()) {
                notice_->setText(u"请补充「%1」再继续。"_s.arg(field.value(u"label"_s).toString(id)));
                return;
            }
            values.insert(id, text);
        }
    }
    runRequest_ = true;
    updateActions();
    QJsonObject args{{u"runId"_s, runId}, {u"decision"_s, decision}, {u"values"_s, values}};
    if (decision == u"submit") args.insert(u"token"_s, details.value(u"token"_s));
    request(u"continueRun"_s, args, [this, runId](bool ok, const QJsonObject& result) {
        runRequest_ = false;
        if (ok) {
            if (result.value(u"busy"_s).toBool()) busyRunId_ = runId;
            acceptRun(result.value(u"run"_s).toObject(), run_.value(u"id"_s).toString() == runId);
            reloadRuns();
        }
        updateActions();
    });
}

void SkillWindow::acceptRun(const QJsonObject& snapshot, bool show) {
    const auto id = snapshot.value(u"id"_s).toString();
    if (id.isEmpty()) return;
    const auto status = snapshot.value(u"status"_s).toString();
    const auto previous = run_.value(u"status"_s).toString();
    for (qsizetype i = 0; i < runs_.size(); ++i) {
        if (runs_.at(i).toObject().value(u"id"_s).toString() == id) runs_[i] = snapshot;
    }
    for (int i = 0; i < history_->count(); ++i) {
        auto* item = history_->item(i);
        if (item->data(dataRole).toString() != id) continue;
        item->setText(u"%1 · %2"_s.arg(snapshot.value(u"skillName"_s).toString(), displayStatus(status)));
        if (show) history_->setCurrentItem(item);
    }
    if (!show && !run_.isEmpty() && run_.value(u"id"_s).toString() != id) return;
    if (show) tabs_->setCurrentWidget(runnerTab_);
    if (run_ == snapshot) return;
    run_ = snapshot;
    renderRun();
    if (!show && previous != status && (status == u"review" || status == u"approval" || status == u"blocked")) {
        QApplication::alert(window(), 6000);
    }
}

void SkillWindow::renderRun() {
    const auto status = run_.value(u"status"_s).toString();
    const auto review = run_.value(u"review"_s).toObject();
    QStringList lines{u"%1  ·  v%2  ·  %3"_s.arg(run_.value(u"skillName"_s).toString())
        .arg(run_.value(u"version"_s).toInt()).arg(displayStatus(status))};
    const auto step = jsonText(run_.value(u"step"_s));
    if (!step.isEmpty()) lines.append(u"步骤 %1"_s.arg(step));
    const auto message = run_.value(u"message"_s).toString();
    if (!message.isEmpty()) lines.append(message);
    runStatus_->setText(lines.join(u'\n'));
    const auto target = jsonText(review.value(u"target"_s));
    approvalTarget_->setText(target.isEmpty() ? QString{} : u"目标  %1"_s.arg(target));
    approvalTarget_->setVisible(!target.isEmpty());
    reviewInputs_.clear();
    while (reviewFields_->rowCount()) reviewFields_->removeRow(0);
    for (const auto& entry : review.value(u"fields"_s).toArray()) {
        const auto field = entry.toObject();
        const auto id = field.value(u"id"_s).toString();
        auto* input = named(new QLineEdit(jsonText(field.value(u"value"_s))), u"skillReviewField:"_s + id);
        input->setReadOnly(status != u"review");
        reviewInputs_.insert(id, input);
        const auto title = field.value(u"label"_s).toString(id);
        const auto reason = field.value(u"reason"_s).toString();
        auto* caption = label(title);
        caption->setBuddy(input);
        reviewFields_->addRow(caption, input);
        if (!reason.isEmpty()) reviewFields_->addRow(QString{}, label(reason));
    }
    updateActions();
}

void SkillWindow::updateActions() {
    const auto idle = serviceReady_ && !editingRequest_ && !recording_;
    const auto runStatus = run_.value(u"status"_s).toString();
    const auto runIdle = serviceReady_ && !runRequest_ && busyRunId_.isEmpty();
    reconnect_->setEnabled(bridge_.state() == QProcess::NotRunning);
    openBrowser_->setEnabled(idle && !browserUrl_->text().trimmed().isEmpty());
    useBrowser_->setEnabled(idle && browserOpened_);
    windows_->setEnabled(!recording_ && !editingRequest_);
    bool desktopSelected = false;
    for (int index = 0; index < windows_->count(); ++index) desktopSelected |= windows_->item(index)->checkState() == Qt::Checked;
    record_->setEnabled(idle && (desktopSelected || (browserOpened_ && useBrowser_->isChecked())));
    stop_->setEnabled(serviceReady_ && recording_ && !editingRequest_);

    const auto changedDefaults = needsDefaultConfirmation(selectionDefaults_, documentDefaults_);
    const auto dirty = editor_->document() != loadedDocument_;
    const auto hasDocument = !editor_->document().isEmpty();
    const auto validation = editor_->validationMessage();
    confirmDefaults_->setVisible(changedDefaults);
    confirmDefaults_->setEnabled(idle && changedDefaults);
    editor_->setEditingEnabled(idle);
    library_->setEnabled(idle);
    save_->setVisible(hasDocument);
    save_->setEnabled(idle && hasDocument && dirty && validation.isEmpty() &&
        (!changedDefaults || confirmDefaults_->isChecked()));
    runSaved_->setVisible(!skillId_.isEmpty());
    runSaved_->setEnabled(idle && !dirty && skillChoice_->findData(skillId_) > 0);
    saveHint_->setText(!validation.isEmpty() ? validation : dirty ? u"有未保存的更改。"_s : QString{});
    saveHint_->setVisible(hasDocument && !saveHint_->text().isEmpty());

    start_->setEnabled(runIdle && !recording_ && !skills_.isEmpty() && !instruction_->toPlainText().trimmed().isEmpty());
    review_->setEnabled(runIdle && runStatus == u"review");
    approve_->setEnabled(runIdle && runStatus == u"approval" &&
        !run_.value(u"review"_s).toObject().value(u"token"_s).toString().isEmpty());
    retry_->setText(runStatus == u"running" ? u"从断点继续"_s : u"检查后继续"_s);
    retry_->setEnabled(runIdle && (runStatus == u"running" || runStatus == u"blocked"));
    foreground_->setEnabled(runIdle && runStatus == u"blocked");
    cancel_->setEnabled(runIdle && (runStatus == u"review" || runStatus == u"approval" || runStatus == u"blocked"));
}

} // namespace lingxi
