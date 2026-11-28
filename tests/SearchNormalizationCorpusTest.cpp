// The shared search-normalization corpus: the C++ textfold and the QML
// TextFold.js fold must agree on it, so an accented or multilingual term is
// found on the room list, the switcher, Settings search and saved messages
// alike. Matching only; nothing rewrites display text or identifiers.
#include <QtTest/QtTest>

#include <QQmlComponent>
#include <QQmlEngine>
#include <QUrl>

#include <memory>

#include "models/TextFold.h"

namespace {
const QString cafeComposed = QStringLiteral("Caf\u00e9 Z\u00fcrich");
const QString cafeDecomposed = QString::fromUtf8(
    "Cafe\xcc\x81 Zu\xcc\x88rich");
const QString salamMarked = QString::fromUtf8(
    "\xd8\xb3\xd9\x8e\xd9\x84\xd8\xa7\xd9\x85");
const QString salamBare = QString::fromUtf8("\xd8\xb3\xd9\x84\xd8\xa7\xd9\x85");
const QString kaamMarked = QString::fromUtf8(
    "\xe0\xa4\x95\xe0\xa4\xbe\xe0\xa4\xae");
const QString kaamBare = QString::fromUtf8("\xe0\xa4\x95\xe0\xa4\xae");
const QString lithuanianKeywords = QString::fromUtf8(
    "s\xc4\x85ra\xc5\xa1as \xc5\xa1onas");
}

class SearchNormalizationCorpusTest : public QObject
{
    Q_OBJECT
    std::unique_ptr<QQmlEngine> engine;
    std::unique_ptr<QObject> jsFold;

    // The QML fold, loaded from the shipped TextFold.js so the corpus checks
    // the script every surface actually imports.
    bool loadJsFold()
    {
        engine = std::make_unique<QQmlEngine>();
        QQmlComponent comp(engine.get());
        const QString src = QStringLiteral(
            "import QtQml\nimport \"%1\" as TextFold\n"
            "QtObject { function fold(s) { return TextFold.foldForSearch(s) } }")
            .arg(QUrl::fromLocalFile(QStringLiteral(QML_DIR "/TextFold.js"))
                     .toString());
        comp.setData(src.toUtf8(), QUrl());
        jsFold.reset(comp.create());
        return jsFold != nullptr;
    }
    QString jsFoldOf(const QString &text)
    {
        QVariant out;
        return QMetaObject::invokeMethod(jsFold.get(), "fold",
                                         Q_RETURN_ARG(QVariant, out),
                                         Q_ARG(QVariant, text))
                   ? out.toString() : QStringLiteral("<no fold>");
    }

private slots:
    void initTestCase()
    {
        QVERIFY2(loadJsFold(), "TextFold.js did not load");
    }

    void theCppFoldCoversTheCorpus()
    {
        const QString cafe = QStringLiteral("cafe zurich");
        QCOMPARE(textfold::fold(cafeComposed), cafe);
        QCOMPARE(textfold::fold(cafeDecomposed), cafe);
        QCOMPARE(textfold::fold(salamMarked), textfold::fold(salamBare));
        QCOMPARE(textfold::fold(kaamMarked), textfold::fold(kaamBare));
        // Identifiers fold case only; every exact character stays.
        QCOMPARE(textfold::fold(QStringLiteral("@Bob:Example.ORG")),
                 QStringLiteral("@bob:example.org"));
        QCOMPARE(textfold::fold(lithuanianKeywords),
                 QStringLiteral("sarasas sonas"));
    }

    void theQmlFoldCoversTheCorpusAndCollapsesPunctuation()
    {
        QCOMPARE(jsFoldOf(cafeComposed), QStringLiteral("cafe zurich"));
        QCOMPARE(jsFoldOf(cafeDecomposed), QStringLiteral("cafe zurich"));
        QCOMPARE(jsFoldOf(salamMarked), jsFoldOf(salamBare));
        QCOMPARE(jsFoldOf(kaamMarked), jsFoldOf(kaamBare));
        // Tokens: a query typed with punctuation and case noise still lands.
        QCOMPARE(jsFoldOf(QStringLiteral("THEME: Indigo-Night")),
                 QStringLiteral("theme indigo night"));
        QCOMPARE(jsFoldOf(lithuanianKeywords),
                 QStringLiteral("sarasas sonas"));
    }
};

QTEST_MAIN(SearchNormalizationCorpusTest)
#include "SearchNormalizationCorpusTest.moc"
