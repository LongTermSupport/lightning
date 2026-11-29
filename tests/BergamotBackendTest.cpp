#include "ai/runtimes/bergamot/BergamotBackend.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QTemporaryDir>
#include <QtTest>

#include <atomic>
#include <memory>

using lightning::ai::Capability;
using lightning::ai::ErrorCode;
using lightning::ai::JobResult;
using lightning::ai::bergamot::BergamotBackend;
using lightning::ai::bergamot::TranslationEngine;
using lightning::ai::runtime::RunContext;

namespace {

bool writeFile(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(bytes) == bytes.size();
}

bool writeModel(const QString &dir, const QString &id, const QString &source,
                const QString &target)
{
    if (!QDir().mkpath(dir))
        return false;
    const QString token = source + target;
    const bool files =
        writeFile(dir + QStringLiteral("/model.") + token
                      + QStringLiteral(".intgemm.bin"), QByteArrayLiteral("bin"))
        && writeFile(dir + QStringLiteral("/vocab.") + token
                         + QStringLiteral(".spm"), QByteArrayLiteral("vocab"))
        && writeFile(dir + QStringLiteral("/lex.") + token
                         + QStringLiteral(".s2t.bin"), QByteArrayLiteral("lex"));
    if (!files)
        return false;

    const QJsonObject record{
        {QStringLiteral("id"), id},
        {QStringLiteral("format"), QStringLiteral("bergamot")},
        {QStringLiteral("languages"), QJsonArray{source, target}},
        {QStringLiteral("languagePairs"),
         QJsonArray{QJsonArray{source, target}}},
        {QStringLiteral("capabilities"), QJsonArray{QStringLiteral("translation")}}};
    return writeFile(dir + QStringLiteral("/model.json"),
                     QJsonDocument(record).toJson());
}

struct FakeState
{
    QStringList translatedTexts() const
    {
        QMutexLocker lock(&mutex);
        return texts;
    }

    QStringList loadedPaths() const
    {
        QMutexLocker lock(&mutex);
        return loadOrder;
    }

    mutable QMutex mutex;
    QStringList loadOrder;
    QStringList texts;
    std::atomic_bool *cancelAfter = nullptr;
    int cancelAfterCall = -1;
};

class FakeTranslationEngine final : public TranslationEngine
{
public:
    explicit FakeTranslationEngine(std::shared_ptr<FakeState> state)
        : m_state(std::move(state))
    {
    }

    bool loadPair(const QString &modelDir, QString *errorId) override
    {
        QFile file(modelDir + QStringLiteral("/model.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            if (errorId)
                *errorId = QStringLiteral("model_incompatible");
            return false;
        }
        const QJsonArray pairs = QJsonDocument::fromJson(file.readAll())
                                     .object()
                                     .value(QStringLiteral("languagePairs"))
                                     .toArray();
        const QJsonArray pair = pairs.isEmpty() ? QJsonArray{} : pairs.first().toArray();
        if (pair.size() != 2) {
            if (errorId)
                *errorId = QStringLiteral("model_incompatible");
            return false;
        }
        m_target = pair.at(1).toString();
        QMutexLocker lock(&m_state->mutex);
        m_state->loadOrder.append(modelDir);
        return true;
    }

    QString translate(const QString &text, const std::atomic_bool &cancelled,
                      QString *errorId) override
    {
        if (cancelled.load()) {
            if (errorId)
                *errorId = QStringLiteral("cancelled");
            return {};
        }
        {
            QMutexLocker lock(&m_state->mutex);
            m_state->texts.append(text);
            if (m_state->cancelAfter
                && m_state->texts.size() == m_state->cancelAfterCall) {
                m_state->cancelAfter->store(true);
            }
        }
        return m_target + QStringLiteral(":") + text;
    }

    QString version() const override { return QStringLiteral("fake-1"); }

private:
    std::shared_ptr<FakeState> m_state;
    QString m_target;
};

JobResult runText(BergamotBackend &backend, const QString &text,
                  const std::atomic_bool &cancelled,
                  const QJsonObject &params = {})
{
    RunContext context{cancelled, [](double) {}, [](const QString &) {}};
    return backend.run(Capability::Translation, params, {}, text.toUtf8(), context);
}

} // namespace

class BergamotBackendTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void helloReportsTranslationCapability();
    void probeAcceptsCompleteModelDir();
    void probeRejectsIncompleteModelDir_data();
    void probeRejectsIncompleteModelDir();
    void probeReadsPairsFromTheRecordNotTheDirectoryName();
    void directModelTranslates();
    void pivotUsesTheLoadedModelsInOrder();
    void paramsModelsLoadInOrder();
    void paramsMoreThanTwoModelsRejected();
    void chunksSplitAtParagraphBreaks();
    void chunksAreCappedAtTwoThousandChars();
    void cancelBetweenChunksStopsTranslation();
    void cancelBeforeWorkReturnsCancelled();
    void inputAtCapIsAccepted();
    void inputOverCapIsRejected();
    void runWithoutModelsIsModelMissing();
    void unloadForgetsLoadedModels();
};

