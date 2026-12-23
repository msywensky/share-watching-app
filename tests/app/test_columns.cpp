// SPDX-License-Identifier: Apache-2.0
// One column layout mechanism (decision 0021, D6 and "As built in DE5"): ui::ColumnChooser on the watchlist, Live symbols
// and Trigger events (the option chain's is in test_options.cpp), and the one-time conversion of the layouts older versions saved. Synthetic data only.
#include "test_support.hpp"

#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QStandardItemModel>
#include <QTableView>
#include <QTreeWidget>

#include "store/setting_keys.hpp"
#include "ui/column_chooser.hpp"
#include "ui/panels.hpp"

using namespace swa;
using namespace swa_test;
namespace keys = swa::store::keys;

namespace {

QJsonObject layout(store::UserStore& u, const QString& key) { return QJsonDocument::fromJson(u.setting(key).toString().toUtf8()).object(); }
QJsonObject widths(store::UserStore& u, const QString& key) { return layout(u, key)["widths"].toObject(); }
QString state_of(const QHeaderView* h) { return QString::fromLatin1(h->saveState().toBase64()); }

struct Panels {
    Panels() {
        ctx.hub = &hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.quotes = &quotes;
    }
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, hub};
    history::QuoteService quotes{hub, cal};
    ui::AppContext ctx;
};

// A model like the chain's: two columns with one text, told apart by their own names, and columns that come and go.
struct TwoBids : QStandardItemModel {
    void set(const QStringList& names) {
        beginResetModel();
        names_ = names;
        endResetModel();
    }
    int columnCount(const QModelIndex& = {}) const override { return int(names_.size()); }
    QVariant headerData(int c, Qt::Orientation, int role) const override {
        if (role == ui::kColumnNameRole) return names_.value(c);
        if (role == Qt::DisplayRole) return names_.value(c).section(' ', -1);
        return {};
    }
    QStringList names_{"Call Ask", "Call Bid", "Strike", "Put Bid", "Put Ask"};
};

}  // namespace

TEST_CASE("a column goes by its own name: two with the same text keep different widths", "[ui][columns]") {
    TempStores s;
    TwoBids model;
    ui::ColumnChooser::Options o;
    o.hiding = false;
    o.columns_vary = true;
    {
        QTableView view;
        view.setModel(&model);
        ui::ColumnChooser cols(&view, s.user.get(), "test_layout", o);
        auto* h = view.horizontalHeader();
        h->resizeSection(1, 140);
        h->resizeSection(3, 170);
        h->moveSection(h->visualIndex(4), 0);  // Put Ask first
        // Without Ask, the others keep their widths and places; back again, Ask returns to its place.
        model.set({"Call Bid", "Strike", "Put Bid"});
        CHECK(cols.order() == QStringList{"Call Bid", "Strike", "Put Bid"});
        CHECK(h->sectionSize(0) == 140);
        CHECK(h->sectionSize(2) == 170);
        h->moveSection(2, 0);  // Put Bid first, while Ask is away
        model.set({"Call Ask", "Call Bid", "Strike", "Put Bid", "Put Ask"});
        // Each beside the column it followed before: Call Ask came right after Put Ask.
        CHECK(cols.order() == QStringList{"Put Ask", "Call Ask", "Put Bid", "Call Bid", "Strike"});
        CHECK(h->sectionSize(1) == 140);
        CHECK(h->sectionSize(3) == 170);
        for (int i = 0; i < 150 && !s.user->has_setting("test_layout"); ++i) spin(20);
        // The header offers the order and reset, and no way to hide a column.
        const auto menu = cols.make_menu(nullptr);
        QStringList texts;
        for (const auto* a : menu->actions()) texts << a->text();
        CHECK(texts == QStringList{"Column order…", "Reset columns"});
        CHECK_FALSE(cols.set_shown("Strike", false));
    }
    CHECK(widths(*s.user, "test_layout") == QJsonObject{{"Call Bid", 140}, {"Put Bid", 170}});
    // The next start, with fewer columns: the layout of those away is still there afterwards.
    model.set({"Call Bid", "Strike", "Put Bid"});
    QTableView view;
    view.setModel(&model);
    ui::ColumnChooser cols(&view, s.user.get(), "test_layout", o);
    CHECK(cols.order() == QStringList{"Put Bid", "Call Bid", "Strike"});
    cols.set_layout({"Strike", "Put Bid", "Call Bid"}, {});
    model.set({"Call Ask", "Call Bid", "Strike", "Put Bid", "Put Ask"});
    CHECK(cols.order().contains("Put Ask"));
    CHECK(view.horizontalHeader()->sectionSize(3) == 170);
    cols.reset();
    CHECK(cols.order() == QStringList{"Call Ask", "Call Bid", "Strike", "Put Bid", "Put Ask"});
}

