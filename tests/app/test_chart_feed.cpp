// SPDX-License-Identifier: Apache-2.0
// The parts of a chart its windows share with the watchlist's chart (watchlist chart plan W1, decision 0022 D1):
// ui::ChartFeed (series, quote, feed status, badges, empty hint, live demand) and ui::ChartStudies (layers read and
// flattened, studies attached under the chart's own ids).
#include <catch_amalgamated.hpp>

#include <QJsonArray>

#include "test_support.hpp"

#include "chart/chart_view.hpp"
#include "indicators/indicators.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_feed.hpp"
#include "ui/chart_studies.hpp"
#include "ui/chart_window.hpp"

using namespace swa;
using namespace swa_test;

namespace {

struct FeedRig {
    TempStores s;
    hub::DataHub hub;
    market::MarketCalendar cal{*s.market, SWA_TEST_TZDATA};
    market::InstrumentMaster master{*s.market};
    history::HistoryService hist{*s.market, cal, master, hub};
    history::QuoteService quotes{hub, cal};
    indicators::IndicatorHost host{hist, master, cal, SWA_TEST_TZDATA};
    ui::AppContext ctx;
    chart::ChartView view;
    FeedRig() {
        ctx.hub = &hub;
        ctx.market = s.market.get();
        ctx.user = s.user.get();
        ctx.calendar = &cal;
        ctx.master = &master;
        ctx.history = &hist;
        ctx.quotes = &quotes;
        ctx.indicators = &host;
        ctx.demo = false;
    }
    Instrument add(const QString& code, bool synthetic) {
        Instrument in;
        in.code = code;
        in.exchange = "US";
        in.currency = "USD";
        in.synthetic = synthetic;
        in.id = master.ensure(in);
        return in;
    }
    // `n` daily bars in the cache, ending on 2026-03-27.
    void daily_bars(const Instrument& in, int n) {
        QVector<BarRec> bars;
        QDate d(2026, 3, 27);
        while (bars.size() < n) {
            if (d.dayOfWeek() <= 5) bars.prepend(bar(utc(d.year(), d.month(), d.day()), 100, 101, 99, 100.5, 1000, 86400000LL));
            d = d.addDays(-1);
        }
        s.market->write_bars(hist.series_id(in, SourceInterval::D1), bars);
    }
};

}  // namespace

TEST_CASE("a chart feed opens a symbol's series in its view and closes it", "[chart][feed]") {
    FeedRig r;
    r.ctx.demo = true;  // a synthetic symbol in demo mode: its bars are all it needs, so no empty-chart hint
    const auto in = r.add("FEEDT", true);
    r.daily_bars(in, 30);
    ui::ChartFeed feed(r.ctx, &r.view);
    feed.header_title = [] { return QString("FEEDT  Feed test"); };
    int changed = 0;
    QObject::connect(&feed, &ui::ChartFeed::series_changed, [&](bool, bool) { ++changed; });
    CHECK_FALSE(feed.is_open());
    CHECK_FALSE(feed.snapshot());

    // A daily chart's key is on regular hours, whatever the session asked.
    feed.open(in, Interval::D1, SessionMode::Extended);
    CHECK(feed.is_open());
    CHECK(feed.key() == SeriesKey{in.id, Interval::D1, SessionMode::Regular});
    REQUIRE(wait_until([&] { return r.view.series() && r.view.series()->bars.size() == 30; }));
    CHECK(r.view.header_title() == "FEEDT  Feed test");
    CHECK(feed.snapshot() == r.hist.snapshot(feed.key()));
    CHECK(r.view.empty_hint().isEmpty());

    // An intraday chart keeps the session in its key.
    feed.close(true);
    CHECK_FALSE(feed.is_open());
    CHECK_FALSE(feed.snapshot());
    feed.open(in, Interval::M5, SessionMode::Extended);
    CHECK(feed.key() == SeriesKey{in.id, Interval::M5, SessionMode::Extended});
    CHECK(feed.instrument().id == in.id);
    CHECK(feed.interval() == Interval::M5);
    CHECK(feed.session() == SessionMode::Extended);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{in.id});

    // Opening another symbol while one is open closes the first: the history holds one series for this feed.
    const auto next = r.add("NEXTT", true);
    feed.open(next, Interval::M5, SessionMode::Extended);
    CHECK(r.hist.open_instruments() == QSet<InstrumentId>{next.id});
    int before = changed;
    Q_EMIT r.hist.series_updated(SeriesKey{in.id, Interval::M5, SessionMode::Extended}, false);
    CHECK(changed == before);

    // A closed feed passes on no more of the series' changes.
    feed.close();
    CHECK(r.hist.open_instruments().isEmpty());
    before = changed;
    Q_EMIT r.hist.series_updated(SeriesKey{next.id, Interval::M5, SessionMode::Extended}, false);
    CHECK(changed == before);
}

