
#include "matrix/RustSdkMatrixClient.h"
#include "app/SettingsManager.h"
#include "crypto/BackupController.h"
#include "crypto/CryptoManager.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest>

class E2eeBridgeTest : public QObject
{
    Q_OBJECT

    static QJsonObject device(const QString &id, bool current, bool verified,
                              bool crossSigned, bool trusted)
    {
        return QJsonObject{
            { QStringLiteral("device_id"), id },
            { QStringLiteral("display_name"), QString() },
            { QStringLiteral("last_seen_ts"), 0 },
            { QStringLiteral("last_seen_ip"), QString() },
            { QStringLiteral("is_current"), current },
            { QStringLiteral("has_crypto_identity"), true },
            { QStringLiteral("verified"), verified },
            { QStringLiteral("cross_signed"), crossSigned },
            { QStringLiteral("trusted"), trusted },
        };
    }

    static QJsonObject deviceWithFacts(const QString &id, bool current,
                                       bool verified, bool crossSigned,
                                       bool trusted,
                                       const QString &verificationState,
                                       const QString &crossSigningState,
                                       const QString &policyInclusionState)
    {
        QJsonObject d = device(id, current, verified, crossSigned, trusted);
        d.insert(QStringLiteral("verification_state"), verificationState);
        d.insert(QStringLiteral("cross_signing_state"), crossSigningState);
        d.insert(QStringLiteral("policy_inclusion_state"),
                 policyInclusionState);
        return d;
    }