TEST_CASE("an older version's table layout is converted once, by name, and its key removed", "[ui][columns]") {
    TempStores s;
    QTreeWidget old;
    old.setHeaderLabels({"Time", "Symbol", "Window", "Layer", "Message"});
    old.header()->setFirstSectionMovable(true);
    old.header()->resizeSection(1, 155);
    old.header()->moveSection(2, 0);  // Window first
    s.user->set_setting(keys::trigger_event_columns.name, state_of(old.header()));
    Panels p;
    p.ctx.user = s.user.get();
    {
        ui::TriggerEventsPanel panel(&p.ctx);
        auto* h = panel.findChild<QTreeWidget*>()->header();
        CHECK(h->logicalIndex(0) == 2);
        CHECK(h->logicalIndex(1) == 0);
        CHECK(h->sectionSize(1) == 155);
    }
    CHECK_FALSE(s.user->has_setting(keys::trigger_event_columns.name));
    CHECK(layout(*s.user, keys::trigger_events_layout.name)["order"].toVariant().toStringList() ==
          QStringList{"Window", "Time", "Symbol", "Layer", "Message"});
    CHECK(widths(*s.user, keys::trigger_events_layout.name) == QJsonObject{{"Symbol", 155}});  // no default width, nor the stretched last
    // A layout of the new kind is never replaced by an old one.
    const QString now = s.user->setting(keys::trigger_events_layout.name).toString();
    s.user->set_setting(keys::trigger_event_columns.name, state_of(QTreeWidget().header()));
    { ui::TriggerEventsPanel panel(&p.ctx); }
    CHECK(s.user->setting(keys::trigger_events_layout.name).toString() == now);
    // A state Qt refuses is dropped, and the table starts at its defaults.
    s.user->remove_setting(keys::trigger_events_layout.name);
    s.user->set_setting(keys::trigger_event_columns.name, "bm90IGEgc3RhdGU=");
    ui::TriggerEventsPanel panel(&p.ctx);
    CHECK(panel.findChild<QTreeWidget*>()->header()->logicalIndex(0) == 0);
    CHECK_FALSE(s.user->has_setting(keys::trigger_event_columns.name));
    CHECK_FALSE(s.user->has_setting(keys::trigger_events_layout.name));
}

TEST_CASE("a table with a kept layout closes cleanly", "[ui][columns]") {
    TempStores s;
    // The tree deletes its header before its model, whose reset the chooser hears: it once used the deleted header.
    for (int i = 0; i < 200; ++i) {
        auto tree = std::make_unique<QTreeWidget>();
        tree->setHeaderLabels({"A", "B", "C"});
        new ui::ColumnChooser(tree.get(), s.user.get(), "test_layout");
        tree->header()->moveSection(2, 0);
        tree->header()->resizeSection(0, 120 + i);
        tree->addTopLevelItem(new QTreeWidgetItem({"1", "2", "3"}));
        QPointer<QHeaderView> header = tree->header();
        bool reset_without_header = false;
        QObject::connect(tree->model(), &QAbstractItemModel::modelReset, [&] { reset_without_header = !header; });
        tree.reset();
        CHECK(reset_without_header);  // Qt still closes in the order this test is about
    }
}

