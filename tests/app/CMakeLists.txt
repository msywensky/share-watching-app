# SPDX-License-Identifier: Apache-2.0
add_executable(swa_tests
  test_main.cpp
  test_support.hpp
  test_base.cpp
  test_format.cpp
  test_settings.cpp
  test_columns.cpp
  test_market.cpp
  test_history.cpp test_vwap.cpp test_analysis.cpp
  test_live.cpp
  test_portfolio.cpp
  test_scripting.cpp
  test_ui.cpp
  test_alpaca.cpp
  test_alpaca_trading.cpp
  test_options.cpp
  test_ibproto.cpp
  test_ib.cpp
  test_ib_data.cpp
  test_ib_options.cpp
  test_ib_account.cpp
  test_ib_measure.cpp
  test_order_state.cpp restart_equivalence.hpp
  test_trading.cpp test_trading_fixes.cpp test_stop_orders.cpp test_brackets.cpp test_trading_ui.cpp test_broker_conformance.cpp test_ib_orders.cpp test_trading_bench.cpp
  test_ib_support.hpp
  test_trades.cpp test_trades_engine.cpp test_trades_service.cpp test_trades_rebuild.cpp test_trades_ui.cpp test_chart_trades.cpp test_chart_orders.cpp test_chart_bracket.cpp test_chart_working.cpp test_chart_feed.cpp test_watchlist_chart.cpp test_watchlist_analysis.cpp watchlist_rig.hpp test_option_bracket.cpp test_quick_trade_tpsl.cpp test_add_exits.cpp trades_rig.hpp
  test_perf.cpp)
target_compile_definitions(swa_tests PRIVATE QT_NO_KEYWORDS SWA_TEST_MODULE_SUFFIX="${CMAKE_SHARED_MODULE_SUFFIX}")
target_link_libraries(swa_tests PRIVATE swa_app_lib swa_ib swa_ibproto swa_trades swa_analysis swa_catch2_nomain)
target_compile_definitions(swa_tests PRIVATE SWA_TEST_TZDATA="${PROJECT_SOURCE_DIR}/resources/tzdata")
add_test(NAME swa_tests COMMAND swa_tests)
set_tests_properties(swa_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
# The [perf] tests (hidden from the default run): four load cases at 5,000 messages a second for 60 s each (the hub's
# two, the trade history page's and the watchlist chart's), and two measurements of the trade history over many fills.
add_test(NAME swa_perf COMMAND swa_tests "[perf]")
set_tests_properties(swa_perf PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;SWA_PERF_SECONDS=60" LABELS perf TIMEOUT 600)
