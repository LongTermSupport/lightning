#include "ai/runtime/RuntimeMain.h"

#include "ai/runtime/AiFrame.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace lightning::ai::runtime {

namespace {

struct Output {
    std::mutex mutex;
};

using OutputPtr = std::shared_ptr<Output>;

bool writeFrame(const OutputPtr &output, const QJsonObject &header,
                const QByteArray &payload = {})
{
    const QByteArray frame = encodeFrame(header, payload);
    if (frame.isEmpty())
        return false;
    std::lock_guard<std::mutex> lock(output->mutex);
    if (std::fwrite(frame.constData(), 1, size_t(frame.size()), stdout)
        != size_t(frame.size()))
        return false;
    std::fflush(stdout);
    return true;
}

constexpr qsizetype kResultHeaderBudget = kMaxHeaderBytes - 512;
constexpr qsizetype kScalarBytes = 512;
constexpr qsizetype kExtraBytes = 2048;

qsizetype encodedSize(const QJsonObject &object)
{
    return QJsonDocument(object).toJson(QJsonDocument::Compact).size();
}

QString utf8Prefix(const QString &text, qsizetype maxBytes)
{
    const QByteArray bytes = text.toUtf8();
    if (bytes.size() <= maxBytes)
        return text;
    qsizetype keep = qBound<qsizetype>(qsizetype(0), maxBytes, bytes.size());
    while (keep > 0 && keep < bytes.size()
           && (quint8(bytes.at(keep)) & 0xc0) == 0x80) {
        --keep;
    }
    return QString::fromUtf8(bytes.constData(), keep);
}

QString scalar(const QString &value)
{
    return utf8Prefix(value, kScalarBytes);
}

QJsonObject buildHeader(const JobResult &result, qint64 job, const QString &text,
                        int segmentCount, const QJsonObject &extra)
{
    QJsonObject header;
    header.insert(QStringLiteral("job"), QJsonValue(double(job)));
    header.insert(QStringLiteral("ok"), result.error == ErrorCode::None);
    header.insert(QStringLiteral("text"), text);
    header.insert(QStringLiteral("language"), scalar(result.language));
    header.insert(QStringLiteral("confidence"), result.confidence);
    header.insert(QStringLiteral("extra"), extra);
    if (result.error != ErrorCode::None)
        header.insert(QStringLiteral("error"), errorId(result.error));
    if (!result.engineId.isEmpty())
        header.insert(QStringLiteral("engine"), scalar(result.engineId));
    if (!result.engineVersion.isEmpty())
        header.insert(QStringLiteral("engineVersion"), scalar(result.engineVersion));
    if (!result.modelId.isEmpty())
        header.insert(QStringLiteral("model"), scalar(result.modelId));

    QJsonArray segments;
    const int count = qMin(segmentCount, int(result.segments.size()));
    for (int index = 0; index < count; ++index) {
        const Segment &segment = result.segments.at(index);
        QJsonObject entry;
        entry.insert(QStringLiteral("startMs"), segment.startMs);
        entry.insert(QStringLiteral("endMs"), segment.endMs);
        entry.insert(QStringLiteral("text"), segment.text);
        entry.insert(QStringLiteral("confidence"), segment.confidence);
        segments.append(entry);
    }
    header.insert(QStringLiteral("segments"), segments);
    return header;
}

} // namespace

