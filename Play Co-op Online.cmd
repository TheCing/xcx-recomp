@echo off
rem Online co-op for a game installed with XCX-Setup: builds the co-op game once, then starts it (tools\coop\play_online.ps1).
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\coop\play_online.ps1"
if errorlevel 1 pause
