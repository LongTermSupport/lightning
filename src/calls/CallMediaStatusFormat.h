#pragma once

#include <QString>

namespace lightning::calls::media_status {

enum class LaneState {
    Available,
    MissingPlugin,
    Unsupported,
    NotBuilt,
    RuntimeUnavailable,
};

struct LaneStatus {
    LaneState state = LaneState::NotBuilt;
    QString detail;
};

inline QString laneStatusText(const LaneStatus &lane)
{
    switch (lane.state) {
    case LaneState::Available:
        return QStringLiteral("available");
    case LaneState::MissingPlugin:
        return lane.detail.isEmpty()
            ? QStringLiteral("unavailable (a required GStreamer plugin is "
                             "missing)")
            : QStringLiteral("unavailable (missing GStreamer element %1)")
                  .arg(lane.detail);
    case LaneState::Unsupported:
        return QStringLiteral("unsupported on this platform");
    case LaneState::NotBuilt:
        return QStringLiteral("not built into this binary");
    case LaneState::RuntimeUnavailable:
        return QStringLiteral("unavailable (the media runtime did not "
                             "initialise)");
    }
    return {};
}

// Element names come from the engines' fixed probe lists, never from input.
inline LaneStatus laneFromProbe(bool available, const QString &whyNot)
{
    if (available)
        return {LaneState::Available, {}};
    const QString missing = QStringLiteral("missing_element");
    if (whyNot.startsWith(missing)) {
        QString name = whyNot.mid(missing.size());
        if (name.startsWith(QLatin1Char(':'))
            || name.startsWith(QLatin1Char('_')))
            name.remove(0, 1);
        return {LaneState::MissingPlugin, name};
    }
    return {LaneState::RuntimeUnavailable, {}};
}

inline QString verdict(const LaneStatus &oneToOne, const LaneStatus &sfu)
{
    const bool legacy = oneToOne.state == LaneState::Available;
    const bool group = sfu.state == LaneState::Available;
    if (legacy && group)
        return QStringLiteral("calls can be placed and answered.");
    if (legacy) {
        return QStringLiteral(
                   "1:1 calls can start media; group calls cannot (%1). No "
                   "call was placed.")
            .arg(laneStatusText(sfu));
    }
    if (group) {
        return QStringLiteral(
                   "group calls can start media; 1:1 calls cannot (%1). No "
                   "call was placed.")
            .arg(laneStatusText(oneToOne));
    }
    return QStringLiteral(
        "neither call lane can start media; no call was placed.");
}

inline int exitCode(const LaneStatus &oneToOne, const LaneStatus &sfu)
{
    return oneToOne.state == LaneState::Available
            && sfu.state == LaneState::Available
        ? 0
        : 1;
}

}
