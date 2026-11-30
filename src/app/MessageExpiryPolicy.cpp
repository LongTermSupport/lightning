#include "app/MessageExpiryPolicy.h"

ExpiryEligibility expiryEligibility(const ExpiryCandidate &candidate)
{
    return ExpiryEligibility::Eligible;
}

QString limitationText()
{
    return QStringLiteral("securely everywhere permanently");
}
