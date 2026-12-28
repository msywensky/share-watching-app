// SPDX-License-Identifier: Apache-2.0
// Host side of the C ABI v1: module loading and the IExternalStudy adapter (NTF §14.4).
#include <cmath>
#include <cstring>
#include <set>

#include "trading/plugin/host.hpp"
#include "trading/plugin/ntf_abi_v1.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace trading::plugin {
namespace detail {

struct ModuleHandle {
    void* lib{nullptr};
    const ntf_plugin_api_v1* api{nullptr};
    std::string name, path, descriptor;
    std::uint32_t version{0};
    ~ModuleHandle() {
        if (!lib) return;
#if defined(_WIN32)
        FreeLibrary(static_cast<HMODULE>(lib));
#else
        dlclose(lib);
#endif
    }
};

}  // namespace detail

namespace {

std::string sv_str(const ntf_string_view_v1& v) {
    if (!v.data_utf8 || v.length_bytes == 0) return {};
    return std::string(v.data_utf8, static_cast<std::size_t>(v.length_bytes));
}

Error abi_error(const ntf_error_v1& e, const char* what) {
    std::string msg = sv_str(e.message);
    if (msg.empty()) msg = what;
    Error err(error_code_from_int(e.code), msg, "plugin");
    err.context = sv_str(e.component);
    return err;
}

ntf_error_v1 blank_error() {
    ntf_error_v1 e{};
    e.struct_size = sizeof e;
    e.abi_version = NTF_ABI_VERSION_1;
    return e;
}

std::int32_t NTF_CALL probe_emit(void*, const ntf_output_event_v1*, ntf_error_v1*) { return NTF_STATUS_OK; }

chart::ChartPoint from_abi(const ntf_chart_point_v1& p) {
    chart::ChartPoint c;
    c.kind = p.x_kind == 1 ? chart::ChartPoint::Kind::BarIndex : chart::ChartPoint::Kind::Time;
    c.bar = p.x_bar_index;
    c.time = p.x_timestamp_ms;
    c.price = (p.flags & 1u) ? p.y : std::nan("");
    return c;
}

class PluginStudy final : public IExternalStudy {
public:
    explicit PluginStudy(std::shared_ptr<detail::ModuleHandle> m) : m_(std::move(m)) {
        host_.struct_size = sizeof host_;
        host_.abi_version = NTF_ABI_VERSION_1;
        host_.host_user_data = this;
        host_.log = nullptr;
        host_.emit_output = &PluginStudy::emit_cb;
    }
    ~PluginStudy() override {
        if (h_) m_->api->destroy(h_);
    }

    Result<std::string> describe() override {
        TRADING_TRY(ensure_created());
        ntf_string_view_v1 out{};
        auto err = blank_error();
        if (m_->api->describe(h_, &out, &err) != NTF_STATUS_OK) return abi_error(err, "describe failed");
        described_ = true;
        return sv_str(out);
    }

    Result<void> configure(std::string_view config_json) override {
        TRADING_TRY(ensure_created());
        if (!described_) {
            auto d = describe();
            if (!d) return std::move(d).error();
        }
        const std::string cfg(config_json);
        ntf_string_view_v1 v{};
        v.struct_size = sizeof v;
        v.abi_version = NTF_ABI_VERSION_1;
        v.data_utf8 = cfg.data();
        v.length_bytes = cfg.size();
        auto err = blank_error();
        if (m_->api->configure(h_, v, &err) != NTF_STATUS_OK) return abi_error(err, "configure failed");
        return {};
    }

