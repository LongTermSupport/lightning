#pragma once

#include <QHash>
#include <QMutex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <memory>

class SettingsManager;

// Resolves each bundled sound event to a file the player can open: the user's
// converted copy when one is set and readable, otherwise the bundled WAV.
// Custom files live in the install's data directory; settings keeps only the
// file name.
class SoundRegistry : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)

public:
    enum class ImportError {
        None,
        UnknownEvent,
        Unreadable,
        TooLarge,
        TooLong,
        Undecodable,
        StoreFailed,
    };

    explicit SoundRegistry(SettingsManager *settings,
                           QObject *parent = nullptr);
    SoundRegistry(SettingsManager *settings, const QString &dataDir,
                  QObject *parent = nullptr);
    ~SoundRegistry() override;

    static const QStringList &events();
    static QString builtinPath(const QString &event);
    // Elements the importer needs to decode every advertised format.
    static QStringList decoderElements();
    static QStringList missingDecoderElements();
    static void setFallbackDecodeForTest(bool on);
    static void setImportDelayForTest(int ms);

    QString dataDir() const { return m_dataDir; }
    QString sourcePath(const QString &event) const;
    QUrl sourceUrl(const QString &event) const;
    QString customFileName(const QString &event) const;
    Q_INVOKABLE bool hasCustom(const QString &event) const;

    ImportError importFile(const QString &event, const QUrl &source);
    static QString errorText(ImportError error);

    Q_INVOKABLE int importSound(const QString &event, const QUrl &source);
    Q_INVOKABLE void resetSound(const QString &event);
    Q_INVOKABLE bool hasCustomSound(const QString &event) const;
    Q_INVOKABLE QUrl soundUrl(const QString &event) const;

    int revision() const { return m_revision; }

Q_SIGNALS:
    void changed();
    void importFinished(int requestId, const QString &event,
                        const QString &errorText);

private:
    struct ImportGate
    {
        QMutex mutex;
        QObject *target = nullptr;
    };

    void reload();
    void publish();
    ImportError store(const QString &event, const QByteArray &wav);
    void finishImport(int requestId, const QString &event,
                      ImportError error, const QByteArray &wav);
    void reportImport(int requestId, const QString &event, ImportError error);
    QString storedPath(const QString &event) const;
    static bool looksLikeWav(const QString &path);

    SettingsManager *m_settings = nullptr;
    QString m_dataDir;
    mutable QMutex m_mutex;
    QHash<QString, QString> m_custom;
    mutable QSet<QString> m_missingLogged;
    QHash<QString, quint64> m_latestImport;
    std::shared_ptr<ImportGate> m_importGate;
    quint64 m_nextImport = 0;
    int m_revision = 0;
};
