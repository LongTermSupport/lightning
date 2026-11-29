#include "models/PollDecision.h"

#include <QDateTime>
#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>

#include <algorithm>

namespace {
const QRegularExpression &idPattern()
{
    static const QRegularExpression re(
        QStringLiteral("^ltdt1\\.(\\d{1,15})\\.(\\d{1,4})$"));
    return re;
}

QTimeZone zoneFor(const QString &id)
{
    const QTimeZone zone(id.toUtf8());
    return zone.isValid() ? zone : QTimeZone::systemTimeZone();
}

QString zoneLabel(const QString &id)
{
    return id.isEmpty() ? QString::fromUtf8(QTimeZone::systemTimeZoneId()) : id;
}
}

PollDecision::PollDecision(QObject *parent)
    : QObject(parent)
{
}

QString PollDecision::encodeId(qint64 startMs, int durationMin)
{
    if (startMs <= 0 || durationMin < 0 || durationMin > 1440)
        return {};
    return QStringLiteral("ltdt1.%1.%2").arg(startMs).arg(durationMin);
}

bool PollDecision::decodeId(const QString &id, qint64 eventTsMs, DateOption *out)
{
    if (eventTsMs <= 0 || id.size() > 32)
        return false;
    const QRegularExpressionMatch m = idPattern().match(id);
    if (!m.hasMatch())
        return false;
    bool okStart = false, okDuration = false;
    const qint64 start = m.captured(1).toLongLong(&okStart);
    const int duration = m.captured(2).toInt(&okDuration);
    if (!okStart || !okDuration || duration > 1440 || start <= 0)
        return false;
    constexpr qint64 kTenYears = qint64(10) * 366 * 24 * 60 * 60 * 1000;
    if (start < eventTsMs - kTenYears || start > eventTsMs + kTenYears)
        return false;
    if (out) {
        out->startMs = start;
        out->durationMin = duration;
    }
    return true;
}

bool PollDecision::isDatePoll(const QVariantList &answers, qint64 eventTsMs)
{
    if (answers.isEmpty())
        return false;
    for (const QVariant &value : answers) {
        const QString id = value.toMap().value(QStringLiteral("id")).toString();
        if (!decodeId(id, eventTsMs, nullptr))
            return false;
    }
    return true;
}

QString PollDecision::answerText(qint64 startMs, int durationMin, const QString &zoneId)
{
    const QTimeZone zone = zoneFor(zoneId);
    const QLocale locale;
    const QDateTime start = QDateTime::fromMSecsSinceEpoch(startMs, zone);
    const QDateTime end = start.addSecs(qint64(durationMin) * 60);
    const QString label = zoneLabel(zoneId);
    const QString startDate = locale.toString(start.date(), QStringLiteral("ddd d MMM yyyy"));
    if (durationMin >= 1440)
        return QStringLiteral("%1 (%2)").arg(
            startDate, QStringLiteral("%1, all day").arg(label));
    if (start.date() == end.date())
        return QStringLiteral("%1, %2–%3 (%4)").arg(
            startDate, start.time().toString(QStringLiteral("HH:mm")),
            end.time().toString(QStringLiteral("HH:mm")), label);
    return QStringLiteral("%1, %2 – %3 (%4)").arg(
        startDate, start.time().toString(QStringLiteral("HH:mm")),
        locale.toString(end, QStringLiteral("ddd d MMM yyyy, HH:mm")), label);
}

QString PollDecision::closeSuffix(qint64 closeMs, const QString &zoneId)
{
    if (closeMs <= 0)
        return {};
    const QTimeZone zone = zoneFor(zoneId);
    const QDateTime when = QDateTime::fromMSecsSinceEpoch(closeMs, zone);
    return QStringLiteral(" — closes %1 %2").arg(
        QLocale().toString(when, QStringLiteral("d MMM yyyy, HH:mm")),
        zoneLabel(zoneId));
}

