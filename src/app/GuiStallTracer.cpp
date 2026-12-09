#include "GuiStallTracer.h"

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QLoggingCategory>
#include <QObject>
#include <QThread>
#include <QTimer>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

Q_LOGGING_CATEGORY(lcGuiStall, "lightning.guistall")

namespace stalltrace {
namespace {

using Clock = std::chrono::steady_clock;

constexpr int kDefaultThresholdMs = 250;
constexpr int kMinThresholdMs = 50;
constexpr int kBeatIntervalMs = 25;
constexpr int kWatchdogIntervalMs = 50;

std::atomic<qint64> g_lastBeatNs{0};
std::atomic<const char *> g_category{nullptr};

std::atomic<int> g_stallCount{0};
std::atomic<qint64> g_lastStallMs{0};
std::atomic<qint64> g_maxStallMs{0};
std::atomic<const char *> g_lastStallCategory{nullptr};

std::atomic<bool> g_installed{false};
std::atomic<QThread *> g_guiThread{nullptr};

std::thread g_watchdog;
std::mutex g_stopMutex;
std::condition_variable g_stopCv;
bool g_stopRequested = false;

constexpr int kMaxDumps = 3;
constexpr qint64 kJsEndedMs = 250;
constexpr qint64 kDefaultDumpRssMb = 1024;
std::atomic<int> g_dumpCount{0};
std::atomic<bool> g_interrupting{false};
std::atomic<bool> g_releaseOnGuiTurn{false};
std::vector<std::pair<const void *, std::function<void(bool)>>> g_hooks;

class BeatHost;
BeatHost *g_host = nullptr;

void stopWatchdog();

class BeatHost : public QObject
{
public:
    using QObject::QObject;
    ~BeatHost() override
    {
        g_host = nullptr;
        stopWatchdog();
    }
};

qint64 nowNs()
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               Clock::now().time_since_epoch())
        .count();
}

qint64 anonRssKb()
{
    QFile status(QStringLiteral("/proc/self/status"));
    if (!status.open(QIODevice::ReadOnly))
        return -1;
    const QList<QByteArray> lines = status.readAll().split('\n');
    for (const QByteArray &line : lines) {
        if (line.startsWith("RssAnon:"))
            return line.mid(8).trimmed().split(' ').value(0).toLongLong();
    }
    return -1;
}

int dumpSecondsFromEnvironment()
{
    bool ok = false;
    const int parsed = qgetenv("LIGHTNING_GUI_STALL_DUMP").toInt(&ok);
    return ok && parsed >= 1 ? parsed : 0;
}

qint64 dumpRssLimitKb()
{
    bool ok = false;
    const qint64 parsed = qgetenv("LIGHTNING_GUI_STALL_DUMP_RSS_MB").toLongLong(&ok);
    return (ok && parsed >= 1 ? parsed : kDefaultDumpRssMb) * 1024;
}

// Called with g_stopMutex held, from the watchdog thread.
void interruptEngines(bool on)
{
    for (const auto &hook : g_hooks)
        hook.second(on);
}

void dump(const char *why, qint64 silentMs, const char *category, qint64 rssKb,
          qint64 growthKb)
{
    qCWarning(lcGuiStall).nospace()
        << "STALL DUMP (" << why << "): gui silent " << silentMs
        << " ms, category=" << (category ? category : "unattributed")
        << ", anon rss " << rssKb << " kB, growth " << growthKb
        << " kB in the last minute, " << g_hooks.size()
        << " interrupt hook(s) fired";
    g_dumpCount.fetch_add(1, std::memory_order_relaxed);
}

