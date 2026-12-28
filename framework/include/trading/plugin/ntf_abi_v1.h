/* SPDX-License-Identifier: Apache-2.0 */
/* NTF plugin C ABI v1 (NTF spec section 14.3). Compiles as C11 and C++20. Append-only within ABI v1. */
#ifndef NTF_ABI_V1_H
#define NTF_ABI_V1_H

#include <stddef.h>
#include <stdint.h>

/* ABI v1 is defined for 64-bit targets only (Windows x64, Linux x64/ARM64, macOS ARM64). */
#if UINTPTR_MAX != 0xFFFFFFFFFFFFFFFFu
  #error "NTF plugin ABI v1 requires a 64-bit target"
#endif

/* NTF_PLUGIN_IMPLEMENTATION is defined only while compiling a plugin module (the
   ntf_add_study_plugin() CMake helper sets it). Hosts never link the entry point;
   they resolve it at run time with GetProcAddress/dlsym. This macro is unrelated to
   the trading_shared library's own TRADING_API export macro (Section 15). */
#if defined(_WIN32)
  #if defined(NTF_PLUGIN_IMPLEMENTATION)
    #define NTF_API __declspec(dllexport)
  #else
    #define NTF_API
  #endif
  #define NTF_CALL __cdecl
#else
  #define NTF_API __attribute__((visibility("default")))
  #define NTF_CALL
#endif
#ifdef __cplusplus
  #define NTF_EXTERN_C extern "C"
#else
  #define NTF_EXTERN_C
#endif

#define NTF_ABI_VERSION_1 1u
#define NTF_STATUS_OK 0
#define NTF_STATUS_ERROR 1

/* Stable 32-bit error codes; values match trading::ErrorCode and are frozen once published. */
#define NTF_ERROR_INVALID_ARGUMENT       1
#define NTF_ERROR_INVALID_CONFIGURATION  2
#define NTF_ERROR_INVALID_TIMEFRAME      3
#define NTF_ERROR_INVALID_SYMBOL         4
#define NTF_ERROR_INSUFFICIENT_HISTORY   5
#define NTF_ERROR_HISTORY_CAPACITY       6
#define NTF_ERROR_MISSING_VALUE          7
#define NTF_ERROR_DATA_UNAVAILABLE       8
#define NTF_ERROR_PROVIDER_FAILURE       9
#define NTF_ERROR_UNSUPPORTED_FEATURE   10
#define NTF_ERROR_RESOURCE_LIMIT        11
#define NTF_ERROR_RUNTIME_FAILURE       12
#define NTF_ERROR_ORDER_REJECTED        13
#define NTF_ERROR_ABI_MISMATCH          14
#define NTF_ERROR_INTERNAL              15

/* Every ABI structure starts with these two fields, including nested records. */
typedef struct ntf_string_view_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    const char* data_utf8;
    uint64_t length_bytes;
} ntf_string_view_v1;

typedef struct ntf_error_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    int32_t code;
    uint32_t reserved0;
    ntf_string_view_v1 message;
    ntf_string_view_v1 component;
} ntf_error_v1;

typedef struct ntf_study_handle ntf_study_handle;

/* Input event types are uint32_t fields; constants avoid compiler-sized enums. */
typedef uint32_t ntf_input_event_type_v1;
#define NTF_INPUT_BAR_OPEN   1u
#define NTF_INPUT_BAR_UPDATE 2u
#define NTF_INPUT_BAR_CLOSE  3u
#define NTF_INPUT_TICK       4u
/* Resets are requested only through the reset() function, never as input events. */

/* ntf_event_v1.flags; all other bits are reserved and must be zero. */
#define NTF_EVENT_REALTIME          (1u << 0) /* realtime-origin event; clear = history */
#define NTF_EVENT_LAST_HISTORY_BAR  (1u << 1) /* this bar is the last confirmed history bar */
#define NTF_EVENT_LAST_DATASET_BAR  (1u << 2) /* this bar is the last bar of a finite dataset */

