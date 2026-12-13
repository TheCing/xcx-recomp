@echo off
rem Packs this computer's co-op logs into a zip on the Desktop to send to the other player (tools\coop\send_logs.ps1).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\coop\send_logs.ps1"
pause
