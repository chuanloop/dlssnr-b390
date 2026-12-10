@echo off
setlocal
cd /d "%~dp0"
if not exist "..\out\tools" mkdir "..\out\tools"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /MT /W3 /Fe:"..\out\tools\intel_nr_extract.exe" /Fo:"intel_nr_extract.obj" intel_nr_extract.cpp
set ERR=%ERRORLEVEL%
if exist "intel_nr_extract.obj" del /q "intel_nr_extract.obj"
if %ERR% neq 0 exit /b %ERR%
dumpbin /dependents "..\out\tools\intel_nr_extract.exe"
exit /b 0
