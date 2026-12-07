#pragma once

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QList>
#include <QTimer>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

#include <csignal>
#include <pthread.h>

namespace runaway {

inline qint64 anonRssKb()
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

// Ends the process from another thread while a stall or memory runaway is still
// going; the in-process tracer only reports a stall after it has ended.
class Watchdog
{
public:
    Watchdog(int stallLimitMs, qint64 anonGrowthLimitKb)
        : m_stallLimitNs(qint64(stallLimitMs) * 1000000)
        , m_growthLimitKb(anonGrowthLimitKb)
    {
        m_guiThread = pthread_self();
        m_baselineKb = anonRssKb();
        beat();
        m_beatTimer = new QTimer;
        m_beatTimer->setInterval(20);
        QObject::connect(m_beatTimer, &QTimer::timeout, m_beatTimer,
                         [this] { beat(); });
        m_beatTimer->start();
        m_thread = std::thread([this] { loop(); });
    }

    ~Watchdog()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_stop = true;
        }
        m_cv.notify_all();
        if (m_thread.joinable())
            m_thread.join();
        delete m_beatTimer;
    }

    Watchdog(const Watchdog &) = delete;
    Watchdog &operator=(const Watchdog &) = delete;

    // GUI thread only; takes a string literal. A phase change counts as a beat.
    void phase(const char *name)
    {
        m_phase.store(name);
        beat();
    }
    void rebaseline()
    {
        m_baselineKb.store(anonRssKb());
        m_peakGrowthKb.store(0);
    }
    qint64 peakGrowthKb() const { return m_peakGrowthKb.load(); }
    bool memoryMonitored() const { return m_baselineKb.load() >= 0; }

private:
    static qint64 nowNs()
    {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    }

    void beat() { m_lastBeatNs.store(nowNs()); }

    // SIGABRT goes to the GUI thread, so QtTest's crash handler prints where it is
    // stuck. No allocation here: the process may be out of memory.
    void die(const char *why, qint64 stalledMs, qint64 nowKb)
    {
        const qint64 baseline = m_baselineKb.load();
        char text[512];
        std::snprintf(text, sizeof text,
                      "RUNAWAY WATCHDOG: %s\n"
                      "  phase: %s\n"
                      "  gui thread silent for: %lld ms\n"
                      "  anon rss: %lld kB (baseline %lld kB, growth %lld kB, "
                      "limit %lld kB)\n",
                      why, m_phase.load() ? m_phase.load() : "(none)",
                      static_cast<long long>(stalledMs),
                      static_cast<long long>(nowKb),
                      static_cast<long long>(baseline),
                      static_cast<long long>(nowKb - baseline),
                      static_cast<long long>(m_growthLimitKb));
        std::fputs(text, stderr);
        std::fflush(stderr);
        pthread_kill(m_guiThread, SIGABRT);
        std::this_thread::sleep_for(std::chrono::seconds(5));
        std::abort();
    }

    void loop()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        while (!m_stop) {
            m_cv.wait_for(lock, std::chrono::milliseconds(100));
            if (m_stop)
                break;
            const qint64 now = anonRssKb();
            const qint64 silentNs = nowNs() - m_lastBeatNs.load();
            if (silentNs > m_stallLimitNs)
                die("GUI thread has not returned to the event loop",
                    silentNs / 1000000, now);
            const qint64 baseline = m_baselineKb.load();
            if (baseline < 0 || now < 0)
                continue;
            const qint64 growth = now - baseline;
            if (growth > m_peakGrowthKb.load())
                m_peakGrowthKb.store(growth);
            if (growth > m_growthLimitKb)
                die("anonymous memory grew past the bound", silentNs / 1000000, now);
        }
    }

    const qint64 m_stallLimitNs;
    const qint64 m_growthLimitKb;
    std::atomic<qint64> m_baselineKb{-1};
    pthread_t m_guiThread{};
    std::atomic<qint64> m_lastBeatNs{0};
    std::atomic<qint64> m_peakGrowthKb{0};
    std::atomic<const char *> m_phase{nullptr};
    QTimer *m_beatTimer = nullptr;
    std::thread m_thread;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stop = false;
};

}
