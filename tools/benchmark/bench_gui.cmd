@echo off
cd /d "%~dp0..\.."
start "" "%~dp0..\..\toolchain\venv\Scripts\pythonw.exe" "%~dp0bench_gui.py"
