# dlssnr-b390 — Native Intel Xe3 (Arc B390) DLSS-NR Backend (v1.4)

[![License: MIT](https://img.shields.io/badge/Core%20License-MIT-blue.svg)](LICENSE)
[![Overlay License: GPL v3](https://img.shields.io/badge/OptiScaler%20Overlay-GPL%20v3-green.svg)](optiscaler-overlay/LICENSE)
[![Target GPU](https://img.shields.io/badge/Target-Intel%20Arc%20B390%20(Xe3)-0071C5.svg)](#architecture-overhaul-v13--v14)

> **Source-Only Repository Notice**: This repository and its GitHub Releases distribute **source code, build scripts, network metadata, and documentation only**. It ships **no NVIDIA runtime (`nvngx_dlssnr.dll`), no NVIDIA-derived shaders, no model weights, and no third-party compiled binaries**. See [ASSETS.md](ASSETS.md) and [LICENSES.md](LICENSES.md).

[简体中文](README.zh-CN.md) · [Changelog](CHANGELOG.md) · [Build Guide](BUILD.md) · [Assets & Policy](ASSETS.md) · [Licenses & Credits](LICENSES.md)

---

## Major Release: v1.4 Architecture Overhaul

**v1.4 is a ground-up architectural rewrite** compared to `v1.3` (legacy Vulkan backend, preserved on tag [`v1.3`](https://github.com/chuanloop/dlssnr-b390/releases/tag/v1.3)):

| Dimension | v1.3 (Legacy Architecture) | v1.4 (New Native Xe3 Architecture) |
|---|---|---|
| **Compute Backend** | Vulkan (`dlssnr_core.dll`) + SPIR-V cooperative matrix | **Intel Level-Zero + ESIMD AOT (`ptl.zebin`)** targeting Xe3 XMX DPAS directly |
| **Inference Shaders** | Required 39 NVIDIA-derived `__small-*.spv` shaders | **100% original Intel ESIMD kernel source** (`esimd-kernels/`) — zero NVIDIA-derived shaders |
| **Network Profiles** | Small network only (108 dispatches) | **Both Full (71-layer) & Small networks** with L0–L3 weight optimization levels |
| **Multi-Pass & Enhancement** | Single-pass fixed pipeline | **Zero-lag synchronous same-frame residual enhancement** & **true synchronous 2-pass inference** |
| **GPU Telemetry & UI** | External INI / text file tuning only | **Native OptiScaler in-game panel** (2x2 presets, zh-CN/EN) + **real-time Intel NR GPU timing HUD** |
| **Game Support & Routing** | Primarily The Witcher 3 DX12 | **Multi-game DX12/DX11/Vulkan/RE Engine suite** with GUI manager, ASI whitelist, OptiFG→XeFG fix |

---

## Architecture Overview

```text
Game DX12 Render Queue (Pre-SR / Post-SR)
  │
  ├──► OptiScaler Host (optiscaler-overlay/, GPL v3)
  │      ├── CommandListProxy split & state restoration
  │      ├── nr_input_adapter.hlsl (HDR/SDR scene-linear normalization, MV & depth prep)
  │      └── Real-time Intel NR GPU timing & in-game control panel
  │
  ├──► DX12 ↔ Level-Zero Interop Bridge (bridge/, MIT)
  │      ├── Zero-copy shared GPU fences (prepared / network_done / output_ready)
  │      ├── Dedicated side copy/compute queue + frame.hlsl (Prepare / Bilateral Recover / OKLab PostFinish)
  │      └── Synchronous 1-Pass Residual Enhancement & True 2-Pass Dual-History Execution
  │
  └──► Intel Xe3 ESIMD AOT Inference Engine (esimd-kernels/, MIT)
         ├── Native Xe3 XMX DPAS compute kernels (common/, small/, full/)
         └── Local user-extracted tensors via extractor/ (no weights redistributed)
```

## Key Features in v1.4

- **Native Intel Xe3 (Arc B390 / Panther Lake) ESIMD Engine**:
  - Written specifically for Intel Xe3 XMX DPAS (`12 Xe3 cores / LPDDR5X-8533 / 35W TDP`).
  - Supports **Full (71-layer)** and **Small** network profiles, optimization levels **L0–L3**, and bilateral recovery upscaling.
- **Zero-Lag Synchronous Enhancement Pipeline**:
  - Eliminates cross-frame feedback lag and camera-pan lighting delay:
    - **Single-Pass Native**: Baseline neural rendering.
    - **Same-Frame Residual Enhancement (Default)**: Full-resolution OKLab perceptual lighting/detail boost with zero extra inference cost and zero frame lag.
    - **True Same-Frame 2-Pass Multi-Pass**: Executes two real neural passes within the same frame using independent dual temporal history buffers.
  - Native neural styles (`Classic`, `Natural`, `Cinematic`) with highlight-safe soft-shoulder tone curves and responsive CAS sharpening.
- **Integrated OptiScaler Host & Telemetry (`optiscaler-overlay/`)**:
  - Real-time `Intel NR: X.XX ms` GPU network & full-chain timing in the top-left performance overlay and main menu plot.
  - Streamlined 2x2 quick-preset panel (default 100% native scale, Simplified Chinese `zh-CN` / English).
  - **OptiFG (`FGInput=Upscaler`) → XeFG Fix**: Automatically captures FFX SwapChain creation on UE5 / FidelityFX SDK games so OptiFG + XeFG initializes reliably without being blocked by passive game FSR-FG swapchains.
  - Throttled, specific missing-DLL notifications for FidelityFX modules.
- **Unified Multi-Game Installer (`installer/`)**:
  - PowerShell WPF GUI (`Intel-NR-Manager.ps1`) and CLI (`Install-IntelNR.ps1`) with manifest-tracked clean install/uninstall.
  - **Strict Opt-In ASI Whitelist**: `AmdSpoofing.asi` is disabled by default (`LoadAsiPlugins=false`) for general games to prevent crashes, and auto-enabled only for whitelisted titles that require it.
  - Optional user-supplied FSR4 XMX & FidelityFX DLL deployment (checked by default in the manager; never overwrites a game's native `amd_fidelityfx_dx12.dll`).

## Repository Layout

| Directory | Description | License |
|---|---|---|
| [`bridge/`](bridge/) | DX12 + Level-Zero interop bridge (`engine.cpp`, `processor.cpp`, `frame.hlsl`, generated headers, build scripts) | MIT |
| [`esimd-kernels/`](esimd-kernels/) | Intel Xe3 ESIMD XMX DPAS inference kernels (`common/`, `small/`, `full/`) | MIT |
| [`extractor/`](extractor/) | Offline local weight extractor operating on user-supplied `nvngx_dlssnr.dll` | MIT |
| [`manifests/`](manifests/) | Network dispatch plans, pool tables, and matrix metadata (`full/`, `small/`) | MIT |
| [`installer/`](installer/) | PowerShell GUI manager, CLI installer, compatibility rules, and clean INI templates | MIT |
| [`launcher/`](launcher/) | Optional C#/.NET WPF launcher source code | MIT |
| [`optiscaler-overlay/`](optiscaler-overlay/) | Modified/added OptiScaler host integration files (apply over upstream OptiScaler) | GNU GPL v3 |
| [`tools/`](tools/) | Automated source-only release guard (`check_no_nv.ps1`) | MIT |

## Getting Started

1. Review [ASSETS.md](ASSETS.md) to understand which runtime files and weights must be supplied locally.
2. Follow [BUILD.md](BUILD.md) to compile `nrvk_bridge.dll`, ESIMD AOT kernels, `intel_nr_extract.exe`, and the OptiScaler host overlay.
3. Verify repository cleanliness before redistributing forks or source archives:

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\tools\check_no_nv.ps1 -Path .
   ```

## Credits, References & Licensing

- **[OptiScaler](https://github.com/cdozdil/OptiScaler)** & **OptiScaler-DLSSNR-PreSR-Multipass** (GNU GPL v3): Upstream upscaler/frame-generation host and Pre-SR multi-pass hook architecture. All derivative files in [`optiscaler-overlay/`](optiscaler-overlay/) are licensed under **GNU GPL v3** with full license text retained.
- **[mochizuki0323 / DLSSNR-AMD](https://github.com/mochizuki0323/DLSSNR-AMD)** (MIT, © 2026 mochizuki0323): Foundational DLSS-NR backend design, producer/consumer scheduling, network graph structure, and model extraction methodology.
- **[RenoDX](https://github.com/clshortfuse/renodx)** (MIT, © 2025 Carlos Lopez Jr.): Scene-linear HDR color-space adapter conventions.
- **dlssnr on intel** (community project): Early Intel platform DLSS-NR porting and integration concepts.
- **灰葉白鸠 (Bilibili)**: Technical support and testing assistance.
- **External ecosystems referenced (not bundled)**: Intel oneAPI / Level-Zero / XeSS SDK, AMD FidelityFX SDK (MIT), ReShade SDK (BSD-3-Clause), [OptiCaptureHost](https://github.com/tegraultra/OptiCaptureHost) (GPL v3), and [Magpie](https://github.com/Blinue/Magpie) (GPL v3).

See [LICENSES.md](LICENSES.md) for the full license breakdown and non-endorsement notice.
**Disclaimer**: This is an independent community open-source project and is not affiliated with, endorsed by, or an official SDK of Intel Corporation, NVIDIA Corporation, or Advanced Micro Devices, Inc.