void BergamotBackendTest::helloReportsTranslationCapability()
{
    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    const QJsonObject hello = backend.hello();
    QCOMPARE(hello.value(QStringLiteral("protocol")).toInt(), 1);
    QCOMPARE(hello.value(QStringLiteral("engine")).toString(),
             QStringLiteral("bergamot"));
    const QJsonArray capabilities =
        hello.value(QStringLiteral("capabilities")).toArray();
    QCOMPARE(capabilities.size(), 1);
    QCOMPARE(capabilities.first().toString(), QStringLiteral("translation"));
    const QJsonArray formats =
        hello.value(QStringLiteral("modelFormats")).toArray();
    QCOMPARE(formats.size(), 1);
    QCOMPARE(formats.first().toString(), QStringLiteral("bergamot"));
}

void BergamotBackendTest::probeAcceptsCompleteModelDir()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("ende"));
    QVERIFY(writeModel(dir, QStringLiteral("de-en"), QStringLiteral("de"),
                       QStringLiteral("en")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    const QJsonObject probe = backend.probe(dir, Capability::Translation);
    QVERIFY(probe.value(QStringLiteral("ok")).toBool());
    QCOMPARE(probe.value(QStringLiteral("format")).toString(),
             QStringLiteral("bergamot"));
    QCOMPARE(probe.value(QStringLiteral("languagePairs")).toArray().size(), 1);
    const QJsonArray pair =
        probe.value(QStringLiteral("languagePairs")).toArray().first().toArray();
    QCOMPARE(pair.at(0).toString(), QStringLiteral("de"));
    QCOMPARE(pair.at(1).toString(), QStringLiteral("en"));
}

void BergamotBackendTest::probeRejectsIncompleteModelDir_data()
{
    QTest::addColumn<QString>("missing");
    QTest::newRow("model") << QStringLiteral("model.ltde.intgemm.bin");
    QTest::newRow("vocab") << QStringLiteral("vocab.ltde.spm");
    QTest::newRow("shortlist") << QStringLiteral("lex.ltde.s2t.bin");
}

void BergamotBackendTest::probeRejectsIncompleteModelDir()
{
    QFETCH(QString, missing);
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("ltde"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));
    QVERIFY(QFile::remove(dir + QLatin1Char('/') + missing));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    const QJsonObject probe = backend.probe(dir, Capability::Translation);
    QVERIFY(!probe.value(QStringLiteral("ok")).toBool());
    QCOMPARE(probe.value(QStringLiteral("error")).toString(),
             QStringLiteral("model_incompatible"));
}

void BergamotBackendTest::probeReadsPairsFromTheRecordNotTheDirectoryName()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("ende"));
    QVERIFY(writeModel(dir, QStringLiteral("fr-it"), QStringLiteral("fr"),
                       QStringLiteral("it")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    const QJsonObject probe = backend.probe(dir, Capability::Translation);
    QVERIFY(probe.value(QStringLiteral("ok")).toBool());
    const QJsonArray pair =
        probe.value(QStringLiteral("languagePairs")).toArray().first().toArray();
    QCOMPARE(pair.at(0).toString(), QStringLiteral("fr"));
    QCOMPARE(pair.at(1).toString(), QStringLiteral("it"));
}

void BergamotBackendTest::directModelTranslates()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));
    std::atomic_bool cancelled{false};
    const JobResult result = runText(backend, QStringLiteral("hello"), cancelled);

    QCOMPARE(result.error, ErrorCode::None);
    QCOMPARE(result.text, QStringLiteral("de:hello"));
    QCOMPARE(result.language, QStringLiteral("de"));
    QCOMPARE(result.modelId, QStringLiteral("lt-de"));
    QCOMPARE(result.engineId, QStringLiteral("bergamot"));
    QCOMPARE(result.engineVersion, QStringLiteral("fake-1"));
    QCOMPARE(state->loadedPaths(), QStringList{dir});
}

