@echo off
cd /d "%~dp0"
where cloudflared >nul 2>nul
if %errorlevel% equ 0 (
    cloudflared tunnel --url http://localhost:8088 --protocol http2
    exit /b %errorlevel%
)
if exist "%LOCALAPPDATA%\Temp\opencode\sfera-tools\cloudflared.exe" (
    "%LOCALAPPDATA%\Temp\opencode\sfera-tools\cloudflared.exe" tunnel --url http://localhost:8088 --protocol http2
    exit /b %errorlevel%
)
echo Install cloudflared and add it to PATH, then run this file again.
echo https://developers.cloudflare.com/cloudflare-one/connections/connect-networks/downloads/
pause
exit /b 1