TEST_CASE("a chart feed shows the quote's Pre/Post price and repaints on live bars and revised data", "[chart][feed]") {
    FeedRig r;
    const auto in = r.add("QUOTET", false);
    ui::ChartFeed feed(r.ctx, &r.view);
    int repaints = 0;
    QVector<bool> revised;
    QObject::connect(&feed, &ui::ChartFeed::repainted, [&] { ++repaints; });
    QObject::connect(&feed, &ui::ChartFeed::series_changed, [&](bool rev, bool) { revised << rev; });
    feed.open(in, Interval::M5, SessionMode::Extended);
    auto quote = [&](Millis t, double last) {
        hub::QuoteSnapshot q;
        q.instrument = in.id;
        q.last = last;
        q.time = t;
        q.previous_close = 100;
        r.hub.publish(hub::SnapshotTopic{in.id}, q);
    };
    // 04:30 New York: a pre-market price, on an extended-hours intraday chart's own bars.
    quote(utc_ms(2026, 11, 30, 9, 30), 101.25);
    REQUIRE(wait_until([&] { return r.view.extended_price().phase == chart::ExtendedPhase::Pre; }, 2000));
    CHECK(r.view.extended_price().price == 101.25);
    CHECK(r.view.extended_price().on_chart);
    // On regular hours the same price is a tag beside the chart; after the close it is Post; in the session, none.
    feed.close(true);
    CHECK_FALSE(r.view.extended_price().shown());
    feed.open(in, Interval::M5, SessionMode::Regular);
    quote(utc_ms(2026, 11, 30, 9, 31), 101.5);
    REQUIRE(wait_until([&] { return r.view.extended_price().price == 101.5; }, 2000));
    CHECK_FALSE(r.view.extended_price().on_chart);
    quote(utc_ms(2026, 11, 30, 21, 30), 102);
    REQUIRE(wait_until([&] { return r.view.extended_price().phase == chart::ExtendedPhase::Post; }, 2000));
    quote(utc_ms(2026, 12, 1, 15, 0), 103);
    REQUIRE(wait_until([&] { return r.view.extended_price().phase == chart::ExtendedPhase::None; }, 2000));

    // A live bar repaints within the 33 ms turn, once for a burst.
    Q_EMIT r.hist.series_live(feed.key());
    Q_EMIT r.hist.series_live(feed.key());
    REQUIRE(wait_until([&] { return repaints > 0; }, 1000));
    spin(80);
    CHECK(repaints == 1);
    // Revised data is passed on as revised; another series' is not.
    revised.clear();
    Q_EMIT r.hist.series_updated(SeriesKey{in.id, Interval::D1, SessionMode::Regular}, true);
    CHECK(revised.isEmpty());
    Q_EMIT r.hist.series_updated(feed.key(), true);
    CHECK(revised == QVector<bool>{true});
    feed.close();
}

