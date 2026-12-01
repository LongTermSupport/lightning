#include "app/SettingsManager.h"
#include "matrix/OperationLedger.h"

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

QJsonObject spaceChildResult(quint64 opId, const QString &spaceId,
                             const QString &roomId, bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"), QStringLiteral("space_child_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("space_id"), spaceId },
        { QStringLiteral("room_id"), roomId },
        { QStringLiteral("ok"), ok },
    };
}

QJsonObject spaceChildOrderResult(quint64 opId, const QString &spaceId, bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"),
          QStringLiteral("space_child_order_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("space_id"), spaceId },
        { QStringLiteral("ok"), ok },
    };
}

QJsonObject spaceChildSuggestedResult(quint64 opId, const QString &spaceId,
                                     const QString &roomId, bool suggested,
                                     bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"),
          QStringLiteral("space_child_suggested_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("space_id"), spaceId },
        { QStringLiteral("room_id"), roomId },
        { QStringLiteral("suggested"), suggested },
        { QStringLiteral("ok"), ok },
    };
}

QJsonObject spaceChildRemovedResult(quint64 opId, const QString &spaceId,
                                    const QString &roomId, bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"),
          QStringLiteral("space_child_removed_result") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("space_id"), spaceId },
        { QStringLiteral("room_id"), roomId },
        { QStringLiteral("ok"), ok },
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

    void refusedRoomPolicyStartsDropTheirLateTerminals()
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
        client.handleRustEventForTest(QJsonObject{});

        const QString room = QStringLiteral("!room:example.org");
        const QString space = QStringLiteral("!space:example.org");
        QSignalSpy edit(&client, &MatrixClient::roomEditFinished);
        QSignalSpy add(&client, &MatrixClient::spaceChildFinished);
        QSignalSpy order(&client, &MatrixClient::spaceChildOrderFinished);
        QSignalSpy suggested(&client,
                             &MatrixClient::spaceChildSuggestedFinished);
        QSignalSpy remove(&client,
                          &MatrixClient::spaceChildRemoveFinished);

        quint64 op = client.m_opCounter + 1;
        QCOMPARE(client.setRoomAltAliases(
                     room, { QStringLiteral("#alt:example.org") }),
                 0ull);
        QCOMPARE(client.m_opCounter, op);
        deliver(client, roomEditResult(op, room,
                                       QStringLiteral("alt_aliases"), true));

        op = client.m_opCounter + 1;
        QCOMPARE(client.setRoomCanonicalAlias(
                     room, QStringLiteral("#canonical:example.org")),
                 0ull);
        QCOMPARE(client.m_opCounter, op);
        deliver(client, roomEditResult(op, room,
                                       QStringLiteral("canonical_alias"),
                                       true));

        op = client.m_opCounter + 1;
        QCOMPARE(client.addRoomToSpace(space, room), 0ull);
        QCOMPARE(client.m_opCounter, op);
        deliver(client, spaceChildResult(op, space, room, true));

        op = client.m_opCounter + 1;
        QCOMPARE(client.setSpaceChildOrder(space, { room }), 0ull);
        QCOMPARE(client.m_opCounter, op);
        deliver(client, spaceChildOrderResult(op, space, true));

        op = client.m_opCounter + 1;
        QCOMPARE(client.setSpaceChildSuggested(space, room, true), 0ull);
        QCOMPARE(client.m_opCounter, op);
        deliver(client, spaceChildSuggestedResult(op, space, room, true, true));

        op = client.m_opCounter + 1;
        QCOMPARE(client.removeRoomFromSpace(space, room), 0ull);
        QCOMPARE(client.m_opCounter, op);
        deliver(client, spaceChildRemovedResult(op, space, room, true));

        QCOMPARE(edit.count(), 0);
        QCOMPARE(add.count(), 0);
        QCOMPARE(order.count(), 0);
        QCOMPARE(suggested.count(), 0);
        QCOMPARE(remove.count(), 0);
    }

    void roomPolicyTypedTerminalsSettleOncePerFamily()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        const QString room = QStringLiteral("!room:example.org");
        const QString space = QStringLiteral("!space:example.org");
        QSignalSpy edit(&client, &MatrixClient::roomEditFinished);
        QSignalSpy add(&client, &MatrixClient::spaceChildFinished);
        QSignalSpy order(&client, &MatrixClient::spaceChildOrderFinished);
        QSignalSpy suggested(&client,
                             &MatrixClient::spaceChildSuggestedFinished);

        QCOMPARE(client.admitOperationForTest(
                     80, matrix::operations::Family::Rooms,
                     QStringLiteral("alt_aliases"), room),
                 80ull);
        deliver(client, roomEditResult(80, room,
                                       QStringLiteral("alt_aliases"), false));
        QCOMPARE(edit.count(), 1);
        QCOMPARE(edit.last().at(2).toString(), QStringLiteral("alt_aliases"));
        QCOMPARE(edit.last().at(3).toBool(), false);
        deliver(client, roomEditResult(80, room,
                                       QStringLiteral("alt_aliases"), false));
        QCOMPARE(edit.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     81, matrix::operations::Family::Rooms,
                     QStringLiteral("space_child"), space),
                 81ull);
        deliver(client, spaceChildResult(81, space, room, true));
        QCOMPARE(add.count(), 1);
        QCOMPARE(add.last().at(0).toULongLong(), 81ull);
        QCOMPARE(add.last().at(1).toString(), space);
        QCOMPARE(add.last().at(2).toString(), room);
        QCOMPARE(add.last().at(3).toBool(), true);
        deliver(client, spaceChildResult(81, space, room, true));
        QCOMPARE(add.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     82, matrix::operations::Family::Rooms,
                     QStringLiteral("space_child_order"), space),
                 82ull);
        deliver(client, spaceChildOrderResult(82, space, false));
        QCOMPARE(order.count(), 1);
        QCOMPARE(order.last().at(0).toULongLong(), 82ull);
        QCOMPARE(order.last().at(1).toString(), space);
        QCOMPARE(order.last().at(2).toBool(), false);
        deliver(client, spaceChildOrderResult(82, space, false));
        QCOMPARE(order.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     83, matrix::operations::Family::Rooms,
                     QStringLiteral("space_child_suggested"), space),
                 83ull);
        deliver(client,
                spaceChildSuggestedResult(83, space, room, true, false));
        QCOMPARE(suggested.count(), 1);
        QCOMPARE(suggested.last().at(0).toULongLong(), 83ull);
        QCOMPARE(suggested.last().at(1).toString(), space);
        QCOMPARE(suggested.last().at(2).toString(), room);
        QCOMPARE(suggested.last().at(3).toBool(), true);
        QCOMPARE(suggested.last().at(4).toBool(), false);
        deliver(client,
                spaceChildSuggestedResult(83, space, room, true, false));
        QCOMPARE(suggested.count(), 1);
    }

    void retiredRoomPolicyTerminalsAreDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        const QString room = QStringLiteral("!room:example.org");
        const QString space = QStringLiteral("!space:example.org");
        QSignalSpy edit(&client, &MatrixClient::roomEditFinished);
        QSignalSpy add(&client, &MatrixClient::spaceChildFinished);
        QSignalSpy order(&client, &MatrixClient::spaceChildOrderFinished);
        QSignalSpy suggested(&client,
                             &MatrixClient::spaceChildSuggestedFinished);
        QSignalSpy remove(&client,
                          &MatrixClient::spaceChildRemoveFinished);
        for (quint64 op = 90; op <= 95; ++op) {
            const QString kind = op == 90 ? QStringLiteral("alt_aliases")
                : op == 91 ? QStringLiteral("canonical_alias")
                : op == 92 ? QStringLiteral("space_child")
                : op == 93 ? QStringLiteral("space_child_order")
                : op == 94 ? QStringLiteral("space_child_suggested")
                           : QStringLiteral("space_child_removed");
            QCOMPARE(client.admitOperationForTest(
                         op, matrix::operations::Family::Rooms, kind, space),
                     op);
        }
        client.retireOperationsForTest();
        deliver(client, roomEditResult(90, room,
                                       QStringLiteral("alt_aliases"), true));
        deliver(client, roomEditResult(91, room,
                                       QStringLiteral("canonical_alias"),
                                       true));
        deliver(client, spaceChildResult(92, space, room, true));
        deliver(client, spaceChildOrderResult(93, space, true));
        deliver(client, spaceChildSuggestedResult(94, space, room, true, true));
        deliver(client, spaceChildRemovedResult(95, space, room, true));
        QCOMPARE(edit.count(), 0);
        QCOMPARE(add.count(), 0);
        QCOMPARE(order.count(), 0);
        QCOMPARE(suggested.count(), 0);
        QCOMPARE(remove.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 6ull);
    }

    void roomPolicyGenericFailureReachesAliasesAndOrder()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        const QString room = QStringLiteral("!room:example.org");
        const QString space = QStringLiteral("!space:example.org");
        QSignalSpy edit(&client, &MatrixClient::roomEditFinished);
        QSignalSpy order(&client, &MatrixClient::spaceChildOrderFinished);

        QCOMPARE(client.admitOperationForTest(
                     100, matrix::operations::Family::Rooms,
                     QStringLiteral("alt_aliases"), room),
                 100ull);
        deliver(client, genericOutcome(100, QStringLiteral("rooms"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(edit.count(), 1);
        QCOMPARE(edit.last().at(1).toString(), room);
        QCOMPARE(edit.last().at(2).toString(), QStringLiteral("alt_aliases"));
        QCOMPARE(edit.last().at(3).toBool(), false);
        QCOMPARE(edit.last().at(4).toString(), QStringLiteral("network"));

        QCOMPARE(client.admitOperationForTest(
                     101, matrix::operations::Family::Rooms,
                     QStringLiteral("canonical_alias"), room),
                 101ull);
        deliver(client, genericOutcome(101, QStringLiteral("rooms"),
                                       QStringLiteral("cancelled")));
        QCOMPARE(edit.count(), 2);
        QCOMPARE(edit.last().at(2).toString(),
                 QStringLiteral("canonical_alias"));
        QCOMPARE(edit.last().at(4).toString(),
                 QStringLiteral("cancelled"));

        QCOMPARE(client.admitOperationForTest(
                     102, matrix::operations::Family::Rooms,
                     QStringLiteral("space_child_order"), space),
                 102ull);
        deliver(client, genericOutcome(102, QStringLiteral("rooms"),
                                       QStringLiteral("panicked")));
        QCOMPARE(order.count(), 1);
        QCOMPARE(order.last().at(0).toULongLong(), 102ull);
        QCOMPARE(order.last().at(1).toString(), space);
        QCOMPARE(order.last().at(2).toBool(), false);
    }

    void spaceChildGenericFailureKeepsItsPayload()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        client.handleRustEventForTest(QJsonObject{});
        const QString room = QStringLiteral("!room:example.org");
        const QString space = QStringLiteral("!space:example.org");
        const quint64 generation = client.m_lifecycle.activeGeneration();
        QSignalSpy add(&client, &MatrixClient::spaceChildFinished);
        QSignalSpy suggested(&client,
                             &MatrixClient::spaceChildSuggestedFinished);

        QCOMPARE(client.m_operations.begin(
                     110, generation, matrix::operations::Family::Rooms,
                     { QStringLiteral("space_child"), space, room }),
                 matrix::operations::Admission::Accepted);
        QVERIFY(client.m_operations.accept(110));
        deliver(client, genericOutcome(110, QStringLiteral("rooms"),
                                       QStringLiteral("panicked")));
        QCOMPARE(add.count(), 1);
        QCOMPARE(add.last().at(0).toULongLong(), 110ull);
        QCOMPARE(add.last().at(1).toString(), space);
        QCOMPARE(add.last().at(2).toString(), room);
        QCOMPARE(add.last().at(3).toBool(), false);

        QCOMPARE(client.m_operations.begin(
                     111, generation, matrix::operations::Family::Rooms,
                     { QStringLiteral("space_child_suggested"), space, room, 1 }),
                 matrix::operations::Admission::Accepted);
        QVERIFY(client.m_operations.accept(111));
        deliver(client, genericOutcome(111, QStringLiteral("rooms"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(suggested.count(), 1);
        QCOMPARE(suggested.last().at(0).toULongLong(), 111ull);
        QCOMPARE(suggested.last().at(1).toString(), space);
        QCOMPARE(suggested.last().at(2).toString(), room);
        QCOMPARE(suggested.last().at(3).toBool(), true);
        QCOMPARE(suggested.last().at(4).toBool(), false);
    }

    void spaceChildRemovalTypedTerminalSettlesOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        client.handleRustEventForTest(QJsonObject{});
        const QString room = QStringLiteral("!child:example.org");
        const QString space = QStringLiteral("!space:example.org");
        const quint64 generation = client.m_lifecycle.activeGeneration();
        QSignalSpy remove(&client, &MatrixClient::spaceChildRemoveFinished);

        QCOMPARE(client.m_operations.begin(
                     120, generation, matrix::operations::Family::Rooms,
                     { QStringLiteral("space_child_removed"), space, room }),
                 matrix::operations::Admission::Accepted);
        QVERIFY(client.m_operations.accept(120));
        deliver(client, spaceChildRemovedResult(120, space, room, true));
        QCOMPARE(remove.count(), 1);
        QCOMPARE(remove.last().at(0).toULongLong(), 120ull);
        QCOMPARE(remove.last().at(1).toString(), space);
        QCOMPARE(remove.last().at(2).toString(), room);
        QCOMPARE(remove.last().at(3).toBool(), true);
        deliver(client, spaceChildRemovedResult(120, space, room, false));
        QCOMPARE(remove.count(), 1);
        deliver(client, genericOutcome(120, QStringLiteral("rooms"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(remove.count(), 1);
    }

    void spaceChildRemovalGenericFailureKeepsItsPayload()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        client.handleRustEventForTest(QJsonObject{});
        const QString room = QStringLiteral("!child:example.org");
        const QString space = QStringLiteral("!space:example.org");
        const quint64 generation = client.m_lifecycle.activeGeneration();
        QSignalSpy remove(&client, &MatrixClient::spaceChildRemoveFinished);

        QCOMPARE(client.m_operations.begin(
                     121, generation, matrix::operations::Family::Rooms,
                     { QStringLiteral("space_child_removed"), space, room }),
                 matrix::operations::Admission::Accepted);
        QVERIFY(client.m_operations.accept(121));
        deliver(client, genericOutcome(121, QStringLiteral("rooms"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(remove.count(), 1);
        QCOMPARE(remove.last().at(0).toULongLong(), 121ull);
        QCOMPARE(remove.last().at(1).toString(), space);
        QCOMPARE(remove.last().at(2).toString(), room);
        QCOMPARE(remove.last().at(3).toBool(), false);
        deliver(client, spaceChildRemovedResult(121, space, room, true));
        QCOMPARE(remove.count(), 1);
    }

    void anUnownedSpaceChildRemovalTerminalIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy remove(&client, &MatrixClient::spaceChildRemoveFinished);
        const QString room = QStringLiteral("!child:example.org");
        const QString space = QStringLiteral("!space:example.org");
        deliver(client, spaceChildRemovedResult(122, space, room, true));
        QCOMPARE(remove.count(), 0);
    }

    void anEvictedSpaceChildRemovalTerminalIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        client.handleRustEventForTest(QJsonObject{});
        const QString room = QStringLiteral("!child:example.org");
        const QString space = QStringLiteral("!space:example.org");
        const quint64 generation = client.m_lifecycle.activeGeneration();
        QSignalSpy remove(&client, &MatrixClient::spaceChildRemoveFinished);
        QCOMPARE(client.m_operations.begin(
                     123, generation, matrix::operations::Family::Rooms,
                     { QStringLiteral("space_child_removed"), space, room }),
                 matrix::operations::Admission::Accepted);
        QVERIFY(client.m_operations.accept(123));
        deliver(client, spaceChildRemovedResult(123, space, room, true));
        QCOMPARE(remove.count(), 1);

        for (int i = 0; i < client.m_operations.capacity(); ++i) {
            const quint64 op = 124 + static_cast<quint64>(i);
            QCOMPARE(client.m_operations.begin(
                         op, generation, matrix::operations::Family::Rooms),
                     matrix::operations::Admission::Accepted);
            QVERIFY(client.m_operations.accept(op));
            QCOMPARE(client.m_operations.settle(
                         op, generation, matrix::operations::Family::Rooms,
                         matrix::operations::Outcome::Succeeded).verdict,
                     matrix::operations::Settlement::Won);
        }
        deliver(client, spaceChildRemovedResult(123, space, room, true));
        QCOMPARE(remove.count(), 1);
    }
#endif
};

QTEST_MAIN(OperationLedgerTest)
#include "OperationLedgerTest.moc"
