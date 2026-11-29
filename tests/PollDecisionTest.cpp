#include <QtTest/QtTest>

#include "app/RoomCardsController.h"
#include "models/PollDecision.h"

#include <QDateTime>
#include <QTimeZone>
#include <QVariantList>
#include <QVariantMap>

namespace {
constexpr qint64 kEventTs = 1764547200000; // 2025-12-01T00:00:00Z

QVariantMap answer(const QString &id, const QString &text, int count = 0)
{
    return {{QStringLiteral("id"), id}, {QStringLiteral("text"), text},
            {QStringLiteral("count"), count}, {QStringLiteral("by_me"), false}};
}
}

class PollDecisionTest : public QObject
{
    Q_OBJECT
private Q_SLOTS:
    void idsRoundTripAndRespectTheSpecBounds()
    {
        const QString id = PollDecision::encodeId(kEventTs + 3600000, 90);
        QCOMPARE(id, QStringLiteral("ltdt1.%1.90").arg(kEventTs + 3600000));
        PollDecision::DateOption out;
        QVERIFY(PollDecision::decodeId(id, kEventTs, &out));
        QCOMPARE(out.startMs, kEventTs + 3600000);
        QCOMPARE(out.durationMin, 90);
        QVERIFY(!PollDecision::decodeId(QStringLiteral("ltdt1.%1.1441").arg(kEventTs),
                                        kEventTs, &out));
        constexpr qint64 tenYears = qint64(10) * 366 * 24 * 3600 * 1000;
        QVERIFY(!PollDecision::decodeId(QStringLiteral("ltdt1.%1.60").arg(kEventTs + tenYears + 1),
                                        kEventTs, &out));
        QVERIFY(PollDecision::decodeId(QStringLiteral("ltdt1.%1.0").arg(kEventTs),
                                       kEventTs, &out));
    }

    void everyAnswerMustMatchForADatePoll()
    {
        QVERIFY(PollDecision::isDatePoll(
            {answer(PollDecision::encodeId(kEventTs, 60), QStringLiteral("a")),
             answer(PollDecision::encodeId(kEventTs + 86400000, 120), QStringLiteral("b"))},
            kEventTs));
        QVERIFY(!PollDecision::isDatePoll(
            {answer(PollDecision::encodeId(kEventTs, 60), QStringLiteral("a")),
             answer(QStringLiteral("plain"), QStringLiteral("b"))},
            kEventTs));
        QVERIFY(!PollDecision::isDatePoll({}, kEventTs));
    }

    void hostileIdsAreRejectedWithoutParsingWildly()
    {
        const QStringList hostile{
            QString(), QStringLiteral("ltdt1"), QStringLiteral("ltdt1."),
            QStringLiteral("ltdt1.1"), QStringLiteral("ltdt1.1.2.3"),
            QStringLiteral("ltdt1.-1.2"), QStringLiteral("ltdt1.1.-2"),
            QStringLiteral("ltdt1.1234567890123456.1"),
            QStringLiteral("ltdt1.1.12345"),
            QStringLiteral("ltdt1.%1.60").arg(QString(100, QLatin1Char('9'))),
            QStringLiteral("LTD1.1.2"), QStringLiteral("ltdt1. 1.2"),
        };
        for (const QString &id : hostile) {
            PollDecision::DateOption out;
            QVERIFY2(!PollDecision::decodeId(id, kEventTs, &out), qPrintable(id));
            QVERIFY2(!PollDecision::isDatePoll({answer(id, QStringLiteral("x"))}, kEventTs),
                     qPrintable(id));
        }
    }

    void sortingUsesStartThenDurationAndKeepsUnknownInputsLast()
    {
        const QVariantList answers{
            answer(QStringLiteral("plain"), QStringLiteral("plain")),
            answer(PollDecision::encodeId(kEventTs + 7200000, 60), QStringLiteral("late")),
            answer(PollDecision::encodeId(kEventTs, 120), QStringLiteral("early-long")),
            answer(PollDecision::encodeId(kEventTs, 0), QStringLiteral("early-short")),
        };
        const QList<int> order = PollDecision::sortedIndices(answers, kEventTs);
        QCOMPARE(order, (QList<int>{3, 2, 1, 0}));
    }

