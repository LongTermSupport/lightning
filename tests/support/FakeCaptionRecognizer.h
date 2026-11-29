#pragma once

#include "calls/captions/CaptionRecognizer.h"

#include <QList>
#include <QTimer>

class FakeCaptionRecognizer : public CaptionRecognizer
{
    Q_OBJECT

public:
    using CaptionRecognizer::CaptionRecognizer;

    QString availability() const override { return m_availability; }
    QString availabilityText() const override { return m_availabilityText; }
    void start(const CaptionStreamId &id, const QString &language) override
    {
        ++startCount;
        startedIds.append(id);
        languages.append(language);
        if (m_hang)
            return;
        Q_EMIT loading(id);
    }
    void feed(const CaptionPcmChunk &chunk) override
    {
        ++feedCount;
        fedSamples += chunk.pcm16.size() / 2;
        lastChunk = chunk;
    }
    void stop() override { ++stopCount; }

    void setAvailability(const QString &availability)
    {
        if (availability == m_availability)
            return;
        m_availability = availability;
        Q_EMIT availabilityChanged();
    }
    void setAvailabilityText(const QString &text)
    {
        m_availabilityText = text;
    }
    void setHang(bool hang) { m_hang = hang; }
    void scheduleRunning(int delayMs = 0)
    {
        const CaptionStreamId id = startedId();
        QTimer::singleShot(delayMs, this, [this, id] { Q_EMIT running(id); });
    }
    void emitLoading(const CaptionStreamId &id) { Q_EMIT loading(id); }
    void emitRunning(const CaptionStreamId &id) { Q_EMIT running(id); }
    void emitSegment(const CaptionSegment &segment) { Q_EMIT segment(segment); }
    void emitLagging(const CaptionStreamId &id, bool lagging)
    {
        Q_EMIT lagging(id, lagging);
    }
    void emitFailed(const CaptionStreamId &id, const QString &category)
    {
        Q_EMIT failed(id, category);
    }

    CaptionStreamId startedId() const
    {
        return startedIds.isEmpty() ? CaptionStreamId{} : startedIds.last();
    }
    QString startedLanguage() const
    {
        return languages.isEmpty() ? QString() : languages.last();
    }

    int startCount = 0;
    int stopCount = 0;
    int feedCount = 0;
    qint64 fedSamples = 0;
    QList<CaptionStreamId> startedIds;
    QList<QString> languages;
    CaptionPcmChunk lastChunk;

private:
    QString m_availability = QStringLiteral("ready");
    QString m_availabilityText;
    bool m_hang = false;
};
