#pragma once

#include "calls/captions/CaptionTypes.h"

#include <QAbstractListModel>
#include <QElapsedTimer>
#include <QVector>

class CallCaptionModel : public QAbstractListModel
{
    Q_OBJECT

public:
    enum Role {
        TextRole = Qt::UserRole + 1,
        FinalRole,
        StartMsRole,
        SequenceRole,
    };
    Q_ENUM(Role)

    static constexpr int kMaxSegments = 200;
    static constexpr qint64 kMaxHistoryMs = 120 * 1000;

    explicit CallCaptionModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = QModelIndex()) const override;
    QVariant data(const QModelIndex &index,
                  int role = Qt::DisplayRole) const override;
    QHash<int, QByteArray> roleNames() const override;

    void append(const CaptionSegment &segment);
    void dropProvisional();
    void clear();

    const QVector<CaptionSegment> &segments() const { return m_segments; }

private:
    int provisionalRow(const CaptionSegment &segment) const;
    void evict();
    void removeFirst();

    QVector<CaptionSegment> m_segments;
    QVector<qint64> m_effectiveMs;
    QElapsedTimer m_clock;
    qint64 m_lastEffectiveMs = 0;
};
