#!/usr/bin/env bash
# Linux build (Ubuntu 24.04 or similar): ./buildlinux.sh [test] [extra cmake options]. Needs Qt 6.8 with Qt WebSockets (QT_DIR, or on PATH via
# CMAKE_PREFIX_PATH), a C++20 compiler, CMake, Ninja, and libsecret for the keychain:
#   sudo apt install build-essential cmake ninja-build pkg-config libsecret-1-dev \
#                    libgl1-mesa-dev libxkbcommon-dev libxcb-cursor0
# QtKeychain is used from the system when found (libqt6keychain1 / qtkeychain-qt6-dev), otherwise
# fetched and built (pass -DSWA_QTKEYCHAIN=OFF to keep secrets in session memory only).
set -euo pipefail
cd "$(dirname "$0")"
run_tests=0
if [[ "${1:-}" == "test" ]]; then run_tests=1; shift; fi
prefix=()
if [[ -n "${QT_DIR:-}" ]]; then prefix=(-DCMAKE_PREFIX_PATH="$QT_DIR"); fi
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "${prefix[@]}" "$@"
cmake --build build
if [[ $run_tests == 1 ]]; then QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -LE perf; fi
echo "Built: build/bin/ShareWatchingApp   (try: --demo)"