TEST_CASE("Live symbols keeps a dragged width through its updates and saves none of its own", "[ui][columns]") {
    Panels p;
    // The old state: Used by moved off the right edge at 210 px, and widths the panel had set itself.
    {
        QTreeWidget old;
        old.setHeaderLabels({"Symbol", "Live", "Feed", "Used by"});
        old.header()->setFirstSectionMovable(true);
        old.header()->moveSection(3, 0);
        old.header()->resizeSection(3, 210);
        old.header()->resizeSection(1, 47);
        p.s.user->set_setting(keys::live_symbols_columns.name, state_of(old.header()));
    }
    ui::LiveSymbolsPanel panel(p.ctx);
    panel.resize(700, 300);
    panel.show();
    auto* h = panel.findChild<QTreeWidget*>()->header();
    CHECK(widths(*p.s.user, keys::live_symbols_layout.name) == QJsonObject{{"Used by", 210}});
    CHECK_FALSE(p.s.user->has_setting(keys::live_symbols_columns.name));
    CHECK(h->logicalIndex(0) == 3);
    auto publish = [&](const QString& name) {
        hub::LiveSymbol row;
        row.name = name;
        row.state = "snapshot";
        row.users = {"Watchlist"};
        p.hub.publish(hub::LiveSymbolsTopic{}, QVector<hub::LiveSymbol>{row});
        spin(500);
    };
    publish("AAPL");
    const int narrow = h->sectionSize(0);
    publish("A-MUCH-LONGER-SYMBOL-NAME-THAN-BEFORE");
    CHECK(h->sectionSize(0) > narrow);  // fitted to the new rows
    CHECK(widths(*p.s.user, keys::live_symbols_layout.name) == QJsonObject{{"Used by", 210}});  // and not the user's
    h->resizeSection(0, 333);
    publish("MSFT");
    CHECK(h->sectionSize(0) == 333);
    CHECK(widths(*p.s.user, keys::live_symbols_layout.name) == QJsonObject{{"Symbol", 333}, {"Used by", 210}});
}

TEST_CASE("the watchlist's two old settings become one layout", "[ui][columns]") {
    Panels p;
    store::set_setting(*p.s.user, keys::watchlist_columns, {"Last", "Gone", "Symbol", "Bid", "Status"});
    store::set_setting(*p.s.user, keys::watchlist_widths, "{\"Symbol\":222,\"Volume\":91,\"Gone\":50}");
    ui::WatchlistPanel w(p.ctx);
    CHECK(w.columns()->shown() == QStringList{"Last", "Symbol", "Bid", "Status"});
    CHECK(w.view()->horizontalHeader()->sectionSize(int(ui::WatchlistModel::all_columns().indexOf("Symbol"))) == 222);
    CHECK(widths(*p.s.user, keys::watchlist_layout.name) == QJsonObject{{"Symbol", 222}, {"Volume", 91}});
    CHECK_FALSE(p.s.user->has_setting(keys::watchlist_columns.name));
    CHECK_FALSE(p.s.user->has_setting(keys::watchlist_widths.name));
    // A column shown again has the width it had; the header menu keeps the watchlist's own entry.
    CHECK(w.columns()->set_shown("Volume", true));
    CHECK(w.view()->horizontalHeader()->sectionSize(int(ui::WatchlistModel::all_columns().indexOf("Volume"))) == 91);
    const auto menu = w.columns()->make_menu(nullptr);
    QStringList texts;
    for (const auto* a : menu->actions()) texts << a->text();
    CHECK(texts.contains("Fit columns to contents"));
}

TEST_CASE("showing Bid in the watchlist asks for quotes at once", "[ui][columns][live]") {
    Panels p;
    for (const char* code : {"AAPL", "MSFT"}) p.master.ensure(stock(0, code));
    ui::WatchlistPanel w(p.ctx);
    w.resize(500, 300);
    w.show();
    for (int i = 0; i < 100 && w.demanded().isEmpty(); ++i) spin(20);
    REQUIRE_FALSE(w.demanded().isEmpty());
    const QString id = QString::number(*w.demanded().cbegin());
    CHECK_FALSE(p.hub.demand_channels("trade", id) & hub::QuotesChannel);
    CHECK(w.columns()->set_shown("Bid", true));
    CHECK(p.hub.demand_channels("trade", id) & hub::QuotesChannel);
    CHECK(w.columns()->set_shown("Bid", false));
    CHECK_FALSE(p.hub.demand_channels("trade", id) & hub::QuotesChannel);
}
