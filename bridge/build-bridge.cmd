@echo off
setlocal enabledelayedexpansion
set "MODEL_ARG=%~1"
set "ACTION=%~2"
if "%MODEL_ARG%"=="" set "MODEL_ARG=full"
set "BRIDGE=%~dp0"
if "%BRIDGE:~-1%"=="\" set "BRIDGE=%BRIDGE:~0,-1%"
set "GEN=%BRIDGE%\generated\%MODEL_ARG%"
set "OUT=%BRIDGE%\build\%MODEL_ARG%"
if not exist "%OUT%" mkdir "%OUT%"
set "TMP=%OUT%"
set "TEMP=%OUT%"

set "VCVARS="
for %%P in (
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
) do (
    if "!VCVARS!"=="" if exist %%~P set "VCVARS=%%~P"
)
if "%VCVARS%"=="" (
    echo [ERROR] Visual Studio 2022 vcvars64.bat not found.
    exit /b 1
)
call "%VCVARS%" 10.0.26100.0 >nul 2>&1 || call "%VCVARS%" >nul || exit /b 1

set "MODEL_DEF="
if /i "%MODEL_ARG%"=="small" set "MODEL_DEF=/DNR_SMALL"

echo [build-bridge] compiling processor.obj and plan.obj ^(%MODEL_ARG%^)
cl /nologo /std:c++17 /O2 /EHsc /MT %MODEL_DEF% /DNR_PACING_DEFAULT_MODE=1 /utf-8 ^
    /I"%BRIDGE%\compiled-shaders" /I"%GEN%" /I"%BRIDGE%\bridge-include" ^
    /c /Fo:"%OUT%\processor.obj" "%BRIDGE%\processor.cpp" || exit /b 1

cl /nologo /std:c++17 /O2 /EHsc /MT ^
    /c /Fo:"%OUT%\plan.obj" "%BRIDGE%\plan.cpp" || exit /b 1

if /i "%ACTION%"=="compile-only" (
    echo [build-bridge] compile-only OK ^(%OUT%\processor.obj, %OUT%\plan.obj^)
    exit /b 0
)

if not exist "%OUT%\engine.obj" (
    echo [ERROR] %OUT%\engine.obj missing. Run build-engine.cmd %MODEL_ARG% first.
    exit /b 1
)

echo [build-bridge] linking nrvk_bridge.dll and plan.exe ^(%MODEL_ARG%^)
link /NOLOGO /DLL /OPT:REF /NODEFAULTLIB:libmmd.lib /NODEFAULTLIB:libmmt.lib /NODEFAULTLIB:svml_dispmd.lib /NODEFAULTLIB:svml_dispmt.lib /NODEFAULTLIB:libircmt.lib ^
    /OUT:"%OUT%\nrvk_bridge.dll" "%OUT%\processor.obj" "%OUT%\engine.obj" d3d12.lib dxgi.lib bcrypt.lib || exit /b 1

link /NOLOGO /OPT:REF /NODEFAULTLIB:libmmd.lib /NODEFAULTLIB:libmmt.lib /NODEFAULTLIB:svml_dispmd.lib /NODEFAULTLIB:svml_dispmt.lib /NODEFAULTLIB:libircmt.lib ^
    /OUT:"%OUT%\plan.exe" "%OUT%\plan.obj" "%OUT%\engine.obj" || exit /b 1

dumpbin /NOLOGO /DEPENDENTS /EXPORTS "%OUT%\nrvk_bridge.dll"
exit /b %errorlevel%
