#include "storage/MessageExpiryStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QSaveFile>

#include <algorithm>
#include <utility>

namespace {
const QString kStoreFile = QStringLiteral("message-expiry.json");

bool saneTime(qint64 ms)
{
    return ms > 0 && ms <= MessageExpiryStore::kMaxDueUtcMs;
}
}

bool MessageExpiryStore::pathAllowed(const QString &cleanPath) const
{
    if (!m_enforceAccountRoot)
        return false;
    if (m_accountRoot.isEmpty() || !QDir::isAbsolutePath(m_accountRoot))
        return false;
    return cleanPath == m_accountRoot + QLatin1Char('/') + kStoreFile;
}

bool MessageExpiryStore::open(const QString &filePath)
{
    close();
    m_openStatus = ExpiryOpenStatus::NotOpened;
    if (m_accountUserId.isEmpty() || !m_enforceAccountRoot) {
        m_openStatus = ExpiryOpenStatus::Unbound;
        return false;
    }
    if (filePath.isEmpty()) {
        m_openStatus = ExpiryOpenStatus::PathRejected;
        return false;
    }
    const QString clean = QDir::cleanPath(filePath);
    if (clean.isEmpty() || !QDir::isAbsolutePath(clean)
        || !pathAllowed(clean)) {
        m_openStatus = ExpiryOpenStatus::PathRejected;
        return false;
    }
    const QFileInfo info(clean);
    if (info.isDir()) {
        m_openStatus = ExpiryOpenStatus::Corrupt;
        return false;
    }
    if (!info.exists()) {
        m_path = clean;
        m_openStatus = ExpiryOpenStatus::NotFound;
        return true;
    }

    QFile file(clean);
    if (!file.open(QIODevice::ReadOnly)) {
        m_openStatus = ExpiryOpenStatus::Corrupt;
        return false;
    }
    const QByteArray bytes = file.readAll();
    file.close();
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        m_openStatus = ExpiryOpenStatus::Corrupt;
        return false;
    }
    const QJsonObject root = document.object();
    const QJsonValue version = root.value(QStringLiteral("version"));
    if (!version.isDouble()
        || version.toDouble() != double(kSchemaVersion)) {
        m_openStatus = ExpiryOpenStatus::UnsupportedVersion;
        return false;
    }
    const QJsonValue records = root.value(QStringLiteral("jobs"));
    if (!records.isArray()) {
        m_openStatus = ExpiryOpenStatus::Corrupt;
        return false;
    }
    for (const QJsonValue &value : records.toArray()) {
        ExpiryJob job;
        if (!value.isObject() || !decodeJob(value.toObject(), &job)) {
            ++m_droppedRecords;
            continue;
        }
        const bool duplicate =
            std::any_of(m_jobs.cbegin(), m_jobs.cend(),
                        [&job](const ExpiryJob &existing) {
                            return existing.roomId == job.roomId
                                && existing.eventId == job.eventId;
                        });
        if (duplicate) {
            ++m_droppedRecords;
            continue;
        }
        if (m_jobs.size() >= kMaxJobs) {
            ++m_droppedRecords;
            continue;
        }
        if (job.state == ExpiryJob::State::Requesting)
            job.state = ExpiryJob::State::OutcomeUnknown;
        m_jobs.append(job);
    }
    m_path = clean;
    m_openStatus = ExpiryOpenStatus::Ok;
    return true;
}

void MessageExpiryStore::close()
{
    m_jobs.clear();
    m_path.clear();
    m_openStatus = ExpiryOpenStatus::NotOpened;
    m_droppedRecords = 0;
}

bool MessageExpiryStore::decodeJob(const QJsonObject &object, ExpiryJob *job) const
{
    if (object.value(QStringLiteral("schemaVersion")).toInt(0)
        != kSchemaVersion)
        return false;

    ExpiryJob decoded;
    decoded.schemaVersion = kSchemaVersion;
    decoded.jobId = object.value(QStringLiteral("jobId")).toString();
    decoded.accountUserId =
        object.value(QStringLiteral("accountUserId")).toString();
    decoded.roomId = object.value(QStringLiteral("roomId")).toString();
    decoded.eventId = object.value(QStringLiteral("eventId")).toString();
    decoded.threadRootId =
        object.value(QStringLiteral("threadRootId")).toString();
    decoded.dueUtcMs =
        qint64(object.value(QStringLiteral("dueUtcMs")).toDouble(0));

    if (decoded.jobId.isEmpty() || decoded.accountUserId.isEmpty())
        return false;
    if (!m_accountUserId.isEmpty()
        && decoded.accountUserId != m_accountUserId)
        return false;
    if (!decoded.roomId.startsWith(QLatin1Char('!'))
        || !decoded.eventId.startsWith(QLatin1Char('$')))
        return false;
    if (!decoded.threadRootId.isEmpty()
        && !decoded.threadRootId.startsWith(QLatin1Char('$')))
        return false;
    if (!saneTime(decoded.dueUtcMs))
        return false;

    const int state = object.value(QStringLiteral("state")).toInt(-1);
    if (state < int(ExpiryJob::State::Scheduled)
        || state > int(ExpiryJob::State::OutcomeUnknown))
        return false;
    decoded.state = static_cast<ExpiryJob::State>(state);
    decoded.nextRetryUtcMs =
        qint64(object.value(QStringLiteral("nextRetryUtcMs")).toDouble(0));
    if (decoded.nextRetryUtcMs < 0
        || decoded.nextRetryUtcMs > kMaxDueUtcMs)
        return false;
    decoded.attempts = object.value(QStringLiteral("attempts")).toInt(0);
    if (decoded.attempts < 0)
        return false;
    decoded.lastCategory =
        object.value(QStringLiteral("lastCategory")).toString();
    const QJsonValue opValue =
        object.value(QStringLiteral("requestOpId"));
    quint64 opId = 0;
    if (opValue.isString()) {
        bool ok = false;
        opId = opValue.toString().toULongLong(&ok);
        if (!ok)
            return false;
    } else if (opValue.isDouble()) {
        const double value = opValue.toDouble(-1);
        if (value < 0)
            return false;
        opId = quint64(value);
    } else {
        return false;
    }
    decoded.requestOpId = opId;

    *job = decoded;
    return true;
}

