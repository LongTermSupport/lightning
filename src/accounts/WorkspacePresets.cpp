#include "accounts/WorkspacePresets.h"

#include <QSettings>

namespace {

constexpr auto kStoreKey = "workspaces";

QString cleanName(const QString &name)
{
    return name.simplified().left(32);
}

}

WorkspacePresets::WorkspacePresets(QObject *parent)
    : QObject(parent)
{
    m_load = [] { return QSettings().value(QLatin1String(kStoreKey)).toMap(); };
    m_save = [](const QVariantMap &state) {
        QSettings settings;
        settings.setValue(QLatin1String(kStoreKey), state);
        settings.sync();
    };
    reload();
}

QStringList WorkspacePresets::allowedAccents()
{
    return { QStringLiteral("bolt"), QStringLiteral("green"),
             QStringLiteral("violet"), QStringLiteral("orange"),
             QStringLiteral("red"), QStringLiteral("blue") };
}

void WorkspacePresets::reload()
{
    m_entries = m_load ? m_load() : QVariantMap();
    Q_EMIT changed();
}

void WorkspacePresets::persist()
{
    if (m_save)
        m_save(m_entries);
    Q_EMIT changed();
}

QVariantMap WorkspacePresets::presetFor(const QString &userId) const
{
    return m_entries.value(userId.trimmed()).toMap();
}

QString WorkspacePresets::displayNameFor(const QString &userId) const
{
    return presetFor(userId).value(QStringLiteral("name")).toString();
}

QString WorkspacePresets::accentFor(const QString &userId) const
{
    return presetFor(userId).value(QStringLiteral("accent")).toString();
}

QVariantList WorkspacePresets::presets() const
{
    QVariantList out;
    for (auto it = m_entries.cbegin(); it != m_entries.cend(); ++it) {
        const QVariantMap value = it.value().toMap();
        out.append(QVariantMap{
            { QStringLiteral("userId"), it.key() },
            { QStringLiteral("name"), value.value(QStringLiteral("name")) },
            { QStringLiteral("accent"), value.value(QStringLiteral("accent")) },
        });
    }
    return out;
}

void WorkspacePresets::setPreset(const QString &userId, const QString &name,
                                 const QString &accent)
{
    const QString id = userId.trimmed();
    if (id.isEmpty())
        return;
    const QString cleanAccent = accent.trimmed();
    if (!cleanAccent.isEmpty()
        && !allowedAccents().contains(cleanAccent))
        return;
    const QString clean = cleanName(name);
    if (clean.isEmpty() && cleanAccent.isEmpty()) {
        m_entries.remove(id);
        persist();
        return;
    }
    m_entries.insert(id, QVariantMap{
        { QStringLiteral("name"), clean },
        { QStringLiteral("accent"), cleanAccent },
    });
    persist();
}

void WorkspacePresets::clearPreset(const QString &userId)
{
    if (m_entries.remove(userId.trimmed()) > 0)
        persist();
}