#define NTF_BAR_VOLUME_PRESENT      (1u << 0)
#define NTF_BAR_TRADE_COUNT_PRESENT (1u << 1)
#define NTF_BAR_VWAP_PRESENT        (1u << 2)
#define NTF_BAR_CONFIRMED           (1u << 3)
/* A slot of trading time with no data: OHLC are NaN, every price source is missing (NTF section 5.1). */
#define NTF_BAR_MISSING             (1u << 4)
/* vwap_variance is set (only with NTF_BAR_VWAP_PRESENT). */
#define NTF_BAR_VWAP_VARIANCE_PRESENT (1u << 5)
/* The bar is only partly inside the regular session and regular_* describe that part. */
#define NTF_BAR_REGULAR_PART_PRESENT  (1u << 6)

/* The size of ntf_bar_v1 before the fields after provider_sequence were added: a host built with it is accepted. */
#define NTF_BAR_V1_MIN_SIZE 96u

typedef struct ntf_bar_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    int64_t time_open_ms;
    int64_t time_close_ms;
    double open;
    double high;
    double low;
    double close;
    double volume;
    uint64_t trade_count;
    double vwap;
    uint32_t flags;
    uint32_t reserved0;
    uint64_t provider_sequence;
    double vwap_variance;     /* volume-weighted variance of the price inside the bar, about vwap */
    double regular_volume;    /* 0 when nothing traded in the regular part; the next two are then 0 */
    double regular_vwap;
    double regular_variance;
} ntf_bar_v1;

#define NTF_TICK_BID_PRESENT               (1u << 0)
#define NTF_TICK_ASK_PRESENT               (1u << 1)
#define NTF_TICK_LAST_PRESENT              (1u << 2)
#define NTF_TICK_LAST_SIZE_PRESENT         (1u << 3)
#define NTF_TICK_CUMULATIVE_VOLUME_PRESENT (1u << 4)

typedef struct ntf_tick_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    int64_t time_ms;
    double bid;
    double ask;
    double last;
    double last_size;
    double cumulative_volume;
    uint64_t sequence_number;
    uint32_t flags;
    uint32_t reserved0;
} ntf_tick_v1;

/* reset() reasons; values equal trading::ResetReason. */
#define NTF_RESET_RECONFIGURE 1u
#define NTF_RESET_REPLAY      2u
#define NTF_RESET_DATA_CHANGE 3u

typedef union ntf_input_payload_v1 {
    ntf_bar_v1 bar;
    ntf_tick_v1 tick;
    uint64_t reserved_for_abi_growth[16];
} ntf_input_payload_v1;

typedef struct ntf_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    ntf_input_event_type_v1 event_type;
    uint32_t flags;
    int64_t timestamp_ms;
    uint64_t sequence_number;
    ntf_input_payload_v1 payload;
} ntf_event_v1;

/* Host output event types. Every event carries a complete payload for its type. */
typedef uint32_t ntf_output_event_type_v1;
#define NTF_OUTPUT_PLOT_UPDATE   1u
#define NTF_OUTPUT_DRAWING       2u
#define NTF_OUTPUT_ALERT         3u
#define NTF_OUTPUT_ORDER_INTENT  4u
#define NTF_OUTPUT_DIAGNOSTIC    5u
#define NTF_OUTPUT_RUN_STATUS    6u
#define NTF_OUTPUT_PLOT_FILL     7u   /* colour fill between plots/levels (not an order fill) */
#define NTF_OUTPUT_TABLE_UPDATE  8u
#define NTF_OUTPUT_BAR_STYLE     9u
#define NTF_OUTPUT_EXECUTION    10u   /* simulated order fill (strategy ledger event) */
#define NTF_OUTPUT_PRICE_HISTOGRAM 11u /* horizontal price histogram (volume profile) */

#define NTF_OUTPUT_FRAME_REPLACE (1u << 0)
#define NTF_OUTPUT_PROVISIONAL   (1u << 1)
#define NTF_OUTPUT_COMMITTED     (1u << 2)
#define NTF_OUTPUT_INTRABAR_ALERT (1u << 3) /* OncePerBar alert delivered before bar close */

