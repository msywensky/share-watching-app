# SPDX-License-Identifier: Apache-2.0
# Share Watching App modules. Link dependencies enforce the layering of design section 4.1.

add_compile_definitions(QT_NO_KEYWORDS)

function(swa_module name)
  cmake_parse_arguments(ARG "" "" "SOURCES;DEPS" ${ARGN})
  add_library(${name} STATIC ${ARG_SOURCES})
  target_include_directories(${name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${name} PUBLIC ${ARG_DEPS})
endfunction()

# OS keychain on Linux and macOS (docs/ib-alpaca-trading-plan.md, Phase 2 item 3): QtKeychain
# (BSD-3-Clause), linked statically. AUTO uses an installed Qt6Keychain package if there is one,
# otherwise builds the pinned release from source (Linux needs libsecret-1-dev and pkg-config).
# OFF keeps secrets for the session only (with the environment-variable fallback). Windows always
# uses Credential Manager directly.
set(SWA_QTKEYCHAIN AUTO CACHE STRING "OS keychain on Linux/macOS: AUTO, FETCH or OFF")
set(SWA_HAVE_QTKEYCHAIN OFF)
if(NOT WIN32 AND NOT SWA_QTKEYCHAIN STREQUAL "OFF")
  if(SWA_QTKEYCHAIN STREQUAL "AUTO")
    find_package(Qt6Keychain CONFIG QUIET)
  endif()
  if(TARGET Qt6Keychain::Qt6Keychain)
    set(SWA_QTKEYCHAIN_TARGET Qt6Keychain::Qt6Keychain)
  else()
    include(FetchContent)
    FetchContent_Declare(qtkeychain
      URL https://github.com/frankosterfeld/qtkeychain/archive/refs/tags/0.15.0.tar.gz
      URL_HASH SHA256=f4254dc8f0933b06d90672d683eab08ef770acd8336e44dfa030ce041dc2ca22)
    set(BUILD_WITH_QT6 ON)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_TRANSLATIONS OFF)
    set(BUILD_TEST_APPLICATION OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    FetchContent_MakeAvailable(qtkeychain)
    # QtKeychain's own sources use `emit`; the project-wide QT_NO_KEYWORDS must not reach them
    # (GCC/Clang only here: the -U comes after the -D on the command line).
    target_compile_options(qt6keychain PRIVATE -UQT_NO_KEYWORDS)
    unset(BUILD_SHARED_LIBS)
    unset(CMAKE_POSITION_INDEPENDENT_CODE)
    set(SWA_QTKEYCHAIN_TARGET qt6keychain)
  endif()
  set(SWA_HAVE_QTKEYCHAIN ON)
  message(STATUS "OS keychain: QtKeychain (${SWA_QTKEYCHAIN_TARGET})")
endif()

# L0
set(_swa_base_sources base/types.cpp base/base.cpp base/activity.cpp base/base.hpp base/types.hpp
  base/format.cpp base/format.hpp
  base/activity.hpp base/inflight.hpp)
if(APPLE)
  list(APPEND _swa_base_sources base/activity_mac.mm)
endif()
swa_module(swa_base SOURCES ${_swa_base_sources} DEPS Qt6::Core trading_core)
if(WIN32)
  target_link_libraries(swa_base PUBLIC advapi32)
endif()
if(APPLE)
  target_link_libraries(swa_base PUBLIC "-framework Foundation")
endif()
if(SWA_HAVE_QTKEYCHAIN)
  target_link_libraries(swa_base PRIVATE ${SWA_QTKEYCHAIN_TARGET})
  target_compile_definitions(swa_base PRIVATE SWA_HAVE_QTKEYCHAIN)
endif()
# L1
swa_module(swa_hub SOURCES hub/hub.cpp hub/hub.hpp DEPS swa_base)
# L2
swa_module(swa_store SOURCES store/db.cpp store/stores.cpp store/setting_keys.cpp store/db.hpp store/stores.hpp store/setting_keys.hpp DEPS swa_base swa_sqlite3)
# L3 (calendars, master) and L3.5 (demo provider)
swa_module(swa_market SOURCES market/market.cpp market/market.hpp market/providers.hpp
  market/broker.cpp market/broker.hpp market/symbology.cpp market/symbology.hpp
  market/black_scholes.cpp market/black_scholes.hpp market/net.cpp market/net.hpp
  market/reconnect.cpp market/reconnect.hpp market/live_alloc.cpp market/live_alloc.hpp
  market/msgpack.cpp market/msgpack.hpp market/sip.cpp market/sip.hpp market/registry.cpp market/registry.hpp market/nasdaq.cpp market/nasdaq.hpp
  market/message_bucket.cpp market/message_bucket.hpp
  DEPS swa_hub swa_store Qt6::Network Qt6::Concurrent)
swa_module(swa_demo SOURCES demo/demo.cpp demo/demo.hpp demo/demo_broker.cpp demo/demo_broker.hpp DEPS swa_market Qt6::Concurrent)
# L3.5: IB adapters (client, pacer, contracts, providers) on the protocol core
swa_module(swa_ib SOURCES ib/ib_orders.hpp ib/ib_orders.cpp ib/ib.hpp ib/ib_client.hpp ib/ib_client.cpp ib/ib_entry.cpp ib/ib_pacer.hpp ib/ib_pacer.cpp ib/ib_contracts.hpp ib/ib_contracts.cpp
  ib/ib_history.hpp ib/ib_history.cpp ib/ib_live.hpp ib/ib_live.cpp ib/ib_symbols.hpp ib/ib_symbols.cpp
  ib/ib_options.hpp ib/ib_options.cpp ib/ib_account.hpp ib/ib_account.cpp DEPS swa_market swa_ibproto Qt6::Network)
# L3.5: Alpaca market data (REST + WebSocket stream)
swa_module(swa_alpaca SOURCES alpaca/alpaca.hpp alpaca/alpaca_providers.hpp alpaca/alpaca_rest.cpp alpaca/alpaca_history.cpp
  alpaca/alpaca_live.cpp alpaca/alpaca_options.cpp alpaca/alpaca_entry.cpp alpaca/alpaca_trading.hpp alpaca/alpaca_trading.cpp
  DEPS swa_market Qt6::WebSockets Qt6::Concurrent)
# L3.5: IB protocol core (decision 0010). Qt only: it links neither swa_base nor swa_market, so it can
# be moved to its own repository later. The check below keeps it that way.
swa_module(swa_ibproto SOURCES ibproto/ib_wire.cpp ibproto/ib_wire.hpp ibproto/ib_messages.cpp ibproto/ib_messages.hpp
  ibproto/ib_messages_ref.cpp ibproto/ib_messages_market.cpp ibproto/ib_messages_account.cpp ibproto/ib_messages_orders.cpp ibproto/ib_errors.cpp ibproto/ib_errors.hpp ibproto/ib_connection.cpp ibproto/ib_connection.hpp
  DEPS Qt6::Core Qt6::Network)
get_target_property(_ibproto_deps swa_ibproto LINK_LIBRARIES)
foreach(_dep IN LISTS _ibproto_deps)
  if(NOT _dep MATCHES "^Qt6::")
    message(FATAL_ERROR "swa_ibproto may link Qt only, but it links ${_dep} (decision 0010)")
  endif()
endforeach()
# L4
swa_module(swa_history SOURCES history/history.cpp history/transforms.cpp history/history.hpp history/transforms.hpp
  DEPS swa_market Qt6::Concurrent)
swa_module(swa_options SOURCES options/options.cpp options/options.hpp DEPS swa_market)
# L5: the readings of the Analysis tab, pure functions (decision 0025). It uses the bar helpers of swa_history only.
swa_module(swa_analysis SOURCES analysis/analysis.cpp analysis/analysis.hpp DEPS swa_history)
# L5
swa_module(swa_indicators SOURCES indicators/indicators.cpp indicators/indicators.hpp DEPS swa_history)
# L6
swa_module(swa_scripting SOURCES scripting/scripting.cpp scripting/scripting.hpp DEPS swa_store trading_core)
get_filename_component(SWA_NINJA_PATH "${CMAKE_MAKE_PROGRAM}" ABSOLUTE)
target_compile_definitions(swa_scripting PRIVATE
  SWA_SDK_CXX_COMPILER="${CMAKE_CXX_COMPILER}" SWA_SDK_C_COMPILER="${CMAKE_C_COMPILER}"
  SWA_CMAKE_COMMAND="${CMAKE_COMMAND}" SWA_NINJA_COMMAND="${SWA_NINJA_PATH}")
swa_module(swa_portfolio SOURCES portfolio/portfolio.cpp portfolio/portfolio.hpp DEPS swa_history)
swa_module(swa_trading SOURCES trading/journal.cpp trading/journal.hpp trading/order_service.cpp trading/order_service.hpp
  trading/order_state.cpp trading/order_state.hpp
  DEPS swa_market)
# L6, above the order path: the trade history (docs/trade-history-plan.md, decision 0015). It reads the journal through
# swa_trading; nothing on the order path links it, so no order check can read its results.
swa_module(swa_trades SOURCES trades/round_trips.cpp trades/round_trips.hpp trades/trade_history.cpp trades/trade_history.hpp
  trades/chart_trades.cpp trades/chart_trades.hpp trades/rebuild.cpp trades/rebuild.hpp
  DEPS swa_trading)
swa_module(swa_chart SOURCES chart/chart_types.cpp chart/chart_view.cpp chart/chart_types.hpp chart/chart_view.hpp
  DEPS swa_history Qt6::Widgets)
# L7
swa_module(swa_ui SOURCES ui/dialogs.cpp ui/panels.cpp ui/chart_window.cpp ui/script_editor.cpp ui/main_window.cpp ui/live_table_model.cpp ui/live_table_model.hpp ui/ui_font.cpp ui/ui_font.hpp ui/format.cpp ui/format.hpp ui/link_button.cpp ui/link_button.hpp ui/chart_prefs.cpp ui/chart_prefs.hpp ui/option_chain.cpp ui/option_chain.hpp ui/portfolio_panel.cpp ui/portfolio_panel.hpp ui/column_chooser.cpp ui/column_chooser.hpp
  ui/order_form.cpp ui/order_form.hpp ui/order_ticket.cpp ui/order_ticket.hpp ui/option_picker.cpp ui/option_picker.hpp ui/quick_trade.cpp ui/quick_trade.hpp ui/orders_panel.cpp ui/orders_panel.hpp
  ui/trade_history_panel.cpp ui/trade_history_panel.hpp ui/chart_trades.cpp ui/chart_trades.hpp ui/chart_orders.cpp ui/chart_orders.hpp ui/chart_bracket.cpp ui/chart_bracket.hpp ui/option_bracket_draft.cpp ui/option_bracket_draft.hpp ui/chart_working.cpp ui/chart_working.hpp ui/symbol_feed.cpp ui/symbol_feed.hpp ui/chart_feed.cpp ui/chart_feed.hpp ui/chart_studies.cpp ui/chart_studies.hpp ui/symbol_header.cpp ui/symbol_header.hpp ui/watchlist_chart.cpp ui/watchlist_chart.hpp ui/analysis_feed.cpp ui/analysis_feed.hpp ui/analysis_text.cpp ui/analysis_text.hpp ui/analysis_widgets.cpp ui/analysis_widgets.hpp ui/watchlist_analysis.cpp ui/watchlist_analysis.hpp ui/watchlist_details.cpp ui/watchlist_details.hpp ui/elided_label.hpp ui/pnl_style.cpp ui/pnl_style.hpp ui/pnl_calendar.cpp ui/pnl_calendar.hpp ui/pnl_charts.cpp ui/pnl_charts.hpp ui/flow_layout.hpp
  ui/app_context.hpp ui/dialogs.hpp ui/panels.hpp ui/chart_window.hpp ui/script_editor.hpp ui/main_window.hpp
  DEPS swa_analysis swa_chart swa_indicators swa_scripting swa_portfolio swa_trading swa_trades swa_options ads::qtadvanceddocking-qt6 Qt6::Widgets)
# L8: composition root
add_library(swa_app_lib STATIC app/live.cpp app/live.hpp)
target_include_directories(swa_app_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(swa_app_lib PUBLIC swa_ui swa_demo swa_alpaca swa_ib swa_trades)

add_executable(swa app/main.cpp)
target_link_libraries(swa PRIVATE swa_app_lib)
set_target_properties(swa PROPERTIES OUTPUT_NAME "ShareWatchingApp")
add_dependencies(swa trading_core)

# Deploy the Qt runtime next to the executable (LGPL: dynamically linked).
get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
find_program(SWA_WINDEPLOYQT windeployqt HINTS "${_qt_bin}")
if(WIN32 AND SWA_WINDEPLOYQT)
  add_custom_command(TARGET swa POST_BUILD
    COMMAND "${SWA_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw --no-quick-import
            --dir "$<TARGET_FILE_DIR:swa>" "$<TARGET_FILE:swa>"
    COMMENT "windeployqt: copying the Qt runtime (dynamic, LGPL)" VERBATIM)
endif()

# ---------------------------------------------------------------- self-contained bin folder
# Everything the app reads at run time sits beside the executable, so bin can be copied to another
# PC and run as it is (base::Paths never looks in the source tree):
#   share/swa/tzdata                   resources
#   share/swa/indicators               built-in indicator sources (shown in the script editor)
#   share/swa/templates                templates for new scripts
#   share/swa/plugins                  built-in indicator modules, for PCs without a C++ toolchain
#   sdk/                               relocatable indicator SDK (component "sdk")
# The plugins are built from the bundled sources against the bundled SDK, with the same cmake
# steps the app's BuildService runs, so the indicator pipeline and the SDK are exercised as shipped.
# Runs on every build; each step only copies or rebuilds what changed.
add_custom_target(swa_bundle ALL
  COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${PROJECT_SOURCE_DIR}/resources" "$<TARGET_FILE_DIR:swa>/share/swa"
  COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${PROJECT_SOURCE_DIR}/indicators" "$<TARGET_FILE_DIR:swa>/share/swa/indicators"
  COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${PROJECT_SOURCE_DIR}/sdk/templates" "$<TARGET_FILE_DIR:swa>/share/swa/templates"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/LICENSE" "${PROJECT_SOURCE_DIR}/NOTICE"
          "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" "$<TARGET_FILE_DIR:swa>"
  COMMAND ${CMAKE_COMMAND} --install "${CMAKE_BINARY_DIR}" --component sdk --prefix "$<TARGET_FILE_DIR:swa>"
  COMMAND ${CMAKE_COMMAND} "-DBIN=$<TARGET_FILE_DIR:swa>" "-DWORK=${CMAKE_BINARY_DIR}/bundle-plugins"
          "-DSRC=${PROJECT_SOURCE_DIR}/indicators"
          "-DCXX=${CMAKE_CXX_COMPILER}" "-DCC=${CMAKE_C_COMPILER}" "-DMAKE=${SWA_NINJA_PATH}"
          -P "${PROJECT_SOURCE_DIR}/packaging/bundle_plugins.cmake"
  COMMENT "Bundling resources, indicator SDK and built-in indicator modules into bin"
  VERBATIM)
add_dependencies(swa_bundle swa trading_core)

install(TARGETS swa RUNTIME DESTINATION bin)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/indicators/ DESTINATION share/swa/indicators)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/resources/ DESTINATION share/swa)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/sdk/templates/ DESTINATION share/swa/templates)

# The test runners use Qt's offscreen platform, which windeployqt does not deploy.
if(WIN32 AND EXISTS "${_qt_bin}/../plugins/platforms/qoffscreen.dll")
  add_custom_command(TARGET swa POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:swa>/platforms"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_qt_bin}/../plugins/platforms/qoffscreen.dll" "$<TARGET_FILE_DIR:swa>/platforms/"
    VERBATIM)
endif()
