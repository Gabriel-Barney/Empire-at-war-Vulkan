@echo off
setlocal
cd /d "%~dp0"
rem 2_setup.cmd [--check] [--engine-only] [--slim] [--accept-msvc-license]
rem   --check                verify the installed toolchain offline, install nothing
rem   --engine-only          leave out the Rust toolchain of the launcher (hosted CI builds the engine only)
rem   --slim                 slim CI synthetic layout (excludes VVL, upscaler DLLs, MSVC tools, debug libs, extra LLVM tools)
rem   --accept-msvc-license  accept the Visual Studio license without the prompt (hosted CI; approved by Gabriel
rem                          2026-11-21). On your own machine, leave it out and answer the prompt.
set "_check="
set "_engine_only="
set "_slim="
set "_accept="
:args
if "%~1"=="" goto args_done
if /i "%~1"=="--check" (set "_check=1"& shift& goto args)
if /i "%~1"=="--engine-only" (set "_engine_only=1"& shift& goto args)
if /i "%~1"=="--slim" (set "_slim=1"& set "_engine_only=1"& shift& goto args)
if /i "%~1"=="--accept-msvc-license" (set "_accept=--accept-license"& shift& goto args)
echo Usage: 2_setup.cmd [--check] [--engine-only] [--slim] [--accept-msvc-license]
exit /b 2
:args_done
if defined _check goto check

if not exist "venv\Scripts\python.exe" (
  python -c "import struct, sys; sys.exit(0 if sys.version_info >= (3, 10) and struct.calcsize('P') == 8 else 1)" || (echo Install 64-bit Python 3.10 or newer.& exit /b 1)
  python -m venv venv || exit /b 1
)
call :cmake_ready
if errorlevel 1 (
  venv\Scripts\python.exe -m ensurepip --upgrade || exit /b 1
  venv\Scripts\python.exe -m pip install --no-cache-dir cmake==4.4.4 ninja==1.13.2 || exit /b 1
)
call :prune_cmake
set "PATH=%CD%\cmake\bin;%CD%\venv\Scripts;%PATH%"
if not exist "msvc\setup_x64.bat" (
  venv\Scripts\python.exe portable-msvc.py --vs 2026 --msvc-version 14.51 --sdk-version 28000 --host x64 --target x64 %_accept% || exit /b 1
)
if not exist "msvc\setup_x64.bat" (echo MSVC setup failed.& exit /b 1)
if defined _slim (
  set "_steps=14_llvm 15_ccache 3_renderer_deps 7_lua 8_miniaudio 9_ffmpeg_bink 11_fidelityfx 13_xess"
) else (
  set "_steps=14_llvm 15_ccache 3_renderer_deps 4_validation_layers 7_lua 8_miniaudio 9_ffmpeg_bink 11_fidelityfx 13_xess"
)
if not defined _engine_only set "_steps=%_steps% 12_rust"
for %%S in (%_steps%) do (
  echo Checking %%S
  call %%S.cmd || exit /b 1
)
if defined _slim (
  echo Pruning toolchain for slim CI layout
  venv\Scripts\python.exe -I prune_slim.py . || exit /b 1
)