/* Plot styles; values follow trading::chart::PlotStyle order + 1. */
#define NTF_PLOT_LINE              1u
#define NTF_PLOT_STEP_LINE         2u
#define NTF_PLOT_STEP_LINE_DIAMOND 3u
#define NTF_PLOT_HISTOGRAM         4u
#define NTF_PLOT_COLUMNS           5u
#define NTF_PLOT_AREA              6u
#define NTF_PLOT_CIRCLES           7u
#define NTF_PLOT_CROSSES           8u
#define NTF_PLOT_SHAPES            9u
#define NTF_PLOT_CHARACTERS       10u
/* Shapes; values follow trading::chart::Shape order + 1. */
#define NTF_SHAPE_XCROSS        1u
#define NTF_SHAPE_CROSS         2u
#define NTF_SHAPE_CIRCLE        3u
#define NTF_SHAPE_UP_TRIANGLE   4u
#define NTF_SHAPE_DOWN_TRIANGLE 5u
#define NTF_SHAPE_FLAG          6u
#define NTF_SHAPE_ARROW_UP      7u
#define NTF_SHAPE_ARROW_DOWN    8u
#define NTF_SHAPE_LABEL_UP      9u
#define NTF_SHAPE_LABEL_DOWN   10u
#define NTF_SHAPE_SQUARE       11u
#define NTF_SHAPE_DIAMOND      12u
#define NTF_LOCATION_ABOVE_BAR  1u
#define NTF_LOCATION_BELOW_BAR  2u
#define NTF_LOCATION_TOP        3u
#define NTF_LOCATION_BOTTOM     4u
#define NTF_LOCATION_ABSOLUTE   5u
#define NTF_LINE_SOLID      1u
#define NTF_LINE_DASHED     2u
#define NTF_LINE_DOTTED     3u
#define NTF_LABEL_NONE      1u   /* text only */
#define NTF_LABEL_UP        2u
#define NTF_LABEL_DOWN      3u
#define NTF_LABEL_LEFT      4u
#define NTF_LABEL_RIGHT     5u
#define NTF_LABEL_CENTER    6u
#define NTF_VALIGN_TOP      1u
#define NTF_VALIGN_CENTER   2u
#define NTF_VALIGN_BOTTOM   3u
#define NTF_EXEC_ENTRY       1u
#define NTF_EXEC_EXIT        2u
#define NTF_EXEC_REVERSAL    3u
#define NTF_EXEC_MARGIN_CALL 4u
#define NTF_DRAW_CREATE     1u
#define NTF_DRAW_REPLACE    2u
#define NTF_DRAW_DELETE     3u
#define NTF_TABLE_CREATE_REPLACE 1u
#define NTF_TABLE_CELL_UPDATE    2u
#define NTF_TABLE_DELETE         3u
#define NTF_ALIGN_LEFT     1u
#define NTF_ALIGN_CENTER   2u
#define NTF_ALIGN_RIGHT    3u
#define NTF_ANCHOR_TOP_LEFT        1u
#define NTF_ANCHOR_TOP_CENTER      2u
#define NTF_ANCHOR_TOP_RIGHT       3u
#define NTF_ANCHOR_MIDDLE_LEFT     4u
#define NTF_ANCHOR_MIDDLE_CENTER   5u
#define NTF_ANCHOR_MIDDLE_RIGHT    6u
#define NTF_ANCHOR_BOTTOM_LEFT     7u
#define NTF_ANCHOR_BOTTOM_CENTER   8u
#define NTF_ANCHOR_BOTTOM_RIGHT    9u
#define NTF_SEVERITY_TRACE    0u
#define NTF_SEVERITY_DEBUG    1u
#define NTF_SEVERITY_INFO     2u
#define NTF_SEVERITY_WARNING  3u
#define NTF_SEVERITY_ERROR    4u
#define NTF_SEVERITY_CRITICAL 5u
#define NTF_ORDER_ACTION_ENTRY 1u
#define NTF_ORDER_ACTION_CLOSE 2u
#define NTF_ORDER_ACTION_CANCEL 3u
#define NTF_ORDER_ACTION_MODIFY 4u
#define NTF_ORDER_SIDE_BUY  1u
#define NTF_ORDER_SIDE_SELL 2u
#define NTF_ORDER_MARKET    1u
#define NTF_ORDER_LIMIT     2u
#define NTF_ORDER_STOP      3u
#define NTF_ORDER_STOP_LIMIT 4u
#define NTF_TIF_DAY 1u
#define NTF_TIF_GTC 2u
#define NTF_TIF_IOC 3u

typedef struct ntf_chart_point_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t x_kind;       /* 1 = bar index, 2 = UTC timestamp milliseconds */
    uint32_t flags;        /* bit 0 = y is present, bit 1 = per-point RGBA */
    int64_t x_bar_index;
    int64_t x_timestamp_ms;
    double y;
    uint32_t point_style;   /* 0 = inherit the declared plot/object shape; else NTF_SHAPE_* */
    uint32_t rgba;          /* used only when flags bit 1 is set */
} ntf_chart_point_v1;

