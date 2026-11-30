#include <QFile>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QtTest>

namespace {

QString sourceRoot()
{
#ifdef LIGHTNING_SOURCE_DIR
    return QStringLiteral(LIGHTNING_SOURCE_DIR);
#else
    return {};
#endif
}

QString readSource(const QString &relative)
{
    QFile file(sourceRoot() + QLatin1Char('/') + relative);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    return QString::fromUtf8(file.readAll());
}

void blankRange(QString &out, qsizetype from, qsizetype to)
{
    for (qsizetype k = from; k < to; ++k) {
        if (out.at(k) != QLatin1Char('\n'))
            out[k] = QLatin1Char(' ');
    }
}

// Blanks comments and literals so that a detector scans code only.
QString codeOnly(const QString &src)
{
    QString out = src;
    const qsizetype n = src.size();
    qsizetype i = 0;
    while (i < n) {
        const QChar c = src.at(i);
        const QChar next = i + 1 < n ? src.at(i + 1) : QChar();
        if (c == QLatin1Char('/') && next == QLatin1Char('/')) {
            const qsizetype end = src.indexOf(QLatin1Char('\n'), i);
            const qsizetype stop = end < 0 ? n : end;
            blankRange(out, i, stop);
            i = stop;
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            const qsizetype end = src.indexOf(QLatin1String("*/"), i + 2);
            const qsizetype stop = end < 0 ? n : end + 2;
            blankRange(out, i, stop);
            i = stop;
            continue;
        }
        if (c == QLatin1Char('"') || c == QLatin1Char('\'')) {
            qsizetype j = i + 1;
            while (j < n && src.at(j) != c) {
                if (src.at(j) == QLatin1Char('\\'))
                    ++j;
                ++j;
            }
            const qsizetype stop = j < n ? j + 1 : n;
            blankRange(out, i, stop);
            i = stop;
            continue;
        }
        ++i;
    }
    return out;
}

QSet<QString> declaredFunctions(const QString &header)
{
    QSet<QString> names;
    static const QRegularExpression re(
        QStringLiteral("^\\s*((?:unsigned\\s+long\\s+long|unsigned\\s+char|char|void|int|long|"
                       "unsigned|uint[0-9]+_t|size_t|double|bool))\\s*(\\*?)\\s*"
                       "(mx_rust_[a-z0-9_]+)\\s*\\([^;]*?\\);"),
        QRegularExpression::MultilineOption | QRegularExpression::DotMatchesEverythingOption);
    auto it = re.globalMatch(codeOnly(header));
    while (it.hasNext())
        names.insert(it.next().captured(3));
    return names;
}

QSet<QString> stringReturningFunctions(const QString &header)
{
    QSet<QString> names;
    static const QRegularExpression re(
        QStringLiteral("^\\s*char\\s*\\*\\s*(mx_rust_[a-z0-9_]+)\\s*\\([^;]*?\\);"),
        QRegularExpression::MultilineOption | QRegularExpression::DotMatchesEverythingOption);
    auto it = re.globalMatch(codeOnly(header));
    while (it.hasNext())
        names.insert(it.next().captured(1));
    return names;
}

QString blockBetween(const QString &text, const QString &begin, const QString &end)
{
    const qsizetype start = text.indexOf(begin);
    if (start < 0)
        return {};
    const qsizetype after = start + begin.size();
    const qsizetype stop = text.indexOf(end, after);
    if (stop < 0)
        return {};
    const QString block = text.mid(after, stop - after);
    const qsizetype fence = block.indexOf(QLatin1String("```tsv"));
    if (fence < 0)
        return {};
    const qsizetype body = fence + qsizetype(6);
    const qsizetype close = block.indexOf(QLatin1String("```"), body);
    return close < 0 ? QString() : block.mid(body, close - body);
}

QStringList tsvRows(const QString &block)
{
    QStringList rows;
    const QStringList lines = block.split(QLatin1Char('\n'));
    for (const QString &line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty())
            rows.append(trimmed);
    }
    return rows;
}

