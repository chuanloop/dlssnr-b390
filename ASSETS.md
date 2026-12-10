# Assets & Redistribution Policy

[English](#what-is-included) · [中文说明](#仓库包含与不分发边界)

## What Is Included

This repository (`dlssnr-b390` v1.4) is **strictly source-only**. It contains only source code, build scripts, network layout metadata, and documentation:

| Path | Contents | License |
|---|---|---|
| `bridge/` | DX12 + Level-Zero zero-copy interop bridge (`engine.cpp`, `processor.cpp`, `frame.hlsl`, generated glue headers, build scripts) | MIT |
| `esimd-kernels/` | Intel Xe3 (Arc B390 / Panther Lake) ESIMD XMX DPAS inference kernels (`common/`, `full/`, `small/`) | MIT |
| `extractor/` | Offline local weight extractor (`intel_nr_extract.cpp`, expected hash tables) | MIT |
| `manifests/` | Dispatch plans and pool/matrix metadata for Full (71-layer) and Small networks | MIT |
| `installer/` | PowerShell GUI manager, CLI installer, game compatibility rules, and clean INI templates | MIT |
| `launcher/` | C#/.NET WPF launcher source code | MIT |
| `optiscaler-overlay/` | Modified/added OptiScaler host integration files (21 files) | GNU GPL v3 |
| `tools/` | Automated source-only release guard (`check_no_nv.ps1`) | MIT |

## What Is NOT Redistributed (User-Supplied Locally)

To strictly respect third-party copyrights and software licenses, **none of the following files are included in this repository or its GitHub Releases**:

| Asset | Reason | How to Obtain |
|---|---|---|
| `nvngx_dlssnr.dll` (NVIDIA DLSS-NR runtime) | Proprietary copyrighted NVIDIA software | Supply your own lawfully obtained local copy |
| Neural network model weights (`*.bin`, `*.delta`) | Derived from NVIDIA's model data | Extract locally from your own `nvngx_dlssnr.dll` using `extractor/` |
| Compiled ESIMD AOT kernels (`*.zebin`) & DX12 bridge binaries (`nrvk_bridge.dll`) | Build artifacts | Compile locally from `esimd-kernels/` and `bridge/` (see [BUILD.md](BUILD.md)) |
| `OptiScaler` binaries & external SDKs (`nvngx_dlss_sdk`, Detours, etc.) | Third-party upstream project | Obtain from upstream [OptiScaler](https://github.com/cdozdil/OptiScaler) and apply `optiscaler-overlay/` |
| Intel `libxess.dll`, `libxess_fg.dll`, `libxell.dll` | Proprietary Intel XeSS SDK binaries | Obtain from Intel XeSS SDK or your game installation |
| AMD `amd_fidelityfx_*.dll` / FSR4 components | Third-party / vendor binaries | Obtain from AMD FidelityFX SDK or your game installation |
| ReShade / `AmdSpoofing.asi` / `fakenvapi.dll` | Third-party tools | Obtain from their respective upstream projects |
| Game files | Commercial software | Owned by respective publishers |

### Major Change in v1.4 Regarding Shaders

In `v1.3` (the legacy Vulkan architecture), users had to locally extract and recompile 39 SPIR-V shaders derived from NVIDIA's runtime (`__small-*.spv`).
**In `v1.4`, that legacy Vulkan SPIR-V pipeline is completely retired.** All inference kernels are written in Intel ESIMD (`esimd-kernels/`) and compiled locally with Intel's oneAPI compiler and `ocloc` into Xe3 AOT binaries (`ptl.zebin`), eliminating any dependency on NVIDIA-derived shaders.

## Automated Release Guard

Run the release guard before committing or creating archives:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\check_no_nv.ps1 -Path .
```

The script exits with code `1` if any NVIDIA runtime, weight binary (`.bin`/`.delta`), compiled shader (`.spv`/`.zebin`), or binary (`.dll`/`.exe`/`.asi`) is present.

---

## 仓库包含与不分发边界

本仓库（`dlssnr-b390` v1.4）**仅包含开源源码、构建脚本、网络清单元数据与文档**，严格不分发以下任何文件：

1. **NVIDIA 版权文件与衍生模型数据**：不含 `nvngx_dlssnr.dll`、不含由其离线抽取的模型权重（`*.bin` / `*.delta`）；用户须基于自身合法持有的本地文件通过 `extractor/` 在本地离线提取。
2. **已彻底告别旧版 Vulkan 派生着色器**：`v1.4` 全面切换为自研 Intel Xe3 ESIMD 内核源码（`esimd-kernels/`）+ Level-Zero AOT 架构，不再需要从 NVIDIA 运行时提取 39 个 `__small-*.spv`。
3. **第三方二进制与商业游戏文件**：不含 OptiScaler 二进制、Intel XeSS / XeFG / XeLL DLL、AMD FidelityFX / FSR4 DLL、ReShade、`fakenvapi`、`AmdSpoofing.asi` 或任何游戏本体文件。
4. **发布门禁校验**：提交与打包前执行 `.\tools\check_no_nv.ps1 -Path .`，若检测到任何禁止分发的二进制、权重或派生着色器将直接拦截报错。
