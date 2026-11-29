#include "calls/captions/CaptionAudioMixer.h"

#include <QMutexLocker>
#include <QVector>

#include <algorithm>
#include <utility>

namespace {
constexpr int kFrameBytes = CaptionAudioMixer::kFrameSamples * 2;
constexpr qint64 kMaxPendingSamples =
    CaptionAudioMixer::kMaxPendingUs * CaptionAudioMixer::kSampleRate / 1000000;
}

int CaptionAudioMixer::framesIn(const QByteArray &pcm)
{
    return int((pcm.size() / 2) / kFrameSamples);
}

void CaptionAudioMixer::push(const QString &trackKey, quint64 trackGeneration,
                             const qint16 *samples, int count, qint64 arrivalUs)
{
    if (!samples || count <= 0)
        return;

    QMutexLocker lock(&m_mutex);
    auto it = m_tracks.find(trackKey);
    if (it == m_tracks.end() || it->generation < trackGeneration) {
        Track track;
        track.generation = trackGeneration;
        track.headArrivalUs = arrivalUs;
        it = m_tracks.insert(trackKey, track);
    } else if (it->generation > trackGeneration) {
        return;
    }
    it->pcm.append(reinterpret_cast<const char *>(samples),
                   count * int(sizeof(qint16)));

    qint64 total = 0;
    for (const auto &track : std::as_const(m_tracks))
        total += track.pcm.size() / 2;
    while (total > kMaxPendingSamples) {
        auto oldest = m_tracks.end();
        for (auto candidate = m_tracks.begin(); candidate != m_tracks.end();
             ++candidate) {
            if (candidate->pcm.isEmpty())
                continue;
            if (oldest == m_tracks.end()
                || candidate->headArrivalUs < oldest->headArrivalUs) {
                oldest = candidate;
            }
        }
        if (oldest == m_tracks.end())
            break;

        const qint64 need = total - kMaxPendingSamples;
        const qint64 rounded = ((need + kFrameSamples - 1) / kFrameSamples)
            * kFrameSamples;
        const qint64 dropSamples = std::min<qint64>(
            oldest->pcm.size() / 2, std::max<qint64>(rounded, kFrameSamples));
        if (dropSamples <= 0)
            break;
        oldest->pcm.remove(0, int(dropSamples * 2));
        m_droppedSamples += quint64(dropSamples);
        total -= dropSamples;
        m_gap = true;
    }
}

void CaptionAudioMixer::removeTrack(const QString &trackKey)
{
    QMutexLocker lock(&m_mutex);
    if (m_tracks.remove(trackKey) > 0) {
        m_tainted = true;
        m_gap = true;
    }
}

QList<CaptionPcmChunk> CaptionAudioMixer::take(const CaptionStreamId &id,
                                               qint64 maxUs)
{
    QList<CaptionPcmChunk> chunks;
    if (maxUs <= 0)
        return chunks;

    QMutexLocker lock(&m_mutex);
    const qint64 maxSamples = maxUs * kSampleRate / 1000000;
    const int maxFrames = int(maxSamples / kFrameSamples);
    if (maxFrames <= 0)
        return chunks;

    int frames = 0;
    for (const auto &track : std::as_const(m_tracks))
        frames = std::max(frames, framesIn(track.pcm));
    frames = std::min(frames, maxFrames);
    if (frames <= 0)
        return chunks;

    QVector<qint16> mixed(frames * kFrameSamples, 0);
    for (auto it = m_tracks.begin(); it != m_tracks.end(); ++it) {
        const int use = std::min(frames, framesIn(it->pcm));
        if (use <= 0)
            continue;
        const auto *source =
            reinterpret_cast<const qint16 *>(it->pcm.constData());
        const int samples = use * kFrameSamples;
        for (int i = 0; i < samples; ++i) {
            const int sum = int(mixed[i]) + int(source[i]);
            mixed[i] = qint16(std::clamp(sum, -32768, 32767));
        }
        it->pcm.remove(0, samples * int(sizeof(qint16)));
        m_consumedSamples += quint64(samples);
    }

    CaptionPcmChunk chunk;
    chunk.id = id;
    chunk.pcm16 = QByteArray(reinterpret_cast<const char *>(mixed.constData()),
                             mixed.size() * int(sizeof(qint16)));
    chunk.startUs = m_outputSamples * 1000000 / kSampleRate;
    chunk.gapBefore = m_gap;
    m_gap = false;
    m_outputSamples += frames * kFrameSamples;
    chunks.append(chunk);
    return chunks;
}

void CaptionAudioMixer::clear()
{
    QMutexLocker lock(&m_mutex);
    m_tracks.clear();
    m_droppedSamples = 0;
    m_consumedSamples = 0;
    m_outputSamples = 0;
    m_gap = false;
    m_tainted = false;
}

quint64 CaptionAudioMixer::pendingUs() const
{
    QMutexLocker lock(&m_mutex);
    qint64 samples = 0;
    for (const auto &track : std::as_const(m_tracks))
        samples += track.pcm.size() / 2;
    return quint64(samples * 1000000 / kSampleRate);
}

quint64 CaptionAudioMixer::pendingSamples() const
{
    QMutexLocker lock(&m_mutex);
    qint64 samples = 0;
    for (const auto &track : std::as_const(m_tracks))
        samples += track.pcm.size() / 2;
    return quint64(samples);
}

quint64 CaptionAudioMixer::consumedSamples() const
{
    QMutexLocker lock(&m_mutex);
    return m_consumedSamples;
}

quint64 CaptionAudioMixer::droppedUs() const
{
    QMutexLocker lock(&m_mutex);
    return quint64(m_droppedSamples * 1000000 / kSampleRate);
}

bool CaptionAudioMixer::gap() const
{
    QMutexLocker lock(&m_mutex);
    return m_gap;
}

bool CaptionAudioMixer::takeTainted()
{
    QMutexLocker lock(&m_mutex);
    const bool tainted = m_tainted;
    m_tainted = false;
    return tainted;
}

bool CaptionAudioMixer::tainted() const
{
    QMutexLocker lock(&m_mutex);
    return m_tainted;
}

int CaptionAudioMixer::trackCount() const
{
    QMutexLocker lock(&m_mutex);
    return int(m_tracks.size());
}
