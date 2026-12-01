#include "ai/runtime/RuntimeMain.h"

#include "ai/runtime/AiFrame.h"

#include <QJsonArray>
#include <QJsonValue>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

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

constexpr qsizetype kMaxQueuedTasks = 4;
constexpr qsizetype kMaxQueuedBytes = 256 * 1024 * 1024;

struct RunTask {
    enum class Kind { Run, Load, Probe, Unload };

    Kind kind = Kind::Run;
    qint64 job = 0;
    QJsonValue requestId;
    Capability capability = Capability::Transcription;
    QString modelPath;
    QStringList models;
    int threads = 0;
    QJsonObject params;
    QJsonObject payloadInfo;
    QByteArray payload;
};

// A single worker runs admitted work in arrival order: inference, then model
// transitions, so a later load or unload cannot overtake a decode.
struct RunQueue {
    std::mutex mutex;
    std::condition_variable changed;
    std::deque<RunTask> tasks;
    std::unordered_map<qint64, std::shared_ptr<std::atomic_bool>> cancellations;
    qsizetype queuedBytes = 0;
    bool busy = false;
    bool stopping = false;
};

QJsonObject replyHeader(const QJsonValue &requestId, QJsonObject object)
{
    if (!requestId.isUndefined())
        object.insert(QStringLiteral("re"), requestId);
    return object;
}

