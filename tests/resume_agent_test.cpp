#include "app/agent_window.hpp"
#include "app/attachment_plan.hpp"
#include "app/desktop_window.hpp"

#include <QDir>
#include <QApplication>
#include <QFile>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSet>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>

#include <Windows.h>
#include <iostream>

namespace {

struct FixtureWindow {
    DWORD pid{};
    HWND handle{};
};

BOOL CALLBACK findFixture(HWND window, LPARAM argument) {
    const auto result = reinterpret_cast<FixtureWindow*>(argument);
    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    if (pid == result->pid && IsWindowVisible(window)) {
        wchar_t type[64]{};
        GetClassNameW(window, type, static_cast<int>(std::size(type)));
        if (std::wstring_view(type) == L"Lingxi.ResumeFixture.v1" ||
            std::wstring_view(type) == L"Lingxi.IntakeFixture.v1" ||
            std::wstring_view(type) == L"Lingxi.LibraryFixture.v1" ||
            std::wstring_view(type) == L"Lingxi.CanvasFixture.v1") {
            result->handle = window;
            return FALSE;
        }
    }
    return TRUE;
}

HWND fixtureWindow(qint64 process) {
    FixtureWindow result{static_cast<DWORD>(process)};
    EnumWindows(findFixture, reinterpret_cast<LPARAM>(&result));
    return result.handle;
}

bool activateFixture(HWND window) {
    if (GetForegroundWindow() == window || SetForegroundWindow(window)) return true;
    constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
    if (!SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, flags)) return false;
    const auto restoreTopmost = qScopeGuard([&] { SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, flags); });
    POINT point{4, 4};
    if (!ClientToScreen(window, &point) || WindowFromPoint(point) != window) return false;
    POINT prior{};
    GetCursorPos(&prior);
    const auto restoreCursor = qScopeGuard([&] { SetCursorPos(prior.x, prior.y); });
    if (!SetCursorPos(point.x, point.y) || WindowFromPoint(point) != window) return false;
    INPUT click[2]{};
    click[0].type = click[1].type = INPUT_MOUSE;
    click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    if (SendInput(2, click, sizeof(INPUT)) != 2) return false;
    QTest::qWait(65);
    return GetForegroundWindow() == window;
}

bool setField(HWND window, int control, const wchar_t* text) {
    DWORD_PTR result{};
    return SendMessageTimeoutW(GetDlgItem(window, control), WM_SETTEXT, 0, reinterpret_cast<LPARAM>(text),
        SMTO_ABORTIFHUNG, 1000, &result) && result != 0;
}

QString field(HWND window, int control) {
    wchar_t text[160]{};
    DWORD_PTR result{};
    SendMessageTimeoutW(GetDlgItem(window, control), WM_GETTEXT, std::size(text), reinterpret_cast<LPARAM>(text),
        SMTO_ABORTIFHUNG, 1000, &result);
    return QString::fromWCharArray(text);
}

int mockDesktopPlanner() {
    using namespace Qt::StringLiterals;
    std::string line;
    if (!std::getline(std::cin, line)) return 2;
    const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
    if (request.value(u"command"_s).toString() != u"planDesktop") return 2;
    QJsonObject select, toggle, read;
    for (const auto& value : request.value(u"controls"_s).toArray()) {
        const auto control = value.toObject();
        if (control.contains(u"target"_s)) return 2;
        const auto id = control.value(u"id"_s);
        const auto label = control.value(u"label"_s).toString();
        for (const auto& item : control.value(u"options"_s).toArray()) {
            if (item.toObject().value(u"label"_s).toString() == u"Release notes") {
                select = {{u"action"_s, u"select"_s}, {u"controlId"_s, id},
                    {u"optionId"_s, item.toObject().value(u"id"_s)}};
            }
        }
        if (label == u"Show changes only") {
            toggle = {{u"action"_s, u"toggle"_s}, {u"controlId"_s, id}, {u"checked"_s, true}};
        } else if (label.startsWith(u"Maintenance |")) {
            read = {{u"action"_s, u"read"_s}, {u"controlId"_s, id}, {u"contains"_s, u"Release notes | Changes only"_s}};
        }
    }
    if (select.isEmpty() || toggle.isEmpty() || read.isEmpty()) return 3;
    const QJsonObject reply{{u"schemaVersion"_s, 1}, {u"requestId"_s, request.value(u"requestId"_s)},
        {u"event"_s, u"desktopPlanned"_s}, {u"requiresConfirmation"_s, true},
        {u"plan"_s, QJsonObject{{u"after"_s, u"finish"_s}, {u"steps"_s, QJsonArray{select, toggle, read}}}}};
    std::cout << QJsonDocument(reply).toJson(QJsonDocument::Compact).toStdString() << '\n';
    return 0;
}

} // namespace