typedef struct ntf_plot_update_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint64_t plot_id;
    int64_t first_bar_index;
    uint64_t point_count;
    const ntf_chart_point_v1* points;
    uint32_t style;
    uint32_t rgba;
    double line_width;
} ntf_plot_update_v1;

typedef struct ntf_drawing_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t operation;    /* 1 = create, 2 = replace/update, 3 = delete */
    uint32_t object_type;  /* 1=line, 2=polyline, 3=box, 4=label, 5=arrow, 6=marker, 7=linefill */
    uint64_t object_id;
    uint64_t pane_id;      /* 0 = main price pane; else a declared pane (Section 9.8) */
    int32_t z_order;
    uint32_t style;        /* line/polyline/box/linefill: NTF_LINE_*; label: NTF_LABEL_*; arrow/marker: NTF_SHAPE_* */
    uint32_t coordinate_mode; /* 1=bar-index, 2=UTC timestamp */
    uint32_t extension;       /* 0=none, 1=left, 2=right, 3=both */
    uint64_t point_count;
    const ntf_chart_point_v1* points;
    ntf_string_view_v1 text;
    uint32_t rgba;            /* line / border colour */
    uint32_t fill_rgba;       /* box / label / linefill background */
    double line_width;        /* logical pixels */
    double font_size;         /* points; 0 = host default */
    uint32_t text_rgba;
    uint32_t text_halign;     /* NTF_ALIGN_* */
    uint32_t text_valign;     /* NTF_VALIGN_* */
    uint32_t reserved1;
    ntf_string_view_v1 tooltip;
    uint64_t ref_object_a;    /* linefill: object_id of the first line; otherwise 0 */
    uint64_t ref_object_b;    /* linefill: object_id of the second line; otherwise 0 */
} ntf_drawing_event_v1;

typedef struct ntf_plot_fill_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t operation;    /* 1=create/replace, 2=delete */
    uint32_t flags;        /* bit 0 = use reference_level instead of plot_b_id */
    uint64_t fill_id;
    uint64_t plot_a_id;
    uint64_t plot_b_id;
    double reference_level;
    uint32_t rgba_above;
    uint32_t rgba_below;
} ntf_plot_fill_v1;

typedef struct ntf_table_cell_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t row;
    uint32_t column;
    ntf_string_view_v1 text;
    ntf_string_view_v1 tooltip;
    uint32_t foreground_rgba;
    uint32_t background_rgba;
    uint32_t border_rgba;
    uint32_t alignment;
    double border_width;
    double text_size;
} ntf_table_cell_v1;

typedef struct ntf_table_update_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t operation;    /* 1=create/replace, 2=cell update, 3=delete */
    uint32_t anchor;
    uint64_t table_id;
    uint64_t pane_id;
    uint32_t rows;
    uint32_t columns;
    uint64_t cell_count;
    const ntf_table_cell_v1* cells;
    uint32_t background_rgba;
    uint32_t frame_rgba;
    double frame_width;       /* logical pixels */
    uint32_t border_rgba;     /* default cell border */
    uint32_t reserved1;
    double border_width;      /* logical pixels */
} ntf_table_update_v1;

typedef struct ntf_bar_style_update_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    int64_t bar_index;
    uint32_t flags;        /* bit 0=body, 1=wick, 2=border, 3=background */
    uint32_t body_rgba;
    uint32_t wick_rgba;
    uint32_t border_rgba;
    uint32_t background_rgba;
} ntf_bar_style_update_v1;

typedef struct ntf_alert_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t severity;
    uint32_t reserved0;
    uint64_t alert_id;
    int64_t timestamp_ms;
    int64_t bar_index;
    ntf_string_view_v1 key;
    ntf_string_view_v1 message;
} ntf_alert_event_v1;

#define NTF_ORDER_REDUCE_ONLY       (1u << 0)
#define NTF_ORDER_HAS_LIMIT_PRICE  (1u << 1)
#define NTF_ORDER_HAS_STOP_PRICE   (1u << 2)

