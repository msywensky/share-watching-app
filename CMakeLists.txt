# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.24)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt" SWA_VERSION LIMIT_COUNT 1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/version.txt")
project(ShareWatchingApp VERSION ${SWA_VERSION} LANGUAGES C CXX)
if(APPLE)
  enable_language(OBJCXX)  # base/activity_mac.mm (App Nap assertion), QtKeychain's Keychain backend
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SWA_BUILD_APP "Build the Share Watching App (needs Qt 6)" ON)
option(SWA_BUILD_TESTS "Build unit and integration tests" ON)

# All executables and DLLs land in one directory so the app runs from the build tree.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

if(MINGW OR CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
endif()

add_subdirectory(third_party)
add_subdirectory(framework)

if(SWA_BUILD_APP)
  find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets Network WebSockets Concurrent)
  set(CMAKE_AUTOMOC ON)
  set(CMAKE_AUTORCC ON)
  # Qt Advanced Docking System (LGPL-2.1): always a shared library (dynamic linking).
  set(ADS_VERSION 4.5.0 CACHE STRING "" FORCE)
  set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(BUILD_STATIC OFF CACHE BOOL "" FORCE)
  list(APPEND CMAKE_MODULE_PATH ${PROJECT_SOURCE_DIR}/third_party/ads/cmake/modules)
  add_subdirectory(third_party/ads EXCLUDE_FROM_ALL)
  set_target_properties(qtadvanceddocking-qt6 PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
    ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
  add_subdirectory(src)
endif()

if(SWA_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# Windows version information and application manifest for every executable.
function(swa_win_resources target description)
  if(NOT WIN32)
    return()
  endif()
  set(SWA_DESCRIPTION "${description}")
  set(SWA_INTERNAL "${target}")
  set(SWA_MANIFEST "${PROJECT_SOURCE_DIR}/packaging/windows/swa.manifest")
  configure_file(${PROJECT_SOURCE_DIR}/packaging/windows/swa.rc.in ${CMAKE_CURRENT_BINARY_DIR}/${target}_res.rc @ONLY)
  target_sources(${target} PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/${target}_res.rc)
  # The .rc embeds the manifest; stop the MSVC linker embedding a second one (CVT1100).
  if(MSVC)
    target_link_options(${target} PRIVATE /MANIFEST:NO)
  endif()
endfunction()
if(TARGET swa)
  swa_win_resources(swa "Share Watching App")
endif()
if(TARGET ntf_tests)
  swa_win_resources(ntf_tests "Share Watching App framework tests")
endif()
if(TARGET swa_tests)
  swa_win_resources(swa_tests "Share Watching App tests")
endif()
