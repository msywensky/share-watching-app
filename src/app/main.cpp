// SPDX-License-Identifier: Apache-2.0
// Share Watching App — composition root. Every service is built once here and passed by
// constructor (no singletons, P11).
#include <QApplication>
#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMessageBox>
#include <QPointer>
#include <QScreen>
#include <QSet>
#include <QStatusBar>
#include <QSysInfo>
#include <QThread>
#include <QSettings>
#include <QTimer>

#include <cmath>
#include <iostream>

#include "app/live.hpp"
#include "app/platform.hpp"
#include "base/base.hpp"
#include "alpaca/alpaca.hpp"
#include "ib/ib.hpp"
#include "demo/demo.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "indicators/indicators.hpp"
#include "market/market.hpp"
#include "market/nasdaq.hpp"
#include "market/registry.hpp"
#include "market/symbology.hpp"
#include "options/options.hpp"
#include "portfolio/portfolio.hpp"
#include "scripting/scripting.hpp"
#include "store/setting_keys.hpp"
#include "store/stores.hpp"
#include "trading/journal.hpp"
#include "trading/order_service.hpp"
#include "trades/trade_history.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_window.hpp"
#include "ui/main_window.hpp"
#include "ui/panels.hpp"
#include "ui/chart_prefs.hpp"
#include "ui/watchlist_details.hpp"

using namespace swa;

