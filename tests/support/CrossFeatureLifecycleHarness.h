#pragma once

#include "app/AppController.h"
#include "app/SettingsManager.h"
#include "matrix/MockMatrixClient.h"
#include "storage/SecretStore.h"

#include <QHash>
#include <QtTest>

#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace crossfeature {

inline const QString kAlice = QStringLiteral("@alice:one.example");
inline const QString kBob = QStringLiteral("@bob:two.example");
inline const QString kHsOne = QStringLiteral("https://one.example");
inline const QString kHsTwo = QStringLiteral("https://two.example");

class FakeSecretStore final : public SecretStore
{
public:
    explicit FakeSecretStore(QObject *parent = nullptr) : SecretStore(parent) {}

    bool isSecure() const override { return true; }
    bool isAvailable() const override { return true; }
    QString backendName() const override { return QStringLiteral("test"); }

    bool storeSecret(const QString &userId, const QString &key,
                     const QString &value) override
    {
        m_values.insert(userId + QLatin1Char('/') + key, value);
        return true;
    }

    QString readSecret(const QString &userId,
                       const QString &key) const override
    {
        return m_values.value(userId + QLatin1Char('/') + key);
    }

    bool deleteSecret(const QString &userId, const QString &key) override
    {
        m_values.remove(userId + QLatin1Char('/') + key);
        return true;
    }

    bool clearAccountSecrets(const QString &userId) override
    {
        const QString prefix = userId + QLatin1Char('/');
        for (auto it = m_values.begin(); it != m_values.end();) {
            if (it.key().startsWith(prefix))
                it = m_values.erase(it);
            else
                ++it;
        }
        return true;
    }

    QString lastError() const override { return {}; }

private:
    QHash<QString, QString> m_values;
};

class CallbackScheduler
{
public:
    void hold(QString label, std::function<void()> callback)
    {
        m_held.push_back({ std::move(label), std::move(callback) });
    }

    int pending() const { return int(m_held.size()); }

    bool release(const QString &label)
    {
        for (auto it = m_held.begin(); it != m_held.end(); ++it) {
            if (it->first == label) {
                std::function<void()> callback = std::move(it->second);
                m_held.erase(it);
                callback();
                return true;
            }
        }
        return false;
    }

    void releaseAll()
    {
        while (!m_held.empty()) {
            std::function<void()> callback = std::move(m_held.front().second);
            m_held.erase(m_held.begin());
            callback();
        }
    }

    void releaseReverse()
    {
        while (!m_held.empty()) {
            std::function<void()> callback = std::move(m_held.back().second);
            m_held.pop_back();
            callback();
        }
    }

private:
    std::vector<std::pair<QString, std::function<void()>>> m_held;
};

inline void saveAliceBob(AppController &app)
{
    SettingsManager *settings = app.settings();
    settings->saveSession(kHsOne, kAlice, QStringLiteral("ALICEDEV"),
                          QStringLiteral("alice-token-fixture"));
    settings->saveSession(kHsTwo, kBob, QStringLiteral("BOBDEV"),
                          QStringLiteral("bob-token-fixture"));
}

inline void beginSwitch(AppController &app, const QString &userId)
{
    app.switchToAccount(userId);
}

inline void completeSwitch(AppController &app, const QString &userId)
{
    QTRY_VERIFY(!app.accountSwitching());
    QTRY_COMPARE(app.auth()->currentUserId(), userId);
}

inline void switchTo(AppController &app, const QString &userId)
{
    beginSwitch(app, userId);
    completeSwitch(app, userId);
}

inline MockMatrixClient *mockClient(AppController &app)
{
    return app.findChild<MockMatrixClient *>();
}

} // namespace crossfeature
