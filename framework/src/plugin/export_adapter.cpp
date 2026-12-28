// SPDX-License-Identifier: Apache-2.0
// Plugin side of the C ABI v1: implements the ntf_plugin_api_v1 table over a StudyRunner.
#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "trading/plugin/export.hpp"

struct ntf_study_handle {
    const ntf_host_api_v1* host{nullptr};
    std::unique_ptr<trading::runtime::StudyRunner> runner;
    std::string err_message, err_component;
    std::string descriptor;
    int stage{0};  // 0 created, 1 described, 2 configured
    std::vector<ntf_chart_point_v1> points;
    std::vector<ntf_price_histogram_row_v1> rows;
    std::vector<ntf_table_cell_v1> cells;
    std::vector<std::string> strings;  // keeps cell strings alive during emit
};

namespace trading::plugin::detail {
namespace {

const ExportInfo* g_info = nullptr;
thread_local std::string t_err_message;
thread_local std::string t_err_component;

ntf_string_view_v1 sv(const std::string& s) {
    ntf_string_view_v1 v{};
    v.struct_size = sizeof(ntf_string_view_v1);
    v.abi_version = NTF_ABI_VERSION_1;
    v.data_utf8 = s.data();
    v.length_bytes = s.size();
    return v;
}

void clear_error(ntf_error_v1* e) {
    if (!e) return;
    std::memset(e, 0, sizeof(*e));
    e->struct_size = sizeof(ntf_error_v1);
    e->abi_version = NTF_ABI_VERSION_1;
}

std::int32_t fail(ntf_error_v1* e, ntf_study_handle* h, std::int32_t code, std::string msg, std::string comp = "plugin") {
    std::string& m = h ? h->err_message : t_err_message;
    std::string& c = h ? h->err_component : t_err_component;
    m = std::move(msg);
    c = std::move(comp);
    if (e) {
        clear_error(e);
        e->code = code;
        e->message = sv(m);
        e->component = sv(c);
    }
    return NTF_STATUS_ERROR;
}

std::int32_t fail(ntf_error_v1* e, ntf_study_handle* h, const Error& err) {
    return fail(e, h, static_cast<std::int32_t>(err.code), err.message, err.component.empty() ? "plugin" : err.component);
}

std::int32_t ok(ntf_error_v1* e) {
    clear_error(e);
    return NTF_STATUS_OK;
}

ntf_chart_point_v1 point(const chart::ChartPoint& p) {
    ntf_chart_point_v1 c{};
    c.struct_size = sizeof c;
    c.abi_version = NTF_ABI_VERSION_1;
    c.x_kind = p.kind == chart::ChartPoint::Kind::BarIndex ? 1u : 2u;
    c.flags = std::isfinite(p.price) ? 1u : 0u;
    c.x_bar_index = p.bar;
    c.x_timestamp_ms = p.time;
    c.y = std::isfinite(p.price) ? p.price : 0.0;
    return c;
}

class AbiSink final : public chart::OutputSink {
public:
    explicit AbiSink(ntf_study_handle* h) : h_(h) {}
    Result<void> emit(const chart::OutputEvent& e) override {
        ntf_output_event_v1 oe{};
        oe.struct_size = sizeof oe;
        oe.abi_version = NTF_ABI_VERSION_1;
        oe.flags = e.flags;
        oe.output_sequence = e.output_sequence;
        oe.frame_revision = e.frame_revision;
        oe.bar_index = e.bar_index;
        h_->points.clear();
        h_->rows.clear();
        h_->cells.clear();
        h_->strings.clear();
        switch (e.type) {
            case chart::OutputType::PlotUpdate: {
                const auto& u = std::get<chart::PlotUpdate>(e.payload);
                oe.event_type = NTF_OUTPUT_PLOT_UPDATE;
                h_->points.resize(u.values.size());
                for (std::size_t k = 0; k < u.values.size(); ++k) {
                    auto& p = h_->points[k];
                    p.struct_size = sizeof p;
                    p.abi_version = NTF_ABI_VERSION_1;
                    p.x_kind = 1;
                    p.x_bar_index = u.first_bar_index + static_cast<std::int64_t>(k);
                    const double v = u.values[k];
                    p.flags = std::isfinite(v) ? 1u : 0u;
                    p.y = std::isfinite(v) ? v : 0.0;
                    if (!u.colors.empty() && k < u.color_present.size() && u.color_present[k]) {
                        p.flags |= 2u;
                        p.rgba = u.colors[k];
                    }
                }
                auto& pu = oe.payload.plot_update;
                pu.struct_size = sizeof pu;
                pu.abi_version = NTF_ABI_VERSION_1;
                pu.plot_id = u.plot.value();
                pu.first_bar_index = u.first_bar_index;
                pu.point_count = h_->points.size();
                pu.points = h_->points.empty() ? nullptr : h_->points.data();
                break;
            }
            case chart::OutputType::Drawing: {
                const auto& d = std::get<chart::DrawingEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_DRAWING;
                const auto& o = d.object;
                for (const auto& p : o.points) h_->points.push_back(point(p));
                auto& de = oe.payload.drawing;
                de.struct_size = sizeof de;
                de.abi_version = NTF_ABI_VERSION_1;
                de.operation = static_cast<std::uint32_t>(d.op);
                de.object_type = static_cast<std::uint32_t>(o.type);
                de.object_id = o.id.value();
                de.pane_id = o.pane.value;
                de.z_order = o.z;
                de.style = o.style;
                de.coordinate_mode = (!o.points.empty() && o.points[0].kind == chart::ChartPoint::Kind::BarIndex) ? 1u : 2u;
                de.extension = o.extension;
                de.point_count = h_->points.size();
                de.points = h_->points.empty() ? nullptr : h_->points.data();
                de.text = sv(o.text);
                de.rgba = o.color.packed();
                de.fill_rgba = o.fill.packed();
                de.line_width = o.line_width;
                de.font_size = o.font_size;
                de.text_rgba = o.text_color.packed();
                de.text_halign = o.halign;
                de.text_valign = o.valign;
                de.tooltip = sv(o.tooltip);
                break;
            }
            case chart::OutputType::PriceHistogram: {
                const auto& hv = std::get<chart::HistogramEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_PRICE_HISTOGRAM;
                const auto& s = hv.histogram.spec;
                for (const auto& r : s.rows) {
                    ntf_price_histogram_row_v1 row{};
                    row.struct_size = sizeof row;
                    row.abi_version = NTF_ABI_VERSION_1;
                    row.price_low = r.price_low;
                    row.price_high = r.price_high;
                    row.value_a = r.value_a;
                    row.value_b = r.value_b;
                    h_->rows.push_back(row);
                }
                auto& ph = oe.payload.price_histogram;
                ph.struct_size = sizeof ph;
                ph.abi_version = NTF_ABI_VERSION_1;
                ph.operation = static_cast<std::uint32_t>(hv.op);
                ph.flags = (s.poc_price.has_value() ? NTF_HIST_POC_PRESENT : 0u) |
                           (s.value_area_low.has_value() ? NTF_HIST_VALUE_AREA_PRESENT : 0u) |
                           (s.grow_from_start ? 0u : NTF_HIST_GROW_FROM_END);
                ph.object_id = hv.histogram.id.value();
                ph.pane_id = s.pane.value;
                ph.time_start_ms = s.time_start;
                ph.time_end_ms = s.time_end;
                ph.width_fraction = s.width_fraction;
                ph.row_count = h_->rows.size();
                ph.rows = h_->rows.empty() ? nullptr : h_->rows.data();
                ph.rgba_a = s.color_a.packed();
                ph.rgba_b = s.color_b.packed();
                ph.poc_price = s.poc_price.value_or(0.0);
                ph.value_area_low = s.value_area_low.value_or(0.0);
                ph.value_area_high = s.value_area_high.value_or(0.0);
                ph.poc_rgba = s.poc_color.packed();
                ph.value_area_rgba = s.value_area_color.packed();
                break;
            }
            case chart::OutputType::Table: {
                const auto& tv = std::get<chart::TableEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_TABLE_UPDATE;
                const auto& s = tv.table.spec;
                h_->strings.reserve(s.cells.size() * 2);
                for (const auto& c : s.cells) {
                    h_->strings.push_back(c.text);
                    const std::string& text = h_->strings.back();
                    h_->strings.push_back(c.tooltip);
                    const std::string& tip = h_->strings.back();
                    ntf_table_cell_v1 cell{};
                    cell.struct_size = sizeof cell;
                    cell.abi_version = NTF_ABI_VERSION_1;
                    cell.row = c.row;
                    cell.column = c.column;
                    cell.text = sv(text);
                    cell.tooltip = sv(tip);
                    cell.foreground_rgba = c.text_color.packed();
                    cell.background_rgba = c.background.packed();
                    cell.alignment = static_cast<std::uint32_t>(c.align) + 1;
                    cell.text_size = c.text_size;
                    h_->cells.push_back(cell);
                }
                auto& tu = oe.payload.table_update;
                tu.struct_size = sizeof tu;
                tu.abi_version = NTF_ABI_VERSION_1;
                tu.operation = tv.op == chart::ObjectOp::Delete ? NTF_TABLE_DELETE : NTF_TABLE_CREATE_REPLACE;
                tu.anchor = static_cast<std::uint32_t>(s.anchor);
                tu.table_id = tv.table.id.value();
                tu.pane_id = s.pane.value;
                tu.rows = s.rows;
                tu.columns = s.columns;
                tu.cell_count = h_->cells.size();
                tu.cells = h_->cells.empty() ? nullptr : h_->cells.data();
                tu.background_rgba = s.background.packed();
                tu.frame_rgba = s.frame.packed();
                tu.frame_width = s.frame_width;
                break;
            }
            case chart::OutputType::Alert: {
                const auto& a = std::get<chart::AlertEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_ALERT;
                auto& ae = oe.payload.alert;
                ae.struct_size = sizeof ae;
                ae.abi_version = NTF_ABI_VERSION_1;
                ae.severity = a.severity;
                ae.alert_id = a.alert_id;
                ae.timestamp_ms = a.timestamp;
                ae.bar_index = a.bar_index;
                ae.key = sv(a.key);
                ae.message = sv(a.message);
                break;
            }
            case chart::OutputType::Diagnostic: {
                const auto& d = std::get<chart::DiagnosticEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_DIAGNOSTIC;
                auto& de = oe.payload.diagnostic;
                de.struct_size = sizeof de;
                de.abi_version = NTF_ABI_VERSION_1;
                de.severity = d.severity;
                de.code = d.code;
                de.timestamp_ms = d.timestamp;
                de.bar_index = d.bar_index;
                de.component = sv(d.component);
                de.message = sv(d.message);
                break;
            }
            case chart::OutputType::RunStatus: {
                const auto& r = std::get<chart::RunStatusEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_RUN_STATUS;
                auto& rs = oe.payload.run_status;
                rs.struct_size = sizeof rs;
                rs.abi_version = NTF_ABI_VERSION_1;
                rs.state = r.state;
                rs.code = r.code;
                rs.message = sv(r.message);
                break;
            }
            case chart::OutputType::BarStyle: {
                const auto& b = std::get<chart::BarStyleEvent>(e.payload);
                oe.event_type = NTF_OUTPUT_BAR_STYLE;
                auto& bs = oe.payload.bar_style;
                bs.struct_size = sizeof bs;
                bs.abi_version = NTF_ABI_VERSION_1;
                bs.bar_index = b.bar_index;
                bs.flags = b.flags;
                bs.background_rgba = b.background_rgba;
                break;
            }
        }
        ntf_error_v1 cb{};
        cb.struct_size = sizeof cb;
        cb.abi_version = NTF_ABI_VERSION_1;
        const std::int32_t st = h_->host->emit_output(h_->host->host_user_data, &oe, &cb);
        if (st != NTF_STATUS_OK) {
            std::string msg = cb.message.data_utf8 ? std::string(cb.message.data_utf8, cb.message.length_bytes)
                                                   : std::string("host rejected output");
            return Error(error_code_from_int(cb.code), msg, "host");
        }
        return {};
    }

private:
    ntf_study_handle* h_;
};

bool valid_header(std::uint32_t size, std::uint32_t abi, std::size_t need) {
    return size >= need && abi == NTF_ABI_VERSION_1;
}

const char* NTF_CALL plugin_name() { return g_info ? g_info->id.c_str() : ""; }
std::uint32_t NTF_CALL plugin_version() { return g_info ? g_info->version : 0u; }

std::int32_t NTF_CALL create(const ntf_host_api_v1* host, ntf_study_handle** out, ntf_error_v1* err) {
    try {
        if (!host || !out) return fail(err, nullptr, NTF_ERROR_INVALID_ARGUMENT, "null host API or out handle");
        if (!valid_header(host->struct_size, host->abi_version, sizeof(ntf_host_api_v1)))
            return fail(err, nullptr, NTF_ERROR_ABI_MISMATCH, "host API table size/version mismatch");
        if (!host->emit_output) return fail(err, nullptr, NTF_ERROR_INVALID_ARGUMENT, "emit_output is required");
        if (!g_info) return fail(err, nullptr, NTF_ERROR_INTERNAL, "plugin export info missing");
        auto h = std::make_unique<ntf_study_handle>();
        h->host = host;
        h->runner = std::make_unique<runtime::StudyRunner>(g_info->factory, g_info->id, g_info->version);
        h->runner->set_indicator_profile(g_info->indicator_profile);
        *out = h.release();
        return ok(err);
    } catch (const std::exception& e) {
        return fail(err, nullptr, NTF_ERROR_INTERNAL, e.what());
    } catch (...) {
        return fail(err, nullptr, NTF_ERROR_INTERNAL, "unknown exception in create");
    }
}

std::int32_t NTF_CALL describe(ntf_study_handle* h, ntf_string_view_v1* out, ntf_error_v1* err) {
    if (!h || !out) return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "null handle or output");
    try {
        auto d = h->runner->describe();
        if (!d) return fail(err, h, d.error());
        h->descriptor = d.value().dump();
        *out = sv(h->descriptor);
        if (h->stage == 0) h->stage = 1;
        return ok(err);
    } catch (const std::exception& e) {
        return fail(err, h, NTF_ERROR_INTERNAL, e.what());
    }
}

std::int32_t NTF_CALL configure(ntf_study_handle* h, ntf_string_view_v1 config, ntf_error_v1* err) {
    if (!h) return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "null handle");
    if (h->stage == 0) return fail(err, h, NTF_ERROR_INVALID_CONFIGURATION, "configure called before describe");
    try {
        auto j = parse_json(std::string_view(config.data_utf8 ? config.data_utf8 : "", config.length_bytes));
        if (!j) return fail(err, h, j.error());
        auto r = h->runner->configure(j.value());
        if (!r) return fail(err, h, r.error());
        h->stage = 2;
        return ok(err);
    } catch (const std::exception& e) {
        return fail(err, h, NTF_ERROR_INTERNAL, e.what());
    }
}