void watchdogLoop(qint64 thresholdNs, bool traceStalls, qint64 dumpNs,
                  qint64 rssLimitKb)
{
    qint64 beatAtStallStart = 0;
    const char *categoryAtStall = nullptr;
    bool inStall = false;
    bool dumpedThisStall = false;
    bool interrupted = false;
    bool interruptedForStall = false;
    qint64 interruptedAt = 0;
    qint64 holdUntil = 0;
    qint64 beatAtInterrupt = 0;
    qint64 nextSampleNs = 0;
    qint64 lastMemoryDumpNs = nowNs() - 61000000000;
    std::deque<std::pair<qint64, qint64>> samples;
    std::unique_lock<std::mutex> lock(g_stopMutex);
    while (!g_stopRequested) {
        g_stopCv.wait_for(lock,
                          std::chrono::milliseconds(kWatchdogIntervalMs));
        if (g_stopRequested)
            break;
        const qint64 lastBeat = g_lastBeatNs.load(std::memory_order_relaxed);
        if (lastBeat == 0)
            continue;
        if (dumpNs > 0) {
            const qint64 now = nowNs();
            const qint64 silent = now - lastBeat;
            if (silent < 100000000)
                dumpedThisStall = false;
            const auto growthFor = [&samples](qint64 rssNow) {
                qint64 low = rssNow;
                for (const auto &sample : samples)
                    low = std::min(low, sample.second);
                return rssNow - low;
            };
            qint64 rss = -1;
            if (now >= nextSampleNs) {
                nextSampleNs = now + 1000000000;
                rss = anonRssKb();
                if (rss >= 0) {
                    samples.emplace_back(now, rss);
                    while (samples.front().first < now - 60000000000)
                        samples.pop_front();
                }
            }
            const qint64 growth = rss >= 0 ? growthFor(rss) : 0;
            const bool canDump =
                g_dumpCount.load(std::memory_order_relaxed) < kMaxDumps;
            if (canDump && !dumpedThisStall && silent > dumpNs) {
                dumpedThisStall = true;
                if (rss < 0)
                    rss = anonRssKb();
                g_interrupting.store(true);
                g_releaseOnGuiTurn.store(true);
                dump("gui thread silent", silent / 1000000,
                     g_category.load(std::memory_order_relaxed), rss,
                     rss >= 0 ? growthFor(rss) : 0);
                interruptEngines(true);
                interrupted = true;
                interruptedForStall = true;
                interruptedAt = now;
                holdUntil = now;
                beatAtInterrupt = lastBeat;
            } else if (canDump && rss >= 0 && growth >= rssLimitKb
                       && now - lastMemoryDumpNs > 60000000000) {
                lastMemoryDumpNs = now;
                g_interrupting.store(true);
                g_releaseOnGuiTurn.store(false);
                dump("anonymous memory growth", silent / 1000000,
                     g_category.load(std::memory_order_relaxed), rss, growth);
                interruptEngines(true);
                interrupted = true;
                interruptedForStall = false;
                interruptedAt = now;
                holdUntil = now + 1000000000;
                beatAtInterrupt = lastBeat;
            }
            if (interrupted && now >= holdUntil
                && (lastBeat != beatAtInterrupt
                    || now - interruptedAt > 5000000000)) {
                interruptEngines(false);
                g_interrupting.store(false);
                interrupted = false;
                if (interruptedForStall) {
                    // The interpreter polls the flag at every instruction, so JS ends within
                    // milliseconds; a later end was the stall finishing by itself.
                    if (lastBeat == beatAtInterrupt) {
                        qCWarning(lcGuiStall)
                            << "STALL DUMP result: still stalled 5 s after the interrupt, "
                               "so it is not JavaScript";
                    } else {
                        const qint64 afterMs = std::max<qint64>(0, (lastBeat - interruptedAt) / 1000000);
                        qCWarning(lcGuiStall).nospace()
                            << "STALL DUMP result: the GUI thread resumed " << afterMs
                            << " ms after the interrupt, "
                            << (afterMs <= kJsEndedMs ? "so JavaScript was running"
                                                      : "so it ended on its own and was not JavaScript");
                    }
                }
            }
        }
        if (!traceStalls)
            continue;
        if (!inStall) {
            if (nowNs() - lastBeat > thresholdNs) {
                inStall = true;
                beatAtStallStart = lastBeat;
                categoryAtStall =
                    g_category.load(std::memory_order_relaxed);
            }
        } else if (lastBeat != beatAtStallStart) {
            const qint64 stallMs =
                (lastBeat - beatAtStallStart) / 1000000;
            g_lastStallMs.store(stallMs, std::memory_order_relaxed);
            if (stallMs > g_maxStallMs.load(std::memory_order_relaxed))
                g_maxStallMs.store(stallMs, std::memory_order_relaxed);
            g_lastStallCategory.store(categoryAtStall,
                                      std::memory_order_relaxed);
            g_stallCount.fetch_add(1, std::memory_order_relaxed);
            qCWarning(lcGuiStall)
                << "GUI stall" << stallMs << "ms category="
                << (categoryAtStall ? categoryAtStall : "unattributed");
            inStall = false;
            categoryAtStall = nullptr;
        }
    }
    if (interrupted) {
        interruptEngines(false);
        g_interrupting.store(false);
    }
}

int thresholdFromEnvironment()
{
    const QByteArray raw = qgetenv("LIGHTNING_GUI_STALL_TRACE");
    bool ok = false;
    const int parsed = raw.toInt(&ok);
    if (ok && parsed >= kMinThresholdMs)
        return parsed;
    return kDefaultThresholdMs;
}

}

bool enabled()
{
    static const bool value = [] {
        const QByteArray raw = qgetenv("LIGHTNING_GUI_STALL_TRACE");
        return !raw.isEmpty() && raw != "0";
    }();
    return value;
}

bool dumpEnabled()
{
    return dumpSecondsFromEnvironment() >= 1;
}

int dumpCount()
{
    return g_dumpCount.load(std::memory_order_relaxed);
}

bool running()
{
    return g_installed.load(std::memory_order_relaxed);
}

bool releaseOnGuiTurn()
{
    return g_releaseOnGuiTurn.load(std::memory_order_relaxed);
}

bool interrupting()
{
    return g_interrupting.load(std::memory_order_relaxed);
}