struct InventoryRow
{
    QStringList cells;
    QString name() const { return cells.value(0); }
    QString kind() const { return cells.value(1); }
    QString correlation() const { return cells.value(3); }
    QString refusal() const { return cells.value(4); }
    QString terminal() const { return cells.value(5); }
    QString generation() const { return cells.value(6); }
    QString consumer() const { return cells.value(7); }
    QString test() const { return cells.value(8); }
    QString note() const { return cells.value(9); }
};

QStringList coverageIssues(const QSet<QString> &declared,
                           const QList<InventoryRow> &rows)
{
    QStringList issues;
    QSet<QString> seen;
    for (const InventoryRow &row : rows) {
        if (seen.contains(row.name()))
            issues.append(QStringLiteral("duplicate inventory row: %1").arg(row.name()));
        seen.insert(row.name());
    }
    for (const QString &name : declared) {
        if (!seen.contains(name))
            issues.append(QStringLiteral("declaration missing from inventory: %1").arg(name));
    }
    for (const QString &name : seen) {
        if (!declared.contains(name))
            issues.append(QStringLiteral("inventory row names no declaration: %1").arg(name));
    }
    return issues;
}

// Returns the FFI names whose string result is discarded by a statement.
QStringList discardedStringCalls(const QString &source, const QSet<QString> &stringReturning)
{
    const QString code = codeOnly(source);
    QStringList found;
    const QRegularExpression ffi(QStringLiteral("\\b(mx_rust_[a-z0-9_]+)\\s*\\("));
    for (qsizetype i = code.indexOf(QLatin1String("takeRustString")); i >= 0;
         i = code.indexOf(QLatin1String("takeRustString"), i + 1)) {
        qsizetype k = i - 1;
        while (k >= 0 && code.at(k).isSpace())
            --k;
        const QChar prev = k >= 0 ? code.at(k) : QChar();
        if (k >= 0 && prev != QLatin1Char(';') && prev != QLatin1Char('{')
            && prev != QLatin1Char('}') && prev != QLatin1Char(':')
            && prev != QLatin1Char(')'))
            continue;
        const auto match = ffi.match(code, i);
        if (match.hasMatch())
            found.append(match.captured(1));
    }
    // A direct bare call is the same defect without the takeRustString wrapper.
    auto it = ffi.globalMatch(code);
    while (it.hasNext()) {
        const auto match = it.next();
        if (!stringReturning.contains(match.captured(1)))
            continue;
        qsizetype k = match.capturedStart() - 1;
        while (k >= 0 && code.at(k).isSpace())
            --k;
        if (k < 0 || (code.at(k) != QLatin1Char(';') && code.at(k) != QLatin1Char('{')
                      && code.at(k) != QLatin1Char('}')))
            continue;
        const qsizetype stmtStart = k + 1;
        const QString before = code.mid(stmtStart, match.capturedStart() - stmtStart);
        if (before.contains(QLatin1Char('=')) || before.contains(QLatin1Char('('))
            || before.contains(QLatin1Char(',')))
            continue;
        found.append(match.captured(1));
    }
    return found;
}

QStringList ignoredMultiplierIssues(const QStringList &sourceSites,
                                    const QStringList &inventoryRows)
{
    QHash<QString, int> sourceCounts;
    for (const QString &name : sourceSites)
        ++sourceCounts[name];
    QHash<QString, int> documentedCounts;
    for (const QString &line : inventoryRows) {
        const QStringList cells = line.split(QLatin1Char('\t'));
        if (cells.size() >= 2)
            ++documentedCounts[cells.at(1)];
    }
    QStringList issues;
    for (auto it = sourceCounts.cbegin(); it != sourceCounts.cend(); ++it) {
        if (!documentedCounts.contains(it.key()))
            issues.append(QStringLiteral("undocumented ignored return: %1").arg(it.key()));
        else if (documentedCounts.value(it.key()) != it.value())
            issues.append(QStringLiteral("ignored-return count differs for %1: source %2, inventory %3")
                              .arg(it.key(), QString::number(it.value()),
                                   QString::number(documentedCounts.value(it.key()))));
    }
    for (auto it = documentedCounts.cbegin(); it != documentedCounts.cend(); ++it) {
        if (!sourceCounts.contains(it.key()))
            issues.append(QStringLiteral("inventory names an absent ignored return: %1").arg(it.key()));
    }
    return issues;
}

