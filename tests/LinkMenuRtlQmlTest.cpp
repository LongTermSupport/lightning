#include <QQmlComponent>
#include <QQmlEngine>
#include <QUrl>
#include <QtTest>

#include <memory>

class LinkMenuRtlQmlTest : public QObject
{
    Q_OBJECT

private:
    // The link's visible text as LinkMenuLogic.textAt reports it from a point on each of its characters.
    QStringList probe(const QString &html, int width, const QString &linkText)
    {
        QQmlEngine engine;
        QQmlComponent component(&engine);
        const QString logic = QUrl::fromLocalFile(QStringLiteral(QML_DIR "/LinkMenuLogic.js")).toString();
        component.setData(QStringLiteral(R"QML(
            import QtQuick
            import "%1" as Logic
            TextEdit {
                id: edit
                width: %2
                readOnly: true
                textFormat: TextEdit.RichText
                wrapMode: TextEdit.Wrap
                text: %3
                function reads() {
                    var out = []
                    var plain = edit.getText(0, edit.length)
                    var from = plain.indexOf(%4)
                    for (var i = from; i < from + %4.length; ++i) {
                        var r = edit.positionToRectangle(i)
                        var n = edit.positionToRectangle(i + 1)
                        var sameLine = Math.abs(n.y - r.y) < r.height / 2
                        var x = sameLine ? (r.x + n.x) / 2 : r.x + 1
                        out.push(Logic.textAt(edit, x, r.y + r.height / 2))
                    }
                    return out
                }
            }
        )QML").arg(logic).arg(width)
                              .arg(jsString(html), jsString(linkText)).toUtf8(),
                          QUrl(QStringLiteral("linkMenuRtlProbe.qml")));
        std::unique_ptr<QObject> edit(component.create());
        if (!edit)
            return {QStringLiteral("load failed: ") + component.errorString()};
        QVariant result;
        QMetaObject::invokeMethod(edit.get(), "reads", Q_RETURN_ARG(QVariant, result));
        return result.toStringList();
    }

    static QString jsString(const QString &s)
    {
        QString out = QStringLiteral("\"");
        for (const QChar c : s)
            out += c == QLatin1Char('"') || c == QLatin1Char('\\') ? QString(QLatin1Char('\\')) + c : QString(c);
        return out + QLatin1Char('"');
    }

    void expectEveryCharacterReadsTheWholeLink(const QStringList &reads, const QString &linkText)
    {
        QVERIFY2(!reads.isEmpty() && !reads.first().startsWith(QLatin1String("load failed")),
                 qPrintable(reads.join(QLatin1Char('|'))));
        for (int i = 0; i < reads.size(); ++i)
            QVERIFY2(reads.at(i) == linkText,
                     qPrintable(QStringLiteral("char %1 read '%2', expected '%3'")
                                    .arg(i).arg(reads.at(i), linkText)));
    }

private Q_SLOTS:
    void aHebrewLinkInsideLatinTextReadsInFull()
    {
        const QString link = QString::fromUtf8("שלום עולם");
        expectEveryCharacterReadsTheWholeLink(
            probe(QStringLiteral("before <a href=\"https://example.org/a\">") + link
                      + QStringLiteral("</a> after"),
                  600, link),
            link);
    }

    void aHebrewLinkThatWrapsReadsInFull()
    {
        const QString link = QString::fromUtf8("שלום עולם שלום עולם שלום עולם שלום עולם");
        expectEveryCharacterReadsTheWholeLink(
            probe(QStringLiteral("<a href=\"https://example.org/b\">") + link + QStringLiteral("</a>"),
                  110, link),
            link);
    }

    void aLinkMixingHebrewAndLatinReadsInFull()
    {
        const QString link = QString::fromUtf8("שלום Lightning עולם");
        expectEveryCharacterReadsTheWholeLink(
            probe(QStringLiteral("x <a href=\"https://example.org/c\">") + link + QStringLiteral("</a> y"),
                  600, link),
            link);
    }

    void aLatinLinkStillReadsInFull()
    {
        const QString link = QStringLiteral("example link text");
        expectEveryCharacterReadsTheWholeLink(
            probe(QStringLiteral("a <a href=\"https://example.org/d\">") + link + QStringLiteral("</a> b"),
                  600, link),
            link);
    }
};

QTEST_MAIN(LinkMenuRtlQmlTest)
#include "LinkMenuRtlQmlTest.moc"
