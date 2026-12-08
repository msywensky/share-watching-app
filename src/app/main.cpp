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
#include <QSysInfo>
#include <QThread>
#include <QTimer>

#include <iostream>

#include "app/live.hpp"
#include "base/base.hpp"
#include "demo/demo.hpp"
#include "history/history.hpp"
#include "hub/hub.hpp"
#include "indicators/indicators.hpp"
#include "market/market.hpp"
#include "scripting/scripting.hpp"
#include "store/stores.hpp"
#include "ui/app_context.hpp"
#include "ui/chart_window.hpp"
#include "ui/main_window.hpp"

using namespace swa;

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName("ShareWatchingApp");
    QApplication::setOrganizationName("ShareWatchingApp");
    QApplication::setApplicationVersion("0.1.0");

    QCommandLineParser cli;
    cli.setApplicationDescription("Share Watching App");
    cli.addHelpOption();
    cli.addVersionOption();
    QCommandLineOption demo_opt("demo", "Run in demo mode (synthetic offline data, no key).");
    // Placeholders: Phase 2 adds the Alpaca data providers, Phase 4 the IB client.
    QCommandLineOption alpaca_opt("alpaca", "Use Alpaca for market data (not available yet).");
    QCommandLineOption ib_opt("ib", "Use Interactive Brokers (not available yet).");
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
    QCommandLineOption prebuilt_opt("prebuilt-indicators",
                                    "Do not use a C++ toolchain: built-in indicators load the modules shipped with the app "
                                    "(as on a PC without a compiler); user scripts are not built.");
    QCommandLineOption type_opt("chart-type", "Chart type key for the active window (candles, heikin_ashi, renko, ...).", "type");
    cli.addOptions({demo_opt, alpaca_opt, ib_opt, data_opt, shot_opt, delay_opt, exit_opt, build_opt, symbol_opt, interval_opt,
                    layout_opt, ind_opt, fresh_opt, type_opt, prebuilt_opt});
    cli.process(app);

    base::Paths::init(cli.value(data_opt));
    base::init_logging(base::Paths::logs_dir());
    qInfo() << "Share Watching App starting; data dir" << base::Paths::data_dir() << "resources" << base::Paths::resources_dir();
    qInfo().noquote() << "Log file" << base::log_file_path() << "| program" << QCoreApplication::applicationFilePath();
    qInfo().noquote() << "System:" << QSysInfo::prettyProductName() << QSysInfo::currentCpuArchitecture() << "| Qt" << qVersion()
                      << "| arguments" << QCoreApplication::arguments().mid(1).join(' ');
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
    // Until Phase 2 (Alpaca) and Phase 4 (IB) there is no market-data provider: the app runs on the
    // synthetic demo market (docs/ib-alpaca-trading-plan.md, Phase 1).
    const bool demo = true;
    if (cli.isSet(alpaca_opt) || cli.isSet(ib_opt))
        qWarning().noquote() << "Alpaca and Interactive Brokers are not available yet; starting in demo mode";
    qInfo().noquote() << "Mode: DEMO (synthetic data)";
    // Demo data lives in its own cache so synthetic bars can never mix with provider data (P5). The
    // legacy files (user.db, market.db, market-demo.db) are left untouched: fresh v1 schemas.
    auto market_db = store::MarketStore::open(base::Paths::data_dir() + "/" + store::kDemoMarketDbFile, &err);
    if (!market_db) {
        QMessageBox::critical(nullptr, "Share Watching App", "Cannot open the market cache: " + err);
        return 2;
    }

    hub::DataHub hub;
    market::MarketCalendar calendar(*market_db, base::Paths::tzdata_dir());
    market::InstrumentMaster master(*market_db);
    history::HistoryService history(*market_db, calendar, master, hub);
    history::LiveBarBuilder live_bars(hub, *market_db);
    history::QuoteService quotes(hub, calendar);
    live_bars.set_series([&history](InstrumentId id) { return history.live_series(id); });
    history::LocalApi local_api(*market_db, calendar, master);
    // Providers --------------------------------------------------------------------------
    std::unique_ptr<demo::DemoMarket> demo_market;
    market::ILiveProvider* live_provider = nullptr;
    {
        demo_market = std::make_unique<demo::DemoMarket>(hub, calendar);
        for (const auto& in : demo_market->instruments()) master.ensure(in);
        history.set_provider(demo_market.get());
        master.set_symbol_provider(demo_market.get());
        live_provider = demo_market.get();
    }
    app::LiveCoordinator live(hub, master, live_bars, live_provider);
    live.set_quotes(&quotes);
    // Symbols switched off in the Live symbols panel are remembered between sessions.
    hub.publish(hub::LiveMutedTopic{}, user->setting("live_muted", QStringList()).toStringList());
    auto muted_saver = hub.subscribe(hub::LiveMutedTopic{}, &app, [&user](const QStringList& names) {
        user->set_setting("live_muted", names);
    });

    // Indicators: built-ins and user scripts share one pipeline (design decision 0001) -----
    indicators::IndicatorHost host(history, master, calendar, base::Paths::tzdata_dir());
    scripting::ScriptRegistry scripts(base::Paths::builtin_indicators_dir(), base::Paths::scripts_dir(), *user, base::Paths::templates_dir());
    scripting::BuildService builds(base::Paths::sdk_dir(), base::Paths::builds_dir());
    if (!cli.isSet(prebuilt_opt))
        builds.set_toolchain(scripting::ToolchainLocator::detect(user->setting("tool_cmake").toString(), user->setting("tool_ninja").toString(),
                                                                 user->setting("tool_cxx").toString()));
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
        const int m1 = std::max(30, user->setting("retention_1m_days", 400).toInt());
        const int m5 = std::max(30, user->setting("retention_5m_days", 1095).toInt());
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
    ctx.data_source = "Demo (synthetic)";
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
