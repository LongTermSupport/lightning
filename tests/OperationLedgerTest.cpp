#include "app/SettingsManager.h"
#include "matrix/OperationLedger.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#ifdef ENABLE_RUST_SDK_BACKEND
#include "matrix/RustSdkMatrixClient.h"
#include "matrix_rust.h"
#endif

namespace {

QJsonObject typedResult(const QString &type, quint64 opId, bool ok)
{
    return QJsonObject{
        { QStringLiteral("type"), type },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("ok"), ok },
    };
}

QJsonObject genericOutcome(quint64 opId, const QString &family,
                           const QString &outcome,
                           const QString &category = QString())
{
    QJsonObject event{
        { QStringLiteral("type"), QStringLiteral("op_outcome") },
        { QStringLiteral("op_id"), static_cast<double>(opId) },
        { QStringLiteral("family"), family },
        { QStringLiteral("outcome"), outcome },
    };
    if (!category.isEmpty())
        event.insert(QStringLiteral("category"), category);
    return event;
}

} // namespace

class OperationLedgerTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_home;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_home.isValid());
        qputenv("XDG_DATA_HOME", m_home.path().toUtf8() + "/data");
        qputenv("XDG_CONFIG_HOME", m_home.path().toUtf8() + "/config");
        qputenv("HOME", m_home.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("operation-ledger-test"));
    }

    void init()
    {
        QSettings settings;
        settings.clear();
        settings.sync();
    }

    void tombstonesStayBoundedAndSuppressOnlyTrackedIds()
    {
        matrix::operations::OperationLedger ledger(2);
        for (quint64 op = 1; op <= 4; ++op) {
            QCOMPARE(ledger.begin(op, 1, matrix::operations::Family::Generic),
                     matrix::operations::Admission::Accepted);
            QVERIFY(ledger.accept(op));
            QCOMPARE(ledger.settle(op, 1, matrix::operations::Family::Generic,
                                   matrix::operations::Outcome::Succeeded)
                         .verdict,
                     matrix::operations::Settlement::Won);
        }
        QVERIFY2(ledger.tombstones() <= ledger.capacity(),
                 "the tombstone set must stay within its bound");
        QCOMPARE(ledger.settle(4, 1, matrix::operations::Family::Generic,
                               matrix::operations::Outcome::Succeeded)
                     .verdict,
                 matrix::operations::Settlement::Duplicate);
        QCOMPARE(ledger.settle(1, 1, matrix::operations::Family::Generic,
                               matrix::operations::Outcome::Succeeded)
                     .verdict,
                 matrix::operations::Settlement::Unknown);
    }

    void refusedDuplicateCannotEraseAnAcceptedOperation()
    {
        using namespace matrix::operations;
        OperationLedger ledger;
        QCOMPARE(ledger.begin(1, 1, Family::Rooms), Admission::Accepted);
        QVERIFY(ledger.accept(1));
        QCOMPARE(ledger.begin(1, 1, Family::Identity), Admission::Duplicate);
        QVERIFY(!ledger.refuse(1));
        QCOMPARE(ledger.pending(), 1);
        QCOMPARE(ledger.settle(1, 1, Family::Rooms, Outcome::Panicked).verdict,
                 Settlement::Won);
        QCOMPARE(ledger.pending(), 0);
    }

