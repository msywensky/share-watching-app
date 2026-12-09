// SPDX-License-Identifier: Apache-2.0
#include "ibproto/ib_messages.hpp"

namespace ibproto {

FieldWriter encode_start_api(int client_id, const QString& optional_capabilities) {
    FieldWriter w;
    w.put_int(msg_out::StartApi).put_int(2).put_int(client_id).put_str(optional_capabilities);
    return w;
}

bool decode_error(FieldReader& r, ErrorMsg& out) {
    r.i32();  // message version (2)
    out.id = r.i32();
    out.code = r.i32();
    out.text = r.text();
    out.advanced_reject_json = r.text();
    return !r.failed();
}

bool decode_next_valid_id(FieldReader& r, int& out_id) {
    r.i32();  // message version (1)
    out_id = r.i32();
    return !r.failed();
}

bool decode_managed_accounts(FieldReader& r, QStringList& out_accounts) {
    r.i32();  // message version (1)
    const QString csv = r.text();
    if (r.failed()) return false;
    out_accounts.clear();
    for (const QString& a : csv.split(',', Qt::SkipEmptyParts)) out_accounts.push_back(a.trimmed());
    return true;
}

}  // namespace ibproto