    Result<void> on_event(const runtime::InputEvent& ie, std::vector<chart::OutputEvent>& out) override {
        if (!h_) return Error(ErrorCode::InvalidConfiguration, "plugin study not configured", "plugin");
        ntf_event_v1 ev{};
        ev.struct_size = sizeof ev;
        ev.abi_version = NTF_ABI_VERSION_1;
        ev.event_type = static_cast<std::uint32_t>(ie.type);
        ev.flags = ie.flags;
        ev.timestamp_ms = ie.timestamp;
        ev.sequence_number = ie.sequence;
        auto& b = ev.payload.bar;
        b.struct_size = sizeof(ntf_bar_v1);
        b.abi_version = NTF_ABI_VERSION_1;
        b.time_open_ms = ie.bar.time_open;
        b.time_close_ms = ie.bar.time_close;
        b.open = ie.bar.open;
        b.high = ie.bar.high;
        b.low = ie.bar.low;
        b.close = ie.bar.close;
        if (ie.bar.volume.has_value()) {
            b.volume = ie.bar.volume.value();
            b.flags |= NTF_BAR_VOLUME_PRESENT;
        }
        if (ie.bar.trade_count.has_value()) {
            b.trade_count = ie.bar.trade_count.value();
            b.flags |= NTF_BAR_TRADE_COUNT_PRESENT;
        }
        if (ie.bar.vwap.has_value()) {
            b.vwap = ie.bar.vwap.value();
            b.flags |= NTF_BAR_VWAP_PRESENT;
            if (ie.bar.vwap_variance.has_value()) {
                b.vwap_variance = ie.bar.vwap_variance.value();
                b.flags |= NTF_BAR_VWAP_VARIANCE_PRESENT;
            }
        }
        if (ie.bar.regular_volume.has_value()) {
            b.regular_volume = ie.bar.regular_volume.value();
            b.regular_vwap = ie.bar.regular_vwap.has_value() ? ie.bar.regular_vwap.value() : 0.0;
            b.regular_variance = ie.bar.regular_variance.has_value() ? ie.bar.regular_variance.value() : 0.0;
            b.flags |= NTF_BAR_REGULAR_PART_PRESENT;
        }
        if (ie.type == runtime::InputEventType::BarClose) b.flags |= NTF_BAR_CONFIRMED;
        if (ie.bar.missing) b.flags |= NTF_BAR_MISSING;
        b.provider_sequence = ie.bar.provider_sequence;
        out_ = &out;
        auto err = blank_error();
        const auto st = m_->api->on_event(h_, &ev, &err);
        out_ = nullptr;
        if (st != NTF_STATUS_OK) return abi_error(err, "on_event failed");
        return {};
    }

    Result<void> reset(ResetReason reason) override {
        if (!h_) return {};
        auto err = blank_error();
        if (m_->api->reset(h_, static_cast<std::uint32_t>(reason), &err) != NTF_STATUS_OK)
            return abi_error(err, "reset failed");
        return {};
    }

private:
    Result<void> ensure_created() {
        if (h_) return {};
        auto err = blank_error();
        if (m_->api->create(&host_, &h_, &err) != NTF_STATUS_OK) return abi_error(err, "create failed");
        return {};
    }

