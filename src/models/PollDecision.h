#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

// Date/time poll convention carried only in MSC3381 answer ids: ltdt1.<startUtcMs>.<durationMin>.
// Ids are remote input: parsing is bounded and never trusts them beyond display.
class PollDecision : public QObject
{
    Q_OBJECT
public:
    struct DateOption {
        qint64 startMs = 0;
        int durationMin = 0;
    };

    explicit PollDecision(QObject *parent = nullptr);

    static QString encodeId(qint64 startMs, int durationMin);
    static bool decodeId(const QString &id, qint64 eventTsMs, DateOption *out);
    static bool isDatePoll(const QVariantList &answers, qint64 eventTsMs);
    static bool votersVisible(bool ended, bool disclosed)
    { return ended || disclosed; }
    static QString answerText(qint64 startMs, int durationMin, const QString &zone);
    static QString closeSuffix(qint64 closeMs, const QString &zone);
    static QString accessibleSummary(bool ended, bool disclosed, int optionCount,
                                     int voterCount, const QString &leadingText,
                                     int leadingVotes, bool datePoll);
    static QString resultsText(const QString &question, const QVariantList &answers,
                               int voterCount, bool ended, bool disclosed,
                               const QString &closeText);
    static QList<int> sortedIndices(const QVariantList &answers, qint64 eventTsMs);
    static QList<int> bestIndices(const QVariantList &answers);

    Q_INVOKABLE QString answerId(qint64 startMs, int durationMin) const
    { return encodeId(startMs, durationMin); }
    Q_INVOKABLE QVariantMap decodeAnswerId(const QString &id, qint64 eventTsMs) const;
    Q_INVOKABLE bool datePoll(const QVariantList &answers, qint64 eventTsMs) const
    { return isDatePoll(answers, eventTsMs); }
    Q_INVOKABLE QString whenText(qint64 startMs, int durationMin,
                                 const QString &zone) const
    { return answerText(startMs, durationMin, zone); }
    Q_INVOKABLE QString closeText(qint64 closeMs, const QString &zone) const
    { return closeSuffix(closeMs, zone); }
    Q_INVOKABLE QVariantList sortedAnswers(const QVariantList &answers,
                                           qint64 eventTsMs) const;
    Q_INVOKABLE QVariantList bestAnswers(const QVariantList &answers) const;
    Q_INVOKABLE QString summary(bool ended, bool disclosed, int optionCount,
                                int voterCount, const QString &leadingText,
                                int leadingVotes, bool datePoll) const
    { return accessibleSummary(ended, disclosed, optionCount, voterCount,
                               leadingText, leadingVotes, datePoll); }
    Q_INVOKABLE QString copyText(const QString &question, const QVariantList &answers,
                                 int voterCount, bool ended, bool disclosed,
                                 const QString &closeText) const
    { return resultsText(question, answers, voterCount, ended, disclosed, closeText); }
};