void addInterruptHook(const void *key, std::function<void(bool)> hook)
{
    std::lock_guard<std::mutex> lock(g_stopMutex);
    g_hooks.emplace_back(key, std::move(hook));
}

void removeInterruptHook(const void *key)
{
    std::lock_guard<std::mutex> lock(g_stopMutex);
    g_hooks.erase(std::remove_if(g_hooks.begin(), g_hooks.end(),
                                 [key](const auto &hook) { return hook.first == key; }),
                  g_hooks.end());
}

void install(int thresholdMsOverride)
{
    const int dumpSeconds = dumpSecondsFromEnvironment();
    if (thresholdMsOverride < 0 && !enabled() && dumpSeconds < 1)
        return;
    // Without an application object the watchdog thread is never joined and
    // terminates the process at static destruction.
    if (!QCoreApplication::instance())
        return;
    if (g_installed.exchange(true))
        return;

    const int thresholdMs = thresholdMsOverride >= kMinThresholdMs
        ? thresholdMsOverride
        : thresholdFromEnvironment();

    g_guiThread.store(QCoreApplication::instance()->thread(),
                      std::memory_order_relaxed);
    auto *host = new BeatHost(QCoreApplication::instance());
    g_host = host;
    auto *beat = new QTimer(host);
    beat->setInterval(kBeatIntervalMs);
    QObject::connect(beat, &QTimer::timeout, host, [] {
        g_lastBeatNs.store(nowNs(), std::memory_order_relaxed);
    });
    beat->start();
    g_lastBeatNs.store(nowNs(), std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(g_stopMutex);
        g_stopRequested = false;
    }
    g_dumpCount.store(0);
    const bool traceStalls = thresholdMsOverride >= kMinThresholdMs || enabled();
    g_watchdog = std::thread(watchdogLoop, qint64(thresholdMs) * 1000000,
                             traceStalls, qint64(dumpSeconds) * 1000000000,
                             dumpRssLimitKb());
    if (traceStalls)
        qCInfo(lcGuiStall) << "GUI stall tracing enabled threshold_ms="
                           << thresholdMs;
    if (dumpSeconds >= 1)
        qCInfo(lcGuiStall) << "GUI stall dump armed after" << dumpSeconds << "s";
}

namespace {
void stopWatchdog()
{
    if (!g_installed.load())
        return;
    {
        std::lock_guard<std::mutex> lock(g_stopMutex);
        g_stopRequested = true;
    }
    g_stopCv.notify_all();
    if (g_watchdog.joinable())
        g_watchdog.join();
    g_installed.store(false);
    g_lastBeatNs.store(0, std::memory_order_relaxed);
}
}

void shutdown()
{
    stopWatchdog();
    if (g_host) {
        BeatHost *host = g_host;
        g_host = nullptr;
        delete host;
    }
}

int stallCount()
{
    return g_stallCount.load(std::memory_order_relaxed);
}

qint64 lastStallMs()
{
    return g_lastStallMs.load(std::memory_order_relaxed);
}

qint64 maxStallMs()
{
    return g_maxStallMs.load(std::memory_order_relaxed);
}

void resetMaxStall()
{
    g_maxStallMs.store(0, std::memory_order_relaxed);
}

QByteArray lastStallCategory()
{
    const char *category =
        g_lastStallCategory.load(std::memory_order_relaxed);
    return category ? QByteArray(category) : QByteArray();
}

namespace {
struct GuiWork {
    int calls = 0;
    qint64 bytes = 0;
};
std::mutex g_workMutex;
QHash<QByteArray, GuiWork> g_work;
}

void noteGuiWork(const char *category, qint64 bytes)
{
    const QCoreApplication *app = QCoreApplication::instance();
    if (!app || QThread::currentThread() != app->thread())
        return;
    std::lock_guard<std::mutex> lock(g_workMutex);
    GuiWork &work = g_work[QByteArray(category)];
    ++work.calls;
    work.bytes += bytes;
}

int guiWorkCalls(const char *category)
{
    std::lock_guard<std::mutex> lock(g_workMutex);
    return g_work.value(QByteArray(category)).calls;
}

qint64 guiWorkBytes(const char *category)
{
    std::lock_guard<std::mutex> lock(g_workMutex);
    return g_work.value(QByteArray(category)).bytes;
}

void resetGuiWork()
{
    std::lock_guard<std::mutex> lock(g_workMutex);
    g_work.clear();
}

Scope::Scope(const char *category)
{
    if (!g_installed.load(std::memory_order_relaxed))
        return;
    if (QThread::currentThread()
        != g_guiThread.load(std::memory_order_relaxed))
        return;
    m_active = true;
    m_previous = g_category.load(std::memory_order_relaxed);
    g_category.store(category, std::memory_order_relaxed);
}

Scope::~Scope()
{
    if (m_active)
        g_category.store(m_previous, std::memory_order_relaxed);
}

}