:check
call :cmake_ready || (echo Missing local CMake, CTest, or Ninja.& exit /b 1)
for %%F in (
  "venv\Scripts\python.exe"
  "msvc\setup_x64.bat"
  "llvm-22.1.8\bin\clang-cl.exe"
  "llvm-22.1.8\bin\lld-link.exe"
  "llvm-22.1.8\bin\llvm-lib.exe"
  "llvm-22.1.8\lib\clang\22\include\intrin.h"
  "llvm-22.1.8\lib\clang\22\lib\windows\clang_rt.asan_dynamic-x86_64.dll"
  "llvm-22.1.8\lib\clang\22\lib\windows\clang_rt.profile-x86_64.lib"
  "vulkan-headers\include\vulkan\vulkan.h"
  "vma\include\vk_mem_alloc.h"
  "dxc\bin\x64\dxc.exe"
  "dxc\bin\x64\dxcompiler.dll"
  "lua-5.0.2\src\lvm.c"
  "miniaudio-0.11.25\miniaudio.c"
  "ffmpeg-8.1.3\bin\avcodec-62.dll"
  "ffmpeg-8.1.3\bin\avformat-62.dll"
  "ffmpeg-8.1.3\bin\avutil-60.dll"
  "fidelityfx-2.4.0\upscalers\include\ffx_upscale.h"
  "xess-3.0.2\inc\xess\xess_vk.h"
) do if not exist %%F (echo Missing %%F. Run toolchain\2_setup.cmd.& exit /b 1)
if not defined _slim for %%F in (
  "llvm-22.1.8\bin\llvm-objdump.exe"
  "llvm-22.1.8\bin\llvm-profdata.exe"
  "llvm-22.1.8\bin\llvm-symbolizer.exe"
  "llvm-22.1.8\bin\clang-tidy.exe"
  "vvl\bin\VkLayer_khronos_validation.dll"
  "vvl\bin\VkLayer_khronos_validation.json"
  "fidelityfx-2.4.0\bin\amd_fidelityfx_upscaler_vk.dll"
  "xess-3.0.2\bin\libxess.dll"
) do if not exist %%F (echo Missing %%F. Run toolchain\2_setup.cmd.& exit /b 1)
if defined _slim (
  if not exist "ccache-4.14.4\bin\ccache.exe" (echo Missing ccache-4.14.4\bin\ccache.exe. Run toolchain\15_ccache.cmd.& exit /b 1)
)
if not defined _engine_only for %%F in (
  "rust\cargo\bin\cargo.exe"
  "rust\rustup\toolchains\1.100.0-x86_64-pc-windows-msvc\bin\rustc.exe"
) do if not exist %%F (echo Missing %%F. Run toolchain\2_setup.cmd.& exit /b 1)
call msvc\setup_x64.bat
if defined _slim (
  if not exist "%VCToolsInstallDir%lib\x64\msvcrt.lib" (echo Missing x64 MSVC libraries.& exit /b 1)
) else (
  if not exist "%VCToolsInstallDir%bin\Hostx64\x64\cl.exe" (echo Missing x64 MSVC compiler.& exit /b 1)
)
if not exist "%WindowsSdkBinPath%%WindowsSDKVersion%x64\rc.exe" (echo Missing x64 Windows SDK.& exit /b 1)
llvm-22.1.8\bin\clang-cl.exe --version || exit /b 1
if exist "ccache-4.14.4\bin\ccache.exe" (
  ccache-4.14.4\bin\ccache.exe --version || exit /b 1
) else (
  echo ccache 4.14.4 not installed ^(optional locally; run toolchain\15_ccache.cmd^).
)
"%BUILD_BIN%\cmake.exe" --version || exit /b 1
"%BUILD_BIN%\ninja.exe" --version || exit /b 1
if not defined _engine_only "rust\rustup\toolchains\1.100.0-x86_64-pc-windows-msvc\bin\rustc.exe" --version || exit /b 1
echo LLVM 22.1.8, MSVC %VCToolsVersion% and Windows SDK %WindowsSDKVersion% are ready.
exit /b 0

:prune_cmake
for %%D in ("cmake" "venv\Lib\site-packages\cmake\data") do (
  if exist "%%~D\bin\cmake-gui.exe" del /q "%%~D\bin\cmake-gui.exe"
  if exist "%%~D\bin\cpack.exe" del /q "%%~D\bin\cpack.exe"
  if exist "%%~D\doc" rmdir /s /q "%%~D\doc"
)
for %%F in ("venv\Scripts\cmake-gui.exe" "venv\Scripts\cpack.exe") do (
  if exist %%F del /q %%F
)
exit /b 0

:cmake_ready
for %%D in ("cmake\bin" "venv\Scripts") do (
  if exist "%%~D\cmake.exe" if exist "%%~D\ctest.exe" if exist "%%~D\ninja.exe" (
    set "BUILD_BIN=%%~D"
    exit /b 0
  )
)
exit /b 1