void startRunWorker(const std::shared_ptr<EngineBackend> &backend,
                    const OutputPtr &output, const std::shared_ptr<RunQueue> &queue)
{
    std::thread([backend, output, queue] {
        std::unique_lock<std::mutex> lock(queue->mutex);
        while (true) {
            queue->changed.wait(lock, [&queue] {
                return queue->stopping || !queue->tasks.empty();
            });
            if (queue->tasks.empty())
                return;
            RunTask task = std::move(queue->tasks.front());
            queue->tasks.pop_front();
            queue->busy = true;
            std::shared_ptr<std::atomic_bool> cancelled;
            if (task.kind == RunTask::Kind::Run) {
                queue->queuedBytes -= task.payload.size();
                const auto flag = queue->cancellations.find(task.job);
                if (flag != queue->cancellations.end())
                    cancelled = flag->second;
            }
            lock.unlock();

            if (task.kind == RunTask::Kind::Load) {
                QString error;
                bool ok = true;
                for (const QString &model : std::as_const(task.models)) {
                    if (!backend->load(model, task.capability, task.threads, &error)) {
                        ok = false;
                        break;
                    }
                }
                if (task.models.isEmpty())
                    ok = backend->load(task.modelPath, task.capability,
                                       task.threads, &error);
                QJsonObject object{{QStringLiteral("ok"), ok}};
                if (!ok) {
                    object.insert(QStringLiteral("error"),
                                  error.isEmpty() ? QStringLiteral("engine_failed")
                                                  : error);
                }
                writeFrame(output, replyHeader(task.requestId, object));
            } else if (task.kind == RunTask::Kind::Probe) {
                writeFrame(output, replyHeader(
                    task.requestId,
                    backend->probe(task.modelPath, task.capability)));
            } else if (task.kind == RunTask::Kind::Unload) {
                backend->unload();
                writeFrame(output, replyHeader(
                    task.requestId, QJsonObject{{QStringLiteral("ok"), true}}));
            } else {
                if (!cancelled) {
                    lock.lock();
                    queue->busy = false;
                    queue->changed.notify_all();
                    continue;
                }
                const qint64 job = task.job;
                auto lastProgress =
                    std::make_shared<std::chrono::steady_clock::time_point>(
                        std::chrono::steady_clock::now()
                        - std::chrono::milliseconds(1000));
                auto progress = [output, job, lastProgress](double fraction) {
                    const auto now = std::chrono::steady_clock::now();
                    if (fraction < 1.0
                        && now - *lastProgress < std::chrono::milliseconds(100))
                        return;
                    *lastProgress = now;
                    writeFrame(output,
                               QJsonObject{
                                   {QStringLiteral("job"), QJsonValue(double(job))},
                                   {QStringLiteral("fraction"), fraction}});
                };
                auto partial = [output, job](const QString &text) {
                    writeFrame(output,
                               QJsonObject{
                                   {QStringLiteral("job"), QJsonValue(double(job))},
                                   {QStringLiteral("text"), text}});
                };
                RunContext context{*cancelled, std::move(progress),
                                   std::move(partial)};
                const JobResult result = backend->run(
                    task.capability, task.params, task.payloadInfo, task.payload,
                    context);
                writeFrame(output, resultHeader(result, job));
                lock.lock();
                queue->cancellations.erase(job);
                queue->busy = false;
                queue->changed.notify_all();
                continue;
            }
            lock.lock();
            queue->busy = false;
            queue->changed.notify_all();
        }
    }).detach();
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
    auto runs = std::make_shared<RunQueue>();
    startRunWorker(backendPtr, output, runs);
    FrameReader reader;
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
            const auto enqueueControl = [&](RunTask task) {
                std::unique_lock<std::mutex> lock(runs->mutex);
                if (runs->tasks.size() >= kMaxQueuedTasks) {
                    lock.unlock();
                    reply(QJsonObject{{QStringLiteral("ok"), false},
                           {QStringLiteral("error"), QStringLiteral("queue_full")}});
                    return;
                }
                runs->tasks.push_back(std::move(task));
                lock.unlock();
                runs->changed.notify_one();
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
                RunTask task;
                task.kind = RunTask::Kind::Probe;
                task.requestId = requestId;
                task.capability = *capability;
                task.modelPath = header.value(QStringLiteral("modelPath")).toString();
                enqueueControl(std::move(task));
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
                RunTask task;
                task.kind = RunTask::Kind::Load;
                task.requestId = requestId;
                task.capability = *capability;
                task.threads = header.value(QStringLiteral("threads")).toInt(0);
                task.modelPath = header.value(QStringLiteral("modelPath")).toString();
                for (const QJsonValue &model :
                     header.value(QStringLiteral("models")).toArray())
                    task.models.append(model.toString());
                enqueueControl(std::move(task));
                continue;
            }
            if (op == QLatin1String("unload")) {
                RunTask task;
                task.kind = RunTask::Kind::Unload;
                task.requestId = requestId;
                enqueueControl(std::move(task));
                continue;
            }
            if (op == QLatin1String("cancel")) {
                const qint64 job = header.value(QStringLiteral("job")).toInteger();
                std::lock_guard<std::mutex> lock(runs->mutex);
                const auto it = runs->cancellations.find(job);
                if (it != runs->cancellations.end())
                    it->second->store(true);
                continue;
            }
            if (op == QLatin1String("shutdown")) {
                {
                    std::unique_lock<std::mutex> lock(runs->mutex);
                    runs->stopping = true;
                    runs->changed.notify_all();
                    runs->changed.wait(lock, [&runs] {
                        return runs->tasks.empty() && !runs->busy;
                    });
                }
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
                RunTask task;
                task.kind = RunTask::Kind::Run;
                task.job = header.value(QStringLiteral("job")).toInteger();
                task.capability = *capability;
                task.params = header.value(QStringLiteral("params")).toObject();
                task.payloadInfo = header.value(QStringLiteral("payloadInfo")).toObject();
                task.payload = frame->payload;

                QString refusal;
                {
                    std::lock_guard<std::mutex> lock(runs->mutex);
                    if (runs->cancellations.contains(task.job)) {
                        refusal = QStringLiteral("duplicate_job");
                    } else if (runs->tasks.size() >= kMaxQueuedTasks
                               || runs->queuedBytes + task.payload.size()
                                   > kMaxQueuedBytes) {
                        refusal = QStringLiteral("queue_full");
                    } else {
                        runs->cancellations[task.job] =
                            std::make_shared<std::atomic_bool>(false);
                        runs->queuedBytes += task.payload.size();
                        runs->tasks.push_back(std::move(task));
                    }
                }
                if (!refusal.isEmpty()) {
                    writeFrame(output,
                               QJsonObject{
                                   {QStringLiteral("job"),
                                    header.value(QStringLiteral("job"))},
                                   {QStringLiteral("ok"), false},
                                   {QStringLiteral("error"), refusal}});
                    continue;
                }
                runs->changed.notify_one();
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