    void bestTimesIncludeEveryTie()
    {
        const QVariantList answers{
            answer(QStringLiteral("a"), QStringLiteral("a"), 2),
            answer(QStringLiteral("b"), QStringLiteral("b"), 5),
            answer(QStringLiteral("c"), QStringLiteral("c"), 5),
            answer(QStringLiteral("d"), QStringLiteral("d"), 1),
        };
        QCOMPARE(PollDecision::bestIndices(answers), (QList<int>{1, 2}));
        QVERIFY(PollDecision::bestIndices({answer(QStringLiteral("a"), QStringLiteral("a"), 0)}).isEmpty());
    }

    void accessibleSummariesMatchTheState()
    {
        const QString hidden = PollDecision::accessibleSummary(
            false, false, 4, 7, QString(), 0, true);
        QVERIFY(hidden.contains(QStringLiteral("Results hidden")));
        QVERIFY(hidden.contains(QStringLiteral("7 people have voted")));
        const QString leading = PollDecision::accessibleSummary(
            false, true, 4, 7, QStringLiteral("Thursday 18:00"), 4, true);
        QVERIFY(leading.contains(QStringLiteral("Leading: Thursday 18:00, 4 votes")));
        const QString ended = PollDecision::accessibleSummary(
            true, true, 4, 7, QStringLiteral("Thursday 18:00"), 4, true);
        QVERIFY(ended.contains(QStringLiteral("ended")));
        QVERIFY(ended.contains(QStringLiteral("Leading: Thursday 18:00, 4 votes")));
        const QString none = PollDecision::accessibleSummary(
            true, true, 4, 0, QString(), 0, true);
        QVERIFY(none.contains(QStringLiteral("No votes")));
    }

    void closeSuffixIsLocalisedAtSendTime()
    {
        const qint64 close = QDateTime(QDate(2026, 12, 5), QTime(18, 0),
                                       QTimeZone::UTC).toMSecsSinceEpoch();
        const QString suffix = PollDecision::closeSuffix(close, QStringLiteral("UTC"));
        QVERIFY2(suffix.startsWith(QStringLiteral(" — closes ")), qPrintable(suffix));
        QVERIFY(suffix.contains(QStringLiteral("18:00")));
        QVERIFY(suffix.endsWith(QStringLiteral("UTC")));
        QVERIFY(PollDecision::closeSuffix(0, QStringLiteral("UTC")).isEmpty());
    }

    void dstSkippedOrInvalidWallTimesAreRefusedThroughToUtcMs()
    {
        RoomCardsController cards;
        QByteArray zoneId = QTimeZone::systemTimeZoneId();
        for (const QByteArray &id : QTimeZone::availableTimeZoneIds()) {
            if (QTimeZone(id).hasTransitions()) {
                zoneId = id;
                break;
            }
        }
        const QString zone = QString::fromUtf8(zoneId);
        QVERIFY2(!zone.isEmpty(), "no time zone is available");
        QVERIFY(cards.toUtcMs(QStringLiteral("2026-12-01"), QStringLiteral("18:00"),
                              zone) > 0);
        QCOMPARE(cards.toUtcMs(QStringLiteral("2026-12-01"), QStringLiteral("25:00"),
                               zone), qint64(0));
        if (QTimeZone(zoneId).hasTransitions()) {
            bool foundGap = false;
            QDateTime probe = QDateTime::currentDateTimeUtc();
            for (int i = 0; i < 8 && !foundGap; ++i) {
                const QDateTime next = QTimeZone(zoneId).nextTransition(probe);
                if (!next.isValid())
                    break;
                const qint64 at = next.toMSecsSinceEpoch();
                const int before = QTimeZone(zoneId).offsetFromUtc(
                    QDateTime::fromMSecsSinceEpoch(at - 1000, QTimeZone::UTC));
                const int after = QTimeZone(zoneId).offsetFromUtc(
                    QDateTime::fromMSecsSinceEpoch(at + 1000, QTimeZone::UTC));
                if (after > before) {
                    const QDateTime gap = QDateTime::fromMSecsSinceEpoch(
                        at + before + (after - before) / 2, QTimeZone(zoneId));
                    const QString date = gap.date().toString(QStringLiteral("yyyy-MM-dd"));
                    const QString time = gap.time().toString(QStringLiteral("HH:mm"));
                    QCOMPARE(cards.toUtcMs(date, time, zone), qint64(0));
                    foundGap = true;
                }
                probe = next.addSecs(60);
            }
            QVERIFY2(foundGap, "the chosen zone had no forward gap to test");
        }
    }
};

QTEST_GUILESS_MAIN(PollDecisionTest)
#include "PollDecisionTest.moc"
