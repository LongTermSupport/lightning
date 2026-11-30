#include "calls/captions/CaptionAudioMixer.h"

#include <QMutexLocker>

#include <algorithm>
#include <limits>
#include <utility>

namespace {
constexpr qint64 kFrameUs = 20 * 1000;
constexpr qint64 kMaxPendingSamples =
    CaptionAudioMixer::kMaxPendingUs * CaptionAudioMixer::kSampleRate / 1000000;
constexpr qint64 kMissing = std::numeric_limits<qint64>::max();
}

qint64 CaptionAudioMixer::pendingSamplesLocked() const
{
    qint64 samples = 0;
    for (const auto &track : std::as_const(m_tracks)) {
        for (const auto &frame : track.frames)
            samples += frame.written;
    }
    return samples;
}

qint64 CaptionAudioMixer::dropOldestFramesLocked(qint64 excess)
{
    qint64 dropped = 0;
    while (dropped < excess) {
        qint64 oldest = kMissing;
        for (const auto &track : std::as_const(m_tracks)) {
            if (!track.frames.isEmpty())
                oldest = std::min(oldest, track.frames.firstKey());
        }
        if (oldest == kMissing)
            break;

        for (auto &track : m_tracks) {
            auto frameIt = track.frames.find(oldest);
            if (frameIt != track.frames.end()) {
                dropped += frameIt.value().written;
                track.frames.erase(frameIt);
            }
        }
        m_drainedThrough = std::max(m_drainedThrough, oldest + 1);
        m_gap = true;
    }
    if (dropped > 0)
        m_droppedSamples += quint64(dropped);
    return dropped;
}

void CaptionAudioMixer::push(const QString &trackKey, quint64 trackGeneration,
                             const qint16 *samples, int count, qint64 arrivalUs)
{
    if (!samples || count <= 0)
        return;

    QMutexLocker lock(&m_mutex);
    const auto removed = m_removedGenerations.constFind(trackKey);
    if (removed != m_removedGenerations.cend()
        && trackGeneration <= removed.value()) {
        return;
    }

    auto it = m_tracks.find(trackKey);
    if (it != m_tracks.end() && it->generation > trackGeneration)
        return;

    qint64 frame = arrivalUs > 0 ? arrivalUs / kFrameUs : 0;
    int offset = arrivalUs > 0
        ? int((arrivalUs % kFrameUs) * kSampleRate / 1000000)
        : 0;
    const qint64 lastFrame =
        frame + (qint64(offset) + count - 1) / kFrameSamples;
    if (m_drainedThrough >= 0 && lastFrame < m_drainedThrough) {
        m_droppedSamples += quint64(count);
        m_gap = true;
        return;
    }

    if (it != m_tracks.end() && it->generation < trackGeneration) {
        m_tracks.erase(it);
        it = m_tracks.end();
    }
    if (it == m_tracks.end()) {
        m_removedGenerations.remove(trackKey);
        Track track;
        track.generation = trackGeneration;
        it = m_tracks.insert(trackKey, track);
    }

    int firstSample = 0;
    const qint64 existing = pendingSamplesLocked();
    if (existing + count > kMaxPendingSamples) {
        qint64 excess = existing + count - kMaxPendingSamples;
        excess -= dropOldestFramesLocked(excess);
        if (excess > 0) {
            const qint64 rounded =
                ((excess + kFrameSamples - 1) / kFrameSamples) * kFrameSamples;
            const qint64 skip = std::min<qint64>(count, rounded);
            m_droppedSamples += quint64(skip);
            m_gap = true;
            const qint64 advanced = qint64(offset) + skip;
            frame += advanced / kFrameSamples;
            offset = int(advanced % kFrameSamples);
            m_drainedThrough = std::max(m_drainedThrough, frame);
            firstSample = int(skip);
        }
    }

    for (int index = firstSample; index < count; ++index) {
        const bool behind = m_drainedThrough >= 0 && frame < m_drainedThrough;
        if (behind) {
            m_droppedSamples += 1;
            m_gap = true;
        } else {
            auto slot = it->frames.find(frame);
            if (slot == it->frames.end()) {
                slot = it->frames.insert(frame, Frame{ QVector<qint16>(
                                                         kFrameSamples, 0),
                                                     0 });
                ++m_framesAllocated;
            }
            const int sum =
                int(slot.value().samples.at(offset)) + int(samples[index]);
            slot.value().samples[offset] =
                qint16(std::clamp(sum, -32768, 32767));
            slot.value().written = std::max(slot.value().written, offset + 1);
        }
        if (++offset >= kFrameSamples) {
            offset = 0;
            ++frame;
        }
    }
}

