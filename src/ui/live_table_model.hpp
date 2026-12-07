// SPDX-License-Identifier: Apache-2.0
// swa_ui: base model for tick-driven tables (docs/ib-alpaca-trading-plan.md, "Shared components").
// Subclasses report changed cells with mark_changed(); the model emits them at up to `max_hz`
// (default 10) as ONE dataChanged over the bounding range of everything changed since the last
// emit, so a burst of ticks costs one repaint. Watchlist (Phase 1), option chain (Phase 3),
// positions (Phase 7), orders (Phase 8).
#pragma once

#include <QAbstractTableModel>
#include <QElapsedTimer>
#include <QTimer>

namespace swa::ui {

class LiveTableModel : public QAbstractTableModel {
    Q_OBJECT
public:
    explicit LiveTableModel(QObject* parent = nullptr, int max_hz = 10);
    // A cell (or a row's cells c0..c1; -1 = every column) changed; emitted on the next flush.
    void mark_changed(int row, int c0 = -1, int c1 = -1);
    void flush();  // emits now (tests; also before a structural change)
    int flushes() const { return flushes_; }
    int max_hz() const { return max_hz_; }

private:
    int max_hz_;
    QTimer timer_;
    QElapsedTimer since_;
    bool dirty_{false};
    int r0_{0}, r1_{0}, c0_{0}, c1_{0};
    int flushes_{0};
};

}  // namespace swa::ui