void BergamotBackendTest::pivotUsesTheLoadedModelsInOrder()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString toEnglish = temp.filePath(QStringLiteral("lt-en"));
    const QString fromEnglish = temp.filePath(QStringLiteral("en-de"));
    QVERIFY(writeModel(toEnglish, QStringLiteral("lt-en"), QStringLiteral("lt"),
                       QStringLiteral("en")));
    QVERIFY(writeModel(fromEnglish, QStringLiteral("en-de"),
                       QStringLiteral("en"), QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    QString error;
    QVERIFY2(backend.load(toEnglish, Capability::Translation, 0, &error),
             qPrintable(error));
    QVERIFY2(backend.load(fromEnglish, Capability::Translation, 0, &error),
             qPrintable(error));
    std::atomic_bool cancelled{false};
    const JobResult result = runText(backend, QStringLiteral("hello"), cancelled);

    QCOMPARE(result.error, ErrorCode::None);
    QCOMPARE(result.text, QStringLiteral("de:en:hello"));
    QCOMPARE(result.language, QStringLiteral("de"));
    QCOMPARE(result.modelId, QStringLiteral("en-de"));
    QCOMPARE(state->loadedPaths(), (QStringList{toEnglish, fromEnglish}));
    QCOMPARE(state->translatedTexts(),
             (QStringList{QStringLiteral("hello"), QStringLiteral("en:hello")}));
}

void BergamotBackendTest::paramsModelsLoadInOrder()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString toEnglish = temp.filePath(QStringLiteral("lt-en"));
    const QString fromEnglish = temp.filePath(QStringLiteral("en-de"));
    QVERIFY(writeModel(toEnglish, QStringLiteral("lt-en"), QStringLiteral("lt"),
                       QStringLiteral("en")));
    QVERIFY(writeModel(fromEnglish, QStringLiteral("en-de"),
                       QStringLiteral("en"), QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    QJsonObject params;
    params.insert(QStringLiteral("models"),
                  QJsonArray::fromStringList({toEnglish, fromEnglish}));
    std::atomic_bool cancelled{false};
    const JobResult result =
        runText(backend, QStringLiteral("hello"), cancelled, params);

    QCOMPARE(result.error, ErrorCode::None);
    QCOMPARE(result.text, QStringLiteral("de:en:hello"));
    QCOMPARE(state->loadedPaths(), (QStringList{toEnglish, fromEnglish}));
    const QJsonArray loaded =
        result.extra.value(QStringLiteral("models")).toArray();
    QCOMPARE(loaded.size(), 2);
    QCOMPARE(loaded.at(0).toString(), toEnglish);
    QCOMPARE(loaded.at(1).toString(), fromEnglish);
}

void BergamotBackendTest::paramsMoreThanTwoModelsRejected()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QStringList dirs;
    for (int i = 0; i < 3; ++i) {
        const QString dir =
            temp.filePath(QStringLiteral("model%1").arg(i));
        QVERIFY(writeModel(dir, QStringLiteral("id%1").arg(i),
                           QStringLiteral("lt"), QStringLiteral("de")));
        dirs.append(dir);
    }

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    QJsonObject params;
    params.insert(QStringLiteral("models"), QJsonArray::fromStringList(dirs));
    std::atomic_bool cancelled{false};
    const JobResult result =
        runText(backend, QStringLiteral("hello"), cancelled, params);

    QCOMPARE(result.error, ErrorCode::ModelIncompatible);
    QVERIFY(state->loadedPaths().isEmpty());
    QVERIFY(state->translatedTexts().isEmpty());
}

void BergamotBackendTest::chunksSplitAtParagraphBreaks()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));

    std::atomic_bool cancelled{false};
    const JobResult result = runText(
        backend, QStringLiteral("one\n\ntwo\n\nthree"), cancelled);

    QCOMPARE(result.error, ErrorCode::None);
    QCOMPARE(state->translatedTexts(),
             (QStringList{QStringLiteral("one"), QStringLiteral("two"),
                          QStringLiteral("three")}));
    QCOMPARE(result.text,
             QStringLiteral("de:one\n\nde:two\n\nde:three"));
    QCOMPARE(result.extra.value(QStringLiteral("chunks")).toInt(), 3);
}

