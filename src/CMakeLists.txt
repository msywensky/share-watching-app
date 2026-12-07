# SPDX-License-Identifier: Apache-2.0
# Share Watching App modules. Link dependencies enforce the layering of design section 4.1.

add_compile_definitions(QT_NO_KEYWORDS)

function(swa_module name)
  cmake_parse_arguments(ARG "" "" "SOURCES;DEPS" ${ARGN})
  add_library(${name} STATIC ${ARG_SOURCES})
  target_include_directories(${name} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${name} PUBLIC ${ARG_DEPS})
endfunction()

# L0
swa_module(swa_base SOURCES base/types.cpp base/base.cpp base/base.hpp base/types.hpp
  DEPS Qt6::Core trading_core)
if(WIN32)
  target_link_libraries(swa_base PUBLIC advapi32)
endif()
# L1
swa_module(swa_hub SOURCES hub/hub.cpp hub/hub.hpp DEPS swa_base)
# L2
swa_module(swa_store SOURCES store/db.cpp store/stores.cpp store/db.hpp store/stores.hpp DEPS swa_base swa_sqlite3)
swa_module(swa_eodhd SOURCES eodhd/eodhd.cpp eodhd/eodhd.hpp DEPS swa_market swa_hub swa_store Qt6::Network Qt6::WebSockets Qt6::Concurrent)
# L3 (calendars, master) and L3.5 (demo provider)
swa_module(swa_market SOURCES market/market.cpp market/market.hpp market/providers.hpp
  market/broker.cpp market/broker.hpp market/symbology.cpp market/symbology.hpp
  market/black_scholes.cpp market/black_scholes.hpp market/net.cpp market/net.hpp
  market/reconnect.cpp market/reconnect.hpp DEPS swa_hub swa_store Qt6::Network Qt6::Concurrent)
swa_module(swa_demo SOURCES demo/demo.cpp demo/demo.hpp DEPS swa_market Qt6::Concurrent)
# L4
swa_module(swa_history SOURCES history/history.cpp history/transforms.cpp history/history.hpp history/transforms.hpp
  DEPS swa_market Qt6::Concurrent)
swa_module(swa_fx SOURCES fx/fx.cpp fx/fx.hpp DEPS swa_history)
# Other free market-data sources that fill intraday gaps (design section 5.8)
swa_module(swa_sources SOURCES sources/sources.cpp sources/sources.hpp DEPS swa_store Qt6::Network)
# L5
swa_module(swa_indicators SOURCES indicators/indicators.cpp indicators/indicators.hpp DEPS swa_history)
# L6
swa_module(swa_scripting SOURCES scripting/scripting.cpp scripting/scripting.hpp DEPS swa_store trading_core)
get_filename_component(SWA_NINJA_PATH "${CMAKE_MAKE_PROGRAM}" ABSOLUTE)
target_compile_definitions(swa_scripting PRIVATE
  SWA_SDK_CXX_COMPILER="${CMAKE_CXX_COMPILER}" SWA_SDK_C_COMPILER="${CMAKE_C_COMPILER}"
  SWA_CMAKE_COMMAND="${CMAKE_COMMAND}" SWA_NINJA_COMMAND="${SWA_NINJA_PATH}")
swa_module(swa_portfolio SOURCES portfolio/portfolio.cpp portfolio/portfolio.hpp DEPS swa_fx)
swa_module(swa_chart SOURCES chart/chart_types.cpp chart/chart_view.cpp chart/chart_types.hpp chart/chart_view.hpp
  DEPS swa_history Qt6::Widgets)
# L7
swa_module(swa_ui SOURCES ui/dialogs.cpp ui/panels.cpp ui/chart_window.cpp ui/script_editor.cpp ui/main_window.cpp
  ui/app_context.hpp ui/dialogs.hpp ui/panels.hpp ui/chart_window.hpp ui/script_editor.hpp ui/main_window.hpp
  DEPS swa_chart swa_indicators swa_scripting swa_portfolio swa_eodhd swa_sources ads::qtadvanceddocking-qt6 Qt6::Widgets)
# L8: composition root
add_library(swa_app_lib STATIC app/live.cpp app/live.hpp)
target_include_directories(swa_app_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(swa_app_lib PUBLIC swa_ui swa_demo swa_eodhd)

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
#   share/swa/{tzdata, aliases.json}   resources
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
