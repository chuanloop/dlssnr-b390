# Licenses, Provenance & Acknowledgements

## 1. Repository Licensing Summary

This repository uses clean directory-level license separation so every upstream license requirement is respected verbatim:

| Scope | License | License Text |
|---|---|---|
| Core Xe3/L0/ESIMD backend & tooling (`bridge/`, `esimd-kernels/`, `extractor/`, `manifests/`, `installer/`, `launcher/`, `tools/`) | **MIT License** | [LICENSE](LICENSE) |
| OptiScaler host integration overlay (`optiscaler-overlay/`) | **GNU General Public License v3.0 (GPL-3.0)** | [optiscaler-overlay/LICENSE](optiscaler-overlay/LICENSE) & [THIRD-PARTY/GPL-3.0-OptiScaler.txt](THIRD-PARTY/GPL-3.0-OptiScaler.txt) |

---

## 2. Upstream Projects & Attributions

| Project / Author | Role & Relationship | License | Notice / Link |
|---|---|---|---|
| **OptiScaler** (`cdozdil/OptiScaler`) & **OptiScaler-DLSSNR-PreSR-Multipass** | Upstream upscaler/frame-generation host and Pre-SR multi-pass hook framework; `optiscaler-overlay/` contains modified/added host integration files | GNU GPL v3 | [THIRD-PARTY/GPL-3.0-OptiScaler.txt](THIRD-PARTY/GPL-3.0-OptiScaler.txt) · https://github.com/cdozdil/OptiScaler |
| **mochizuki0323 / DLSSNR-AMD（望月）** | Foundational community DLSS-NR backend architecture, producer/consumer scheduling concepts, network graph analysis, and extraction methodology | MIT, © 2026 mochizuki0323 | [THIRD-PARTY/mochizuki-DLSSNR-AMD-LICENSE.txt](THIRD-PARTY/mochizuki-DLSSNR-AMD-LICENSE.txt) · https://github.com/mochizuki0323/DLSSNR-AMD |
| **RenoDX** (Carlos Lopez Jr.) | Scene-linear HDR ↔ SDR proxy color-space conventions | MIT, © 2025 Carlos Lopez Jr. | [THIRD-PARTY/renodx-LICENSE.txt](THIRD-PARTY/renodx-LICENSE.txt) · https://github.com/clshortfuse/renodx |
| **Intel Level-Zero C API Header** (`esimd-kernels/common/official/ze_api.h`) | Build-time Level-Zero API header (`v1.20-r1.20.41`) | MIT, © 2019–2026 Intel Corporation | Embedded SPDX header (`SPDX-License-Identifier: MIT`) · https://github.com/oneapi-src/level-zero |
| **dlssnr on intel** (community project) | Reference for Intel platform DLSS-NR porting and integration patterns | Community reference | — |
| **灰葉白鸠 (Bilibili)** | Technical support and community testing | Acknowledgement | — |

---

## 3. External Dependencies & Ecosystem Tools (NOT Bundled)

None of the following software, SDKs, or binaries are included in this repository. Users or builders obtain them directly from their respective upstream sources under their own licenses:

| Component | Usage | License / Source |
|---|---|---|
| **Intel oneAPI DPC++/C++ Compiler, Level-Zero API & `ocloc`** | Build-time compilation of `esimd-kernels/` and `bridge/engine.cpp` | Intel oneAPI / MIT (Level-Zero loader) · https://github.com/oneapi-src/level-zero |
| **Intel XeSS / XeFG / XeLL SDK** (`libxess.dll`, `libxess_fg.dll`, `libxell.dll`) | Optional runtime upscaling & frame generation | Intel XeSS SDK License · https://github.com/intel/xess |
| **AMD FidelityFX SDK** (`amd_fidelityfx_*.dll`, Optical Flow) | Optional runtime upscaling / frame generation / optical flow | MIT (SDK) / AMD EULA (prebuilt signed DLLs) · https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK |
| **NVIDIA `nvngx_dlssnr.dll` & model weights** | User-supplied local source for offline weight extraction (`extractor/`) | Proprietary NVIDIA software — **strictly never redistributed** |
| **ReShade SDK** (Patrick Mours) | Optional external capture/shader route referenced by installer scripts | BSD-3-Clause · https://github.com/crosire/reshade |
| **OptiCaptureHost** (`tegraultra/OptiCaptureHost`) & **Magpie** (`Blinue/Magpie`, `SAOG0721/Magpie`) | Optional external capture routes referenced by installer scripts | GNU GPL v3 |
| **Windows SDK (D3D12 / DXGI / FXC / DXC) & MSVC Runtime** | Build-time and runtime system dependencies | Microsoft License Terms |

---

## 4. Rights & Non-Endorsement Boundary

- **No vendor endorsement**: This is an independent community open-source effort. It is not an official SDK, product, certification, or endorsement of Intel Corporation, NVIDIA Corporation, or Advanced Micro Devices, Inc.
- **No proprietary redistribution**: Model weights (`*.bin`, `*.delta`), NVIDIA runtime files (`nvngx*.dll`), NVIDIA-derived shaders, compiled AOT binaries (`*.zebin`), and third-party DLLs/EXEs are strictly excluded from this repository and enforced by `.gitignore` and `tools/check_no_nv.ps1`.
- **Trademarks**: Intel, Arc, XeSS, NVIDIA, DLSS, AMD, and FidelityFX are trademarks of their respective owners.