TEST_CASE("a chart feed asks for live data only while its owner wants it", "[chart][feed][live]") {
    FeedRig r;
    const auto in = r.add("DEMANDT", false);
    const QString key = QString::number(in.id);
    ui::ChartFeed feed(r.ctx, &r.view);
    feed.set_live_user("Watchlist chart");
    feed.open(in, Interval::M5, SessionMode::Regular);
    CHECK_FALSE(feed.holds_demand());  // open() asks for nothing: the owner decides
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);

    int notices = 0;  // the hub's demand changes for this symbol (what LiveCoordinator hears)
    r.hub.set_demand_listener([&](const QString& kind, const QString& k, int) { notices += kind == "trade" && k == key; });
    feed.update_demand(in, Interval::M5, true);
    CHECK(feed.holds_demand());
    CHECK(r.hub.demand_priority("trade", key) == hub::ChartDemand);
    CHECK(notices == 1);
    feed.update_demand(in, Interval::M5, true);  // unchanged: the same subscription, nothing told
    CHECK(notices == 1);
    const int intraday = r.hub.demand_channels("trade", key);
    CHECK(intraday & hub::TradesChannel);
    CHECK(intraday & hub::SessionBarChannel);
    CHECK(intraday & hub::FinalBarsChannel);  // intraday charts want finished minute bars
    CHECK_FALSE(intraday & hub::QuotesChannel);
    CHECK(r.hub.demand_users("trade", key) == QStringList{"Watchlist chart"});

    feed.update_demand(in, Interval::D1, true);
    CHECK_FALSE(r.hub.demand_channels("trade", key) & hub::FinalBarsChannel);
    feed.update_demand(in, Interval::D1, true, hub::QuotesChannel);  // a chart drawing orders
    CHECK(r.hub.demand_channels("trade", key) & hub::QuotesChannel);

    feed.update_demand(in, Interval::D1, false);  // Live off, muted or off screen
    CHECK_FALSE(feed.holds_demand());
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
    feed.update_demand(Instrument{}, Interval::D1, true);  // no symbol
    CHECK_FALSE(feed.holds_demand());
    r.hub.set_demand_listener(nullptr);
}

TEST_CASE("a chart feed's badges follow Live, the Live symbols panel and the feed status", "[chart][feed][live]") {
    FeedRig r;
    const auto in = r.add("BADGET", true);  // synthetic: never "Market closed", whatever the clock says
    const auto other = r.add("OTHERT", true);
    ui::ChartFeed feed(r.ctx, &r.view);
    int states = 0, mutes = 0;
    QObject::connect(&feed, &ui::ChartFeed::feed_state_changed, [&] { ++states; });
    QObject::connect(&feed, &ui::ChartFeed::muted_changed, [&] { ++mutes; });
    feed.open(in, Interval::D1, SessionMode::Regular);
    const QString demo = "DEMO DATA (synthetic)";
    auto badges = [&](bool live) { return feed.badges(in, SessionMode::Regular, live, feed.muted(in)); };
    CHECK(badges(false) == QStringList{demo, "Live off"});
    CHECK(badges(true) == QStringList{demo});

    r.hub.publish(hub::FeedStatusTopic{in.id}, hub::FeedStatus{in.id, "live", {}});
    REQUIRE(wait_until([&] { return states > 0; }, 1000));
    CHECK(badges(true) == QStringList{demo, "Live"});
    r.hub.publish(hub::FeedStatusTopic{in.id}, hub::FeedStatus{in.id, "snapshot", {}});
    REQUIRE(wait_until([&] { return badges(true).contains("Snapshots"); }, 1000));
    r.hub.publish(hub::FeedStatusTopic{in.id}, hub::FeedStatus{in.id, "off", {}});
    REQUIRE(wait_until([&] { return badges(true) == QStringList{demo}; }, 1000));

    // Switched off in the Live symbols panel: the owner hears of each list, and the Live off badge wins.
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{in.symbol()});
    REQUIRE(wait_until([&] { return feed.muted(in); }, 1000));
    CHECK(mutes == 1);
    CHECK_FALSE(feed.muted(other));
    CHECK_FALSE(feed.muted(Instrument{}));
    CHECK(badges(true) == QStringList{demo, "Live off (Live symbols)"});
    CHECK(badges(false) == QStringList{demo, "Live off"});
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{});
    REQUIRE(wait_until([&] { return !feed.muted(in); }, 1000));
    CHECK(mutes == 2);
}

