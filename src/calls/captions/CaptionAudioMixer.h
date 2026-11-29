#pragma once

#include "calls/captions/CaptionTypes.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QString>

class CaptionAudioMixer
{
public:
    static constexpr int kSampleRate = 16000;
    static constexpr int kFrameSamples = kSampleRate * 20 / 1000;
    static constexpr qint64 kMaxPendingUs = 15 * 1000 * 1000;

    // Streaming threads call push(); the GUI thread owns take(), clear() and
    // removeTrack(). Every method locks; none of them waits for the GUI thread.
    void push(const QString &trackKey, quint64 trackGeneration,
              const qint16 *samples, int count, qint64 arrivalUs);
    void removeTrack(const QString &trackKey);
    QList<CaptionPcmChunk> take(const CaptionStreamId &id, qint64 maxUs);
    void clear();

    quint64 pendingUs() const;
    quint64 pendingSamples() const;
    quint64 consumedSamples() const;
    quint64 droppedUs() const;
    bool gap() const;
    bool takeTainted();
    bool tainted() const;
    int trackCount() const;

private:
    struct Track
    {
        quint64 generation = 0;
        QByteArray pcm;
        qint64 headArrivalUs = 0;
    };

    static int framesIn(const QByteArray &pcm);

    mutable QMutex m_mutex;
    QHash<QString, Track> m_tracks;
    quint64 m_droppedSamples = 0;
    quint64 m_consumedSamples = 0;
    qint64 m_outputSamples = 0;
    bool m_gap = false;
    bool m_tainted = false;
};
