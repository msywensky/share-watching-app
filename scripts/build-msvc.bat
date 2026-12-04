@echo off
rem SPDX-License-Identifier: Apache-2.0
rem Builds the app with MSVC (Visual Studio Build Tools) and Ninja into build-msvc\.
rem
rem Needs these environment variables:
rem   VCVARS   full path to vcvars64.bat, e.g.
rem            C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat
rem   VSCMAKE  Visual Studio's CMake folder (holding CMake\bin and Ninja), e.g.
rem            C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake
rem Optional:
rem   SWA_QT_DIR  Qt for MSVC 64-bit (default C:\Qt\6.8.3\msvc2022_64)
rem
rem Usage: scripts\build-msvc.bat            configure (first time) and build
rem        scripts\build-msvc.bat clean      delete build-msvc\ and build from scratch
rem        scripts\build-msvc.bat test       build, then run ntf_tests and swa_tests
setlocal

if not defined VCVARS (
  echo VCVARS is not set: point it at vcvars64.bat of your Visual Studio Build Tools.
  exit /b 1
)
if not exist "%VCVARS%" (
  echo VCVARS points at "%VCVARS%", which does not exist.
  exit /b 1
)
if not defined VSCMAKE (
  echo VSCMAKE is not set: point it at Visual Studio's ...\Common7\IDE\CommonExtensions\Microsoft\CMake folder.
  exit /b 1
)
if not exist "%VSCMAKE%\CMake\bin\cmake.exe" (
  echo VSCMAKE points at "%VSCMAKE%", which has no CMake\bin\cmake.exe.
  exit /b 1
)
if not defined SWA_QT_DIR set "SWA_QT_DIR=C:\Qt\6.8.3\msvc2022_64"
if not exist "%SWA_QT_DIR%\lib\cmake\Qt6" (
  echo Qt for MSVC not found at "%SWA_QT_DIR%". Install it with:
  echo   python -m pip install aqtinstall
  echo   python -m aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 -m qtwebsockets --outputdir C:\Qt
  echo or set SWA_QT_DIR to your Qt msvc2022_64 folder.
  exit /b 1
)

call "%VCVARS%" >nul || exit /b 1
set "PATH=%VSCMAKE%\CMake\bin;%VSCMAKE%\Ninja;%PATH%"

rem The repository root is the parent of this script's folder.
cd /d "%~dp0.." || exit /b 1

if /i "%~1"=="clean" if exist build-msvc rmdir /s /q build-msvc

if not exist build-msvc\build.ninja (
  cmake -S . -B build-msvc -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PREFIX_PATH=%SWA_QT_DIR%" ^
        -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl || exit /b 1
)
cmake --build build-msvc || exit /b 1

if /i "%~1"=="test" (
  build-msvc\bin\ntf_tests.exe || exit /b 1
  set "QT_QPA_PLATFORM=offscreen"
  build-msvc\bin\swa_tests.exe || exit /b 1
)
echo.
echo Built: build-msvc\bin\ShareWatchingApp.exe   (try: --demo)
