#include "backup/PortableBackupController.h"

#include "app/LogExport.h"
#include "app/SettingsManager.h"
#include "backup/BackupManifest.h"
#include "settings/SettingsPortable.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

namespace {

class FakeImporter : public PortableBackupKeyImporter
{
public:
    using PortableBackupKeyImporter::PortableBackupKeyImporter;

    bool canImport() const override { return can; }
    bool startImport(quint64 opId, const QByteArray &encryptedKeys,
                     const QString &passphrase) override
    {
        ++calls;
        lastOp = opId;
        lastKeys = encryptedKeys;
        lastPassphrase = passphrase;
        return can;
    }

    void emitStarted() { Q_EMIT started(lastOp); }
    void emitProgress(int imported, int total)
    {
        Q_EMIT progress(lastOp, imported, total);
    }
    void emitFinished(int imported, int total, int affected = 0,
                      const QStringList &roomIds = {})
    {
        Q_EMIT finished(lastOp, imported, total, affected, roomIds);
    }
    void emitFinishedFor(quint64 opId, int imported, int total, int affected = 0,
                         const QStringList &roomIds = {})
    {
        Q_EMIT finished(opId, imported, total, affected, roomIds);
    }
    void emitFailed(const QString &category) { Q_EMIT failed(lastOp, category); }
    void emitFailedFor(quint64 opId, const QString &category)
    {
        Q_EMIT failed(opId, category);
    }

    bool can = true;
    int calls = 0;
    quint64 lastOp = 0;
    QByteArray lastKeys;
    QString lastPassphrase;
};

QByteArray settingsDocument(const QVariantMap &values)
{
    settingsport::Document doc;
    doc.settings = values;
    doc.app = QStringLiteral("test");
    return settingsport::buildDocument(doc,
                                       QStringLiteral("2026-11-30T10:00:00.000Z"));
}

QByteArray recoveryBundle(const QByteArray &keys,
                          const QByteArray &settings = QByteArray())
{
    backup::Manifest manifest;
    manifest.createdAt = QStringLiteral("2026-11-30T10:00:00.000Z");
    manifest.appVersion = QStringLiteral("0.11.0");
    manifest.scope = backup::Scope::AllRooms;
    manifest.selectedRoomCount = 0;
    manifest.omissions = { backup::Omission::MessageBodies,
                           backup::Omission::Media };
    if (settings.isEmpty())
        manifest.omissions.append(backup::Omission::Settings);

    backup::Entry entry;
    if (!backup::makeEntry(QString::fromLatin1(backup::kRoomKeysEntryName),
                           keys, &entry))
        return {};
    manifest.entries.append(entry);
    if (!settings.isEmpty()) {
        if (!backup::makeEntry(QString::fromLatin1(backup::kSettingsEntryName),
                               settings, &entry))
            return {};
        manifest.entries.append(entry);
    }

    const QByteArray manifestBytes = backup::buildManifest(manifest);
    if (manifestBytes.isEmpty())
        return {};
    QList<lightning::logexport::ZipEntry> entries;
    entries.append({ QString::fromLatin1(backup::kManifestEntryName),
                     manifestBytes });
    entries.append({ QString::fromLatin1(backup::kRoomKeysEntryName), keys });
    if (!settings.isEmpty())
        entries.append({ QString::fromLatin1(backup::kSettingsEntryName),
                         settings });
    return lightning::logexport::writeZip(entries, QDateTime::currentDateTimeUtc());
}

QString writeFile(const QString &directory, const QString &name,
                  const QByteArray &bytes)
{
    const QString path = QDir(directory).filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        return {};
    if (file.write(bytes) != bytes.size())
        return {};
    file.close();
    return path;
}

void prepareController(PortableBackupController *controller, FakeImporter *importer,
                       SettingsManager *settings)
{
    controller->setImporter(importer);
    controller->setSettings(settings);
    controller->setAccountId(QStringLiteral("@alice:example.org"));
}

}

class PortableBackupControllerTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("PortableBackupControllerTest"));
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope,
                           m_configHome.path());
    }

    void cleanup() { QSettings().clear(); }

    void malformedBundleIsRejectedBeforeAnyImportOrMutation()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeFile(dir.path(), QStringLiteral("bad.zip"),
                                       QByteArrayLiteral("not a zip"));
        QVERIFY(!path.isEmpty());

        QVERIFY(!controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(!controller.previewReady());
        QCOMPARE(controller.state(), QStringLiteral("invalid"));
        QVERIFY(!controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 0);
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        QCOMPARE(controller.settingsState(), QStringLiteral("none"));
    }

    void overBudgetEnvelopeIsRejectedBeforeAnyImportOrMutation()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        const QByteArray keys = QByteArrayLiteral("keys");
        QList<lightning::logexport::ZipEntry> entries;
        entries.append({ QString::fromLatin1(backup::kManifestEntryName),
                         QByteArrayLiteral("{}") });
        entries.append({ QString::fromLatin1(backup::kRoomKeysEntryName), keys });
        entries.append({ QString::fromLatin1(backup::kSettingsEntryName),
                         QByteArray(settingsport::kMaxFileBytes + 1, 'x') });
        const QByteArray zip = lightning::logexport::writeZip(
            entries, QDateTime::currentDateTimeUtc());
        QVERIFY(!zip.isEmpty());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeFile(dir.path(), QStringLiteral("large.zip"), zip);
        QVERIFY(!path.isEmpty());

        QVERIFY(!controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(!controller.previewReady());
        QVERIFY(!controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 0);
        QCOMPARE(settings.textScale(), 100);
    }

    void tamperedKeysAreRejectedByTheManifestDigest()
    {
        QSettings().clear();
        SettingsManager settings;
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        backup::Manifest manifest;
        manifest.createdAt = QStringLiteral("2026-11-30T10:00:00.000Z");
        manifest.appVersion = QStringLiteral("0.11.0");
        manifest.scope = backup::Scope::AllRooms;
        manifest.selectedRoomCount = 0;
        manifest.omissions = { backup::Omission::MessageBodies,
                               backup::Omission::Media,
                               backup::Omission::Settings };
        backup::Entry entry;
        QVERIFY(backup::makeEntry(
            QString::fromLatin1(backup::kRoomKeysEntryName),
            QByteArrayLiteral("declared-keys"), &entry));
        manifest.entries.append(entry);
        const QByteArray manifestBytes = backup::buildManifest(manifest);
        QVERIFY(!manifestBytes.isEmpty());
        const QByteArray bundle = lightning::logexport::writeZip(
            { { QString::fromLatin1(backup::kManifestEntryName), manifestBytes },
              { QString::fromLatin1(backup::kRoomKeysEntryName),
                QByteArrayLiteral("other-keys!") } },
            QDateTime::currentDateTimeUtc());
        QVERIFY(!bundle.isEmpty());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = writeFile(dir.path(), QStringLiteral("tampered.zip"),
                                       bundle);
        QVERIFY(!controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(!controller.previewReady());
        QCOMPARE(importer.calls, 0);
    }

    void validPreviewStillRequiresExplicitConfirm()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray keys = QByteArrayLiteral("encrypted-room-keys");
        const QByteArray bundle = recoveryBundle(
            keys, settingsDocument({ { QStringLiteral("textScale"), 125 },
                                     { QStringLiteral("reducedMotion"), true } }));
        QVERIFY(!bundle.isEmpty());
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(!path.isEmpty());

        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.previewReady());
        QCOMPARE(controller.state(), QStringLiteral("previewed"));
        QCOMPARE(controller.bundleAppVersion(), QStringLiteral("0.11.0"));
        QCOMPARE(controller.bundleScope(), QStringLiteral("all_rooms"));
        QVERIFY(controller.bundleHasSettings());
        QCOMPARE(controller.settingsRejectedCount(), 0);
        QCOMPARE(controller.settingsUnknownCount(), 0);
        QCOMPARE(importer.calls, 0);
        QCOMPARE(settings.textScale(), 100);
        QVERIFY(controller.settingChanges().size() > 0);
    }

    void wrongPassphraseChangesNoSettingsOrKeys()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(controller.confirm(QStringLiteral("wrong"), true, true));
        QCOMPARE(importer.calls, 1);
        QCOMPARE(controller.state(), QStringLiteral("importing"));
        importer.emitFailed(QStringLiteral("bad_passphrase"));

        QCOMPARE(controller.keyState(), QStringLiteral("failed"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(controller.state(), QStringLiteral("failed"));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 1);
    }

    void keySuccessThenSettingsFailureIsPartialAndNotRolledBack()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        int applies = 0;
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setSettingsApplier([&applies](const QVariantMap &) {
            ++applies;
            return QStringList{ QStringLiteral("textScale") };
        });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        importer.emitStarted();
        importer.emitProgress(2, 3);
        importer.emitFinished(3, 3, 2, { QStringLiteral("!room:example.org") });

        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.settingsState(), QStringLiteral("failed"));
        QCOMPARE(controller.state(), QStringLiteral("partial"));
        QCOMPARE(controller.keyImported(), 3);
        QCOMPARE(controller.keyTotal(), 3);
        QCOMPARE(controller.keyAffectedRooms(), 2);
        QCOMPARE(applies, 1);
        QCOMPARE(settings.textScale(), 100);
    }

    void keyAndSettingsSuccessAreReportedTogether()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        importer.emitFinished(4, 4, 1, { QStringLiteral("!room:example.org") });

        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.settingsState(), QStringLiteral("applied"));
        QCOMPARE(controller.state(), QStringLiteral("success"));
        QCOMPARE(settings.textScale(), 125);
    }

    void settingsOnlyDoesNotCallTheSdkImporter()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(controller.confirm(QString(), false, true));
        QCOMPARE(importer.calls, 0);
        QCOMPARE(controller.keyState(), QStringLiteral("skipped"));
        QCOMPARE(controller.settingsState(), QStringLiteral("applied"));
        QCOMPARE(controller.state(), QStringLiteral("success"));
        QCOMPARE(settings.textScale(), 125);
    }

    void cancelAfterAcceptedImportIsIndeterminateAndNeverReplays()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 1);

        controller.cancel();
        QCOMPARE(controller.state(), QStringLiteral("canceled"));
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(settings.textScale(), 100);

        importer.emitFinished(2, 2, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), QStringLiteral("canceled"));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 1);
    }

    void timeoutAfterAcceptedImportIsIndeterminateAndNeverReplays()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setImportTimeoutMs(20);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));

        QTRY_COMPARE(controller.state(), QStringLiteral("timed_out"));
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(settings.textScale(), 100);

        importer.emitFinished(1, 1, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), QStringLiteral("timed_out"));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 1);
    }

    void duplicateCompletionIsSettledOnce()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        int applies = 0;
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setSettingsApplier([&applies](const QVariantMap &) {
            ++applies;
            return QStringList();
        });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));

        importer.emitFinished(3, 3, 1, { QStringLiteral("!room:example.org") });
        importer.emitFinished(99, 99, 9, { QStringLiteral("!other:example.org") });

        QCOMPARE(controller.keyImported(), 3);
        QCOMPARE(controller.keyTotal(), 3);
        QCOMPARE(controller.keyAffectedRooms(), 1);
        QCOMPARE(controller.state(), QStringLiteral("success"));
        QCOMPARE(applies, 1);
        QCOMPARE(importer.calls, 1);
    }

    void accountSwitchCannotApplyAPreviewedBundle()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        controller.setAccountId(QStringLiteral("@bob:example.org"));
        QVERIFY(!controller.previewReady());
        QVERIFY(!controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 0);
        QCOMPARE(settings.textScale(), 100);
    }

    void accountSwitchDuringAcceptedImportRejectsTheLateResult()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 1);

        controller.setAccountId(QStringLiteral("@bob:example.org"));
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        importer.emitFinished(2, 2, 1, { QStringLiteral("!room:example.org") });

        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 1);
    }

    void settingsOnlyFailureIsAFailureNotAPartialRestore()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        int applies = 0;
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setSettingsApplier([&applies](const QVariantMap &) {
            ++applies;
            return QStringList{ QStringLiteral("textScale") };
        });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(controller.confirm(QString(), false, true));
        QCOMPARE(applies, 1);
        QCOMPARE(controller.keyState(), QStringLiteral("skipped"));
        QCOMPARE(controller.settingsState(), QStringLiteral("failed"));
        QCOMPARE(controller.state(), QStringLiteral("failed"));
        QCOMPARE(controller.message(), controller.settingsMessage());
        QVERIFY(!controller.message().contains(
            QStringLiteral("Room keys were imported")));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 0);
    }

    void indeterminateImportRefusesASecondConfirm()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 1);

        controller.cancel();
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.state(), QStringLiteral("canceled"));

        QVERIFY(!controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 1);
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.state(), QStringLiteral("canceled"));
        QCOMPARE(settings.textScale(), 100);

        importer.emitFinished(2, 2, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), QStringLiteral("canceled"));
        QCOMPARE(importer.calls, 1);
    }

    void indeterminateImportCannotBeDiscardedByOpeningAnotherBundle()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString first = writeFile(dir.path(), QStringLiteral("first.zip"), bundle);
        const QString second = writeFile(dir.path(), QStringLiteral("second.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(first)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        controller.cancel();
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));

        QVERIFY(!controller.preview(QUrl::fromLocalFile(second)));
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.state(), QStringLiteral("canceled"));
        QCOMPARE(importer.calls, 1);
        QCOMPARE(settings.textScale(), 100);
    }

    void detachedImportSurvivesCancelAndClearUntilTheTerminal_data()
    {
        QTest::addColumn<QString>("detach");
        QTest::newRow("explicit cancel") << QStringLiteral("cancel");
        QTest::newRow("timeout") << QStringLiteral("timeout");
    }

    void detachedImportSurvivesCancelAndClearUntilTheTerminal()
    {
        QFETCH(QString, detach);
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setImportTimeoutMs(20);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString first = writeFile(dir.path(), QStringLiteral("first.zip"), bundle);
        const QString second = writeFile(dir.path(), QStringLiteral("second.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(first)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 1);
        const quint64 acceptedOp = importer.lastOp;

        if (detach == QLatin1String("cancel")) {
            controller.cancel();
            QCOMPARE(controller.state(), QStringLiteral("canceled"));
        } else {
            QTRY_COMPARE(controller.state(), QStringLiteral("timed_out"));
        }
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QVERIFY(controller.previewReady());
        const QString heldState = controller.state();

        controller.clear();
        controller.cancel();
        controller.clear();
        QCOMPARE(controller.state(), heldState);
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(controller.accountId(), QStringLiteral("@alice:example.org"));
        QVERIFY(controller.previewReady());

        QVERIFY(!controller.preview(QUrl::fromLocalFile(second)));
        QVERIFY(!controller.confirm(QStringLiteral("pass"), true, true));
        QCOMPARE(importer.calls, 1);
        QCOMPARE(importer.lastOp, acceptedOp);
        QCOMPARE(settings.textScale(), 100);

        importer.emitFinishedFor(acceptedOp, 2, 2, 1,
                                 { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), heldState);
        QCOMPARE(controller.keyImported(), 2);
        QCOMPARE(controller.keyTotal(), 2);
        QCOMPARE(controller.keyAffectedRooms(), 1);
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 1);

        importer.emitFinishedFor(acceptedOp, 9, 9, 3,
                                 { QStringLiteral("!other:example.org") });
        QCOMPARE(controller.keyImported(), 2);
        QCOMPARE(controller.keyAffectedRooms(), 1);

        controller.clear();
        QCOMPARE(controller.state(), QStringLiteral("idle"));
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        QVERIFY(!controller.previewReady());
    }

    void keyOnlySuccessLeavesSettingsUntouched()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(controller.confirm(QStringLiteral("pass"), true, false));
        importer.emitFinished(5, 5, 2, { QStringLiteral("!room:example.org") });

        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(controller.state(), QStringLiteral("success"));
        QCOMPARE(controller.keyImported(), 5);
        QCOMPARE(controller.keyTotal(), 5);
        QCOMPARE(controller.keyAffectedRooms(), 2);
        QCOMPARE(settings.textScale(), 100);
    }

    void confirmingNothingLeavesThePreviewUntouched()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));

        QVERIFY(!controller.confirm(QString(), false, false));
        QCOMPARE(controller.state(), QStringLiteral("previewed"));
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        QCOMPARE(controller.settingsState(), QStringLiteral("none"));
        QCOMPARE(importer.calls, 0);
        QCOMPARE(settings.textScale(), 100);
        QVERIFY(!controller.message().isEmpty());
    }

    void identicalSettingsPreviewAsNoChange()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(125);
        int writes = 0;
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setSettingsApplier([&writes](const QVariantMap &) {
            ++writes;
            return QStringList();
        });

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.settingChanges().isEmpty());
        QCOMPARE(controller.settingsRejectedCount(), 0);
        QCOMPARE(controller.settingsUnknownCount(), 0);

        QVERIFY(controller.confirm(QString(), false, true));
        QCOMPARE(writes, 0);
        QCOMPARE(controller.settingsState(), QStringLiteral("unchanged"));
        QCOMPARE(controller.state(), QStringLiteral("unchanged"));
        QVERIFY(!controller.message().isEmpty());
        QCOMPARE(settings.textScale(), 125);
    }

    void duplicateKeyImportLeavesSettingsUntouched()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, false));
        importer.emitProgress(0, 4);
        QSignalSpy changed(&controller, &PortableBackupController::changed);
        changed.clear();
        importer.emitFinished(0, 4, 0);

        QCOMPARE(controller.keyImported(), 0);
        QCOMPARE(controller.keyTotal(), 4);
        QCOMPARE(controller.keyAffectedRooms(), 0);
        QCOMPARE(controller.keyState(), QStringLiteral("unchanged"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(controller.state(), QStringLiteral("unchanged"));
        QVERIFY(!controller.keyMessage().isEmpty());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(settings.textScale(), 100);

        importer.emitFinished(0, 9, 0);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(controller.keyTotal(), 4);
    }

    void duplicateKeyImportStillAppliesChangedSettings()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        importer.emitProgress(0, 3);
        QSignalSpy changed(&controller, &PortableBackupController::changed);
        changed.clear();
        importer.emitFinished(0, 3, 0);

        QCOMPARE(controller.keyImported(), 0);
        QCOMPARE(controller.keyTotal(), 3);
        QCOMPARE(controller.keyAffectedRooms(), 0);
        QCOMPARE(controller.keyState(), QStringLiteral("unchanged"));
        QCOMPARE(controller.settingsState(), QStringLiteral("applied"));
        QCOMPARE(controller.state(), QStringLiteral("success"));
        QCOMPARE(settings.textScale(), 125);
        QCOMPARE(changed.count(), 1);

        importer.emitFinished(7, 7, 2);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(controller.keyTotal(), 3);
        QCOMPARE(controller.keyImported(), 0);
        QCOMPARE(settings.textScale(), 125);
    }

    void duplicateKeyImportAfterDetachmentIsReported_data()
    {
        QTest::addColumn<QString>("detach");
        QTest::newRow("explicit cancel") << QStringLiteral("cancel");
        QTest::newRow("timeout") << QStringLiteral("timeout");
    }

    void duplicateKeyImportAfterDetachmentIsReported()
    {
        QFETCH(QString, detach);
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setImportTimeoutMs(20);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        const quint64 acceptedOp = importer.lastOp;

        if (detach == QLatin1String("cancel")) {
            controller.cancel();
            QCOMPARE(controller.state(), QStringLiteral("canceled"));
        } else {
            QTRY_COMPARE(controller.state(), QStringLiteral("timed_out"));
        }
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        QSignalSpy changed(&controller, &PortableBackupController::changed);
        changed.clear();

        importer.emitFinishedFor(acceptedOp, 0, 2, 0);

        QCOMPARE(controller.keyImported(), 0);
        QCOMPARE(controller.keyTotal(), 2);
        QCOMPARE(controller.keyAffectedRooms(), 0);
        QCOMPARE(controller.keyState(), QStringLiteral("unchanged"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(controller.state(),
                 detach == QLatin1String("cancel") ? QStringLiteral("canceled")
                                                   : QStringLiteral("timed_out"));
        QVERIFY(!controller.keyMessage().isEmpty());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(settings.textScale(), 100);

        importer.emitFinishedFor(acceptedOp, 5, 5, 1);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(controller.keyImported(), 0);
        QCOMPARE(controller.keyTotal(), 2);
        QCOMPARE(settings.textScale(), 100);
    }

    void accountSwitchAfterStartedRejectsTheLateResult()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        importer.emitStarted();

        controller.setAccountId(QStringLiteral("@bob:example.org"));
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        importer.emitFinished(2, 2, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        QCOMPARE(controller.state(), QStringLiteral("idle"));
        QCOMPARE(settings.textScale(), 100);
    }

    void accountSwitchAfterProgressRejectsTheLateFailure()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        importer.emitStarted();
        importer.emitProgress(2, 4);
        QCOMPARE(controller.keyImported(), 2);

        controller.setAccountId(QStringLiteral("@bob:example.org"));
        importer.emitFailed(QStringLiteral("bad_passphrase"));
        QCOMPARE(controller.keyState(), QStringLiteral("none"));
        QCOMPARE(controller.state(), QStringLiteral("idle"));
        QCOMPARE(controller.keyImported(), 0);
        QCOMPARE(settings.textScale(), 100);
    }

    void thePreviousAccountsLateCompletionCannotSettleTheNextAccountsImport()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        const quint64 firstOp = importer.lastOp;

        controller.setAccountId(QStringLiteral("@bob:example.org"));
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        const quint64 secondOp = importer.lastOp;
        QVERIFY(firstOp != secondOp);
        QCOMPARE(importer.calls, 2);

        importer.emitFinishedFor(firstOp, 9, 9, 3,
                                 { QStringLiteral("!first:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("importing"));
        QCOMPARE(controller.keyImported(), 0);
        importer.emitFailedFor(firstOp, QStringLiteral("bad_passphrase"));
        QCOMPARE(controller.keyState(), QStringLiteral("importing"));

        importer.emitFinishedFor(secondOp, 2, 2, 1,
                                 { QStringLiteral("!second:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.keyImported(), 2);
        QCOMPARE(controller.keyTotal(), 2);
        QCOMPARE(controller.keyAffectedRooms(), 1);
    }

    void duplicateCompletionSettlesTheUiOnce()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        QSignalSpy changed(&controller, &PortableBackupController::changed);
        changed.clear();

        importer.emitFinished(3, 3, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(changed.count(), 1);
        importer.emitFinished(99, 99, 9, { QStringLiteral("!other:example.org") });
        QCOMPARE(changed.count(), 1);
        QCOMPARE(controller.keyImported(), 3);
        QCOMPARE(controller.keyAffectedRooms(), 1);
        QCOMPARE(controller.state(), QStringLiteral("success"));
    }

    void progressAndFailureAfterCompletionAreIgnored()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        importer.emitFinished(3, 3, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.state(), QStringLiteral("success"));

        importer.emitProgress(9, 9);
        importer.emitFailed(QStringLiteral("bad_passphrase"));
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), QStringLiteral("success"));
        QCOMPARE(controller.keyImported(), 3);
        QCOMPARE(controller.keyTotal(), 3);
        QCOMPARE(settings.textScale(), 125);
    }

    void timeoutThenSuccessThenFailureSettlesOnce()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);
        controller.setImportTimeoutMs(20);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));

        QTRY_COMPARE(controller.state(), QStringLiteral("timed_out"));
        QCOMPARE(controller.keyState(), QStringLiteral("indeterminate"));
        importer.emitFinished(2, 2, 1, { QStringLiteral("!room:example.org") });
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), QStringLiteral("timed_out"));

        importer.emitFailed(QStringLiteral("bad_passphrase"));
        QCOMPARE(controller.keyState(), QStringLiteral("success"));
        QCOMPARE(controller.state(), QStringLiteral("timed_out"));
        QCOMPARE(settings.textScale(), 100);
    }

    void cancelThenFailureReportsTheActualFailure()
    {
        QSettings().clear();
        SettingsManager settings;
        settings.setTextScale(100);
        FakeImporter importer;
        PortableBackupController controller;
        prepareController(&controller, &importer, &settings);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray bundle = recoveryBundle(
            QByteArrayLiteral("encrypted-room-keys"),
            settingsDocument({ { QStringLiteral("textScale"), 125 } }));
        const QString path = writeFile(dir.path(), QStringLiteral("ok.zip"), bundle);
        QVERIFY(controller.preview(QUrl::fromLocalFile(path)));
        QVERIFY(controller.confirm(QStringLiteral("pass"), true, true));
        controller.cancel();

        importer.emitFailed(QStringLiteral("bad_passphrase"));
        QCOMPARE(controller.keyState(), QStringLiteral("failed"));
        QCOMPARE(controller.settingsState(), QStringLiteral("skipped"));
        QCOMPARE(controller.state(), QStringLiteral("canceled"));
        QCOMPARE(settings.textScale(), 100);
        QCOMPARE(importer.calls, 1);
    }

private:
    QTemporaryDir m_configHome;
};

QTEST_GUILESS_MAIN(PortableBackupControllerTest)
#include "PortableBackupControllerTest.moc"
