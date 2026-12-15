@echo off
rem build.cmd — 一键编译：定位 vcvars、配置、构建、拷贝 CUDA 运行库并跑 ctest
rem 创建：2026-12-06
rem ===========================================================================
rem nawa one-click build
rem
rem   scripts\build.cmd                 Debug configure + build + stage CUDA DLLs + tests
rem   scripts\build.cmd release         Release configure + build + stage + tests
rem   scripts\build.cmd debug --clean   wipe the build directory first
rem   scripts\build.cmd --no-test       skip ctest
rem   scripts\build.cmd --no-cuda       skip CUDA DLL staging
rem
rem Requirements: MSVC BuildTools (or VS), CMake + Ninja (pip install cmake ninja),
rem               ONNX Runtime staged in NAWA_ORT_ROOT (default C:\deps\onnxruntime).
rem ===========================================================================
setlocal EnableExtensions

set "ROOT=%~dp0.."
set "PRESET=default"
set "BUILD_DIR=build"
set "DO_CLEAN=0"
set "DO_TEST=1"
set "DO_CUDA=1"

:parse
if "%~1"=="" goto parsed
if /I "%~1"=="release" goto opt_release
if /I "%~1"=="debug" goto opt_debug
if /I "%~1"=="--clean" goto opt_clean
if /I "%~1"=="--no-test" goto opt_notest
if /I "%~1"=="--no-cuda" goto opt_nocuda
echo [build] unknown option: %~1
exit /b 2

:opt_release
set "PRESET=release"
set "BUILD_DIR=build-release"
shift
goto parse

:opt_debug
set "PRESET=default"
set "BUILD_DIR=build"
shift
goto parse

:opt_clean
set "DO_CLEAN=1"
shift
goto parse

:opt_notest
set "DO_TEST=0"
shift
goto parse

:opt_nocuda
set "DO_CUDA=0"
shift
goto parse

:parsed
cd /d "%ROOT%"
echo [build] repo   : %CD%
echo [build] preset : %PRESET%   (build dir: %BUILD_DIR%)

rem --- 1. Visual Studio environment -----------------------------------------
rem NOTE: %ProgramFiles(x86)% must not be used inside a parenthesised block,
rem       the ")" would terminate the block. Capture it first.
set "PF86=%ProgramFiles(x86)%"
set "PF64=%ProgramFiles%"
set "VSWHERE=%PF86%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VCVARS="

if not exist "%VSWHERE%" goto vcvars_fallback
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find VC\Auxiliary\Build\vcvars64.bat`) do set "VCVARS=%%i"
if defined VCVARS goto vcvars_ready

:vcvars_fallback
if exist "%PF64%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%PF64%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if defined VCVARS goto vcvars_ready
if exist "%PF64%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%PF64%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if defined VCVARS goto vcvars_ready
if exist "%PF64%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%PF64%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
if defined VCVARS goto vcvars_ready
if exist "%PF86%\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%PF86%\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if defined VCVARS goto vcvars_ready
if exist "%PF86%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%PF86%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if defined VCVARS goto vcvars_ready

echo [build] ERROR: vcvars64.bat not found.
echo [build]        Install Visual Studio Build Tools with the "Desktop development with C++" workload.
exit /b 1

:vcvars_ready
echo [build] vcvars : %VCVARS%
rem vcvars64/vsdevcmd prints a harmless 'vswhere.exe' notice on stderr when the
rem Visual Studio Installer is absent; silence it and verify cl.exe instead.
call "%VCVARS%" >nul 2>nul
where cl >nul 2>nul
if errorlevel 1 goto err_vcvars

rem --- 2. CMake / Ninja ------------------------------------------------------
where cmake >nul 2>nul
if errorlevel 1 goto err_cmake
where ninja >nul 2>nul
if errorlevel 1 goto err_cmake

rem --- 3. ONNX Runtime sanity check -----------------------------------------
if not defined NAWA_ORT_ROOT set "NAWA_ORT_ROOT=C:\deps\onnxruntime"
if exist "%NAWA_ORT_ROOT%\include\onnxruntime_cxx_api.h" goto ort_ok
echo [build] WARN: ONNX Runtime headers missing under %NAWA_ORT_ROOT%
echo [build]       run: pwsh scripts\fetch_deps.ps1
echo [build]       the build continues without the inference backend.
:ort_ok

rem --- 4. Clean -------------------------------------------------------------
if not "%DO_CLEAN%"=="1" goto no_clean
if not exist "%BUILD_DIR%" goto no_clean
echo [build] cleaning %BUILD_DIR%
rmdir /s /q "%BUILD_DIR%"
:no_clean

rem --- 5. Configure ---------------------------------------------------------
echo [build] configuring...
cmake --preset %PRESET%
if errorlevel 1 goto err_configure

rem --- 6. Build -------------------------------------------------------------
echo [build] building...
cmake --build --preset %PRESET%
if errorlevel 1 goto err_build

rem --- 7. Stage CUDA runtime DLLs (GPU only, best effort) -------------------
if not "%DO_CUDA%"=="1" goto no_cuda
echo [build] staging CUDA DLLs (best effort)...
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\stage_cuda_dlls.ps1 -Dest %BUILD_DIR%
if errorlevel 1 echo [build] WARN: CUDA DLL staging skipped - GPU will fall back to CPU.
:no_cuda

rem --- 8. Tests -------------------------------------------------------------
if not "%DO_TEST%"=="1" goto no_test
echo [build] running tests...
pushd "%BUILD_DIR%"
ctest --output-on-failure
set "TEST_RC=%ERRORLEVEL%"
popd
if not "%TEST_RC%"=="0" goto err_test
:no_test

echo.
echo [build] OK  -^>  %BUILD_DIR%\nawa_demo.exe
echo [build] next: %BUILD_DIR%\nawa_demo.exe --config configs\template.json --frames 10
exit /b 0

:err_vcvars
echo [build] ERROR: failed to initialize the MSVC environment.
exit /b 1

:err_cmake
echo [build] ERROR: cmake/ninja not found. Run: python -m pip install cmake ninja
exit /b 1

:err_configure
echo.
echo [build] FAILED during configure (exit code %ERRORLEVEL%)
exit /b %ERRORLEVEL%

:err_build
echo.
echo [build] FAILED during build (exit code %ERRORLEVEL%)
exit /b %ERRORLEVEL%

:err_test
echo.
echo [build] FAILED: tests reported failures
exit /b 1
