// SPDX-License-Identifier: Apache-2.0
#include "base/activity.hpp"

#include <QDebug>

#ifdef __APPLE__
namespace swa::base::detail {
void* begin_activity(const char* reason);  // activity_mac.mm
void end_activity(void* token);
}  // namespace swa::base::detail
#endif

namespace swa::base {

void ActivityAssertion::begin(const QString& reason) {
    if (held_) return;
    held_ = true;
#ifdef __APPLE__
    token_ = detail::begin_activity(reason.toUtf8().constData());
    qInfo().noquote() << "Activity assertion held (no App Nap):" << reason;
#else
    Q_UNUSED(reason);
#endif
}

void ActivityAssertion::end() {
    if (!held_) return;
    held_ = false;
#ifdef __APPLE__
    detail::end_activity(token_);
    qInfo().noquote() << "Activity assertion released";
#endif
    token_ = nullptr;
}

}  // namespace swa::base