void BergamotBackendTest::chunksAreCappedAtTwoThousandChars()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));

    const QString text = QString(2500, QLatin1Char('a'))
        + QStringLiteral("\n\nb");
    std::atomic_bool cancelled{false};
    const JobResult result = runText(backend, text, cancelled);

    QCOMPARE(result.error, ErrorCode::None);
    const QStringList texts = state->translatedTexts();
    QCOMPARE(texts.size(), 3);
    QCOMPARE(texts.at(0).size(), 2000);
    QCOMPARE(texts.at(1).size(), 500);
    QCOMPARE(texts.at(2), QStringLiteral("b"));
    QCOMPARE(result.extra.value(QStringLiteral("chunks")).toInt(), 3);
}

void BergamotBackendTest::cancelBetweenChunksStopsTranslation()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));

    std::atomic_bool cancelled{false};
    state->cancelAfter = &cancelled;
    state->cancelAfterCall = 1;
    const JobResult result = runText(
        backend, QStringLiteral("one\n\ntwo\n\nthree"), cancelled);

    QCOMPARE(result.error, ErrorCode::Cancelled);
    QVERIFY(result.text.isEmpty());
    QCOMPARE(state->translatedTexts(), QStringList{QStringLiteral("one")});
}

void BergamotBackendTest::cancelBeforeWorkReturnsCancelled()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));

    std::atomic_bool cancelled{true};
    const JobResult result = runText(backend, QStringLiteral("hello"), cancelled);

    QCOMPARE(result.error, ErrorCode::Cancelled);
    QVERIFY(state->translatedTexts().isEmpty());
}

void BergamotBackendTest::inputAtCapIsAccepted()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));

    std::atomic_bool cancelled{false};
    const JobResult result =
        runText(backend, QString(20000, QLatin1Char('a')), cancelled);

    QCOMPARE(result.error, ErrorCode::None);
    QCOMPARE(result.extra.value(QStringLiteral("chunks")).toInt(), 10);
    QCOMPARE(state->translatedTexts().size(), 10);
}

void BergamotBackendTest::inputOverCapIsRejected()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));

    std::atomic_bool cancelled{false};
    const JobResult result =
        runText(backend, QString(20001, QLatin1Char('a')), cancelled);

    QCOMPARE(result.error, ErrorCode::InputTooLarge);
    QVERIFY(result.text.isEmpty());
    QVERIFY(state->translatedTexts().isEmpty());
}

void BergamotBackendTest::runWithoutModelsIsModelMissing()
{
    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });

    std::atomic_bool cancelled{false};
    const JobResult result = runText(backend, QStringLiteral("hello"), cancelled);

    QCOMPARE(result.error, ErrorCode::ModelMissing);
    QVERIFY(state->translatedTexts().isEmpty());
}

void BergamotBackendTest::unloadForgetsLoadedModels()
{
    QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString dir = temp.filePath(QStringLiteral("direct"));
    QVERIFY(writeModel(dir, QStringLiteral("lt-de"), QStringLiteral("lt"),
                       QStringLiteral("de")));

    const auto state = std::make_shared<FakeState>();
    BergamotBackend backend([state] {
        return std::make_unique<FakeTranslationEngine>(state);
    });
    QString error;
    QVERIFY2(backend.load(dir, Capability::Translation, 0, &error),
             qPrintable(error));
    backend.unload();

    std::atomic_bool cancelled{false};
    const JobResult result = runText(backend, QStringLiteral("hello"), cancelled);

    QCOMPARE(result.error, ErrorCode::ModelMissing);
    QVERIFY(state->translatedTexts().isEmpty());
}

QTEST_GUILESS_MAIN(BergamotBackendTest)
#include "BergamotBackendTest.moc"
