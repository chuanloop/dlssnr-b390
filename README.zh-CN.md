# dlssnr-b390 — Intel Xe3 (Arc B390) 原生 DLSS-NR 后端（v1.4 换架构大更新）

[![Core License: MIT](https://img.shields.io/badge/核心源码-MIT-blue.svg)](LICENSE)
[![Overlay License: GPL v3](https://img.shields.io/badge/OptiScaler%20集成层-GPL%20v3-green.svg)](optiscaler-overlay/LICENSE)
[![Target GPU](https://img.shields.io/badge/目标硬件-Intel%20Arc%20B390%20(Xe3)-0071C5.svg)](#v14-重大架构升级说明)

> **纯源码仓库声明**：本仓库及 GitHub Releases **仅分发源码、构建脚本、网络清单元数据与文档**，**不包含** NVIDIA 运行时（`nvngx_dlssnr.dll`）、**不包含**任何由其派生的着色器、**不包含**模型权重文件，也**不包含**任何第三方编译产物或二进制文件。详见 [ASSETS.md](ASSETS.md) 与 [LICENSES.md](LICENSES.md)。

[English](README.md) · [更新日志](CHANGELOG.md) · [构建指南](BUILD.md) · [资产与版权边界](ASSETS.md) · [许可与致谢](LICENSES.md)

---

## v1.4 重大架构升级说明

**`v1.4` 是一次彻底的底层换架构大更新**，全面取代 `v1.3` 的旧版 Vulkan / SPIR-V 后端（旧版架构永久保留在 [`v1.3`](https://github.com/chuanloop/dlssnr-b390/releases/tag/v1.3) 标签）：

| 维度 | v1.3（旧版 Vulkan 架构） | v1.4（全新 Intel Xe3 原生架构） |
|---|---|---|
| **计算后端** | Vulkan（`dlssnr_core.dll`）+ SPIR-V Cooperative Matrix | **Intel Level-Zero + ESIMD AOT（`ptl.zebin`）**，直驱 Xe3 XMX DPAS |
| **推理内核** | 依赖 39 个由 NVIDIA 运行时派生的 `__small-*.spv` | **100% 原创 Intel ESIMD 内核源码**（`esimd-kernels/`），彻底移除 NVIDIA 派生着色器 |
| **模型支持** | 仅支持 Small 精简网络（108 passes） | **同时支持 Full 完整 71 层与 Small 精简网络**，支持 L0–L3 权重优化档位 |
| **多层与画质管线** | 单遍固定管线 | **零延迟同帧残差增强** + **同帧双遍真多层推理**（双独立历史缓冲、无转视角滞后） |
| **监控与交互** | 仅支持手动修改 INI / `nr_tune.txt` | **内置 OptiScaler 面板**（2x2 预设、中英双语）+ **左上角 Intel NR 真实 GPU 耗时浮层** |
| **多游戏适配** | 主要针对《巫师 3》DX12 | **多游戏统一安装与管理套件**（DX12/DX11/Vulkan/RE Engine、ASI 白名单、OptiFG→XeFG 修复） |

---

## 新架构数据流总览

```text
游戏 DX12 渲染队列（Pre-SR / Post-SR）
  │
  ├──► OptiScaler 宿主集成层（optiscaler-overlay/，GNU GPL v3）
  │      ├── CommandListProxy 命令列表切分与状态还原
  │      ├── nr_input_adapter.hlsl（HDR/SDR 场景线性归一化、运动矢量与深度预处理）
  │      └── 游戏内控制面板与 Intel NR 实时 GPU 耗时监控浮层
  │
  ├──► DX12 ↔ Level-Zero 零拷贝桥接层（bridge/，MIT）
  │      ├── 跨 API 共享 GPU Fence 同步（prepared / network_done / output_ready）
  │      ├── 独立拷贝/计算队列 + frame.hlsl（Prepare / 双边恢复 / OKLab 后处理）
  │      └── 同帧残差增强 & 同帧双遍真多层同步调度
  │
  └──► Intel Xe3 ESIMD AOT 推理引擎（esimd-kernels/，MIT）
         ├── 针对 Panther Lake / Arc B390 Xe3 XMX DPAS 编写的原生 ESIMD 内核
         └── 消费由用户本地通过 extractor/ 离线提取的张量数据（仓库不分发权重）
```

## v1.4 核心特性

- **Intel Arc B390（Xe3）原生 ESIMD + Level-Zero 后端**：
  - 面向 Intel Core Ultra X9 388H / Arc B390（12 Xe3 / LPDDR5X-8533 / 35W TDP）专项设计。
  - 同时提供 **Full（完整 71 层）** 与 **Small（精简）** 双网络源码及清单元数据，支持 L0–L3 优化等级与双边恢复上采样。
- **零延迟同帧画质增强管线**：
  - 彻底告别旧版跨帧回馈滞后与转视角光影延迟：
    - **单层原味**：标准单遍神经渲染基准。
    - **同帧残差增强（默认）**：全分辨率 OKLab 感知光影与细节增强，零额外推理耗时、0 帧延迟。
    - **同帧双遍真多层**：单帧内连续执行 2 次真实神经推理，配备独立双历史缓冲，立体光影与材质层次最强。
  - 三套原生画面风格（经典通透 / 自然柔和 / 电影深邃）配合高光安全软肩曲线与有效 CAS 锐化。
- **OptiScaler 深度集成与兼容修复（`optiscaler-overlay/`）**：
  - 全线统一 `Intel NR` 状态显示，左上角监控浮层与主菜单图表实时输出 `Intel NR: X.XX ms` 及全链路耗时。
  - 2×2 等宽快捷预设与 4 组精简分区，默认简体中文（`zh-CN`）与 100% 原生分辨率。
  - **修复 `OptiFG (Upscaler) -> XeFG` 交换链未初始化**：在自带 FidelityFX SDK 的 UE5/DX12 游戏中自动接管 FFX 交换链创建，避免被被动 FFX 交换链拦截导致内置帧生成失效。
  - FFX 缺失提示 15 秒节流并明确提示具体缺失模块名。
- **统一安装与管理脚本（`installer/`）**：
  - 提供 PowerShell WPF 图形管理器（`Intel-NR-Manager.ps1`）与命令行安装器（`Install-IntelNR.ps1`），严格清单追踪与完整卸载还原。
  - **ASI 严格白名单策略**：默认采用安全原生伪装（`LoadAsiPlugins=false`，不自动注入 `AmdSpoofing.asi`），仅对确需 ASI 的白名单游戏或用户手动切换时启用。
  - 支持用户自备的 FSR4 XMX / FidelityFX 组件自动部署（不覆盖游戏原生 `amd_fidelityfx_dx12.dll`）。

## 仓库目录结构

| 目录 | 说明 | 许可证 |
|---|---|---|
| [`bridge/`](bridge/) | DX12 + Level-Zero 零拷贝互操作桥接源码与构建脚本 | MIT |
| [`esimd-kernels/`](esimd-kernels/) | Intel Xe3 ESIMD XMX DPAS 原生推理内核源码（`common/`、`small/`、`full/`） | MIT |
| [`extractor/`](extractor/) | 本地离线权重提取器源码（基于用户自备 `nvngx_dlssnr.dll`） | MIT |
| [`manifests/`](manifests/) | Full / Small 网络派发计划、内存池与矩阵元数据 | MIT |
| [`installer/`](installer/) | PowerShell 图形管理器、一键安装路由、游戏兼容规则与干净配置模板 | MIT |
| [`launcher/`](launcher/) | 可选 C#/.NET WPF 启动器源码 | MIT |
| [`optiscaler-overlay/`](optiscaler-overlay/) | OptiScaler 宿主集成补丁文件（21 个核心文件，需叠加至上游 OptiScaler 源码构建） | GNU GPL v3 |
| [`tools/`](tools/) | 纯源码发布门禁检查脚本（`check_no_nv.ps1`） | MIT |

## 快速构建与合规校验

1. 先阅读 [ASSETS.md](ASSETS.md)，确认需用户本地自备的运行组件与权重提取流程。
2. 按 [BUILD.md](BUILD.md) 分步编译 `nrvk_bridge.dll`、ESIMD AOT 内核、`intel_nr_extract.exe` 及 OptiScaler 宿主。
3. 提交或二次打包前运行发布门禁，确保不含任何受限二进制或权重文件：

   ```powershell
   powershell -ExecutionPolicy Bypass -File .\tools\check_no_nv.ps1 -Path .
   ```

## 致谢、引用与版权声明

- **[OptiScaler](https://github.com/cdozdil/OptiScaler)** 与 **OptiScaler-DLSSNR-PreSR-Multipass**（GNU GPL v3）：宿主超分/帧生成框架与 Pre-SR 多遍接入架构。[`optiscaler-overlay/`](optiscaler-overlay/) 目录下全部派生文件均遵循 **GNU GPL v3** 发布并保留完整许可原文。
- **[mochizuki0323 / DLSSNR-AMD（望月）](https://github.com/mochizuki0323/DLSSNR-AMD)**（MIT，© 2026 mochizuki0323）：DLSS-NR 社区后端架构、生产者/消费者调度、网络结构分析与提取工具的开创性参考。
- **[RenoDX](https://github.com/clshortfuse/renodx)**（MIT，© 2025 Carlos Lopez Jr.）：场景线性 HDR 色彩空间适配约定。
- **社区项目 dlssnr on intel**：Intel 平台 DLSS-NR 移植与集成思路参考。
- **B 站 UP 主 灰葉白鸠**：提供技术支持与测试协助。
- **外部生态依赖（均不随仓库分发）**：Intel oneAPI / Level-Zero / XeSS SDK、AMD FidelityFX SDK（MIT）、ReShade SDK（BSD-3-Clause）、[OptiCaptureHost](https://github.com/tegraultra/OptiCaptureHost)（GPL v3）、[Magpie](https://github.com/Blinue/Magpie)（GPL v3）。

完整许可明细、来源边界与第三方原文见 [LICENSES.md](LICENSES.md) 与 [`THIRD-PARTY/`](THIRD-PARTY/)。
**免责声明**：本项目为独立社区开源项目，与 Intel、NVIDIA、AMD 均无官方隶属、认证或背书关系。
