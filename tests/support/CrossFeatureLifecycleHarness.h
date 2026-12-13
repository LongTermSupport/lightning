#pragma once

#include "app/AppController.h"
#include "app/SettingsManager.h"
#include "matrix/MockMatrixClient.h"
#include "storage/SecretStore.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QtTest>

#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace crossfeature {

inline const QString kAlice = QStringLiteral("@alice:one.example");
inline const QString kBob = QStringLiteral("@bob:two.example");
inline const QString kHsOne = QStringLiteral("https://one.example");
inline const QString kHsTwo = QStringLiteral("https://two.example");

class FakeSecretStore final : public SecretStore
{
public:
    explicit FakeSecretStore(QObject *parent = nullptr) : SecretStore(parent) {}

    bool isSecure() const override { return true; }
    bool isAvailable() const override { return true; }
    QString backendName() const override { return QStringLiteral("test"); }

    bool storeSecret(const QString &userId, const QString &key,
                     const QString &value) override
    {
        m_values.insert(userId + QLatin1Char('/') + key, value);
        return true;
    }

    QString readSecret(const QString &userId,
                       const QString &key) const override
    {
        return m_values.value(userId + QLatin1Char('/') + key);
    }

    bool deleteSecret(const QString &userId, const QString &key) override
    {
        m_values.remove(userId + QLatin1Char('/') + key);
        return true;
    }

    bool clearAccountSecrets(const QString &userId) override
    {
        const QString prefix = userId + QLatin1Char('/');
        for (auto it = m_values.begin(); it != m_values.end();) {
            if (it.key().startsWith(prefix))
                it = m_values.erase(it);
            else
                ++it;
        }
        return true;
    }

    QString lastError() const override { return {}; }

private:
    QHash<QString, QString> m_values;
};

class CallbackScheduler
{
public:
    void hold(QString label, std::function<void()> callback)
    {
        m_held.push_back({ std::move(label), std::move(callback) });
    }

    int pending() const { return int(m_held.size()); }

    bool release(const QString &label)
    {
        for (auto it = m_held.begin(); it != m_held.end(); ++it) {
            if (it->first == label) {
                std::function<void()> callback = std::move(it->second);
                m_held.erase(it);
                callback();
                return true;
            }
        }
        return false;
    }

    void releaseAll()
    {
        while (!m_held.empty()) {
            std::function<void()> callback = std::move(m_held.front().second);
            m_held.erase(m_held.begin());
            callback();
        }
    }

    void releaseReverse()
    {
        while (!m_held.empty()) {
            std::function<void()> callback = std::move(m_held.back().second);
            m_held.pop_back();
            callback();
        }
    }

private:
    std::vector<std::pair<QString, std::function<void()>>> m_held;
};

inline void saveAliceBob(AppController &app)
{
    SettingsManager *settings = app.settings();
    settings->saveSession(kHsOne, kAlice, QStringLiteral("ALICEDEV"),
                          QStringLiteral("alice-token-fixture"));
    settings->saveSession(kHsTwo, kBob, QStringLiteral("BOBDEV"),
                          QStringLiteral("bob-token-fixture"));
}

inline void beginSwitch(AppController &app, const QString &userId)
{
    app.switchToAccount(userId);
}

inline void completeSwitch(AppController &app, const QString &userId)
{
    QTRY_VERIFY(!app.accountSwitching());
    QTRY_COMPARE(app.auth()->currentUserId(), userId);
}

inline void switchTo(AppController &app, const QString &userId)
{
    beginSwitch(app, userId);
    completeSwitch(app, userId);
}

inline MockMatrixClient *mockClient(AppController &app)
{
    return app.findChild<MockMatrixClient *>();
}

