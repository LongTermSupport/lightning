#include "app/SettingsManager.h"
#include "matrix/OperationLedger.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#ifdef ENABLE_RUST_SDK_BACKEND
#include "matrix/RustSdkMatrixClient.h"
#include "matrix_rust.h"
#endif

namespace {

QJsonObject typedResult(const QString &type, quint64 opId, bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"), type },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("ok"), ok },
    };
}

QJsonObject genericOutcome(quint64 opId, const QString &family,
                           const QString &outcome,
                           const QString &category = QString())
{
    QJsonObject event{
        { QStringLiteral("type"), QStringLiteral("op_outcome") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("family"), family },
        { QStringLiteral("outcome"), outcome },
    };
    if (!category.isEmpty())
        event.insert(QStringLiteral("category"), category);
    return event;
}

QJsonObject callSendResult(quint64 opId, bool ok, const QString &category,
                           const QString &callId, const QString &eventId)
{
    return QJsonObject{
        { QStringLiteral("type"), QStringLiteral("call_send_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("ok"), ok },
        { QStringLiteral("category"), category },
        { QStringLiteral("call_id"), callId },
        { QStringLiteral("event_id"), eventId },
    };
}

QJsonObject callTurnServersResult(quint64 opId, bool ok,
                                  const QString &category,
                                  const QString &username,
                                  const QString &password,
                                  const QStringList &uris, qint64 ttlSeconds)
{
    QJsonArray rows;
    for (const QString &uri : uris)
        rows.append(uri);
    return QJsonObject{
        { QStringLiteral("type"), QStringLiteral("call_turn_servers") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("ok"), ok },
        { QStringLiteral("category"), category },
        { QStringLiteral("username"), username },
        { QStringLiteral("password"), password },
        { QStringLiteral("uris"), rows },
        { QStringLiteral("ttl_seconds"), static_cast<double>(ttlSeconds) },
    };
}

} // namespace

class OperationLedgerTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_DATA_HOME", m_home.path().toUtf8() + "/data");
        qputenv("XDG_CONFIG_HOME", m_home.path().toUtf8() + "/config");
        qputenv("HOME", m_home.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("operation-ledger-test"));
    }

    void init()
    {
        QSettings settings;
        settings.clear();
        settings.sync();
    }

    void tombstonesStayBoundedAndSuppressOnlyTrackedIds()
    {
        matrix::operations::OperationLedger ledger(2);
        for (quint64 op = 1; op <= 4; ++op) {
            QCOMPARE(ledger.begin(op, 1, matrix::operations::Family::Generic),
                     matrix::operations::Admission::Accepted);
            QVERIFY(ledger.accept(op));
            QCOMPARE(ledger.settle(op, 1, matrix::operations::Family::Generic,
                                   matrix::operations::Outcome::Succeeded)
                         .verdict,
                     matrix::operations::Settlement::Won);
        }
        QVERIFY2(ledger.tombstones() <= ledger.capacity(),
                 "the tombstone set must stay within its bound");
        QCOMPARE(ledger.settle(4, 1, matrix::operations::Family::Generic,
                               matrix::operations::Outcome::Succeeded)
                     .verdict,
                 matrix::operations::Settlement::Duplicate);
        QCOMPARE(ledger.settle(1, 1, matrix::operations::Family::Generic,
                               matrix::operations::Outcome::Succeeded)
                     .verdict,
                 matrix::operations::Settlement::Unknown);
    }

#ifdef ENABLE_RUST_SDK_BACKEND
private:
    void deliver(RustSdkMatrixClient &client, const QJsonObject &event)
    {
        const QByteArray raw =
            QJsonDocument(event).toJson(QJsonDocument::Compact);
        client.drainEventsForTest({ raw });
    }

