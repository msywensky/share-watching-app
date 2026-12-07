# SPDX-License-Identifier: Apache-2.0
add_executable(swa_tests
  test_main.cpp
  test_support.hpp
  test_base.cpp
  test_market.cpp
  test_history.cpp
  test_live.cpp
  test_portfolio.cpp
  test_scripting.cpp
  test_ui.cpp
  # EODHD era: these three are deleted in Phase 1 of docs/ib-alpaca-trading-plan.md
  test_eodhd.cpp
  test_sources.cpp
  test_fx.cpp)
target_compile_definitions(swa_tests PRIVATE QT_NO_KEYWORDS SWA_TEST_MODULE_SUFFIX="${CMAKE_SHARED_MODULE_SUFFIX}")
target_link_libraries(swa_tests PRIVATE swa_app_lib swa_catch2_nomain)
target_compile_definitions(swa_tests PRIVATE SWA_TEST_TZDATA="${PROJECT_SOURCE_DIR}/resources/tzdata")
add_test(NAME swa_tests COMMAND swa_tests)
set_tests_properties(swa_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