InventoryRow rowFromCells(const QStringList &cells)
{
    InventoryRow row;
    row.cells = cells;
    return row;
}

} // namespace

class FfiWrapperContractTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void inventoryCoversEveryDeclaration();
    void everyAsyncRowDeclaresOutcomeContract();
    void everySyncOrControlRowHasAnExclusionReason();
    void ignoredReturnSitesMatchTheDocumentedList();
    void theIgnoredReturnDetectorRejectsNewDiscards();
    void theCoverageCheckerRejectsMissingAndOrphanRows();
    void theInventoryTotalsMatchTheInspection();
};

void FfiWrapperContractTest::inventoryCoversEveryDeclaration()
{
    if (sourceRoot().isEmpty())
        QFAIL("LIGHTNING_SOURCE_DIR not defined for this target: the scan cannot run");
    const QString header = readSource(QStringLiteral("rust/include/matrix_rust.h"));
    QVERIFY2(!header.isEmpty(), "rust/include/matrix_rust.h is unreadable");
    const QSet<QString> declared = declaredFunctions(header);
    QVERIFY2(declared.size() > 300,
             qPrintable(QStringLiteral("parsed only %1 declarations").arg(declared.size())));

    const QString doc = readSource(QStringLiteral("docs/ffi-operation-inventory.md"));
    if (doc.isEmpty()) {
        const QString source = readSource(QStringLiteral("src/matrix/RustSdkMatrixClient.cpp"));
        const QStringList sites = discardedStringCalls(source, stringReturningFunctions(header));
        QVERIFY2(sites.isEmpty(),
                 qPrintable(QStringLiteral("inventory missing; source already discards %1 string "
                                           "results, first %2")
                                .arg(sites.size())
                                .arg(sites.value(0))));
        QFAIL("docs/ffi-operation-inventory.md is unreadable");
    }
    const QString block = blockBetween(doc, QStringLiteral("<!-- ffi-inventory:begin -->"),
                                       QStringLiteral("<!-- ffi-inventory:end -->"));
    QVERIFY2(!block.isEmpty(), "inventory block is missing or malformed");
    QList<InventoryRow> rows;
    for (const QString &line : tsvRows(block)) {
        const QStringList cells = line.split(QLatin1Char('\t'));
        QVERIFY2(cells.size() == 10,
                 qPrintable(QStringLiteral("inventory row has %1 columns, expected 10: %2")
                                .arg(cells.size())
                                .arg(line.left(80))));
        rows.append(rowFromCells(cells));
    }
    const QStringList issues = coverageIssues(declared, rows);
    QVERIFY2(issues.isEmpty(), qPrintable(issues.join(QLatin1Char('\n'))));
}

void FfiWrapperContractTest::everyAsyncRowDeclaresOutcomeContract()
{
    const QString doc = readSource(QStringLiteral("docs/ffi-operation-inventory.md"));
    QVERIFY2(!doc.isEmpty(), "inventory is unreadable");
    const QStringList lines = tsvRows(blockBetween(
        doc, QStringLiteral("<!-- ffi-inventory:begin -->"),
        QStringLiteral("<!-- ffi-inventory:end -->")));
    QVERIFY2(!lines.isEmpty(), "inventory block is empty");
    static const QSet<QString> kinds = {
        QStringLiteral("sync"), QStringLiteral("accepted"), QStringLiteral("job"),
        QStringLiteral("sub"), QStringLiteral("auth"), QStringLiteral("send"),
        QStringLiteral("control")};
    QStringList issues;
    for (const QString &line : lines) {
        const InventoryRow row = rowFromCells(line.split(QLatin1Char('\t')));
        if (!kinds.contains(row.kind())) {
            issues.append(QStringLiteral("%1 has unknown kind %2").arg(row.name(), row.kind()));
            continue;
        }
        for (const QString &field : {row.correlation(), row.refusal(), row.terminal(),
                                     row.generation(), row.consumer(), row.test(), row.note()}) {
            if (field.trimmed().isEmpty()) {
                issues.append(QStringLiteral("%1 has an empty contract field").arg(row.name()));
                break;
            }
        }
        if ((row.kind() == QLatin1String("accepted") || row.kind() == QLatin1String("job")
             || row.kind() == QLatin1String("send"))
            && (row.terminal().startsWith(QLatin1String("n/a")) || row.correlation().trimmed().isEmpty())) {
            issues.append(QStringLiteral("%1 is asynchronous but declares no terminal route")
                              .arg(row.name()));
        }
    }
    QVERIFY2(issues.isEmpty(), qPrintable(issues.join(QLatin1Char('\n'))));
}

