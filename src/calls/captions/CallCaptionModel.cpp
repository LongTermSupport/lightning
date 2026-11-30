#include "calls/captions/CallCaptionModel.h"

#include <algorithm>
#include <utility>

CallCaptionModel::CallCaptionModel(QObject *parent)
    : QAbstractListModel(parent)
{
    m_elapsed.start();
}

void CallCaptionModel::setRetentionClock(RetentionClock clock)
{
    m_clock = std::move(clock);
}

qint64 CallCaptionModel::nowMs() const
{
    return m_clock ? m_clock() : m_elapsed.elapsed();
}

int CallCaptionModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : m_segments.size();
}

QVariant CallCaptionModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() < 0 || index.row() >= m_segments.size())
        return {};
    const CaptionSegment &segment = m_segments.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case TextRole:
        return segment.text;
    case FinalRole:
        return segment.final;
    case StartMsRole:
        return QVariant::fromValue<qlonglong>(segment.startMs);
    case SequenceRole:
        return QVariant::fromValue<qulonglong>(segment.sequence);
    default:
        return {};
    }
}

QHash<int, QByteArray> CallCaptionModel::roleNames() const
{
    return {
        { TextRole, QByteArrayLiteral("text") },
        { FinalRole, QByteArrayLiteral("final") },
        { StartMsRole, QByteArrayLiteral("startMs") },
        { SequenceRole, QByteArrayLiteral("sequence") },
    };
}

int CallCaptionModel::provisionalRow(const CaptionSegment &segment) const
{
    for (int row = m_segments.size() - 1; row >= 0; --row) {
        const CaptionSegment &existing = m_segments.at(row);
        if (!existing.final && existing.id == segment.id
            && existing.sequence == segment.sequence) {
            return row;
        }
    }
    return -1;
}

void CallCaptionModel::append(const CaptionSegment &segment)
{
    const int row = provisionalRow(segment);
    if (row >= 0) {
        m_segments[row] = segment;
        const QModelIndex changed = index(row);
        Q_EMIT dataChanged(changed, changed,
                           { TextRole, FinalRole, StartMsRole, SequenceRole });
    } else {
        const qint64 recognizedMs =
            segment.endMs >= 0 ? segment.endMs : segment.startMs;
        const qint64 effectiveMs =
            std::max({ recognizedMs, nowMs(), m_lastEffectiveMs });
        m_lastEffectiveMs = effectiveMs;
        const int insertAt = m_segments.size();
        beginInsertRows(QModelIndex(), insertAt, insertAt);
        m_segments.append(segment);
        m_effectiveMs.append(effectiveMs);
        endInsertRows();
    }
    expire();
}

void CallCaptionModel::dropProvisional()
{
    for (int row = m_segments.size() - 1; row >= 0; --row) {
        if (m_segments.at(row).final)
            continue;
        beginRemoveRows(QModelIndex(), row, row);
        m_segments.remove(row);
        m_effectiveMs.remove(row);
        endRemoveRows();
    }
}

void CallCaptionModel::clear()
{
    m_lastEffectiveMs = 0;
    if (m_segments.isEmpty())
        return;
    beginResetModel();
    m_segments.clear();
    m_effectiveMs.clear();
    endResetModel();
}

void CallCaptionModel::expire()
{
    while (m_segments.size() > kMaxSegments)
        removeFirst();
    if (m_segments.isEmpty())
        return;

    const qint64 now = std::max(nowMs(), m_lastEffectiveMs);
    while (!m_segments.isEmpty()) {
        if (now - m_effectiveMs.first() <= kMaxHistoryMs)
            break;
        removeFirst();
    }
}

void CallCaptionModel::removeFirst()
{
    if (m_segments.isEmpty())
        return;
    beginRemoveRows(QModelIndex(), 0, 0);
    m_segments.removeFirst();
    m_effectiveMs.removeFirst();
    endRemoveRows();
}