TEST_CASE("a chart feed reports its own series' fetch errors and clears them when bars load", "[chart][feed]") {
    FeedRig r;
    const auto in = r.add("FAILT", false);
    const auto other = r.add("OTHERT", false);
    ScriptedHistory src;
    src.error = market::FetchError::Other;
    r.hist.set_provider(&src);
    ui::ChartFeed feed(r.ctx, &r.view);
    QStringList failures;
    QVector<bool> recovered;
    QObject::connect(&feed, &ui::ChartFeed::fetch_failed, [&](const QString& m) { failures << m; });
    QObject::connect(&feed, &ui::ChartFeed::series_changed, [&](bool, bool rec) { recovered << rec; });
    feed.open(in, Interval::D1, SessionMode::Regular);
    REQUIRE(wait_until([&] { return !failures.isEmpty(); }));
    CHECK(feed.fetch_error() == failures.last());
    CHECK(r.view.empty_hint().startsWith("Prices could not be loaded: "));

    // Another series' failure is not this chart's.
    const int n = failures.size();
    Q_EMIT r.hist.fetch_failed(SeriesKey{other.id, Interval::D1, SessionMode::Regular}, "elsewhere");
    CHECK(failures.size() == n);
    CHECK_FALSE(feed.fetch_error().contains("elsewhere"));

    // Loaded after all: the error and the hint go, and the owner is told.
    src.error = market::FetchError::None;
    feed.reload();
    REQUIRE(wait_until([&] { return recovered.contains(true); }));
    CHECK(feed.fetch_error().isEmpty());
    CHECK(r.view.empty_hint().isEmpty());
    // A later failure is shown again; a new symbol starts without it.
    Q_EMIT r.hist.fetch_failed(feed.key(), "late");
    CHECK(feed.fetch_error() == "late");
    feed.close();
    r.hist.set_provider(nullptr);
    feed.open(other, Interval::D1, SessionMode::Regular);
    CHECK(feed.fetch_error().isEmpty());
    CHECK(r.view.empty_hint().contains("No data provider"));
    feed.close();
}

