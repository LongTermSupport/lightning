#include <QtTest/QtTest>

#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QUrl>
#include <QVariantMap>

#include <functional>
#include <memory>
#include <optional>

#include "ai/AiController.h"
#include "ai/AiEngineRegistry.h"
#include "ai/AiModelManager.h"
#include "app/AppController.h"
#include "auth/AuthManager.h"
#include "media/VoicePlaybackController.h"

using lightning::ai::AiController;
using lightning::ai::Capability;
using lightning::ai::ErrorCode;
using lightning::ai::JobRequest;
using lightning::ai::SourcePreparer;

namespace {

const QString kRoomId = QStringLiteral("!transcript:mock.local");
const QString kVoiceEvent = QStringLiteral("$voice");
const QString kTextEvent = QStringLiteral("$text");
const QString kImageEvent = QStringLiteral("$image");
const QString kSecondEvent = QStringLiteral("$second");

class TranscriptionPreparer final : public SourcePreparer
{
public:
    bool accepts(const QString &roomId, const QString &eventId) const override
    {
        return !roomId.isEmpty() && eventId == kVoiceEvent;
    }

    void prepare(const QString &roomId, const QString &eventId,
                 const QVariantMap &,
                 std::function<void(std::optional<JobRequest>, ErrorCode)> done) override
    {
        JobRequest request;
        request.capability = Capability::Transcription;
        request.source.accountId = QStringLiteral("@alice:mock.local");
        request.source.roomId = roomId;
        request.source.eventIds = { eventId };
        request.source.contentHash = QByteArrayLiteral("hash");
        request.payload = QByteArrayLiteral("pcm");
        request.payloadInfo.insert(QStringLiteral("kind"), QStringLiteral("pcm16"));
        request.payloadInfo.insert(QStringLiteral("durationMs"), 2000);
        done(request, ErrorCode::None);
    }
};

QVariantList transcriptSegments()
{
    return {
        QVariantMap{ { QStringLiteral("startMs"), 0 },
                     { QStringLiteral("endMs"), 1000 },
                     { QStringLiteral("text"), QStringLiteral("first") },
                     { QStringLiteral("uncertain"), false } },
        QVariantMap{ { QStringLiteral("startMs"), 1500 },
                     { QStringLiteral("endMs"), 2500 },
                     { QStringLiteral("text"), QStringLiteral("second") },
                     { QStringLiteral("uncertain"), true } },
    };
}

class FakeAi final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY revisionChanged)

public:
    int revision() const { return m_revision; }

    void setResult(const QString &eventId, const QString &capability,
                   const QString &state, const QString &text,
                   const QVariantList &segments)
    {
        m_eventId = eventId;
        m_capability = capability;
        m_state = state;
        m_text = text;
        m_segments = segments;
        ++m_revision;
        Q_EMIT revisionChanged();
    }

    void clearResult()
    {
        m_state = QStringLiteral("none");
        m_text.clear();
        m_segments.clear();
        ++m_revision;
        Q_EMIT revisionChanged();
    }

    Q_INVOKABLE QVariantMap result(const QString &eventId,
                                   const QString &capability) const
    {
        QVariantMap map;
        map.insert(QStringLiteral("state"), QStringLiteral("none"));
        map.insert(QStringLiteral("progress"), 0.0);
        map.insert(QStringLiteral("jobId"), 0);
        if (eventId != m_eventId || capability != m_capability
            || m_state == QLatin1String("none")) {
            return map;
        }
        map.insert(QStringLiteral("state"), m_state);
        map.insert(QStringLiteral("text"), m_text);
        map.insert(QStringLiteral("engineLabel"), QStringLiteral("Mock engine"));
        map.insert(QStringLiteral("segments"), m_segments);
        return map;
    }

    Q_INVOKABLE void discard(const QString &, const QString &) {}
    Q_INVOKABLE void retry(const QString &, const QString &) {}
    Q_INVOKABLE void cancelEvent(const QString &, const QString &) {}
    Q_INVOKABLE void cancel(quint64) {}

Q_SIGNALS:
    void revisionChanged();

private:
    QString m_eventId;
    QString m_capability;
    QString m_state = QStringLiteral("none");
    QString m_text;
    QVariantList m_segments;
    int m_revision = 0;
};

class FakeApp final : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *ai READ ai CONSTANT)
    Q_PROPERTY(VoicePlaybackController *voicePlayback READ voicePlayback CONSTANT)