    static std::int32_t NTF_CALL emit_cb(void* ud, const ntf_output_event_v1* oe, ntf_error_v1* cb_err) {
        auto* self = static_cast<PluginStudy*>(ud);
        auto reject = [cb_err](std::int32_t code, const char* msg) {
            if (cb_err) {
                cb_err->code = code;
                cb_err->message.struct_size = sizeof(ntf_string_view_v1);
                cb_err->message.abi_version = NTF_ABI_VERSION_1;
                cb_err->message.data_utf8 = msg;
                cb_err->message.length_bytes = std::strlen(msg);
            }
            return NTF_STATUS_ERROR;
        };
        if (!self || !self->out_ || !oe) return reject(NTF_ERROR_INVALID_CONFIGURATION, "emit_output outside on_event");
        if (oe->struct_size < sizeof(ntf_output_event_v1) || oe->abi_version != NTF_ABI_VERSION_1)
            return reject(NTF_ERROR_INVALID_ARGUMENT, "malformed output event");
        try {
            chart::OutputEvent e;
            e.flags = oe->flags;
            e.output_sequence = oe->output_sequence;
            e.frame_revision = oe->frame_revision;
            e.bar_index = oe->bar_index;
            switch (oe->event_type) {
                case NTF_OUTPUT_PLOT_UPDATE: {
                    const auto& pu = oe->payload.plot_update;
                    if (pu.point_count > 0 && !pu.points) return reject(NTF_ERROR_INVALID_ARGUMENT, "null points");
                    if (pu.point_count > 1000000) return reject(NTF_ERROR_RESOURCE_LIMIT, "too many points");
                    e.type = chart::OutputType::PlotUpdate;
                    chart::PlotUpdate u;
                    u.plot = PlotId(pu.plot_id);
                    u.first_bar_index = pu.first_bar_index;
                    u.values.resize(static_cast<std::size_t>(pu.point_count));
                    bool any_color = false;
                    for (std::uint64_t k = 0; k < pu.point_count; ++k) any_color = any_color || (pu.points[k].flags & 2u);
                    if (any_color) {
                        u.colors.resize(u.values.size());
                        u.color_present.resize(u.values.size());
                    }
                    for (std::uint64_t k = 0; k < pu.point_count; ++k) {
                        const auto& p = pu.points[k];
                        u.values[k] = (p.flags & 1u) ? p.y : std::nan("");
                        if (any_color) {
                            u.colors[k] = p.rgba;
                            u.color_present[k] = (p.flags & 2u) ? 1 : 0;
                        }
                    }
                    e.payload = std::move(u);
                    break;
                }
                case NTF_OUTPUT_DRAWING: {
                    const auto& d = oe->payload.drawing;
                    if (d.operation < 1 || d.operation > 3 || d.object_type < 1 || d.object_type > 7)
                        return reject(NTF_ERROR_INVALID_ARGUMENT, "invalid drawing operation/type");
                    if (d.point_count > 0 && !d.points) return reject(NTF_ERROR_INVALID_ARGUMENT, "null points");
                    e.type = chart::OutputType::Drawing;
                    chart::DrawingEvent de;
                    de.op = static_cast<chart::ObjectOp>(d.operation);
                    auto& o = de.object;
                    o.id = ObjectId(d.object_id);
                    o.type = static_cast<chart::ObjectType>(d.object_type);
                    o.pane = PaneId{d.pane_id};
                    o.z = d.z_order;
                    o.style = d.style;
                    o.extension = d.extension;
                    for (std::uint64_t k = 0; k < d.point_count && k < 10000; ++k) o.points.push_back(from_abi(d.points[k]));
                    o.text = sv_str(d.text);
                    o.tooltip = sv_str(d.tooltip);
                    o.color = Color::from_packed(d.rgba);
                    o.fill = Color::from_packed(d.fill_rgba);
                    o.text_color = Color::from_packed(d.text_rgba);
                    o.line_width = d.line_width;
                    o.font_size = d.font_size;
                    o.halign = d.text_halign;
                    o.valign = d.text_valign;
                    e.payload = std::move(de);
                    break;
                }
                case NTF_OUTPUT_PRICE_HISTOGRAM: {
                    const auto& h = oe->payload.price_histogram;
                    if (h.operation < 1 || h.operation > 3) return reject(NTF_ERROR_INVALID_ARGUMENT, "invalid histogram op");
                    if (h.row_count > 0 && !h.rows) return reject(NTF_ERROR_INVALID_ARGUMENT, "null rows");
                    if (h.row_count > 50000) return reject(NTF_ERROR_RESOURCE_LIMIT, "too many histogram rows");
                    e.type = chart::OutputType::PriceHistogram;
                    chart::HistogramEvent he;
                    he.op = static_cast<chart::ObjectOp>(h.operation);
                    he.histogram.id = ObjectId(h.object_id);
                    auto& s = he.histogram.spec;
                    s.pane = PaneId{h.pane_id};
                    s.time_start = h.time_start_ms;
                    s.time_end = h.time_end_ms;
                    s.width_fraction = h.width_fraction;
                    s.grow_from_start = (h.flags & NTF_HIST_GROW_FROM_END) == 0;
                    for (std::uint64_t k = 0; k < h.row_count; ++k)
                        s.rows.push_back({h.rows[k].price_low, h.rows[k].price_high, h.rows[k].value_a, h.rows[k].value_b});
                    s.color_a = Color::from_packed(h.rgba_a);
                    s.color_b = Color::from_packed(h.rgba_b);
                    if (h.flags & NTF_HIST_POC_PRESENT) s.poc_price = Value<double>::of(h.poc_price);
                    if (h.flags & NTF_HIST_VALUE_AREA_PRESENT) {
                        s.value_area_low = Value<double>::of(h.value_area_low);
                        s.value_area_high = Value<double>::of(h.value_area_high);
                    }
                    s.poc_color = Color::from_packed(h.poc_rgba);
                    s.value_area_color = Color::from_packed(h.value_area_rgba);
                    e.payload = std::move(he);
                    break;
                }
                case NTF_OUTPUT_TABLE_UPDATE: {
                    const auto& t = oe->payload.table_update;
                    if (t.cell_count > 0 && !t.cells) return reject(NTF_ERROR_INVALID_ARGUMENT, "null cells");
                    e.type = chart::OutputType::Table;
                    chart::TableEvent te;
                    te.op = t.operation == NTF_TABLE_DELETE ? chart::ObjectOp::Delete : chart::ObjectOp::Replace;
                    te.table.id = ObjectId(t.table_id);
                    auto& s = te.table.spec;
                    s.anchor = static_cast<chart::TableAnchor>(t.anchor >= 1 && t.anchor <= 9 ? t.anchor : 3);
                    s.rows = t.rows;
                    s.columns = t.columns;
                    s.background = Color::from_packed(t.background_rgba);
                    s.frame = Color::from_packed(t.frame_rgba);
                    s.frame_width = t.frame_width;
                    s.pane = PaneId{t.pane_id};
                    for (std::uint64_t k = 0; k < t.cell_count && k < 10000; ++k) {
                        const auto& c = t.cells[k];
                        chart::TableCell cell;
                        cell.row = c.row;
                        cell.column = c.column;
                        cell.text = sv_str(c.text);
                        cell.tooltip = sv_str(c.tooltip);
                        cell.text_color = Color::from_packed(c.foreground_rgba);
                        cell.background = Color::from_packed(c.background_rgba);
                        cell.align = static_cast<chart::HAlign>(c.alignment >= 1 && c.alignment <= 3 ? c.alignment - 1 : 1);
                        cell.text_size = c.text_size;
                        s.cells.push_back(std::move(cell));
                    }
                    e.payload = std::move(te);
                    break;
                }
                case NTF_OUTPUT_ALERT: {
                    const auto& a = oe->payload.alert;
                    e.type = chart::OutputType::Alert;
                    chart::AlertEvent ae;
                    ae.alert_id = a.alert_id;
                    ae.key = sv_str(a.key);
                    ae.message = sv_str(a.message);
                    ae.timestamp = a.timestamp_ms;
                    ae.bar_index = a.bar_index;
                    ae.severity = a.severity;
                    ae.intrabar = (oe->flags & NTF_OUTPUT_INTRABAR_ALERT) != 0;
                    e.payload = std::move(ae);
                    break;
                }
                case NTF_OUTPUT_DIAGNOSTIC: {
                    const auto& d = oe->payload.diagnostic;
                    e.type = chart::OutputType::Diagnostic;
                    chart::DiagnosticEvent de;
                    de.severity = d.severity;
                    de.code = d.code;
                    de.timestamp = d.timestamp_ms;
                    de.bar_index = d.bar_index;
                    de.component = sv_str(d.component);
                    de.message = sv_str(d.message);
                    e.payload = std::move(de);
                    break;
                }
                case NTF_OUTPUT_RUN_STATUS: {
                    const auto& r = oe->payload.run_status;
                    e.type = chart::OutputType::RunStatus;
                    e.payload = chart::RunStatusEvent{r.state, r.code, sv_str(r.message)};
                    break;
                }
                case NTF_OUTPUT_BAR_STYLE: {
                    const auto& b = oe->payload.bar_style;
                    e.type = chart::OutputType::BarStyle;
                    e.payload = chart::BarStyleEvent{b.bar_index, b.flags, b.background_rgba};
                    break;
                }
                default:
                    // Unknown output types are ignored (one diagnostic per type).
                    if (self->unknown_types_.insert(oe->event_type).second) {
                        chart::OutputEvent d;
                        d.type = chart::OutputType::Diagnostic;
                        chart::DiagnosticEvent de;
                        de.severity = 3;
                        de.component = "plugin-host";
                        de.message = "ignored unknown output event type " + std::to_string(oe->event_type);
                        d.payload = std::move(de);
                        self->out_->push_back(std::move(d));
                    }
                    return NTF_STATUS_OK;
            }
            self->out_->push_back(std::move(e));
            return NTF_STATUS_OK;
        } catch (...) {
            return reject(NTF_ERROR_INTERNAL, "host failed to copy output");
        }
    }