int main(int argc, char** argv) {
    QByteArray platform_override;  // logged once logging is set up
#ifdef Q_OS_LINUX
    platform_override = app::linux_platform_override(qgetenv("QT_QPA_PLATFORM"), qgetenv("XDG_SESSION_TYPE"),
                                                     qgetenv("WAYLAND_DISPLAY"), qgetenv("DISPLAY"));
    if (!platform_override.isEmpty()) {
        qputenv("QT_QPA_PLATFORM", platform_override);
        // We are on X11 now. The docking library keys its floating-window kind off XDG_SESSION_TYPE and,
        // seeing "wayland", picks a frameless window with no resize borders. Native frames resize.
        qputenv("XDG_SESSION_TYPE", "x11");
    }
#endif
    QApplication app(argc, argv);
    QApplication::setApplicationName("ShareWatchingApp");
    QApplication::setOrganizationName("ShareWatchingApp");
    QApplication::setApplicationVersion("0.1.0");

    QCommandLineParser cli;
    cli.setApplicationDescription("Share Watching App");
    cli.addHelpOption();
    cli.addVersionOption();
    QCommandLineOption demo_opt("demo", "Run in demo mode (synthetic offline data, no key).");
    QCommandLineOption alpaca_opt("alpaca", "Use Alpaca for stock history and live data (keys from Settings → Brokers or "
                                            "APCA_API_KEY_ID / APCA_API_SECRET_KEY).");
    // Phase 4: the IB connection (status, accounts, heartbeat). IB data, chains and orders come in Phases 5 to 8.
    QCommandLineOption ib_opt("ib", "Use Interactive Brokers (TWS or IB Gateway on this computer) for stock history and live data.");
    QCommandLineOption ib_port_opt("ib-port", "Port of TWS or IB Gateway for this run (default: Settings → Brokers, 7497).", "port");
    QCommandLineOption data_opt("data-dir", "Data directory (default: the per-user app data folder).", "dir");
    QCommandLineOption shot_opt("screenshot", "Save a screenshot of the main window to this PNG after --screenshot-delay ms.", "file");
    QCommandLineOption delay_opt("screenshot-delay", "Delay before the screenshot (ms).", "ms", "8000");
    QCommandLineOption exit_opt("exit-after", "Quit after this many ms.", "ms");
    QCommandLineOption build_opt("build-indicators", "Build and load every indicator script through the user pipeline, then exit.");
    QCommandLineOption symbol_opt("symbol", "Open this symbol in the active window.", "symbol");
    QCommandLineOption interval_opt("interval", "Interval for --symbol.", "interval");
    QCommandLineOption layout_opt("layout", "Apply a layout preset (1, 2x2, 2x4, ...).", "preset");
    QCommandLineOption ind_opt("indicators", "Comma-separated indicator ids to add to the active window.", "ids");
    QCommandLineOption fresh_opt("fresh-workspace", "Ignore the saved workspace.");
    QCommandLineOption chain_opt("option-chain", "Open the Option Chain window (placed as Settings → Charts says).");
    QCommandLineOption watch_chart_opt("watchlist-chart", "Switch on the chart below the watchlist's table, as its Details button does (saved with the workspace).");
    QCommandLineOption watch_analysis_opt("watchlist-analysis", "Open the area below the watchlist's table on its Analysis tab (in progress: only this option shows the tab).");
    QCommandLineOption prebuilt_opt("prebuilt-indicators",
                                    "Do not use a C++ toolchain: built-in indicators load the modules shipped with the app "
                                    "(as on a PC without a compiler); user scripts are not built.");
    QCommandLineOption type_opt("chart-type", "Chart type key for the active window (candles, heikin_ashi, renko, ...).", "type");
    QCommandLineOption history_opt("trade-history", "Start on the Trade history view instead of the charts.");
    QCommandLineOption demo_history_opt("demo-trade-history",
                                        "With --demo: the trade history shows about three years of synthetic fills (never stored) "
                                        "instead of the journal's.");
    cli.addOptions({demo_opt, alpaca_opt, ib_opt, ib_port_opt, data_opt, shot_opt, delay_opt, exit_opt, build_opt, symbol_opt, interval_opt,
                    layout_opt, ind_opt, fresh_opt, type_opt, prebuilt_opt, chain_opt, watch_chart_opt, watch_analysis_opt, history_opt,
                    demo_history_opt});
    cli.process(app);
    if (cli.isSet(demo_history_opt) && !cli.isSet(demo_opt)) {
        std::cerr << "--demo-trade-history needs --demo: synthetic fills are shown only in demo mode." << std::endl;
        return 2;
    }

    base::Paths::init(cli.value(data_opt));
    base::init_logging(base::Paths::logs_dir());
    qInfo() << "Share Watching App starting; data dir" << base::Paths::data_dir() << "resources" << base::Paths::resources_dir();
    qInfo().noquote() << "Log file" << base::log_file_path() << "| program" << QCoreApplication::applicationFilePath();
    qInfo().noquote() << "System:" << QSysInfo::prettyProductName() << QSysInfo::currentCpuArchitecture() << "| Qt" << qVersion()
                      << "| arguments" << QCoreApplication::arguments().mid(1).join(' ');
    if (!platform_override.isEmpty())
        qInfo().noquote() << "Wayland session: running through XWayland (" + QString::fromLatin1(platform_override) +
                                 ") so floating windows work. Set QT_QPA_PLATFORM=wayland to use Wayland itself.";
    else
        qInfo().noquote() << "Qt platform:" << QGuiApplication::platformName();
    int ib_port = 0;  // --ib-port, checked here so a typo fails instead of silently using the settings' port
    if (cli.isSet(ib_port_opt)) {
        bool ok = false;
        ib_port = cli.value(ib_port_opt).toInt(&ok);
        if (!ok || ib_port < 1 || ib_port > 65535) {
            const QString msg = QString("--ib-port: \"%1\" is not a port (1 to 65535).").arg(cli.value(ib_port_opt));
            qCritical().noquote() << msg;
            QMessageBox::critical(nullptr, "Share Watching App", msg);
            return 2;
        }
    }
    if (!QFileInfo::exists(base::Paths::tzdata_dir() + "/America/New_York")) {
        const QString msg = "The app's resources are missing. Expected the time-zone database at\n" + base::Paths::tzdata_dir() +
                            "\n\nCopy the whole bin folder, including its share and sdk subfolders.";
        qCritical().noquote() << msg;
        QMessageBox::critical(nullptr, "Share Watching App", msg);
        return 2;
    }

    QString err;
    auto user = store::UserStore::open(base::Paths::data_dir() + "/" + store::kUserDbFile, &err);
    if (!user) {
        QMessageBox::critical(nullptr, "Share Watching App", QString("Cannot open %1: ").arg(store::kUserDbFile) + err);
        return 2;
    }
    // Providers come from the broker registry (docs/ib-alpaca-trading-plan.md, "Adding a broker
    // later"): Settings → Brokers "Use for" picks one per feature; the default is IB when configured
    // (Phase 4), otherwise Alpaca when its keys are set, otherwise the synthetic demo.
    market::BrokerRegistry registry;
    registry.add(demo::registry_entry());
    registry.add(alpaca::registry_entry());
    registry.add(ib::registry_entry());
    QString history_id = registry.selected(market::History, *user);
    QString live_id = registry.selected(market::Live, *user);
    QString forced_note;
    if (cli.isSet(demo_opt)) {
        history_id = live_id = "demo";
    } else if (cli.isSet(ib_opt)) {
        history_id = live_id = ib::kId;  // for this run, whatever "Connect at start" says
    } else if (cli.isSet(alpaca_opt)) {
        if (registry.configured("alpaca", *user)) {
            history_id = live_id = "alpaca";
        } else {
            forced_note = "--alpaca: no Alpaca API key (Settings → Brokers, or APCA_API_KEY_ID / APCA_API_SECRET_KEY); starting in demo mode";
            qWarning().noquote() << forced_note;
            history_id = live_id = "demo";
        }
    }
    // A provider that isn't configured can't serve anything: fall back to the demo.
    for (QString* id : {&history_id, &live_id})
        if (!registry.configured(*id, *user) && !(*id == ib::kId && cli.isSet(ib_opt))) *id = "demo";
    const bool demo = history_id == "demo";
    qInfo().noquote() << "Providers: history" << history_id << "| live" << live_id << (demo ? "(DEMO: synthetic data)" : "");
    // One market cache per history provider: data from two providers never mixes in one file. The
    // legacy files (user.db, market.db, market-demo.db) are left untouched.
    const auto* history_entry = registry.entry(history_id);
    const QString market_file = history_entry && !history_entry->market_db_file.isEmpty() ? history_entry->market_db_file
                                                                                          : QString(store::kDemoMarketDbFile);
    auto market_db = store::MarketStore::open(base::Paths::data_dir() + "/" + market_file, &err);
    if (!market_db) {
        QMessageBox::critical(nullptr, "Share Watching App", "Cannot open the market cache: " + err);
        return 2;
    }

    hub::DataHub hub;
    market::MarketCalendar calendar(*market_db, base::Paths::tzdata_dir());
    market::InstrumentMaster master(*market_db);
    // Options stored before the shared root rule (0016 C2) under a stock their root doesn't name (DEMO1's under "DEMO").
    if (const int n = master.repair_option_underlyings())
        qInfo().noquote() << "Instrument master: re-pointed" << n << "options at the underlying their root names";
    history::HistoryService history(*market_db, calendar, master, hub);
    history::LiveBarBuilder live_bars(hub, *market_db);
    history::QuoteService quotes(hub, calendar);
    live_bars.set_series([&history](InstrumentId id) { return history.live_series(id); });
    history::LocalApi local_api(*market_db, calendar, master);
    // Providers --------------------------------------------------------------------------
    market::BrokerContext broker_ctx{&hub, &calendar, user.get(), &app, market_db.get()};
    std::map<QString, std::unique_ptr<market::BrokerInstance>> instances;
    auto instance = [&](const QString& id) -> market::BrokerInstance* {
        auto it = instances.find(id);
        if (it != instances.end()) return it->second.get();
        const auto* e = registry.entry(id);
        if (!e || !e->create) return nullptr;
        auto settings = registry.settings(id, *user);
        if (id == ib::kId && ib_port > 0) settings.values["port"] = ib_port;
        auto inst = e->create(settings, broker_ctx);
        auto* raw = inst.get();
        instances.emplace(id, std::move(inst));
        for (const auto& in : raw->builtin_instruments()) master.ensure(in);
        raw->start();
        return raw;
    };
    // IB: --ib, or "Connect at start" in Settings → Brokers. Until Phase 5 it provides no data, only the connection.
    if (cli.isSet(ib_opt) || (registry.configured(ib::kId, *user) && registry.settings(ib::kId, *user).value("auto_connect").toBool()))
        instance(ib::kId);
    market::BrokerInstance* history_inst = instance(history_id);
    market::BrokerInstance* live_inst = instance(live_id);
    history.set_provider(history_inst ? history_inst->history() : nullptr);
    // Symbols: the demo lists its own; real providers use the Nasdaq Trader symbol directory, with the
    // provider's asset list as the fallback.
    std::unique_ptr<market::NasdaqSymbolSource> nasdaq;
    if (history_inst && history_inst->symbols()) {
        master.set_symbol_provider(history_inst->symbols());
    } else {
        nasdaq = std::make_unique<market::NasdaqSymbolSource>(std::make_unique<market::QtHttpTransport>(&app));
        if (history_inst) nasdaq->set_fallback([history_inst](auto done) { history_inst->fetch_symbols(done); });
        master.set_symbol_provider(nasdaq.get());
    }
    app::LiveCoordinator live(hub, master, live_bars, live_inst ? live_inst->live() : nullptr);
    live.set_quotes(&quotes);
    // The option chain (Phases 3 and 6): Settings → Brokers "Use for: option chain", or the provider --demo, --alpaca
    // or --ib forces; the demo chain in demo mode. Its contracts are stored in this run's market cache, keyed by
    // provider, and its rows stream through the live provider like any other symbol (OCC codes for every provider).
    const bool forced_provider = cli.isSet(demo_opt) || cli.isSet(alpaca_opt) || cli.isSet(ib_opt);
    auto chain_choice = [&]() -> QString {
        if (forced_provider || demo) return history_id;
        const QString next = registry.selected(market::OptionChain, *user);
        return registry.configured(next, *user) ? next : history_id;
    };
    options::OptionChainService chain(hub, master, calendar);
    QString chain_id = chain_choice();
    market::BrokerInstance* chain_inst = instance(chain_id);
    if (!chain_inst || !chain_inst->chain()) {
        chain_inst = history_inst;
        chain_id = history_inst && history_inst->chain() ? history_id : QString();
    }
    chain.set_provider(chain_inst ? chain_inst->chain() : nullptr);
    qInfo().noquote() << "Option chain provider:" << (chain_id.isEmpty() ? QString("none") : chain_id);
    hub.publish(hub::OptionModelTopic{}, hub::OptionModel{ui::load_chart_prefs(*user).risk_free_rate_pct / 100.0});
    // The symbol master and the observed trading calendar: shortly after start-up, then daily.
    auto daily_refresh = [&master, &calendar, &history, history_inst, history_id] {
        master.refresh_master();
        if (!history_inst || history_id == "demo") return;
        const QDate today = QDate::currentDate();
        history_inst->fetch_calendar(today.addDays(-7), today.addDays(120), [&calendar, &history, history_id](QVector<store::CalendarDay> days) {
            QMetaObject::invokeMethod(&history, [&calendar, &history, history_id, days] {
                if (days.isEmpty()) return;
                if (calendar.apply_overrides(history_id, days) > 0) history.reload_all();
            });
        });
    };
    QTimer::singleShot(5000, &app, daily_refresh);
    auto* daily_timer = new QTimer(&app);
    daily_timer->setInterval(24 * 3600 * 1000);
    QObject::connect(daily_timer, &QTimer::timeout, &app, daily_refresh);
    daily_timer->start();
    // Changing the live or the chain provider takes effect at once (a new generation; stale payloads are dropped);
    // changing the history provider needs a restart (each has its own market cache).
    QSet<QString> account_ids;  // instances whose broker account feeds the portfolio: kept while the app runs
    auto release = [&](const QString& old) {  // an instance no feature uses any more
        if (old == history_id || old == live_id || old == chain_id || account_ids.contains(old)) return;
        if (auto it = instances.find(old); it != instances.end()) {
            it->second->stop();
            instances.erase(it);
        }
    };
    auto apply_live = [&]() -> QString {
        QString next = registry.selected(market::Live, *user);
        if (!registry.configured(next, *user)) next = "demo";
        if (forced_provider || next == live_id) return {};
        auto* inst = instance(next);
        if (!inst || !inst->live()) return {};
        live.set_provider(inst->live());
        const QString old = live_id;
        live_id = next;
        release(old);
        qInfo().noquote() << "Live provider switched to" << next;
        return "Live data now comes from " + registry.entry(next)->name + ".";
    };
    auto apply_chain = [&]() -> QString {
        const QString next = chain_choice();
        if (next == chain_id) return {};
        auto* inst = instance(next);
        if (!inst || !inst->chain()) {
            release(next);
            return {};
        }
        chain.set_provider(inst->chain());
        const QString old = chain_id;
        chain_id = next;
        release(old);
        qInfo().noquote() << "Option chain provider switched to" << next;
        return "The option chain now comes from " + registry.entry(next)->name + ".";
    };
    auto apply_brokers = [&]() -> QString {
        QStringList notes;
        for (const QString& n : {apply_live(), apply_chain()})
            if (!n.isEmpty()) notes << n;
        return notes.join(" ");
    };
    // The broker portfolio (Phase 7): the account of every running instance that has one (IB, when "Connect at start"
    // is on or with --ib). Positions are marked live from the stream while the Portfolio panel is shown.
    portfolio::BrokerPortfolioService broker_portfolio(hub, master);
    broker_portfolio.set_quotes(&quotes);
    broker_portfolio.set_freshness_ms(store::get_setting(*user, store::keys::portfolio_mark_freshness_s) * 1000);
    {
        QStringList hints;
        for (const auto& e : registry.entries())
            if (e.provides(market::Account) && !e.connect_hint.isEmpty()) hints << e.connect_hint;
        broker_portfolio.set_connect_hints(hints);
    }
    market::IBrokerAccount* broker_account = nullptr;
    for (auto& [id, inst] : instances)
        if (auto* a = inst->account()) {
            broker_portfolio.add_account(a);
            account_ids.insert(id);
            if (!broker_account) broker_account = a;
        }
    // Trading (Phase 8): orders go to the router of the broker that owns the account; the journal is written before
    // anything is sent. Live trading needs the owner's sign-off in trading.ini in the data folder, which the app
    // only reads.
    orders::OrderJournal order_journal(*user);
    orders::OrderService orders(hub, order_journal, user.get());
    // The portfolio's executions are the order service's (one copy). Its list changes when an execution does, not with
    // every order status (a reconcile republishes them all).
    broker_portfolio.set_executions_source([&orders](const QString& broker) { return orders.executions_of(broker); });
    QObject::connect(&orders, &orders::OrderService::executions_changed, &broker_portfolio,
                     &portfolio::BrokerPortfolioService::executions_changed);
    {
        orders::OrderService::Env env;
        env.regular_session = [&calendar](const Instrument& in, Millis t) { return calendar.is_open(in.exchange, t, SessionMode::Regular); };
        env.current_instrument = [&master](const Instrument& stored) { return master.resolve(stored.code); };
        // The underlying of an outside order's option fill (0016, C1), from lookups only, so a fill never creates an
        // instrument: the stored contract's underlying, else the stock its OCC root names by the shared rule
        // (symbology::root_underlying, C2). An app order's contract names its underlying already.
        env.underlying_of = [&market_db](const QString& symbol) -> InstrumentId {
            if (const auto in = market_db->find(symbol); in && in->is_option() && in->underlying) return in->underlying;
            const auto occ = market::symbology::parse_occ(symbol);
            if (!occ) return 0;
            const auto stock = [&market_db](const QString& code) -> InstrumentId {
                const auto u = code.isEmpty() ? std::nullopt : market_db->find(code);
                return u && !u->is_option() ? u->id : 0;
            };
            return stock(market::symbology::root_underlying(occ->root, [&stock](const QString& c) { return stock(c) != 0; }));
        };
        orders.set_env(env);
        QSettings signoff(base::Paths::data_dir() + "/trading.ini", QSettings::IniFormat);
        orders.set_live_signed_off(signoff.value("trading/live_signed_off", false).toBool());
        orders.set_freshness_ms(store::get_setting(*user, store::keys::portfolio_mark_freshness_s) * 1000);
        for (auto& [id, inst] : instances)
            if (auto* r = inst->router()) {
                orders.add_router(r);
                account_ids.insert(id);  // kept while the app runs, like the portfolio's accounts
            }
        qInfo().noquote() << "Order routers:" << (orders.has_router() ? "yes" : "none") << "· live trading"
                          << (orders.live_signed_off() ? "signed off" : "not signed off");
    }
    // The trade history (docs/trade-history-plan.md, decision 0015): the journal's fills paired into trades, read only while
    // its page is shown. Everything it needs from outside the journal comes through trades::Env.
    trades::Env history_env;
    history_env.trading_date = [&calendar](Millis t) { return calendar.trading_date("US", t); };
    history_env.ny_time = [&calendar](const QDate& d, int minute) -> Millis {
        const auto z = calendar.zone("America/New_York");
        const qint64 local = (d.toJulianDay() - 2440588) * 86400000LL + qint64(minute) * 60000;  // days since 1970-01-01
        return z ? z->local_to_utc(local) : local + 5 * 3600000LL;
    };
    // The master's own rows only (no lookup creates an instrument): a stock or ETF it knows, and an option's underlying.
    history_env.instrument = [&market_db](const QString& symbol) -> std::optional<trades::InstrumentInfo> {
        auto in = market_db->find(symbol);
        if (!in) return std::nullopt;
        trades::InstrumentInfo info{in->kind, in->multiplier, {}};
        if (in->is_option() && in->underlying)
            if (auto u = market_db->instrument(in->underlying)) info.underlying = u->code;
        return info;
    };
    history_env.paper_of = [&orders](const QString& broker, const QString& account) { return orders.paper_of(broker, account); };
    // The fee estimates (D6): Settings → Trading's rates for brokers that don't report commissions.
    history_env.fee_rate = [&user](const QString& broker) {
        return trades::FeeRate{trades::parse_fee_rate(user->setting(trades::fee_setting_key(broker, false)).toString()),
                               trades::parse_fee_rate(user->setting(trades::fee_setting_key(broker, true)).toString())};
    };
    // Where a paper account's history starts (D18): the page's Clear history writes it. The synthetic fills have none.
    if (!cli.isSet(demo_history_opt))
        history_env.history_start = [&user](const QString& broker, const QString& account) {
            return trades::parse_history_start(user->setting(trades::history_start_key(broker, account)).toString());
        };
    // Whether a broker reports commissions: its router when it has one this run, else its registry entry (the journal holds
    // earlier runs' fills of brokers that aren't connected now).
    history_env.reports_commission = [&orders, &registry](const QString& broker) {
        if (auto* r = orders.router(broker)) return r->capabilities().reports_commission;
        if (const auto* e = registry.entry(broker)) return e->reports_commission;
        return true;  // an unknown broker: its fees show as pending rather than as estimated from nothing
    };
    history_env.is_demo = [&registry](const QString& broker) {
        const auto* e = registry.entry(broker);
        return e && e->synthetic;
    };
    history_env.holiday = [](const QDate& d) { return market::UsCalendar::holiday(d); };
    history_env.early_close = [](const QDate& d) { return market::UsCalendar::early_close(d); };
    // The history cache's close, never a fetch: the daily bar, else the last regular-session minute of the day.
    history_env.close_on = [&market_db, &calendar](const QString& symbol, const QDate& date) -> std::optional<double> {
        auto in = market_db->find(symbol);
        if (!in) return std::nullopt;
        const Millis open = calendar.daily_bar_time("US", date);
        const int close_min = market::UsCalendar::early_close(date).value_or(market::UsCalendar::kClose);
        const Millis close = open + qint64(close_min - market::UsCalendar::kOpen) * 60000;
        std::optional<double> minute;
        for (const auto& [id, spec] : market_db->series_of(in->id)) {
            if (spec.price_basis != "trades") continue;
            if (spec.interval == SourceInterval::D1) {
                const auto bars = market_db->read_bars(id, open, open + 1, 1);
                if (!bars.isEmpty() && bars[0].t == open && !is_placeholder(bars[0]) && !is_provisional(bars[0])) return bars[0].c;
            } else if (spec.interval == SourceInterval::M1 && !minute) {
                const auto bars = market_db->read_bars(id, close - 60000, close, 1);
                if (!bars.isEmpty() && !is_placeholder(bars[0]) && bars[0].t_end == close) minute = bars[0].c;
            }
        }
        return minute;
    };
    history_env.now = [] { return now_ms(); };
    std::unique_ptr<trades::FillSource> fill_source;
    if (cli.isSet(demo_history_opt)) {
        // The demo's own prices for the fixed fills on DEMO1 and DEMO2, so their chart markers sit on the bars (0016).
        trades::SyntheticFillSource::PriceAt price;
        if (auto* dm = dynamic_cast<demo::DemoMarket*>(history_inst ? history_inst->history() : nullptr))
            price = [dm](const QString& symbol, Millis t) -> std::optional<double> {
                const double p = dm->price_at(symbol, t);
                if (!std::isfinite(p) || p <= 0) return std::nullopt;
                return p;
            };
        fill_source = std::make_unique<trades::SyntheticFillSource>(history_env, 20261213, std::move(price));
    }
    else fill_source = std::make_unique<trades::JournalFillSource>(order_journal);
    trades::TradeHistoryService trade_history(std::move(fill_source), history_env, &hub);
    trade_history.set_include_demo(demo);
    QObject::connect(&orders, &orders::OrderService::executions_changed, &trade_history,
                     &trades::TradeHistoryService::on_executions_changed);
    // A symbol the master didn't know yet (a fresh cache before the symbol lists load) may be a stock now (D15).
    QObject::connect(&master, &market::InstrumentMaster::master_updated, &trade_history,
                     &trades::TradeHistoryService::on_instruments_changed);
    if (trade_history.synthetic()) qInfo().noquote() << "Trade history: synthetic fills (--demo-trade-history), not the journal's";

    // Settings → Trading switches reach the accounts: an account's refresh runs only while its trading is on. An account's
    // number is known after its first read, and every read publishes its positions, so the switches are applied on each
    // publish as well as when they change.
    auto apply_trading_switches = [&orders, &instances] {
        for (auto& [id, inst] : instances)
            if (auto* a = inst->account()) a->set_trading_enabled(orders.account_enabled(id, a->account_number()));
    };
    QObject::connect(&orders, &orders::OrderService::accounts_changed, apply_trading_switches);
    std::vector<hub::Subscription> switch_subs;
    for (auto& [id, inst] : instances)
        if (inst->account())
            switch_subs.push_back(hub.subscribe_direct(market::PositionsTopic{id}, [apply_trading_switches](const market::PositionList&) {
                apply_trading_switches();
            }));
    apply_trading_switches();
    qInfo().noquote() << "Broker accounts:"<< (account_ids.isEmpty() ? QString("none") : QStringList(account_ids.begin(), account_ids.end()).join(", "));
    // Symbols switched off in the Live symbols panel are remembered between sessions.
    hub.publish(hub::LiveMutedTopic{}, store::get_setting(*user, store::keys::live_muted));
    auto muted_saver = hub.subscribe(hub::LiveMutedTopic{}, &app, [&user](const QStringList& names) {
        store::set_setting(*user, store::keys::live_muted, names);
    });

    // Indicators: built-ins and user scripts share one pipeline (design decision 0001) -----
    indicators::IndicatorHost host(history, master, calendar, base::Paths::tzdata_dir());
    scripting::ScriptRegistry scripts(base::Paths::builtin_indicators_dir(), base::Paths::scripts_dir(), *user, base::Paths::templates_dir());
    scripting::BuildService builds(base::Paths::sdk_dir(), base::Paths::builds_dir());
    if (!cli.isSet(prebuilt_opt))
        builds.set_toolchain(scripting::ToolchainLocator::detect(store::get_setting(*user, store::keys::tool_cmake),
                                                                 store::get_setting(*user, store::keys::tool_ninja),
                                                                 store::get_setting(*user, store::keys::tool_cxx)));
    builds.set_parallel(std::max(2, QThread::idealThreadCount() / 2));
    builds.set_prebuilt_dir(base::Paths::prebuilt_plugins_dir());
    scripting::PluginManager plugins(*user, base::Paths::plugin_cache_dir(), {base::Paths::scripts_dir(), base::Paths::builds_dir()});
    // Modules shipped next to the executable are as trusted as the executable itself.
    plugins.set_app_modules_dir(base::Paths::prebuilt_plugins_dir());
    host.set_module_lookup([&plugins](const QString& id) { return plugins.module(id); });
    qInfo().noquote() << "Indicator toolchain:" << builds.toolchain().describe() << "SDK:" << base::Paths::sdk_dir();

    // Cache retention (design §6.3): 1-minute bars are kept 400 days and 5-minute bars 3 years
    // (settings retention_1m_days / retention_5m_days); hourly and daily bars are kept. Pruned ranges
    // lose their coverage too, so they are fetched again if a chart needs them. Runs 30 s after
    // start-up and then daily.
    auto prune_cache = [&market_db, &user] {
        const qint64 now = QDateTime::currentMSecsSinceEpoch(), day = 86400000LL;
        const int m1 = store::get_setting(*user, store::keys::retention_1m_days);
        const int m5 = store::get_setting(*user, store::keys::retention_5m_days);
        market_db->prune(SourceInterval::M1, now - m1 * day);
        market_db->prune(SourceInterval::M5, now - m5 * day);
        qInfo().noquote() << "Cache retention applied: 1-minute bars older than" << m1 << "days and 5-minute bars older than" << m5
                          << "days removed";
    };
    QTimer::singleShot(30000, &app, prune_cache);
    auto* daily_prune = new QTimer(&app);
    daily_prune->setInterval(24 * 3600 * 1000);
    QObject::connect(daily_prune, &QTimer::timeout, &app, prune_cache);
    daily_prune->start();

    ui::AppContext ctx;
    ctx.hub = &hub;
    ctx.market = market_db.get();
    ctx.user = user.get();
    ctx.calendar = &calendar;
    ctx.master = &master;
    ctx.history = &history;
    ctx.quotes = &quotes;
    ctx.local_api = &local_api;
    ctx.indicators = &host;
    ctx.scripts = &scripts;
    ctx.builds = &builds;
    ctx.plugins = &plugins;
    ctx.demo = demo;
    ctx.brokers = &registry;
    ctx.history_provider = history_id;
    ctx.live_provider = live_id;
    ctx.chain = &chain;
    ctx.chain_provider = chain_id;
    ctx.broker_account = broker_account;
    ctx.portfolio = &broker_portfolio;
    ctx.orders = &orders;
    ctx.trade_history = &trade_history;
    ctx.option_capacity = [&instances, &live_id]() -> int {
        auto it = instances.find(live_id);
        if (it == instances.end() || !it->second->live()) return -1;
        const auto pools = it->second->live()->pools();
        for (const auto& p : pools)
            if (p.id == "option_quotes") return p.capacity;
        for (const auto& p : pools)
            if (p.id == "lines") return p.capacity;  // IB: options share the market data lines with stocks
        return -1;  // no limit (the demo): unlimited for marking
    };
    ctx.data_source = demo ? QString("Demo (synthetic)")
                           : registry.entry(history_id)->name + (history_inst && !history_inst->feed().isEmpty() ? " · " + history_inst->feed() : QString());
    ctx.brokers_changed = [&apply_brokers, &ctx, &live_id, &chain_id] {
        const QString msg = apply_brokers();
        ctx.live_provider = live_id;
        ctx.chain_provider = chain_id;
        return msg;
    };
    ctx.rebuild_script = [&scripts, &builds](const QString& id) {
        if (auto s = scripts.find(id)) builds.build(*s);
    };

    const bool headless_build = cli.isSet(build_opt);
    int build_failures = 0;
    int builds_pending = 0;
    QElapsedTimer build_clock;
    build_clock.start();
    std::unique_ptr<ui::MainWindow> win;
    QObject::connect(&builds, &scripting::BuildService::finished, &app, [&](const scripting::BuildResult& r) {
        if (r.ok) {
            QString e;
            if (!plugins.load(r.script_id, r.module_path, &e)) {
                qWarning().noquote() << "load failed for" << r.script_id << e;
                ++build_failures;
                if (win && e.contains("Smart App Control")) {
                    static bool shown = false;
                    if (!shown) {
                        shown = true;
                        QTimer::singleShot(0, win.get(), [&win, e] {
                            QMessageBox::warning(win.get(), "Indicator module blocked by Windows",
                                                 "Windows Smart App Control refused to load an indicator module that was just built "
                                                 "on this PC (unsigned native code).\n\n" + e +
                                                 "\n\nLayers using it show an error until it can load. Indicators > Rebuild all "
                                                 "produces new files that Windows evaluates again.");
                        });
                    }
                }
            }  // chart windows re-attach their layers on PluginManager::loaded_module
            qInfo().noquote() << QString("indicator %1 %2 in %3 ms -> %4").arg(r.script_id, r.cached ? "cached" : "built").arg(r.millis).arg(r.module_path);
        } else {
            ++build_failures;
            qWarning().noquote() << "indicator build failed:" << r.script_id;
            for (const auto& p : r.problems) qWarning().noquote() << "  " << p.file << p.line << p.message;
            if (headless_build) std::cerr << r.log.toStdString() << std::endl;
        }
        if (win)
            win->set_build_status(builds.pending() ? QString("Building indicators… (%1 left)").arg(builds.pending())
                                  : build_failures ? QString("Indicators: %1 loaded, %2 failed (see log)").arg(plugins.loaded().size()).arg(build_failures)
                                                   : QString("Indicators ready (%1 loaded)").arg(plugins.loaded().size()));
        if (headless_build && --builds_pending == 0) {
            std::cout << "indicator pipeline: " << scripts.scripts().size() << " scripts, " << build_failures << " failure(s), "
                      << build_clock.elapsed() << " ms; loaded: " << plugins.loaded().join(", ").toStdString() << std::endl;
            QTimer::singleShot(0, &app, [&] { app.exit(build_failures ? 1 : 0); });
        }
    });
    for (const auto& s : scripts.scripts()) {
        ++builds_pending;
        builds.build(s);
    }
    if (headless_build) {
        if (builds_pending == 0) {
            std::cerr << "no indicator scripts found in " << base::Paths::builtin_indicators_dir().toStdString() << std::endl;
            return 1;
        }
        return app.exec();
    }

    win = std::make_unique<ui::MainWindow>(ctx);
    ctx.open_script = [&win](const QString& id) { win->open_script(id); };
    win->set_build_status(builds.pending() ? "Building indicators…" : "Indicators ready");
    if (cli.isSet(fresh_opt)) win->restore_workspace("__none__");
    else win->restore_workspace();
    if (cli.isSet(layout_opt)) win->apply_layout_preset(cli.value(layout_opt));
    if (cli.isSet(symbol_opt)) {
        auto* w = win->active_window();
        if (!w) w = win->new_chart_window();
        if (w) {
            if (auto in = master.resolve(cli.value(symbol_opt))) w->set_instrument(*in);
            if (cli.isSet(interval_opt))
                if (auto iv = interval_from(cli.value(interval_opt))) w->set_interval(*iv);
        }
    }
    if (cli.isSet(chain_opt)) win->open_option_chain();
    if (cli.isSet(watch_analysis_opt)) {
        win->watchlist()->details()->set_analysis_available(true);
        win->watchlist()->details()->set_tab(ui::WatchlistDetails::Tab::Analysis);
    }
    if (cli.isSet(watch_chart_opt) || cli.isSet(watch_analysis_opt)) {
        win->show_watchlist();
        win->watchlist()->set_chart_on(true);
    }
    // The screenshot smoke test's start on the Trade history view. Charts restored behind it load when first shown.
    if (cli.isSet(history_opt)) win->show_view(ui::MainWindow::View::TradeHistory);
    if (cli.isSet(type_opt)) {
        if (auto* w = win->active_window()) {
            if (auto t = chart::chart_type_from(cli.value(type_opt))) w->set_chart_type(*t);
        }
    }
    if (cli.isSet(ind_opt)) {
        // Indicators are added once their modules are loaded through the pipeline.
        const QStringList ids = cli.value(ind_opt).split(',', Qt::SkipEmptyParts);
        auto pending = std::make_shared<QStringList>(ids);
        auto add_ready = [&win, &plugins, pending] {
            for (int i = pending->size() - 1; i >= 0; --i) {
                const QString& id = pending->at(i);  // swa.sma / swa.ema are the MA script (add_indicator maps them)
                if (!plugins.module(id == "swa.sma" || id == "swa.ema" ? QString("swa.ma") : id)) continue;
                if (auto* w = win->active_window()) w->add_indicator(pending->at(i));
                pending->removeAt(i);
            }
        };
        QObject::connect(&plugins, &scripting::PluginManager::loaded_module, win.get(), add_ready);
        add_ready();
    }
    win->show();
    if (!forced_note.isEmpty()) win->statusBar()->showMessage(forced_note, 15000);

    if (cli.isSet(shot_opt)) {
        const QString path = cli.value(shot_opt);
        QTimer::singleShot(cli.value(delay_opt).toInt(), win.get(), [&win, path] {
            const QPixmap pm = win->grab();
            pm.save(path);
            qInfo() << "screenshot saved to" << path;
        });
    }
    if (cli.isSet(exit_opt)) QTimer::singleShot(cli.value(exit_opt).toInt(), &app, &QApplication::quit);
    const int rc = app.exec();
    win.reset();
    return rc;
}
