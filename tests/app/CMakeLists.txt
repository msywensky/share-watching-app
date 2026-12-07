# SPDX-License-Identifier: Apache-2.0
add_executable(swa_tests test_app.cpp)
target_compile_definitions(swa_tests PRIVATE QT_NO_KEYWORDS SWA_TEST_MODULE_SUFFIX="${CMAKE_SHARED_MODULE_SUFFIX}")
target_link_libraries(swa_tests PRIVATE swa_app_lib swa_catch2_nomain)
target_compile_definitions(swa_tests PRIVATE SWA_TEST_TZDATA="${PROJECT_SOURCE_DIR}/resources/tzdata")
add_test(NAME swa_tests COMMAND swa_tests)
set_tests_properties(swa_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
