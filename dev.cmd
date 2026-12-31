@echo off
rem The one development command. A thin shim: the logic is tools\dev.py (docs\DECISIONS.md "One development entry
rem point"); run "dev.cmd help" for the commands. Every argument is passed on unchanged.
setlocal
cd /d "%~dp0"
set "ALAMO_MAIN_ROOT="
if not exist "%~dp0dev.local.cmd" if not exist "%~dp0.git\HEAD" if exist "%~dp0.git" call :find_main
if not exist "%~dp0toolchain\venv\Scripts\python.exe" if not defined ALAMO_MAIN_ROOT if not exist "%~dp0.git\HEAD" if exist "%~dp0.git" call :find_main
rem Full path: with NoDefaultCurrentDirectoryInExePath set, a bare "call dev.local.cmd" is not found and the run
rem would silently go on without this machine's game-data settings.
if exist "%~dp0dev.local.cmd" (
  call "%~dp0dev.local.cmd"
) else if defined ALAMO_MAIN_ROOT if exist "%ALAMO_MAIN_ROOT%\dev.local.cmd" (
  call "%ALAMO_MAIN_ROOT%\dev.local.cmd"
)
set "ALAMO_DEV_PY=%~dp0toolchain\venv\Scripts\python.exe"
if not exist "%ALAMO_DEV_PY%" if defined ALAMO_MAIN_ROOT set "ALAMO_DEV_PY=%ALAMO_MAIN_ROOT%\toolchain\venv\Scripts\python.exe"
if not exist "%ALAMO_DEV_PY%" (
  echo dev.cmd: %~dp0toolchain\venv\Scripts\python.exe not found.
  echo Install 64-bit Python 3.10 or newer, then run toolchain\2_setup.cmd ^(docs/DEVELOPMENT.md "Build and test"^).
  exit /b 1
)
rem The Windows venv redirector ends nested jobs on exit, including games handed off by dev_job.
rem A/B needs only the standard library. Run the same interpreter directly for those commands.
set "ALAMO_DEV_FLAGS=-I"
for %%X in (ab retail-tr port-tr) do if "%~1"=="%%X" (
  for %%V in ("%ALAMO_DEV_PY%") do for /f "usebackq tokens=1,2,*" %%A in ("%%~dpV..\pyvenv.cfg") do if "%%A"=="home" (
    set "ALAMO_DEV_PY=%%C\python.exe"
    set "ALAMO_DEV_FLAGS=-I -S"
  )
)
"%ALAMO_DEV_PY%" %ALAMO_DEV_FLAGS% "%~dp0tools\dev.py" %*
exit /b %ERRORLEVEL%

:find_main
for /f "usebackq delims=" %%G in (`git -C "%~dp0." rev-parse --path-format^=absolute --git-common-dir 2^>nul`) do (
  for %%M in ("%%~dpG.") do set "ALAMO_MAIN_ROOT=%%~fM"
)
exit /b 0
