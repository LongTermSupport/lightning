#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>
#include <QtQmlIntegration/qqmlintegration.h>

#include <functional>

class PresenceManager;
class SettingsManager;

// A scoped, timed stop on activity sharing. The settings it overrides are
// saved first and restored only when the pause is still the one holding them:
// a value the user changed meanwhile wins, and a feature that was off before
// the pause is never switched on by its expiry.
class ActivityPause : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("ActivityPause is exposed via app.activityPause")
    Q_PROPERTY(bool active READ active NOTIFY changed)
    Q_PROPERTY(qint64 untilMs READ untilMs NOTIFY changed)
    Q_PROPERTY(QString scopeText READ scopeText NOTIFY changed)
    Q_PROPERTY(QString remainingText READ remainingText NOTIFY changed)
    Q_PROPERTY(QString audienceText READ audienceText CONSTANT)
    Q_PROPERTY(bool pausesPresence READ pausesPresence NOTIFY changed)
    Q_PROPERTY(bool pausesTyping READ pausesTyping NOTIFY changed)
    Q_PROPERTY(bool pausesActivity READ pausesActivity NOTIFY changed)
    Q_PROPERTY(bool pausesReceipts READ pausesReceipts NOTIFY changed)
    Q_PROPERTY(bool pausesStatus READ pausesStatus NOTIFY changed)

public:
    enum Scope {
        Presence = 1,
        Typing = 2,
        Activity = 4,
        Receipts = 8,
        Status = 16,
        All = Presence | Typing | Activity | Receipts | Status,
    };
    Q_ENUM(Scope)

    explicit ActivityPause(QObject *parent = nullptr);

    void setSettings(SettingsManager *settings);
    void setPresence(PresenceManager *presence);

    bool active() const;
    qint64 untilMs() const { return m_untilMs; }
    QString scopeText() const;
    QString remainingText() const;
    QString audienceText() const;
    bool pausesPresence() const { return (m_scopes & Presence) != 0; }
    bool pausesTyping() const { return (m_scopes & Typing) != 0; }
    bool pausesActivity() const { return (m_scopes & Activity) != 0; }
    bool pausesReceipts() const { return (m_scopes & Receipts) != 0; }
    bool pausesStatus() const { return (m_scopes & Status) != 0; }
    QStringList scopes() const { return m_scopeIds; }

    void setClockForTest(std::function<qint64()> clock) { m_clock = std::move(clock); }
    void setStoreForTest(std::function<QVariantMap()> load,
                         std::function<void(const QVariantMap &)> save)
    {
        m_load = std::move(load);
        m_save = std::move(save);
        this->load();
    }

    Q_INVOKABLE void pauseFor(int minutes, const QStringList &scopes);
    Q_INVOKABLE void resumeNow();
    Q_INVOKABLE void checkExpiry();

Q_SIGNALS:
    void changed();

private:
    qint64 now() const;
    void load();
    void save() const;
    void apply();
    void restore();

    SettingsManager *m_settings = nullptr;
    PresenceManager *m_presence = nullptr;
    std::function<qint64()> m_clock;
    std::function<QVariantMap()> m_load;
    std::function<void(const QVariantMap &)> m_save;
    qint64 m_untilMs = 0;
    int m_scopes = 0;
    QStringList m_scopeIds;
    QVariantMap m_before;
    QTimer m_timer;
    bool m_loaded = false;
};
