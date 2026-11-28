#include "presence/ActivityPause.h"

#include "app/SettingsManager.h"
#include "presence/PresenceManager.h"

#include <QDateTime>
#include <QSettings>

namespace {

constexpr auto kStoreKey = "activityPause";

QStringList canonicalScopes()
{
    return { QStringLiteral("presence"), QStringLiteral("typing"),
             QStringLiteral("activity"), QStringLiteral("receipts"),
             QStringLiteral("status") };
}

int scopeBit(const QString &id)
{
    if (id == QLatin1String("presence"))
        return ActivityPause::Presence;
    if (id == QLatin1String("typing"))
        return ActivityPause::Typing;
    if (id == QLatin1String("activity"))
        return ActivityPause::Activity;
    if (id == QLatin1String("receipts"))
        return ActivityPause::Receipts;
    if (id == QLatin1String("status"))
        return ActivityPause::Status;
    return 0;
}

}

ActivityPause::ActivityPause(QObject *parent)
    : QObject(parent)
{
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, &ActivityPause::checkExpiry);
    m_clock = [] { return QDateTime::currentMSecsSinceEpoch(); };
    m_load = [] { return QSettings().value(QLatin1String(kStoreKey)).toMap(); };
    m_save = [](const QVariantMap &state) {
        QSettings settings;
        settings.setValue(QLatin1String(kStoreKey), state);
        settings.sync();
    };
}

void ActivityPause::setSettings(SettingsManager *settings)
{
    if (m_settings == settings)
        return;
    m_settings = settings;
    load();
}

void ActivityPause::setPresence(PresenceManager *presence)
{
    if (m_presence == presence)
        return;
    m_presence = presence;
    // A status-scope pause applied before the presence manager existed has to
    // reach it now.
    load();
}

qint64 ActivityPause::now() const
{
    return m_clock ? m_clock() : QDateTime::currentMSecsSinceEpoch();
}

bool ActivityPause::active() const
{
    return m_untilMs > 0 && m_untilMs > now();
}

void ActivityPause::load()
{
    if (!m_settings || !m_load)
        return;
    const QVariantMap state = m_load();
    const qint64 until = state.value(QStringLiteral("untilMs")).toLongLong();
    m_scopeIds.clear();
    m_scopes = 0;
    for (const QString &id : state.value(QStringLiteral("scopes")).toStringList()) {
        const int bit = scopeBit(id);
        if (bit == 0 || !canonicalScopes().contains(id))
            continue;
        if (!m_scopeIds.contains(id)) {
            m_scopeIds.append(id);
            m_scopes |= bit;
        }
    }
    m_before = state.value(QStringLiteral("before")).toMap();
    m_untilMs = until > 0 ? until : 0;
    if (m_untilMs > 0 && now() < m_untilMs) {
        apply();
        const qint64 remaining = m_untilMs - now();
        m_timer.start(static_cast<int>(qMin<qint64>(remaining, 60 * 60 * 1000)));
    } else if (m_untilMs > 0) {
        // The deadline passed while the app was not running: the settings
        // still hold the paused values, so restore them now.
        restore();
    }
    Q_EMIT changed();
}

void ActivityPause::save() const
{
    if (!m_save)
        return;
    if (m_untilMs <= 0) {
        m_save({});
        return;
    }
    m_save(QVariantMap{
        { QStringLiteral("untilMs"), m_untilMs },
        { QStringLiteral("scopes"), m_scopeIds },
        { QStringLiteral("before"), m_before },
    });
}

void ActivityPause::apply()
{
    if (!m_settings)
        return;
    if (m_scopes & Presence)
        m_settings->setSharePresence(false);
    if (m_scopes & Typing)
        m_settings->setSendTypingNotifications(false);
    if (m_scopes & Activity) {
        m_settings->setGameActivityEnabled(false);
        m_settings->setMusicActivityEnabled(false);
    }
    if (m_scopes & Receipts)
        m_settings->setReadReceiptMode(1);
    if ((m_scopes & Status) && m_presence)
        m_presence->clearOwnStatus();
}

