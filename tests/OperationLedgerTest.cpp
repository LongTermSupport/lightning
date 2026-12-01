#include "app/SettingsManager.h"
#include "matrix/OperationLedger.h"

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

    void mediaFamilyPanicBecomesOneTypedFailure()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy media(&client, &MatrixClient::mediaFailed);
        QSignalSpy gif(&client, &MatrixClient::gifResponse);
        QSignalSpy gifDownload(&client, &MatrixClient::gifDownloadFinished);
        QSignalSpy preview(&client, &MatrixClient::urlPreviewFinished);

        const QString linkKey = QStringLiteral("link:") + QString(40, QLatin1Char('a'));
        QCOMPARE(client.admitOperationForTest(
                     101, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$media"), 1),
                 101ull);
        QCOMPARE(client.admitOperationForTest(
                     102, matrix::operations::Family::LinkMedia,
                     QStringLiteral("link_media"), QString(), linkKey, 0),
                 102ull);
        QCOMPARE(client.admitOperationForTest(
                     103, matrix::operations::Family::Gifs,
                     QStringLiteral("gif_get")),
                 103ull);
        QCOMPARE(client.admitOperationForTest(
                     104, matrix::operations::Family::Gifs,
                     QStringLiteral("gif_download")),
                 104ull);
        QCOMPARE(client.admitOperationForTest(
                     105, matrix::operations::Family::Rooms,
                     QStringLiteral("url_preview")),
                 105ull);

        deliver(client, genericOutcome(101, QStringLiteral("media"),
                                       QStringLiteral("panicked")));
        deliver(client, genericOutcome(102, QStringLiteral("link_media"),
                                       QStringLiteral("cancelled")));
        deliver(client, genericOutcome(103, QStringLiteral("gifs"),
                                       QStringLiteral("panicked")));
        deliver(client, genericOutcome(104, QStringLiteral("gifs"),
                                       QStringLiteral("panicked")));
        deliver(client, genericOutcome(105, QStringLiteral("rooms"),
                                       QStringLiteral("panicked")));

        QCOMPARE(media.count(), 2);
        QCOMPARE(media.at(0).at(0).toULongLong(), 101ull);
        QCOMPARE(media.at(0).at(1).toString(), QStringLiteral("$media"));
        QCOMPARE(media.at(0).at(2).toInt(), 1);
        QCOMPARE(media.at(0).at(3).toString(), QStringLiteral("panicked"));
        QCOMPARE(media.at(1).at(0).toULongLong(), 102ull);
        QCOMPARE(media.at(1).at(1).toString(), linkKey);
        QCOMPARE(media.at(1).at(2).toInt(), 0);
        QCOMPARE(media.at(1).at(3).toString(), QStringLiteral("cancelled"));

        QCOMPARE(gif.count(), 1);
        QCOMPARE(gif.at(0).at(0).toULongLong(), 103ull);
        QCOMPARE(gif.at(0).at(1).toBool(), false);
        QCOMPARE(gif.at(0).at(4).toString(), QStringLiteral("panicked"));

        QCOMPARE(gifDownload.count(), 1);
        QCOMPARE(gifDownload.at(0).at(0).toULongLong(), 104ull);
        QCOMPARE(gifDownload.at(0).at(1).toBool(), false);
        QCOMPARE(gifDownload.at(0).at(7).toString(), QStringLiteral("panicked"));

        QCOMPARE(preview.count(), 1);
        QCOMPARE(preview.at(0).at(0).toULongLong(), 105ull);
        QCOMPARE(preview.at(0).at(1).toBool(), false);
        QVERIFY(preview.at(0).at(2).toMap().isEmpty());
        QCOMPARE(preview.at(0).at(3).toString(), QStringLiteral("panicked"));

        // A repeated generic or a late typed result for the same operation is
        // not a second completion.
        deliver(client, genericOutcome(101, QStringLiteral("media"),
                                       QStringLiteral("panicked")));
        deliver(client, genericOutcome(105, QStringLiteral("rooms"),
                                       QStringLiteral("panicked")));
        QJsonObject late{
            { QStringLiteral("type"), QStringLiteral("media_failed") },
            { QStringLiteral("op_id"), 101.0 },
            { QStringLiteral("key"), QStringLiteral("$media") },
            { QStringLiteral("kind"), 1 },
            { QStringLiteral("category"), QStringLiteral("network") },
        };
        deliver(client, late);
        QCOMPARE(media.count(), 2);
        QCOMPARE(preview.count(), 1);
    }

    void mediaFamilyBusyFailureBecomesOneTypedFailure()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy media(&client, &MatrixClient::mediaFailed);
        QSignalSpy gif(&client, &MatrixClient::gifResponse);
        QSignalSpy gifDownload(&client, &MatrixClient::gifDownloadFinished);
        QSignalSpy preview(&client, &MatrixClient::urlPreviewFinished);

        const QString linkKey = QStringLiteral("link:") + QString(40, QLatin1Char('b'));
        QCOMPARE(client.admitOperationForTest(
                     111, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$busy"), 2),
                 111ull);
        QCOMPARE(client.admitOperationForTest(
                     112, matrix::operations::Family::LinkMedia,
                     QStringLiteral("link_media"), QString(), linkKey, 0),
                 112ull);
        QCOMPARE(client.admitOperationForTest(
                     113, matrix::operations::Family::Gifs,
                     QStringLiteral("gif_get")),
                 113ull);
        QCOMPARE(client.admitOperationForTest(
                     114, matrix::operations::Family::Gifs,
                     QStringLiteral("gif_download")),
                 114ull);
        QCOMPARE(client.admitOperationForTest(
                     115, matrix::operations::Family::Rooms,
                     QStringLiteral("url_preview")),
                 115ull);

        const QString busy = QStringLiteral("busy");
        deliver(client, genericOutcome(111, QStringLiteral("media"),
                                       QStringLiteral("failed"), busy));
        deliver(client, genericOutcome(112, QStringLiteral("link_media"),
                                       QStringLiteral("failed"), busy));
        deliver(client, genericOutcome(113, QStringLiteral("gifs"),
                                       QStringLiteral("failed"), busy));
        deliver(client, genericOutcome(114, QStringLiteral("gifs"),
                                       QStringLiteral("failed"), busy));
        deliver(client, genericOutcome(115, QStringLiteral("rooms"),
                                       QStringLiteral("failed"), busy));

        QCOMPARE(media.count(), 2);
        QCOMPARE(media.at(0).at(2).toInt(), 2);
        QCOMPARE(media.at(0).at(3).toString(), busy);
        QCOMPARE(media.at(1).at(1).toString(), linkKey);
        QCOMPARE(media.at(1).at(2).toInt(), 0);
        QCOMPARE(media.at(1).at(3).toString(), busy);
        QCOMPARE(gif.count(), 1);
        QCOMPARE(gif.at(0).at(4).toString(), busy);
        QCOMPARE(gifDownload.count(), 1);
        QCOMPARE(gifDownload.at(0).at(7).toString(), busy);
        QCOMPARE(preview.count(), 1);
        QCOMPARE(preview.at(0).at(3).toString(), busy);
    }

    void typedAndGenericDuplicatesSettleOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy media(&client, &MatrixClient::mediaFailed);
        QSignalSpy gif(&client, &MatrixClient::gifResponse);
        QSignalSpy gifDownload(&client, &MatrixClient::gifDownloadFinished);
        QSignalSpy preview(&client, &MatrixClient::urlPreviewFinished);

        QCOMPARE(client.admitOperationForTest(
                     201, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$typed"), 0),
                 201ull);
        QJsonObject typedMedia{
            { QStringLiteral("type"), QStringLiteral("media_failed") },
            { QStringLiteral("op_id"), 201.0 },
            { QStringLiteral("key"), QStringLiteral("$typed") },
            { QStringLiteral("kind"), 0 },
            { QStringLiteral("category"), QStringLiteral("network") },
        };
        deliver(client, typedMedia);
        QCOMPARE(media.count(), 1);
        QCOMPARE(media.at(0).at(3).toString(), QStringLiteral("network"));
        deliver(client, genericOutcome(201, QStringLiteral("media"),
                                       QStringLiteral("panicked")));
        QCOMPARE(media.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     202, matrix::operations::Family::Rooms,
                     QStringLiteral("url_preview")),
                 202ull);
        deliver(client, genericOutcome(202, QStringLiteral("rooms"),
                                       QStringLiteral("panicked")));
        QCOMPARE(preview.count(), 1);
        deliver(client,
                typedResult(QStringLiteral("url_preview_result"), 202, false));
        QCOMPARE(preview.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     203, matrix::operations::Family::Gifs,
                     QStringLiteral("gif_get")),
                 203ull);
        deliver(client, typedResult(QStringLiteral("gif_response"), 203, true));
        QCOMPARE(gif.count(), 1);
        QCOMPARE(gif.at(0).at(1).toBool(), true);
        deliver(client, genericOutcome(203, QStringLiteral("gifs"),
                                       QStringLiteral("panicked")));
        QCOMPARE(gif.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     204, matrix::operations::Family::Gifs,
                     QStringLiteral("gif_download")),
                 204ull);
        deliver(client,
                typedResult(QStringLiteral("gif_download_result"), 204, false));
        QCOMPARE(gifDownload.count(), 1);
        deliver(client, genericOutcome(204, QStringLiteral("gifs"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(gifDownload.count(), 1);
    }

    void cancellingAMediaFetchRetiresItsLedgerEntry()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy media(&client, &MatrixClient::mediaFailed);
        QCOMPARE(client.admitOperationForTest(
                     301, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$cancel"), 1),
                 301ull);
        client.cancelMediaFetch(301);
        QJsonObject late{
            { QStringLiteral("type"), QStringLiteral("media_failed") },
            { QStringLiteral("op_id"), 301.0 },
            { QStringLiteral("key"), QStringLiteral("$cancel") },
            { QStringLiteral("kind"), 1 },
            { QStringLiteral("category"), QStringLiteral("network") },
        };
        deliver(client, late);
        deliver(client, genericOutcome(301, QStringLiteral("media"),
                                       QStringLiteral("cancelled")));
        QCOMPARE(media.count(), 0);
        QCOMPARE(client.admitOperationForTest(
                     301, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$cancel"), 1),
                 0ull);
    }

    void retirementDropsLateMediaTypedAndGenericResults()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy media(&client, &MatrixClient::mediaFailed);
        QCOMPARE(client.admitOperationForTest(
                     401, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$stale"), 0),
                 401ull);
        client.retireOperationsForTest();
        QJsonObject typed{
            { QStringLiteral("type"), QStringLiteral("media_failed") },
            { QStringLiteral("op_id"), 401.0 },
            { QStringLiteral("key"), QStringLiteral("$stale") },
            { QStringLiteral("kind"), 0 },
            { QStringLiteral("category"), QStringLiteral("network") },
        };
        deliver(client, typed);
        deliver(client, genericOutcome(401, QStringLiteral("media"),
                                       QStringLiteral("panicked")));
        QCOMPARE(media.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 2ull);
        QCOMPARE(client.admitOperationForTest(
                     402, matrix::operations::Family::Media,
                     QStringLiteral("media"), QString(), QStringLiteral("$next"), 0),
                 0ull);
    }
#endif
};

QTEST_MAIN(OperationLedgerTest)
#include "OperationLedgerTest.moc"
