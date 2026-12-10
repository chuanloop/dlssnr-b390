# Changelog

All notable changes to `dlssnr-b390` are documented in this file.

## [v1.4] - 2026-12-10 — Major Architecture Overhaul (Xe3 Native Level-Zero + ESIMD AOT)

### Architecture Overhaul (Breaking Change from v1.3)
- **Complete backend rewrite**: Retired the legacy `v1.3` Vulkan / SPIR-V cooperative-matrix backend (`dlssnr_core.dll`) in favor of a native **Intel Xe3 (Arc B390 / Panther Lake) Level-Zero + ESIMD AOT** compute architecture (`esimd-kernels/` + `bridge/`).
- **Eliminated NVIDIA-derived SPIR-V shaders**: All neural inference kernels are now authored directly in Intel ESIMD (`esimd-kernels/common/`, `esimd-kernels/small/`, `esimd-kernels/full/`) targeting Xe3 XMX DPAS, removing the v1.3 requirement to extract 39 `__small-*.spv` shaders.
- **Dual-network support**: Added full source & manifest support for both **Full (71-layer)** and **Small** network profiles, with L0–L3 weight optimization levels and bilateral recovery upscaling.

### Added
- **Zero-lag synchronous enhancement pipeline** (`bridge/frame.hlsl`, `bridge/engine.cpp`, `bridge/processor.cpp`):
  - Same-Frame Residual Enhancement (full-resolution OKLab perceptual lighting/detail boost, zero extra inference pass, zero frame lag).
  - True Synchronous Same-Frame 2-Pass Multi-Pass inference with independent dual temporal history buffers.
  - Responsive CAS sharpness and highlight-safe soft-shoulder tone/style curves.
- **OptiScaler host integration overlay** (`optiscaler-overlay/`, GNU GPL v3):
  - Real-time Intel NR GPU timing telemetry (`IntelBackend::Timing()`) integrated into the HUD performance overlay (`Intel NR: X.XX ms`) and main menu graph.
  - Reorganized 2x2 quick-preset in-game panel with Simplified Chinese (`zh-CN`) and English localization (default 100% render scale).
  - Intel Arc XeFG multi-frame-generation unlock (`XeMfgLoader.cpp`).
- **Unified multi-game installer & launcher sources** (`installer/`, `launcher/`):
  - PowerShell WPF GUI manager (`Intel-NR-Manager.ps1`) and CLI installer (`Install-IntelNR.ps1`) supporting DX12/DX11/Vulkan/RE Engine routes with manifest-tracked clean uninstall.
  - Offline local weight extractor (`extractor/`) for user-supplied `nvngx_dlssnr.dll`.
- **Expanded source-only release guard** (`tools/check_no_nv.ps1`): Now blocks NVIDIA runtimes, weights (`.bin`/`.delta`), derived shaders, `.spv`, `.zebin`, and all compiled `.dll`/`.exe`/`.asi` binaries.

### Fixed
- **OptiFG (`FGInput=Upscaler`) → XeFG initialization**: Automatically captures game-created FFX FrameGen SwapChains under OptiFG (`FfxApi_Dx12.cpp`) and safely absorbs captured sentinel handles across `Configure`/`Query`/`Dispatch`, fixing "XeFG swapchain not initialized" on UE5 / FidelityFX SDK titles.
- **ASI compatibility**: Switched `AmdSpoofing.asi` from default opt-out to strict opt-in whitelist (`LoadAsiPlugins=false` by default for general games; auto-enabled only for whitelisted games or explicit manual selection).
- **FSR4 / FidelityFX deployment & notifications**: Enabled optional user-supplied FSR4 XMX / FidelityFX deployment by default in `Intel-NR-Manager.ps1` (preserving any native game `amd_fidelityfx_dx12.dll` / FG / denoiser DLLs) and added 15-second toast throttling with specific missing-module diagnostics in `FfxApi_Proxy.h`.
- **Status & monitoring labels**: Unified Intel NR status labels and fixed array bounds in `DlssNr_Menu.cpp`.

---

## [v1.3] - 2026-11-06 — Legacy Vulkan Backend Maintenance
- Fixed first frame-cut `0xC0000005` / device-removed crash in the legacy Vulkan backend by omitting `SetDescriptorHeaps` replay on recorded command-list state restoration.
- Removed all 39 NVIDIA-derived `__small-*.spv` shaders from repository and release distribution; added `tools/check_no_nv.ps1` release guard.
- Full legacy snapshot remains accessible on git tag [`v1.3`](https://github.com/chuanloop/dlssnr-b390/releases/tag/v1.3).

## [v1.2] - 2026-11-05 — Initial Public Source Release (Legacy Vulkan Backend)
- Initial Vulkan DLSS-NR backend source release for Intel Arc B390 / The Witcher 3 DX12 with reproducible weight packing (`pack_b580_weights.py`) and offline verification.
