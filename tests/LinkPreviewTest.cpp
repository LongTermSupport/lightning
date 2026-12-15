
#include "app/SettingsManager.h"
#include "matrix/MatrixClient.h"
#include "models/LinkPreview.h"
#include "models/LinkPreviewController.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

class FakeClient final : public MatrixClient
{
    Q_OBJECT
public:
    using MatrixClient::MatrixClient;

    quint64 nextOp = 1;
    quint64 lastOp = 0;
    QStringList requestedUrls;

    bool supports = true;
    bool supportsUrlPreview() const override { return supports; }
    quint64 fetchUrlPreview(const QString &url) override
    {
        requestedUrls.append(url);
        lastOp = nextOp++;
        return lastOp;
    }

    void succeed(quint64 opId, const QVariantMap &fields)
    {
        Q_EMIT urlPreviewFinished(opId, true, fields, QString());
    }
    void fail(quint64 opId, const QString &category)
    {
        Q_EMIT urlPreviewFinished(opId, false, {}, category);
    }
    void failWithDiagnostics(quint64 opId, const QString &category,
                             int httpStatus, int redirectCount)
    {
        Q_EMIT urlPreviewFinished(opId, false, {}, category, httpStatus,
                                  redirectCount);
    }

    void login(const QString &, const QString &, const QString &) override {}
    void logout() override { Q_EMIT loggedOut(); }
    bool restoreSession() override { return false; }
    bool isLoggedIn() const override { return true; }
    QString currentUserId() const override { return QStringLiteral("@me:example.org"); }
    QString homeserverUrl() const override { return {}; }
    void startSync() override {}
    void stopSync() override {}
    ConnectionState connectionState() const override { return Syncing; }
    QList<RoomInfo> rooms() const override { return {}; }
    QList<TimelineEvent> timeline(const QString &) const override { return {}; }
    QString displayNameFor(const QString &, const QString &id) const override { return id; }
    QString avatarMxcFor(const QString &, const QString &) const override { return {}; }
    QStringList typingUsersFor(const QString &) const override { return {}; }
    QUrl mediaDownloadUrl(const QString &) const override { return {}; }
    QUrl mediaThumbnailUrl(const QString &, int, int, bool) const override { return {}; }
    void sendTextMessage(const QString &, const QString &) override {}
    void sendReply(const QString &, const QString &, const QString &) override {}
    void editMessage(const QString &, const QString &, const QString &) override {}
    void redactEvent(const QString &, const QString &, const QString &) override {}
    void toggleReaction(const QString &, const QString &, const QString &) override {}
    void sendTyping(const QString &, bool, int) override {}
    void sendReadReceipt(const QString &, const QString &) override {}
    void sendImage(const QString &, const QString &) override {}
    void sendFile(const QString &, const QString &) override {}
    void loadOlderMessages(const QString &) override {}
    bool canPaginate(const QString &) const override { return false; }
    bool paginating(const QString &) const override { return false; }
};

}

