@echo off
start "GatewayServer" "GatewayServer\bin\Debug\net10.0\GatewayServer.exe" 5011 7777
timeout /t 2 /nobreak >nul
start "" "x64\Debug\Client.exe" 127.0.0.1 7777 Player1
start "" "x64\Debug\Client.exe" 127.0.0.1 7777 Player2