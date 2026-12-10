@echo off
cd /d "%~dp0"
if exist "%~dp0Setup-Console.ps1" (
  powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0Setup-Console.ps1" %*
) else if exist "%~dp0scripts\Setup-Console.ps1" (
  powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0scripts\Setup-Console.ps1" %*
) else (
  echo Setup-Console.ps1 not found.
  exit /b 1
)
if errorlevel 1 (echo FAILED) else (echo DONE)
pause
