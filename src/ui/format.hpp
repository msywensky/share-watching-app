// SPDX-License-Identifier: Apache-2.0
// swa_ui: display text that needs types above swa_base. Numbers, money and ages are base/format.hpp (decision 0021, D1).
#pragma once

#include <QString>

#include "market/broker.hpp"

namespace swa::ui {

// "PAPER" or "LIVE"; `unknown` when the flag isn't known (what to say then is the caller's choice).
QString paper_badge(market::PaperFlag p, const QString& unknown = {});

}  // namespace swa::ui