#ifdef ENABLE_RUST_SDK_BACKEND
private:
    void deliver(RustSdkMatrixClient &client, const QJsonObject &event)
    {
        const QByteArray raw =
            QJsonDocument(event).toJson(QJsonDocument::Compact);
        client.drainEventsForTest({ raw });
    }

    enum Group3Wrapper { PushRule, Report, EventCache, MediaCache, Group3Count };

    static QString group3Type(int wrapper)
    {
        static const char *const types[] = {
            "push_rules_write", "report_message_result", "event_cache_cleared", "media_cache_cleared",
        };
        return QString::fromLatin1(types[wrapper]);
    }

    static quint64 startGroup3(RustSdkMatrixClient &client, int wrapper)
    {
        switch (wrapper) {
        case PushRule:
            return client.writePushRule(QStringLiteral("master_mute"), {}, QStringLiteral("on"));
        case Report:
            return client.reportMessage(QStringLiteral("!report:localhost"),
                                        QStringLiteral("$event:localhost"), QStringLiteral("spam"));
        case EventCache:
            return client.clearEventCache();
        case MediaCache:
            return client.clearStoredMedia();
        default:
            return 0;
        }
    }

    static QJsonObject group3Panic(int wrapper, quint64 opId)
    {
        static const char *const families[] = { "settings_sync", "rooms", "rooms", "media" };
        QJsonObject event = genericOutcome(opId, QString::fromLatin1(families[wrapper]),
                                           QStringLiteral("panicked"));
        event.insert(QStringLiteral("lifecycle"), 1);
        return event;
    }

    static QJsonObject group3Typed(int wrapper, quint64 opId, bool ok)
    {
        QJsonObject event = typedResult(group3Type(wrapper), opId, ok);
        event.insert(QStringLiteral("lifecycle"), 1);
        if (wrapper == PushRule)
            event.insert(QStringLiteral("kind"), QStringLiteral("master_mute"));
        if (wrapper == Report) {
            event.insert(QStringLiteral("room_id"), QStringLiteral("!report:localhost"));
            event.insert(QStringLiteral("event_id"), QStringLiteral("$event:localhost"));
        }
        if (wrapper == PushRule || wrapper == Report)
            event.insert(QStringLiteral("category"), ok ? QString() : QStringLiteral("forbidden"));
        if (wrapper == MediaCache) {
            event.insert(QStringLiteral("files"), ok ? 3 : 0);
            event.insert(QStringLiteral("bytes"), ok ? 12345 : 0);
        }
        return event;
    }

    static QVariantList group3Arguments(int wrapper, quint64 opId, bool ok, const QString &category)
    {
        QVariantList args{ QVariant::fromValue(opId) };
        if (wrapper == PushRule)
            args.append(QStringLiteral("master_mute"));
        if (wrapper == Report) {
            args.append(QStringLiteral("!report:localhost"));
            args.append(QStringLiteral("$event:localhost"));
        }
        args.append(ok);
        if (wrapper == PushRule || wrapper == Report)
            args.append(category);
        if (wrapper == MediaCache) {
            args.append(QVariant::fromValue<qint64>(ok ? 3 : 0));
            args.append(QVariant::fromValue<qint64>(ok ? 12345 : 0));
        }
        return args;
    }

    struct Group3Signals {
        explicit Group3Signals(RustSdkMatrixClient &client)
            : push(&client, &MatrixClient::pushRuleWriteFinished)
            , report(&client, &MatrixClient::reportMessageFinished)
            , eventCache(&client, &MatrixClient::eventCacheCleared)
            , mediaCache(&client, &MatrixClient::storedMediaCleared)
        {
        }
        QSignalSpy push, report, eventCache, mediaCache;
        const QList<QSignalSpy *> all{ &push, &report, &eventCache, &mediaCache };
        const QSignalSpy &at(int wrapper) const { return *all.at(wrapper); }
        qsizetype count() const { return push.count() + report.count() + eventCache.count() + mediaCache.count(); }
    };

    static void group3Rows()
    {
        QTest::addColumn<int>("wrapper");
        QTest::newRow("push-rule") << int(PushRule);
        QTest::newRow("report-message") << int(Report);
        QTest::newRow("event-cache") << int(EventCache);
        QTest::newRow("stored-media") << int(MediaCache);
    }

    static bool createHandle(RustSdkMatrixClient &client, const QString &storePath)
    {
        client.m_rustHandle = mx_rust_create(storePath.toUtf8().constData());
        if (!client.m_rustHandle)
            return false;
        client.m_handleGeneration = client.m_lifecycle.beginSession();
        return true;
    }