typedef struct ntf_order_intent_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t action;       /* 1=entry, 2=close, 3=cancel, 4=modify */
    uint32_t side;         /* 1=buy/long, 2=sell/short */
    uint32_t order_type;   /* 1=market, 2=limit, 3=stop, 4=stop-limit */
    uint32_t time_in_force; /* 1=DAY, 2=GTC, 3=IOC */
    uint32_t flags;
    uint64_t order_id;
    uint64_t parent_order_id;
    double quantity;
    double limit_price;
    double stop_price;
    ntf_string_view_v1 entry_id;
    ntf_string_view_v1 exit_id;
    ntf_string_view_v1 oca_group;
} ntf_order_intent_v1;

typedef struct ntf_diagnostic_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t severity;
    int32_t code;
    int64_t timestamp_ms;
    int64_t bar_index;
    ntf_string_view_v1 component;
    ntf_string_view_v1 message;
} ntf_diagnostic_event_v1;

typedef struct ntf_run_status_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t state;        /* 1=ready, 2=running, 3=paused, 4=completed, 5=failed */
    int32_t code;
    ntf_string_view_v1 message;
} ntf_run_status_event_v1;

typedef struct ntf_execution_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t side;          /* NTF_ORDER_SIDE_* */
    uint32_t reason;        /* NTF_EXEC_* */
    uint64_t order_id;
    uint64_t trade_id;
    int64_t timestamp_ms;
    int64_t bar_index;
    double quantity;
    double price;           /* after slippage */
    double fee;             /* account currency */
    double slippage;        /* price units, adverse is positive */
    ntf_string_view_v1 entry_id;
    ntf_string_view_v1 exit_id;
} ntf_execution_event_v1;

typedef struct ntf_price_histogram_row_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    double price_low;
    double price_high;
    double value_a;
    double value_b;
} ntf_price_histogram_row_v1;

#define NTF_HIST_POC_PRESENT        (1u << 0)
#define NTF_HIST_VALUE_AREA_PRESENT (1u << 1)
#define NTF_HIST_GROW_FROM_END      (1u << 2)

typedef struct ntf_price_histogram_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    uint32_t operation;       /* NTF_DRAW_CREATE / _REPLACE / _DELETE */
    uint32_t flags;           /* NTF_HIST_* */
    uint64_t object_id;
    uint64_t pane_id;
    int64_t time_start_ms;
    int64_t time_end_ms;
    double width_fraction;    /* (0, 1] */
    uint64_t row_count;
    const ntf_price_histogram_row_v1* rows;
    uint32_t rgba_a;
    uint32_t rgba_b;
    double poc_price;         /* valid with NTF_HIST_POC_PRESENT */
    double value_area_low;    /* valid with NTF_HIST_VALUE_AREA_PRESENT */
    double value_area_high;
    uint32_t poc_rgba;
    uint32_t value_area_rgba;
} ntf_price_histogram_v1;

typedef union ntf_output_payload_v1 {
    ntf_plot_update_v1 plot_update;
    ntf_drawing_event_v1 drawing;
    ntf_alert_event_v1 alert;
    ntf_order_intent_v1 order_intent;
    ntf_diagnostic_event_v1 diagnostic;
    ntf_run_status_event_v1 run_status;
    ntf_plot_fill_v1 plot_fill;
    ntf_table_update_v1 table_update;
    ntf_bar_style_update_v1 bar_style;
    ntf_execution_event_v1 execution;
    ntf_price_histogram_v1 price_histogram;
    uint64_t reserved_for_abi_growth[64];
} ntf_output_payload_v1;

typedef struct ntf_output_event_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    ntf_output_event_type_v1 event_type;
    uint32_t flags;
    uint64_t output_sequence;
    uint64_t frame_revision;
    int64_t bar_index;
    ntf_output_payload_v1 payload;
} ntf_output_event_v1;

typedef int32_t (NTF_CALL *ntf_log_fn_v1)(
    void* host_user_data, uint32_t level, ntf_string_view_v1 message);
typedef int32_t (NTF_CALL *ntf_emit_output_fn_v1)(
    void* host_user_data, const ntf_output_event_v1* output_event,
    ntf_error_v1* callback_error);

typedef struct ntf_host_api_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    void* host_user_data;
    ntf_log_fn_v1 log;              /* optional; never call when NULL */
    ntf_emit_output_fn_v1 emit_output; /* required */
} ntf_host_api_v1;

typedef int32_t (NTF_CALL *ntf_create_fn_v1)(
    const ntf_host_api_v1* host, ntf_study_handle** out_handle,
    ntf_error_v1* error);