    static QVariantMap trustRow(const QString &id, bool current,
                                bool hasIdentity, bool verified,
                                bool crossSigned, bool trusted)
    {
        return QVariantMap{
            { QStringLiteral("deviceId"), id },
            { QStringLiteral("isCurrent"), current },
            { QStringLiteral("hasCryptoIdentity"), hasIdentity },
            { QStringLiteral("verified"), verified },
            { QStringLiteral("crossSigned"), crossSigned },
            { QStringLiteral("trusted"), trusted },
        };
    }

private Q_SLOTS:
    void theSessionsTrustFlagSurvivesTheBridge()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy lists(&client, &RustSdkMatrixClient::deviceListUpdated);
        client.handleRustEventForTest(QJsonObject{
            { QStringLiteral("type"), QStringLiteral("device_list") },
            { QStringLiteral("ok"), true },
            { QStringLiteral("devices"), QJsonArray{
                device(QStringLiteral("CURRENT"), true, true, false, false),
                device(QStringLiteral("SASONLY"), false, true, false, true),
                device(QStringLiteral("SIGNEDONLY"), false, false, true, false),
            } },
        });
        QCOMPARE(lists.count(), 1);
        const QVariantList devices = lists.first().at(1).toList();
        QCOMPARE(devices.size(), 3);
        QHash<QString, bool> trusted;
        for (const QVariant &v : devices) {
            const QVariantMap d = v.toMap();
            QVERIFY2(d.contains(QStringLiteral("trusted")),
                     "the Sessions page reads `trusted`; the bridge dropped it");
            trusted.insert(d.value(QStringLiteral("deviceId")).toString(),
                           d.value(QStringLiteral("trusted")).toBool());
        }
        QCOMPARE(trusted.value(QStringLiteral("CURRENT")), false);
        QCOMPARE(trusted.value(QStringLiteral("SASONLY")), true);
        QCOMPARE(trusted.value(QStringLiteral("SIGNEDONLY")), false);
    }

    void theSessionsRowsKeepSeparateVerificationAndPolicyFacts()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy lists(&client, &RustSdkMatrixClient::deviceListUpdated);
        client.handleRustEventForTest(QJsonObject{
            { QStringLiteral("type"), QStringLiteral("device_list") },
            { QStringLiteral("ok"), true },
            { QStringLiteral("devices"), QJsonArray{
                deviceWithFacts(QStringLiteral("CURRENT"), true, true, false,
                                false, QStringLiteral("unverified"),
                                QStringLiteral("not_cross_signed"),
                                QStringLiteral("excluded")),
                deviceWithFacts(QStringLiteral("SASONLY"), false, true, false,
                                true, QStringLiteral("verified"),
                                QStringLiteral("not_cross_signed"),
                                QStringLiteral("excluded")),
                deviceWithFacts(QStringLiteral("SASONLYRELAXED"), false, true,
                                false, true, QStringLiteral("verified"),
                                QStringLiteral("not_cross_signed"),
                                QStringLiteral("not_required")),
                deviceWithFacts(QStringLiteral("SIGNEDONLY"), false, false,
                                true, false, QStringLiteral("unverified"),
                                QStringLiteral("cross_signed"),
                                QStringLiteral("excluded")),
                deviceWithFacts(QStringLiteral("NOIDENTITY"), false, false,
                                false, false, QStringLiteral("unknown"),
                                QStringLiteral("unknown"),
                                QStringLiteral("unknown")),
            } },
        });
        QCOMPARE(lists.count(), 1);
        const QVariantList devices = lists.first().at(1).toList();
        QCOMPARE(devices.size(), 5);
        QHash<QString, QVariantMap> rows;
        for (const QVariant &v : devices) {
            const QVariantMap d = v.toMap();
            rows.insert(d.value(QStringLiteral("deviceId")).toString(), d);
        }
        const auto fact = [&rows](const char *id, const char *key) {
            return rows.value(QString::fromLatin1(id))
                .value(QString::fromLatin1(key)).toString();
        };
        QCOMPARE(fact("CURRENT", "verificationState"),
                 QStringLiteral("unverified"));
        QCOMPARE(fact("CURRENT", "crossSigningState"),
                 QStringLiteral("not_cross_signed"));
        QCOMPARE(fact("CURRENT", "policyInclusionState"),
                 QStringLiteral("excluded"));
        QCOMPARE(fact("SASONLY", "verificationState"),
                 QStringLiteral("verified"));
        QCOMPARE(fact("SASONLY", "crossSigningState"),
                 QStringLiteral("not_cross_signed"));
        QCOMPARE(fact("SASONLY", "policyInclusionState"),
                 QStringLiteral("excluded"));
        QCOMPARE(fact("SASONLYRELAXED", "verificationState"),
                 QStringLiteral("verified"));
        QCOMPARE(fact("SASONLYRELAXED", "crossSigningState"),
                 QStringLiteral("not_cross_signed"));
        QCOMPARE(fact("SASONLYRELAXED", "policyInclusionState"),
                 QStringLiteral("not_required"));
        QCOMPARE(fact("SIGNEDONLY", "verificationState"),
                 QStringLiteral("unverified"));
        QCOMPARE(fact("SIGNEDONLY", "crossSigningState"),
                 QStringLiteral("cross_signed"));
        QCOMPARE(fact("SIGNEDONLY", "policyInclusionState"),
                 QStringLiteral("excluded"));
        QCOMPARE(fact("NOIDENTITY", "verificationState"),
                 QStringLiteral("unknown"));
        QCOMPARE(fact("NOIDENTITY", "crossSigningState"),
                 QStringLiteral("unknown"));
        QCOMPARE(fact("NOIDENTITY", "policyInclusionState"),
                 QStringLiteral("unknown"));
    }

    void onlyOwnerCrossSignedDevicesAreHandoffEligible()
    {
        CryptoManager crypto;
        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
            trustRow(QStringLiteral("CROSSVERIFIED"), false, true, true, true,
                     true),
            trustRow(QStringLiteral("SASONLY"), false, true, true, false, true),
            trustRow(QStringLiteral("LOCALTRUST"), false, true, false, false,
                     true),
            trustRow(QStringLiteral("NOIDENTITY"), false, false, false, true,
                     false),
            trustRow(QStringLiteral("CURRENT"), true, true, true, true, true),
            trustRow(QString(), false, true, true, true, true),
        });
        QVERIFY2(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")),
                 "owner cross-signing must be enough without the SAS flag");
        QVERIFY(crypto.isOwnDeviceHandoffEligible(
            QStringLiteral("CROSSVERIFIED")));
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CURRENT")));
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("SASONLY")),
                 "a verified/trusted row without owner cross-signing is not "
                 "handoff authorization");
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(
            QStringLiteral("LOCALTRUST")));
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(
            QStringLiteral("NOIDENTITY")));
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QString()));
    }

    void aFailedTrustRefreshRevokesEveryEligibleDevice()
    {
        CryptoManager crypto;
        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
            trustRow(QStringLiteral("OTHER"), false, true, false, true, false),
        });
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("OTHER")));

        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(false, QVariantList{});
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")),
                 "a failed list must not leave an affirmative eligibility");
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("OTHER")));

        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
        });
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("OTHER")),
                 "a device missing from the new list is revoked");
    }

    void aRetiredAccountGenerationCannotBeRevivedByALateList()
    {
        CryptoManager crypto;
        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
        });
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));

        crypto.retireOwnDeviceTrust();
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
        });
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")),
                 "an answer from the retired generation must be ignored");

        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
        });
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
    }

    void aLateAnswerCannotSettleAReplacementRequest()
    {
        CryptoManager crypto;
        QVERIFY2(crypto.noteOwnDeviceTrustListRequest(),
                 "request A must be issued");
        crypto.clearOwnDeviceTrust();
        QVERIFY2(!crypto.noteOwnDeviceTrustListRequest(),
                 "request B must wait until the retired A answer drains");
        QVERIFY2(crypto.applyOwnDeviceTrustList(true, QVariantList{
                     trustRow(QStringLiteral("CROSS"), false, true, false, true,
                              false),
                 }),
                 "draining A must release the queued B");
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")),
                 "a late affirmative A must not grant eligibility");
        QVERIFY(!crypto.applyOwnDeviceTrustList(false, QVariantList{}));
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        QVERIFY2(crypto.noteOwnDeviceTrustListRequest(),
                 "B's failure must settle the current request");
    }

    void anUnrequestedListGrantsNothing()
    {
        CryptoManager crypto;
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
        });
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")),
                 "a list that was never requested is not current trust state");

        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("CROSS"), false, true, false, true, false),
        });
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        crypto.applyOwnDeviceTrustList(true, QVariantList{
            trustRow(QStringLiteral("OTHER"), false, true, false, true, false),
        });
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("OTHER")));
    }

    void theBridgeFeedsOnlyCrossSignedRowsIntoHandoffTrust()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy lists(&client, &RustSdkMatrixClient::deviceListUpdated);
        client.handleRustEventForTest(QJsonObject{
            { QStringLiteral("type"), QStringLiteral("device_list") },
            { QStringLiteral("ok"), true },
            { QStringLiteral("devices"), QJsonArray{
                device(QStringLiteral("CROSS"), false, false, true, false),
                device(QStringLiteral("SASONLY"), false, true, false, true),
            } },
        });
        QCOMPARE(lists.count(), 1);
        CryptoManager crypto;
        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(lists.first().at(0).toBool(),
                                       lists.first().at(1).toList());
        QVERIFY(crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
        QVERIFY2(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("SASONLY")),
                 "the display trusted flag is not handoff authorization");

        client.handleRustEventForTest(QJsonObject{
            { QStringLiteral("type"), QStringLiteral("device_list") },
            { QStringLiteral("ok"), false },
            { QStringLiteral("devices"), QJsonArray{} },
        });
        QCOMPARE(lists.count(), 2);
        crypto.noteOwnDeviceTrustListRequest();
        crypto.applyOwnDeviceTrustList(lists.last().at(0).toBool(),
                                       lists.last().at(1).toList());
        QVERIFY(!crypto.isOwnDeviceHandoffEligible(QStringLiteral("CROSS")));
    }

    void aWrongRecoveryKeyIsReportedInOurWordsNotTheSdks()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy results(&client, &RustSdkMatrixClient::keyBackupResult);
        client.handleRustEventForTest(QJsonObject{
            { QStringLiteral("type"), QStringLiteral("key_backup_status") },
            { QStringLiteral("state"), QStringLiteral("failed") },
            { QStringLiteral("category"), QStringLiteral("recovery_key_wrong") },
            { QStringLiteral("message"),
              QStringLiteral("Matrix Rust SDK key backup recover failed: The MAC "
                             "check for the secret storage key failed") },
        });
        QCOMPARE(results.count(), 1);
        QCOMPARE(results.first().at(0).toString(), QStringLiteral("failed"));
        const QString shown = results.first().at(1).toString();
        QCOMPARE(shown, BackupController::recoveryFailureText(
                            QStringLiteral("recovery_key_wrong")));
        QVERIFY2(!shown.contains(QStringLiteral("MAC"))
                     && !shown.contains(QStringLiteral("SDK")),
                 qPrintable(shown));
    }

    void aFailureAfterVerificationSaysTheSessionIsVerified()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        QSignalSpy results(&client, &RustSdkMatrixClient::keyBackupResult);
        const auto failed = [&](const char *category, bool verified, bool became) {
            client.handleRustEventForTest(QJsonObject{
                { QStringLiteral("type"), QStringLiteral("key_backup_status") },
                { QStringLiteral("state"), QStringLiteral("failed") },
                { QStringLiteral("category"), QLatin1String(category) },
                { QStringLiteral("session_verified"), verified },
                { QStringLiteral("became_verified"), became },
            });
            return results.last().at(1).toString();
        };
        const QString became = failed("network", true, true);
        QVERIFY2(became.contains(QStringLiteral("now verified")), qPrintable(became));
        QVERIFY2(!became.contains(QStringLiteral("Verify this session")),
                 qPrintable(became));
        const QString already = failed("network", true, false);
        QVERIFY2(already.contains(QStringLiteral("is verified"))
                     && !already.contains(QStringLiteral("now")),
                 qPrintable(already));
        QVERIFY(!failed("network", false, false).contains(QStringLiteral("verified")));
        QCOMPARE(failed("recovery_key_wrong", true, false),
                 BackupController::recoveryFailureText(
                     QStringLiteral("recovery_key_wrong")));
        QCOMPARE(failed("recovery_key_malformed", true, false),
                 BackupController::recoveryFailureText(
                     QStringLiteral("recovery_key_malformed")));
    }

    void aDeferredReopenRunsOnlyForATimelineStillOpenAndStillOwed()
    {
        SettingsManager settings;
        RustSdkMatrixClient client(&settings);
        client.m_recoveryReopens.setWindowMsForTest(40);
        const QString room = QStringLiteral("!r:example.org");
        int reopened = 0;
        int asked = 0;
        const auto admit = [&] {
            return client.admitRecoveryReopen(
                room, "test",
                [&client, &asked, room] {
                    ++asked;
                    return client.roomTimelineStillOpen(room);
                },
                [&reopened] { ++reopened; });
        };
        const auto exhaust = [&] {
            for (int i = 0; i < matrix::RecoveryReopenBudget::kMaxReopens; ++i)
                QVERIFY(admit());
            QVERIFY(!admit());
        };

        client.m_timelineTrackers[room].request(room);
        exhaust();
        QTRY_COMPARE_WITH_TIMEOUT(reopened, 1, 2000);
        QTest::qWait(120);
        QCOMPARE(reopened, 1);
        QCOMPARE(asked, 1);

        client.m_recoveryReopens.clear();
        client.closeRoomView(room);
        exhaust();
        client.m_timelineTrackers.remove(room);
        client.m_timelineTrackers[QStringLiteral("!other:example.org")].request(
            QStringLiteral("!other:example.org"));
        QTRY_COMPARE_WITH_TIMEOUT(asked, 2, 2000);
        QTest::qWait(120);
        QCOMPARE(reopened, 1);

        client.m_timelineTrackers[room].request(room);
        client.m_recoveryReopens.clear();
        exhaust();
        client.m_recoveryReopens.clear();
        QTest::qWait(200);
        QCOMPARE(reopened, 1);
        QCOMPARE(asked, 2);
    }
};

QTEST_MAIN(E2eeBridgeTest)
#include "E2eeBridgeTest.moc"
