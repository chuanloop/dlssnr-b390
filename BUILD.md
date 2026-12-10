# Build Guide (`dlssnr-b390` v1.4)

This guide explains how to compile all components of the `v1.4` **Intel Xe3 (Arc B390 / Panther Lake) Level-Zero + ESIMD AOT** architecture from source.

## 1. Prerequisites

- **OS**: Windows 10 / 11 x64
- **Target Hardware**: Intel Core Ultra Series 3 / Arc B390 (Panther Lake, Xe3 architecture) with up-to-date Intel Graphics Driver (Level-Zero + DX12 support)
- **Visual Studio 2022**: Desktop development with C++ (MSVC v143, C++20, x64) + Windows 10/11 SDK (`fxc.exe`)
- **DirectX Shader Compiler (`dxc.exe`)**: Required only if modifying `bridge/frame.hlsl` (compile with `-HV 2018 -T cs_6_2`)
- **Intel oneAPI DPC++/C++ Compiler (`icx` / `clang-cl`) & `ocloc`**: Required to compile `esimd-kernels/` into Xe3 AOT (`ptl.zebin`) and link `bridge/engine.cpp`
- **.NET SDK (optional)**: Required only if building `launcher/` (C# WPF launcher)

## 2. Build the DX12 / Level-Zero Interop Bridge (`nrvk_bridge.dll`)

The bridge supports both the **Small** and **Full (71-layer)** network profiles. Each profile compiles its own dedicated `nrvk_bridge.dll`.

### Optional: Recompile Bridge HLSL Shaders

If you modify `bridge/frame.hlsl`, regenerate the header files in `bridge/compiled-shaders/` using `dxc.exe` (Shader Model 6.2, `-HV 2018`), for example:

```cmd
dxc.exe -HV 2018 -O3 -T cs_6_2 -E PostFinish -Vn PostFinish -Fh bridge\compiled-shaders\PostFinish.h bridge\frame.hlsl
```

### Build Small & Full Engine + Bridge

From a Developer Command Prompt (with Visual Studio 2022 and Intel oneAPI initialized):

```cmd
cd bridge
build-engine.cmd small
build-bridge.cmd small
build-engine.cmd full
build-bridge.cmd full
```

Outputs are written to `bridge\build\small\nrvk_bridge.dll` and `bridge\build\full\nrvk_bridge.dll`.

## 3. Compile Intel Xe3 ESIMD AOT Kernels (`esimd-kernels/`)

The ESIMD kernel sources live under:
- `esimd-kernels/common/` — Shared Xe3 XMX DPAS primitives, quantization/dequantization helpers, memory layouts
- `esimd-kernels/small/` — Small network ESIMD kernel modules
- `esimd-kernels/full/` — Full 71-layer network ESIMD kernel modules

Compile using Intel oneAPI (`icx -fsycl -fsycl-targets=spir64_gen` with `-Xs "-device ptl"` / `ocloc` targeting Panther Lake Xe3) to produce the local `ptl.zebin` AOT kernel bundles matching `manifests/small/` and `manifests/full/`.

## 4. Build the Offline Weight Extractor (`extractor/`)

Model weights are never distributed. Build the local extractor to convert your own locally obtained `nvngx_dlssnr.dll` into the local tensor layout expected by `manifests/`:

```cmd
cd extractor
build.cmd
```

Output: `out\tools\intel_nr_extract.exe`.

## 5. Build Custom OptiScaler Host (`optiscaler-overlay/`)

`optiscaler-overlay/` is licensed under **GNU GPL v3** (see [optiscaler-overlay/README.md](optiscaler-overlay/README.md)).

1. Check out upstream **OptiScaler** (`OptiScaler-DLSSNR-PreSR-Multipass` base) and populate its `external/` dependencies according to upstream instructions.
2. Overlay `optiscaler-overlay/OptiScaler/` onto your OptiScaler source directory.
3. Validate `OptiScaler/dlssnr/backend/intel/nr_input_adapter.hlsl` with `fxc.exe`:

   ```cmd
   for %%E in (prepare normalize composite composite_f16) do (
       fxc.exe /T cs_5_0 /E %%E /O3 /Gis OptiScaler\dlssnr\backend\intel\nr_input_adapter.hlsl /Fo nul
   )
   ```

4. Build Release x64 via MSBuild:

   ```cmd
   msbuild OptiScaler.sln /t:OptiScaler /p:Configuration=Release /p:Platform=x64 /m /v:minimal
   ```

## 6. Installer & Launcher (`installer/`, `launcher/`)

- `installer/Intel-NR-Manager.ps1` and `installer/Install-IntelNR.ps1` run directly on Windows PowerShell 5.1+ without compilation. You can run the built-in XAML/routing self-test:

  ```powershell
  powershell -NoProfile -ExecutionPolicy Bypass -File .\installer\Intel-NR-Manager.ps1 -SelfTestXaml
  ```

- To build the optional C# WPF launcher:

  ```powershell
  powershell -ExecutionPolicy Bypass -File .\launcher\build-launcher.ps1
  ```
