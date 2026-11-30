#include "storage/MessageExpiryStore.h"

#include <QJsonObject>

bool MessageExpiryStore::open(const QString &filePath)
{
    Q_UNUSED(filePath);
    return false;
}

void MessageExpiryStore::close()
{
    m_jobs.clear();
    m_path.clear();
}

ScheduleResult MessageExpiryStore::schedule(const ExpiryJob &job)
{
    Q_UNUSED(job);
    return ScheduleResult::Invalid;
}

bool MessageExpiryStore::update(const ExpiryJob &job)
{
    Q_UNUSED(job);
    return false;
}

bool MessageExpiryStore::remove(const QString &jobId)
{
    Q_UNUSED(jobId);
    return false;
}

bool MessageExpiryStore::removeStore(const QString &filePath)
{
    Q_UNUSED(filePath);
    return false;
}

void MessageExpiryStore::setAccountRoot(const QString &accountRootDir)
{
    Q_UNUSED(accountRootDir);
}

bool MessageExpiryStore::pathAllowed(const QString &cleanPath) const
{
    Q_UNUSED(cleanPath);
    return false;
}

bool MessageExpiryStore::validateForSchedule(const ExpiryJob &job) const
{
    Q_UNUSED(job);
    return false;
}

bool MessageExpiryStore::decodeJob(const QJsonObject &object, ExpiryJob *job) const
{
    Q_UNUSED(object);
    Q_UNUSED(job);
    return false;
}

bool MessageExpiryStore::write()
{
    return false;
}