namespace redaction {

inline const QString kRoom = QStringLiteral("!redaction-room:example.org");
inline const QString kSource = QStringLiteral("$source:example.org");
inline const QString kOther = QStringLiteral("$other:example.org");
inline const QString kSession = QStringLiteral("$session:example.org");
inline const QString kRev = QStringLiteral(
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");

inline TimelineEvent sourceEvent(const QString &eventId, const QString &body,
                                 int minute)
{
    TimelineEvent event;
    event.eventId = eventId;
    event.roomId = kRoom;
    event.sender = QStringLiteral("@peer:example.org");
    event.senderDisplayName = QStringLiteral("Peer");
    event.body = body;
    event.type = TimelineEvent::TextMessage;
    event.status = TimelineEvent::Sent;
    event.timestamp = QDateTime(QDate(2026, 11, 29), QTime(9, minute));
    return event;
}

inline QVariantMap archiveRow(const QString &eventId, const QString &kind,
                              qint64 ts, const QString &body,
                              const QString &mediaKey = QString())
{
    QVariantMap map;
    map.insert(QStringLiteral("eventId"), eventId);
    map.insert(QStringLiteral("sender"), QStringLiteral("@peer:example.org"));
    map.insert(QStringLiteral("senderName"), QStringLiteral("Peer"));
    map.insert(QStringLiteral("timestampMs"), ts);
    map.insert(QStringLiteral("kind"), kind);
    map.insert(QStringLiteral("body"), body);
    map.insert(QStringLiteral("mediaKey"), mediaKey);
    map.insert(QStringLiteral("filename"),
               kind == QLatin1String("image") ? QStringLiteral("photo.png")
                                              : QString());
    map.insert(QStringLiteral("mimetype"),
               kind == QLatin1String("image") ? QStringLiteral("image/png")
                                              : QString());
    map.insert(QStringLiteral("size"), qint64(8));
    return map;
}

class Client final : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    QString currentUserId() const override { return testUserId; }

    bool supportsProductEvents() const override { return true; }
    quint64 subscribeProductEvents(const QString &, const QString &,
                                   const QString &) override
    {
        return ++nextViewGeneration;
    }
    void unsubscribeProductEvents(quint64) override {}

    quint64 createDocument(const QString &, const QString &docUuid,
                           const QString &, const QString &, const QString &,
                           quint64) override
    {
        lastDocUuid = docUuid;
        ++createCalls;
        createOp = nextProductOp++;
        return createOp;
    }
    quint64 sendDocumentChanges(const QString &, const QString &,
                                const QString &, const QString &,
                                const QStringList &, quint64) override
    {
        ++sendCalls;
        sendOp = nextProductOp++;
        sendOps.append(sendOp);
        return sendOp;
    }
    quint64 saveDocumentVersion(const QString &, const QString &,
                                const QString &, const QStringList &,
                                quint64) override
    {
        ++saveCalls;
        saveOp = nextProductOp++;
        return saveOp;
    }
    bool namedDocumentVersions(const QString &, const QString &,
                               QVariantList *versions) override
    {
        *versions = versionsSnapshot;
        return true;
    }
    bool documentVersionText(const QString &, const QString &,
                             const QString &versionEventId, QString *text,
                             QString *category) override
    {
        const auto it = versionTexts.constFind(versionEventId);
        if (it == versionTexts.constEnd()) {
            *category = QStringLiteral("unavailable");
            return false;
        }
        *text = it.value();
        return true;
    }

    bool supportsRoomExportWalk() const override { return true; }
    quint64 startRoomExport(const QString &roomId, int, qint64, qint64,
                            qint64) override
    {
        walkedRoom = roomId;
        walkOp = nextProductOp++;
        return walkOp;
    }
    void cancelRoomExport(quint64 opId) override { cancelledOps.append(opId); }

    bool supportsArchiveWriter() const override { return true; }
    quint64 archiveWriterBegin(const QString &path, const QString &,
                               const QString &, const QByteArray &) override
    {
        writerPath = path;
        writerHandle = nextHandle++;
        return writerHandle;
    }
    bool archiveWriterRecord(quint64, int, const QByteArray &line) override
    {
        records.append(line);
        return true;
    }
    bool archiveWriterMediaBegin(quint64, int, qint64) override
    {
        mediaBytes.clear();
        return true;
    }
    bool archiveWriterMediaChunk(quint64, const QByteArray &chunk) override
    {
        mediaBytes += chunk;
        return true;
    }
    bool archiveWriterMediaFinish(quint64) override { return true; }
    bool archiveWriterSettings(quint64, const QByteArray &) override
    {
        return true;
    }
    bool archiveWriterFinish(quint64 handle, const QByteArray &) override
    {
        if (handle != writerHandle)
            return false;
        writerFinished = true;
        QFile file(writerPath);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        for (const QByteArray &line : records)
            file.write(line + "\n");
        file.write(mediaBytes);
        file.close();
        return true;
    }
    void archiveWriterAbort(quint64 handle) override
    {
        if (handle == writerHandle)
            writerAborted = true;
    }

    bool supportsMediaBridge() const override { return true; }
    quint64 fetchMedia(const QString &mediaKey, int kind,
                       int timeoutClass) override
    {
        Q_UNUSED(timeoutClass);
        const quint64 op = nextFetchOp++;
        fetches.append({ op, mediaKey, kind });
        return op;
    }
    quint64 fetchMxcThumbnail(const QString &mxc, int width,
                              int height) override
    {
        Q_UNUSED(width);
        Q_UNUSED(height);
        const quint64 op = nextFetchOp++;
        fetches.append({ op, mxc, 2 });
        return op;
    }
    void cancelMediaFetch(quint64 opId) override { cancels.append(opId); }

    void emitRedacted(const QString &roomId, const QString &eventId)
    {
        Q_EMIT eventRedacted(roomId, eventId);
    }
    void finishProduct(quint64 op, int kind, const QString &documentId,
                       quint64 generation, bool ok, bool shared,
                       const QString &stage, const QString &eventId,
                       const QString &category = QString())
    {
        Q_EMIT productEventFinished(op, kind, kRoom, documentId, QString(),
                                    generation, ok, shared, stage, eventId,
                                    category);
    }
    void emitPage(const QVariantList &rows, bool done,
                  const QString &stopReason = QStringLiteral("history_end"))
    {
        Q_EMIT roomExportPage(walkOp, walkedRoom, rows, rows.size(),
                              rows.size(), 0, done,
                              done ? stopReason : QString(), false, 0);
    }
    void succeedMedia(quint64 opId, const QByteArray &bytes)
    {
        Q_EMIT mediaReady(opId, QString(), 0, bytes,
                          QStringLiteral("image/png"), QString());
    }

    struct Fetch { quint64 opId; QString key; int kind; };

    QString testUserId = kAlice;
    quint64 nextViewGeneration = 0;
    quint64 nextProductOp = 100;
    quint64 nextFetchOp = 1;
    quint64 nextHandle = 1;
    int createCalls = 0;
    int sendCalls = 0;
    int saveCalls = 0;
    QString lastDocUuid;
    quint64 createOp = 0;
    quint64 sendOp = 0;
    quint64 saveOp = 0;
    QList<quint64> sendOps;
    QVariantList versionsSnapshot;
    QHash<QString, QString> versionTexts;

    quint64 walkOp = 0;
    QString walkedRoom;
    QList<quint64> cancelledOps;
    quint64 writerHandle = 0;
    QString writerPath;
    QList<QByteArray> records;
    QByteArray mediaBytes;
    bool writerAborted = false;
    bool writerFinished = false;

    QList<Fetch> fetches;
    QList<quint64> cancels;
};

} // namespace redaction

} // namespace crossfeature
