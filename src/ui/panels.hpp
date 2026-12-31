// SPDX-License-Identifier: Apache-2.0
// swa_ui panel windows: watchlist (design §16), portfolio (placeholder until Phase 7), live symbols and
// trigger events (§14).
#pragma once

#include <QHash>
#include <QLabel>
#include <QTimer>
#include <QWidget>

#include <map>
#include <QSet>
#include <memory>

#include "base/types.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"
#include "ui/live_table_model.hpp"


class QTableWidget;
class QTableView;
class QToolButton;
class QComboBox;
class QTreeWidget;
class QLineEdit;
class QVBoxLayout;
class QTabWidget;
class QSplitter;

namespace swa::ui {

class ColumnChooser;
class LinkButton;
class WatchlistChart;
class WatchlistDetails;

// Keeps a table's row height in step with its font (Settings -> Display).
void follow_font_row_height(QTableView* t);
// The row height follow_font_row_height gives a table in font f.
int font_row_height(const QFont& f);


// A symbol's state now, shown as an icon at the start of every symbol in the Watchlist, Live symbols
// and Trigger events panels: a lightning bolt (Live: streamed), a snail (Snapshot: refreshed by
// snapshots because no stream line is free) or a closed eye (Closed: its market is not trading).
enum class SymbolState { Unknown, Live, Snapshot, Closed };
// Closed whenever the market is closed (whatever the feed); else Live when it streams (or the demo
// feed), Snapshot when it is refreshed by snapshots; Unknown when nothing feeds it.
SymbolState symbol_state(AppContext& ctx, const Instrument& in);
QIcon symbol_state_icon(SymbolState s);  // vector-drawn, so the same on every system
QString symbol_state_tip(SymbolState s);

// The watchlist's rows: a LiveTableModel (updates coalesced to 10 Hz).
class WatchlistModel : public LiveTableModel {
    Q_OBJECT
public:
    struct Row {
        store::WatchItem item;
        Instrument in;
        hub::QuoteSnapshot snap;
        bool has_snap{false};
        double last_shown{kNaN};
        Millis flash_until{0};
        bool flash_up{true};
        hub::Subscription snap_sub;
        history::QuoteWatch hold;  // the instrument's price, while the row is listed
        hub::Subscription demand;
        // Option rows (Phase 3): their values come from OptionTickTopic, not the stock snapshot.
        hub::OptionTick otick;
        bool has_otick{false};
    };
    WatchlistModel(AppContext& ctx, QObject* parent = nullptr);
    int rowCount(const QModelIndex& parent = {}) const override;
    int columnCount(const QModelIndex& parent = {}) const override;
    QVariant data(const QModelIndex& idx, int role) const override;
    QVariant headerData(int section, Qt::Orientation o, int role) const override;

