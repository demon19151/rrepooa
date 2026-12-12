@echo off
chcp 65001 >nul
cd /d "%~dp0"
if not exist ".venv\Scripts\python.exe" (
    python -m venv .venv
    if errorlevel 1 goto fail
)
".venv\Scripts\python.exe" -m pip install -r requirements.txt
if errorlevel 1 goto fail
if not exist "build\sfera-codec.exe" (
    ".venv\Scripts\python.exe" scripts\build.py
    if errorlevel 1 goto fail
)
echo.
echo SFERA: http://localhost:8088
echo Press Ctrl+C to stop.
".venv\Scripts\python.exe" -m uvicorn app.main:app --host 0.0.0.0 --port 8088
if errorlevel 1 goto fail
exit /b 0
:fail
echo.
echo Startup failed. Check the error message above and README.md.
pause
exit /b 1
