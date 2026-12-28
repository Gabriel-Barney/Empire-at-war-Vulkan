@echo off
rem Build GFXReconstruct, the Vulkan frame capture and replay tool, with the local x64 MSVC toolchain into
rem toolchain\gfxreconstruct. Optional: 2_setup.cmd does not run it, no build or test uses it, and it never ships.
rem It is not in toolchain\ because CI keys its compiler caches on the scripts there.
rem docs\DEVELOPMENT.md "Capture a Vulkan frame".
setlocal
cd /d "%~dp0..\toolchain" || exit /b 1
set TC=%CD%
set GFXR_URL=https://github.com/LunarG/gfxreconstruct.git
set GFXR_TAG=vulkan-sdk-1.4.370.0
rem The tag's commit. It pins the submodules too.
set GFXR_SHA=f051b2884fe9b949c96204d869d2dee4fade27aa
set GFXR_SRC=%TC%\src\gfxreconstruct
set GFXR_BLD=%TC%\build\gfxreconstruct
set GFXR_INS=%TC%\gfxreconstruct

if exist gfxreconstruct\VERSION.txt (
  findstr /x /c:"%GFXR_SHA%" gfxreconstruct\VERSION.txt >nul 2>&1 && (
    echo GFXReconstruct %GFXR_TAG% is ready in toolchain\gfxreconstruct.
    exit /b 0
  )
)

where git >nul 2>&1 || (echo Install Git for Windows first.& exit /b 1)
if not exist msvc\setup_x64.bat (echo Run toolchain\2_setup.cmd first.& exit /b 1)
call "%TC%\msvc\setup_x64.bat"
set PATH=%TC%\cmake\bin;%TC%\venv\Scripts;%PATH%
rem git config for this process only (deep dependency paths can exceed MAX_PATH).
set GIT_CONFIG_COUNT=2
set GIT_CONFIG_KEY_0=core.longpaths
set GIT_CONFIG_VALUE_0=true
set GIT_CONFIG_KEY_1=advice.detachedHead
set GIT_CONFIG_VALUE_1=false

echo Building GFXReconstruct %GFXR_TAG% (log: toolchain\gfxreconstruct.log)
> gfxreconstruct.log (
  echo === source %GFXR_TAG%
  if exist "%GFXR_SRC%" rmdir /s /q "%GFXR_SRC%"
  if exist "%GFXR_BLD%" rmdir /s /q "%GFXR_BLD%"
  git clone --depth 1 --branch %GFXR_TAG% --recurse-submodules --shallow-submodules %GFXR_URL% "%GFXR_SRC%" 2>&1 || goto :fail
  git -C "%GFXR_SRC%" rev-parse HEAD | findstr /b /c:"%GFXR_SHA%" || (
    echo %GFXR_TAG% is no longer %GFXR_SHA%
    goto :fail
  )
  echo === configure
  rem Vulkan only. Without the compression libraries, which CMake would download, captures are uncompressed.
  cmake -S "%GFXR_SRC%" -B "%GFXR_BLD%" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_WERROR=OFF -DD3D12_SUPPORT=OFF -DGFXRECON_ENABLE_OPENXR=OFF -DGFXRECON_TOCPP_SUPPORT=OFF -DCMAKE_DISABLE_FIND_PACKAGE_LZ4=ON -DCMAKE_DISABLE_FIND_PACKAGE_ZSTD=ON -DCMAKE_DISABLE_FIND_PACKAGE_ZLIB=ON -DCMAKE_DISABLE_FIND_PACKAGE_Detours=ON "-DCMAKE_INSTALL_PREFIX=%GFXR_INS%" 2>&1 || goto :fail
  echo === build
  cmake --build "%GFXR_BLD%" 2>&1 || goto :fail
  echo === install
  if exist "%GFXR_INS%" rmdir /s /q "%GFXR_INS%"
  cmake --install "%GFXR_BLD%" 2>&1 || goto :fail
  >"%GFXR_INS%\VERSION.txt" echo %GFXR_SHA%
  rmdir /s /q "%GFXR_SRC%" 2>&1
  rmdir /s /q "%GFXR_BLD%" 2>&1
  rmdir src 2>nul
  rmdir build 2>nul
  echo gfxreconstruct exit 0
)
rem cmd skips the whole block when it cannot open the log.
findstr /b /c:"%GFXR_SHA%" gfxreconstruct\VERSION.txt >nul 2>&1 || goto :fail
echo GFXReconstruct %GFXR_TAG% is ready in toolchain\gfxreconstruct.
exit /b 0

:fail
>> gfxreconstruct.log echo gfxreconstruct exit 1
echo GFXReconstruct failed. See toolchain\gfxreconstruct.log.
exit /b 1