public:
    FakeApp(FakeAi *ai, VoicePlaybackController *playback, QObject *parent = nullptr)
        : QObject(parent), m_ai(ai), m_playback(playback)
    {
    }

    QObject *ai() const { return m_ai; }
    VoicePlaybackController *voicePlayback() const { return m_playback; }

private:
    FakeAi *m_ai;
    VoicePlaybackController *m_playback;
};

QQuickItem *findItem(QQuickItem *root, const QString &name)
{
    if (!root)
        return nullptr;
    if (root->objectName() == name)
        return root;
    for (QQuickItem *child : root->childItems()) {
        if (QQuickItem *hit = findItem(child, name))
            return hit;
    }
    return nullptr;
}

QString accessibleName(QQuickItem *item, const QString &name)
{
    return QQmlProperty::read(item, name, qmlContext(item)).toString();
}

QQuickItem *itemAt(QObject *repeater, int index)
{
    QQmlExpression expression(qmlContext(repeater), repeater,
                              QStringLiteral("itemAt(%1)").arg(index));
    return expression.evaluate().value<QQuickItem *>();
}

bool writeSilentWav(const QString &path, int seconds)
{
    const quint32 rate = 8000;
    const quint32 dataBytes = rate * 2 * quint32(seconds);
    QByteArray out;
    QDataStream s(&out, QIODevice::WriteOnly);
    s.setByteOrder(QDataStream::LittleEndian);
    s.writeRawData("RIFF", 4);
    s << quint32(36 + dataBytes);
    s.writeRawData("WAVE", 4);
    s.writeRawData("fmt ", 4);
    s << quint32(16) << quint16(1) << quint16(1) << rate << (rate * 2)
      << quint16(2) << quint16(16);
    s.writeRawData("data", 4);
    s << dataBytes;
    out.append(QByteArray(int(dataBytes), '\0'));
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(out) == out.size();
}

QVariantMap voiceMeta()
{
    QVariantMap meta;
    meta.insert(QStringLiteral("isVoice"), true);
    return meta;
}

} // namespace

class LocalAiTranscriptQmlTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_configHome;
    QTemporaryDir m_dataHome;
    QTemporaryDir m_media;
    QString m_clipOne;
    QString m_clipTwo;
    std::unique_ptr<AppController> m_controller;
    std::unique_ptr<FakeAi> m_fakeAi;
    std::unique_ptr<FakeApp> m_fakeApp;
    std::unique_ptr<VoicePlaybackController> m_playback;
    std::unique_ptr<QQmlApplicationEngine> m_engine;
    std::unique_ptr<QQuickWindow> m_window;
    QQuickItem *m_root = nullptr;
    QQuickItem *m_row = nullptr;
    AiController *m_ai = nullptr;

    QString storeRoot() const
    {
        return QString(m_dataHome.path())
            + QStringLiteral("/MatrixClient/matrix-client/ai/models");
    }

    void writeModel()
    {
        const QString dir = storeRoot() + QStringLiteral("/mock/mock-model");
        QVERIFY(QDir().mkpath(dir));
        QFile file(dir + QStringLiteral("/model.bin"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("MOCKMODEL");
        file.close();

        QJsonObject record{
            { QStringLiteral("id"), QStringLiteral("mock-model") },
            { QStringLiteral("engine"), QStringLiteral("mock") },
            { QStringLiteral("format"), QStringLiteral("mock") },
            { QStringLiteral("displayName"), QStringLiteral("Mock model") },
            { QStringLiteral("size"), 9 },
            { QStringLiteral("capabilities"),
              QJsonArray{ QStringLiteral("transcription"),
                          QStringLiteral("translation") } },
            { QStringLiteral("languages"), QJsonArray{ QStringLiteral("en") } },
            { QStringLiteral("files"),
              QJsonArray{ QJsonObject{ { QStringLiteral("name"),
                                        QStringLiteral("model.bin") },
                                      { QStringLiteral("size"), 9 } } } },
        };
        QFile modelJson(dir + QStringLiteral("/model.json"));
        QVERIFY(modelJson.open(QIODevice::WriteOnly | QIODevice::Truncate));
        modelJson.write(QJsonDocument(record).toJson());
    }

    void loginController()
    {
        m_controller = std::make_unique<AppController>(
            AppController::MockBackend);
        QSignalSpy loginSpy(m_controller->auth(), &AuthManager::loginSucceeded);
        m_controller->auth()->login(QStringLiteral("https://mock.local"),
                                    QStringLiteral("alice"),
                                    QStringLiteral("unused"));
        QVERIFY(loginSpy.wait(5000));
        m_controller->setCurrentRoomId(kRoomId);

        m_ai = qobject_cast<AiController *>(m_controller->ai());
        QVERIFY(m_ai);
        m_ai->engineRegistry()->setSearchDirectoriesForTest(
            { QFileInfo(QString::fromUtf8(AI_MOCK_RUNTIME)).absolutePath() });
        writeModel();
        m_ai->modelManager()->rescan();
        m_ai->setEnabled(true);
        m_ai->setCapabilityEnabled(QStringLiteral("transcription"), true);
        m_ai->setCapabilityEnabled(QStringLiteral("translation"), true);
        m_ai->setLabsVisible(true);
        m_ai->registerPreparer(Capability::Transcription,
                               std::make_unique<TranscriptionPreparer>());
    }

    void showLoaders()
    {
        m_engine = std::make_unique<QQmlApplicationEngine>();
        m_engine->rootContext()->setContextProperty(QStringLiteral("app"),
                                                    m_controller.get());
        m_engine->loadFromModule(QStringLiteral("MatrixClient"),
                                 QStringLiteral("LocalAiResultLoaders"));
        QVERIFY(!m_engine->rootObjects().isEmpty());
        m_root = qobject_cast<QQuickItem *>(m_engine->rootObjects().first());
        QVERIFY(m_root);
        m_root->setProperty("roomId", kRoomId);
        m_root->setProperty("eventId", kVoiceEvent);
        m_root->setProperty("mediaKey", QStringLiteral("mk-voice"));
        m_window = std::make_unique<QQuickWindow>();
        m_window->resize(520, 480);
        m_root->setParentItem(m_window->contentItem());
        m_root->setSize(QSizeF(520, 480));
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
    }

    void loadRow(const QString &eventId, bool isVoice, bool isImage)
    {
        loginController();

        QVariantMap fixture;
        const auto roles = m_controller->timeline()->roleNames();
        for (auto it = roles.cbegin(); it != roles.cend(); ++it)
            fixture.insert(QString::fromUtf8(it.value()), QVariant{});
        fixture.insert(QStringLiteral("isVirtual"), false);
        fixture.insert(QStringLiteral("isStateActivity"), false);
        fixture.insert(QStringLiteral("stateGroupEntries"), QVariantList{});
        fixture.insert(QStringLiteral("showSenderIdentity"), true);
        fixture.insert(QStringLiteral("itemId"), QString{});
        fixture.insert(QStringLiteral("eventId"), eventId);
        fixture.insert(QStringLiteral("sender"),
                       QStringLiteral("@bob:mock.local"));
        fixture.insert(QStringLiteral("senderDisplayName"), QStringLiteral("Bob"));
        fixture.insert(QStringLiteral("senderInitials"), QStringLiteral("B"));
        fixture.insert(QStringLiteral("body"), QStringLiteral("Original body"));
        fixture.insert(QStringLiteral("eventType"), 0);
        fixture.insert(QStringLiteral("status"), 0);
        fixture.insert(QStringLiteral("isOwn"), false);
        fixture.insert(QStringLiteral("replyToEventId"), QString{});
        fixture.insert(QStringLiteral("timestamp"),
                       QDateTime::currentDateTimeUtc());
        fixture.insert(QStringLiteral("isEncrypted"), false);
        fixture.insert(QStringLiteral("isDecrypted"), true);
        fixture.insert(QStringLiteral("undecryptable"), false);
        fixture.insert(QStringLiteral("redacted"), false);
        fixture.insert(QStringLiteral("isImage"), isImage);
        fixture.insert(QStringLiteral("isFile"), isVoice);
        fixture.insert(QStringLiteral("mediaIsVoice"), isVoice);
        fixture.insert(QStringLiteral("mediaKey"),
                       isVoice ? QStringLiteral("mxc://mock/voice")
                               : isImage ? QStringLiteral("mxc://mock/image")
                                         : QString{});
        fixture.insert(QStringLiteral("reactions"), QVariantList{});

        m_engine = std::make_unique<QQmlApplicationEngine>();
        m_engine->rootContext()->setContextProperty(QStringLiteral("app"),
                                                    m_controller.get());
        m_engine->rootContext()->setContextProperty(QStringLiteral("model"),
                                                    fixture);
        m_engine->loadFromModule(QStringLiteral("MatrixClient"),
                                 QStringLiteral("MessageDelegate"));
        QVERIFY(!m_engine->rootObjects().isEmpty());
        m_row = qobject_cast<QQuickItem *>(m_engine->rootObjects().first());
        QVERIFY(m_row);
        m_row->setWidth(640);
        m_window = std::make_unique<QQuickWindow>();
        m_row->setParentItem(m_window->contentItem());
        m_window->resize(640, 360);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        QCoreApplication::processEvents();
    }

    void openMenu()
    {
        QVERIFY(QMetaObject::invokeMethod(
            m_row, "openContextMenu",
            Q_ARG(QVariant, m_row->width() / 2),
            Q_ARG(QVariant, qMax<qreal>(8, m_row->height() / 2)),
            Q_ARG(QVariant, false)));
        QTRY_VERIFY(m_row->findChild<QQuickItem *>(
            QStringLiteral("localAiTranscribeMenuItem")));
    }

    void loadResultBlock(const QString &capability, const QString &eventId,
                         const QString &mediaKey, const QVariantList &segments)
    {
        m_fakeAi = std::make_unique<FakeAi>();
        m_fakeAi->setResult(eventId, capability, QStringLiteral("done"),
                            QStringLiteral("result text"), segments);
        m_playback = std::make_unique<VoicePlaybackController>();
        m_fakeApp = std::make_unique<FakeApp>(m_fakeAi.get(), m_playback.get());
        m_engine = std::make_unique<QQmlApplicationEngine>();
        m_engine->rootContext()->setContextProperty(QStringLiteral("app"),
                                                    m_fakeApp.get());
        m_engine->loadFromModule(QStringLiteral("MatrixClient"),
                                 QStringLiteral("LocalAiResultBlock"));
        QVERIFY(!m_engine->rootObjects().isEmpty());
        m_root = qobject_cast<QQuickItem *>(m_engine->rootObjects().first());
        QVERIFY(m_root);
        m_root->setProperty("roomId", kRoomId);
        m_root->setProperty("eventId", eventId);
        m_root->setProperty("mediaKey", mediaKey);
        m_root->setProperty("capability", capability);
        m_window = std::make_unique<QQuickWindow>();
        m_window->resize(520, 480);
        m_root->setParentItem(m_window->contentItem());
        m_root->setSize(QSizeF(520, 480));
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        QCoreApplication::processEvents();
    }

    void installSources()
    {
        const QString one = QUrl::fromLocalFile(m_clipOne).toString();
        const QString two = QUrl::fromLocalFile(m_clipTwo).toString();
        m_playback->setSourceResolverForTest([one, two](const QString &mediaKey) {
            if (mediaKey == QLatin1String("mk-one"))
                return one;
            if (mediaKey == QLatin1String("mk-two"))
                return two;
            return QString();
        });
    }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        QVERIFY(m_dataHome.isValid());
        QVERIFY(m_media.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        qputenv("XDG_DATA_HOME", m_dataHome.path().toUtf8());
        qputenv("LIGHTNING_AI_ALLOW_MOCK", "1");
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClient"));
        QCoreApplication::setApplicationName(QStringLiteral("matrix-client"));
        m_clipOne = m_media.filePath(QStringLiteral("one.wav"));
        m_clipTwo = m_media.filePath(QStringLiteral("two.wav"));
        QVERIFY(writeSilentWav(m_clipOne, 4));
        QVERIFY(writeSilentWav(m_clipTwo, 4));
    }

    void cleanup()
    {
        m_root = nullptr;
        m_row = nullptr;
        m_ai = nullptr;
        m_window.reset();
        m_engine.reset();
        m_fakeApp.reset();
        m_fakeAi.reset();
        m_playback.reset();
        m_controller.reset();
        QSettings().clear();
        QDir(storeRoot()).removeRecursively();
    }

    void aVoiceRowOffersTranscription()
    {
        loadRow(kVoiceEvent, true, false);
        openMenu();
        auto *transcribe = m_row->findChild<QQuickItem *>(
            QStringLiteral("localAiTranscribeMenuItem"));
        QVERIFY(transcribe);
        QTRY_VERIFY(transcribe->isVisible());
        auto *extract = m_row->findChild<QQuickItem *>(
            QStringLiteral("localAiExtractTextMenuItem"));
        QVERIFY(extract);
        QVERIFY(!extract->isVisible());
    }

    void aTextRowDoesNotOfferTranscription()
    {
        loadRow(kTextEvent, false, false);
        openMenu();
        auto *transcribe = m_row->findChild<QQuickItem *>(
            QStringLiteral("localAiTranscribeMenuItem"));
        QVERIFY(transcribe);
        QTRY_VERIFY(!transcribe->isVisible());
    }

    void anImageRowDoesNotOfferTranscription()
    {
        loadRow(kImageEvent, false, true);
        openMenu();
        auto *transcribe = m_row->findChild<QQuickItem *>(
            QStringLiteral("localAiTranscribeMenuItem"));
        QVERIFY(transcribe);
        QTRY_VERIFY(!transcribe->isVisible());
    }

    void transcribingAVoiceRowKeepsTheOriginalAndShowsTheTranscript()
    {
        loadRow(kVoiceEvent, true, false);
        const QVariantMap before =
            m_engine->rootContext()->contextProperty(QStringLiteral("model"))
                .toMap();
        auto *bodyBefore = findItem(m_row, QStringLiteral("messageBody"));
        const QString original = bodyBefore ? bodyBefore->property("text").toString()
                                            : QString();
        openMenu();
        auto *transcribe = m_row->findChild<QQuickItem *>(
            QStringLiteral("localAiTranscribeMenuItem"));
        QVERIFY(transcribe);
        QTRY_VERIFY(transcribe->isVisible());
        QVERIFY(QMetaObject::invokeMethod(transcribe, "triggered"));

        QTRY_COMPARE(m_ai->result(kVoiceEvent, QStringLiteral("transcription"))
                         .value(QStringLiteral("state")).toString(),
                     QStringLiteral("done"));
        QQuickItem *loader = nullptr;
        QTRY_VERIFY((loader = findItem(
                         m_row,
                         QStringLiteral("localAiResultLoader_transcription"))));
        QTRY_VERIFY(loader->property("active").toBool());
        QQuickItem *block = nullptr;
        QTRY_VERIFY((block = loader->property("item").value<QQuickItem *>()));
        QTRY_VERIFY(accessibleName(block, QStringLiteral("Accessible.name"))
                        .startsWith(QStringLiteral("Transcript:")));

        const QVariantMap after =
            m_engine->rootContext()->contextProperty(QStringLiteral("model"))
                .toMap();
        QCOMPARE(after.value(QStringLiteral("body")).toString(),
                 before.value(QStringLiteral("body")).toString());
        if (bodyBefore)
            QCOMPARE(bodyBefore->property("text").toString(), original);
    }

    void onlyTranscriptionResultsExposeSegmentActions()
    {
        loadResultBlock(QStringLiteral("translation"), kSecondEvent,
                        QStringLiteral("mk-two"), transcriptSegments());
        auto *repeater = m_root->findChild<QObject *>(
            QStringLiteral("localAiSegments"));
        QVERIFY(repeater);
        QTRY_COMPARE(repeater->property("count").toInt(), 0);
        QCOMPARE(m_root->property("resultText").toString(),
                 QStringLiteral("result text"));

        cleanup();
        loadResultBlock(QStringLiteral("transcription"), kSecondEvent,
                        QStringLiteral("mk-two"), transcriptSegments());
        repeater = m_root->findChild<QObject *>(
            QStringLiteral("localAiSegments"));
        QVERIFY(repeater);
        QTRY_COMPARE(repeater->property("count").toInt(), 2);
    }

    void aSegmentSwitchesToItsOriginatingClipBeforeSeeking()
    {
        loadResultBlock(QStringLiteral("transcription"), kSecondEvent,
                        QStringLiteral("mk-two"), transcriptSegments());
        installSources();
        m_playback->play(kTextEvent, kRoomId, QStringLiteral("mk-one"),
                         voiceMeta());
        QTRY_VERIFY(m_playback->loaded());
        QTRY_VERIFY_WITH_TIMEOUT(m_playback->duration() > 1000, 5000);
        m_playback->pause();
        QTRY_VERIFY(!m_playback->playing());

        auto *repeater = m_root->findChild<QObject *>(
            QStringLiteral("localAiSegments"));
        QVERIFY(repeater);
        QTRY_COMPARE(repeater->property("count").toInt(), 2);
        QQuickItem *second = itemAt(repeater, 1);
        QVERIFY(second);
        QVERIFY(QMetaObject::invokeMethod(second, "clicked"));

        QTRY_COMPARE(m_playback->eventId(), kSecondEvent);
        QTRY_VERIFY_WITH_TIMEOUT(m_playback->loaded()
                                     && m_playback->seekable(), 5000);
        QTRY_VERIFY(qAbs(m_playback->position() - 1500) < 250);
    }

    void aSegmentWithoutMediaDoesNotSeekAnotherClip()
    {
        loadResultBlock(QStringLiteral("transcription"), kSecondEvent,
                        QString{}, transcriptSegments());
        installSources();
        m_playback->play(kTextEvent, kRoomId, QStringLiteral("mk-one"),
                         voiceMeta());
        QTRY_VERIFY(m_playback->loaded());
        QTRY_VERIFY_WITH_TIMEOUT(m_playback->duration() > 1000, 5000);
        m_playback->pause();
        QTRY_VERIFY_WITH_TIMEOUT(m_playback->seekable(), 5000);
        m_playback->seek(0);
        QTRY_VERIFY(m_playback->position() < 100);

        auto *repeater = m_root->findChild<QObject *>(
            QStringLiteral("localAiSegments"));
        QVERIFY(repeater);
        QTRY_COMPARE(repeater->property("count").toInt(), 2);
        QQuickItem *second = itemAt(repeater, 1);
        QVERIFY(second);
        QVERIFY(QMetaObject::invokeMethod(second, "clicked"));
        QTest::qWait(300);

        QCOMPARE(m_playback->eventId(), kTextEvent);
        QVERIFY2(qAbs(m_playback->position()) < 500,
                 qPrintable(QStringLiteral("seeked another clip to %1")
                                .arg(m_playback->position())));
    }

    void aRemovedResultWithdrawsTheSegmentAction()
    {
        loadResultBlock(QStringLiteral("transcription"), kSecondEvent,
                        QStringLiteral("mk-two"), transcriptSegments());
        auto *repeater = m_root->findChild<QObject *>(
            QStringLiteral("localAiSegments"));
        QVERIFY(repeater);
        QTRY_COMPARE(repeater->property("count").toInt(), 2);

        m_fakeAi->clearResult();
        QTRY_COMPARE(repeater->property("count").toInt(), 0);
        QCOMPARE(m_playback->eventId(), QString());
    }

    void redactingTheSourceRemovesTheTranscript()
    {
        loginController();
        showLoaders();
        m_ai->runForEvent(QStringLiteral("transcription"), kRoomId, kVoiceEvent);
        QTRY_COMPARE(m_ai->result(kVoiceEvent, QStringLiteral("transcription"))
                         .value(QStringLiteral("state")).toString(),
                     QStringLiteral("done"));
        auto *loader = findItem(
            m_root, QStringLiteral("localAiResultLoader_transcription"));
        QVERIFY(loader);
        QTRY_VERIFY(loader->property("active").toBool());
        QQuickItem *block = nullptr;
        QTRY_VERIFY((block = loader->property("item").value<QQuickItem *>()));
        QVERIFY(accessibleName(block, QStringLiteral("Accessible.name"))
                    .startsWith(QStringLiteral("Transcript:")));

        m_ai->invalidateSource(kRoomId, kVoiceEvent, true);
        QTRY_VERIFY(!loader->property("active").toBool());
        QVERIFY(!m_controller->voicePlayback()->isCurrent(kVoiceEvent));
    }

    void editingTheSourceDropsTheStaleTranscript()
    {
        loginController();
        showLoaders();
        m_ai->runForEvent(QStringLiteral("transcription"), kRoomId, kVoiceEvent);
        QTRY_COMPARE(m_ai->result(kVoiceEvent, QStringLiteral("transcription"))
                         .value(QStringLiteral("state")).toString(),
                     QStringLiteral("done"));
        auto *loader = findItem(
            m_root, QStringLiteral("localAiResultLoader_transcription"));
        QVERIFY(loader);
        QQuickItem *block = nullptr;
        QTRY_VERIFY((block = loader->property("item").value<QQuickItem *>()));
        QTRY_VERIFY(block->property("resultText").toString().length() > 0);

        m_ai->invalidateSource(kRoomId, kVoiceEvent, false);
        QTRY_COMPARE(block->property("state").toMap()
                         .value(QStringLiteral("state")).toString(),
                     QStringLiteral("failed"));
        QCOMPARE(block->property("resultText").toString(), QString());
        auto *repeater = block->findChild<QObject *>(
            QStringLiteral("localAiSegments"));
        if (repeater)
            QTRY_COMPARE(repeater->property("count").toInt(), 0);
        QVERIFY(!m_controller->voicePlayback()->isCurrent(kVoiceEvent));
    }
};

QTEST_MAIN(LocalAiTranscriptQmlTest)
#include "LocalAiTranscriptQmlTest.moc"
