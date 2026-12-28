// SPDX-License-Identifier: Apache-2.0
#include "indicators/indicators.hpp"

#include <QCoreApplication>
#include <QDebug>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QThread>
#include <QTimer>

#include "history/transforms.hpp"

namespace swa::indicators {

namespace {

trading::Timeframe tf_of(Interval i) {
    switch (i) {
        case Interval::H1:
        case Interval::H2:
        case Interval::H3:
        case Interval::H4: return trading::Timeframe::hours(interval_minutes(i) / 60);
        case Interval::D1: return trading::Timeframe::days(1);
        case Interval::W1: return trading::Timeframe::weeks(1);
        case Interval::MN1: return trading::Timeframe::months(1);
        default: return trading::Timeframe::minutes(interval_minutes(i));
    }
}

std::optional<Interval> interval_of(const trading::Timeframe& tf) {
    for (auto i : all_intervals())
        if (tf_of(i) == tf) return i;
    return std::nullopt;
}

const char* transform_name(Transform t) {
    switch (t) {
        case Transform::HeikinAshi: return "HeikinAshi";
        case Transform::Renko: return "Renko";
        case Transform::Kagi: return "Kagi";
        default: return "Standard";
    }
}

class QtExecutor final : public trading::data::Executor {
public:
    explicit QtExecutor(QObject* ctx) : ctx_(ctx) {}
    void post(std::function<void()> task) override {
        QObject* c = ctx_.data();
        if (!c) return;
        QMetaObject::invokeMethod(c, [task = std::move(task)] { task(); }, Qt::QueuedConnection);
    }

private:
    QPointer<QObject> ctx_;
};

}  // namespace

trading::data::DataContext to_ntf_context(const StudyContext& c) {
    trading::data::DataContext d;
    d.provider_id = "swa.store";
    d.symbol = c.instrument.symbol().toStdString();
    d.timeframe = tf_of(c.interval);
    d.session = c.session == SessionMode::Extended ? trading::data::SessionSelection::Extended : trading::data::SessionSelection::Regular;
    d.adjustment = trading::data::Adjustment::Split;  // bars are split-adjusted (both providers)
    d.transform = transform_name(c.transform);
    if (c.transform_param > 0) d.transform_params["param"] = std::to_string(c.transform_param);
    return d;
}

std::optional<StudyContext> from_ntf_context(const trading::data::DataContext& d, market::InstrumentMaster& master) {
    StudyContext c;
    auto in = master.resolve(QString::fromStdString(d.symbol));
    if (!in) return std::nullopt;
    c.instrument = *in;
    auto iv = interval_of(d.timeframe);
    if (!iv) return std::nullopt;
    c.interval = *iv;
    c.session = d.session == trading::data::SessionSelection::Extended ? SessionMode::Extended : SessionMode::Regular;
    c.transform = d.transform == "HeikinAshi" ? Transform::HeikinAshi
                  : d.transform == "Renko"    ? Transform::Renko
                  : d.transform == "Kagi"     ? Transform::Kagi
                                              : Transform::Standard;
    auto p = d.transform_params.find("param");
    if (p != d.transform_params.end()) c.transform_param = std::stod(p->second);
    return c;
}

// ================================================================ provider
StoreMarketDataProvider::StoreMarketDataProvider(history::HistoryService& history, market::InstrumentMaster& master,
                                                 market::MarketCalendar& cal)
    : history_(history), master_(master), cal_(cal) {}

trading::Result<trading::data::SymbolInfo> StoreMarketDataProvider::symbol_info(const trading::data::DataContext& c) {
    auto ctx = from_ntf_context(c, master_);
    if (!ctx) return trading::Error(trading::ErrorCode::InvalidSymbol, "unknown symbol " + c.symbol, "swa.store");
    return cal_.symbol_info(ctx->instrument);
}

QVector<BarRec> StoreMarketDataProvider::series_for(const StudyContext& c, bool* forming_left_out) {
    auto snap = history_.snapshot(c.key());
    if (!snap) snap = history_.build_now(c.key(), QDateTime::currentMSecsSinceEpoch() - history::default_lookback_days(c.interval) * 86400000LL);
    QVector<BarRec> bars;
    if (!snap) return bars;
    const int n = snap->count();
    // The in-progress live bar is delivered through subscribe(), not as history.
    const int hist = snap->tail.isEmpty() ? n : n - 1;
    if (forming_left_out) *forming_left_out = hist < n;
    bars.reserve(hist);
    for (int i = 0; i < hist; ++i) bars.push_back(snap->at(i));
    switch (c.transform) {
        case Transform::HeikinAshi: return history::heikin_ashi(bars);
        case Transform::Renko: {
            history::RenkoOptions o;
            o.box = c.transform_param;
            return history::renko(bars, o);
        }
        case Transform::Kagi: {
            history::KagiOptions o;
            if (c.transform_param > 0) o.reversal_pct = c.transform_param;
            return history::kagi(bars, o);
        }
        default: return bars;
    }
}

trading::Result<std::vector<trading::data::Bar>> StoreMarketDataProvider::load_bars(const trading::data::DataContext& c,
                                                                                    const trading::data::DataRange&) {
    auto ctx = from_ntf_context(c, master_);
    if (!ctx) return trading::Error(trading::ErrorCode::InvalidSymbol, "unknown symbol " + c.symbol, "swa.store");
    bool forming_left_out = false;
    auto bars = series_for(*ctx, &forming_left_out);
    // History is committed bar by bar; the forming bar is left to the live feed, which opens it: a
    // committed bar could not be updated. It is left out once (series_for may have done so): plot
    // values are matched to chart bars by position, so one bar too few shifts every value left.
    // Forming means its bucket hasn't ended; a recent but finished bar (merely provisional) stays.
    // Bricks are rebuilt and replayed on data changes, never streamed: they keep every brick.
    const bool bricks = ctx->transform == Transform::Renko || ctx->transform == Transform::Kagi;
    if (!bricks && !forming_left_out && !bars.isEmpty() && !is_placeholder(bars.back()) &&
        bars.back().t_end > QDateTime::currentMSecsSinceEpoch())
        bars.removeLast();
    std::vector<trading::data::Bar> out;
    out.reserve(bars.size());
    Millis last = std::numeric_limits<Millis>::min();
    for (auto b : bars) {
        if (bricks) {
            // Bricks/segments are timed at completion; several can complete in one source bar, so
            // identities are made strictly increasing (1 ms apart) to keep one study bar per brick.
            b.t = std::max(b.t_end, last + 1);
            b.t_end = b.t + 1;
        } else if (b.t <= last) {
            continue;  // strictly increasing bar identities
        }
        last = b.t;
        out.push_back(history::HistoryService::to_ntf(b, true));
    }
    return out;
}

trading::Result<trading::SubscriptionId> StoreMarketDataProvider::subscribe(const trading::data::DataContext& c,
                                                                            std::function<void(const trading::data::DataEvent&)> sink) {
    auto ctx = from_ntf_context(c, master_);
    if (!ctx) return trading::Error(trading::ErrorCode::InvalidSymbol, "unknown symbol", "swa.store");
    if (ctx->transform == Transform::Renko || ctx->transform == Transform::Kagi)
        return trading::SubscriptionId(0);  // bricks are rebuilt and replayed on data changes
    std::function<void(const trading::data::DataEvent&)> f = sink;
    if (ctx->transform == Transform::HeikinAshi) {
        // Heikin Ashi live bars continue from the last confirmed HA bar.
        auto hist = series_for(*ctx);
        auto state = std::make_shared<std::pair<double, double>>(hist.isEmpty() ? kNaN : hist.back().o,
                                                                 hist.isEmpty() ? kNaN : hist.back().c);
        f = [sink, state](const trading::data::DataEvent& ev) {
            trading::data::DataEvent e = ev;
            auto& b = e.bar;
            if (!b.vwap.has_value() && !b.missing)  // as history::heikin_ashi: VWAP is of the prices traded
                b.vwap = trading::Value<double>::of((b.high + b.low + b.close) / 3.0);
            const double c = (b.open + b.high + b.low + b.close) / 4.0;
            const double o = std::isfinite(state->first) ? (state->first + state->second) / 2.0 : (b.open + b.close) / 2.0;
            b.high = std::max({b.high, o, c});
            b.low = std::min({b.low, o, c});
            b.open = o;
            b.close = c;
            if (ev.type == trading::data::DataEventType::BarClose) *state = {o, c};
            sink(e);
        };
    }
    const int sid = history_.subscribe_live(ctx->key(), std::move(f));
    std::lock_guard lock(m_);
    const quint64 id = next_++;
    subs_[id] = sid;
    return trading::SubscriptionId(id);
}

void StoreMarketDataProvider::unsubscribe(trading::SubscriptionId id) {
    std::lock_guard lock(m_);
    auto it = subs_.find(id.value());
    if (it == subs_.end()) return;
    history_.unsubscribe_live(*it);
    subs_.erase(it);
}

// ================================================================ host
class IndicatorHost::Observer final : public trading::IEngineObserver {
public:
    explicit Observer(IndicatorHost* h) : h_(h) {}
    void on_descriptor(trading::StudyHandle h, const std::string& json) override {
        if (h_) h_->on_descriptor(h, json);
    }
    void on_output(trading::StudyHandle h, std::uint64_t, std::vector<trading::chart::OutputEvent> events, bool replace_all) override {
        if (h_) h_->on_output(h, std::move(events), replace_all);
    }
    void on_run_status(trading::StudyHandle h, trading::RunState st, const trading::Error* err) override {
        if (h_) h_->on_status(h, st, err ? QString::fromStdString(err->describe()) : QString());
    }
    void on_diagnostic(trading::StudyHandle h, const trading::chart::DiagnosticEvent& d) override {
        if (h_) h_->on_diag(h, d);
    }
    QPointer<IndicatorHost> h_;
};

IndicatorHost::IndicatorHost(history::HistoryService& history, market::InstrumentMaster& master, market::MarketCalendar& cal,
                             QString tzdata_dir, QObject* parent)
    : QObject(parent), history_(history), master_(master), cal_(cal) {
    trading::EngineConfig cfg;
    cfg.execution_mode = trading::ExecutionMode::RealtimeEveryUpdate;
    cfg.history_policy = trading::HistoryPolicy::automatic(500000).value();
    cfg.correction_policy = trading::CorrectionPolicy::ReplayFromAffectedBar;
    cfg.worker_threads = std::max(1, QThread::idealThreadCount() - 1);
    cfg.tzdata_path = tzdata_dir.toStdString();
    auto e = trading::Engine::create(cfg);
    if (!e) qFatal("NTF engine could not start: %s", e.error().describe().c_str());
    engine_ = std::make_unique<trading::Engine>(std::move(e).value());
    provider_ = std::make_shared<StoreMarketDataProvider>(history, master, cal);
    (void)engine_->add_market_data_provider(provider_);
    observer_ = std::make_shared<Observer>(this);
    (void)engine_->set_observer(observer_, std::make_shared<QtExecutor>(this));
    connect(&history_, &history::HistoryService::series_updated, this, &IndicatorHost::on_series);
}

IndicatorHost::~IndicatorHost() {
    observer_->h_ = nullptr;
    if (engine_) (void)engine_->shutdown();
}

QString IndicatorHost::layer_of(trading::StudyHandle h) const { return by_handle_.value(h.id.value()); }

std::optional<trading::chart::StudyDescriptor> IndicatorHost::script_descriptor(const QString& script_id) const {
    if (!lookup_) return std::nullopt;
    auto m = lookup_(script_id);
    if (!m) return std::nullopt;
    auto j = trading::parse_json(m->descriptor_json());
    if (!j) return std::nullopt;
    auto d = trading::chart::StudyDescriptor::from_json(j.value());
    if (!d) return std::nullopt;
    return d.value();
}

void IndicatorHost::attach(const QString& layer, const QString& script_id, const StudyContext& ctx, const QString& inputs_json) {
    auto& s = studies_[layer];
    if (s.handle) {
        by_handle_.remove(s.handle.id.value());
        (void)engine_->destroy_study(s.handle);
        s.handle = {};
    }
    s.layer = layer;
    s.script_id = script_id;
    s.context = ctx;
    s.inputs_json = inputs_json;
    s.error.clear();
    s.notices.clear();
    s.suspended = false;
    start(s);
}

void IndicatorHost::start(LayerStudy& s) {
    const auto desc = script_descriptor(s.script_id);
    if (!desc) {
        s.state = trading::RunState::Failed;
        s.error = "The indicator module '" + s.script_id + "' is not built or not loaded yet";
        Q_EMIT status_changed(s.layer);
        return;
    }
    if (desc->hints.requires_time_axis && (s.context.transform == Transform::Renko || s.context.transform == Transform::Kagi)) {
        s.suspended = true;
        s.suspended_reason = "Suspended: this indicator needs a time-based chart (Renko/Kagi replace the time axis)";
        s.model.clear();
        s.state = trading::RunState::Paused;
        Q_EMIT status_changed(s.layer);
        Q_EMIT outputs_changed(s.layer);
        return;
    }
    if (desc->hints.requires_intraday && !interval_intraday(s.context.interval))
        s.notices << (QString::fromStdString(desc->name) + " needs an intraday interval");
    // Keep inputs that the (possibly rebuilt) script still declares. The rest are dropped and the
    // owner is told, so the saved layer stops carrying them.
    QJsonObject in = QJsonDocument::fromJson(s.inputs_json.toUtf8()).object();
    QJsonObject keep;
    for (auto it = in.begin(); it != in.end(); ++it) {
        const bool known = std::any_of(desc->inputs.begin(), desc->inputs.end(),
                                       [&](const auto& x) { return QString::fromStdString(x.key) == it.key(); });
        if (known) keep[it.key()] = it.value();
    }
    s.inputs_json = QString::fromUtf8(QJsonDocument(keep).toJson(QJsonDocument::Compact));
    if (keep.size() != in.size()) {
        qInfo().noquote() << "indicator" << s.layer << "dropped inputs its script no longer declares";
        const QString layer = s.layer;
        QTimer::singleShot(0, this, [this, layer, keep] { Q_EMIT inputs_pruned(layer, keep); });
    }
    auto module = lookup_(s.script_id);
    trading::StudyConfig cfg;
    cfg.data_context = to_ntf_context(s.context);
    cfg.input_overrides_json = s.inputs_json.toStdString();
    cfg.live = s.context.transform == Transform::Standard || s.context.transform == Transform::HeikinAshi;
    auto h = trading::plugin::create_plugin_study(*engine_, *module, cfg);
    if (!h) {
        s.state = trading::RunState::Failed;
        s.error = QString::fromStdString(h.error().describe());
        Q_EMIT status_changed(s.layer);
        return;
    }
    s.handle = h.value();
    by_handle_[s.handle.id.value()] = s.layer;
    auto snap = history_.snapshot(s.context.key());
    bar_counts_[s.layer] = snap ? snap->bars.size() : 0;
    s.state = trading::RunState::Running;
    (void)engine_->start(s.handle);
    Q_EMIT status_changed(s.layer);
}

void IndicatorHost::detach(const QString& layer) {
    auto it = studies_.find(layer);
    if (it == studies_.end()) return;
    if (it->handle) {
        by_handle_.remove(it->handle.id.value());
        (void)engine_->destroy_study(it->handle);
    }
    studies_.erase(it);
    bar_counts_.remove(layer);
}

void IndicatorHost::replay(const QString& layer) {
    auto it = studies_.find(layer);
    if (it == studies_.end()) return;
    if (!it->handle || it->state == trading::RunState::Failed || it->suspended) {
        attach(layer, it->script_id, it->context, it->inputs_json);
        return;
    }
    auto snap = history_.snapshot(it->context.key());
    bar_counts_[layer] = snap ? snap->bars.size() : 0;
    (void)engine_->replay(it->handle);
}

void IndicatorHost::module_reloaded(const QString& script_id) {
    for (auto it = studies_.begin(); it != studies_.end(); ++it)
        if (it->script_id == script_id) attach(it->layer, it->script_id, it->context, it->inputs_json);
}

const LayerStudy* IndicatorHost::study(const QString& layer) const {
    auto it = studies_.find(layer);
    return it == studies_.end() ? nullptr : &*it;
}

QStringList IndicatorHost::layers_for(InstrumentId id) const {
    QStringList out;
    for (const auto& s : studies_)
        if (s.context.instrument.id == id) out << s.layer;
    return out;
}

void IndicatorHost::on_series(const SeriesKey& key, bool revised) {
    QStringList todo;
    for (const auto& s : studies_) {
        if (!(s.context.key() == key)) continue;
        auto snap = history_.snapshot(key);
        const int n = snap ? snap->bars.size() : 0;
        if (revised || n != bar_counts_.value(s.layer) || s.context.transform == Transform::Renko ||
            s.context.transform == Transform::Kagi)
            todo << s.layer;
    }
    for (const auto& l : todo) replay(l);
}

void IndicatorHost::on_output(trading::StudyHandle h, std::vector<trading::chart::OutputEvent> events, bool replace_all) {
    const QString layer = layer_of(h);
    auto it = studies_.find(layer);
    if (it == studies_.end() || !(it->handle == h)) return;
    if (replace_all) it->model.clear();
    for (const auto& e : events) it->model.apply(e);
    ++it->revision;
    Q_EMIT outputs_changed(layer);
}

void IndicatorHost::on_descriptor(trading::StudyHandle h, const std::string& json) {
    const QString layer = layer_of(h);
    auto it = studies_.find(layer);
    if (it == studies_.end()) return;
    auto j = trading::parse_json(json);
    if (!j) return;
    auto d = trading::chart::StudyDescriptor::from_json(j.value());
    if (!d) return;
    it->descriptor = d.value();
    it->has_descriptor = true;
    Q_EMIT status_changed(layer);
}

void IndicatorHost::on_status(trading::StudyHandle h, trading::RunState st, const QString& err) {
    const QString layer = layer_of(h);
    auto it = studies_.find(layer);
    if (it == studies_.end()) return;
    it->state = st;
    if (!err.isEmpty()) it->error = err;
    Q_EMIT status_changed(layer);
}

void IndicatorHost::on_diag(trading::StudyHandle h, const trading::chart::DiagnosticEvent& d) {
    const QString layer = layer_of(h);
    auto it = studies_.find(layer);
    if (it == studies_.end()) return;
    it->notices << QString::fromStdString(d.message);
    if (it->notices.size() > 50) it->notices.removeFirst();
    Q_EMIT status_changed(layer);
}

}  // namespace swa::indicators