TEST_CASE("a chart's layers are read from a setup and flattened for its view", "[chart][studies]") {
    // The earlier format: one indicator per layer, which becomes a layer holding that item (keeping its id).
    const QJsonArray saved{
        QJsonObject{{"id", "old-ema"}, {"kind", "indicator"}, {"name", "EMA"}, {"script", "swa.ma"}, {"inputs", QJsonObject{{"length", 9}}}, {"pane", 0}},
        QJsonObject{{"id", "drw"}, {"kind", "drawings"}, {"name", "Drawings"},
                    {"drawings", QJsonArray{chart::Drawing{}.to_json()}}},
    };
    QVector<chart::Drawing> drawings;
    const auto layers = ui::read_layers(saved, &drawings);
    REQUIRE(layers.size() == 3);
    CHECK(layers[0].kind == chart::LayerKind::Chart);  // added when none is saved
    CHECK(layers[1].kind == chart::LayerKind::Indicator);
    CHECK(layers[1].id != "old-ema");
    REQUIRE(layers[1].items.size() == 1);
    CHECK(layers[1].items[0].id == "old-ema");
    CHECK(layers[1].items[0].script == "swa.ma");
    CHECK(layers[1].items[0].inputs == QJsonObject{{"length", 9}});
    REQUIRE(drawings.size() == 1);
    CHECK(drawings[0].layer == "drw");
    // Without a drawings vector the drawings are skipped; no Trades layer is added (the owner's rule).
    const auto again = ui::read_layers(saved, nullptr);
    CHECK(again.size() == 3);
    CHECK(std::none_of(again.cbegin(), again.cend(), [](const chart::LayerState& l) { return l.kind == chart::LayerKind::Trades; }));

    // Flattened: each item takes its layer's visibility, z-order, opacity and lock; a fill sits in its centre line's pane.
    chart::LayerState ind;
    ind.id = "lyr";
    ind.kind = chart::LayerKind::Indicator;
    ind.z = 3;
    ind.opacity = 0.5;
    ind.locked = true;
    ind.visible = false;
    chart::LayerItem line;
    line.id = "line";
    line.name = "RSI";
    line.script = "swa.rsi";
    line.pane = 2;
    chart::LayerItem fill;
    fill.id = "fill";
    fill.pane = 0;
    fill.config = QJsonObject{{"fill", QJsonObject{{"centre", QJsonObject{{"item", "line"}}}}}};
    ind.items = {line, fill};
    chart::LayerState vol;
    vol.id = "volume";
    vol.kind = chart::LayerKind::Volume;
    vol.z = 1;
    const auto flat = ui::flatten_layers({vol, ind});
    REQUIRE(flat.size() == 3);
    CHECK(flat[0].id == "volume");
    CHECK(flat[0].z == 64);
    CHECK(flat[1].id == "line");
    CHECK(flat[1].kind == chart::LayerKind::Indicator);
    CHECK(flat[1].name == "RSI");
    CHECK(flat[1].script == "swa.rsi");
    CHECK(flat[1].pane == 2);
    CHECK(flat[1].z == 3 * 64);
    CHECK(flat[2].z == 3 * 64 + 1);
    CHECK_FALSE(flat[1].visible);
    CHECK(flat[1].opacity == 0.5);
    CHECK(flat[1].locked);
    CHECK(flat[2].items.isEmpty());
    REQUIRE(fill.is_fill());
    CHECK(flat[2].pane == 2);
}

