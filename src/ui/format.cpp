// SPDX-License-Identifier: Apache-2.0
#include "ui/format.hpp"

namespace swa::ui {

QString paper_badge(market::PaperFlag p, const QString& unknown) {
    switch (p) {
        case market::PaperFlag::Paper: return "PAPER";
        case market::PaperFlag::Live: return "LIVE";
        default: return unknown;
    }
}

}  // namespace swa::ui
