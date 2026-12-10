# OptiScaler Integration Overlay (GNU GPL v3)

This directory contains the modified and added source files that integrate the `dlssnr-b390` v1.4 Intel Xe3 Level-Zero / ESIMD backend into **OptiScaler**.

## License

All files in `optiscaler-overlay/` are derivative works of **OptiScaler** (`cdozdil/OptiScaler`) and **OptiScaler-DLSSNR-PreSR-Multipass**, and are therefore licensed under the **GNU General Public License v3.0 (GPL-3.0)**. The verbatim license text is included in [LICENSE](LICENSE) and [../THIRD-PARTY/GPL-3.0-OptiScaler.txt](../THIRD-PARTY/GPL-3.0-OptiScaler.txt).

## Key Modifications

- **Intel NR Backend & Timing Telemetry** (`OptiScaler/dlssnr/backend/IntelBackend.*`, `OptiScaler/dlssnr/amd/AmdBridge.cpp`, `OptiScaler/menu/menu_common.cpp`, `OptiScaler/menu/NrGpuHistoryPlot.h`):
  - Connects OptiScaler's Pre-SR / Post-SR submission pipeline to `nrvk_bridge.dll`.
  - Exposes real-time GPU network and full-chain timing (`Intel NR: X.XX ms`) to the HUD performance overlay and history graph.
  - Adapts status labels and telemetry consistently for Intel NR.
- **In-Game Control Panel & Localization** (`OptiScaler/dlssnr/DlssNr_Menu.cpp`, `OptiScaler/menu/MenuStrings.inl`, `OptiScaler/Config*`):
  - Reorganized 2x2 quick presets and 4 clean parameter groups with Simplified Chinese (`zh-CN`) and English localization.
  - Controls for network model (Full / Small), scale (default 100%), optimization levels (L0–L3), synchronous residual enhancement, true same-frame 2-pass multi-pass inference, CAS sharpness, and style adjustments.
- **HDR / OKLab Input & Output Adapter** (`OptiScaler/dlssnr/backend/intel/nr_input_adapter.hlsl`):
  - Scene-linear HDR/SDR normalization, motion-vector scaling, highlight-safe soft-shoulder tone curves, and final write-back composition.
- **Frame Generation & FFX Compatibility** (`OptiScaler/inputs/FfxApi_Dx12.cpp`, `OptiScaler/proxies/FfxApi_Proxy.h`, `OptiScaler/framegen/xefg/XeMfgLoader.cpp`):
  - Captures game-initialized FFX SwapChains under `FGInput::Upscaler` (OptiFG) so `OptiFG -> XeFG` initializes cleanly on UE5 / FidelityFX SDK titles.
  - Throttles missing FFX DLL notifications and reports the specific missing module name.
  - Intel Arc XeFG multi-frame-generation unlock support (`XeMfgLoader.cpp`).

## How to Apply

1. Obtain the upstream OptiScaler / `OptiScaler-DLSSNR-PreSR-Multipass` source tree and its required third-party SDK headers/libraries per upstream build instructions (not redistributed here).
2. Copy the files under `optiscaler-overlay/OptiScaler/` over the corresponding paths in your OptiScaler checkout.
3. Build `OptiScaler.sln` (`Release | x64`) with Visual Studio 2022 (MSVC v143, C++20).