    std::shared_ptr<detail::ModuleHandle> m_;
    ntf_host_api_v1 host_{};
    ntf_study_handle* h_{nullptr};
    bool described_{false};
    std::vector<chart::OutputEvent>* out_{nullptr};
    std::set<std::uint32_t> unknown_types_;
};

}  // namespace

std::string_view PluginModule::name() const noexcept { return m_ ? std::string_view(m_->name) : std::string_view(); }
std::uint32_t PluginModule::version() const noexcept { return m_ ? m_->version : 0u; }
const std::string& PluginModule::descriptor_json() const noexcept {
    static const std::string empty;
    return m_ ? m_->descriptor : empty;
}
const std::string& PluginModule::path() const noexcept {
    static const std::string empty;
    return m_ ? m_->path : empty;
}
long PluginModule::use_count() const noexcept { return m_ ? m_.use_count() - 1 : 0; }

Result<PluginModule> PluginModule::load(std::string_view path_utf8, const TrustDecision& trust) {
    if (!trust.trusted)
        return Error(ErrorCode::InvalidConfiguration, "plugin is not trusted: " + trust.reason, "plugin");
    auto m = std::make_shared<detail::ModuleHandle>();
    m->path = std::string(path_utf8);
#if defined(_WIN32)
    const int wn = MultiByteToWideChar(CP_UTF8, 0, m->path.data(), static_cast<int>(m->path.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(wn), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, m->path.data(), static_cast<int>(m->path.size()), w.data(), wn);
    HMODULE lib = LoadLibraryExW(w.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!lib) {
        const DWORD code = GetLastError();
        std::string why = "LoadLibraryExW failed for " + m->path + " (error " + std::to_string(code) + ")";
        if (code == 4551 || code == 4556)
            why = "Windows Application Control (Smart App Control) blocked the unsigned module " + m->path +
                  ". Indicators built on this PC are unsigned native code; to use them, Smart App Control must be "
                  "off, or the module must be signed with a trusted code-signing certificate (error " +
                  std::to_string(code) + ")";
        return Error(ErrorCode::InvalidConfiguration, why, "plugin");
    }
    m->lib = lib;
    auto entry = reinterpret_cast<decltype(&ntf_get_plugin_api_v1)>(
        reinterpret_cast<void*>(GetProcAddress(lib, "ntf_get_plugin_api_v1")));
#else
    void* lib = dlopen(m->path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) return Error(ErrorCode::InvalidConfiguration, std::string("dlopen failed: ") + dlerror(), "plugin");
    m->lib = lib;
    auto entry = reinterpret_cast<decltype(&ntf_get_plugin_api_v1)>(dlsym(lib, "ntf_get_plugin_api_v1"));
#endif
    if (!entry) return Error(ErrorCode::AbiMismatch, "module does not export ntf_get_plugin_api_v1", "plugin");
    const ntf_plugin_api_v1* api = nullptr;
    auto err = blank_error();
    if (entry(NTF_ABI_VERSION_1, &api, &err) != NTF_STATUS_OK || !api) return abi_error(err, "ABI negotiation failed");
    if (api->struct_size < sizeof(ntf_plugin_api_v1) || api->abi_version != NTF_ABI_VERSION_1)
        return Error(ErrorCode::AbiMismatch, "plugin API table size/version mismatch", "plugin");
    if (!api->plugin_name || !api->plugin_version || !api->create || !api->describe || !api->configure ||
        !api->on_event || !api->reset || !api->get_report || !api->destroy)
        return Error(ErrorCode::AbiMismatch, "plugin API table has null entries", "plugin");
    m->api = api;
    const char* nm = api->plugin_name();
    m->name = nm ? nm : "";
    m->version = api->plugin_version();
    // Probe handle for the descriptor.
    ntf_host_api_v1 host{};
    host.struct_size = sizeof host;
    host.abi_version = NTF_ABI_VERSION_1;
    host.emit_output = &probe_emit;
    ntf_study_handle* h = nullptr;
    err = blank_error();
    if (api->create(&host, &h, &err) != NTF_STATUS_OK) return abi_error(err, "probe create failed");
    ntf_string_view_v1 d{};
    err = blank_error();
    const auto st = api->describe(h, &d, &err);
    if (st == NTF_STATUS_OK) m->descriptor = sv_str(d);
    Error derr = st == NTF_STATUS_OK ? Error() : abi_error(err, "probe describe failed");
    api->destroy(h);
    if (st != NTF_STATUS_OK) return derr;
    PluginModule pm;
    pm.m_ = std::move(m);
    return pm;
}

Result<std::unique_ptr<IExternalStudy>> make_plugin_study(const PluginModule& module) {
    if (!module.valid()) return Error(ErrorCode::InvalidArgument, "invalid plugin module", "plugin");
    return std::unique_ptr<IExternalStudy>(new PluginStudy(module.handle()));
}

Result<StudyHandle> create_plugin_study(Engine& engine, const PluginModule& module, const StudyConfig& config) {
    TRADING_TRY_ASSIGN(s, make_plugin_study(module));
    return engine.create_external_study(std::move(s), config);
}

}  // namespace trading::plugin
