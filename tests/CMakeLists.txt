# SPDX-License-Identifier: Apache-2.0

# ------------------------------------------------------------------ framework tests
# Test plugins are built from the built-in indicator sources with the same helper user scripts use.
set(NTF_TEST_PLUGIN_DIR ${CMAKE_BINARY_DIR}/test-plugins)
foreach(ind ma vwap atr rsi session_open volume_profile lsf macd)
  ntf_add_study_plugin(test_swa_${ind} SOURCES ${PROJECT_SOURCE_DIR}/indicators/swa_${ind}/plugin.cpp INDICATOR_PROFILE)
  set_target_properties(test_swa_${ind} PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${NTF_TEST_PLUGIN_DIR})
  list(APPEND NTF_TEST_PLUGINS test_swa_${ind})
endforeach()

add_executable(ntf_tests
  framework/test_ta.cpp
  framework/test_runtime.cpp
  framework/test_time.cpp
  framework/test_builtins.cpp)
target_link_libraries(ntf_tests PRIVATE trading_core swa_catch2)
target_include_directories(ntf_tests PRIVATE ${PROJECT_SOURCE_DIR}/indicators ${CMAKE_CURRENT_SOURCE_DIR}/framework)
target_compile_definitions(ntf_tests PRIVATE
  NTF_TEST_TZDATA="${PROJECT_SOURCE_DIR}/resources/tzdata"
  NTF_TEST_PLUGIN_DIR="${NTF_TEST_PLUGIN_DIR}"
  NTF_TEST_MODULE_SUFFIX="${CMAKE_SHARED_MODULE_SUFFIX}")
if(MINGW)
  target_link_options(ntf_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()
add_dependencies(ntf_tests ${NTF_TEST_PLUGINS})
add_test(NAME ntf_tests COMMAND ntf_tests)

# ------------------------------------------------------------------ application tests
if(SWA_BUILD_APP AND TARGET swa_app_lib)
  add_subdirectory(app)
endif()
