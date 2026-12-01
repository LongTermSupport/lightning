#include "app/SettingsManager.h"
#include "matrix/OperationLedger.h"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#ifdef ENABLE_RUST_SDK_BACKEND
#include "matrix/RustSdkMatrixClient.h"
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

QJsonObject roomEditResult(quint64 opId, const QString &roomId,
                           const QString &field, bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"), QStringLiteral("room_edit_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("room_id"), roomId },
        { QStringLiteral("field"), field },
        { QStringLiteral("ok"), ok },
        { QStringLiteral("category"), ok ? QString() : QStringLiteral("forbidden") },
    };
}

QJsonObject roomUpgradeResult(quint64 opId, const QString &roomId, bool ok,
                              const QString &replacementRoomId)
{
    return QJsonObject{
        { QStringLiteral("type"), QStringLiteral("room_upgrade_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("room_id"), roomId },
        { QStringLiteral("ok"), ok },
        { QStringLiteral("replacement_room_id"), replacementRoomId },
        { QStringLiteral("category"), ok ? QString() : QStringLiteral("forbidden") },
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

    void roomPolicyGenericFailureReachesEveryEditField()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::roomEditFinished);
        const QString room = QStringLiteral("!policy:example.org");
        int expected = 0;
        quint64 op = 50;
        for (const QString &field : { QStringLiteral("join_rule"),
                                      QStringLiteral("history_visibility"),
                                      QStringLiteral("guest_access"),
                                      QStringLiteral("directory_visibility") }) {
            QCOMPARE(client.admitOperationForTest(
                         op, matrix::operations::Family::Rooms, field, room),
                     op);
            deliver(client, genericOutcome(op, QStringLiteral("rooms"),
                                           QStringLiteral("failed"),
                                           QStringLiteral("network")));
            QCOMPARE(finished.count(), ++expected);
            QCOMPARE(finished.last().at(0).toULongLong(), op);
            QCOMPARE(finished.last().at(1).toString(), room);
            QCOMPARE(finished.last().at(2).toString(), field);
            QCOMPARE(finished.last().at(3).toBool(), false);
            QCOMPARE(finished.last().at(4).toString(),
                     QStringLiteral("network"));
            ++op;
        }
    }

    void roomPolicyTypedTerminalSuppressesTheLaterGenericOutcome()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::roomEditFinished);
        const QString room = QStringLiteral("!policy:example.org");
        QCOMPARE(client.admitOperationForTest(
                     70, matrix::operations::Family::Rooms,
                     QStringLiteral("join_rule"), room),
                 70ull);
        deliver(client, roomEditResult(70, room, QStringLiteral("join_rule"),
                                       true));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last().at(3).toBool(), true);
        deliver(client, genericOutcome(70, QStringLiteral("rooms"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("timeout")));
        QCOMPARE(finished.count(), 1);
        deliver(client, roomEditResult(70, room, QStringLiteral("join_rule"),
                                       true));
        QCOMPARE(finished.count(), 1);
    }

    void roomPolicyTypedTerminalAfterRetirementIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::roomEditFinished);
        const QString room = QStringLiteral("!policy:example.org");
        QCOMPARE(client.admitOperationForTest(
                     71, matrix::operations::Family::Rooms,
                     QStringLiteral("guest_access"), room),
                 71ull);
        client.retireOperationsForTest();
        deliver(client, roomEditResult(71, room,
                                       QStringLiteral("guest_access"), true));
        QCOMPARE(finished.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 1ull);
    }

    void roomUpgradeGenericPanicReachesTheUpgradeSignal()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::roomUpgradeFinished);
        const QString room = QStringLiteral("!old:example.org");
        QCOMPARE(client.admitOperationForTest(
                     72, matrix::operations::Family::Rooms,
                     QStringLiteral("room_upgrade"), room),
                 72ull);
        deliver(client, genericOutcome(72, QStringLiteral("rooms"),
                                       QStringLiteral("panicked")));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last().at(0).toULongLong(), 72ull);
        QCOMPARE(finished.last().at(1).toString(), room);
        QCOMPARE(finished.last().at(2).toBool(), false);
        QCOMPARE(finished.last().at(3).toString(), QString());
        QCOMPARE(finished.last().at(4).toString(),
                 QStringLiteral("panicked"));
        deliver(client, roomUpgradeResult(72, room, true,
                                          QStringLiteral("!new:example.org")));
        QCOMPARE(finished.count(), 1);
    }

    void roomUpgradeTypedTerminalSettlesOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::roomUpgradeFinished);
        const QString room = QStringLiteral("!old:example.org");
        QCOMPARE(client.admitOperationForTest(
                     73, matrix::operations::Family::Rooms,
                     QStringLiteral("room_upgrade"), room),
                 73ull);
        deliver(client, roomUpgradeResult(73, room, true,
                                          QStringLiteral("!new:example.org")));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last().at(2).toBool(), true);
        QCOMPARE(finished.last().at(3).toString(),
                 QStringLiteral("!new:example.org"));
        deliver(client, roomUpgradeResult(73, room, true,
                                          QStringLiteral("!new:example.org")));
        QCOMPARE(finished.count(), 1);
    }

    void ownedRoomTerminalsStayRejectedAfterTombstoneEviction()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy edited(&client, &MatrixClient::roomEditFinished);
        QSignalSpy upgraded(&client, &MatrixClient::roomUpgradeFinished);
        const QString room = QStringLiteral("!policy:example.org");
        QList<QJsonObject> terminals;
        quint64 op = 80;
        for (const QString &field : { QStringLiteral("join_rule"),
                                      QStringLiteral("history_visibility"),
                                      QStringLiteral("guest_access"),
                                      QStringLiteral("directory_visibility") }) {
            QCOMPARE(client.admitOperationForTest(
                         op, matrix::operations::Family::Rooms, field, room),
                     op);
            terminals.append(roomEditResult(op, room, field, true));
            deliver(client, terminals.last());
            ++op;
        }
        QCOMPARE(client.admitOperationForTest(
                     op, matrix::operations::Family::Rooms,
                     QStringLiteral("room_upgrade"), room),
                 op);
        terminals.append(roomUpgradeResult(
            op, room, true, QStringLiteral("!replacement:example.org")));
        deliver(client, terminals.last());
        QCOMPARE(edited.count(), 4);
        QCOMPARE(upgraded.count(), 1);

        QList<quint64> evictionOps;
        QElapsedTimer admissionBudget;
        admissionBudget.start();
        for (quint64 evictionOp = 1000; ; ++evictionOp) {
            const quint64 admitted = client.admitOperationForTest(
                evictionOp, matrix::operations::Family::Identity,
                QStringLiteral("display_name"));
            if (admitted == 0)
                break;
            QCOMPARE(admitted, evictionOp);
            evictionOps.append(evictionOp);
            QVERIFY2(admissionBudget.elapsed() < 10000,
                     "the operation ledger did not reach its admission bound");
        }
        QVERIFY(!evictionOps.isEmpty());
        for (quint64 evictionOp : evictionOps)
            deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                        evictionOp, true));
        for (const QJsonObject &terminal : terminals)
            deliver(client, terminal);
        QCOMPARE(edited.count(), 4);
        QCOMPARE(upgraded.count(), 1);
    }

    void anUnownedRoomEditTerminalStillReachesTheLegacyHandler()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy finished(&client, &MatrixClient::roomEditFinished);
        const QString room = QStringLiteral("!legacy:example.org");
        deliver(client, roomEditResult(74, room, QStringLiteral("topic"),
                                       true));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last().at(0).toULongLong(), 74ull);
        QCOMPARE(finished.last().at(2).toString(), QStringLiteral("topic"));
    }
#endif
};

QTEST_MAIN(OperationLedgerTest)
#include "OperationLedgerTest.moc"
