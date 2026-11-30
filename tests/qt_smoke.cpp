#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTest>
#include <QWidget>

class QtSmoke final : public QObject {
    Q_OBJECT

private slots:
    void widgetsAndSqlite() {
        QWidget window;
        window.setWindowTitle(QStringLiteral("灵犀报表"));
        QCOMPARE(window.windowTitle(), QStringLiteral("灵犀报表"));

        const QString connection = QStringLiteral("lingxi-qt-smoke");
        {
            auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
            database.setDatabaseName(QStringLiteral(":memory:"));
            QVERIFY2(database.open(), qPrintable(database.lastError().text()));
            QSqlQuery query(database);
            QVERIFY2(query.exec(QStringLiteral("CREATE TABLE reports(region TEXT, count INTEGER)")),
                     qPrintable(query.lastError().text()));
            QVERIFY(query.prepare(QStringLiteral("INSERT INTO reports VALUES (?, ?)")));
            query.addBindValue(QStringLiteral("华南"));
            query.addBindValue(7);
            QVERIFY2(query.exec(), qPrintable(query.lastError().text()));
            QVERIFY(query.exec(QStringLiteral("SELECT region, count FROM reports")));
            QVERIFY(query.next());
            QCOMPARE(query.value(0).toString(), QStringLiteral("华南"));
            QCOMPARE(query.value(1).toInt(), 7);
            QVERIFY(!query.next());
        }
        QSqlDatabase::removeDatabase(connection);
    }

    void adapterUsesIndependentProcess() {
        QProcess adapter;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.remove(QStringLiteral("DEEPSEEK_API_KEY"));
        adapter.setProcessEnvironment(environment);
        adapter.setProgram(QString::fromUtf8(LINGXI_PYTHON_EXECUTABLE));
        adapter.setArguments({QStringLiteral("-m"), QStringLiteral("ai.suggest_draft")});
        adapter.start();
        QVERIFY2(adapter.waitForStarted(5000), qPrintable(adapter.errorString()));

        const auto request = QByteArrayLiteral(
            "{\"schemaVersion\":1,\"requestId\":\"qt-smoke\",\"command\":\"suggestDraft\","
            "\"steps\":[{\"stepId\":\"query\",\"role\":\"query\",\"observed\":true}]}\n");
        QCOMPARE(adapter.write(request), request.size());
        adapter.closeWriteChannel();
        QVERIFY2(adapter.waitForFinished(5000), qPrintable(adapter.errorString()));
        QCOMPARE(adapter.exitCode(), 0);
        QCOMPARE(adapter.readAllStandardError(), QByteArray());

        const auto response = QJsonDocument::fromJson(adapter.readAllStandardOutput()).object();
        QCOMPARE(response.value(QStringLiteral("schemaVersion")).toInt(), 1);
        QCOMPARE(response.value(QStringLiteral("requestId")).toString(), QStringLiteral("qt-smoke"));
        QCOMPARE(response.value(QStringLiteral("event")).toString(), QStringLiteral("suggestDraftError"));
        QCOMPARE(response.value(QStringLiteral("code")).toString(), QStringLiteral("apiKeyMissing"));
    }
};

QTEST_MAIN(QtSmoke)

#include "qt_smoke.moc"
