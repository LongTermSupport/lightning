#include "calls/captions/CallCaptionModel.h"

CallCaptionModel::CallCaptionModel(QObject *parent)
    : QAbstractListModel(parent)
{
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
        const int insertAt = m_segments.size();
        beginInsertRows(QModelIndex(), insertAt, insertAt);
        m_segments.append(segment);
        endInsertRows();
    }
    evict();
}

void CallCaptionModel::dropProvisional()
{
    for (int row = m_segments.size() - 1; row >= 0; --row) {
        if (m_segments.at(row).final)
            continue;
        beginRemoveRows(QModelIndex(), row, row);
        m_segments.remove(row);
        endRemoveRows();
    }
}

void CallCaptionModel::clear()
{
    if (m_segments.isEmpty())
        return;
    beginResetModel();
    m_segments.clear();
    endResetModel();
}

void CallCaptionModel::evict()
{
    while (m_segments.size() > kMaxSegments)
        removeFirst();
    if (m_segments.isEmpty())
        return;

    const CaptionSegment &newest = m_segments.last();
    const qint64 newestMs = newest.endMs >= 0 ? newest.endMs : newest.startMs;
    if (newestMs < 0)
        return;
    while (m_segments.size() > 1) {
        const qint64 oldestMs = m_segments.first().startMs;
        if (oldestMs < 0 || newestMs - oldestMs <= kMaxHistoryMs)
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
    endRemoveRows();
}
