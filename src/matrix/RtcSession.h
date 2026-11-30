#pragma once

#include <QMetaType>
#include <QString>
#include <QVector>

struct RtcParticipant {
    QString userId;
    QString deviceId;
    QString rtcIdentity;
    QString hashedRtcIdentity;
    QString focusServiceUrl;
    QString focusSelection;
    QString intent;
    QString displayName;
    QString avatarMxc;
    qint64 joinedAtMs = 0;
    qint64 expiresAtMs = 0;
    QString wireFormat;
    /// The `m.call.member` state event that declared this membership.
    /// element-call's raised hand is an `m.reaction` annotating it, so this
    /// ties a hand to a participant. Opaque: compared, never rendered or
    /// logged. Empty means no hand can be matched to this device.
    QString membershipEventId;
    /// Wire protocol: "legacy3401" or "stable4143".
    QString protocol;
    /// Opaque stable member id / legacy membershipID. Stable SFU identities
    /// resolve through this rather than through a synthetic user:device pair.
    QString memberInstance;
    /// SDK-proven sending device; empty when identity is unresolved.
    QString authenticatedDevice;
    bool ownUser = false;
    bool ownDevice = false;
};

struct RtcSessionData {
    QString roomId;
    QVector<RtcParticipant> participants;

    bool slotPresent = false;
    /// ...and it said the session is closed. Absence is not closed: almost no
    /// deployment publishes a slot.
    bool slotClosed = false;

    QString focusServiceUrl;

    qint64 observedAtMs = 0;

    QString source;
    int rawMembershipEvents = 0;
    /// A bounded raw candidate/member store overflowed, so this participant
    /// list is not authoritative.
    bool incompleteMembership = false;

    bool live() const { return !participants.isEmpty() && !slotClosed; }
};

Q_DECLARE_METATYPE(RtcParticipant)
Q_DECLARE_METATYPE(RtcSessionData)
