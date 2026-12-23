// SPDX-License-Identifier: Apache-2.0
#include "ui/chart_studies.hpp"

#include <QJsonDocument>

#include "indicators/indicators.hpp"

namespace swa::ui {

QVector<chart::LayerState> read_layers(const QJsonArray& a, QVector<chart::Drawing>* drawings) {
    QVector<chart::LayerState> model;
    if (drawings) drawings->clear();
    for (const auto& v : a) {
        const QJsonObject o = v.toObject();
        auto l = chart::LayerState::from_json(o);
        if (l.id.isEmpty()) l.id = chart::new_uid("lyr");
        if (holds_items(l.kind) && !o.contains("items") && (o.contains("script") || o.contains("config"))) {
            // Earlier format: one indicator or trigger per layer. It becomes a layer holding that item
            // (the item keeps the old id, so trigger rules that refer to it still work).
            auto it = chart::LayerItem::from_json(QJsonObject{{"id", l.id},
                                                              {"name", l.name},
                                                              {"icon", l.icon},
                                                              {"pane", o["pane"].toInt()},
                                                              {"script", o["script"]},
                                                              {"inputs", o["inputs"]},
                                                              {"style", o["style"]},
                                                              {"config", o["config"]}});
            l.id = chart::new_uid("lyr");
            l.pane = 0;
            l.style = {};
            l.config = {};  // the item's, not the layer's
            l.items = {it};
        }
        if (drawings && l.kind == chart::LayerKind::Drawings)
            for (const auto& dv : o["drawings"].toArray()) {
                auto d = chart::Drawing::from_json(dv.toObject());
                d.layer = l.id;
                drawings->push_back(d);
            }
        model.push_back(l);
    }
    bool has_chart = false;
    for (const auto& l : model) has_chart |= l.kind == chart::LayerKind::Chart;
    if (!has_chart) {
        chart::LayerState c;
        c.id = "chart";
        c.kind = chart::LayerKind::Chart;
        c.name = "Chart";
        c.icon = "chart";
        model.prepend(c);
    }
    return model;
}

QVector<chart::LayerState> flatten_layers(const QVector<chart::LayerState>& layers) {
    auto pane_of = [&](const QString& item_id) -> std::optional<int> {
        for (const auto& l : layers)
            for (const auto& it : l.items)
                if (it.id == item_id) return it.pane;
        return std::nullopt;
    };
    QVector<chart::LayerState> r;
    for (const auto& l : layers) {
        if (holds_items(l.kind)) {
            for (int k = 0; k < l.items.size(); ++k) {
                const auto& it = l.items[k];
                chart::LayerState e;
                e.id = it.id;
                e.kind = l.kind;
                e.name = it.name;
                e.icon = it.icon;
                e.visible = l.visible && it.visible;
                e.z = l.z * 64 + k;
                e.opacity = l.opacity;
                e.locked = l.locked;
                e.pane = it.pane;
                if (it.is_fill()) {  // a fill lives in its centre line's pane
                    if (const auto c = pane_of(it.config["fill"].toObject()["centre"].toObject()["item"].toString())) e.pane = *c;
                }
                e.style = it.style;
                e.inputs = it.inputs;
                e.script = it.script;
                e.config = it.config;
                r.push_back(e);
            }
        } else {
            chart::LayerState e = l;
            e.items.clear();
            e.z = l.z * 64;
            r.push_back(e);
        }
    }
    return r;
}

ChartStudies::ChartStudies(indicators::IndicatorHost* host, const QString& prefix, const chart::ChartView* view, QObject* parent)
    : QObject(parent), host_(host), prefix_(prefix), view_(view) {
    if (!host_) return;
    const QString mine = prefix_ + ":";
    connect(host_, &indicators::IndicatorHost::outputs_changed, this, [this, mine](const QString& uid) {
        if (uid.startsWith(mine)) Q_EMIT outputs_changed();
    });
    connect(host_, &indicators::IndicatorHost::status_changed, this, [this, mine](const QString& uid) {
        if (uid.startsWith(mine)) Q_EMIT status_changed();
    });
    // Saved input values the script no longer declares are dropped from the item as well.
    connect(host_, &indicators::IndicatorHost::inputs_pruned, this, [this, mine](const QString& uid, const QJsonObject& kept) {
        if (uid.startsWith(mine)) Q_EMIT inputs_pruned(uid.mid(mine.size()), kept);
    });
}

chart::StudyView ChartStudies::view(const QString& item_id) const {
    chart::StudyView sv;
    const auto* s = host_ ? host_->study(uid(item_id)) : nullptr;
    if (!s) return sv;
    sv.model = &s->model;
    sv.desc = s->has_descriptor ? &s->descriptor : nullptr;
    sv.notices = s->notices;
    for (const auto& d : s->model.diagnostics) sv.notices << QString::fromStdString(d.message);
    if (s->suspended) sv.notices << s->suspended_reason;
    sv.error = s->error;
    sv.suspended = s->suspended;
    sv.running = s->state == trading::RunState::Running;
    return sv;
}

void ChartStudies::attach(const chart::LayerItem& it, const Instrument& in, Interval iv, SessionMode session) {
    if (!host_ || it.script.isEmpty() || !in.valid()) return;
    indicators::StudyContext c;
    c.instrument = in;
    c.interval = iv;
    c.session = interval_intraday(iv) ? session : SessionMode::Regular;
    const auto t = view_->config().type;
    if (t == chart::ChartType::Renko) {
        c.transform = indicators::Transform::Renko;
        c.transform_param = view_->renko_box();
    } else if (t == chart::ChartType::Kagi) {
        c.transform = indicators::Transform::Kagi;
        c.transform_param = view_->config().kagi_pct;
    } else if (t == chart::ChartType::HeikinAshi && view_->config().indicators_on_chart_data) {
        c.transform = indicators::Transform::HeikinAshi;
    }
    host_->attach(uid(it.id), it.script, c, QString::fromUtf8(QJsonDocument(it.inputs).toJson(QJsonDocument::Compact)));
    attached_.insert(it.id);
}

void ChartStudies::attach_all(const QVector<chart::LayerState>& layers, const Instrument& in, Interval iv, SessionMode session) {
    for (const auto& l : layers)
        if (l.kind == chart::LayerKind::Indicator)
            for (const auto& it : l.items) attach(it, in, iv, session);
}

void ChartStudies::detach(const QString& item_id) {
    if (host_) host_->detach(uid(item_id));
    attached_.remove(item_id);
}

void ChartStudies::detach_all() {
    const auto ids = attached_;
    for (const auto& id : ids) detach(id);
}

void ChartStudies::reattach(const QVector<chart::LayerState>& layers, const QString& script_id, const Instrument& in, Interval iv,
                            SessionMode session) {
    for (const auto& l : layers)
        if (l.kind == chart::LayerKind::Indicator)
            for (const auto& it : l.items)
                if (it.script == script_id) attach(it, in, iv, session);
}

}  // namespace swa::ui