QString PollDecision::accessibleSummary(bool ended, bool disclosed, int optionCount,
                                        int voterCount, const QString &leadingText,
                                        int leadingVotes, bool datePoll)
{
    Q_UNUSED(datePoll);
    if (!ended && !disclosed)
        return QStringLiteral("Results hidden until the poll ends. %1 %2 have voted.")
            .arg(voterCount)
            .arg(voterCount == 1 ? QStringLiteral("person") : QStringLiteral("people"));
    if (ended) {
        if (leadingVotes <= 0)
            return QStringLiteral("Poll, %1 options, %2 voters, ended. No votes.")
                .arg(optionCount).arg(voterCount);
        return QStringLiteral("Poll, %1 options, %2 voters, ended. Leading: %3, %4 votes.")
            .arg(optionCount).arg(voterCount).arg(leadingText).arg(leadingVotes);
    }
    if (leadingVotes <= 0)
        return QStringLiteral("Poll, %1 options, %2 voters. No votes yet.")
            .arg(optionCount).arg(voterCount);
    return QStringLiteral("Poll, %1 options, %2 voters. Leading: %3, %4 votes.")
        .arg(optionCount).arg(voterCount).arg(leadingText).arg(leadingVotes);
}

QString PollDecision::resultsText(const QString &question, const QVariantList &answers,
                                  int voterCount, bool ended, bool disclosed,
                                  const QString &closeText)
{
    QStringList lines;
    lines.append(question);
    if (!disclosed && !ended)
        lines.append(QStringLiteral("Results hidden until the poll ends."));
    for (const QVariant &value : answers) {
        const QVariantMap a = value.toMap();
        const int count = a.value(QStringLiteral("count")).toInt();
        const int percent = voterCount > 0 ? qRound(100.0 * count / voterCount) : 0;
        lines.append(QStringLiteral("%1 — %2 votes (%3%)")
                         .arg(a.value(QStringLiteral("text")).toString())
                         .arg(count).arg(percent));
    }
    lines.append(QStringLiteral("%1 voters").arg(voterCount));
    lines.append(ended ? QStringLiteral("Ended") : QStringLiteral("Open"));
    if (!closeText.isEmpty())
        lines.append(closeText);
    return lines.join(QLatin1Char('\n'));
}

QList<int> PollDecision::sortedIndices(const QVariantList &answers, qint64 eventTsMs)
{
    QList<int> out;
    for (int i = 0; i < answers.size(); ++i)
        out.append(i);
    std::stable_sort(out.begin(), out.end(), [&](int a, int b) {
        DateOption da, db;
        const bool oka = decodeId(answers.at(a).toMap().value(QStringLiteral("id")).toString(),
                                  eventTsMs, &da);
        const bool okb = decodeId(answers.at(b).toMap().value(QStringLiteral("id")).toString(),
                                  eventTsMs, &db);
        if (oka != okb)
            return oka;
        if (!oka)
            return a < b;
        if (da.startMs != db.startMs)
            return da.startMs < db.startMs;
        return da.durationMin < db.durationMin;
    });
    return out;
}

QList<int> PollDecision::bestIndices(const QVariantList &answers)
{
    int best = 0;
    for (const QVariant &value : answers)
        best = std::max(best, value.toMap().value(QStringLiteral("count")).toInt());
    QList<int> out;
    if (best <= 0)
        return out;
    for (int i = 0; i < answers.size(); ++i)
        if (answers.at(i).toMap().value(QStringLiteral("count")).toInt() == best)
            out.append(i);
    return out;
}

QVariantMap PollDecision::decodeAnswerId(const QString &id, qint64 eventTsMs) const
{
    DateOption option;
    if (!decodeId(id, eventTsMs, &option))
        return {};
    return {{QStringLiteral("startMs"), option.startMs},
            {QStringLiteral("durationMin"), option.durationMin}};
}

QVariantList PollDecision::sortedAnswers(const QVariantList &answers,
                                         qint64 eventTsMs) const
{
    QVariantList out;
    for (int i : sortedIndices(answers, eventTsMs))
        out.append(answers.at(i));
    return out;
}

QVariantList PollDecision::bestAnswers(const QVariantList &answers) const
{
    QVariantList out;
    for (int i : bestIndices(answers))
        out.append(answers.at(i));
    return out;
}