typedef int32_t (NTF_CALL *ntf_configure_fn_v1)(
    ntf_study_handle* handle, ntf_string_view_v1 config_json,
    ntf_error_v1* error);
typedef int32_t (NTF_CALL *ntf_on_event_fn_v1)(
    ntf_study_handle* handle, const ntf_event_v1* event,
    ntf_error_v1* error);
typedef int32_t (NTF_CALL *ntf_reset_fn_v1)(
    ntf_study_handle* handle, uint32_t reset_reason, ntf_error_v1* error); /* NTF_RESET_* */
typedef void (NTF_CALL *ntf_destroy_fn_v1)(ntf_study_handle* handle);
typedef const char* (NTF_CALL *ntf_plugin_name_fn_v1)(void);
typedef uint32_t (NTF_CALL *ntf_plugin_version_fn_v1)(void);
/* JSON study descriptor (schema docs/api/schemas/plugin_descriptor_v1.json): study id,
   version, kind, input schema, panes, plot/fill/level/alert-condition declarations. */
typedef int32_t (NTF_CALL *ntf_describe_fn_v1)(
    ntf_study_handle* handle, ntf_string_view_v1* out_descriptor_json, ntf_error_v1* error);
/* JSON strategy report (schema docs/api/schemas/strategy_report_v1.json). */
typedef int32_t (NTF_CALL *ntf_get_report_fn_v1)(
    ntf_study_handle* handle, ntf_string_view_v1* out_report_json, ntf_error_v1* error);

typedef struct ntf_plugin_api_v1 {
    uint32_t struct_size;
    uint32_t abi_version;
    ntf_plugin_name_fn_v1 plugin_name;       /* NUL-terminated UTF-8, static plugin-owned */
    ntf_plugin_version_fn_v1 plugin_version;
    ntf_create_fn_v1 create;
    ntf_describe_fn_v1 describe;
    ntf_configure_fn_v1 configure;
    ntf_on_event_fn_v1 on_event;
    ntf_reset_fn_v1 reset;
    ntf_get_report_fn_v1 get_report;         /* Indicator studies return UNSUPPORTED_FEATURE */
    ntf_destroy_fn_v1 destroy;
} ntf_plugin_api_v1;

NTF_EXTERN_C NTF_API int32_t NTF_CALL ntf_get_plugin_api_v1(
    uint32_t requested_abi_version, const ntf_plugin_api_v1** out_api,
    ntf_error_v1* error);

/* Layout checks: the header ends with one static assertion per struct. */
#ifdef __cplusplus
  #define NTF_STATIC_ASSERT(cond, msg) static_assert(cond, msg)
#else
  #define NTF_STATIC_ASSERT(cond, msg) _Static_assert(cond, msg)
#endif
NTF_STATIC_ASSERT(sizeof(ntf_string_view_v1) == 24, "ntf_string_view_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_bar_v1) == 128, "ntf_bar_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_error_v1) == 64, "ntf_error_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_tick_v1) == 72, "ntf_tick_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_input_payload_v1) == 128, "ntf_input_payload_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_event_v1) == 160, "ntf_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_chart_point_v1) == 48, "ntf_chart_point_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_plot_update_v1) == 56, "ntf_plot_update_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_drawing_event_v1) == 168, "ntf_drawing_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_plot_fill_v1) == 56, "ntf_plot_fill_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_table_cell_v1) == 96, "ntf_table_cell_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_table_update_v1) == 88, "ntf_table_update_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_bar_style_update_v1) == 40, "ntf_bar_style_update_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_alert_event_v1) == 88, "ntf_alert_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_order_intent_v1) == 144, "ntf_order_intent_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_diagnostic_event_v1) == 80, "ntf_diagnostic_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_run_status_event_v1) == 40, "ntf_run_status_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_execution_event_v1) == 128, "ntf_execution_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_price_histogram_row_v1) == 40, "ntf_price_histogram_row_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_price_histogram_v1) == 112, "ntf_price_histogram_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_output_payload_v1) == 512, "ntf_output_payload_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_output_event_v1) == 552, "ntf_output_event_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_host_api_v1) == 32, "ntf_host_api_v1 layout");
NTF_STATIC_ASSERT(sizeof(ntf_plugin_api_v1) == 80, "ntf_plugin_api_v1 layout");

#endif /* NTF_ABI_V1_H */