private Q_SLOTS:
    void group3ExceptionalOutcomeSettlesPublicOperation_data()
    {
        group3Rows();
    }

    void group3ExceptionalOutcomeSettlesPublicOperation()
    {
        QFETCH(int, wrapper);
        QTemporaryDir store;
        QTemporaryDir nextStore;
        QVERIFY(store.isValid());
        QVERIFY(nextStore.isValid());
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QVERIFY(createHandle(client, store.path()));
        const auto cleanup = qScopeGuard([&client] {
            client.releaseRustHandle();
            QVERIFY(RustSdkMatrixClient::waitForRustRetirement(
                RustSdkMatrixClient::kStoreCloseBudgetMs));
        });
        Group3Signals completions(client);
        QSignalSpy errors(&client, &MatrixClient::errorOccurred);
        quint64 admitted = 0;
        client.m_operationStartForTest = [&admitted](quint64 opId) {
            admitted = opId;
            return QString();
        };

        const quint64 opId = startGroup3(client, wrapper);
        QVERIFY(opId != 0);
        QCOMPARE(admitted, opId);
        QCOMPARE(client.m_operations.pending(), 1);
        QCOMPARE(completions.count(), 0);
        deliver(client, genericOutcome(opId, QStringLiteral("identity"),
                                       QStringLiteral("panicked")));
        if (wrapper == Report || wrapper == EventCache) {
            deliver(client, group3Typed(wrapper == Report ? EventCache : Report,
                                        opId, true));
        }
        QCOMPARE(completions.count(), 0);
        QCOMPARE(client.m_operations.pending(), 1);

        // All three Rust exceptional paths emit this same reserved envelope.
        const QJsonObject panic = group3Panic(wrapper, opId);
        deliver(client, panic);
        QCOMPARE(completions.count(), 1);
        QCOMPARE(completions.at(wrapper).count(), 1);
        QCOMPARE(completions.at(wrapper).at(0),
                 group3Arguments(wrapper, opId, false, QStringLiteral("panicked")));
        QCOMPARE(client.m_operations.pending(), 0);
        deliver(client, panic);
        deliver(client, group3Typed(wrapper, opId, true));
        deliver(client, group3Typed(wrapper, opId, false));
        QCOMPARE(completions.count(), 1);
        QCOMPARE(errors.count(), 0);

        const quint64 lateId = startGroup3(client, wrapper);
        QVERIFY(lateId != 0);
        QCOMPARE(client.m_operations.pending(), 1);
        const quint64 retired = client.m_handleGeneration;
        client.releaseRustHandle();
        QCOMPARE(client.m_operations.pending(), 0);
        QVERIFY(RustSdkMatrixClient::waitForRustRetirement(
            RustSdkMatrixClient::kStoreCloseBudgetMs));
        QVERIFY(createHandle(client, nextStore.path()));
        client.handleRustEvent(group3Panic(wrapper, lateId), retired);
        client.handleRustEvent(group3Typed(wrapper, lateId, true), retired);
        QCOMPARE(completions.count(), 1);

        const quint64 nextId = startGroup3(client, wrapper);
        QVERIFY(nextId != 0);
        client.handleRustEvent(group3Panic(wrapper, nextId), retired);
        QCOMPARE(client.m_operations.pending(), 1);
        QCOMPARE(completions.count(), 1);
        deliver(client, group3Panic(wrapper, nextId));
        QCOMPARE(completions.count(), 2);
        QCOMPARE(completions.at(wrapper).at(1),
                 group3Arguments(wrapper, nextId, false, QStringLiteral("panicked")));
        QCOMPARE(client.m_operations.pending(), 0);
        QCOMPARE(errors.count(), 0);
    }

    void group3TypedResultsKeepPayloadAndFollowups_data()
    {
        group3Rows();
    }

    void group3TypedResultsKeepPayloadAndFollowups()
    {
        QFETCH(int, wrapper);
        QTemporaryDir store;
        QVERIFY(store.isValid());
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QVERIFY(createHandle(client, store.path()));
        const auto cleanup = qScopeGuard([&client] {
            client.releaseRustHandle();
            QVERIFY(RustSdkMatrixClient::waitForRustRetirement(
                RustSdkMatrixClient::kStoreCloseBudgetMs));
        });
        client.m_operationStartForTest = [](quint64) { return QString(); };
        Group3Signals completions(client);
        QSignalSpy snapshots(&client, &MatrixClient::pushRulesReceived);
        QSignalSpy compactions(&client, &MatrixClient::cacheCompacted);
        QSignalSpy errors(&client, &MatrixClient::errorOccurred);

        for (const bool ok : {false, true}) {
            const quint64 opId = startGroup3(client, wrapper);
            QVERIFY(opId != 0);
            QCOMPARE(client.m_operations.pending(), 1);
            const QJsonObject terminal = group3Typed(wrapper, opId, ok);
            deliver(client, terminal);
            QCOMPARE(completions.at(wrapper).count(), ok ? 2 : 1);
            QCOMPARE(completions.at(wrapper).last(), group3Arguments(
                wrapper, opId, ok, ok ? QString() : QStringLiteral("forbidden")));
            QCOMPARE(client.m_operations.pending(), 0);
            deliver(client, group3Panic(wrapper, opId));
            deliver(client, terminal);
            QCOMPARE(completions.count(), ok ? 2 : 1);
            if (ok && wrapper == PushRule) {
                deliver(client, typedResult(QStringLiteral("push_rules_snapshot"), opId, true));
                QCOMPARE(snapshots.count(), 1);
                QCOMPARE(snapshots.at(0).at(0).toULongLong(), opId);
                QCOMPARE(snapshots.at(0).at(1).toBool(), true);
            } else if (ok && (wrapper == EventCache || wrapper == MediaCache)) {
                const QString compactionStore = wrapper == EventCache
                    ? QStringLiteral("event_cache") : QStringLiteral("media_store");
                QJsonObject followup = typedResult(QStringLiteral("cache_compacted"), opId, true);
                followup.insert(QStringLiteral("store"), compactionStore);
                followup.insert(QStringLiteral("outcome"), QStringLiteral("compacted"));
                followup.insert(QStringLiteral("bytes_before"), 500);
                followup.insert(QStringLiteral("bytes_after"), 100);
                deliver(client, followup);
                QCOMPARE(compactions.count(), 1);
                QCOMPARE(compactions.at(0).at(0).toULongLong(), opId);
                QCOMPARE(compactions.at(0).at(1).toString(), compactionStore);
                QCOMPARE(compactions.at(0).at(2).toString(), QStringLiteral("compacted"));
                QCOMPARE(compactions.at(0).at(3).toLongLong(), 500ll);
                QCOMPARE(compactions.at(0).at(4).toLongLong(), 100ll);
            }
        }
        QCOMPARE(completions.count(), 2);
        QCOMPARE(snapshots.count(), wrapper == PushRule ? 1 : 0);
        QCOMPARE(compactions.count(), (wrapper == EventCache || wrapper == MediaCache) ? 1 : 0);
        QCOMPARE(errors.count(), 0);
    }

    void group3SynchronousRefusalLeavesNoPendingOperation()
    {
        QTemporaryDir store;
        QVERIFY(store.isValid());
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        Group3Signals completions(client);
        QSignalSpy errors(&client, &MatrixClient::errorOccurred);
        for (int wrapper = 0; wrapper < Group3Count; ++wrapper)
            QCOMPARE(startGroup3(client, wrapper), 0ull);
        QCOMPARE(client.m_operations.pending(), 0);
        QVERIFY(createHandle(client, store.path()));
        const auto cleanup = qScopeGuard([&client] {
            client.releaseRustHandle();
            QVERIFY(RustSdkMatrixClient::waitForRustRetirement(
                RustSdkMatrixClient::kStoreCloseBudgetMs));
        });
        for (int wrapper = 0; wrapper < Group3Count; ++wrapper) {
            // A real Rust handle without a Matrix session refuses synchronously.
            QCOMPARE(startGroup3(client, wrapper), 0ull);
            QCOMPARE(client.m_operations.pending(), 0);
            const quint64 refusedId = client.m_opCounter;
            QVERIFY(refusedId != 0);
            deliver(client, group3Panic(wrapper, refusedId));
            deliver(client, group3Typed(wrapper, refusedId, true));
        }
        QCOMPARE(completions.count(), 0);
        QCOMPARE(errors.count(), 0);

        int starts = 0;
        client.m_operationStartForTest = [&starts](quint64) {
            ++starts;
            return QString();
        };
        for (int i = 0; i < client.m_operations.capacity(); ++i)
            QVERIFY(startGroup3(client, PushRule) != 0);
        QCOMPARE(starts, client.m_operations.capacity());
        for (int wrapper = 0; wrapper < Group3Count; ++wrapper)
            QCOMPARE(startGroup3(client, wrapper), 0ull);
        QCOMPARE(starts, client.m_operations.capacity());
        client.retireOperationsForTest();
        QCOMPARE(client.m_operations.pending(), 0);
        QCOMPARE(completions.count(), 0);
    }

    void synchronousRefusalIsQueuedAfterReturnAndLateTerminalIsDropped()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);

        client.setOwnDisplayName(QStringLiteral("New name"), 41);
        QCOMPARE(changed.count(), 0);
        QTRY_COMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toULongLong(), 41ull);
        QCOMPARE(changed.at(0).at(1).toBool(), false);

        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    41, true));
        QTest::qWait(10);
        QCOMPARE(changed.count(), 1);
    }

    void tentativeTerminalIsRejectedUntilTheCallerOwnsTheOperation()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.beginOperationTentativeForTest(
                     42, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 42ull);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    42, true));
        QCOMPARE(changed.count(), 0);

        client.acceptOperationForTest(42);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    42, true));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toULongLong(), 42ull);
        QCOMPARE(changed.at(0).at(1).toBool(), true);
    }

    void queuedTerminalDeliversOneFamilyCompletion()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     43, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 43ull);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    43, true));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(changed.at(0).at(0).toULongLong(), 43ull);
        QCOMPARE(changed.at(0).at(1).toBool(), true);
    }

    void duplicateTypedAndGenericEventsSettleOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);

        QCOMPARE(client.admitOperationForTest(
                     44, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 44ull);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    44, true));
        QCOMPARE(changed.count(), 1);
        deliver(client, genericOutcome(44, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(changed.count(), 1);

        QCOMPARE(client.admitOperationForTest(
                     45, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 45ull);
        deliver(client, genericOutcome(45, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("timeout")));
        QCOMPARE(changed.count(), 2);
        QCOMPARE(changed.at(1).at(0).toULongLong(), 45ull);
        QCOMPARE(changed.at(1).at(1).toBool(), false);
        QCOMPARE(changed.at(1).at(2).toString(), QStringLiteral("timeout"));
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    45, true));
        QCOMPARE(changed.count(), 2);
    }

    void lateSuccessAfterIndeterminateSettlesOnce()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     46, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 46ull);
        QVERIFY(client.markOperationIndeterminateForTest(46));
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    46, true));
        QCOMPARE(changed.count(), 1);
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    46, false));
        QCOMPARE(changed.count(), 1);
    }

    void retirementDropsPendingOwnershipAndRejectsLaterTerminals()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QCOMPARE(client.admitOperationForTest(
                     47, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 47ull);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        client.retireOperationsForTest();
        deliver(client, typedResult(QStringLiteral("own_display_name_result"),
                                    47, true));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(client.operationDiagnosticsForTest().stale, 1ull);
        QCOMPARE(client.admitOperationForTest(
                     48, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 0ull);
    }

    void opIdReusedInANewBridgeIsAcceptedAgain()
    {
        SettingsManager settings;
        settings.setSecretStore(nullptr);
        RustSdkMatrixClient client(&settings);
        QSignalSpy changed(&client, &MatrixClient::ownDisplayNameChanged);
        QCOMPARE(client.admitOperationForTest(
                     49, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 49ull);
        deliver(client, genericOutcome(49, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(changed.count(), 1);

        client.retireOperationsBridgeForTest();
        QCOMPARE(client.admitOperationForTest(
                     49, matrix::operations::Family::Identity,
                     QStringLiteral("display_name")),
                 49ull);
        deliver(client, genericOutcome(49, QStringLiteral("identity"),
                                       QStringLiteral("failed"),
                                       QStringLiteral("network")));
        QCOMPARE(changed.count(), 2);
    }
#endif
};

QTEST_MAIN(OperationLedgerTest)
#include "OperationLedgerTest.moc"
