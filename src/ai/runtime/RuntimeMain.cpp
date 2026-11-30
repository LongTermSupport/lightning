#include "ai/runtime/RuntimeMain.h"

#include "ai/runtime/AiFrame.h"

#include <QJsonArray>
#include <QJsonValue>

#include <chrono>
#include <cstdio>
#include <limits>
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

bool requestIdValue(const QJsonValue &value, qint64 *id)
{
    constexpr qint64 invalid = std::numeric_limits<qint64>::min();
    const qint64 parsed = value.toInteger(invalid);
    if (parsed == invalid || parsed <= 0)
        return false;
    *id = parsed;
    return true;
}

QJsonObject resultHeader(const JobResult &result, qint64 job)
{
    QJsonObject header;
    header.insert(QStringLiteral("job"), QJsonValue(double(job)));
    header.insert(QStringLiteral("ok"), result.error == ErrorCode::None);
    header.insert(QStringLiteral("text"), result.text);
    header.insert(QStringLiteral("language"), result.language);
    header.insert(QStringLiteral("confidence"), result.confidence);
    header.insert(QStringLiteral("extra"), result.extra);
    if (result.error != ErrorCode::None)
        header.insert(QStringLiteral("error"), errorId(result.error));
    if (!result.engineId.isEmpty())
        header.insert(QStringLiteral("engine"), result.engineId);
    if (!result.engineVersion.isEmpty())
        header.insert(QStringLiteral("engineVersion"), result.engineVersion);
    if (!result.modelId.isEmpty())
        header.insert(QStringLiteral("model"), result.modelId);

    QJsonArray segments;
    for (const Segment &segment : result.segments) {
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
    auto backendMutex = std::make_shared<std::mutex>();
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    auto currentJob = std::make_shared<std::atomic<qint64>>(0);
    auto runActive = std::make_shared<std::atomic_bool>(false);
    FrameReader reader;
    qint64 lastRequestId = 0;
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

            if (!requestId.isUndefined()) {
                qint64 id = 0;
                if (!requestIdValue(requestId, &id)) {
                    reply(QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("invalid_request")}});
                    continue;
                }
                if (id <= lastRequestId) {
                    reply(QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("duplicate_request")}});
                    continue;
                }
                lastRequestId = id;
            }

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
                const QString modelPath =
                    header.value(QStringLiteral("modelPath")).toString();
                std::thread([backendPtr, backendMutex, output, requestId, modelPath,
                             capability = *capability] {
                    QJsonObject object;
                    {
                        std::lock_guard<std::mutex> lock(*backendMutex);
                        object = backendPtr->probe(modelPath, capability);
                    }
                    if (!requestId.isUndefined())
                        object.insert(QStringLiteral("re"), requestId);
                    writeFrame(output, object);
                }).detach();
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
                const QString modelPath =
                    header.value(QStringLiteral("modelPath")).toString();
                std::thread([backendPtr, backendMutex, output, requestId, capability =
                                 *capability, threads, models, modelPath] {
                    QString error;
                    bool ok = true;
                    {
                        std::lock_guard<std::mutex> lock(*backendMutex);
                        if (!models.isEmpty()) {
                            for (const QJsonValue &model : models) {
                                if (!backendPtr->load(model.toString(), capability, threads,
                                                      &error)) {
                                    ok = false;
                                    break;
                                }
                            }
                        } else {
                            ok = backendPtr->load(modelPath, capability, threads, &error);
                        }
                    }
                    QJsonObject object{{QStringLiteral("ok"), ok}};
                    if (!ok) {
                        object.insert(QStringLiteral("error"),
                                      error.isEmpty() ? QStringLiteral("engine_failed")
                                                      : error);
                    }
                    if (!requestId.isUndefined())
                        object.insert(QStringLiteral("re"), requestId);
                    writeFrame(output, object);
                }).detach();
                continue;
            }
            if (op == QLatin1String("unload")) {
                std::thread([backendPtr, backendMutex, output, requestId] {
                    {
                        std::lock_guard<std::mutex> lock(*backendMutex);
                        backendPtr->unload();
                    }
                    QJsonObject object{{QStringLiteral("ok"), true}};
                    if (!requestId.isUndefined())
                        object.insert(QStringLiteral("re"), requestId);
                    writeFrame(output, object);
                }).detach();
                continue;
            }
            if (op == QLatin1String("cancel")) {
                const qint64 job = header.value(QStringLiteral("job")).toInteger();
                if (job != 0 && job == currentJob->load())
                    cancelled->store(true);
                continue;
            }
            if (op == QLatin1String("shutdown")) {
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
                if (runActive->exchange(true)) {
                    reply(QJsonObject{
                        {QStringLiteral("job"), QJsonValue(double(job))},
                        {QStringLiteral("ok"), false},
                        {QStringLiteral("error"), errorId(ErrorCode::Busy)}});
                    continue;
                }
                const QJsonObject params =
                    header.value(QStringLiteral("params")).toObject();
                const QJsonObject payloadInfo =
                    header.value(QStringLiteral("payloadInfo")).toObject();
                QByteArray payload = frame->payload;
                currentJob->store(job);
                cancelled->store(false);

                auto lastProgress = std::make_shared<std::chrono::steady_clock::time_point>(
                    std::chrono::steady_clock::now()
                    - std::chrono::milliseconds(1000));
                auto progress = [output, job, lastProgress](double fraction) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now - *lastProgress < std::chrono::milliseconds(100))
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
                std::thread([backendPtr, backendMutex, capability = *capability, params,
                             payloadInfo, payload = std::move(payload), cancelled,
                             progress = std::move(progress),
                             partial = std::move(partial), output, job, currentJob,
                             runActive]() {
                    RunContext context{*cancelled, std::move(progress),
                                       std::move(partial)};
                    JobResult result;
                    {
                        std::lock_guard<std::mutex> lock(*backendMutex);
                        result = backendPtr->run(capability, params, payloadInfo, payload,
                                                 context);
                    }
                    // Clear the active job before publishing so a run accepted
                    // from the next read batch cannot be overwritten.
                    currentJob->store(0);
                    runActive->store(false);
                    if (!writeFrame(output, resultHeader(result, job))) {
                        JobResult fallback;
                        fallback.capability = capability;
                        fallback.error = ErrorCode::InputTooLarge;
                        writeFrame(output, resultHeader(fallback, job));
                    }
                }).detach();
                continue;
            }

            reply(QJsonObject{{QStringLiteral("ok"), false},
                   {QStringLiteral("error"), QStringLiteral("engine_failed")}});
        }

        if (reader.failed())
            return 2;
    }

    return 0;
}

} // namespace lightning::ai::runtime
