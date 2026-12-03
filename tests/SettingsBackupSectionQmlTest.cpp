#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QSignalSpy>
#include <QtTest/QtTest>

namespace {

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
    void deviceProfilesArePreviewedBeforeTheyAreApplied()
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

        QVERIFY(root->findChild<QObject *>(QStringLiteral("deviceProfilesCard")));
        QVERIFY(root->findChild<QObject *>(QStringLiteral("deviceProfileName")));
        QVERIFY(root->findChild<QObject *>(QStringLiteral("deviceProfileCombo")));
        QVERIFY(root->findChild<QObject *>(QStringLiteral("deviceProfileSave")));
        QVERIFY(root->findChild<QObject *>(QStringLiteral("deviceProfilePreviewButton")));
        QObject *dialog =
            root->findChild<QObject *>(QStringLiteral("deviceProfilePreview"));
        QVERIFY(dialog);
        QObject *list = findNamed(dialog->property("contentItem").value<QQuickItem *>(),
                                  QStringLiteral("deviceProfilePreviewList"));
        QVERIFY(list);

        QVariantMap row;
        row.insert(QStringLiteral("label"), QStringLiteral("Interface Zoom"));
        row.insert(QStringLiteral("fromText"), QStringLiteral("100%"));
        row.insert(QStringLiteral("toText"), QStringLiteral("80%"));
        row.insert(QStringLiteral("scope"), QStringLiteral("device"));
        row.insert(QStringLiteral("restart"), QStringLiteral("restart"));
        QVariantMap preview;
        preview.insert(QStringLiteral("ok"), true);
        preview.insert(QStringLiteral("name"), QStringLiteral("Desk"));
        preview.insert(QStringLiteral("changes"), QVariantList{ row });
        QVERIFY(root->setProperty("profilePreview", preview));
        QCOMPARE(root->property("profilePreview").toMap().value("name").toString(),
                 QStringLiteral("Desk"));
    }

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
    void aPreviewChangeRowNamesItsScopeAndRestartEffect()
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

        QVariant result;
        const QVariant accountRow = QVariantMap{
            { QStringLiteral("scope"), QStringLiteral("account") },
            { QStringLiteral("restarts"), false } };
        const QVariant deviceRow = QVariantMap{
            { QStringLiteral("scope"), QStringLiteral("device") },
            { QStringLiteral("restarts"), true } };
        const QVariant plainRow = QVariantMap{
            { QStringLiteral("restarts"), false } };
        QVERIFY2(QMetaObject::invokeMethod(
                     root, "scopeText", Q_RETURN_ARG(QVariant, result),
                     Q_ARG(QVariant, accountRow)),
                 "the import preview has no per-row scope text");
        QCOMPARE(result.toString(), QStringLiteral(" · synced to your account"));

        QVERIFY(QMetaObject::invokeMethod(
            root, "scopeText", Q_RETURN_ARG(QVariant, result),
            Q_ARG(QVariant, deviceRow)));
        QCOMPARE(result.toString(),
                 QStringLiteral(" · this device only · takes effect after restart"));

        QVERIFY(QMetaObject::invokeMethod(
            root, "scopeText", Q_RETURN_ARG(QVariant, result),
            Q_ARG(QVariant, plainRow)));
        QCOMPARE(result.toString(), QString());
    }
};

QTEST_MAIN(SettingsBackupSectionQmlTest)
#include "SettingsBackupSectionQmlTest.moc"