void FfiWrapperContractTest::everySyncOrControlRowHasAnExclusionReason()
{
    const QString doc = readSource(QStringLiteral("docs/ffi-operation-inventory.md"));
    QVERIFY2(!doc.isEmpty(), "inventory is unreadable");
    const QStringList lines = tsvRows(blockBetween(
        doc, QStringLiteral("<!-- ffi-inventory:begin -->"),
        QStringLiteral("<!-- ffi-inventory:end -->")));
    QStringList issues;
    for (const QString &line : lines) {
        const InventoryRow row = rowFromCells(line.split(QLatin1Char('\t')));
        if ((row.kind() == QLatin1String("sync") || row.kind() == QLatin1String("control"))
            && row.note().trimmed().isEmpty()) {
            issues.append(QStringLiteral("%1 has no exclusion reason").arg(row.name()));
        }
    }
    QVERIFY2(issues.isEmpty(), qPrintable(issues.join(QLatin1Char('\n'))));
}

void FfiWrapperContractTest::ignoredReturnSitesMatchTheDocumentedList()
{
    if (sourceRoot().isEmpty())
        QFAIL("LIGHTNING_SOURCE_DIR not defined for this target: the scan cannot run");
    const QString header = readSource(QStringLiteral("rust/include/matrix_rust.h"));
    const QString source = readSource(QStringLiteral("src/matrix/RustSdkMatrixClient.cpp"));
    QVERIFY2(!header.isEmpty() && !source.isEmpty(), "header or wrapper source is unreadable");
    const QStringList sites = discardedStringCalls(source, stringReturningFunctions(header));

    const QString doc = readSource(QStringLiteral("docs/ffi-operation-inventory.md"));
    const QStringList rows = tsvRows(blockBetween(
        doc, QStringLiteral("<!-- ffi-ignored-returns:begin -->"),
        QStringLiteral("<!-- ffi-ignored-returns:end -->")));
    const QStringList issues = ignoredMultiplierIssues(sites, rows);
    QVERIFY2(issues.isEmpty(), qPrintable(issues.join(QLatin1Char('\n'))));
    QVERIFY2(!sites.isEmpty(),
             "the detector found no discarded results: it would guard nothing");
}

void FfiWrapperContractTest::theIgnoredReturnDetectorRejectsNewDiscards()
{
    const QSet<QString> strings = {QStringLiteral("mx_rust_alpha")};
    const QString discarded = QStringLiteral(
        "void f()\n{\n    takeRustString(mx_rust_alpha(h, a));\n}\n");
    QCOMPARE(discardedStringCalls(discarded, strings).join(QLatin1Char(',')),
             QStringLiteral("mx_rust_alpha"));

    const QString bare = QStringLiteral(
        "void f()\n{\n    mx_rust_alpha(h, a);\n}\n");
    QCOMPARE(discardedStringCalls(bare, strings).join(QLatin1Char(',')),
             QStringLiteral("mx_rust_alpha"));

    const QString consumed = QStringLiteral(
        "void f()\n{\n    const QString r = takeRustString(mx_rust_alpha(h, a));\n"
        "    if (!r.isEmpty()) qCWarning(lc) << r;\n}\n");
    QVERIFY(discardedStringCalls(consumed, strings).isEmpty());

    const QString inArgument = QStringLiteral(
        "void f()\n{\n    const QString r = g(takeRustString(mx_rust_alpha(h, a)));\n}\n");
    QVERIFY(discardedStringCalls(inArgument, strings).isEmpty());

    // A mutation that adds one undocumented site must be reported.
    const QStringList doc = {QStringLiteral("f\tmx_rust_alpha\tw\tcat\tnone")};
    const QStringList extra = {QStringLiteral("mx_rust_alpha"), QStringLiteral("mx_rust_beta")};
    QVERIFY(!ignoredMultiplierIssues(extra, doc).isEmpty());
    QVERIFY(!ignoredMultiplierIssues({QStringLiteral("mx_rust_alpha")}, {}).isEmpty());
}

