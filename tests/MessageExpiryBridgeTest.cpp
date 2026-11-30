#include "matrix/RustSdkMatrixClient.h"

#include "app/SettingsManager.h"
#include "matrix/MockMatrixClient.h"

#include <QCoreApplication>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>

namespace {

const QString kRoom = QStringLiteral("!expiry-bridge:example.org");
const QString kEvent = QStringLiteral("$expiry-bridge:example.org");
const QString kRoot = QStringLiteral("$expiry-root:example.org");

QJsonObject scheduledResult(quint64 opId, bool ok, const QString &category,
                            qint64 retryAfterMs = -1)
{
    QJsonObject payload{
        { QStringLiteral("type"), QStringLiteral("scheduled_redaction_finished") },
        { QStringLiteral("op_id"), double(opId) },
        { QStringLiteral("room_id"), kRoom },
        { QStringLiteral("event_id"), kEvent },
        { QStringLiteral("ok"), ok },
        { QStringLiteral("category"), category },
    };
    if (retryAfterMs >= 0)
        payload.insert(QStringLiteral("retry_after_ms"), double(retryAfterMs));
    return payload;
}

}

class MessageExpiryBridgeTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void theBaseBackendDoesNotSupportScheduledRedaction()
    {
        MockMatrixClient client;
        QCOMPARE(client.requestScheduledOwnRedaction(kRoom, kEvent), quint64(0));
        QVERIFY(!client.supportsScheduledRedaction());
    }

    void opIdsAreNonZeroAndUnique()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_lifecycle.beginSession();
        QSignalSpy finished(&client, &MatrixClient::scheduledRedactionFinished);

        const quint64 first = client.requestScheduledOwnRedaction(kRoom, kEvent);
        const quint64 second = client.requestScheduledOwnRedaction(kRoom, kEvent);

        QVERIFY(first != 0);
        QVERIFY(second != 0);
        QVERIFY(first != second);
        QVERIFY(client.supportsScheduledRedaction());
        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 2);
        QCOMPARE(finished.at(0).at(0).toULongLong(), first);
        QCOMPARE(finished.at(1).at(0).toULongLong(), second);
    }

    void anImmediateRefusalArrivesAsynchronouslyExactlyOnce()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_lifecycle.beginSession();
        QSignalSpy finished(&client, &MatrixClient::scheduledRedactionFinished);

        const quint64 op = client.requestScheduledOwnRedaction(kRoom, kEvent);
        QVERIFY(op != 0);
        QCOMPARE(finished.count(), 0);

        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 1);
        const QList<QVariant> args = finished.at(0);
        QCOMPARE(args.at(0).toULongLong(), op);
        QCOMPARE(args.at(1).toString(), kRoom);
        QCOMPARE(args.at(2).toString(), kEvent);
        QCOMPARE(args.at(3).toBool(), false);
        QCOMPARE(args.at(4).toString(), QStringLiteral("rejected"));
        QCOMPARE(args.at(5).toLongLong(), qint64(-1));

        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 1);
    }

    void aCompositeThreadIdIsRefused()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_lifecycle.beginSession();
        QSignalSpy finished(&client, &MatrixClient::scheduledRedactionFinished);

        const QString composite = MatrixClient::threadTimelineId(kRoom, kRoot);
        const quint64 op = client.requestScheduledOwnRedaction(composite, kEvent);
        QVERIFY(op != 0);
        QCOMPARE(finished.count(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(3).toBool(), false);
        QCOMPARE(finished.at(0).at(4).toString(), QStringLiteral("rejected"));
    }

    void aResultForAnotherLifecycleIsIgnored()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        const quint64 oldGeneration = client.m_lifecycle.beginSession();
        const quint64 op = client.nextOpId();
        client.m_pendingScheduledRedactions.insert(op, oldGeneration);
        client.m_lifecycle.beginSession();
        QSignalSpy finished(&client, &MatrixClient::scheduledRedactionFinished);

        client.handleRustEventForTest(scheduledResult(op, true, QString()));

        QCOMPARE(finished.count(), 0);
    }

    void anUnknownOpIsIgnoredAndACurrentResultArrivesOnce()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        const quint64 generation = client.m_lifecycle.beginSession();
        QSignalSpy finished(&client, &MatrixClient::scheduledRedactionFinished);

        client.handleRustEventForTest(
            scheduledResult(client.nextOpId(), true, QString()));
        QCOMPARE(finished.count(), 0);

        const quint64 op = client.nextOpId();
        client.m_pendingScheduledRedactions.insert(op, generation);
        const QJsonObject result =
            scheduledResult(op, false, QStringLiteral("rate_limited"), 2500);
        client.handleRustEventForTest(result);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.at(0).at(0).toULongLong(), op);
        QCOMPARE(finished.at(0).at(3).toBool(), false);
        QCOMPARE(finished.at(0).at(4).toString(),
                 QStringLiteral("rate_limited"));
        QCOMPARE(finished.at(0).at(5).toLongLong(), qint64(2500));

        client.handleRustEventForTest(result);
        QCOMPARE(finished.count(), 1);
    }

    void aScheduledResultDoesNotEmitASecondInvalidation()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        const quint64 generation = client.m_lifecycle.beginSession();
        const quint64 op = client.nextOpId();
        client.m_pendingScheduledRedactions.insert(op, generation);
        QSignalSpy redacted(&client, &MatrixClient::eventRedacted);

        client.handleRustEventForTest(scheduledResult(op, true, QString()));

        QCOMPARE(redacted.count(), 0);
    }
};

QTEST_GUILESS_MAIN(MessageExpiryBridgeTest)
#include "MessageExpiryBridgeTest.moc"