private Q_SLOTS:
    void synchronousRefusalIsQueuedAfterReturnAndLateTerminalIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);

        client.setOwnDisplayName(QStringLiteral("New name"), 41);
        QCOMPARE(changed.count(), 0);
        QTRY_COMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toULongLong(), 41ull);
        QCOMPARE(changed.at(0).at(1).toBool(), false);

        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    41, true));
        QTest::qWait(10);
        QCOMPARE(changed.count(), 1);
    }

    void tentativeTerminalIsRejectedUntilTheCallerOwnsTheOperation()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.beginOperationTentativeForTest(
                     42, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 42ull);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    42, true));
        QCOMPARE(changed.count(), 0);

        client.acceptOperationForTest(42);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    42, true));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toULongLong(), 42ull);
        QCOMPARE(changed.at(0).at(1).toBool(), true);
    }

    void queuedTerminalDeliversOneFamilyCompletion()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     43, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 43ull);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    43, true));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toULongLong(), 43ull);
        QCOMPARE(changed.at(0).at(1).toBool(), true);
    }

    void duplicateTypedAndGenericEventsSettleOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);

        QCOMPARE(client.admitOperationForTest(
                     44, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 44ull);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    44, true));
        QCOMPARE(changed.count(), 1);
        deliver(client, genericOutcome(44, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(changed.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     45, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 45ull);
        deliver(client, genericOutcome(45, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("timeout")));
        QCOMPARE(changed.count(), 2);
        QCOMPARE(changed.at(1).at(0).toULongLong(), 45ull);
        QCOMPARE(changed.at(1).at(1).toBool(), false);
        QCOMPARE(changed.at(1).at(2).toString(), QStringLiteral("timeout"));
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    45, true));
        QCOMPARE(changed.count(), 2);
    }

    void lateSuccessAfterIndeterminateSettlesOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     46, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 46ull);
        QVERIFY(client.markOperationIndeterminateForTest(46));
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    46, true));
        QCOMPARE(changed.count(), 1);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    46, false));
        QCOMPARE(changed.count(), 1);
    }

    void callSendSuccessSettlesOneTypedCompletion()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     60, matrix::operations::Family::Calls,
                     QStringLiteral("invite"), QStringLiteral("!room:example.org")),
                 60ull);
        QSignalSpy finished(&client, &MatrixClient::callSendFinished);
        deliver(client, callSendResult(60, true, QString(),
                                       QStringLiteral("call-1"),
                                       QStringLiteral("$event")));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toULongLong(), 60ull);
        QCOMPARE(finished.at(0).at(1).toBool(), true);
        QCOMPARE(finished.at(0).at(3).toString(), QStringLiteral("call-1"));
        QCOMPARE(finished.at(0).at(4).toString(), QStringLiteral("$event"));

        deliver(client, callSendResult(60, true, QString(),
                                       QStringLiteral("call-1"),
                                       QStringLiteral("$event")));
        QCOMPARE(finished.count(), 1);
    }

    void callSendFailureKeepsItsCategoryAndDropsALateGenericOutcome()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     61, matrix::operations::Family::Calls,
                     QStringLiteral("answer"), QStringLiteral("!room:example.org")),
                 61ull);
        QSignalSpy finished(&client, &MatrixClient::callSendFinished);
        deliver(client, callSendResult(61, false, QStringLiteral("network"),
                                       QStringLiteral("call-1"), QString()));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(1).toBool(), false);
        QCOMPARE(finished.at(0).at(2).toString(), QStringLiteral("network"));

        deliver(client, genericOutcome(61, QStringLiteral("calls"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(finished.count(), 1);
    }

    void lateCallSendResultAfterRetirementIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     62, matrix::operations::Family::Calls,
                     QStringLiteral("negotiate"),
                     QStringLiteral("!room:example.org")),
                 62ull);
        QSignalSpy finished(&client, &MatrixClient::callSendFinished);
        client.retireOperationsForTest();
        deliver(client, callSendResult(62, true, QString(),
                                       QStringLiteral("call-1"),
                                       QStringLiteral("$event")));
        QCOMPARE(finished.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 1ull);
    }

    void callSendPanicOutcomeReachesTheCallControllerOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     63, matrix::operations::Family::Calls,
                     QStringLiteral("reject"), QStringLiteral("!room:example.org")),
                 63ull);
        QSignalSpy finished(&client, &MatrixClient::callSendFinished);
        deliver(client, genericOutcome(63, QStringLiteral("calls"),
                                       QStringLiteral("panicked")));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toULongLong(), 63ull);
        QCOMPARE(finished.at(0).at(1).toBool(), false);
        QCOMPARE(finished.at(0).at(2).toString(), QStringLiteral("panicked"));

        deliver(client, genericOutcome(63, QStringLiteral("calls"),
                                       QStringLiteral("panicked")));
        QCOMPARE(finished.count(), 1);
    }

    void unadmittedCallSendResultIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::callSendFinished);
        deliver(client, callSendResult(64, true, QString(),
                                       QStringLiteral("call-1"),
                                       QStringLiteral("$event")));
        QCOMPARE(finished.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().unknown, 1ull);
    }

    void turnServerTypedTerminalSettlesOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     65, matrix::operations::Family::Calls,
                     QStringLiteral("turn_servers")),
                 65ull);
        QSignalSpy turn(&client, &MatrixClient::callTurnServersReceived);
        QSignalSpy send(&client, &MatrixClient::callSendFinished);
        const QJsonObject succeeded = callTurnServersResult(
            65, true, QString(), QStringLiteral("user"),
            QStringLiteral("secret"), { QStringLiteral("turn:example.org") },
            3600);
        deliver(client, succeeded);
        QCOMPARE(turn.count(), 1);
        QCOMPARE(turn.at(0).at(0).toULongLong(), 65ull);
        QCOMPARE(turn.at(0).at(1).toBool(), true);
        QCOMPARE(turn.at(0).at(2).toString(), QStringLiteral("user"));
        QCOMPARE(turn.at(0).at(3).toString(), QStringLiteral("secret"));
        QCOMPARE(turn.at(0).at(4).toStringList(),
                 QStringList{ QStringLiteral("turn:example.org") });
        QCOMPARE(turn.at(0).at(5).toLongLong(), qint64(3600));
        QCOMPARE(send.count(), 0);

        deliver(client, succeeded);
        QCOMPARE(turn.count(), 1);
    }

    void turnServerFailureSettlesOnceAndDropsALateGenericOutcome()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     66, matrix::operations::Family::Calls,
                     QStringLiteral("turn_servers")),
                 66ull);
        QSignalSpy turn(&client, &MatrixClient::callTurnServersReceived);
        const QJsonObject failed = callTurnServersResult(
            66, false, QStringLiteral("network"), QString(), QString(),
            {}, 0);
        deliver(client, failed);
        QCOMPARE(turn.count(), 1);
        QCOMPARE(turn.at(0).at(1).toBool(), false);
        QCOMPARE(turn.at(0).at(6).toString(), QStringLiteral("network"));

        deliver(client, failed);
        QCOMPARE(turn.count(), 1);
        deliver(client, genericOutcome(66, QStringLiteral("calls"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(turn.count(), 1);
    }

    void turnServerGenericPanicReachesTheCallControllerOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     67, matrix::operations::Family::Calls,
                     QStringLiteral("turn_servers")),
                 67ull);
        QSignalSpy turn(&client, &MatrixClient::callTurnServersReceived);
        QSignalSpy send(&client, &MatrixClient::callSendFinished);
        deliver(client, genericOutcome(67, QStringLiteral("calls"),
                                       QStringLiteral("panicked")));
        QCOMPARE(turn.count(), 1);
        QCOMPARE(turn.at(0).at(0).toULongLong(), 67ull);
        QCOMPARE(turn.at(0).at(1).toBool(), false);
        QCOMPARE(turn.at(0).at(6).toString(), QStringLiteral("panicked"));
        QCOMPARE(send.count(), 0);

        deliver(client, genericOutcome(67, QStringLiteral("calls"),
                                       QStringLiteral("panicked")));
        QCOMPARE(turn.count(), 1);
    }

    void lateTurnServerResultAfterRetirementIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     68, matrix::operations::Family::Calls,
                     QStringLiteral("turn_servers")),
                 68ull);
        QSignalSpy turn(&client, &MatrixClient::callTurnServersReceived);
        client.retireOperationsForTest();
        deliver(client, callTurnServersResult(
                           68, true, QString(), QStringLiteral("user"),
                           QStringLiteral("secret"),
                           { QStringLiteral("turn:example.org") }, 3600));
        QCOMPARE(turn.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 1ull);
    }

    void refusedCallWrappersDropTheirLateTypedTerminal()
    {
        QTemporaryDir store;
        QVERIFY(store.isValid());
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        client.m_rustHandle =
            mx_rust_create(store.path().toUtf8().constData());
        QVERIFY(client.m_rustHandle);
        const auto cleanup = qScopeGuard([&] {
            mx_rust_destroy(client.m_rustHandle);
            client.m_rustHandle = nullptr;
        });
        QSignalSpy finished(&client, &MatrixClient::callSendFinished);
        QSignalSpy turn(&client, &MatrixClient::callTurnServersReceived);

        quint64 before = client.m_opCounter;
        QCOMPARE(client.callHangup(QStringLiteral("!room:example.org"),
                                   QStringLiteral("call-1"),
                                   QStringLiteral("party-1"),
                                   QStringLiteral("user_hangup")),
                 0ull);
        quint64 opId = before + 1;
        QCOMPARE(client.m_opCounter, opId);
        deliver(client, callSendResult(opId, false,
                                       QStringLiteral("unavailable"),
                                       QStringLiteral("call-1"), QString()));

        before = client.m_opCounter;
        QCOMPARE(client.callSelectAnswer(
                     QStringLiteral("!room:example.org"),
                     QStringLiteral("call-1"), QStringLiteral("party-1"),
                     QStringLiteral("party-2")),
                 0ull);
        opId = before + 1;
        QCOMPARE(client.m_opCounter, opId);
        deliver(client, callSendResult(opId, false,
                                       QStringLiteral("unavailable"),
                                       QStringLiteral("call-1"), QString()));

        before = client.m_opCounter;
        QCOMPARE(client.callRtcDecline(
                     QStringLiteral("!room:example.org"),
                     QStringLiteral("$event:example.org")),
                 0ull);
        opId = before + 1;
        QCOMPARE(client.m_opCounter, opId);
        deliver(client, callSendResult(opId, false,
                                       QStringLiteral("unavailable"),
                                       QStringLiteral("call-1"), QString()));

        QVariantMap candidate;
        candidate.insert(QStringLiteral("candidate"),
                         QStringLiteral("candidate:1 1 udp 1 127.0.0.1 1 typ host"));
        before = client.m_opCounter;
        QCOMPARE(client.callCandidates(
                     QStringLiteral("!room:example.org"),
                     QStringLiteral("call-1"), QStringLiteral("party-1"),
                     { candidate }),
                 0ull);
        opId = before + 1;
        QCOMPARE(client.m_opCounter, opId);
        deliver(client, callSendResult(opId, false,
                                       QStringLiteral("unavailable"),
                                       QStringLiteral("call-1"), QString()));

        before = client.m_opCounter;
        QCOMPARE(client.requestCallTurnServers(), 0ull);
        opId = before + 1;
        QCOMPARE(client.m_opCounter, opId);
        deliver(client, callTurnServersResult(
                           opId, false, QStringLiteral("unavailable"),
                           QString(), QString(), {}, 0));

        QCOMPARE(finished.count(), 0);
        QCOMPARE(turn.count(), 0);
    }

    void retirementDropsPendingOwnershipAndRejectsLaterTerminals()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     47, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 47ull);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        client.retireOperationsForTest();
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    47, true));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 1ull);
        QCOMPARE(client.admitOperationForTest(
                     48, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 0ull);
    }

    void opIdReusedInANewBridgeIsAcceptedAgain()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        QCOMPARE(client.admitOperationForTest(
                     49, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 49ull);
        deliver(client, genericOutcome(49, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(changed.count(), 1);

        client.retireOperationsBridgeForTest();
        QCOMPARE(client.admitOperationForTest(
                     49, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 49ull);
        deliver(client, genericOutcome(49, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(changed.count(), 2);
    }
#endif
};

QTEST_MAIN(OperationLedgerTest)
#include "OperationLedgerTest.moc"
