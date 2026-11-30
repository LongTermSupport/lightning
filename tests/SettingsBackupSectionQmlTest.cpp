#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QSignalSpy>
#include <QtTest/QtTest>

namespace {

class FakeSettingsSync : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool supported READ supported NOTIFY changed)
    Q_PROPERTY(bool enabled READ enabled NOTIFY changed)
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(QString error READ error NOTIFY changed)
    Q_PROPERTY(qint64 lastSyncedMs READ lastSyncedMs NOTIFY changed)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY changed)
    Q_PROPERTY(int choiceDiffering READ choiceDiffering NOTIFY changed)
    Q_PROPERTY(QStringList conflicts READ conflicts NOTIFY changed)
    Q_PROPERTY(QVariantList conflictDetails READ conflictDetails NOTIFY changed)
    Q_PROPERTY(QString removal READ removal NOTIFY changed)
    Q_PROPERTY(bool recovering READ recovering NOTIFY changed)

public:
    bool supported() const { return true; }
    bool enabled() const { return true; }
    QString state() const
    {
        return m_recovering ? (m_error.isEmpty() ? QStringLiteral("recovering")
                                                 : QStringLiteral("recoveryError"))
                            : QStringLiteral("idle");
    }
    QString error() const { return m_error; }
    qint64 lastSyncedMs() const { return 0; }
    int pendingCount() const { return 0; }
    int choiceDiffering() const { return 0; }
    QStringList conflicts() const { return {}; }
    QVariantList conflictDetails() const { return {}; }
    QString removal() const { return {}; }
    bool recovering() const { return m_recovering; }

    Q_INVOKABLE void retry() { ++retries; }
    Q_INVOKABLE void setSyncEnabled(bool) {}
    Q_INVOKABLE void chooseAdoptServer() {}
    Q_INVOKABLE void chooseUploadMine() {}
    Q_INVOKABLE void removeFromServer() {}
    Q_INVOKABLE void acknowledgeConflicts() {}
    Q_INVOKABLE bool restoreConflict(const QString &) { return false; }
    Q_INVOKABLE QString exportSettings(const QUrl &) { return {}; }
    Q_INVOKABLE QVariantMap previewImport(const QUrl &) { return {}; }
    Q_INVOKABLE QVariantMap applyImport() { return {}; }
    Q_INVOKABLE void cancelImport() {}

    void setRecovering(bool on)
    {
        if (m_recovering == on)
            return;
        m_recovering = on;
        Q_EMIT changed();
    }
    void setError(const QString &error)
    {
        if (m_error == error)
            return;
        m_error = error;
        Q_EMIT changed();
    }

    int retries = 0;
Q_SIGNALS:
    void changed();

private:
    bool m_recovering = false;
    QString m_error;
};

class FakeApp : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *settingsSync READ settingsSync CONSTANT)

public:
    explicit FakeApp(FakeSettingsSync *sync) : m_sync(sync) {}
    QObject *settingsSync() const { return m_sync; }
    Q_INVOKABLE QString defaultFileDialogFolder() const { return {}; }

private:
    FakeSettingsSync *m_sync;
};

QObject *findNamed(QQuickItem *item, const QString &name)
{
    if (!item)
        return nullptr;
    if (item->objectName() == name)
        return item;
    for (QQuickItem *child : item->childItems()) {
        if (QObject *hit = findNamed(child, name))
            return hit;
    }
    return nullptr;
}

}

class SettingsBackupSectionQmlTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void aDroppedActiveThemeIsShownInTheImportPreview()
    {
        QQmlApplicationEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&warnings](const QList<QQmlError> &errors) {
                    for (const QQmlError &e : errors)
                        warnings << e.toString();
                });
        QSignalSpy created(&engine, &QQmlApplicationEngine::objectCreated);
        engine.loadFromModule(QStringLiteral("MatrixClient"),
                              QStringLiteral("SettingsBackupSection"));
        if (created.isEmpty())
            QVERIFY(created.wait(8000));
        QObject *root = engine.rootObjects().value(0);
        QVERIFY2(root, qPrintable(warnings.join(QLatin1Char('\n'))));

        const QString name = QStringLiteral("importPreviewActiveThemeDropped");
        QObject *line = root->findChild<QObject *>(name);
        if (!line) {
            QObject *dialog = root->findChild<QObject *>(QStringLiteral("importSettingsPreview"));
            QVERIFY(dialog);
            line = findNamed(dialog->property("contentItem").value<QQuickItem *>(), name);
        }
        QVERIFY(line);
        QVERIFY(line->property("text").toString().contains(QStringLiteral("theme")));

        QVERIFY(!root->property("previewActiveThemeDropped").toBool());
        QVERIFY(root->setProperty("preview",
                                  QVariantMap{ { QStringLiteral("ok"), true },
                                               { QStringLiteral("activeThemeDropped"), true } }));
        QVERIFY(root->property("previewActiveThemeDropped").toBool());
        QVERIFY(root->setProperty("preview",
                                  QVariantMap{ { QStringLiteral("ok"), true } }));
        QVERIFY(!root->property("previewActiveThemeDropped").toBool());
    }

    void staleCleanupStaysPendingSeparatelyUntilRecoveryEnds()
    {
        FakeSettingsSync sync;
        FakeApp application(&sync);
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("app"), &application);
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this,
                [&warnings](const QList<QQmlError> &errors) {
                    for (const QQmlError &e : errors)
                        warnings << e.toString();
                });
        QSignalSpy created(&engine, &QQmlApplicationEngine::objectCreated);
        engine.loadFromModule(QStringLiteral("MatrixClient"),
                              QStringLiteral("SettingsBackupSection"));
        if (created.isEmpty())
            QVERIFY(created.wait(8000));
        QObject *rootObject = engine.rootObjects().value(0);
        auto *root = qobject_cast<QQuickItem *>(rootObject);
        QVERIFY2(root, qPrintable(warnings.join(QLatin1Char('\n'))));

        auto *recovery = qobject_cast<QQuickItem *>(
            findNamed(root, QStringLiteral("settingsSyncRecovery")));
        auto *status = qobject_cast<QQuickItem *>(
            findNamed(root, QStringLiteral("settingsSyncRecoveryStatus")));
        auto *retry = qobject_cast<QQuickItem *>(
            findNamed(root, QStringLiteral("settingsSyncRecoveryRetry")));
        auto *removal = qobject_cast<QQuickItem *>(
            findNamed(root, QStringLiteral("settingsSyncRemovalStatus")));
        QVERIFY(recovery && status && retry && removal);
        QVERIFY(!recovery->isVisible());
        QVERIFY(!removal->isVisible());

        sync.setRecovering(true);
        QTRY_VERIFY(recovery->isVisible());
        QVERIFY(status->property("text").toString().contains(QStringLiteral("Cleaning up")));
        QVERIFY2(!retry->isVisible(), "a pending cleanup offered a retry before it failed");
        QVERIFY2(!removal->isVisible(),
                 "a stale cleanup showed the explicit removal notice");

        sync.setError(QStringLiteral("timeout"));
        QTRY_VERIFY(retry->isVisible());
        const QString failed = status->property("text").toString();
        QVERIFY2(failed.contains(QStringLiteral("Could not confirm")), qPrintable(failed));
        QVERIFY2(failed.contains(QStringLiteral("timeout")), qPrintable(failed));
        QVERIFY2(!removal->isVisible(),
                 "an unverified cleanup claimed the account blob was removed");

        QCOMPARE(sync.retries, 0);
        QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
        QCOMPARE(sync.retries, 1);
        QVERIFY(recovery->isVisible());

        sync.setRecovering(false);
        sync.setError(QString());
        QTRY_VERIFY(!recovery->isVisible());
    }
};

QTEST_MAIN(SettingsBackupSectionQmlTest)
#include "SettingsBackupSectionQmlTest.moc"
