#include <QtTest/QtTest>

#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>

#include "app/SettingsManager.h"
#include "presence/ActivityPause.h"
#include "presence/PresenceManager.h"

namespace {

constexpr qint64 kMinute = 60 * 1000;

struct Fixture {
    qint64 nowMs = 1'700'000'000'000;
    QVariantMap store;
    SettingsManager settings;
    ActivityPause pause;

    Fixture()
    {
        pause.setClockForTest([this] { return nowMs; });
        pause.setStoreForTest([this] { return store; },
                              [this](const QVariantMap &state) { store = state; });
        pause.setSettings(&settings);
    }

    void seedSharing()
    {
        settings.setSharePresence(true);
        settings.setSendTypingNotifications(true);
        settings.setGameActivityEnabled(true);
        settings.setMusicActivityEnabled(true);
        settings.setReadReceiptMode(0);
    }
};

}

class ActivityPauseTest : public QObject
{
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> m_config;

private Q_SLOTS:
    void initTestCase()
    {
        m_config = std::make_unique<QTemporaryDir>();
        QVERIFY(m_config->isValid());
        qputenv("XDG_CONFIG_HOME", m_config->path().toUtf8());
        QCoreApplication::setOrganizationName(
            QStringLiteral("LightningActivityPauseTest"));
        QCoreApplication::setApplicationName(QStringLiteral("activity-pause"));
    }

    void init()
    {
        QSettings().clear();
        QSettings().sync();
    }

    void aPauseTurnsSelectedSharingOffAndRestoresItExactly()
    {
        Fixture f;
        f.seedSharing();
        f.pause.pauseFor(30, { QStringLiteral("presence"),
                               QStringLiteral("typing"),
                               QStringLiteral("activity"),
                               QStringLiteral("receipts") });
        QVERIFY(f.pause.active());
        QVERIFY(!f.settings.sharePresence());
        QVERIFY(!f.settings.sendTypingNotifications());
        QVERIFY(!f.settings.gameActivityEnabled());
        QVERIFY(!f.settings.musicActivityEnabled());
        QCOMPARE(f.settings.readReceiptMode(), 1);
        QVERIFY(f.pause.scopeText().contains(QStringLiteral("online status")));
        QVERIFY(f.pause.scopeText().contains(
            QStringLiteral("public read receipts")));

        f.nowMs += 30 * kMinute;
        f.pause.checkExpiry();
        QVERIFY(!f.pause.active());
        QVERIFY(f.settings.sharePresence());
        QVERIFY(f.settings.sendTypingNotifications());
        QVERIFY(f.settings.gameActivityEnabled());
        QVERIFY(f.settings.musicActivityEnabled());
        QCOMPARE(f.settings.readReceiptMode(), 0);
    }

    void expiryNeverEnablesAFeatureThatWasOriginallyOff()
    {
        Fixture f;
        f.seedSharing();
        f.settings.setGameActivityEnabled(false);
        f.settings.setMusicActivityEnabled(false);
        f.pause.pauseFor(15, { QStringLiteral("presence"),
                               QStringLiteral("activity") });
        QVERIFY(!f.settings.sharePresence());
        f.nowMs += 16 * kMinute;
        f.pause.checkExpiry();
        QVERIFY(f.settings.sharePresence());
        QVERIFY(!f.settings.gameActivityEnabled());
        QVERIFY(!f.settings.musicActivityEnabled());
    }

    void aValueTheUserChangedDuringThePauseWins()
    {
        Fixture f;
        f.seedSharing();
        f.settings.setSharePresence(false);
        f.pause.pauseFor(10, { QStringLiteral("presence"),
                               QStringLiteral("typing") });
        QVERIFY(!f.settings.sharePresence());
        f.settings.setSharePresence(true);
        f.nowMs += 11 * kMinute;
        f.pause.checkExpiry();
        QVERIFY(f.settings.sharePresence());
    }

    void thePauseSurvivesARestartAndExpiresWhileClosed()
    {
        QVariantMap store;
        qint64 nowMs = 1'700'000'000'000;
        {
            SettingsManager settings;
            settings.setSharePresence(true);
            settings.setSendTypingNotifications(true);
            ActivityPause pause;
            pause.setClockForTest([&] { return nowMs; });
            pause.setStoreForTest([&] { return store; },
                                  [&](const QVariantMap &s) { store = s; });
            pause.setSettings(&settings);
            pause.pauseFor(60, { QStringLiteral("presence"),
                                 QStringLiteral("typing") });
            QVERIFY(pause.active());
        }

        nowMs += 10 * kMinute;
        SettingsManager settings;
        QVERIFY(!settings.sharePresence());
        QVERIFY(!settings.sendTypingNotifications());
        ActivityPause resumed;
        resumed.setClockForTest([&] { return nowMs; });
        resumed.setStoreForTest([&] { return store; },
                                [&](const QVariantMap &s) { store = s; });
        resumed.setSettings(&settings);
        QVERIFY(resumed.active());
        QVERIFY(!settings.sharePresence());

        nowMs += 51 * kMinute;
        resumed.checkExpiry();
        QVERIFY(!resumed.active());
        QVERIFY(settings.sharePresence());
        QVERIFY(settings.sendTypingNotifications());
    }