bool MessageExpiryStore::validateForSchedule(const ExpiryJob &job) const
{
    if (job.jobId.isEmpty() || job.accountUserId.isEmpty())
        return false;
    if (!m_accountUserId.isEmpty() && job.accountUserId != m_accountUserId)
        return false;
    if (!job.roomId.startsWith(QLatin1Char('!'))
        || !job.eventId.startsWith(QLatin1Char('$')))
        return false;
    if (!job.threadRootId.isEmpty()
        && !job.threadRootId.startsWith(QLatin1Char('$')))
        return false;
    if (!saneTime(job.dueUtcMs))
        return false;
    if (job.state < ExpiryJob::State::Scheduled
        || job.state > ExpiryJob::State::OutcomeUnknown)
        return false;
    if (job.nextRetryUtcMs < 0 || job.nextRetryUtcMs > kMaxDueUtcMs)
        return false;
    if (job.attempts < 0)
        return false;
    return true;
}

ScheduleResult MessageExpiryStore::schedule(const ExpiryJob &job)
{
    if (m_path.isEmpty())
        return ScheduleResult::PersistFailed;
    if (!validateForSchedule(job))
        return ScheduleResult::Invalid;
    for (const ExpiryJob &existing : std::as_const(m_jobs)) {
        if (existing.roomId == job.roomId && existing.eventId == job.eventId)
            return ScheduleResult::Duplicate;
    }
    if (m_jobs.size() >= kMaxJobs)
        return ScheduleResult::Full;

    const QVector<ExpiryJob> before = m_jobs;
    ExpiryJob stored = job;
    stored.schemaVersion = kSchemaVersion;
    m_jobs.append(stored);
    if (!write()) {
        m_jobs = before;
        return ScheduleResult::PersistFailed;
    }
    return ScheduleResult::Ok;
}

bool MessageExpiryStore::update(const ExpiryJob &job)
{
    if (m_path.isEmpty() || !validateForSchedule(job))
        return false;
    qsizetype index = -1;
    for (qsizetype i = 0; i < m_jobs.size(); ++i) {
        if (m_jobs.at(i).jobId == job.jobId) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return false;
    for (qsizetype i = 0; i < m_jobs.size(); ++i) {
        if (i == index)
            continue;
        if (m_jobs.at(i).roomId == job.roomId
            && m_jobs.at(i).eventId == job.eventId)
            return false;
    }

    const QVector<ExpiryJob> before = m_jobs;
    ExpiryJob stored = job;
    stored.schemaVersion = kSchemaVersion;
    m_jobs[index] = stored;
    if (!write()) {
        m_jobs = before;
        return false;
    }
    return true;
}

bool MessageExpiryStore::remove(const QString &jobId)
{
    if (m_path.isEmpty() || jobId.isEmpty())
        return false;
    qsizetype index = -1;
    for (qsizetype i = 0; i < m_jobs.size(); ++i) {
        if (m_jobs.at(i).jobId == jobId) {
            index = i;
            break;
        }
    }
    if (index < 0)
        return false;

    const QVector<ExpiryJob> before = m_jobs;
    m_jobs.removeAt(index);
    if (!write()) {
        m_jobs = before;
        return false;
    }
    return true;
}

bool MessageExpiryStore::write()
{
    if (m_path.isEmpty() || m_writeFailureForTest)
        return false;

    QJsonArray records;
    for (const ExpiryJob &job : std::as_const(m_jobs)) {
        records.append(QJsonObject{
            { QStringLiteral("schemaVersion"), job.schemaVersion },
            { QStringLiteral("jobId"), job.jobId },
            { QStringLiteral("accountUserId"), job.accountUserId },
            { QStringLiteral("roomId"), job.roomId },
            { QStringLiteral("eventId"), job.eventId },
            { QStringLiteral("threadRootId"), job.threadRootId },
            { QStringLiteral("dueUtcMs"), double(job.dueUtcMs) },
            { QStringLiteral("state"), int(job.state) },
            { QStringLiteral("nextRetryUtcMs"), double(job.nextRetryUtcMs) },
            { QStringLiteral("attempts"), job.attempts },
            { QStringLiteral("lastCategory"), job.lastCategory },
            { QStringLiteral("requestOpId"), QString::number(job.requestOpId) },
        });
    }
    const QJsonObject root{
        { QStringLiteral("version"), kSchemaVersion },
        { QStringLiteral("jobs"), records },
    };
    const QByteArray bytes =
        QJsonDocument(root).toJson(QJsonDocument::Compact);

    if (!QDir().mkpath(QFileInfo(m_path).absolutePath()))
        return false;
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly))
        return false;
    if (file.write(bytes) != bytes.size()) {
        file.cancelWriting();
        return false;
    }
    if (m_commitFailureForTest) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}

bool MessageExpiryStore::removeStore(const QString &filePath)
{
    if (filePath.isEmpty())
        return false;
    if (!QFile::exists(filePath))
        return true;
    return QFile::remove(filePath);
}

void MessageExpiryStore::setAccountRoot(const QString &accountRootDir)
{
    m_enforceAccountRoot = !accountRootDir.isEmpty();
    m_accountRoot = QDir::cleanPath(accountRootDir);
}
