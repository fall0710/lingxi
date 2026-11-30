#include "app/skill_window.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>

namespace {
using namespace Qt::StringLiterals;

template <typename Widget>
Widget* find(QWidget& parent, const QString& name) {
    auto* widget = parent.findChild<Widget*>(name);
    Q_ASSERT(widget);
    return widget;
}

QJsonObject readFixture(QProcess& fixture, const QByteArray& command = {}) {
    if (!command.isEmpty()) fixture.write(command + '\n');
    QElapsedTimer timer;
    timer.start();
    while (!fixture.canReadLine() && timer.elapsed() < 12000) fixture.waitForReadyRead(250);
    return QJsonDocument::fromJson(fixture.readLine()).object();
}
}

class SkillWindowTest final : public QObject {
    Q_OBJECT

private slots:
    void recordingEditingReviewAndApproval() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto dbPath = directory.filePath(u"bridge-log.jsonl"_s);
        qputenv("LINGXI_SKILL_PYTHON", QByteArray(LINGXI_PYTHON_EXECUTABLE));
        qputenv("LINGXI_SKILL_BRIDGE", QFileInfo(u"tests/fixtures/skill_window_bridge.py"_s).absoluteFilePath().toUtf8());
        lingxi::SkillWindow window(dbPath);
        window.resize(1100, 676);
        window.show();
        auto* browser = find<QLineEdit>(window, u"skillBrowserUrl"_s);
        browser->setText(u"http://127.0.0.1:8765/fixture"_s);
        auto* openBrowser = find<QPushButton>(window, u"skillOpenBrowser"_s);
        QTRY_VERIFY(openBrowser->isEnabled());
        openBrowser->click();
        auto* record = find<QPushButton>(window, u"skillRecord"_s);
        QTRY_VERIFY(record->isEnabled());
        record->click();
        auto* stop = find<QPushButton>(window, u"skillStopRecording"_s);
        QTRY_VERIFY(stop->isEnabled());
        QVERIFY(find<QLabel>(window, u"skillNotice"_s)->text().contains(u"有选定窗口的权限高于灵犀"));
        stop->click();
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QLineEdit*>(u"skillNameEditor"_s), 3000);
        auto* name = find<QLineEdit>(window, u"skillNameEditor"_s);
        QTRY_COMPARE(name->text(), u"合成流程"_s);
        QVERIFY(!window.findChild<QPlainTextEdit*>(u"skillDocument"_s));
        auto* sections = find<QTabWidget>(window, u"skillEditorSections"_s);
        QCOMPARE(sections->tabText(sections->currentIndex()), u"核对建议"_s);
        auto* suggestions = sections->currentWidget();
        QVERIFY(find<QLabel>(*suggestions, u"skillSuggestionTitle:needsReview:s2"_s)->text().contains(u"缺少结果证据"));
        QVERIFY(find<QLabel>(*suggestions, u"skillSuggestionMissingHeading"_s)->isVisible());
        QVERIFY(find<QLabel>(*suggestions, u"skillSuggestionUsefulHeading"_s)->isVisible());
        auto* save = find<QPushButton>(window, u"skillSave"_s);
        auto* defaults = find<QCheckBox>(window, u"skillConfirmDefaults"_s);
        QVERIFY(!save->isEnabled());
        find<QPushButton>(*suggestions, u"skillSuggestionJump:field:currency"_s)->click();
        QCOMPARE(sections->tabText(sections->currentIndex()), u"填写资料"_s);
        QCOMPARE(find<QLineEdit>(window, u"skillFieldName"_s)->text(), u"币种"_s);
        sections->setCurrentWidget(suggestions);
        find<QPushButton>(*suggestions, u"skillSuggestionJump:verification:s1"_s)->click();
        QCOMPARE(sections->tabText(sections->currentIndex()), u"操作步骤"_s);
        QVERIFY(find<QLabel>(window, u"skillVerifySummary"_s)->text().contains(u"完整"));
        bool preservedMatch = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = find<QDialog>(window, u"skillConditionDialog"_s);
            preservedMatch = find<QComboBox>(*dialog, u"skillConditionMatch"_s)->currentText() == u"包含完整资料值";
            dialog->accept();
        });
        find<QPushButton>(window, u"skillSetVerify"_s)->click();
        QVERIFY(preservedMatch);
        sections->setCurrentWidget(suggestions);
        find<QPushButton>(*suggestions, u"skillSuggestionJump:needsReview:s2"_s)->click();
        QCOMPARE(sections->tabText(sections->currentIndex()), u"操作步骤"_s);
        QCOMPARE(find<QListWidget>(window, u"skillSteps"_s)->currentRow(), 1);
        auto* classify = find<QPushButton>(window, u"skillMarkSubmit"_s);
        QVERIFY(classify->isEnabled());
        classify->click();
        QVERIFY(find<QListWidget>(window, u"skillSteps"_s)->currentItem()->text().contains(u"按键"));
        sections->setCurrentWidget(suggestions);
        find<QPushButton>(*suggestions, u"skillSuggestionJump:field:currency"_s)->click();
        find<QLineEdit>(window, u"skillFieldDefault"_s)->setText(u"人民币"_s);
        QTRY_VERIFY(defaults->isEnabled());
        QVERIFY(!save->isEnabled());
        defaults->setChecked(true);
        QTRY_VERIFY(save->isEnabled());
        const auto screenshot = qEnvironmentVariable("LINGXI_SKILL_UI_SCREENSHOT");
        if (!screenshot.isEmpty()) QVERIFY(window.grab().save(screenshot));
        save->click();
        auto* library = find<QListWidget>(window, u"skillLibrary"_s);
        auto* search = find<QLineEdit>(window, u"skillSearch"_s);
        QTRY_COMPARE(library->count(), 1);
        for (int tab = 0; tab < sections->count(); ++tab) QVERIFY(sections->tabText(tab) != u"核对建议");
        search->setText(u"不存在的流程"_s);
        QCOMPARE(library->count(), 0);
        search->clear();
        QCOMPARE(library->count(), 1);
        QCOMPARE(library->currentItem()->text(), u"合成流程"_s);

        find<QPlainTextEdit>(window, u"skillInstruction"_s)->setPlainText(u"执行合成流程，币种使用人民币"_s);
        auto* start = find<QPushButton>(window, u"skillStartRun"_s);
        QTRY_VERIFY(start->isEnabled());
        start->click();
        auto* submit = find<QPushButton>(window, u"skillApproveSubmit"_s);
        auto* review = find<QPushButton>(window, u"skillContinueReview"_s);
        QTRY_VERIFY(review->isEnabled());
        QVERIFY(!submit->isEnabled());
        auto* field = find<QLineEdit>(window, u"skillReviewField:amount"_s);
        field->setText(u"18446744073709551601"_s);
        review->click();
        QTRY_VERIFY(submit->isEnabled());
        QVERIFY(find<QLabel>(window, u"skillApprovalTarget"_s)->text().contains(u"合成系统"));
        QCOMPARE(find<QLineEdit>(window, u"skillReviewField:amount"_s)->text(), u"18446744073709551601"_s);
        QVERIFY(find<QLineEdit>(window, u"skillReviewField:amount"_s)->isReadOnly());
        submit->click();
        QTRY_VERIFY(find<QLabel>(window, u"skillRunStatus"_s)->text().contains(u"已完成"));

        QFile log(dbPath);
        QVERIFY(log.open(QIODevice::ReadOnly));
        QList<QJsonObject> decisions;
        QJsonObject saved;
        int saves = 0;
        for (const auto& line : log.readAll().split('\n')) {
            const auto request = QJsonDocument::fromJson(line).object();
            const auto method = request.value(u"method"_s).toString();
            if (method == u"continueRun") decisions.append(request);
            if (method == u"saveSkill") {
                saved = request;
                ++saves;
            }
        }
        QCOMPARE(saves, 1);
        QVERIFY(saved.value(u"confirmDefaults"_s).toBool());
        const auto savedDocument = QJsonDocument::fromJson(saved.value(u"document"_s).toString().toUtf8()).object();
        const auto savedField = savedDocument.value(u"fields"_s).toArray().at(0).toObject();
        QCOMPARE(savedField.value(u"default"_s).toString(), u"人民币"_s);
        QCOMPARE(savedField.value(u"publicLabel"_s).toString(), u"币种"_s);
        const auto firstStep = savedDocument.value(u"steps"_s).toArray().at(0).toObject();
        QVERIFY(firstStep.contains(u"when"_s));
        QVERIFY(firstStep.value(u"verify"_s).toObject().value(u"wholeValue"_s).toBool());
        const auto savedStep = savedDocument.value(u"steps"_s).toArray().at(1).toObject();
        QCOMPARE(savedStep.value(u"action"_s).toString(), u"keys"_s);
        QVERIFY(!savedStep.contains(u"submitCandidate"_s));
        QCOMPARE(decisions.size(), 2);
        QCOMPARE(decisions[0].value(u"decision"_s).toString(), u"fill"_s);
        QCOMPARE(decisions[0].value(u"values"_s).toObject().value(u"amount"_s).toString(), u"18446744073709551601"_s);
        QCOMPARE(decisions[1].value(u"decision"_s).toString(), u"submit"_s);
        QCOMPARE(decisions[1].value(u"token"_s).toString(), u"test-approval-token"_s);
    }

    void packagedBridgeOpensLocalDatabase() {
        if (!QFileInfo::exists(QCoreApplication::applicationDirPath() + u"/lingxi_skill_bridge.py"_s)) {
            QSKIP("The standalone Qt test build does not package the production bridge.");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto dbPath = directory.filePath(u"actual-skills.sqlite3"_s);
        qunsetenv("LINGXI_SKILL_BRIDGE");
        qunsetenv("DEEPSEEK_API_KEY");
        qputenv("LINGXI_SKILL_PYTHON", QByteArray(LINGXI_PYTHON_EXECUTABLE));
        lingxi::SkillWindow window(dbPath);
        window.show();
        const auto* notice = find<QLabel>(window, u"skillNotice"_s);
        QTRY_VERIFY_WITH_TIMEOUT(notice->text().contains(u"已连接"), 12000);
        QVERIFY(QFileInfo::exists(dbPath));
    }

    void headedBrowserRecordsAndUsesSavedRule() {
        if (!qEnvironmentVariableIsSet("LINGXI_TEST_HEADED")) QSKIP("Enable the isolated headed browser acceptance test explicitly.");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto removeTestDirectory = qScopeGuard([&directory] {
            const QDir testDirectory(directory.path());
            QDeadlineTimer deadline(4000);
            while (testDirectory.exists() && !QDir(testDirectory).removeRecursively() && !deadline.hasExpired()) {
                QTest::qWait(100);
            }
        });
        const auto dbPath = directory.filePath(u"browser-flow.sqlite3"_s);
        QProcess fixture;
        const auto stop = qScopeGuard([&fixture] {
            fixture.closeWriteChannel();
            if (!fixture.waitForFinished(5500)) {
                fixture.kill();
                fixture.waitForFinished(1000);
            }
        });
        fixture.start(QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE), {
            u"-u"_s, u"tests/fixtures/skill_window_browser.py"_s, directory.filePath(u"browser-flow-browser"_s),
        });
        QVERIFY(fixture.waitForStarted());
        const auto url = readFixture(fixture).value(u"url"_s).toString();
        QVERIFY2(!url.isEmpty(), fixture.readAllStandardError());

        qunsetenv("LINGXI_SKILL_BRIDGE");
        qunsetenv("DEEPSEEK_API_KEY");
        qputenv("LINGXI_SKILL_PYTHON", QByteArray(LINGXI_PYTHON_EXECUTABLE));
        lingxi::SkillWindow window(dbPath);
        window.resize(1100, 676);
        window.show();
        find<QLineEdit>(window, u"skillBrowserUrl"_s)->setText(url);
        find<QLineEdit>(window, u"skillRecordingName"_s)->setText(u"合成入库"_s);
        auto* openBrowser = find<QPushButton>(window, u"skillOpenBrowser"_s);
        QTRY_VERIFY(openBrowser->isEnabled());
        openBrowser->click();
        auto* record = find<QPushButton>(window, u"skillRecord"_s);
        auto* notice = find<QLabel>(window, u"skillNotice"_s);
        QTRY_VERIFY2_WITH_TIMEOUT(record->isEnabled(), qPrintable(notice->text()), 18000);
        record->click();
        auto* stopRecording = find<QPushButton>(window, u"skillStopRecording"_s);
        QTRY_VERIFY2_WITH_TIMEOUT(stopRecording->isEnabled(), qPrintable(notice->text()), 8000);
        const auto demonstrated = readFixture(fixture, "demonstrate");
        QCOMPARE(demonstrated.value(u"outcome"_s).toString(), u"DEMONSTRATION-BATCH | DEMONSTRATION notes | 1"_s);
        QVERIFY(demonstrated.value(u"selected"_s).toBool());
        stopRecording->click();
        auto* name = find<QLineEdit>(window, u"skillNameEditor"_s);
        QTRY_VERIFY2_WITH_TIMEOUT(name->text() == u"合成入库", qPrintable(notice->text()), 12000);
        QVERIFY(!window.findChild<QPlainTextEdit*>(u"skillDocument"_s));
        auto* fields = find<QListWidget>(window, u"skillFields"_s);
        QCOMPARE(fields->count(), 2);
        auto* sections = find<QTabWidget>(window, u"skillEditorSections"_s);
        QCOMPARE(sections->tabText(sections->currentIndex()), u"核对建议"_s);
        auto* suggested = sections->currentWidget();
        const auto verifications = suggested->findChildren<QPushButton*>(QRegularExpression(u"^skillSuggestionJump:verification:"_s));
        QCOMPARE(verifications.size(), 1);
        const auto selections = suggested->findChildren<QPushButton*>(QRegularExpression(u"^skillSuggestionJump:selection:"_s));
        QCOMPARE(selections.size(), 1);
        QVERIFY(!suggested->findChild<QLabel*>(u"skillSuggestionMissingHeading"_s));
        for (const auto* label : suggested->findChildren<QLabel*>()) QVERIFY(!label->text().contains(u"DEMONSTRATION"));
        const auto screenshot = qEnvironmentVariable("LINGXI_SKILL_SUGGESTIONS_SCREENSHOT");
        if (!screenshot.isEmpty()) QVERIFY(window.grab().save(screenshot));
        selections.first()->click();
        QVERIFY(find<QLabel>(window, u"skillVerifySummary"_s)->text().contains(u"已选中"));
        sections->setCurrentWidget(suggested);
        verifications.first()->click();
        QCOMPARE(sections->tabText(sections->currentIndex()), u"操作步骤"_s);
        auto* steps = find<QListWidget>(window, u"skillSteps"_s);
        const auto submitSteps = steps->findItems(u"确认后提交"_s, Qt::MatchContains);
        QCOMPARE(submitSteps.size(), 1);
        QCOMPARE(steps->currentItem(), submitSteps.first());
        QVERIFY(find<QLabel>(window, u"skillVerifySummary"_s)->text().contains(u"纹序针"));
        auto* configureVerify = find<QPushButton>(window, u"skillSetVerify"_s);
        QJsonObject suggestedResult;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = find<QDialog>(window, u"skillConditionDialog"_s);
            suggestedResult = find<QComboBox>(*dialog, u"skillConditionControl"_s)->currentData().toJsonObject();
            dialog->reject();
        });
        configureVerify->click();
        QVERIFY(!suggestedResult.value(u"locator"_s).toObject().isEmpty());
        auto* save = find<QPushButton>(window, u"skillSave"_s);
        QTRY_VERIFY(save->isEnabled());
        save->click();
        QTRY_VERIFY2_WITH_TIMEOUT(notice->text().contains(u"v1"), qPrintable(notice->text()), 8000);
        QCOMPARE(readFixture(fixture, "reset").value(u"outcome"_s).toString(), u"No record"_s);

        auto* instruction = find<QPlainTextEdit>(window, u"skillInstruction"_s);
        auto* run = find<QPushButton>(window, u"skillStartRun"_s);
        auto* status = find<QLabel>(window, u"skillRunStatus"_s);
        instruction->setPlainText(u"使用合成入库；资料锚记=KIT-10"_s);
        QTRY_VERIFY(run->isEnabled());
        run->click();
        auto* review = find<QPushButton>(window, u"skillContinueReview"_s);
        QTRY_VERIFY2_WITH_TIMEOUT(review->isEnabled(), qPrintable(status->text()), 10000);
        QCOMPARE(readFixture(fixture, "read").value(u"batch"_s).toString(), u"KIT-10"_s);
        QCOMPARE(readFixture(fixture, "read").value(u"picks"_s).toInt(), 1);
        const auto missing = window.findChildren<QLineEdit*>(QRegularExpression(u"^skillReviewField:"_s));
        QCOMPARE(missing.size(), 1);
        auto* missingNotes = missing.first();
        const auto notesWidget = missingNotes->objectName();
        missingNotes->setText(u"Stack level two"_s);
        review->click();
        auto* submit = find<QPushButton>(window, u"skillApproveSubmit"_s);
        QTRY_VERIFY2_WITH_TIMEOUT(submit->isEnabled(), qPrintable(status->text()), 12000);
        QStringList observedValues;
        for (const auto* actual : window.findChildren<QLineEdit*>(QRegularExpression(u"^skillReviewField:"_s))) {
            if (actual->isReadOnly()) observedValues.append(actual->text());
        }
        QVERIFY(observedValues.contains(u"KIT-10"_s));
        QCOMPARE(find<QLineEdit>(window, notesWidget)->text(), u"Stack level two"_s);
        QCOMPARE(readFixture(fixture, "read").value(u"outcome"_s).toString(), u"No record"_s);
        submit->click();
        QTRY_VERIFY2_WITH_TIMEOUT(status->text().contains(u"已完成"), qPrintable(status->text()), 12000);
        QCOMPARE(readFixture(fixture, "read").value(u"outcome"_s).toString(), u"KIT-10 | Stack level two | 1"_s);

        auto* tabs = find<QTabWidget>(window, u"skillWorkspace"_s);
        tabs->setCurrentIndex(1);
        sections->setCurrentIndex(0);
        const auto savedSubmits = steps->findItems(u"确认后提交"_s, Qt::MatchContains);
        QCOMPARE(savedSubmits.size(), 1);
        steps->setCurrentItem(savedSubmits.first());
        bool restored = false;
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = find<QDialog>(window, u"skillConditionDialog"_s);
            const auto condition = find<QComboBox>(*dialog, u"skillConditionControl"_s)->currentData().toJsonObject();
            restored = condition == suggestedResult &&
                find<QComboBox>(*dialog, u"skillConditionField"_s)->currentText() == u"纹序针" &&
                find<QComboBox>(*dialog, u"skillConditionMatch"_s)->currentText() == u"包含完整资料值";
            dialog->reject();
        });
        configureVerify->click();
        QVERIFY(restored);
        sections->setCurrentIndex(1);
        const auto fieldsMatching = fields->findItems(u"弧面索"_s, Qt::MatchExactly);
        QCOMPARE(fieldsMatching.size(), 1);
        fields->setCurrentItem(fieldsMatching.first());
        find<QLineEdit>(window, u"skillFieldSource"_s)->setText(u"Other notes"_s);
        QTRY_VERIFY(save->isEnabled());
        save->click();
        QTRY_VERIFY2_WITH_TIMEOUT(notice->text().contains(u"v2"), qPrintable(notice->text()), 8000);
        QCOMPARE(readFixture(fixture, "resetSelected").value(u"outcome"_s).toString(), u"No record"_s);
        tabs->setCurrentIndex(2);
        instruction->setPlainText(u"使用合成入库；纹序针=KIT-11；Other notes=Level four"_s);
        QTRY_VERIFY(run->isEnabled());
        run->click();
        QTRY_VERIFY2_WITH_TIMEOUT(submit->isEnabled(), qPrintable(status->text()), 12000);
        QVERIFY(status->text().contains(u"v2"));
        QCOMPARE(find<QLineEdit>(window, notesWidget)->text(), u"Level four"_s);
        QCOMPARE(readFixture(fixture, "read").value(u"picks"_s).toInt(), 0);
        submit->click();
        QTRY_VERIFY2_WITH_TIMEOUT(status->text().contains(u"已完成"), qPrintable(status->text()), 12000);
        QCOMPARE(readFixture(fixture, "read").value(u"outcome"_s).toString(), u"KIT-11 | Level four | 1"_s);
    }
};

QTEST_MAIN(SkillWindowTest)
#include "skill_window_test.moc"
