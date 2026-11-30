#include "app/SettingsManager.h"
#include "calls/SoundEvents.h"
#include "calls/SoundRegistry.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest/QtTest>

namespace {

QByteArray wavOf(int seconds, int sampleRate, int channels)
{
    const QByteArray data(qint64(seconds) * sampleRate * channels * 2, '\0');
    QByteArray out;
    auto u16 = [&out](quint16 v) {
        const quint16 le = qToLittleEndian(v);
        out.append(reinterpret_cast<const char *>(&le), 2);
    };
    auto u32 = [&out](quint32 v) {
        const quint32 le = qToLittleEndian(v);
        out.append(reinterpret_cast<const char *>(&le), 4);
    };
    out.append("RIFF", 4);
    u32(quint32(36 + data.size()));
    out.append("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(quint16(channels));
    u32(quint32(sampleRate));
    u32(quint32(sampleRate * channels * 2));
    u16(quint16(channels * 2));
    u16(16);
    out.append("data", 4);
    u32(quint32(data.size()));
    out.append(data);
    return out;
}

void writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(path));
    QCOMPARE(file.write(bytes), qint64(bytes.size()));
}

}

class SoundRegistryTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_config;
    QTemporaryDir m_data;
    QTemporaryDir m_sounds;

    QString fixture(const char *name) const
    {
        return QStringLiteral(SOUND_FIXTURES_DIR "/") + QLatin1String(name);
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_config.isValid());
        QVERIFY(m_data.isValid());
        QVERIFY(m_sounds.isValid());
        qputenv("XDG_CONFIG_HOME", m_config.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_data.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(
            QStringLiteral("sound-registry-test"));
    }

    void builtinsResolveUntilAFileIsChosen()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        for (const QString &event : SoundRegistry::events()) {
            QCOMPARE(registry.sourcePath(event),
                     QStringLiteral(":/sounds/%1.wav").arg(event));
            QCOMPARE(registry.sourceUrl(event),
                     QUrl(QStringLiteral("qrc:/sounds/%1.wav").arg(event)));
            QVERIFY(!registry.hasCustom(event));
        }
        QCOMPARE(registry.sourcePath(QStringLiteral("unknown")), QString());
    }

    void importCopiesTheFileAndResolvesTheCopy()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        QSignalSpy changed(&registry, &SoundRegistry::changed);
        QCOMPARE(registry.importFile(QStringLiteral("message"), QUrl::fromLocalFile(fixture("tone.wav"))),
                 SoundRegistry::ImportError::None);
        QVERIFY(changed.count() >= 1);
        QVERIFY(registry.hasCustom(QStringLiteral("message")));
        QCOMPARE(registry.customFileName(QStringLiteral("message")),
                 QStringLiteral("message.wav"));
        const QString path = m_sounds.filePath(QStringLiteral("message.wav"));
        QCOMPARE(registry.sourcePath(QStringLiteral("message")), path);
        QVERIFY(QFileInfo::exists(path));
        QFile stored(path);
        QVERIFY(stored.open(QIODevice::ReadOnly));
        QVERIFY(stored.read(12).startsWith("RIFF"));
        QVERIFY(registry.sourcePath(QStringLiteral("mention"))
                == QStringLiteral(":/sounds/mention.wav"));
    }

    void aMissingCustomFileFallsBackToTheBuiltin()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        QCOMPARE(registry.importFile(QStringLiteral("message"), QUrl::fromLocalFile(fixture("tone.wav"))),
                 SoundRegistry::ImportError::None);
        const QString path = m_sounds.filePath(QStringLiteral("message.wav"));
        QVERIFY(QFile::remove(path));
        QCOMPARE(registry.sourcePath(QStringLiteral("message")),
                 QStringLiteral(":/sounds/message.wav"));
    }

    void aCorruptCustomFileFallsBackToTheBuiltin()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        QCOMPARE(registry.importFile(QStringLiteral("ring"), QUrl::fromLocalFile(fixture("tone.wav"))),
                 SoundRegistry::ImportError::None);
        writeFile(m_sounds.filePath(QStringLiteral("ring.wav")),
                  QByteArrayLiteral("not a wave file at all"));
        QCOMPARE(registry.sourcePath(QStringLiteral("ring")),
                 QStringLiteral(":/sounds/ring.wav"));
    }

    void resetRemovesTheCopyAndTheSetting()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        QCOMPARE(registry.importFile(QStringLiteral("join"), QUrl::fromLocalFile(fixture("tone.wav"))),
                 SoundRegistry::ImportError::None);
        QVERIFY(QFileInfo::exists(m_sounds.filePath(QStringLiteral("join.wav"))));
        registry.resetSound(QStringLiteral("join"));
        QVERIFY(!QFileInfo::exists(m_sounds.filePath(QStringLiteral("join.wav"))));
        QVERIFY(!registry.hasCustom(QStringLiteral("join")));
        QVERIFY(settings.customSoundFile(QStringLiteral("join")).isEmpty());
        QCOMPARE(registry.sourcePath(QStringLiteral("join")),
                 QStringLiteral(":/sounds/join.wav"));
    }

    void rejectsOversizeTooLongAndUndecodableFiles()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        QCOMPARE(registry.importFile(QStringLiteral("leave"), QUrl::fromLocalFile(fixture("tone.wav"))),
                 SoundRegistry::ImportError::None);
        const QString original = registry.sourcePath(QStringLiteral("leave"));

        const QString oversized = m_sounds.filePath(QStringLiteral("oversized.bin"));
        writeFile(oversized, QByteArray(2 * 1024 * 1024 + 1, 'x'));
        QCOMPARE(registry.importFile(QStringLiteral("leave"),
                                     QUrl::fromLocalFile(oversized)),
                 SoundRegistry::ImportError::TooLarge);

        const QString longWav = m_sounds.filePath(QStringLiteral("long.wav"));
        writeFile(longWav, wavOf(11, 8000, 1));
        QCOMPARE(registry.importFile(QStringLiteral("leave"),
                                     QUrl::fromLocalFile(longWav)),
                 SoundRegistry::ImportError::TooLong);

        const QString junk = m_sounds.filePath(QStringLiteral("junk.dat"));
        writeFile(junk, QByteArrayLiteral("this is not audio"));
        QCOMPARE(registry.importFile(QStringLiteral("leave"),
                                     QUrl::fromLocalFile(junk)),
                 SoundRegistry::ImportError::Undecodable);

        QCOMPARE(registry.sourcePath(QStringLiteral("leave")), original);
        QVERIFY(!SoundRegistry::errorText(SoundRegistry::ImportError::TooLong)
                     .isEmpty());
    }

    void theChosenFileNamePersistsInSettings()
    {
        {
            SettingsManager settings;
            SoundRegistry registry(&settings, m_sounds.path());
            QCOMPARE(registry.importFile(QStringLiteral("ring"),
                                         QUrl::fromLocalFile(fixture("tone.wav"))),
                     SoundRegistry::ImportError::None);
            QCOMPARE(settings.customSoundFile(QStringLiteral("ring")),
                     QStringLiteral("ring.wav"));
            settings.flushPendingWrites();
        }
        SettingsManager reopened;
        SoundRegistry registry(&reopened, m_sounds.path());
        QCOMPARE(reopened.customSoundFile(QStringLiteral("ring")),
                 QStringLiteral("ring.wav"));
        QCOMPARE(registry.sourcePath(QStringLiteral("ring")),
                 m_sounds.filePath(QStringLiteral("ring.wav")));
    }

    void theSettingsSectionListsEverySoundWithItsControls()
    {
        QFile screen(QStringLiteral(QML_DIR "/SettingsScreen.qml"));
        QVERIFY2(screen.open(QIODevice::ReadOnly), qPrintable(screen.fileName()));
        const QString qml = QString::fromUtf8(screen.readAll());
        QVERIFY(qml.contains(QStringLiteral("objectName: \"soundEventList\"")));
        for (const QString &event : SoundRegistry::events()) {
            QVERIFY2(qml.contains(QStringLiteral("{ event: \"%1\",").arg(event)),
                     qPrintable(event));
        }
        for (const char *needle : { "soundEventRow_", "soundPreview_",
                                    "soundChoose_", "soundReset_",
                                    "app.soundRegistry.importSound",
                                    "app.soundRegistry.resetSound",
                                    "app.callSounds.preview",
                                    "soundFilePicker" }) {
            QVERIFY2(qml.contains(QLatin1String(needle)), needle);
        }
        for (const char *extension : { "wav", "mp3", "flac", "ogg", "opus",
                                       "m4a", "aac", "aiff" }) {
            QVERIFY2(qml.contains(QLatin1String(extension)), extension);
        }

        QFile player(QStringLiteral(SRC_DIR "/calls/CallSoundPlayer.cpp"));
        QVERIFY(player.open(QIODevice::ReadOnly));
        const QString source = QString::fromUtf8(player.readAll());
        QVERIFY(source.contains(QStringLiteral("m_registry->sourceUrl")));
        QVERIFY(source.contains(QStringLiteral("m_registry->sourcePath")));

        QFile settings(QStringLiteral(SRC_DIR "/app/SettingsManager.h"));
        QVERIFY(settings.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(settings.readAll())
                    .contains(QStringLiteral("customSoundFile")));

        QFile notifications(
            QStringLiteral(SRC_DIR "/notifications/NotificationManager.h"));
        QVERIFY(notifications.open(QIODevice::ReadOnly));
        QVERIFY(QString::fromUtf8(notifications.readAll())
                    .contains(QStringLiteral("setOwnSoundOverride")));
    }

#ifdef HAVE_LIGHTNING_WEBRTC
    void commonAudioFormatsDecodeAndResolve()
    {
        SettingsManager settings;
        SoundRegistry registry(&settings, m_sounds.path());
        for (const char *name : { "tone.wav", "tone.mp3", "tone.flac",
                                  "tone.ogg" }) {
            const QString source = fixture(name);
            QVERIFY2(QFileInfo::exists(source), qPrintable(source));
            QCOMPARE(registry.importFile(QStringLiteral("message"),
                                         QUrl::fromLocalFile(source)),
                     SoundRegistry::ImportError::None);
            const QString stored = m_sounds.filePath(QStringLiteral("message.wav"));
            QCOMPARE(registry.sourcePath(QStringLiteral("message")), stored);
            QFile file(stored);
            QVERIFY(file.open(QIODevice::ReadOnly));
            QCOMPARE(file.read(4), QByteArrayLiteral("RIFF"));
            QVERIFY(file.size() > 44);
            registry.resetSound(QStringLiteral("message"));
        }
    }
#endif
};

QTEST_GUILESS_MAIN(SoundRegistryTest)
#include "SoundRegistryTest.moc"
