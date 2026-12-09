// SPDX-License-Identifier: Apache-2.0
// swa_ibproto: the messages we use. Layouts are for server version 178 only (decision 0009: observed
// on the wire in the Step 0 capture and cross-read against ib_async 2.1.0, BSD-2-Clause). This slice
// holds the connection-level messages; each later message is added with the phase that needs it.
#pragma once

#include <QString>
#include <QStringList>

#include "ibproto/ib_wire.hpp"

namespace ibproto {

// The only server version this client speaks. The handshake offers exactly this range, and a server that
// answers with anything else is refused (fail closed).
inline constexpr int kServerVersion = 178;

namespace msg_out {
inline constexpr int StartApi = 71;
}

namespace msg_in {
inline constexpr int Error = 4;
inline constexpr int NextValidId = 9;
inline constexpr int ManagedAccounts = 15;
}  // namespace msg_in

// startApi: message id, version (2), client id, optional capabilities (empty).
FieldWriter encode_start_api(int client_id, const QString& optional_capabilities = {});

// An `error` frame (id 4). It also carries warnings and informational notices (codes 2100-2169).
struct ErrorMsg {
    int id{-1};  // the request or order id it answers; -1 for connection-level notices
    int code{0};
    QString text;
    QString advanced_reject_json;  // empty unless an order was rejected with details
};

// Each decoder reads after the message id has been consumed. They return false if the layout is wrong;
// the caller then treats the frame as malformed. They never leave unread fields to the caller: the
// connection checks `at_end()` itself.
bool decode_error(FieldReader& r, ErrorMsg& out);
bool decode_next_valid_id(FieldReader& r, int& out_id);
bool decode_managed_accounts(FieldReader& r, QStringList& out_accounts);

}  // namespace ibproto