void CaptionAudioMixer::removeTrack(const QString &trackKey)
{
    QMutexLocker lock(&m_mutex);
    const auto it = m_tracks.find(trackKey);
    if (it == m_tracks.end())
        return;
    const quint64 generation = it->generation;
    m_tracks.erase(it);
    const auto removed = m_removedGenerations.find(trackKey);
    if (removed == m_removedGenerations.end() || removed.value() < generation)
        m_removedGenerations.insert(trackKey, generation);
    m_tainted = true;
    m_gap = true;
}

QList<CaptionPcmChunk> CaptionAudioMixer::take(const CaptionStreamId &id,
                                               qint64 maxUs)
{
    QList<CaptionPcmChunk> chunks;
    if (maxUs <= 0)
        return chunks;

    QMutexLocker lock(&m_mutex);
    qint64 head = 0;
    qint64 tail = 0;
    bool hasAudio = false;
    for (const auto &track : std::as_const(m_tracks)) {
        if (track.frames.isEmpty())
            continue;
        const qint64 first = track.frames.firstKey();
        const qint64 last = track.frames.lastKey();
        if (!hasAudio) {
            head = first;
            tail = last;
            hasAudio = true;
        } else {
            head = std::min(head, first);
            tail = std::max(tail, last);
        }
    }
    if (!hasAudio)
        return chunks;

    const qint64 maxSamples = maxUs * kSampleRate / 1000000;
    const qint64 maxFrames =
        (maxSamples + kFrameSamples - 1) / kFrameSamples;
    if (maxFrames <= 0)
        return chunks;

    qint64 frames = 0;
    for (qint64 frame = head; frame <= tail && frames < maxFrames; ++frame) {
        bool incomplete = false;
        for (const auto &track : std::as_const(m_tracks)) {
            const auto it = track.frames.constFind(frame);
            if (it != track.frames.cend()
                && it.value().written < kFrameSamples) {
                incomplete = true;
                break;
            }
        }
        if (incomplete)
            break;
        ++frames;
    }
    if (frames <= 0)
        return chunks;

    const int sampleCount = int(frames) * kFrameSamples;
    QVector<qint32> mixed(sampleCount, 0);
    for (const auto &track : std::as_const(m_tracks)) {
        auto frameIt = track.frames.lowerBound(head);
        while (frameIt != track.frames.end() && frameIt.key() < head + frames) {
            const int base = int(frameIt.key() - head) * kFrameSamples;
            const Frame &source = frameIt.value();
            for (int index = 0; index < kFrameSamples; ++index)
                mixed[base + index] += int(source.samples.at(index));
            ++frameIt;
        }
    }

    QVector<qint16> pcm(sampleCount);
    for (int index = 0; index < sampleCount; ++index)
        pcm[index] = qint16(std::clamp(int(mixed.at(index)), -32768, 32767));

    for (auto &track : m_tracks) {
        auto frameIt = track.frames.lowerBound(head);
        while (frameIt != track.frames.end()
               && frameIt.key() < head + frames) {
            m_consumedSamples += quint64(frameIt.value().written);
            frameIt = track.frames.erase(frameIt);
        }
    }

    CaptionPcmChunk chunk;
    chunk.id = id;
    chunk.pcm16 = QByteArray(reinterpret_cast<const char *>(pcm.constData()),
                             sampleCount * int(sizeof(qint16)));
    chunk.startUs = head * kFrameUs;
    chunk.gapBefore = m_gap;
    m_gap = false;
    m_drainedThrough = head + frames;
    chunks.append(chunk);
    return chunks;
}

void CaptionAudioMixer::clear()
{
    QMutexLocker lock(&m_mutex);
    m_tracks.clear();
    m_droppedSamples = 0;
    m_consumedSamples = 0;
    m_framesAllocated = 0;
    m_drainedThrough = -1;
    m_gap = false;
    m_tainted = false;
}

quint64 CaptionAudioMixer::pendingUs() const
{
    QMutexLocker lock(&m_mutex);
    return quint64(pendingSamplesLocked() * 1000000 / kSampleRate);
}

quint64 CaptionAudioMixer::pendingSamples() const
{
    QMutexLocker lock(&m_mutex);
    return quint64(pendingSamplesLocked());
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

quint64 CaptionAudioMixer::framesAllocated() const
{
    QMutexLocker lock(&m_mutex);
    return m_framesAllocated;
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
