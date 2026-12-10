@echo off
setlocal
set "EXP=%~dp0"
set "TMP=%EXP%build"
set "TEMP=%TMP%"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" 10.0.26100.0 >nul || exit /b 1
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "INCLUDE=%INCLUDE%;%SDK%\Include\10.0.26100.0\ucrt;%SDK%\Include\10.0.26100.0\shared;%SDK%\Include\10.0.26100.0\um"
set "LIB=%LIB%;%SDK%\Lib\10.0.26100.0\ucrt\x64;%SDK%\Lib\10.0.26100.0\um\x64"
set "ROUTING=EXP-K6-BASELINE-20261118/K6/candidate"
set "ROUTE_FLAGS="
set "ROUTE_NAME=route"
if "%~1"=="multires" (
    set "ROUTING=EXP-K6-MULTIRES-20261119/candidate"
    set "ROUTE_FLAGS=/DSTAGE2_MULTIRES_ROUTE"
    set "ROUTE_NAME=multires_route"
)
cl /nologo %ROUTE_FLAGS% /EHsc /O2 /std:c++17 /MT /I"E:/NR-Workspaces-20261015/vulkan/src/project/third_party/Vulkan-Headers/include" /I"E:/NR-Workspaces-20261015/vulkan/work/%ROUTING%/source/source/vulkan" /I"E:/NR-Workspaces-20261015/vulkan/work/%ROUTING%/model/generated" /Fo:"%TMP%\%ROUTE_NAME%.obj" /Fe:"%TMP%\%ROUTE_NAME%.exe" "%EXP%route.cpp"
exit /b %errorlevel%
