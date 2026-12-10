@echo off
chcp 65001 >nul
powershell.exe -NoProfile -ExecutionPolicy Bypass -STA -File "%~dp0Install-IntelNR.ps1" %* -Pause
exit /b %errorlevel%
