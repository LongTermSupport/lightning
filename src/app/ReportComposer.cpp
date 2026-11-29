#include "app/ReportComposer.h"

#include <QStringList>

namespace report {

namespace {

QString normalizedQuote(QString text, int limit)
{
    text.replace(QChar::ParagraphSeparator, QLatin1Char(' '));
    text.replace(QChar::LineSeparator, QLatin1Char(' '));
    text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    text.replace(QLatin1Char('\r'), QLatin1Char(' '));
    text.replace(QChar::Nbsp, QLatin1Char(' '));
    text = text.simplified();
    if (text.size() > limit)
        text = text.left(limit > 0 ? limit - 1 : 0) + QChar(0x2026);
    return text;
}

QString prefix(const QString &category, const QString &note,
               const QList<Evidence> &evidence)
{
    QStringList lines;
    lines.append(QStringLiteral("Category: %1").arg(categoryLabel(category)));
    const QString trimmedNote = note.trimmed();
    if (!trimmedNote.isEmpty())
        lines.append(QStringLiteral("Note: %1").arg(trimmedNote));
    if (!evidence.isEmpty()) {
        lines.append(QStringLiteral("Messages:"));
        for (int i = 0; i < evidence.size(); ++i) {
            QString line = QStringLiteral("%1. %2").arg(i + 1).arg(evidence.at(i).permalink);
            if (evidence.at(i).reported)
                line += QStringLiteral(" (reported)");
            lines.append(line);
        }
    }
    return lines.join(QLatin1Char('\n'));
}

}

QString composeReason(const QString &category, const QString &note,
                      const QList<Evidence> &evidence, bool includeText,
                      int quoteLimit, int totalLimit)
{
    QString out = prefix(category, note, evidence);
    if (out.size() > totalLimit) {
        out = prefix(category, QString(), evidence);
        if (out.size() > totalLimit)
            out = out.left(totalLimit);
    }
    if (!includeText || evidence.isEmpty() || quoteLimit <= 0)
        return out;

    for (const Evidence &item : evidence) {
        if (item.text.trimmed().isEmpty())
            continue;
        const QString quote = normalizedQuote(item.text, quoteLimit);
        const QString addition = QStringLiteral("\n   \"%1\"").arg(quote);
        const int room = totalLimit - out.size();
        if (addition.size() <= room) {
            out += addition;
            continue;
        }
        const int available = room - 6;
        if (available <= 1)
            break;
        QString cut = quote.left(available - 1);
        out += QStringLiteral("\n   \"%1%2\"").arg(cut, QChar(0x2026));
        break;
    }
    return out;
}

QString categoryLabel(const QString &category)
{
    if (category == QLatin1String("spam"))
        return QStringLiteral("Spam");
    if (category == QLatin1String("harassment"))
        return QStringLiteral("Harassment");
    if (category == QLatin1String("illegal"))
        return QStringLiteral("Illegal content");
    if (category == QLatin1String("impersonation"))
        return QStringLiteral("Impersonation");
    return QStringLiteral("Other");
}

}
