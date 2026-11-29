#include "ai/TranslationPairs.h"

namespace lightning::ai {

namespace {

bool sameLanguage(const QString &a, const QString &b)
{
    return !a.isEmpty() && !b.isEmpty()
        && a.compare(b, Qt::CaseInsensitive) == 0;
}

QString findModel(const QList<ModelInfo> &installed, const QString &source,
                  const QString &target)
{
    for (const ModelInfo &model : installed) {
        if (model.state != ModelInfo::State::Installed
            || !model.capabilities.contains(Capability::Translation))
            continue;
        for (const auto &pair : model.languagePairs) {
            if (sameLanguage(pair.first, source)
                && sameLanguage(pair.second, target)) {
                return model.id;
            }
        }
    }
    return {};
}

} // namespace

QString TranslationPairs::pairLabel(const QString &source, const QString &target)
{
    return source + QChar(0x2192) + target;
}

TranslationPairPlan TranslationPairs::resolve(const QList<ModelInfo> &installed,
                                              const QString &source,
                                              const QString &target)
{
    TranslationPairPlan plan;
    plan.source = source.trimmed();
    plan.target = target.trimmed();

    if (plan.source.isEmpty() || plan.target.isEmpty()) {
        plan.kind = TranslationPairPlan::Kind::Unsupported;
        return plan;
    }

    if (sameLanguage(plan.source, plan.target)) {
        plan.kind = TranslationPairPlan::Kind::SameLanguage;
        return plan;
    }

    const QString direct = findModel(installed, plan.source, plan.target);
    if (!direct.isEmpty()) {
        plan.kind = TranslationPairPlan::Kind::Direct;
        plan.modelIds = {direct};
        return plan;
    }

    if (!sameLanguage(plan.source, QStringLiteral("en"))
        && !sameLanguage(plan.target, QStringLiteral("en"))) {
        const QString toEnglish =
            findModel(installed, plan.source, QStringLiteral("en"));
        if (toEnglish.isEmpty()) {
            plan.missingPair = pairLabel(plan.source, QStringLiteral("en"));
        } else {
            const QString fromEnglish =
                findModel(installed, QStringLiteral("en"), plan.target);
            if (!fromEnglish.isEmpty()) {
                plan.kind = TranslationPairPlan::Kind::Pivot;
                plan.modelIds = {toEnglish, fromEnglish};
                return plan;
            }
            plan.missingPair = pairLabel(QStringLiteral("en"), plan.target);
        }
    } else {
        plan.missingPair = pairLabel(plan.source, plan.target);
    }

    plan.kind = TranslationPairPlan::Kind::Unsupported;
    return plan;
}

} // namespace lightning::ai