QJsonObject resultHeader(const JobResult &result, qint64 job)
{
    QJsonObject extra = result.extra;
    if (encodedSize(extra) > kExtraBytes)
        extra = QJsonObject{{QStringLiteral("truncated"), true}};

    QJsonObject header =
        buildHeader(result, job, result.text, int(result.segments.size()), extra);
    if (encodedSize(header) <= kResultHeaderBudget)
        return header;

    extra.insert(QStringLiteral("truncated"), true);
    const QByteArray fullText = result.text.toUtf8();
    qsizetype low = 0;
    qsizetype high = fullText.size();
    while (low < high) {
        const qsizetype middle = (low + high + 1) / 2;
        const QJsonObject candidate =
            buildHeader(result, job, utf8Prefix(result.text, middle), 0, extra);
        if (encodedSize(candidate) <= kResultHeaderBudget)
            low = middle;
        else
            high = middle - 1;
    }
    const QString text = utf8Prefix(result.text, low);

    int segmentLow = 0;
    int segmentHigh = int(result.segments.size());
    while (segmentLow < segmentHigh) {
        const int middle = (segmentLow + segmentHigh + 1) / 2;
        const QJsonObject candidate = buildHeader(result, job, text, middle, extra);
        if (encodedSize(candidate) <= kResultHeaderBudget)
            segmentLow = middle;
        else
            segmentHigh = middle - 1;
    }

    header = buildHeader(result, job, text, segmentLow, extra);
    if (encodedSize(header) <= kResultHeaderBudget)
        return header;

    QJsonObject fallback;
    fallback.insert(QStringLiteral("job"), QJsonValue(double(job)));
    fallback.insert(QStringLiteral("ok"), result.error == ErrorCode::None);
    fallback.insert(QStringLiteral("text"), QString());
    fallback.insert(QStringLiteral("segments"), QJsonArray{});
    fallback.insert(QStringLiteral("extra"),
                    QJsonObject{{QStringLiteral("truncated"), true}});
    if (result.error != ErrorCode::None)
        fallback.insert(QStringLiteral("error"), errorId(result.error));
    return fallback;
}