    void receiptsOnlyDowngradeToPrivateAndRestoreTheOldMode()
    {
        Fixture f;
        f.settings.setReadReceiptMode(0);
        f.pause.pauseFor(5, { QStringLiteral("receipts") });
        QCOMPARE(f.settings.readReceiptMode(), 1);
        QVERIFY(f.pause.audienceText().contains(
            QStringLiteral("own devices")));
        f.nowMs += 6 * kMinute;
        f.pause.checkExpiry();
        QCOMPARE(f.settings.readReceiptMode(), 0);

        f.settings.setReadReceiptMode(1);
        f.pause.pauseFor(5, { QStringLiteral("receipts") });
        QCOMPARE(f.settings.readReceiptMode(), 1);
        f.nowMs += 6 * kMinute;
        f.pause.checkExpiry();
        QCOMPARE(f.settings.readReceiptMode(), 1);
    }

    void aCustomStatusIsWithdrawnAndRestored()
    {
        Fixture f;
        PresenceManager presence;
        presence.setSettings(&f.settings);
        f.pause.setPresence(&presence);
        presence.setOwnStatus(QString::fromUtf8("\xF0\x9F\x8C\x99"),
                              QStringLiteral("in a meeting"), 0);
        QVERIFY(!presence.ownStatusText().isEmpty());

        f.pause.pauseFor(15, { QStringLiteral("status") });
        QVERIFY(presence.ownStatusText().isEmpty());
        QVERIFY(presence.ownStatusEmoji().isEmpty());

        f.nowMs += 16 * kMinute;
        f.pause.checkExpiry();
        QCOMPARE(presence.ownStatusEmoji(),
                 QString::fromUtf8("\xF0\x9F\x8C\x99"));
        QVERIFY(presence.ownStatusText().contains(
            QStringLiteral("in a meeting")));
    }

    void anUnknownScopeIsIgnored()
    {
        Fixture f;
        f.seedSharing();
        f.pause.pauseFor(10, { QStringLiteral("presence"),
                               QStringLiteral("not-a-scope") });
        QVERIFY(f.pause.active());
        QVERIFY(f.pause.pausesPresence());
        QVERIFY(!f.pause.pausesTyping());
        QCOMPARE(f.pause.scopes().size(), 1);
        QCOMPARE(f.pause.scopes().first(), QStringLiteral("presence"));
    }

    void durationsAreBoundedToOneMinuteToADay()
    {
        Fixture f;
        f.seedSharing();
        f.pause.pauseFor(0, { QStringLiteral("presence") });
        QVERIFY(f.pause.untilMs() >= f.nowMs + kMinute);
        QVERIFY(f.pause.untilMs() <= f.nowMs + kMinute + 1000);
        f.pause.resumeNow();

        f.pause.pauseFor(999999, { QStringLiteral("presence") });
        QVERIFY(f.pause.untilMs() >= f.nowMs + 24 * 60 * kMinute - 1000);
        QVERIFY(f.pause.untilMs() <= f.nowMs + 24 * 60 * kMinute);
    }

    void resumeNowRestoresWithoutWaiting()
    {
        Fixture f;
        f.seedSharing();
        f.pause.pauseFor(60, { QStringLiteral("presence"),
                               QStringLiteral("typing") });
        QVERIFY(!f.settings.sharePresence());
        f.pause.resumeNow();
        QVERIFY(!f.pause.active());
        QVERIFY(f.settings.sharePresence());
        QVERIFY(f.settings.sendTypingNotifications());
    }

    void anExpiredStoreIsRestoredAtLoad()
    {
        qint64 nowMs = 1'700'000'000'000;
        QVariantMap store{
            { QStringLiteral("untilMs"), nowMs - 1000 },
            { QStringLiteral("scopes"),
              QStringList{ QStringLiteral("presence") } },
            { QStringLiteral("before"),
              QVariantMap{ { QStringLiteral("presence"), true } } },
        };
        SettingsManager settings;
        settings.setSharePresence(false);
        ActivityPause pause;
        pause.setClockForTest([&] { return nowMs; });
        pause.setStoreForTest([&] { return store; },
                              [&](const QVariantMap &s) { store = s; });
        pause.setSettings(&settings);
        QVERIFY(!pause.active());
        QVERIFY(settings.sharePresence());
        QVERIFY(store.isEmpty());
    }
};

QTEST_GUILESS_MAIN(ActivityPauseTest)
#include "ActivityPauseTest.moc"
