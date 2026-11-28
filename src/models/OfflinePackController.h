#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

class MatrixClient;

// The rooms the user explicitly asked to keep readable offline. A pack's
// durable part is that room's local search-index rows: they survive a restart,
// are searchable without a network, and removing the pack frees exactly them.
// The shared encrypted media store is never removed by a pack.
class OfflinePackController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList packs READ packs NOTIFY packsChanged)
    Q_PROPERTY(bool available READ available NOTIFY availableChanged)

public:
    struct Pack {
        QString roomId;
        QString roomName;
        qint64 addedMs = 0;
        QVariantMap coverage;
        quint64 coverageOp = 0;
        quint64 deepenOp = 0;
        bool scanning = false;
        QString failure;
        bool isValid() const { return !roomId.isEmpty(); }
    };

    static constexpr int kMaxPacks = 200;

    explicit OfflinePackController(QObject *parent = nullptr);

    void setClient(MatrixClient *client);
    bool available() const;
    QVariantList packs() const;

    Q_INVOKABLE bool isPacked(const QString &roomId) const;
    Q_INVOKABLE void addPack(const QString &roomId, const QString &roomName);
    Q_INVOKABLE void removePack(const QString &roomId);
    Q_INVOKABLE void refreshCoverage();

    // Test seam: the account root is derived from the client's account.
    QList<Pack> entries() const { return m_packs; }

Q_SIGNALS:
    void packsChanged();
    void availableChanged();

private:
    QString listPath() const;
    void load();
    void save();
    Pack *find(const QString &roomId);
    const Pack *find(const QString &roomId) const;
    void requestCoverage(Pack &pack);
    void onCoverage(quint64 opId, const QString &roomId,
                    const QVariantMap &coverage);
    void onDeepened(const QString &roomId, bool ok, bool reachedStart,
                    int written, const QString &category);

    QPointer<MatrixClient> m_client;
    QList<Pack> m_packs;
};