std::int32_t NTF_CALL on_event(ntf_study_handle* h, const ntf_event_v1* ev, ntf_error_v1* err) {
    if (!h || !ev) return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "null handle or event");
    if (h->stage != 2) return fail(err, h, NTF_ERROR_INVALID_CONFIGURATION, "on_event called before configure");
    if (!valid_header(ev->struct_size, ev->abi_version, sizeof(ntf_event_v1)))
        return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "malformed event header");
    try {
        runtime::InputEvent ie;
        if (ev->event_type < NTF_INPUT_BAR_OPEN || ev->event_type > NTF_INPUT_TICK)
            return fail(err, h, NTF_ERROR_UNSUPPORTED_FEATURE, "unknown input event type");
        ie.type = static_cast<runtime::InputEventType>(ev->event_type);
        ie.flags = ev->flags;
        ie.timestamp = ev->timestamp_ms;
        ie.sequence = ev->sequence_number;
        if (ie.type == runtime::InputEventType::Tick) return ok(err);
        const auto& b = ev->payload.bar;
        if (!valid_header(b.struct_size, b.abi_version, NTF_BAR_V1_MIN_SIZE))
            return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "malformed bar payload");
        const bool confirmed_flag = (b.flags & NTF_BAR_CONFIRMED) != 0;
        if (confirmed_flag != (ie.type == runtime::InputEventType::BarClose))
            return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "NTF_BAR_CONFIRMED inconsistent with the event type");
        ie.bar.time_open = b.time_open_ms;
        ie.bar.time_close = b.time_close_ms;
        ie.bar.open = b.open;
        ie.bar.high = b.high;
        ie.bar.low = b.low;
        ie.bar.close = b.close;
        if (b.flags & NTF_BAR_VOLUME_PRESENT) ie.bar.volume = Value<double>::of(b.volume);
        if (b.flags & NTF_BAR_TRADE_COUNT_PRESENT) ie.bar.trade_count = Value<std::uint64_t>::of(b.trade_count);
        if (b.flags & NTF_BAR_VWAP_PRESENT) ie.bar.vwap = Value<double>::of(b.vwap);
        if (b.struct_size >= sizeof(ntf_bar_v1)) {
            if (b.flags & NTF_BAR_VWAP_VARIANCE_PRESENT) ie.bar.vwap_variance = Value<double>::of(b.vwap_variance);
            if (b.flags & NTF_BAR_REGULAR_PART_PRESENT) {
                ie.bar.regular_volume = Value<double>::of(b.regular_volume);
                if (b.regular_volume > 0) {
                    ie.bar.regular_vwap = Value<double>::of(b.regular_vwap);
                    ie.bar.regular_variance = Value<double>::of(b.regular_variance);
                }
            }
        }
        ie.bar.confirmed = confirmed_flag;
        ie.bar.missing = (b.flags & NTF_BAR_MISSING) != 0;
        ie.bar.provider_sequence = b.provider_sequence;
        AbiSink sink(h);
        auto r = h->runner->on_event(ie, sink);
        if (!r) return fail(err, h, r.error());
        return ok(err);
    } catch (const std::exception& e) {
        return fail(err, h, NTF_ERROR_RUNTIME_FAILURE, std::string("exception: ") + e.what());
    } catch (...) {
        return fail(err, h, NTF_ERROR_RUNTIME_FAILURE, "unknown exception in on_event");
    }
}

