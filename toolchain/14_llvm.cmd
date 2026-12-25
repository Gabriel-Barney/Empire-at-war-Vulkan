@echo off
rem Install the pinned LLVM (clang-cl, lld-link, llvm-lib, llvm-profdata, clang-tidy and the x64 runtimes) under
rem toolchain\llvm-<version>. The SHA-256 is the digest GitHub publishes for the release asset.
setlocal EnableDelayedExpansion
cd /d "%~dp0"
if not exist downloads mkdir downloads
set LLVM_VER=22.1.8
set LLVM_DIR=llvm-%LLVM_VER%
set LLVM_NAME=clang+llvm-%LLVM_VER%-x86_64-pc-windows-msvc.tar.xz
set LLVM_URL=https://github.com/llvm/llvm-project/releases/download/llvmorg-%LLVM_VER%/clang%%2Bllvm-%LLVM_VER%-x86_64-pc-windows-msvc.tar.xz
set LLVM_ARC=downloads\%LLVM_NAME%
set LLVM_SHA=D96C2CC1736F4EB7FA43CB9BBDF56D93551A9AE0A9AADB9C99C3C3B2B712A234
> llvm.log (
  if exist %LLVM_DIR%\bin\clang-cl.exe (
    echo llvm %LLVM_VER% present
  ) else (
    if not exist "%LLVM_ARC%" curl.exe -fsSL --retry 3 -o "%LLVM_ARC%" "%LLVM_URL%" 2>&1
    call :verify "%LLVM_ARC%" %LLVM_SHA% || goto :fail
    venv\Scripts\python.exe -I extract_llvm.py "%LLVM_ARC%" %LLVM_DIR% 2>&1 || goto :fail
  )
  %LLVM_DIR%\bin\clang-cl.exe --version 2>&1 || goto :fail
  echo llvm exit 0
)
echo LLVM_DONE>> llvm.log
exit /b 0

:fail
>> llvm.log echo llvm exit 1
echo LLVM_DONE>> llvm.log
exit /b 1

:verify
venv\Scripts\python.exe -I verify_sha256.py "%~1" "%~2"
exit /b %ERRORLEVEL%
