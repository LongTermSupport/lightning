#pragma once

#include <QList>
#include <QString>

class TimelineModel;

struct ReportEvidenceItem {
    QString eventId;
    QString permalink;
    QString sender;
    QString preview;
    QString text;
    bool includable = true;
    QString reason;
    bool encrypted = false;
};

namespace report {

// Collects the reported message and up to ten loaded rows either side of it
// from the first model that holds it. A report must still name its target when
// the event is not loaded in any offered model.
QList<ReportEvidenceItem> collectEvidence(const QList<TimelineModel *> &models,
                                          const QString &roomId,
                                          const QString &eventId);

}
