// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: classifies IB error codes. The caller (swa_ib) maps a class to a FetchError, a broker
// state or an order state; this target only says what kind of notice it is.
//
// Provenance: codes 2104, 2106, 2107, 2158 (informational) and 10349 (order warning) were observed in
// the Step 0 capture. The remaining codes come from the plan and are to be checked against IB's
// published error list, which automated fetches cannot read (decision 0009, "Phase 4 Step 0").
#pragma once

#include <QString>

namespace ibproto {

enum class ErrorClass {
    Informational,        // data farm status and similar notices; never an error for the caller
    Connectivity,         // 1100 lost, 1101 / 1102 restored
    NotConnected,         // 502, 504
    MaxTickers,           // 101
    HistoricalPacing,     // 162 with a pacing message
    HistoricalError,      // other 162
    NoSecurityDefinition, // 200
    OrderRejected,        // 201
    OrderCancelled,       // 202
    OrderWarning,         // 399, 10349: the order is still live; not a rejection
    RequestInvalid,       // 321 (for example a read-only API session)
    NotSubscribed,        // 354
    DelayedData,          // 10167, 10168
    CompetingSession,     // 10197
    Other
};

ErrorClass classify_error(int code, const QString& text = {});

// True for notices that never mean a request failed.
bool is_informational(int code);

}  // namespace ibproto