std::int32_t NTF_CALL reset(ntf_study_handle* h, std::uint32_t reason, ntf_error_v1* err) {
    if (!h) return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "null handle");
    if (reason < NTF_RESET_RECONFIGURE || reason > NTF_RESET_DATA_CHANGE)
        return fail(err, h, NTF_ERROR_INVALID_ARGUMENT, "unknown reset reason");
    try {
        if (reason == NTF_RESET_RECONFIGURE) {
            (void)h->runner->reset(ResetReason::Reconfigure);
            h->stage = 1;
            return ok(err);
        }
        if (h->stage != 2) return fail(err, h, NTF_ERROR_INVALID_CONFIGURATION, "reset before configure");
        auto r = h->runner->reset(static_cast<ResetReason>(reason));
        if (!r) return fail(err, h, r.error());
        return ok(err);
    } catch (const std::exception& e) {
        return fail(err, h, NTF_ERROR_INTERNAL, e.what());
    }
}

std::int32_t NTF_CALL get_report(ntf_study_handle* h, ntf_string_view_v1*, ntf_error_v1* err) {
    return fail(err, h, NTF_ERROR_UNSUPPORTED_FEATURE, "indicator studies have no strategy report");
}

void NTF_CALL destroy(ntf_study_handle* h) {
    try {
        delete h;
    } catch (...) {
    }
}

const ntf_plugin_api_v1 kApi = {sizeof(ntf_plugin_api_v1), NTF_ABI_VERSION_1, &plugin_name, &plugin_version, &create,
                                &describe, &configure, &on_event, &reset, &get_report, &destroy};

}  // namespace

std::int32_t get_plugin_api(std::uint32_t requested, const ntf_plugin_api_v1** out, ntf_error_v1* error,
                            const ExportInfo* info) {
    if (!out) return fail(error, nullptr, NTF_ERROR_INVALID_ARGUMENT, "null out_api");
    if (requested != NTF_ABI_VERSION_1) {
        *out = nullptr;
        return fail(error, nullptr, NTF_ERROR_ABI_MISMATCH, "plugin implements NTF ABI v1 only");
    }
    g_info = info;
    *out = &kApi;
    return ok(error);
}

}  // namespace trading::plugin::detail