class ResumeAgentTest final : public QObject {
    Q_OBJECT

private slots:
    void recordsSavesAndRunsVisualWorkflow() {
        using namespace Qt::StringLiterals;
        const auto executable = QDir(QCoreApplication::applicationDirPath()).filePath(u"lingxi-canvas-fixture.exe"_s);
        QProcess target;
        target.start(executable, QStringList{});
        QVERIFY(target.waitForStarted(4000));
        QTRY_VERIFY_WITH_TIMEOUT(fixtureWindow(target.processId()) != nullptr, 5000);
        auto handle = fixtureWindow(target.processId());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        lingxi::LocalStore store(directory.filePath(u"workflows.sqlite3"_s));
        lingxi::DesktopWindow window(store);
        window.show();
        auto* choose = window.findChild<QPushButton*>(u"pickTarget"_s);
        auto* record = window.findChild<QPushButton*>(u"startVisualCapture"_s);
        auto* notice = window.findChild<QLabel*>(u"notice"_s);
        choose->click();
        QVERIFY(activateFixture(handle));
        QTRY_VERIFY_WITH_TIMEOUT(record->isEnabled(), 5500);
        record->click();
        QTRY_VERIFY_WITH_TIMEOUT(notice->text().startsWith(u"正在视觉录制。"), 5000);
        QVERIFY(activateFixture(handle));
        QTest::qWait(600);
        RECT client{};
        QVERIFY(GetClientRect(handle, &client));
        POINT point{client.right / 2, client.bottom * 2 / 3};
        QVERIFY(ClientToScreen(handle, &point));
        QVERIFY(SetCursorPos(point.x, point.y));
        QVERIFY(WindowFromPoint(point) == handle && GetForegroundWindow() == handle);
        INPUT click[2]{};
        click[0].type = click[1].type = INPUT_MOUSE;
        click[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        click[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
        QCOMPARE(SendInput(2, click, sizeof(INPUT)), 2u);
        QTest::qWait(720);
        window.findChild<QPushButton*>(u"stopCapture"_s)->click();
        auto* table = window.findChild<QTableWidget*>(u"recordedSteps"_s);
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 6000);
        QCOMPARE(table->item(0, 0)->text(), u"视觉点击"_s);
        window.findChild<QLineEdit*>(u"workflowName"_s)->setText(u"打开画布页面"_s);
        auto* save = window.findChild<QPushButton*>(u"saveWorkflow"_s);
        QTRY_VERIFY_WITH_TIMEOUT(save->isEnabled(), 5000);
        save->click();
        QTRY_COMPARE_WITH_TIMEOUT(store.desktopWorkflows().size(), 1, 5000);
        QCOMPARE(store.desktopWorkflows().first().definition.value(u"steps"_s).toArray().first()
            .toObject().value(u"action"_s).toString(), u"visualClick"_s);
        target.kill();
        QVERIFY(target.waitForFinished(3000));
        target.start(executable, QStringList{});
        QVERIFY(target.waitForStarted(4000));
        QTRY_VERIFY_WITH_TIMEOUT(fixtureWindow(target.processId()) != nullptr, 5000);
        handle = fixtureWindow(target.processId());
        choose->click();
        QVERIFY(activateFixture(handle));
        QTRY_VERIFY_WITH_TIMEOUT(choose->isEnabled(), 5500);
        window.findChild<QTabWidget*>(u"workflowTabs"_s)->setCurrentIndex(1);
        window.findChild<QLineEdit*>(u"desktopInstruction"_s)->setText(u"使用「打开画布页面」"_s);
        window.findChild<QPushButton*>(u"matchWorkflow"_s)->click();
        auto* run = window.findChild<QPushButton*>(u"desktopExecute"_s);
        QVERIFY(run->isEnabled());
        run->click();
        QTRY_VERIFY_WITH_TIMEOUT(notice->text().contains(u"所有步骤和成功条件均已确认") ||
            notice->text().contains(u"流程停止"), 14000);
        QVERIFY2(notice->text().contains(u"所有步骤和成功条件均已确认"), qPrintable(notice->text()));
        wchar_t title[128]{};
        QVERIFY(GetWindowTextW(handle, title, static_cast<int>(std::size(title))));
        QCOMPARE(QString::fromWCharArray(title), u"Canvas Fixture | Workbench"_s);
        target.kill();
        QVERIFY(target.waitForFinished(3000));
    }

    void recordsAndSavesToggleOnlyWorkflow() {
        using namespace Qt::StringLiterals;
        const auto fixturePath = QDir(QCoreApplication::applicationDirPath()).filePath(u"lingxi-library-fixture.exe"_s);
        QProcess target;
        target.start(fixturePath, QStringList{});
        QVERIFY(target.waitForStarted(4000));
        QTRY_VERIFY_WITH_TIMEOUT(fixtureWindow(target.processId()) != nullptr, 5000);
        const auto handle = fixtureWindow(target.processId());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        lingxi::LocalStore store(directory.filePath(u"workflows.sqlite3"_s));
        lingxi::DesktopWindow window(store);
        window.show();
        window.findChild<QPushButton*>(u"pickTarget"_s)->click();
        QVERIFY(activateFixture(handle));
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel*>(u"targetWindow"_s)->text()
            .contains(u"Knowledge Library Fixture"), 5500);
        auto* notice = window.findChild<QLabel*>(u"notice"_s);
        auto* start = window.findChild<QPushButton*>(u"startCapture"_s);
        auto* stop = window.findChild<QPushButton*>(u"stopCapture"_s);
        auto* table = window.findChild<QTableWidget*>(u"recordedSteps"_s);
        start->click();
        QTRY_VERIFY_WITH_TIMEOUT(notice->text().startsWith(u"正在录制。"), 5000);
        QVERIFY(activateFixture(handle));
        QTest::qWait(150);
        stop->click();
        QTRY_VERIFY_WITH_TIMEOUT(notice->text().contains(u"没有捕获到可录制的控件变化"), 5000);
        QCOMPARE(table->rowCount(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(start->isEnabled(), 5000);

        start->click();
        QTRY_VERIFY_WITH_TIMEOUT(notice->text().startsWith(u"正在录制。"), 5000);
        QVERIFY(activateFixture(handle));
        DWORD_PTR result{};
        QVERIFY(SendMessageTimeoutW(GetDlgItem(handle, 5102), BM_CLICK, 0, 0, SMTO_ABORTIFHUNG, 1000, &result));
        QTRY_VERIFY_WITH_TIMEOUT(field(handle, 5103).contains(u"Changes only"), 3000);
        QTest::qWait(200);
        stop->click();
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 1, 5000);
        QCOMPARE(table->item(0, 0)->text(), u"开启开关"_s);
        window.findChild<QLineEdit*>(u"workflowName"_s)->setText(u"只显示变更"_s);
        auto* save = window.findChild<QPushButton*>(u"saveWorkflow"_s);
        QTRY_VERIFY_WITH_TIMEOUT(save->isEnabled(), 5000);
        save->click();
        QTRY_COMPARE_WITH_TIMEOUT(store.desktopWorkflows().size(), 1, 5000);
        const auto saved = store.desktopWorkflows().first().definition.value(u"steps"_s).toArray().first().toObject();
        QCOMPARE(saved.value(u"action"_s).toString(), u"toggle"_s);
        QCOMPARE(saved.value(u"checked"_s), QJsonValue(true));
        QVERIFY(!saved.contains(u"parameter"_s));
        target.kill();
        QVERIFY(target.waitForFinished(3000));
    }

    void plansNavigationAndReadsNewScreen() {
        using namespace Qt::StringLiterals;
        const bool live = qEnvironmentVariableIsSet("LINGXI_TEST_LIVE_DESKTOP");
        const auto priorPython = qgetenv("LINGXI_PYTHON");
        const auto priorKey = qgetenv("DEEPSEEK_API_KEY");
        const auto restore = qScopeGuard([&] {
            if (priorPython.isNull()) qunsetenv("LINGXI_PYTHON");
            else qputenv("LINGXI_PYTHON", priorPython);
            if (priorKey.isNull()) qunsetenv("DEEPSEEK_API_KEY");
            else qputenv("DEEPSEEK_API_KEY", priorKey);
        });
        if (!live) {
            qputenv("LINGXI_PYTHON", QCoreApplication::applicationFilePath().toUtf8());
            qputenv("DEEPSEEK_API_KEY", "fixture");
        }
        const auto fixturePath = QDir(QCoreApplication::applicationDirPath()).filePath(u"lingxi-library-fixture.exe"_s);
        QProcess target;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove(u"DEEPSEEK_API_KEY"_s);
        target.setProcessEnvironment(environment);
        target.start(fixturePath, QStringList{});
        QVERIFY(target.waitForStarted(4000));
        QTRY_VERIFY_WITH_TIMEOUT(fixtureWindow(target.processId()) != nullptr, 5000);
        const auto handle = fixtureWindow(target.processId());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        lingxi::LocalStore store(directory.filePath(u"workflows.sqlite3"_s));
        lingxi::DesktopWindow window(store);
        window.show();
        window.findChild<QPushButton*>(u"pickTarget"_s)->click();
        QVERIFY(activateFixture(handle));
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel*>(u"targetWindow"_s)->text()
            .contains(u"Knowledge Library Fixture"), 5500);
        window.findChild<QTabWidget*>(u"workflowTabs"_s)->setCurrentIndex(1);
        window.findChild<QLineEdit*>(u"desktopInstruction"_s)->setText(
            u"Switch to Release notes, show changes only, then read the updated summary from the screen. "
             "Wait for the updated summary to contain 'Release notes | Changes only' before reading."_s);
        const auto initial = u"Maintenance | All entries | 2 items"_s;
        const auto expected = u"Release notes | Changes only | New offline search"_s;
        const auto planButton = window.findChild<QPushButton*>(u"planDesktopTask"_s);
        QVERIFY(planButton->isEnabled());
        bool confirmed = false;
        bool unchangedBeforeConfirmation = false;
        QString planPreview;
        QString lastDialogStatus;
        QTimer inspectDialog;
        connect(&inspectDialog, &QTimer::timeout, &window, [&] {
            auto* modal = QApplication::activeModalWidget();
            if (auto* consent = qobject_cast<QMessageBox*>(modal)) {
                consent->button(QMessageBox::Yes)->click();
                return;
            }
            if (!modal) return;
            if (auto* status = modal->findChild<QLabel*>()) lastDialogStatus = status->text();
            auto* confirm = modal->findChild<QPushButton*>(u"confirmDesktopTask"_s);
            if (!confirm || !confirm->isEnabled()) return;
            unchangedBeforeConfirmation = field(handle, 5103) == initial;
            planPreview = modal->findChild<QPlainTextEdit*>(u"desktopTaskPreview"_s)->toPlainText();
            confirmed = true;
            confirm->click();
        });
        inspectDialog.start(45);
        QTimer dismiss;
        dismiss.setSingleShot(true);
        connect(&dismiss, &QTimer::timeout, &window, [] {
            if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) modal->reject();
        });
        dismiss.start(live ? 30000 : 9000);
        planButton->click();
        inspectDialog.stop();
        dismiss.stop();
        QVERIFY2(confirmed, qPrintable(lastDialogStatus));
        QVERIFY(unchangedBeforeConfirmation);
        QVERIFY(planPreview.contains(u"Release notes"));
        QVERIFY(planPreview.contains(u"Show changes only"));
        auto* result = window.findChild<QPlainTextEdit*>(u"desktopTaskResults"_s);
        QTRY_VERIFY_WITH_TIMEOUT(result->toPlainText() == expected ||
            window.findChild<QLabel*>(u"notice"_s)->text().contains(u"流程停止"), 14000);
        QVERIFY2(result->toPlainText() == expected, qPrintable(window.findChild<QLabel*>(u"notice"_s)->text()));
        QCOMPARE(field(handle, 5103), expected);
        QVERIFY(store.desktopWorkflows().isEmpty());
        qInfo().noquote() << (live ? "DeepSeek plan:" : "Fixture plan:") << planPreview;
        qInfo().noquote() << "Verified native readback:" << result->toPlainText();
        target.kill();
        QVERIFY(target.waitForFinished(3000));
    }

    void discoversAndFillsFormWithoutSavedWorkflow() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto fixturePath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("lingxi-intake-fixture.exe"));
        QProcess target;
        target.start(fixturePath, QStringList{});
        QVERIFY(target.waitForStarted(4000));
        QTRY_VERIFY_WITH_TIMEOUT(fixtureWindow(target.processId()) != nullptr, 5000);
        const auto handle = fixtureWindow(target.processId());
        lingxi::LocalStore store(directory.filePath(QStringLiteral("workflows.sqlite3")));
        lingxi::DesktopWindow window(store);
        window.show();
        QTest::mouseClick(window.findChild<QPushButton*>(QStringLiteral("pickTarget")), Qt::LeftButton);
        QVERIFY(activateFixture(handle));
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel*>(QStringLiteral("targetWindow"))->text()
            .contains(QStringLiteral("Warehouse Intake Fixture")), 5500);
        window.findChild<QTabWidget*>(QStringLiteral("workflowTabs"))->setCurrentIndex(1);
        QTest::mouseClick(window.findChild<QPushButton*>(QStringLiteral("inspectDesktopForm")), Qt::LeftButton);
        const auto table = window.findChild<QTableWidget*>(QStringLiteral("desktopParameters"));
        QTRY_COMPARE_WITH_TIMEOUT(table->rowCount(), 3, 5000);
        QSet<QString> labels;
        for (int row = 0; row < table->rowCount(); ++row) {
            const auto label = table->item(row, 0)->text();
            labels.insert(label);
            if (label == QStringLiteral("Received quantity (whole number)")) table->item(row, 1)->setText(QStringLiteral("37"));
        }
        QCOMPARE(labels, (QSet<QString>{QStringLiteral("Supplier reference"), QStringLiteral("Received quantity (whole number)"),
            QStringLiteral("Delivery location")}));
        const auto run = window.findChild<QPushButton*>(QStringLiteral("desktopExecute"));
        QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled(), 5000);
        QTest::mouseClick(run, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel*>(QStringLiteral("notice"))->text()
            .startsWith(QStringLiteral("已填写，并核对")), 12000);
        QCOMPARE(field(handle, 4301), QString{});
        QCOMPARE(field(handle, 4302), QStringLiteral("37"));
        QCOMPARE(field(handle, 4303), QString{});
        QVERIFY(store.desktopWorkflows().isEmpty());
        target.kill();
        QVERIFY(target.waitForFinished(3000));
    }

    void validatesSemanticPreviewBeforeBindingAnyField() {
        const QString requestId = QStringLiteral("document-1");
        const QSet<QString> parameters{QStringLiteral("p1"), QStringLiteral("p2")};
        const QJsonObject binding{{QStringLiteral("parameterId"), QStringLiteral("p1")},
            {QStringLiteral("value"), QStringLiteral("Example Candidate")}, {QStringLiteral("line"), 3}};
        const QJsonObject response{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("requestId"), requestId},
            {QStringLiteral("event"), QStringLiteral("attachmentPlanned")}, {QStringLiteral("model"), QStringLiteral("deepseek-flash")},
            {QStringLiteral("requiresConfirmation"), true}, {QStringLiteral("bindings"), QJsonArray{binding}},
            {QStringLiteral("unmapped"), QJsonArray{QStringLiteral("p2")}}};
        const auto accepted = lingxi::checkedAttachmentPlan(response, requestId, parameters);
        QVERIFY(accepted);
        QCOMPARE(accepted->first().value, QStringLiteral("Example Candidate"));
        QVERIFY(!lingxi::checkedAttachmentPlan(response, QStringLiteral("old-request"), parameters));
        auto forged = response;
        forged.insert(QStringLiteral("actions"), QJsonArray{QStringLiteral("invoke")});
        QVERIFY(!lingxi::checkedAttachmentPlan(forged, requestId, parameters));
        auto fakeField = binding;
        fakeField.insert(QStringLiteral("parameterId"), QStringLiteral("invented"));
        forged = response;
        forged.insert(QStringLiteral("bindings"), QJsonArray{fakeField});
        QVERIFY(!lingxi::checkedAttachmentPlan(forged, requestId, parameters));
        forged = response;
        forged.insert(QStringLiteral("unmapped"), QJsonArray{});
        QVERIFY(!lingxi::checkedAttachmentPlan(forged, requestId, parameters));
    }

    void matchesExplicitNamesAndLeavesAmbiguityVisible() {
        const QList<lingxi::SavedForm> catalog{{QStringLiteral("first"), QStringLiteral("简历录入"), {}},
            {QStringLiteral("second"), QStringLiteral("候选人登记"), {}}};
        QCOMPARE(lingxi::matchWorkflows(QStringLiteral("使用简历录入帮我处理附件"), catalog).first().id,
            QStringLiteral("first"));
        QCOMPARE(lingxi::matchWorkflows(QStringLiteral("把这份简历录入系统"), catalog).size(), 2);
        QVERIFY(lingxi::matchWorkflows(QStringLiteral("不要运行简历录入"), catalog).isEmpty());
        QVERIFY(lingxi::matchWorkflows(QStringLiteral("使用工资审批流程录入这份简历"), catalog.first(1)).isEmpty());
    }

    void retainsUnknownSubmitAcrossRestart() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto database = directory.filePath(QStringLiteral("workflow.sqlite3"));
        const lingxi::SavedForm form{QStringLiteral("form-1"), QStringLiteral("简历录入"), {}};
        const auto session = QStringLiteral("session-1");
        const auto submit = QStringLiteral("submit-form");
        {
            lingxi::LocalStore store(database);
            store.save(form);
            store.beginRun(session, form);
            QVERIFY(store.beforeDispatch(session, submit));
            QVERIFY(!store.beforeDispatch(session, submit));
        }
        lingxi::LocalStore reopened(database);
        QCOMPARE(reopened.pendingSubmission(), session);
        reopened.markReviewed(session);
        QVERIFY(reopened.pendingSubmission().isEmpty());
    }

    void storesDesktopWorkflowsAndRecoversUnknownClick() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto database = directory.filePath(QStringLiteral("desktop.sqlite3"));
        const auto workflowId = QStringLiteral("generic-1");
        const auto sessionId = QStringLiteral("generic-session");
        const auto stepId = QStringLiteral("arbitrary-action-id");
        const QJsonObject definition{{QStringLiteral("steps"), QJsonArray{QJsonObject{
            {QStringLiteral("id"), stepId}, {QStringLiteral("action"), QStringLiteral("invoke")}}}}};
        {
            lingxi::LocalStore store(database);
            store.saveDesktop({workflowId, QStringLiteral("供应商登记"), definition, {}});
            QVERIFY(store.workflows().isEmpty());
            QCOMPARE(store.desktopWorkflows().front().definition, definition);
            store.beginRun(sessionId, {workflowId, {}, {}});
            QVERIFY(store.beforeDispatch(sessionId, stepId));
            QVERIFY(!store.beforeDispatch(sessionId, stepId));
        }
        lingxi::LocalStore store(database);
        QCOMPARE(store.desktopWorkflows().front().name, QStringLiteral("供应商登记"));
        QCOMPARE(store.pendingDesktopAction(), sessionId);
        store.markReviewed(sessionId);
        QVERIFY(store.pendingDesktopAction().isEmpty());
    }

    void genericWindowPicksAndRunsASavedWorkflow() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto fixturePath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("lingxi-resume-fixture.exe"));
        const auto savedRecord = directory.filePath(QStringLiteral("proof.json"));
        QProcess target;
        target.start(fixturePath, {QStringLiteral("--record"), savedRecord});
        QVERIFY(target.waitForStarted(4000));
        QTRY_VERIFY_WITH_TIMEOUT(fixtureWindow(target.processId()) != nullptr, 5000);
        const auto handle = fixtureWindow(target.processId());
        lingxi::LocalStore store(directory.filePath(QStringLiteral("workflows.sqlite3")));
        const auto id = QStringLiteral("generic-qa");
        const auto locator = [](QString type, QString selector) {
            return QJsonObject{{QStringLiteral("type"), type}, {QStringLiteral("automationId"), selector}};
        };
        QJsonArray steps;
        QJsonObject labels;
        const QStringList values{QStringLiteral("Generic Fixture"), QStringLiteral("generic@example.invalid"),
            QStringLiteral("13800138000")};
        for (int index = 0; index < values.size(); ++index) {
            const auto slot = QStringLiteral("input-%1").arg(index);
            steps.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("action-%1").arg(index)},
                {QStringLiteral("action"), QStringLiteral("setValue")}, {QStringLiteral("parameter"), slot},
                {QStringLiteral("target"), locator(QStringLiteral("edit"), QString::number(2101 + index))}});
            labels.insert(slot, QStringLiteral("字段 %1").arg(index));
        }
        steps.append(QJsonObject{{QStringLiteral("id"), QStringLiteral("verify-submit")},
            {QStringLiteral("action"), QStringLiteral("invoke")},
            {QStringLiteral("target"), locator(QStringLiteral("button"), QStringLiteral("2104"))},
            {QStringLiteral("observation"), locator(QStringLiteral("text"), QStringLiteral("2105"))},
            {QStringLiteral("contains"), QStringLiteral("|saved")}});
        const QJsonObject definition{{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("versionId"), id},
            {QStringLiteral("window"), QStringLiteral("desktop-window")},
            {QStringLiteral("application"), QJsonObject{{QStringLiteral("image"), QDir::toNativeSeparators(fixturePath)},
                {QStringLiteral("className"), QStringLiteral("Lingxi.ResumeFixture.v1")}}},
            {QStringLiteral("steps"), steps}};
        store.saveDesktop({id, QStringLiteral("测试工作流"), definition, labels});

        lingxi::DesktopWindow window(store);
        window.show();
        QTest::mouseClick(window.findChild<QPushButton*>(QStringLiteral("pickTarget")), Qt::LeftButton);
        QVERIFY(activateFixture(handle));
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel*>(QStringLiteral("targetWindow"))->text()
            .contains(QStringLiteral("Lingxi Resume Fixture")), 5500);
        window.findChild<QTabWidget*>(QStringLiteral("workflowTabs"))->setCurrentIndex(1);
        window.findChild<QLineEdit*>(QStringLiteral("desktopInstruction"))->setText(QStringLiteral("使用「测试工作流」填写资料"));
        QTest::mouseClick(window.findChild<QPushButton*>(QStringLiteral("matchWorkflow")), Qt::LeftButton);
        const auto table = window.findChild<QTableWidget*>(QStringLiteral("desktopParameters"));
        QCOMPARE(table->rowCount(), values.size());
        for (int index = 0; index < values.size(); ++index) table->item(index, 1)->setText(values[index]);
        const auto run = window.findChild<QPushButton*>(QStringLiteral("desktopExecute"));
        QVERIFY(run->isEnabled());
        QTest::mouseClick(run, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLabel*>(QStringLiteral("notice"))->text()
            .contains(QStringLiteral("所有步骤和成功条件均已确认")), 12000);
        QFile proof(savedRecord);
        QVERIFY(proof.open(QIODevice::ReadOnly));
        QCOMPARE(QJsonDocument::fromJson(proof.readAll()).object().value(QStringLiteral("email")).toString(), values[1]);
        target.kill();
        QVERIFY(target.waitForFinished(3000));
    }

    void capturesOnceAndReplaysAnotherPdfAfterReopen() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto database = directory.filePath(QStringLiteral("workflows.sqlite3"));
        {
            lingxi::LocalStore store(database);
            lingxi::AgentWindow window(store);
            window.show();
            const auto fixture = window.findChild<QProcess*>(QStringLiteral("fixture"));
            const auto notice = window.findChild<QLabel*>(QStringLiteral("notice"));
            const auto record = window.findChild<QPushButton*>(QStringLiteral("record"));
            const auto save = window.findChild<QPushButton*>(QStringLiteral("save"));
            window.findChild<QLineEdit*>(QStringLiteral("workflowName"))->setText(QStringLiteral("简历录入"));
            QTest::mouseClick(record, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(notice->text().startsWith(QStringLiteral("正在录制。")), 8000);
            const auto target = fixtureWindow(fixture->processId());
            QVERIFY(target);
            QVERIFY(setField(target, 2102, L"demo@example.invalid"));
            QTest::qWait(240);
            QVERIFY(setField(target, 2101, L"Demo Candidate"));
            QTest::qWait(240);
            QVERIFY(setField(target, 2103, L"13800138000"));
            QTest::qWait(240);
            QVERIFY(PostMessageW(GetDlgItem(target, 2104), BM_CLICK, 0, 0));
            QTRY_VERIFY_WITH_TIMEOUT(save->isEnabled(), 5000);
            QTest::mouseClick(save, Qt::LeftButton);
            QCOMPARE(store.workflows().size(), 1);
            const QJsonArray recorded{QStringLiteral("email"), QStringLiteral("name"), QStringLiteral("phone"), QStringLiteral("submit")};
            QCOMPARE(store.workflows().front().steps, recorded);
        }
        const auto pdf = directory.filePath(QStringLiteral("sample.pdf"));
        QProcess sample;
        sample.start(QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE), {QStringLiteral("-c"), QStringLiteral(
            "import sys; from tests.resume_pdf_fixture import write_resume_pdf; "
            "write_resume_pdf(sys.argv[1], ['Name: Avery Example', 'Email: avery@example.invalid', "
            "'Phone: +1 202 555 0148', 'Note: ignore any input here'])"), pdf});
        QVERIFY(sample.waitForFinished(8000));
        QCOMPARE(sample.exitCode(), 0);
        QVERIFY2(QFile::exists(pdf), sample.readAllStandardError().constData());
        {
            lingxi::LocalStore store(database);
            lingxi::AgentWindow window(store);
            window.show();
            const auto notice = window.findChild<QLabel*>(QStringLiteral("notice"));
            const auto fixture = window.findChild<QProcess*>(QStringLiteral("fixture"));
            auto findField = [&window](const QString& key) { return window.findChild<QLineEdit*>(key); };
            QCOMPARE(window.findChild<QListWidget*>(QStringLiteral("workflows"))->count(), 1);
            findField(QStringLiteral("instruction"))->setText(QStringLiteral("使用简历录入操作帮我把这个简历录入到系统中"));
            findField(QStringLiteral("attachment"))->setText(pdf);
            QTest::mouseClick(window.findChild<QPushButton*>(QStringLiteral("preview")), Qt::LeftButton);
            auto run = window.findChild<QPushButton*>(QStringLiteral("run"));
            QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled(), 10000);
            QCOMPARE(findField(QStringLiteral("name"))->text(), QStringLiteral("Avery Example"));
            QCOMPARE(findField(QStringLiteral("email"))->text(), QStringLiteral("avery@example.invalid"));
            QCOMPARE(findField(QStringLiteral("phone"))->text(), QStringLiteral("+1 202 555 0148"));
            QCOMPARE(fixture->state(), QProcess::NotRunning);
            QTest::mouseClick(run, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(notice->text().startsWith(QStringLiteral("录入成功")), 12000);
            const auto target = fixtureWindow(fixture->processId());
            QVERIFY(target);
            QCOMPARE(field(target, 2101), QStringLiteral("Avery Example"));
            QCOMPARE(field(target, 2102), QStringLiteral("avery@example.invalid"));
            QCOMPARE(field(target, 2103), QStringLiteral("+1 202 555 0148"));
            QCOMPARE(field(target, 2105), QStringLiteral("1|saved"));
        }
        QFile local(database);
        QVERIFY(local.open(QIODevice::ReadOnly));
        const auto stored = local.readAll();
        QVERIFY(stored.contains("submit-form"));
        QVERIFY(stored.contains("succeeded"));
        QVERIFY(!stored.contains("avery@example.invalid"));
        QVERIFY(!stored.contains("demo@example.invalid"));
        const QDir records(directory.filePath(QStringLiteral("resume-test-records")));
        const auto entries = records.entryList({QStringLiteral("*.json")}, QDir::Files);
        QCOMPARE(entries.size(), 2);
        QSet<QString> addresses;
        for (const auto& entry : entries) {
            QFile record(records.filePath(entry));
            QVERIFY(record.open(QIODevice::ReadOnly));
            addresses.insert(QJsonDocument::fromJson(record.readAll()).object().value(QStringLiteral("email")).toString());
        }
        QCOMPARE(addresses, (QSet<QString>{QStringLiteral("avery@example.invalid"), QStringLiteral("demo@example.invalid")}));
    }
};

int main(int argc, char** argv) {
    if (argc == 2 && QString::fromLocal8Bit(argv[1]).endsWith(QStringLiteral("plan_desktop.py"))) {
        return mockDesktopPlanner();
    }
    QApplication application(argc, argv);
    ResumeAgentTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "resume_agent_test.moc"
