// SPDX-License-Identifier: Apache-2.0
// swa_ui: a chart's indicators (watchlist chart plan W1, decision 0022 D1 and D5): reading a setup's layers, the render
// list the view draws, and attaching each indicator item to the IndicatorHost under the chart's own study ids. Each
// ChartWindow owns one, and so does the watchlist's chart (W2). The owner keeps the layer model, undo and the layer manager.
#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSet>
#include <QVector>

#include "base/types.hpp"
#include "chart/chart_types.hpp"
#include "chart/chart_view.hpp"

namespace swa::indicators {
class IndicatorHost;
}

namespace swa::ui {

// Indicator and Trigger layers hold items; each item is a render entry of its own.
inline bool holds_items(chart::LayerKind k) { return k == chart::LayerKind::Indicator || k == chart::LayerKind::Trigger; }

// A setup's layers array (chart::LayerState::to_json), drawings included (into `drawings`, cleared first; null skips
// them). The earlier format (one indicator or trigger per layer) becomes a layer holding that item, and a Chart layer is
// added when none is saved. The owner adds what is its own (ChartWindow: exactly one Trades layer).
QVector<chart::LayerState> read_layers(const QJsonArray& a, QVector<chart::Drawing>* drawings);

// The view's render list (ChartView::layers()): each indicator or trigger becomes one entry that takes its layer's
// visibility, z-order, opacity and lock, and a fill lives in its centre line's pane.
QVector<chart::LayerState> flatten_layers(const QVector<chart::LayerState>& layers);

class ChartStudies : public QObject {
    Q_OBJECT
public:
    // Study ids are "<prefix>:<item id>" (ChartWindow: its window id). `view` gives the chart type and its settings; like
    // ChartFeed's, it must outlive the studies (ChartWindow's destructor deletes them first).
    ChartStudies(indicators::IndicatorHost* host, const QString& prefix, const chart::ChartView* view, QObject* parent = nullptr);
    QString uid(const QString& item_id) const { return prefix_ + ":" + item_id; }

    // The view's StudyLookup for one item.
    chart::StudyView view(const QString& item_id) const;
    // Attaches (again) one item for `in` at `iv` (`session` applies to intraday intervals), on the chart's own bricks for
    // Renko and Kagi, and on Heikin Ashi bars when the chart says so. An item with no script, or no instrument, is skipped.
    void attach(const chart::LayerItem& it, const Instrument& in, Interval iv, SessionMode session);
    // Every Indicator layer's items (the owner repaints the view after).
    void attach_all(const QVector<chart::LayerState>& layers, const Instrument& in, Interval iv, SessionMode session);
    void detach(const QString& item_id);
    // Every study this chart attached and has not detached, whatever its layers hold now (a setup swapped since).
    void detach_all();
    bool attached(const QString& item_id) const { return attached_.contains(item_id); }
    // A script rebuilt: its items attached again.
    void reattach(const QVector<chart::LayerState>& layers, const QString& script_id, const Instrument& in, Interval iv,
                  SessionMode session);

Q_SIGNALS:
    // For this chart's studies only.
    void outputs_changed();
    void status_changed();
    void inputs_pruned(QString item_id, QJsonObject kept);

private:
    indicators::IndicatorHost* host_;
    QString prefix_;
    const chart::ChartView* view_;
    QSet<QString> attached_;  // item ids
};

}  // namespace swa::ui
