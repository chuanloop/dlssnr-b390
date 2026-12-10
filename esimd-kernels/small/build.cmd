@echo off
setlocal enabledelayedexpansion
set "EXP=%~dp0"
if "%EXP:~-1%"=="\" set "EXP=%EXP:~0,-1%"
for %%I in ("%EXP%\..") do set "KERNELS=%%~fI"
set "TMP=%EXP%\build"
if "%~1"=="replay" if defined NR_STAGE2_RUN_DIR set "TMP=%NR_STAGE2_RUN_DIR%"
set "TEMP=%TMP%"
set "LOCALAPPDATA=%TMP%"
set "SYCL_CACHE_PERSISTENT=0"
if not exist "%TMP%" mkdir "%TMP%"

if not defined NR_TARGET_DEVICE set "NR_TARGET_DEVICE=ptl"
if not defined ONEAPI_ROOT set "ONEAPI_ROOT=C:\Program Files (x86)\Intel\oneAPI"

set "VCVARS="
for %%P in (
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
) do (
    if "!VCVARS!"=="" if exist %%~P set "VCVARS=%%~P"
)
if "%VCVARS%"=="" ( echo [ERROR] VS2022 vcvars64.bat not found & exit /b 1 )
call "%VCVARS%" >nul || exit /b 1
if not exist "%ONEAPI_ROOT%\setvars.bat" (
    echo [ERROR] Intel oneAPI setvars.bat not found.
    exit /b 1
)
call "%ONEAPI_ROOT%\setvars.bat" >nul || exit /b 1

if /i "%~1"=="aot-spv" goto aot_spv
if /i "%~1"=="replay" goto replay
if /i "%~1"=="cpu" goto cpu
if /i "%~1"=="cpu-geometry" goto geometry
if /i "%~1"=="cpu-endpoints" goto endpoints

icx-cl --version || exit /b 1
echo [esimd-small] AOT compiling stage2.cpp for device=%NR_TARGET_DEVICE%
icx-cl /I"%KERNELS%\common\stage1" /I"%KERNELS%\common\official" ^
    /nologo /std:c++17 /O2 /clang:-fno-fast-math /EHsc ^
    -Wno-deprecated-declarations -Wno-ignored-attributes /clang:-ffp-contract=off ^
    -fsycl /clang:-fno-sycl-dead-args-optimization ^
    -fsycl-targets=spir64_gen -Xs "-device %NR_TARGET_DEVICE%" ^
    /Fo:"%TMP%\stage2_small.obj" /Fe:"%EXP%\stage2_small.exe" "%EXP%\stage2.cpp"
exit /b %errorlevel%

:aot_spv
if not "%~2"=="" set "NR_TARGET_DEVICE=%~2"
echo [esimd-small] ocloc AOT from native\.spv -> native\%NR_TARGET_DEVICE%.zebin
ocloc compile -file "%EXP%\native\.spv" -spirv_input -device %NR_TARGET_DEVICE% -options "-vc-codegen" ^
    -output "%EXP%\native\%NR_TARGET_DEVICE%.zebin" -output_no_suffix > "%EXP%\native\ocloc-%NR_TARGET_DEVICE%.log" 2>&1
set "RC=%errorlevel%"
type "%EXP%\native\ocloc-%NR_TARGET_DEVICE%.log"
exit /b %RC%

:replay
"%EXP%\stage2_small.exe" gpu %2 %3 %4 %5 %6 "%~7" "%~8"
exit /b %errorlevel%
:cpu
"%EXP%\stage2_small.exe" cpu
exit /b %errorlevel%
:endpoints
"%EXP%\stage2_small.exe" cpu-endpoints "%~2" "%~3"
exit /b %errorlevel%
:geometry
"%EXP%\stage2_small.exe" cpu-geometry "%~2" "%~3"
exit /b %errorlevel%
