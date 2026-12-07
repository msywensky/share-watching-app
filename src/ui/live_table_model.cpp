// SPDX-License-Identifier: Apache-2.0
#include "ui/live_table_model.hpp"

#include <algorithm>

namespace swa::ui {

LiveTableModel::LiveTableModel(QObject* parent, int max_hz) : QAbstractTableModel(parent), max_hz_(std::max(1, max_hz)) {
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &LiveTableModel::flush);
}

void LiveTableModel::mark_changed(int row, int c0, int c1) {
    if (row < 0 || row >= rowCount()) return;
    const int cols = columnCount();
    if (cols <= 0) return;
    if (c0 < 0) {
        c0 = 0;
        c1 = cols - 1;
    } else if (c1 < c0) {
        c1 = c0;
    }
    c1 = std::min(c1, cols - 1);
    if (!dirty_) {
        r0_ = r1_ = row;
        c0_ = c0;
        c1_ = c1;
        dirty_ = true;
    } else {
        r0_ = std::min(r0_, row);
        r1_ = std::max(r1_, row);
        c0_ = std::min(c0_, c0);
        c1_ = std::max(c1_, c1);
    }
    if (timer_.isActive()) return;
    const int period = 1000 / max_hz_;
    const qint64 elapsed = since_.isValid() ? since_.elapsed() : period;
    timer_.start(int(std::max<qint64>(0, period - elapsed)));
}

void LiveTableModel::flush() {
    timer_.stop();
    if (!dirty_) return;
    dirty_ = false;
    const int rows = rowCount(), cols = columnCount();
    if (rows <= 0 || cols <= 0) return;
    r1_ = std::min(r1_, rows - 1);
    c1_ = std::min(c1_, cols - 1);
    if (r0_ > r1_ || c0_ > c1_) return;
    since_.restart();
    ++flushes_;
    Q_EMIT dataChanged(index(r0_, c0_), index(r1_, c1_));
}

}  // namespace swa::ui
