// The shared search-normalization corpus: one native policy (textfold) used by
// the room list, quick switcher, Settings search and saved messages, so an
// accented or multilingual term is found on every surface alike. Matching
// only; nothing rewrites display text or routes identifiers.
#include <QtTest/QtTest>

#include "models/TextFold.h"

namespace {
const QString cafeComposed = QStringLiteral("Caf\u00e9 Z\u00fcrich");
const QString cafeDecomposed = QStringLiteral("Cafe\u0301 Zu\u0308rich");
const QString salamMarked = QStringLiteral(
    "\u0633\u064e\u0644\u0627\u0645");
const QString salamBare = QStringLiteral("\u0633\u0644\u0627\u0645");
const QString kaamMarked = QStringLiteral("\u0915\u093e\u092e");
const QString kaamBare = QStringLiteral("\u0915\u092e");
const QString lithuanianKeywords = QStringLiteral(
    "s\u0105ra\u0161as \u0161onas");
// Greek final sigma: "ΣΟΦΙΑΣ" lowercases its last letter to ς, and a reader
// typing σ must still find it.
const QString greekFinal = QStringLiteral(
    "\u03a3\u039f\u03a6\u0399\u0391\u03a3");
const QString greekTyped = QStringLiteral(
    "\u03c3\u03bf\u03c6\u03b9\u03b1\u03c3");
}

class SearchNormalizationCorpusTest : public QObject
{
    Q_OBJECT

private slots:
    void theNameFoldCoversTheCorpus()
    {
        const QString cafe = QStringLiteral("cafe zurich");
        QCOMPARE(textfold::fold(cafeComposed), cafe);
        QCOMPARE(textfold::fold(cafeDecomposed), cafe);
        QCOMPARE(textfold::fold(salamMarked), textfold::fold(salamBare));
        QCOMPARE(textfold::fold(kaamMarked), textfold::fold(kaamBare));
        QCOMPARE(textfold::fold(lithuanianKeywords),
                 QStringLiteral("sarasas sonas"));
    }

    void theHumanReadableFoldTokenizesAndFoldsCase()
    {
        QCOMPARE(textfold::foldForSearch(cafeComposed),
                 QStringLiteral("cafe zurich"));
        QCOMPARE(textfold::foldForSearch(cafeDecomposed),
                 QStringLiteral("cafe zurich"));
        QCOMPARE(textfold::foldForSearch(salamMarked),
                 textfold::foldForSearch(salamBare));
        QCOMPARE(textfold::foldForSearch(kaamMarked),
                 textfold::foldForSearch(kaamBare));
        QCOMPARE(textfold::foldForSearch(lithuanianKeywords),
                 QStringLiteral("sarasas sonas"));
        // Punctuation is never something the reader has to type.
        QCOMPARE(textfold::foldForSearch(QStringLiteral("THEME: Indigo-Night")),
                 QStringLiteral("theme indigo night"));
        QCOMPARE(textfold::searchTokens(QStringLiteral("open  privacy!")),
                 (QStringList{QStringLiteral("open"), QStringLiteral("privacy")}));
    }

    void reversedTokensMatchTheSameText()
    {
        const QString hay = textfold::foldForSearch(
            QStringLiteral("Theme: Indigo Night"));
        const QStringList orders = {
            QStringLiteral("theme indigo night"),
            QStringLiteral("night indigo theme"),
            QStringLiteral("indigo theme night"),
        };
        for (const QString &query : orders) {
            const QStringList tokens = textfold::searchTokens(query);
            QCOMPARE(tokens.size(), 3);
            for (const QString &token : tokens)
                QVERIFY2(hay.contains(token), qPrintable(token));
        }
    }

    void greekFinalSigmaFoldsLikeItsNonFinalForm()
    {
        QCOMPARE(textfold::foldForSearch(greekFinal),
                 textfold::foldForSearch(greekTyped));
        QCOMPARE(textfold::fold(greekFinal), textfold::fold(greekTyped));
        QVERIFY(textfold::foldForSearch(greekFinal).contains(
            textfold::searchTokens(QStringLiteral("\u03c3\u03bf\u03c6\u03b9\u03b1"))
                .first()));
    }

    void identifiersKeepTheirExactCharacters()
    {
        // The name fold may strip marks from display names, but an identifier's
        // punctuation and structure survive so routing can compare it exactly.
        QCOMPARE(textfold::fold(QStringLiteral("@Bob:Example.ORG")),
                 QStringLiteral("@bob:example.org"));
        QCOMPARE(textfold::fold(QStringLiteral("!room:example.org")),
                 QStringLiteral("!room:example.org"));
        // The human-readable fold is for searching only: it separates an id
        // into tokens and must never be used as its identity.
        QCOMPARE(textfold::searchTokens(QStringLiteral("@bob:example.org")),
                 (QStringList{QStringLiteral("bob"), QStringLiteral("example"),
                              QStringLiteral("org")}));
        QCOMPARE(textfold::fold(QStringLiteral("@bob:example.org")),
                 QStringLiteral("@bob:example.org"));
    }
};

QTEST_MAIN(SearchNormalizationCorpusTest)
#include "SearchNormalizationCorpusTest.moc"
