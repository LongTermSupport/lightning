#include "calls/SoundRegistry.h"

#include "app/SettingsManager.h"
#include "calls/CallSoundPcm.h"
#include "calls/SoundEvents.h"
#include "storage/AppDataPaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtEndian>

#ifdef HAVE_LIGHTNING_WEBRTC
#include "calls/GstBootstrap.h"

#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#endif

Q_LOGGING_CATEGORY(lcSoundRegistry, "lightning.sounds.registry")

namespace {

constexpr qint64 kMaxSourceBytes = 2 * 1024 * 1024;
constexpr int kMaxOneShotMs = 10000;
constexpr int kMaxLoopMs = 30000;
constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kBytesPerFrame = kChannels * 2;
constexpr int kTranscodeTimeoutMs = 30000;

int maxDurationMs(const QString &event)
{
    return callsound::isLoopingEvent(event) ? kMaxLoopMs : kMaxOneShotMs;
}

bool safeFileName(const QString &name)
{
    return !name.isEmpty() && name != QLatin1String(".")
        && name != QLatin1String("..")
        && QFileInfo(name).fileName() == name
        && !name.contains(QLatin1Char('\\'));
}

QByteArray wavBytes(const QByteArray &pcm)
{
    QByteArray out;
    out.reserve(44 + pcm.size());
    auto u16 = [&out](quint16 v) {
        const quint16 le = qToLittleEndian(v);
        out.append(reinterpret_cast<const char *>(&le), 2);
    };
    auto u32 = [&out](quint32 v) {
        const quint32 le = qToLittleEndian(v);
        out.append(reinterpret_cast<const char *>(&le), 4);
    };
    out.append("RIFF", 4);
    u32(quint32(36 + pcm.size()));
    out.append("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(kChannels);
    u32(kSampleRate);
    u32(kSampleRate * kBytesPerFrame);
    u16(kBytesPerFrame);
    u16(16);
    out.append("data", 4);
    u32(quint32(pcm.size()));
    out.append(pcm);
    return out;
}

struct Decoded {
    SoundRegistry::ImportError error = SoundRegistry::ImportError::Undecodable;
    QByteArray bytes;
};

Decoded decodeWavFile(const QString &path, int maxMs)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray raw = file.readAll();
    const auto pcm = callsound::decodeWav(raw);
    if (!pcm)
        return {};
    if (pcm->durationMs() > maxMs)
        return { SoundRegistry::ImportError::TooLong, {} };
    return { SoundRegistry::ImportError::None, raw };
}

#ifdef HAVE_LIGHTNING_WEBRTC
Decoded transcodeWithGStreamer(const QString &path, int maxMs)
{
    if (!lightning::gst::ensureInitialised())
        return {};

    GError *error = nullptr;
    GstElement *pipeline = gst_parse_launch(
        "filesrc name=src ! decodebin ! audioconvert ! audioresample ! "
        "audio/x-raw,format=S16LE,channels=2,rate=48000 ! "
        "appsink name=sink sync=false emit-signals=false",
        &error);
    if (!pipeline) {
        if (error)
            g_error_free(error);
        return {};
    }
    auto *src = gst_bin_get_by_name(GST_BIN(pipeline), "src");
    auto *sinkElement = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    if (!src || !sinkElement) {
        if (src)
            gst_object_unref(src);
        if (sinkElement)
            gst_object_unref(sinkElement);
        gst_element_set_state(pipeline, GST_STATE_NULL);
        gst_object_unref(pipeline);
        return {};
    }
    const QByteArray encoded = QFile::encodeName(path);
    g_object_set(src, "location", encoded.constData(), nullptr);
    GstAppSink *sink = GST_APP_SINK(sinkElement);
    gst_app_sink_set_drop(sink, FALSE);
    gst_app_sink_set_max_buffers(sink, 0);
    GstBus *bus = gst_element_get_bus(pipeline);

    Decoded result;
    QByteArray pcm;
    const qint64 maxBytes = qint64(maxMs) * kSampleRate * kBytesPerFrame / 1000;
    const qint64 deadline =
        g_get_monotonic_time() + qint64(kTranscodeTimeoutMs) * 1000;
    bool tooLong = false;
    bool failed = false;
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(sink, 100 * GST_MSECOND);
        if (sample) {
            GstBuffer *buffer = gst_sample_get_buffer(sample);
            GstMapInfo map;
            if (buffer && gst_buffer_map(buffer, &map, GST_MAP_READ)) {
                pcm.append(reinterpret_cast<const char *>(map.data),
                           qsizetype(map.size));
                gst_buffer_unmap(buffer, &map);
            }
            gst_sample_unref(sample);
            if (pcm.size() > maxBytes) {
                tooLong = true;
                break;
            }
            continue;
        }
        if (gst_app_sink_is_eos(sink))
            break;
        GstMessage *message = bus
            ? gst_bus_timed_pop_filtered(bus, 0, GST_MESSAGE_ERROR)
            : nullptr;
        if (message) {
            gst_message_unref(message);
            failed = true;
            break;
        }
        if (g_get_monotonic_time() > deadline) {
            failed = true;
            break;
        }
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    if (bus)
        gst_object_unref(bus);
    gst_object_unref(sinkElement);
    gst_object_unref(src);
    gst_object_unref(pipeline);

    if (tooLong)
        return { SoundRegistry::ImportError::TooLong, {} };
    if (failed || pcm.isEmpty())
        return {};
    result.error = SoundRegistry::ImportError::None;
    result.bytes = wavBytes(pcm);
    return result;
}
#endif

Decoded decodeFile(const QString &path, int maxMs)
{
#ifdef HAVE_LIGHTNING_WEBRTC
    const Decoded gst = transcodeWithGStreamer(path, maxMs);
    if (gst.error != SoundRegistry::ImportError::Undecodable)
        return gst;
#endif
    return decodeWavFile(path, maxMs);
}

QString defaultDataDir()
{
    QString root = matrix::app_data::primaryRoot();
    if (root.isEmpty())
        root = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return root.isEmpty() ? QString() : root + QStringLiteral("/sounds");
}

}

