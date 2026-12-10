@echo off
setlocal enabledelayedexpansion
set "MODEL_ARG=%~1"
if "%MODEL_ARG%"=="" set "MODEL_ARG=full"
set "BRIDGE=%~dp0"
if "%BRIDGE:~-1%"=="\" set "BRIDGE=%BRIDGE:~0,-1%"
for %%I in ("%BRIDGE%\..") do set "WORK=%%~fI"
set "GEN=%BRIDGE%\generated\%MODEL_ARG%"
set "OUT=%BRIDGE%\build\%MODEL_ARG%"
if not exist "%OUT%" mkdir "%OUT%"
set "TMP=%OUT%"
set "TEMP=%OUT%"

rem Locate Visual Studio 2022 vcvars64.bat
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

rem Locate Intel oneAPI compiler (clang-cl + SYCL headers)
set "ONEAPI_COMP="
if defined ONEAPI_ROOT (
    if exist "%ONEAPI_ROOT%\compiler\latest\bin\compiler\clang-cl.exe" set "ONEAPI_COMP=%ONEAPI_ROOT%\compiler\latest"
)
if "%ONEAPI_COMP%"=="" (
    for %%D in (
        "C:\Program Files (x86)\Intel\oneAPI\compiler\latest"
        "C:\Program Files (x86)\Intel\oneAPI\compiler\2026.1"
        "C:\Program Files (x86)\Intel\oneAPI\compiler\2026.0"
        "C:\Program Files (x86)\Intel\oneAPI\compiler\2025.3"
        "C:\Program Files (x86)\Intel\oneAPI\compiler\2025.2"
        "C:\Program Files (x86)\Intel\oneAPI\compiler\2025.1"
        "C:\Program Files (x86)\Intel\oneAPI\compiler\2025.0"
    ) do (
        if "!ONEAPI_COMP!"=="" if exist "%%~D\bin\compiler\clang-cl.exe" set "ONEAPI_COMP=%%~D"
    )
)
if "%ONEAPI_COMP%"=="" (
    echo [ERROR] Intel oneAPI compiler ^(clang-cl.exe^) not found under C:\Program Files ^(x86^)\Intel\oneAPI\compiler\.
    echo         Please install Intel oneAPI Base / DPC++ Toolkit and re-run.
    exit /b 1
)

rem Locate Vulkan headers
set "VK_INC="
if defined VULKAN_SDK if exist "%VULKAN_SDK%\Include\vulkan\vulkan.h" set "VK_INC=%VULKAN_SDK%\Include"
if "%VK_INC%"=="" (
    for /d %%V in ("C:\VulkanSDK\*") do (
        if exist "%%~fV\Include\vulkan\vulkan.h" set "VK_INC=%%~fV\Include"
    )
)
if "%VK_INC%"=="" (
    echo [ERROR] Vulkan headers ^(vulkan/vulkan.h^) not found. Set VULKAN_SDK or install Vulkan SDK.
    exit /b 1
)

set "ZE=%WORK%\esimd-kernels\common\official"
set "MODEL_DEF="
if /i "%MODEL_ARG%"=="small" set "MODEL_DEF=/DNR_SMALL"

echo [build-engine] model=%MODEL_ARG% compiler=%ONEAPI_COMP%
"%ONEAPI_COMP%\bin\compiler\clang-cl.exe" /nologo /std:c++17 /O2 /EHsc /MT ^
    /DWIN32_LEAN_AND_MEAN /DNOMINMAX /DWIN32 /D_WIN32 ^
    /Wno-ignored-attributes /Wno-deprecated-declarations /Wno-c++20-extensions /Wno-macro-redefined ^
    /I"%ONEAPI_COMP%\include" /I"%ONEAPI_COMP%\include\sycl" ^
    /I"%GEN%" /I"%ZE%" /I"%VK_INC%" ^
    /FI"%GEN%\kernel_abi.hpp" %MODEL_DEF% ^
    /clang:-fno-fast-math /clang:-ffp-contract=off ^
    /c /Fo:"%OUT%\engine.obj" "%BRIDGE%\engine.cpp"
exit /b %errorlevel%
