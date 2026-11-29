#pragma once

#include <QChar>
#include <QString>
#include <QStringList>

// One fold for every "type a few letters, find the name" surface, so the room
// list filter, the quick switcher and the local message search (whose index
// removes diacritics) agree: "cafe" finds "Café Zürich" and "CAFE" does too.
// NFD, drop the combining marks, case-fold. Applied to the query AND the
// candidate; folding only one side is the defect this exists to prevent.
namespace textfold {

inline QString fold(const QString &text)
{
    const QString decomposed = text.normalized(QString::NormalizationForm_D);
    QString out;
    out.reserve(decomposed.size());
    for (const QChar ch : decomposed) {
        switch (ch.category()) {
        case QChar::Mark_NonSpacing:
        case QChar::Mark_SpacingCombining:
        case QChar::Mark_Enclosing:
            continue;
        default:
            out.append(ch);
        }
    }
    return out.toCaseFolded();
}

// The human-readable "type a few words, find it" policy shared by the quick
// switcher and Settings search (QML calls AppController::foldForSearch) and
// the saved-messages filter: the name fold above, with anything that is not a
// letter or digit collapsed to one space, so punctuation never has to be
// typed. Matching only: never use it for an identifier's routing or display.
inline QString foldForSearch(const QString &text)
{
    const QString folded = fold(text);
    QString out;
    out.reserve(folded.size());
    for (const QChar ch : folded) {
        if (ch.isLetterOrNumber()) {
            out.append(ch);
        } else if (!out.isEmpty() && !out.endsWith(QLatin1Char(' '))) {
            out.append(QLatin1Char(' '));
        }
    }
    while (out.endsWith(QLatin1Char(' ')))
        out.chop(1);
    return out;
}

inline QStringList searchTokens(const QString &text)
{
    return foldForSearch(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

}