SoundRegistry::SoundRegistry(SettingsManager *settings, QObject *parent)
    : SoundRegistry(settings, QString(), parent)
{
}

SoundRegistry::SoundRegistry(SettingsManager *settings, const QString &dataDir,
                             QObject *parent)
    : QObject(parent)
    , m_settings(settings)
    , m_dataDir(dataDir.isEmpty() ? defaultDataDir() : dataDir)
{
    reload();
    if (m_settings) {
        connect(m_settings, &SettingsManager::customSoundsChanged, this,
                &SoundRegistry::reload);
    }
}

SoundRegistry::~SoundRegistry() = default;

const QStringList &SoundRegistry::events()
{
    return callsound::eventNames();
}

QString SoundRegistry::builtinPath(const QString &event)
{
    if (!events().contains(event))
        return {};
    return QStringLiteral(":/sounds/%1.wav").arg(event);
}

QString SoundRegistry::storedPath(const QString &event) const
{
    const QString name = m_custom.value(event);
    if (!safeFileName(name))
        return {};
    return m_dataDir.isEmpty() ? QString()
                               : m_dataDir + QLatin1Char('/') + name;
}

QString SoundRegistry::customFileName(const QString &event) const
{
    QMutexLocker lock(&m_mutex);
    const QString name = m_custom.value(event);
    return safeFileName(name) ? name : QString();
}

bool SoundRegistry::hasCustom(const QString &event) const
{
    QMutexLocker lock(&m_mutex);
    return safeFileName(m_custom.value(event));
}

bool SoundRegistry::looksLikeWav(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    if (file.size() < 44)
        return false;
    const QByteArray head = file.read(12);
    return head.startsWith("RIFF") && head.mid(8, 4) == QByteArrayLiteral("WAVE");
}

QString SoundRegistry::sourcePath(const QString &event) const
{
    if (!events().contains(event))
        return {};
    QString fallback;
    {
        QMutexLocker lock(&m_mutex);
        const QString path = storedPath(event);
        if (path.isEmpty())
            return builtinPath(event);
        if (QFileInfo(path).isFile() && looksLikeWav(path))
            return path;
        if (!m_missingLogged.contains(event)) {
            m_missingLogged.insert(event);
            qCWarning(lcSoundRegistry)
                << "custom sound file is missing or unreadable; using the "
                   "built-in sound event="
                << event;
        }
        fallback = builtinPath(event);
    }
    return fallback;
}