TEST_CASE("a chart's studies are attached under its own ids, on its chart type's data", "[chart][studies]") {
    FeedRig r;
    const auto in = r.add("STUDYT", true);
    // Two charts whose prefixes start alike: neither hears the other's studies.
    ui::ChartStudies a(&r.host, "wl", &r.view);
    chart::ChartView other_view;
    ui::ChartStudies b(&r.host, "wl2", &other_view);
    CHECK(a.uid("x") == "wl:x");
    int a_status = 0, b_status = 0;
    QObject::connect(&a, &ui::ChartStudies::status_changed, [&] { ++a_status; });
    QObject::connect(&b, &ui::ChartStudies::status_changed, [&] { ++b_status; });
    chart::LayerState l;
    l.id = "ind";
    l.kind = chart::LayerKind::Indicator;
    chart::LayerItem it;
    it.id = "ma";
    it.script = "swa.not-built";  // no module: the study fails at once and says why
    it.inputs = QJsonObject{{"length", 5}};
    chart::LayerItem no_script;
    no_script.id = "blank";
    l.items = {it, no_script};
    const QVector<chart::LayerState> layers{l};

    a.attach_all(layers, in, Interval::D1, SessionMode::Extended);
    const auto* st = r.host.study("wl:ma");
    REQUIRE(st);
    CHECK_FALSE(r.host.study("wl:blank"));  // an item without a script is not a study
    CHECK(st->context.instrument.id == in.id);
    CHECK(st->context.interval == Interval::D1);
    CHECK(st->context.session == SessionMode::Regular);  // daily: regular hours
    CHECK(st->context.transform == indicators::Transform::Standard);
    CHECK(st->inputs_json == R"({"length":5})");
    CHECK(a_status == 1);
    CHECK(b_status == 0);
    const auto sv = a.view("ma");
    CHECK(sv.model == &st->model);
    CHECK_FALSE(sv.error.isEmpty());
    CHECK_FALSE(sv.running);
    CHECK_FALSE(a.view("unknown").model);

    // Renko: the study runs on the chart's own bricks.
    auto c = r.view.config();
    c.type = chart::ChartType::Renko;
    r.view.set_config(c);
    a.attach(it, in, Interval::M5, SessionMode::Extended);
    st = r.host.study("wl:ma");
    REQUIRE(st);
    CHECK(st->context.transform == indicators::Transform::Renko);
    CHECK(st->context.transform_param == r.view.renko_box());
    CHECK(st->context.session == SessionMode::Extended);

    // A rebuilt script reattaches only its own items; another script's are left alone.
    const int before = a_status;
    a.reattach(layers, "swa.other", in, Interval::D1, SessionMode::Regular);
    CHECK(a_status == before);
    a.reattach(layers, "swa.not-built", in, Interval::D1, SessionMode::Regular);
    CHECK(a_status == before + 1);

    // No instrument: nothing attached.
    b.attach(it, Instrument{}, Interval::D1, SessionMode::Regular);
    CHECK_FALSE(r.host.study("wl2:ma"));

    // Detached by what was attached, whatever the layers hold now (a setup swapped since).
    CHECK(a.attached("ma"));
    CHECK_FALSE(a.attached("blank"));
    chart::LayerItem extra = it;
    extra.id = "extra";
    a.attach(extra, in, Interval::D1, SessionMode::Regular);
    a.detach("extra");
    CHECK_FALSE(r.host.study("wl:extra"));
    CHECK_FALSE(a.attached("extra"));
    a.attach(extra, in, Interval::D1, SessionMode::Regular);
    a.detach_all();
    CHECK_FALSE(r.host.study("wl:ma"));
    CHECK_FALSE(r.host.study("wl:extra"));
    CHECK_FALSE(a.attached("ma"));
}

TEST_CASE("a chart window names its demand, and a symbol muted in Live symbols releases it", "[chart][feed][live][ui]") {
    FeedRig r;
    const auto in = r.add("WIRET", true);  // synthetic: its badges don't depend on the clock
    const QString key = QString::number(in.id);
    ui::ChartWindow w(r.ctx, "chart-feed-wiring");
    w.set_interval(Interval::M5);
    w.set_instrument(in);
    w.resize(700, 400);
    w.show();
    REQUIRE(wait_until([&] { return w.holds_live_demand(); }, 2000));
    CHECK(r.hub.demand_priority("trade", key) == hub::ChartDemand);
    CHECK(r.hub.demand_users("trade", key) == QStringList{"Chart: WIRET - 5m"});  // the Live symbols panel's name
    auto* v = w.findChild<chart::ChartView*>();
    REQUIRE(v);
    CHECK_FALSE(v->badges().contains("Live off (Live symbols)"));

    // An unchanged demand keeps its subscription: nothing is told to the coordinator.
    int notices = 0;
    r.hub.set_demand_listener([&](const QString& kind, const QString& k, int) { notices += kind == "trade" && k == key; });
    w.set_workspace(nullptr);  // asks for the demand again
    CHECK(notices == 0);
    CHECK(w.holds_live_demand());

    r.hub.publish(hub::LiveMutedTopic{}, QStringList{in.symbol()});
    REQUIRE(wait_until([&] { return !w.holds_live_demand(); }, 2000));
    CHECK_FALSE(w.live_effective());
    CHECK(r.hub.demand_priority("trade", key) == hub::NoDemand);
    CHECK(v->badges().contains("Live off (Live symbols)"));
    r.hub.publish(hub::LiveMutedTopic{}, QStringList{});
    REQUIRE(wait_until([&] { return w.holds_live_demand(); }, 2000));
    CHECK_FALSE(v->badges().contains("Live off (Live symbols)"));
    r.hub.set_demand_listener(nullptr);
}