int runtimeMain(int argc, char **argv, std::unique_ptr<EngineBackend> backend)
{
    Q_UNUSED(argc);
    Q_UNUSED(argv);
    if (!backend)
        return 2;

#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif

    const auto output = std::make_shared<Output>();
    auto backendPtr = std::shared_ptr<EngineBackend>(std::move(backend));
    FrameReader reader;
    std::thread runThread;
    std::shared_ptr<std::atomic_bool> runCancelled;
    std::atomic_bool runActive{false};
    qint64 runJob = 0;
    char buffer[64 * 1024];

    while (true) {
        // read(2), not fread: stdio keeps reading a pipe until the full
        // buffer is filled, so a request would sit unprocessed.
#ifdef _WIN32
        const int got = _read(_fileno(stdin), buffer, int(sizeof(buffer)));
#else
        const ssize_t got = ::read(STDIN_FILENO, buffer, sizeof(buffer));
#endif
        if (got <= 0)
            break;
        reader.feed(QByteArray(buffer, int(got)));

        while (auto frame = reader.next()) {
            const QJsonObject header = frame->header;
            const QString op = header.value(QStringLiteral("op")).toString();
            const QJsonValue requestId = header.value(QStringLiteral("re"));

            auto reply = [&](QJsonObject object, const QByteArray &payload = {}) {
                if (!requestId.isUndefined())
                    object.insert(QStringLiteral("re"), requestId);
                writeFrame(output, object, payload);
            };

            if (op == QLatin1String("hello")) {
                reply(backendPtr->hello());
                continue;
            }
            if (op == QLatin1String("probe")) {
                const auto capability =
                    capabilityFromId(header.value(QStringLiteral("capability")).toString());
                if (!capability) {
                    reply(QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("unsupported_format")}});
                    continue;
                }
                reply(backendPtr->probe(
                    header.value(QStringLiteral("modelPath")).toString(), *capability));
                continue;
            }
            if (op == QLatin1String("load")) {
                const auto capability =
                    capabilityFromId(header.value(QStringLiteral("capability")).toString());
                if (!capability) {
                    reply(QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("unsupported_format")}});
                    continue;
                }
                const int threads = header.value(QStringLiteral("threads")).toInt(0);
                const QJsonArray models = header.value(QStringLiteral("models")).toArray();
                QString error;
                bool ok = true;
                if (!models.isEmpty()) {
                    QStringList paths;
                    for (const QJsonValue &model : models)
                        paths.append(model.toString());
                    ok = backendPtr->loadModels(paths, *capability, threads, &error);
                } else {
                    ok = backendPtr->load(
                        header.value(QStringLiteral("modelPath")).toString(), *capability,
                        threads, &error);
                }
                QJsonObject object{{QStringLiteral("ok"), ok}};
                if (!ok) {
                    object.insert(QStringLiteral("error"),
                                  error.isEmpty() ? QStringLiteral("engine_failed") : error);
                }
                reply(object);
                continue;
            }
            if (op == QLatin1String("unload")) {
                if (runActive.load() && runCancelled)
                    runCancelled->store(true);
                if (runThread.joinable())
                    runThread.join();
                runActive.store(false);
                backendPtr->unload();
                reply(QJsonObject{{QStringLiteral("ok"), true}});
                continue;
            }
            if (op == QLatin1String("cancel")) {
                const qint64 job = header.value(QStringLiteral("job")).toInteger();
                if (runActive.load() && runCancelled && job == runJob)
                    runCancelled->store(true);
                continue;
            }
            if (op == QLatin1String("shutdown")) {
                if (runActive.load() && runCancelled)
                    runCancelled->store(true);
                if (runThread.joinable())
                    runThread.join();
                runActive.store(false);
                backendPtr->unload();
                reply(QJsonObject{{QStringLiteral("ok"), true}});
                std::fflush(stdout);
                return 0;
            }
            if (op == QLatin1String("run")) {
                const auto capability =
                    capabilityFromId(header.value(QStringLiteral("capability")).toString());
                if (!capability) {
                    reply(QJsonObject{{QStringLiteral("job"), header.value(QStringLiteral("job"))},
                           {QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("unsupported_format")}});
                    continue;
                }
                const qint64 job = header.value(QStringLiteral("job")).toInteger();
                if (runActive.load()) {
                    JobResult busy;
                    busy.capability = *capability;
                    busy.error = ErrorCode::Busy;
                    writeFrame(output, resultHeader(busy, job));
                    continue;
                }
                const QJsonObject params =
                    header.value(QStringLiteral("params")).toObject();
                const QJsonObject payloadInfo =
                    header.value(QStringLiteral("payloadInfo")).toObject();
                QByteArray payload = frame->payload;
                if (runThread.joinable())
                    runThread.join();
                auto cancellation = std::make_shared<std::atomic_bool>(false);
                runCancelled = cancellation;
                runJob = job;
                runActive.store(true);

                auto lastProgress = std::make_shared<std::chrono::steady_clock::time_point>(
                    std::chrono::steady_clock::now()
                    - std::chrono::milliseconds(1000));
                auto progress = [output, job, lastProgress](double fraction) {
                    const auto now = std::chrono::steady_clock::now();
                    if (fraction < 1.0
                        && now - *lastProgress < std::chrono::milliseconds(100))
                        return;
                    *lastProgress = now;
                    writeFrame(output,
                               QJsonObject{{QStringLiteral("job"), QJsonValue(double(job))},
                                {QStringLiteral("fraction"), fraction}});
                };
                auto partial = [output, job](const QString &text) {
                    writeFrame(output,
                               QJsonObject{{QStringLiteral("job"), QJsonValue(double(job))},
                                {QStringLiteral("text"), text}});
                };
                RunContext context{*cancellation, std::move(progress),
                                   std::move(partial)};
                runThread = std::thread(
                    [backendPtr, capability = *capability, params, payloadInfo,
                     payload = std::move(payload), context, output, job,
                     cancellation, &runActive]() {
                        JobResult result;
                        try {
                            result = backendPtr->run(capability, params, payloadInfo,
                                                     payload, context);
                        } catch (...) {
                            result.capability = capability;
                            result.error = ErrorCode::EngineFailed;
                        }
                        writeFrame(output, resultHeader(result, job));
                        runActive.store(false);
                    });
                continue;
            }

            reply(QJsonObject{{QStringLiteral("ok"), false},
                   {QStringLiteral("error"), QStringLiteral("engine_failed")}});
        }

        if (reader.failed()) {
            if (runActive.load() && runCancelled)
                runCancelled->store(true);
            if (runThread.joinable())
                runThread.join();
            runActive.store(false);
            backendPtr->unload();
            return 2;
        }
    }

    if (runActive.load() && runCancelled)
        runCancelled->store(true);
    if (runThread.joinable())
        runThread.join();
    runActive.store(false);
    backendPtr->unload();
    return 0;
}

} // namespace lightning::ai::runtime
