// SPDX-License-Identifier: Apache-2.0
#include "ibproto/ib_errors.hpp"

namespace ibproto {

bool is_informational(int code) {
    // The 2100-2169 range holds warnings and status notices (data farm connections and similar).
    return code >= 2100 && code <= 2169;
}

ErrorClass classify_error(int code, const QString& text) {
    if (is_informational(code)) return ErrorClass::Informational;
    switch (code) {
    case 1100:
    case 1101:
    case 1102:
        return ErrorClass::Connectivity;
    case 502:
    case 504:
        return ErrorClass::NotConnected;
    case 101:
        return ErrorClass::MaxTickers;
    case 162:
        return text.contains(QStringLiteral("pacing"), Qt::CaseInsensitive) ? ErrorClass::HistoricalPacing
                                                                            : ErrorClass::HistoricalError;
    case 200:
        return ErrorClass::NoSecurityDefinition;
    case 201:
        return ErrorClass::OrderRejected;
    case 202:
        return ErrorClass::OrderCancelled;
    case 399:
    case 10349:
        return ErrorClass::OrderWarning;
    case 321:
        return ErrorClass::RequestInvalid;
    case 354:
        return ErrorClass::NotSubscribed;
    case 10167:
    case 10168:
        return ErrorClass::DelayedData;
    case 10197:
        return ErrorClass::CompetingSession;
    default:
        return ErrorClass::Other;
    }
}

}  // namespace ibproto