class LinkPreviewTest : public QObject
{
    Q_OBJECT

public:
    LinkPreviewTest() = default;

private:
    QTemporaryDir m_configHome;

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_configHome.isValid());
        qputenv("XDG_CONFIG_HOME", m_configHome.path().toUtf8());
        QCoreApplication::setOrganizationName(QStringLiteral("MatrixClientTests"));
        QCoreApplication::setApplicationName(QStringLiteral("link-preview-test"));
    }

    void extractsFirstHttpsUrl()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(
                     QStringLiteral("look at https://example.org/a and "
                                    "https://example.org/b")),
                 QStringLiteral("https://example.org/a"));
        QCOMPARE(firstPreviewableUrl(QStringLiteral("http://plain.example/x")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral("no links here")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QString()), QString());
    }

    void matrixToUrlsAreNeverPreviewCandidates()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "[@test](https://matrix.to/#/%40test%3Amatrix.example.org)")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "join https://matrix.to/#/#room:example.org")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "see https://MATRIX.TO/#/!room:example.org/$event")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "[@test](https://matrix.to/#/%40test%3Ax) also "
                     "https://example.org/story")),
                 QStringLiteral("https://example.org/story"));
    }

    void trailingPunctuationIsTrimmed()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(QStringLiteral("see https://example.org/page.")),
                 QStringLiteral("https://example.org/page"));
        QCOMPARE(firstPreviewableUrl(QStringLiteral("see https://example.org/page!?")),
                 QStringLiteral("https://example.org/page"));
        QCOMPARE(firstPreviewableUrl(
                     QStringLiteral("(see https://example.org/page)")),
                 QStringLiteral("https://example.org/page"));
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "(https://en.wikipedia.org/wiki/Foo_(bar))")),
                 QStringLiteral("https://en.wikipedia.org/wiki/Foo_(bar)"));
    }

    void unsafeSchemesNeverMatch()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(QStringLiteral("javascript:alert(1)")),
                 QString());
        QCOMPARE(firstPreviewableUrl(
                     QStringLiteral("data:text/html;base64,AAAA")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral("file:///etc/passwd")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral("blob:https://x/1")),
                 QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "javascript:x https://example.org/ok")),
                 QStringLiteral("https://example.org/ok"));
    }

    void userinfoUrlsAreRejected()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "https://user:secret@example.org/private")),
                 QString());
    }

    void codeSpansAreExcluded()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "`https://example.org/in-code` then https://example.org/real")),
                 QStringLiteral("https://example.org/real"));
        QCOMPARE(firstPreviewableUrl(QStringLiteral(
                     "```\nhttps://example.org/block\n``` nothing else")),
                 QString());
    }

    void malformedUrlsAreSkipped()
    {
        using matrix::link_preview::firstPreviewableUrl;
        QCOMPARE(firstPreviewableUrl(QStringLiteral("https://")), QString());
        QCOMPARE(firstPreviewableUrl(QStringLiteral("https://%zz/")), QString());
    }

    void mxcLinksAndMediaDownloadUrlsCanonicalise()
    {
        using namespace matrix::link_preview;
        QCOMPARE(firstMxcMediaUrl(QStringLiteral(
                     "t10 link mxc image mxc://gui.pilot/abc123XYZ")),
                 QStringLiteral("mxc://gui.pilot/abc123XYZ"));
        QCOMPARE(firstMxcMediaUrl(QStringLiteral("see mxc://gui.pilot/abc.")),
                 QStringLiteral("mxc://gui.pilot/abc"));
        QCOMPARE(firstMxcMediaUrl(QStringLiteral(
                     "t10 link mxc http http://127.0.0.1:18008/_matrix/media/v3/download/gui.pilot/abc")),
                 QStringLiteral("mxc://gui.pilot/abc"));
        QCOMPARE(mxcFromMediaDownloadUrl(QStringLiteral(
                     "https://example.org:8448/_matrix/media/v3/thumbnail/example.org:8448/xyz_9?width=64")),
                 QStringLiteral("mxc://example.org:8448/xyz_9"));
        QCOMPARE(mxcFromMediaDownloadUrl(QStringLiteral(
                     "https://hs.example/_matrix/client/v1/media/download/s.example/m1/cat.png")),
                 QStringLiteral("mxc://s.example/m1"));
        for (const char *bad : { "mxc://e.org/a/b", "mxc://e.org/a?x=1",
                                 "mxc://e.org/a#f", "mxc://e.org/..",
                                 "mxc://user@e.org/a", "mxc://e.org/",
                                 "https://u:p@e.org/_matrix/media/v3/download/e.org/a",
                                 "https://e.org/not-media/download/e.org/a",
                                 "javascript:mxc://e.org/a" }) {
            QCOMPARE(mxcFromMediaDownloadUrl(QString::fromLatin1(bad)), QString());
        }
        QCOMPARE(firstMxcMediaUrl(QStringLiteral("`mxc://e.org/in-code`")), QString());
        QCOMPARE(firstMxcMediaUrl(QStringLiteral("blob:mxc://e.org/a")), QString());
        QCOMPARE(firstPreviewCandidateUrl(QStringLiteral(
                     "mxc://gui.pilot/first then https://example.org/second")),
                 QStringLiteral("mxc://gui.pilot/first"));
        QCOMPARE(firstPreviewCandidateUrl(QStringLiteral(
                     "https://example.org/first then mxc://gui.pilot/second")),
                 QStringLiteral("https://example.org/first"));
        QCOMPARE(firstPreviewCandidateUrl(QStringLiteral(
                     "https://hs.example/_matrix/media/v3/download/s.example/m1")),
                 QStringLiteral("mxc://s.example/m1"));
    }

    void mxcMessageTextIsLinkifiedOnlyWhenValid()
    {
        using namespace matrix::link_preview;
        const QString html = linkifiedMessageHtml(QStringLiteral(
            "pic mxc://gui.pilot/abc123 done"));
        QVERIFY2(html.contains(QStringLiteral(
                     "<a href=\"mxc://gui.pilot/abc123\">mxc://gui.pilot/abc123</a>")),
                 qPrintable(html));
        QVERIFY(!linkifiedMessageHtml(QStringLiteral("mxc://e.org/a/b"))
                     .contains(QStringLiteral("href=")));
        QVERIFY(!linkifiedMessageHtml(QStringLiteral("mxc://user@e.org/a"))
                     .contains(QStringLiteral("href=")));
        QVERIFY(!linkifiedTopicHtml(QStringLiteral("mxc://e.org/a"))
                     .contains(QStringLiteral("href=")));
    }

    void sanitizedHostOmitsEverythingSensitive()
    {
        using matrix::link_preview::sanitizedHost;
        QCOMPARE(sanitizedHost(QStringLiteral(
                     "https://example.org/path?token=SECRET#frag")),
                 QStringLiteral("example.org"));
    }

    void linkifiesOnlySafeHttpAndHttpsWithPunctuation()
    {
        using namespace matrix::link_preview;
        const QString html = linkifiedMessageHtml(QStringLiteral(
            "One http://example.org/a, two https://example.org/b?q=1#x. "));
        QVERIFY(html.contains(QStringLiteral("href=\"http://example.org/a\"")));
        QVERIFY(html.contains(QStringLiteral("href=\"https://example.org/b?q=1#x\"")));
        QVERIFY(!html.contains(QStringLiteral("#x.\"")));
        QVERIFY(!linkifiedMessageHtml(QStringLiteral("javascript:alert(1)"))
                     .contains(QStringLiteral("href=")));
        QVERIFY(!linkifiedMessageHtml(QStringLiteral("file:///tmp/x"))
                     .contains(QStringLiteral("href=")));
        QVERIFY(!linkifiedMessageHtml(QStringLiteral("https://u:p@example.org/x"))
                     .contains(QStringLiteral("href=")));
        QVERIFY(isSafeExternalUrl(QUrl(QStringLiteral("https://example.org/x"))));
        QVERIFY(!isSafeExternalUrl(QUrl(QStringLiteral("data:text/plain,x"))));
        QVERIFY(!isSafeExternalUrl(QUrl(QStringLiteral("file:///tmp/x"))));
    }

    void topicsLinkWebAndBareWwwHostsAndNothingElse()
    {
        using namespace matrix::link_preview;
        const QString html = linkifiedTopicHtml(QStringLiteral(
            "Rules: https://example.org/rules and www.example.com/faq."));
        QVERIFY(html.contains(QStringLiteral("href=\"https://example.org/rules\"")));
        QVERIFY2(html.contains(QStringLiteral(
                     "<a href=\"https://www.example.com/faq\">www.example.com/faq</a>.")),
                 qPrintable(html));
        QVERIFY(linkifiedTopicHtml(QStringLiteral("(www.example.org)"))
                    .contains(QStringLiteral("href=\"https://www.example.org\"")));

        for (const char *text : { "foo.www.example.org", "a@www.example.org",
                                  "/www.example.org", "www.x" }) {
            QVERIFY2(!linkifiedTopicHtml(QString::fromLatin1(text))
                          .contains(QStringLiteral("href=")),
                     text);
        }

        const QString hostile = linkifiedTopicHtml(QStringLiteral(
            "javascript:alert(1) data:text/html,x file:///etc/passwd "
            "ftp://example.org <a href=\"javascript:alert(2)\">x</a>"));
        QVERIFY2(!hostile.contains(QStringLiteral("href=\"")), qPrintable(hostile));
        QVERIFY(hostile.contains(QStringLiteral("&lt;a href=")));
        QVERIFY(!hostile.contains(QStringLiteral("<a ")));

        QCOMPARE(linkifiedTopicHtml(QStringLiteral("one\ntwo")),
                 QStringLiteral("one<br>two"));

        QVERIFY(!linkifiedMessageHtml(QStringLiteral("www.example.com/faq"))
                     .contains(QStringLiteral("href=")));
    }

    void gifClassificationTrustsMimeNotSuffix()
    {
        using namespace matrix::link_preview;
        QCOMPARE(classifyGif(QStringLiteral("image/gif"), 1024, 200, 200),
                 GifClass::Gif);
        QCOMPARE(classifyGif(QStringLiteral("text/html"), 1024, 0, 0),
                 GifClass::NotGif);
        QCOMPARE(classifyGif(QStringLiteral("IMAGE/GIF; charset=binary"),
                             1024, 10, 10),
                 GifClass::Gif);
        QCOMPARE(classifyGif(QString(), 1024, 10, 10), GifClass::NotGif);
    }

    void gifSafetyLimitsApply()
    {
        using namespace matrix::link_preview;
        GifLimits limits;
        limits.maxBytes = 1000;
        limits.maxWidth = 100;
        limits.maxHeight = 100;
        QCOMPARE(classifyGif(QStringLiteral("image/gif"), 2000, 10, 10, limits),
                 GifClass::Oversized);
        QCOMPARE(classifyGif(QStringLiteral("image/gif"), 10, 500, 10, limits),
                 GifClass::Oversized);
        QCOMPARE(classifyGif(QStringLiteral("image/gif"), 10, 10, 500, limits),
                 GifClass::Oversized);
        QCOMPARE(classifyGif(QStringLiteral("image/gif"), 10, 10, 10, limits),
                 GifClass::Gif);
    }

    void unencryptedRoomAutoLoads()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"),