QUrl SoundRegistry::sourceUrl(const QString &event) const
{
    const QString path = sourcePath(event);
    if (path.startsWith(QLatin1Char(':')))
        return QUrl(QStringLiteral("qrc") + path.mid(1));
    return path.isEmpty() ? QUrl() : QUrl::fromLocalFile(path);
}

QString SoundRegistry::errorText(ImportError error)
{
    switch (error) {
    case ImportError::None:
        return {};
    case ImportError::UnknownEvent:
        return tr("That sound cannot be changed.");
    case ImportError::Unreadable:
        return tr("This file could not be read.");
    case ImportError::TooLarge:
        return tr("This file is larger than 2 MB.");
    case ImportError::TooLong:
        return tr("This sound is too long. Choose one of 10 seconds or less, "
                  "or 30 seconds or less for a ringtone.");
    case ImportError::Undecodable:
        return tr("This file's audio could not be decoded. Try WAV, MP3, "
                  "FLAC, OGG, Opus, M4A or AIFF.");
    case ImportError::StoreFailed:
        return tr("The sound could not be saved on this computer.");
    }
    return {};
}

SoundRegistry::ImportError SoundRegistry::importFile(const QString &event,
                                                     const QUrl &source)
{
    if (!events().contains(event))
        return ImportError::UnknownEvent;
    if (!source.isLocalFile())
        return ImportError::Unreadable;
    const QString sourcePath = source.toLocalFile();
    const QFileInfo info(sourcePath);
    if (!info.isFile() || !info.isReadable() || info.size() <= 0)
        return ImportError::Unreadable;
    if (info.size() > kMaxSourceBytes)
        return ImportError::TooLarge;

    const Decoded decoded = decodeFile(sourcePath, maxDurationMs(event));
    if (decoded.error != ImportError::None)
        return decoded.error;
    if (m_dataDir.isEmpty())
        return ImportError::StoreFailed;
    if (!QDir().mkpath(m_dataDir))
        return ImportError::StoreFailed;

    const QString fileName = event + QStringLiteral(".wav");
    const QString target = m_dataDir + QLatin1Char('/') + fileName;
    QSaveFile out(target);
    if (!out.open(QIODevice::WriteOnly) || out.write(decoded.bytes) < 0
        || !out.commit()) {
        return ImportError::StoreFailed;
    }
    if (m_settings)
        m_settings->setCustomSoundFile(event, fileName);
    {
        QMutexLocker lock(&m_mutex);
        m_missingLogged.remove(event);
    }
    publish();
    return ImportError::None;
}

QString SoundRegistry::importSound(const QString &event, const QUrl &source)
{
    return errorText(importFile(event, source));
}

void SoundRegistry::resetSound(const QString &event)
{
    if (!events().contains(event))
        return;
    const QString path = m_dataDir.isEmpty()
        ? QString()
        : m_dataDir + QLatin1Char('/') + event + QStringLiteral(".wav");
    if (!path.isEmpty())
        QFile::remove(path);
    if (m_settings)
        m_settings->clearCustomSoundFile(event);
    {
        QMutexLocker lock(&m_mutex);
        m_missingLogged.remove(event);
        m_custom.remove(event);
    }
    publish();
}

bool SoundRegistry::hasCustomSound(const QString &event) const
{
    return hasCustom(event);
}

QUrl SoundRegistry::soundUrl(const QString &event) const
{
    return sourceUrl(event);
}

void SoundRegistry::reload()
{
    QHash<QString, QString> custom;
    if (m_settings) {
        for (const QString &event : events()) {
            const QString name = m_settings->customSoundFile(event);
            if (safeFileName(name))
                custom.insert(event, name);
        }
    }
    {
        QMutexLocker lock(&m_mutex);
        m_custom = custom;
    }
    publish();
}

void SoundRegistry::publish()
{
    ++m_revision;
    Q_EMIT changed();
}
