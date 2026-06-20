@echo off
setlocal
set CODEX_PROXY_PORT=8099
cd /d "%~dp0"
for /f "usebackq delims=" %%I in (`powershell -NoProfile -Command "Get-NetIPAddress -AddressFamily IPv4 ^| Where-Object { $_.IPAddress -notlike '169.254*' -and $_.IPAddress -ne '127.0.0.1' -and $_.InterfaceAlias -eq 'WLAN' } ^| Select-Object -First 1 -ExpandProperty IPAddress"`) do set LAN_IP=%%I
echo Proxy: http://%LAN_IP%:%CODEX_PROXY_PORT%/codex
node codex_status_proxy.mjs
