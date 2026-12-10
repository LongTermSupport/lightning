#include "app/DocumentController.h"
#include "matrix/MockMatrixClient.h"

#include <QByteArray>
#include <QSignalSpy>
#include <QtTest>

namespace {

const QString kRoom = QStringLiteral("!room:example.org");
const QString kRoot = QStringLiteral("$root:example.org");

QString change(const QByteArray &bytes)
{
    return QString::fromLatin1(bytes.toBase64());
}

class FakeDocumentClient : public MockMatrixClient
{
public:
    using MockMatrixClient::MockMatrixClient;

    bool supportsProductEvents() const override { return true; }

    quint64 createDocument(const QString &roomId, const QString &docUuid,
                           const QString &title, const QString &actorNonce,
                           const QString &initChange,
                           quint64 viewGeneration) override
    {
        Q_UNUSED(viewGeneration);
        ++createCalls;
        if (failNextCreate) {
            failNextCreate = false;
            return 0;
        }
        lastRoom = roomId;
        lastDocUuid = docUuid;
        lastTitle = title;
        createNonce = actorNonce;
        lastInit = initChange;
        createOp = nextOp++;
        return createOp;
    }

    quint64 sendDocumentChanges(const QString &roomId,
                                const QString &documentEventId,
                                const QString &docUuid,
                                const QString &actorNonce,
                                const QStringList &changes,
                                quint64 viewGeneration) override
    {
        Q_UNUSED(docUuid);
        Q_UNUSED(viewGeneration);
        ++sendCalls;
        lastRoom = roomId;
        lastRoot = documentEventId;
        lastActor = actorNonce;
        batches.append(changes);
        if (failNextSend) {
            failNextSend = false;
            return 0;
        }
        sendOp = nextOp++;
        return sendOp;
    }

    void loseMembership(const QString &room)
    {
        Q_EMIT roomMembershipLost(room, QStringLiteral("left"),
                                  QStringLiteral("Room"));
    }

    void finish(quint64 op, MatrixClient::ProductEventKind kind, bool ok,
                bool shared, const QString &stage,
                const QString &eventId = QString(),
                const QString &category = QString())
    {
        Q_EMIT productEventFinished(op, int(kind), lastRoom, lastDocUuid,
                                    QString(), 0, ok, shared, stage, eventId,
                                    category);
    }

    int createCalls = 0;
    int sendCalls = 0;
    quint64 nextOp = 1;
    quint64 createOp = 0;
    quint64 sendOp = 0;
    QString lastRoom;
    QString lastDocUuid;
    QString lastTitle;
    QString createNonce;
    QString lastActor;
    QString lastInit;
    QString lastRoot;
    QList<QStringList> batches;
    bool failNextSend = false;
    bool failNextCreate = false;
};

} // namespace

class DocumentControllerTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void rootGatesEditsUntilServerEventId()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);

        QVERIFY(controller.createDocument(kRoom, QStringLiteral("Notes"),
                                          change("init")));
        QCOMPARE(client.createCalls, 1);
        QCOMPARE(controller.status(), QStringLiteral("creating"));
        QVERIFY(!controller.canEdit());
        QVERIFY(!client.lastDocUuid.isEmpty());
        QVERIFY(client.lastTitle == QStringLiteral("Notes"));

        const QString edit = change("change");
        QVERIFY(!controller.appendEdits({ edit }));
        QCOMPARE(client.sendCalls, 0);
        QVERIFY(controller.error() == QStringLiteral("no_root"));

        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, false, QStringLiteral("queued"));
        QVERIFY(!controller.canEdit());
        QCOMPARE(controller.status(), QStringLiteral("creating"));

        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.canEdit());
        QCOMPARE(controller.documentId(), kRoot);
        QCOMPARE(controller.status(), QStringLiteral("shared"));
        QCOMPARE(client.createNonce.size(), 32);

        QVERIFY(controller.appendEdits({ edit }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);
        QCOMPARE(client.lastRoot, kRoot);
        QCOMPARE(client.lastActor, client.createNonce);
        QCOMPARE(client.batches.size(), 1);
        QCOMPARE(client.batches.first(), QStringList{ edit });
    }

    void queuedIsSavedLocallyAndSentIsShared()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.appendEdits({ change("one") }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      false, QStringLiteral("queued"));
        QCOMPARE(controller.status(), QStringLiteral("saved_locally"));

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      false, QStringLiteral("retry"));
        QCOMPARE(controller.status(), QStringLiteral("saving"));

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      true, QStringLiteral("sent"),
                      QStringLiteral("$change:example.org"));
        QCOMPARE(controller.status(), QStringLiteral("shared"));

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      true, QStringLiteral("sent"),
                      QStringLiteral("$change:example.org"));
        QCOMPARE(client.sendCalls, 1);
        QCOMPARE(controller.status(), QStringLiteral("shared"));
    }

    void queueWriteFailureLeavesEditsUnsavedAndDoesNotRequeue()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);

        client.failNextSend = true;
        QVERIFY(controller.appendEdits({ change("one") }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);
        QCOMPARE(controller.status(), QStringLiteral("failed"));

        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QCOMPARE(client.sendCalls, 1);
        QCOMPARE(controller.status(), QStringLiteral("failed"));
    }

    void membershipLossBlocksAndPreservesPendingWork()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.appendEdits({ change("one") }));

        client.loseMembership(kRoom);
        QCOMPARE(controller.status(), QStringLiteral("blocked"));
        QVERIFY(!controller.canEdit());
        QVERIFY(!controller.appendEdits({ change("two") }));
        controller.flush();
        QCOMPARE(client.sendCalls, 0);
        QCOMPARE(controller.pendingBatches(), 0);
        QCOMPARE(controller.m_buffer, QStringList{ change("one") });
    }

    void membershipLossKeepsQueuedBatchRepresented()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.appendEdits({ change("one") }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);
        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      false, QStringLiteral("queued"));
        QCOMPARE(controller.status(), QStringLiteral("saved_locally"));

        client.loseMembership(kRoom);
        QCOMPARE(controller.status(), QStringLiteral("blocked"));
        QVERIFY(!controller.canEdit());
        QCOMPARE(controller.pendingBatches(), 1);
        controller.flush();
        QCOMPARE(client.sendCalls, 1);
        QCOMPARE(controller.pendingBatches(), 1);
    }

    void refusedForbiddenRestoresChangesAndBlocks()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.appendEdits({ change("one") }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, false,
                      false, QStringLiteral("refused"), QString(),
                      QStringLiteral("forbidden"));
        QCOMPARE(controller.status(), QStringLiteral("blocked"));
        QCOMPARE(controller.error(), QStringLiteral("forbidden"));
        QVERIFY(!controller.canEdit());
        QCOMPARE(controller.pendingBatches(), 0);
        QCOMPARE(controller.m_buffer, QStringList{ change("one") });
        QVERIFY(!controller.appendEdits({ change("two") }));
        QCOMPARE(client.sendCalls, 1);
    }

    void splitBatchesHonoursEventLimits()
    {
        QVector<QStringList> batches;
        QStringList nine;
        for (int i = 0; i < 9; ++i)
            nine.append(change("abcd"));
        QVERIFY(DocumentController::splitBatches(nine, &batches));
        QCOMPARE(batches.size(), 2);
        QCOMPARE(batches.at(0).size(), 8);
        QCOMPARE(batches.at(1).size(), 1);

        QStringList oversized;
        oversized.append(change(QByteArray(32 * 1024 + 1, 'x')));
        QVERIFY(!DocumentController::splitBatches(oversized, &batches));

        QStringList twoLarge;
        twoLarge.append(change(QByteArray(20 * 1024, 'a')));
        twoLarge.append(change(QByteArray(20 * 1024, 'b')));
        QVERIFY(DocumentController::splitBatches(twoLarge, &batches));
        QCOMPARE(batches.size(), 2);
    }

    void bufferFullRefusesVisiblyAndKeepsBufferedWork()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);

        QStringList full;
        for (int i = 0; i < 1024; ++i)
            full.append(change("abcd"));
        QVERIFY(controller.appendEdits(full));
        QCOMPARE(controller.m_buffer.size(), 1024);

        QVERIFY(!controller.appendEdits({ change("overflow") }));
        QCOMPARE(controller.status(), QStringLiteral("failed"));
        QCOMPARE(controller.error(), QStringLiteral("buffer_full"));
        QCOMPARE(controller.m_buffer.size(), 1024);
        QCOMPARE(client.sendCalls, 0);

        controller.flush();
        QCOMPARE(client.sendCalls, 128);
        QCOMPARE(client.batches.size(), 128);
        QVERIFY(client.batches.first().size() == 8);
        QVERIFY(controller.m_buffer.isEmpty());
        QCOMPARE(controller.pendingBatches(), 128);
    }

    void oversizedEditIsRefusedAndBufferUnchanged()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);

        QVERIFY(!controller.appendEdits(
            { change(QByteArray(32 * 1024 + 1, 'x')) }));
        QCOMPARE(controller.status(), QStringLiteral("failed"));
        QCOMPARE(controller.error(), QStringLiteral("change_too_large"));
        QVERIFY(controller.m_buffer.isEmpty());
        QCOMPARE(client.sendCalls, 0);
    }

    void restartForgetsRamOnlyBufferedEdit()
    {
        FakeDocumentClient client;
        {
            DocumentController first;
            first.setClient(&client);
            first.createDocument(kRoom, QStringLiteral("Notes"),
                                 change("init"));
            client.finish(client.createOp,
                          MatrixClient::ProductEventKind::Document, true,
                          true, QStringLiteral("sent"), kRoot);
            QVERIFY(first.appendEdits({ change("one") }));
            QCOMPARE(first.m_buffer, QStringList{ change("one") });
        }
        QCOMPARE(client.sendCalls, 0);

        DocumentController restarted;
        restarted.setClient(&client);
        QCOMPARE(restarted.status(), QStringLiteral("unavailable"));
        QVERIFY(!restarted.canEdit());
        QVERIFY(!restarted.appendEdits({ change("two") }));
        QCOMPARE(restarted.error(), QStringLiteral("no_root"));
        QCOMPARE(restarted.pendingBatches(), 0);
        QVERIFY(client.batches.isEmpty());
    }

    void rootAdmissionFailureIsUnavailableAndCreationCanRetry()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);

        client.failNextCreate = true;
        QVERIFY(!controller.createDocument(kRoom, QStringLiteral("Notes"),
                                           change("init")));
        QCOMPARE(controller.status(), QStringLiteral("unavailable"));
        QCOMPARE(controller.error(), QStringLiteral("unsupported"));
        QVERIFY(!controller.canEdit());
        QCOMPARE(client.createCalls, 1);

        QVERIFY(controller.createDocument(kRoom, QStringLiteral("Notes"),
                                          change("init")));
        QCOMPARE(controller.status(), QStringLiteral("creating"));
        QCOMPARE(client.createCalls, 2);
    }

    void staleCallbackForUnknownOperationIsIgnored()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.appendEdits({ change("one") }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);

        client.finish(999, MatrixClient::ProductEventKind::DocumentChange,
                      true, true, QStringLiteral("sent"),
                      QStringLiteral("$stale:example.org"));
        QCOMPARE(controller.status(), QStringLiteral("saving"));
        QCOMPARE(controller.documentId(), kRoot);
        QCOMPARE(controller.pendingBatches(), 1);
        QCOMPARE(client.sendCalls, 1);
    }

    void failedSendKeepsOneBatchWithoutRequeue()
    {
        FakeDocumentClient client;
        DocumentController controller;
        controller.setClient(&client);
        controller.createDocument(kRoom, QStringLiteral("Notes"),
                                  change("init"));
        client.finish(client.createOp, MatrixClient::ProductEventKind::Document,
                      true, true, QStringLiteral("sent"), kRoot);
        QVERIFY(controller.appendEdits({ change("one") }));
        QTRY_COMPARE_WITH_TIMEOUT(client.sendCalls, 1, 2000);

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, false,
                      false, QStringLiteral("failed"), QString(),
                      QStringLiteral("network_error"));
        QCOMPARE(controller.status(), QStringLiteral("failed"));
        QCOMPARE(controller.error(), QStringLiteral("network_error"));
        QCOMPARE(controller.pendingBatches(), 1);
        QCOMPARE(client.sendCalls, 1);

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      false, QStringLiteral("retry"));
        QCOMPARE(controller.status(), QStringLiteral("saving"));
        QCOMPARE(controller.pendingBatches(), 1);
        QCOMPARE(client.sendCalls, 1);

        client.finish(client.sendOp,
                      MatrixClient::ProductEventKind::DocumentChange, true,
                      true, QStringLiteral("sent"),
                      QStringLiteral("$change:example.org"));
        QCOMPARE(controller.status(), QStringLiteral("shared"));
        QCOMPARE(client.sendCalls, 1);
    }
};

QTEST_GUILESS_MAIN(DocumentControllerTest)
#include "DocumentControllerTest.moc"