    // Every column the watchlist can show, in the default order (the header hides those not chosen), and those shown at first.
    static const QStringList& all_columns();
    static QStringList default_columns();
    void set_decimals(int d) { decimals_ = d; }
    void set_flash(bool on) { flash_ = on; }
    void set_muted(const QStringList& m) { muted_ = m; }
    std::vector<std::unique_ptr<Row>>& rows() { return rows_; }
    void reset_rows(std::vector<std::unique_ptr<Row>> rows);
    void append(std::unique_ptr<Row> row);
    void remove(int r);
    void swap(int a, int b);
    void apply_snapshot(InstrumentId id, const hub::QuoteSnapshot& s);
    void apply_option_tick(InstrumentId id, const hub::OptionTick& t);
    void refresh_all();  // market open/closed changes
    QString status_text(const Row& row) const;
    QString cell_text(int r, const QString& col) const;  // tests

private:
    AppContext& ctx_;
    std::vector<std::unique_ptr<Row>> rows_;
    QStringList muted_;
    int decimals_{-1};
    bool flash_{true};
    QColor up_{38, 166, 154}, down_{239, 83, 80};
};

class WatchlistPanel : public QWidget {
    Q_OBJECT
public:
    WatchlistPanel(AppContext& ctx, QWidget* parent = nullptr);
    void add_symbol(const Instrument& in);
    bool live() const { return live_on_; }
    QJsonObject state() const;
    void restore(const QJsonObject& o);
    WatchlistModel* model() { return model_; }
    QTableView* view() { return table_; }
    ColumnChooser* columns() const { return cols_; }
    // The symbol-link group symbols are sent to (0 = the last-focused chart).
    int link_group() const;
    void set_link_group(int g);
    LinkButton* link_button() const { return link_btn_; }
    // Instruments holding live demand now (visible rows while the panel is shown and Live is on).
    QSet<InstrumentId> demanded() const;
    // What a row sends to the charts: the instrument, or for an option its underlying (owner decision:
    // the link colours never open a chart of a contract).
    Instrument chart_target(const Instrument& in) const;
    void update_demand();
    // The header menu's "Fit columns to contents": forgets the widths the user set.
    void fit_columns_to_contents();
    // The area below the table: the Details button (0022 D9, renamed by 0025 E1), off until switched on. It holds the chart
    // (watchlist chart plan W2, decision 0022) and the Analysis tab (decision 0025). The tab on screen shows the current row, 250 ms after it stops changing (D2); switched on with no row selected, the saved symbol's
    // row is selected, else the first.
    WatchlistChart* chart() const { return chart_; }
    WatchlistDetails* details() const { return details_; }
    QToolButton* chart_button() const { return chart_btn_; }
    QSplitter* splitter() const { return split_; }
    void set_chart_on(bool on);
    bool chart_on() const;
    int chart_height() const { return chart_height_; }  // the height the page keeps (D8), without the tab bar; 0 until first switched on
    static constexpr int kChartRowDelayMs = 250;

Q_SIGNALS:
    void open_symbol(swa::Instrument in, bool new_window);
    // Something saved with the workspace changed (the area's button, tab, height or symbol, the chart's interval, type or Volume).
    void state_changed();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    bool eventFilter(QObject* o, QEvent* e) override;

private:
    void reload();
    void subscribe_row(WatchlistModel::Row& row);
    void add_dialog();
    void settings_dialog();
    void context_menu(const QPoint& p);
    void persist_order();
    // Column widths (owner request 2026-12-17): a width the user drags is kept (cols_, Setting watchlist_layout); every
    // other column fits its contents, and widens when a wider value comes in (the prices, and the status icon beside the
    // symbol, arrive after the first fit). Nothing shrinks between full fits.
    void fit_soon(bool full);
    void apply_chart_on(bool on, bool restoring = false);
    // The current row's symbol in the chart (an option row: its underlying), or none.
    void show_current_row();
    // A row for the chart: `prefer_saved` (a restore) takes the saved symbol's row first, else the current row, else the
    // saved symbol's, else the first.
    void select_row_for_chart(bool prefer_saved);
    // The chart keeps its height (D8): the table takes a resize; neither side collapses (the table keeps its header and
    // two rows, the chart 120 px). The first time it is switched on it takes 40%. The tab bar is added to it (0025 E15).
    void apply_chart_height();
    int table_min_height() const;
    AppContext& ctx_;
    qint64 list_id_{0};
    WatchlistModel* model_;
    QTableView* table_;
    LinkButton* link_btn_{nullptr};
    QToolButton* live_;
    QToolButton* display_;
    bool live_on_{true};
    QTimer demand_timer_;
    hub::Subscription muted_sub_;
    ColumnChooser* cols_{nullptr};
    bool fit_full_{false};
    QTimer fit_timer_;
    QSplitter* split_{nullptr};
    WatchlistDetails* details_{nullptr};
    WatchlistChart* chart_{nullptr};  // details_'s
    QToolButton* chart_btn_{nullptr};
    QTimer row_timer_;      // D2: the chart follows the current row once it stops changing
    int chart_height_{0};
    QString chart_symbol_;  // the row the chart shows, by its symbol (never WatchItem::instrument; DE6, DE7)
};

struct TriggerEvent {
    Millis time{0};
    QString symbol, window_title, window_id, layer, message;
};

// Live symbols: every symbol something wants live (chart windows, watchlist, ...), how it is fed
// (a stream line, or snapshots when no line is free) and who uses it. Its Live toggle switches a
// symbol off everywhere: it then takes no stream line and gets no snapshots, and the windows that use
// it show their last prices with "Live off".
class LiveSymbolsPanel : public QWidget {
    Q_OBJECT
public:
    explicit LiveSymbolsPanel(AppContext& ctx, QWidget* parent = nullptr);
    void set_muted(const QString& name, bool muted);  // as the row's Live toggle does
    QStringList muted() const { return muted_; }

private:
    void rebuild(const QVector<hub::LiveSymbol>& rows);
    void refresh_feeds();
    QString feed_text(const hub::LiveSymbol& s) const;

    AppContext& ctx_;
    QLabel* summary_;
    class QTreeWidget* tree_;
    ColumnChooser* cols_{nullptr};
    QVector<hub::LiveSymbol> rows_;
    QStringList muted_;
    QHash<InstrumentId, hub::FeedStatus> feeds_;
    std::map<InstrumentId, hub::Subscription> feed_subs_;
    hub::Subscription rows_sub_, muted_sub_;
};

class TriggerEventsPanel : public QWidget {
    Q_OBJECT
public:
    explicit TriggerEventsPanel(AppContext* ctx = nullptr, QWidget* parent = nullptr);
    void add(const TriggerEvent& e);

Q_SIGNALS:
    void activate(QString window_id, qint64 time);

private:
    void refresh_states();
    AppContext* ctx_;
    QTreeWidget* tree_;
};

}  // namespace swa::ui