void ActivityPause::restore()
{
    if (m_settings) {
        if ((m_scopes & Presence) && !m_settings->sharePresence())
            m_settings->setSharePresence(
                m_before.value(QStringLiteral("presence")).toBool());
        if ((m_scopes & Typing) && !m_settings->sendTypingNotifications())
            m_settings->setSendTypingNotifications(
                m_before.value(QStringLiteral("typing")).toBool());
        if ((m_scopes & Activity) && !m_settings->gameActivityEnabled())
            m_settings->setGameActivityEnabled(
                m_before.value(QStringLiteral("game")).toBool());
        if ((m_scopes & Activity) && !m_settings->musicActivityEnabled())
            m_settings->setMusicActivityEnabled(
                m_before.value(QStringLiteral("music")).toBool());
        if ((m_scopes & Receipts) && m_settings->readReceiptMode() == 1)
            m_settings->setReadReceiptMode(
                m_before.value(QStringLiteral("receipts")).toInt());
    }
    if ((m_scopes & Status) && m_presence && m_presence->ownStatusText().isEmpty()
        && m_presence->ownStatusEmoji().isEmpty()) {
        const QVariantMap before =
            m_before.value(QStringLiteral("statusBefore")).toMap();
        if (!before.isEmpty()) {
            m_presence->setOwnStatus(
                before.value(QStringLiteral("emoji")).toString(),
                before.value(QStringLiteral("text")).toString(),
                before.value(QStringLiteral("expiresAtMs")).toLongLong());
        }
    }
    m_timer.stop();
    m_untilMs = 0;
    m_scopes = 0;
    m_scopeIds.clear();
    m_before.clear();
    save();
    Q_EMIT changed();
}

void ActivityPause::pauseFor(int minutes, const QStringList &scopes)
{
    if (!m_settings)
        return;
    if (active())
        resumeNow();
    QVariantMap before;
    before.insert(QStringLiteral("presence"), m_settings->sharePresence());
    before.insert(QStringLiteral("typing"), m_settings->sendTypingNotifications());
    before.insert(QStringLiteral("game"), m_settings->gameActivityEnabled());
    before.insert(QStringLiteral("music"), m_settings->musicActivityEnabled());
    before.insert(QStringLiteral("receipts"), m_settings->readReceiptMode());
    if (m_presence) {
        const QString emoji = m_presence->ownStatusEmoji();
        QString text = m_presence->ownStatusText();
        if (!emoji.isEmpty() && text.startsWith(emoji))
            text = text.mid(emoji.size()).trimmed();
        if (!emoji.isEmpty() || !text.isEmpty()) {
            before.insert(QStringLiteral("statusBefore"), QVariantMap{
                { QStringLiteral("emoji"), emoji },
                { QStringLiteral("text"), text },
                { QStringLiteral("expiresAtMs"),
                  m_presence->ownStatusExpiresAtMs() },
            });
        }
    }
    m_before = before;
    m_scopes = 0;
    m_scopeIds.clear();
    for (const QString &id : canonicalScopes()) {
        if (!scopes.contains(id))
            continue;
        m_scopes |= scopeBit(id);
        m_scopeIds.append(id);
    }
    if (m_scopes == 0)
        return;
    const int bounded = qBound(1, minutes, 24 * 60);
    m_untilMs = now() + static_cast<qint64>(bounded) * 60 * 1000;
    apply();
    save();
    m_timer.start(static_cast<int>(qMin<qint64>(m_untilMs - now(),
                                               60 * 60 * 1000)));
    Q_EMIT changed();
}

void ActivityPause::resumeNow()
{
    if (m_untilMs <= 0)
        return;
    restore();
}

void ActivityPause::checkExpiry()
{
    if (m_untilMs <= 0)
        return;
    if (now() >= m_untilMs) {
        restore();
        return;
    }
    m_timer.start(static_cast<int>(qMin<qint64>(m_untilMs - now(),
                                               60 * 60 * 1000)));
    Q_EMIT changed();
}

QString ActivityPause::scopeText() const
{
    QStringList labels;
    if (m_scopes & Presence)
        labels.append(tr("online status"));
    if (m_scopes & Typing)
        labels.append(tr("typing notices"));
    if (m_scopes & Activity)
        labels.append(tr("game and music activity"));
    if (m_scopes & Receipts)
        labels.append(tr("public read receipts"));
    if (m_scopes & Status)
        labels.append(tr("your status message"));
    if (labels.isEmpty())
        return tr("Nothing is paused.");
    return tr("Paused: %1.").arg(labels.join(QStringLiteral(", ")));
}

QString ActivityPause::remainingText() const
{
    if (!active())
        return {};
    const qint64 minutes = qMax<qint64>(1, (m_untilMs - now() + 59999) / 60000);
    return tr("Resumes automatically in %n minute(s).", nullptr,
              static_cast<int>(minutes));
}

QString ActivityPause::audienceText() const
{
    return tr("Matrix presence is account-wide and cannot be limited to one "
              "room. Activity is published in your presence status, which "
              "anyone who can see your presence may read. Private read "
              "receipts still reach your own devices and the homeserver.");
}