false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("loading"));
        QCOMPARE(client.requestedUrls.size(), 1);

        client.succeed(client.lastOp,
                       { { QStringLiteral("title"), QStringLiteral("Example") } });
        const QVariantMap loaded = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"), false);
        QCOMPARE(loaded.value(QStringLiteral("state")).toString(),
                 QStringLiteral("loaded"));
        QCOMPARE(loaded.value(QStringLiteral("title")).toString(),
                 QStringLiteral("Example"));
    }

    // A controller never handed a policy contacts nothing: the fetch is
    // client-side, so a fail-open default would leak the reader's IP to a host
    // the sender chose.
    void issueAndPullLinksGetAContextCardWithoutFetching()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$issue"),
            QStringLiteral("See https://github.com/octo/repo/issues/7?access_token=SECRET"),
            false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("context"));
        QCOMPARE(state.value(QStringLiteral("provider")).toString(),
                 QStringLiteral("GitHub"));
        QCOMPARE(state.value(QStringLiteral("kind")).toString(),
                 QStringLiteral("issue"));
        QCOMPARE(state.value(QStringLiteral("owner")).toString(),
                 QStringLiteral("octo"));
        QCOMPARE(state.value(QStringLiteral("repo")).toString(),
                 QStringLiteral("repo"));
        QCOMPARE(state.value(QStringLiteral("number")).toInt(), 7);
        QCOMPARE(state.value(QStringLiteral("url")).toString(),
                 QStringLiteral("https://github.com/octo/repo/issues/7"));
        QVERIFY(!state.value(QStringLiteral("url")).toString().contains(
            QStringLiteral("SECRET")));
        QCOMPARE(client.requestedUrls.size(), 0);

        const QVariantMap pull = controller.previewFor(
            QStringLiteral("$pull"),
            QStringLiteral("https://gitlab.com/group/repo/-/merge_requests/9"),
            false);
        QCOMPARE(pull.value(QStringLiteral("state")).toString(),
                 QStringLiteral("context"));
        QCOMPARE(pull.value(QStringLiteral("provider")).toString(),
                 QStringLiteral("GitLab"));
        QCOMPARE(pull.value(QStringLiteral("kind")).toString(),
                 QStringLiteral("pull"));
        QCOMPARE(client.requestedUrls.size(), 0);

        controller.requestPreview(QStringLiteral("$issue"));
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void anIssueCardDoesNotNeedPreviewSupport()
    {
        FakeClient client;
        client.supports = false;
        LinkPreviewController controller;
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"),
            QStringLiteral("https://codeberg.org/a/b/issues/4"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("context"));
        QCOMPARE(client.requestedUrls.size(), 0);

        const QVariantMap ordinary = controller.previewFor(
            QStringLiteral("$2"),
            QStringLiteral("https://example.org/a"), false);
        QCOMPARE(ordinary.value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));
    }

    void aHostOutsideTheForgeListStaysAnOrdinaryLink()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"),
            QStringLiteral("https://git.example.org/o/r/issues/1"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(client.requestedUrls.size(), 0);
    }

    void aConfiguredPreviewPolicyStillLoadsAnIssueLink()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"),
            QStringLiteral("https://github.com/octo/repo/issues/7"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("loading"));
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void controllerDefaultsToNoAutomaticFetch()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"),
false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(client.requestedUrls.size(), 0);
    }

    void unencryptedAutoLoadSettingIsRespected()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.setAutoLoadUnencrypted(false);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(client.requestedUrls.size(), 0);
    }

    void freshEventRowFetchesOnlyAfterShowWhenAutoLoadIsOff()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);
        controller.setAutoLoadUnencrypted(false);
        controller.setAllowEncrypted(false);

        const QString room = QStringLiteral("!room:example.org");
        const QString event = QStringLiteral("$stable");
        const QString body = QStringLiteral("see https://example.org/small.png");

        QVariantMap state = controller.previewForEvent(room, event, body, false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(client.requestedUrls.size(), 0);

        state = controller.previewForEvent(room, event, body, false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(client.requestedUrls.size(), 0);

        controller.requestPreviewForEvent(room, event);
        QCOMPARE(client.requestedUrls.size(), 1);
        QCOMPARE(client.requestedUrls.first(),
                 QStringLiteral("https://example.org/small.png"));

        state = controller.previewForEvent(room, event, body, false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("loading"));
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void encryptedRoomNeverAutoLoads()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/secret"),
true);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(state.value(QStringLiteral("host")).toString(),
                 QStringLiteral("example.org"));
        QCOMPARE(client.requestedUrls.size(), 0);
    }

    void explicitConsentLoadsEncryptedPreview()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/secret"), true);
        controller.requestPreview(QStringLiteral("$1"));
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void encryptedOptInSettingEnablesAutoLoad()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.setAllowEncrypted(true);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/x"), true);
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void duplicateUrlsShareOneRequest()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        QSignalSpy changed(&controller, &LinkPreviewController::previewChanged);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/a"), false);
        controller.previewFor(QStringLiteral("$2"),
                              QStringLiteral("see https://example.org/a too"),
                              false);
        QCOMPARE(client.requestedUrls.size(), 1);

        client.succeed(client.lastOp, {});
        QCOMPARE(changed.count(), 2);
    }

    void failureIsRetryableAndDoesNotAffectMessages()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/a"), false);
        client.fail(client.lastOp, QStringLiteral("network"));

        const QVariantMap failed = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"), false);
        QCOMPARE(failed.value(QStringLiteral("state")).toString(),
                 QStringLiteral("failed"));
        QCOMPARE(failed.value(QStringLiteral("retryable")).toBool(), true);

        controller.retry(QStringLiteral("$1"));
        QCOMPARE(client.requestedUrls.size(), 2);
    }

    void terminalFailureIsSuppressedAndCannotRetry()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/direct.svg"), false);
        client.fail(client.lastOp, QStringLiteral("unsupported_mime"));
        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/direct.svg"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(), QStringLiteral("none"));
        controller.retry(QStringLiteral("$1"));
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void httpTerminalFailureShowsUnavailableAndCannotRetry()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);

        const QString room = QStringLiteral("!room:example.org");
        const QString eventId = QStringLiteral("$e1");
        const QString body = QStringLiteral("see https://example.org/missing");
        QCOMPARE(controller.previewForEvent(room, eventId, body, false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QVERIFY(client.requestedUrls.isEmpty());

        controller.requestPreviewForEvent(room, eventId);
        QCOMPARE(client.requestedUrls.size(), 1);
        client.failWithDiagnostics(client.lastOp,
                                   QStringLiteral("http_terminal"), 404, 0);

        const QVariantMap failed =
            controller.previewForEvent(room, eventId, body, false);
        QCOMPARE(failed.value(QStringLiteral("state")).toString(),
                 QStringLiteral("failed"));
        QCOMPARE(failed.value(QStringLiteral("category")).toString(),
                 QStringLiteral("http_terminal"));
        QCOMPARE(failed.value(QStringLiteral("retryable")).toBool(), false);
        QVERIFY(!failed.contains(QStringLiteral("httpStatus")));
        QVERIFY(!failed.contains(QStringLiteral("redirects")));

        controller.retryForEvent(room, eventId);
        QCOMPARE(client.requestedUrls.size(), 1);
    }

    void emptySuccessBecomesNoPreviewNotALoadedCard()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        controller.previewFor(QStringLiteral("$1"),
                               QStringLiteral("https://example.org/a"), false);
        client.succeed(client.lastOp, {});
        QCOMPARE(controller.previewFor(QStringLiteral("$1"),
                                       QStringLiteral("https://example.org/a"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));

        controller.previewFor(QStringLiteral("$2"),
                               QStringLiteral("https://example.org/b"), false);
        client.succeed(client.lastOp,
                       { { QStringLiteral("title"), QStringLiteral("   ") } });
        QCOMPARE(controller.previewFor(QStringLiteral("$2"),
                                       QStringLiteral("https://example.org/b"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));

        controller.previewFor(QStringLiteral("$3"),
                               QStringLiteral("https://example.org/c"), false);
        client.succeed(client.lastOp,
                       { { QStringLiteral("description"),
                           QStringLiteral("Only a description") } });
        QCOMPARE(controller.previewFor(QStringLiteral("$3"),
                                       QStringLiteral("https://example.org/c"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("loaded"));
    }

    void noMetadataFailureShowsNoPreview()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.previewFor(QStringLiteral("$1"),
                               QStringLiteral("https://consent.example.org/watch"),
                               false);
        client.fail(client.lastOp, QStringLiteral("no_metadata"));
        QCOMPARE(controller.previewFor(
                     QStringLiteral("$1"),
                     QStringLiteral("https://consent.example.org/watch"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));
    }

    void aFetchThatNeverAnswersStopsLoading()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setLoadingTimeoutMs(50);
        controller.setClient(&client);
        QSignalSpy changed(&controller, &LinkPreviewController::previewChanged);

        controller.previewFor(QStringLiteral("$1"),
                               QStringLiteral("https://example.org/a"), false);
        QCOMPARE(controller.previewFor(QStringLiteral("$1"),
                                       QStringLiteral("https://example.org/a"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("loading"));
        const quint64 lateOp = client.lastOp;

        QVERIFY(changed.wait(2000));
        const QVariantMap timedOut = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"), false);
        QCOMPARE(timedOut.value(QStringLiteral("state")).toString(),
                 QStringLiteral("failed"));
        QCOMPARE(timedOut.value(QStringLiteral("category")).toString(),
                 QStringLiteral("timeout"));
        QCOMPARE(timedOut.value(QStringLiteral("retryable")).toBool(), true);

        client.succeed(lateOp,
                       { { QStringLiteral("title"), QStringLiteral("Late") } });
        QCOMPARE(controller.previewFor(QStringLiteral("$1"),
                                       QStringLiteral("https://example.org/a"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("failed"));

        controller.retry(QStringLiteral("$1"));
        QCOMPARE(client.requestedUrls.size(), 2);
        client.succeed(client.lastOp,
                       { { QStringLiteral("title"), QStringLiteral("Example") } });
        QCOMPARE(controller.previewFor(QStringLiteral("$1"),
                                       QStringLiteral("https://example.org/a"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("loaded"));
    }

    void retryImmediatelyReentersLoadingAndRemainsSingleFlight()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/a"), false);
        client.fail(client.lastOp, QStringLiteral("timeout"));
        controller.retry(QStringLiteral("$1"));
        QCOMPARE(controller.previewFor(QStringLiteral("$1"),
                                       QStringLiteral("https://example.org/a"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("loading"));
        controller.retry(QStringLiteral("$1"));
        QCOMPARE(client.requestedUrls.size(), 2);
    }

    void staleResultAfterSignOutIsRejected()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        QSignalSpy changed(&controller, &LinkPreviewController::previewChanged);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/a"), false);
        const quint64 preLogoutOp = client.lastOp;
        client.logout();

        client.succeed(preLogoutOp,
                       { { QStringLiteral("title"), QStringLiteral("Old") } });
        QCOMPARE(changed.count(), 0);
        QCOMPARE(controller.cachedUrlCount(), 0);
    }

    void stableOwnershipSurvivesRowMovementAndRejectsDelegateReuse()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        const QString roomA = QStringLiteral("!a:example.org");
        controller.previewForEvent(roomA, QStringLiteral("stable-a"),
                                   QStringLiteral("https://example.org/a"), false);
        const quint64 opA = client.lastOp;

        const QVariantMap b = controller.previewForEvent(
            roomA, QStringLiteral("stable-b"),
            QStringLiteral("membership change"), false);
        QCOMPARE(b.value(QStringLiteral("state")).toString(), QStringLiteral("none"));

        client.succeed(opA,
                       { { QStringLiteral("title"), QStringLiteral("For A") } });
        QCOMPARE(controller.previewForEvent(
                     roomA, QStringLiteral("stable-a"),
                     QStringLiteral("https://example.org/a"), false)
                     .value(QStringLiteral("title")).toString(),
                 QStringLiteral("For A"));
        QCOMPARE(controller.previewForEvent(
                     roomA, QStringLiteral("stable-b"),
                     QStringLiteral("membership change"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));
    }

    void identicalSdkItemIdsAreIsolatedByRoomAndUrlChangesResetOwner()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.previewForEvent(QStringLiteral("!a:example.org"),
                                   QStringLiteral("sdk-1"),
                                   QStringLiteral("https://example.org/a"), false);
        const quint64 opA = client.lastOp;
        const QVariantMap otherRoom = controller.previewForEvent(
            QStringLiteral("!b:example.org"), QStringLiteral("sdk-1"),
            QStringLiteral("no link"), false);
        QCOMPARE(otherRoom.value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));
        client.succeed(opA, { { QStringLiteral("title"), QStringLiteral("A") } });
        QCOMPARE(controller.previewForEvent(
                     QStringLiteral("!b:example.org"), QStringLiteral("sdk-1"),
                     QStringLiteral("no link"), false)
                     .value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));

        const QVariantMap edited = controller.previewForEvent(
            QStringLiteral("!a:example.org"), QStringLiteral("sdk-1"),
            QStringLiteral("https://example.org/new"), false);
        QCOMPARE(edited.value(QStringLiteral("state")).toString(),
                 QStringLiteral("loading"));
        QCOMPARE(client.requestedUrls.size(), 2);
    }

    void urlCacheIsBounded()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.setUrlCacheLimit(2);

        for (int i = 0; i < 4; ++i) {
            controller.previewFor(
                QStringLiteral("$%1").arg(i),
                QStringLiteral("https://example.org/%1").arg(i), false);
            client.succeed(client.lastOp, {});
        }
        QVERIFY(controller.cachedUrlCount() <= 2);
    }

    void messageWithoutUrlHasNoPreview()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("just words"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("none"));
        QCOMPARE(client.requestedUrls.size(), 0);
    }

    void gifStateIsDerivedFromLoadedMetadata()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/image.gif"),
                              false);
        client.succeed(client.lastOp,
                       { { QStringLiteral("imageMime"), QStringLiteral("image/gif") },
                         { QStringLiteral("imageMxc"),
                           QStringLiteral("mxc://example.org/abc") },
                         { QStringLiteral("imageSize"), 2048 },
                         { QStringLiteral("imageWidth"), 300 },
                         { QStringLiteral("imageHeight"), 200 } });
        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/image.gif"),
            false);
        QCOMPARE(state.value(QStringLiteral("isGif")).toBool(), true);
        QCOMPARE(state.value(QStringLiteral("animationExpected")).toBool(), true);
        QCOMPARE(state.value(QStringLiteral("gifOversized")).toBool(), false);
        QCOMPARE(state.value(QStringLiteral("imageMxc")).toString(),
                 QStringLiteral("mxc://example.org/abc"));
    }

    void directGifBecomesDirectMediaWithoutMetadataSubstitution()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        controller.previewForEvent(QStringLiteral("!room:example.org"),
                                   QStringLiteral("stable-gif"),
                                   QStringLiteral("https://cdn.example/giphy.gif"), false);
        client.succeed(client.lastOp,
                       { { QStringLiteral("previewKind"), QStringLiteral("direct_media") },
                         { QStringLiteral("imageMime"), QStringLiteral("image/gif") },
                         { QStringLiteral("imageSource"),
                           QStringLiteral("data:image/gif;base64,R0lGODlhAQABAAAAACw=") },
                         { QStringLiteral("imageSize"), 17 },
                         { QStringLiteral("imageWidth"), 1 },
                         { QStringLiteral("imageHeight"), 1 } });
        const QVariantMap state = controller.previewForEvent(
            QStringLiteral("!room:example.org"), QStringLiteral("stable-gif"),
            QStringLiteral("https://cdn.example/giphy.gif"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(), QStringLiteral("loaded"));
        QVERIFY(state.value(QStringLiteral("isDirectMedia")).toBool());
        QVERIFY(state.value(QStringLiteral("isGif")).toBool());
        QVERIFY(state.value(QStringLiteral("animationExpected")).toBool());
        QVERIFY(state.value(QStringLiteral("title")).toString().isEmpty());
        QCOMPARE(state.value(QStringLiteral("url")).toString(),
                 QStringLiteral("https://cdn.example/giphy.gif"));
    }

    void normalHtmlMetadataPreviewRemainsMetadata()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        controller.previewFor(QStringLiteral("$html"),
                              QStringLiteral("https://news.example/article"), false);
        client.succeed(client.lastOp,
                       { { QStringLiteral("previewKind"), QStringLiteral("metadata") },
                         { QStringLiteral("title"), QStringLiteral("Article") },
                         { QStringLiteral("description"), QStringLiteral("Summary") } });
        const QVariantMap state = controller.previewFor(
            QStringLiteral("$html"), QStringLiteral("https://news.example/article"), false);
        QVERIFY(!state.value(QStringLiteral("isDirectMedia")).toBool());
        QCOMPARE(state.value(QStringLiteral("title")).toString(), QStringLiteral("Article"));
        QCOMPARE(state.value(QStringLiteral("description")).toString(), QStringLiteral("Summary"));
    }

    void diagnosticFieldsAreNotExposedToQmlState()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);

        controller.previewFor(QStringLiteral("$1"),
                              QStringLiteral("https://example.org/a"), false);
        client.failWithDiagnostics(client.lastOp,
                                   QStringLiteral("http_transient"),
503,2);

        const QVariantMap state = controller.previewFor(
            QStringLiteral("$1"), QStringLiteral("https://example.org/a"), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(),
                 QStringLiteral("failed"));
        QCOMPARE(state.value(QStringLiteral("retryable")).toBool(), true);
        QCOMPARE(state.value(QStringLiteral("category")).toString(),
                 QStringLiteral("http_transient"));
        QVERIFY(!state.contains(QStringLiteral("httpStatus")));
        QVERIFY(!state.contains(QStringLiteral("redirects")));

        controller.retry(QStringLiteral("$1"));
        QCOMPARE(client.requestedUrls.size(), 2);
    }

    void mxcImageLinkBecomesDirectMediaWithoutWebPreviewFetch()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        const QString mxc = QStringLiteral("mxc://gui.pilot/abc123XYZ");

        const QVariantMap state = controller.previewForEvent(
            QStringLiteral("!room:example.org"), QStringLiteral("$mxc"),
            QStringLiteral("t10 link mxc image %1").arg(mxc), false);
        QCOMPARE(state.value(QStringLiteral("state")).toString(), QStringLiteral("loaded"));
        QVERIFY(state.value(QStringLiteral("isDirectMedia")).toBool());
        QCOMPARE(state.value(QStringLiteral("mediaKind")).toString(), QStringLiteral("image"));
        QCOMPARE(state.value(QStringLiteral("url")).toString(), mxc);
        QCOMPARE(state.value(QStringLiteral("imageSource")).toString(), mxc);
        QCOMPARE(state.value(QStringLiteral("host")).toString(), QStringLiteral("gui.pilot"));
        QCOMPARE(client.requestedUrls.size(), 0);
        const QString key = LinkPreviewController::mediaKeyForUrl(mxc);
        QCOMPARE(state.value(QStringLiteral("mediaKey")).toString(), key);
        QVERIFY(controller.linkMediaAvailable(key));
        QCOMPARE(controller.resolveLinkMedia(key).value(QStringLiteral("mxc")).toString(), mxc);
        QCOMPARE(controller.viewerEntry(key).value(QStringLiteral("url")).toString(), mxc);

        // Inline off hides the card, never the viewer, for an mxc link: it
        // has no browser target. An https link keeps the browser fallback.
        controller.setInlineMedia(false);
        QVERIFY(controller.linkMediaAvailable(key));
        QCOMPARE(controller.resolveLinkMedia(key).value(QStringLiteral("mxc")).toString(), mxc);
    }

    void httpsLinkMediaStaysUnavailableWithInlineMediaOff()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setAutoLoadUnencrypted(true);
        controller.setClient(&client);
        const QString url = QStringLiteral("https://img.example.org/cat.png");
        controller.previewForEvent(QStringLiteral("!room:example.org"),
                                   QStringLiteral("$img"), url, false);
        client.succeed(client.lastOp,
                       { { QStringLiteral("previewKind"), QStringLiteral("direct_media") },
                         { QStringLiteral("imageSource"), QStringLiteral("data:image/png;base64,AA") },
                         { QStringLiteral("imageMime"), QStringLiteral("image/png") } });
        const QString key = LinkPreviewController::mediaKeyForUrl(url);
        QVERIFY(controller.linkMediaAvailable(key));
        controller.setInlineMedia(false);
        QVERIFY(!controller.linkMediaAvailable(key));
        QVERIFY(controller.resolveLinkMedia(key).isEmpty());
    }

    void mxcLinkNeedsConsentLikeOtherPreviews()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);
        const QString body = QStringLiteral("mxc://gui.pilot/abc123XYZ");

        const QVariantMap waiting = controller.previewForEvent(
            QStringLiteral("!room:example.org"), QStringLiteral("$mxc"), body, false);
        QCOMPARE(waiting.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
        QCOMPARE(waiting.value(QStringLiteral("url")).toString(), body);
        QCOMPARE(client.requestedUrls.size(), 0);

        controller.requestPreviewForEvent(QStringLiteral("!room:example.org"),
                                          QStringLiteral("$mxc"));
        const QVariantMap loaded = controller.previewForEvent(
            QStringLiteral("!room:example.org"), QStringLiteral("$mxc"), body, false);
        QCOMPARE(loaded.value(QStringLiteral("state")).toString(), QStringLiteral("loaded"));
        QVERIFY(loaded.value(QStringLiteral("isDirectMedia")).toBool());
        QCOMPARE(client.requestedUrls.size(), 0);

        const QVariantMap encrypted = controller.previewForEvent(
            QStringLiteral("!room:example.org"), QStringLiteral("$secret"),
            QStringLiteral("mxc://gui.pilot/other"), true);
        QCOMPARE(encrypted.value(QStringLiteral("state")).toString(),
                 QStringLiteral("requires_action"));
    }

    void mediaDownloadAndBareMxcClicksActivateTheViewer()
    {
        FakeClient client;
        LinkPreviewController controller;
        controller.setClient(&client);
        const QString download = QStringLiteral(
            "http://127.0.0.1:18008/_matrix/media/v3/download/gui.pilot/abc123XYZ");
        const QString key = controller.activateMxcLink(download);
        QCOMPARE(key, LinkPreviewController::mediaKeyForUrl(
                          QStringLiteral("mxc://gui.pilot/abc123XYZ")));
        QCOMPARE(controller.viewerEntry(key).value(QStringLiteral("url")).toString(),
                 QStringLiteral("mxc://gui.pilot/abc123XYZ"));
        QCOMPARE(controller.resolveLinkMedia(key).value(QStringLiteral("mxc")).toString(),
                 QStringLiteral("mxc://gui.pilot/abc123XYZ"));
        QCOMPARE(controller.activateMxcLink(QStringLiteral("https://example.org/x.png")),
                 QString());
        QCOMPARE(controller.activateMxcLink(QStringLiteral("javascript:alert(1)")),
                 QString());
        QCOMPARE(client.requestedUrls.size(), 0);

        const QVariantMap state = controller.previewForEvent(
            QStringLiteral("!room:example.org"), QStringLiteral("$dl"),
            QStringLiteral("t10 link mxc http %1").arg(download), false);
        QCOMPARE(state.value(QStringLiteral("url")).toString(),
                 QStringLiteral("mxc://gui.pilot/abc123XYZ"));
        QCOMPARE(state.value(QStringLiteral("state")).toString(), QStringLiteral("loaded"));
    }

    void previewSettingsDefaultsAndNotifications()
    {
        QSettings fresh;
        fresh.clear();
        fresh.sync();
        SettingsManager settings;

        // Both preview defaults are off. This client fetches previews directly
        // from the linked site, so auto-loading would hand the reader's IP and
        // read timing to a host the sender chose, and in an encrypted room
        // reveal that a link was followed. SettingsSessionTest holds the
        // matching guard tied to docs/privacy.md; keep both.
        QCOMPARE(settings.autoLoadLinkPreviews(), false);
        QCOMPARE(settings.loadPreviewsInEncryptedRooms(), false);
        QCOMPARE(settings.animateGifPreviews(), true);

        QSignalSpy encryptedChanged(
            &settings, &SettingsManager::loadPreviewsInEncryptedRoomsChanged);
        settings.setLoadPreviewsInEncryptedRooms(true);
        QCOMPARE(encryptedChanged.count(), 1);
        QCOMPARE(settings.loadPreviewsInEncryptedRooms(), true);
        settings.setLoadPreviewsInEncryptedRooms(false);
        QCOMPARE(encryptedChanged.count(), 2);
        QCOMPARE(settings.loadPreviewsInEncryptedRooms(), false);
    }
};

QTEST_GUILESS_MAIN(LinkPreviewTest)
#include "LinkPreviewTest.moc"
