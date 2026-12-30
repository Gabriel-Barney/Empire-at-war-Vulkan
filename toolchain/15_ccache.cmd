@echo off
rem Install the pinned ccache under toolchain\ccache-<version>\bin\ccache.exe.
setlocal EnableDelayedExpansion
cd /d "%~dp0"
if not exist downloads mkdir downloads
set CCACHE_VER=4.14.4
set CCACHE_DST=ccache-%CCACHE_VER%
set CCACHE_URL=https://github.com/ccache/ccache/releases/download/v%CCACHE_VER%/ccache-%CCACHE_VER%-windows-x86_64.zip
set CCACHE_ZIP=downloads\ccache-%CCACHE_VER%-windows-x86_64.zip
set CCACHE_SHA=E3084BD3660319DD27D561EDB95E33A926B11CA1617985EA50ED8A2EC24FE80E
> ccache.log (
  if exist %CCACHE_DST%\bin\ccache.exe (
    echo ccache %CCACHE_VER% present
  ) else (
    if not exist "%CCACHE_ZIP%" (
      if exist "%CCACHE_ZIP%.partial" del /f /q "%CCACHE_ZIP%.partial"
      curl.exe -fsSL --retry 3 -o "%CCACHE_ZIP%.partial" "%CCACHE_URL%" 2>&1 || goto :fail
      call :verify "%CCACHE_ZIP%.partial" %CCACHE_SHA% || (del /f /q "%CCACHE_ZIP%.partial" & goto :fail)
      move /y "%CCACHE_ZIP%.partial" "%CCACHE_ZIP%" >nul || goto :fail
    ) else (
      call :verify "%CCACHE_ZIP%" %CCACHE_SHA% || goto :fail
    )
    if exist downloads\ccache_tmp rmdir /s /q downloads\ccache_tmp
    if exist %CCACHE_DST%.partial rmdir /s /q %CCACHE_DST%.partial
    venv\Scripts\python.exe -I -m zipfile -e "%CCACHE_ZIP%" "downloads\ccache_tmp" 2>&1 || goto :fail
    mkdir %CCACHE_DST%.partial\bin || goto :fail
    for /r "downloads\ccache_tmp" %%F in (ccache.exe) do if exist "%%~F" copy /y "%%~F" "%CCACHE_DST%.partial\bin\ccache.exe" >nul
    for /r "downloads\ccache_tmp" %%F in (LICENSE* GPL*) do if exist "%%~F" copy /y "%%~F" "%CCACHE_DST%.partial\" >nul
    rmdir /s /q downloads\ccache_tmp
    if not exist "%CCACHE_DST%.partial\bin\ccache.exe" (
      echo ccache.exe missing in archive
      rmdir /s /q %CCACHE_DST%.partial
      goto :fail
    )
    if exist %CCACHE_DST% rmdir /s /q %CCACHE_DST%
    move %CCACHE_DST%.partial %CCACHE_DST% >nul || goto :fail
  )
  %CCACHE_DST%\bin\ccache.exe --version 2>&1 || goto :fail
  echo ccache exit 0
)
echo CCACHE_DONE>> ccache.log
exit /b 0

:fail
>> ccache.log echo ccache exit 1
echo CCACHE_DONE>> ccache.log
exit /b 1

:verify
venv\Scripts\python.exe -I verify_sha256.py "%~1" "%~2"
exit /b %ERRORLEVEL%