void FfiWrapperContractTest::theCoverageCheckerRejectsMissingAndOrphanRows()
{
    const QSet<QString> declared = {QStringLiteral("mx_rust_a"), QStringLiteral("mx_rust_b")};
    const InventoryRow a = rowFromCells({QStringLiteral("mx_rust_a"), QStringLiteral("sync"),
                                         QStringLiteral("w"), QStringLiteral("none"),
                                         QStringLiteral("n/a"), QStringLiteral("n/a"),
                                         QStringLiteral("none"), QStringLiteral("w"),
                                         QStringLiteral("t"), QStringLiteral("why")});
    QVERIFY(coverageIssues(declared, {a}).size() == 1);
    const InventoryRow b = rowFromCells({QStringLiteral("mx_rust_b"), QStringLiteral("sync"),
                                         QStringLiteral("w"), QStringLiteral("none"),
                                         QStringLiteral("n/a"), QStringLiteral("n/a"),
                                         QStringLiteral("none"), QStringLiteral("w"),
                                         QStringLiteral("t"), QStringLiteral("why")});
    QVERIFY(coverageIssues(declared, {a, b}).isEmpty());
    const InventoryRow orphan = rowFromCells({QStringLiteral("mx_rust_c"), QStringLiteral("sync"),
                                              QStringLiteral("w"), QStringLiteral("none"),
                                              QStringLiteral("n/a"), QStringLiteral("n/a"),
                                              QStringLiteral("none"), QStringLiteral("w"),
                                              QStringLiteral("t"), QStringLiteral("why")});
    QVERIFY(coverageIssues(declared, {a, b, orphan}).size() == 1);
}

void FfiWrapperContractTest::theInventoryTotalsMatchTheInspection()
{
    const QString header = readSource(QStringLiteral("rust/include/matrix_rust.h"));
    const QString doc = readSource(QStringLiteral("docs/ffi-operation-inventory.md"));
    QVERIFY2(!header.isEmpty() && !doc.isEmpty(), "header or inventory is unreadable");
    const int declared = declaredFunctions(header).size();
    static const QRegularExpression total(
        QStringLiteral("Exported declarations: \\*\\*([0-9]+)\\*\\*"));
    const auto totalMatch = total.match(doc);
    QVERIFY(totalMatch.hasMatch());
    QCOMPARE(totalMatch.captured(1).toInt(), declared);

    QHash<QString, int> counted;
    for (const QString &line : tsvRows(blockBetween(
             doc, QStringLiteral("<!-- ffi-inventory:begin -->"),
             QStringLiteral("<!-- ffi-inventory:end -->")))) {
        const InventoryRow row = rowFromCells(line.split(QLatin1Char('\t')));
        ++counted[row.kind()];
    }
    const qsizetype kindsAt = doc.indexOf(QStringLiteral("Kinds: accepted "));
    QVERIFY(kindsAt >= 0);
    const QString kindsLine = doc.mid(kindsAt, doc.indexOf(QLatin1Char('\n'), kindsAt) - kindsAt);
    for (auto it = counted.cbegin(); it != counted.cend(); ++it) {
        const QRegularExpression kindRe(QStringLiteral("\\b%1 ([0-9]+)\\b").arg(it.key()));
        const auto kindMatch = kindRe.match(kindsLine);
        QVERIFY2(kindMatch.hasMatch(), qPrintable(QStringLiteral("no total for kind %1").arg(it.key())));
        QCOMPARE(kindMatch.captured(1).toInt(), it.value());
    }
}

QTEST_GUILESS_MAIN(FfiWrapperContractTest)
#include "FfiWrapperContractTest.moc"
