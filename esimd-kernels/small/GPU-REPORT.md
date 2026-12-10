# Stage-2 Small 310.9.16.0 B580 实机验收

全图 95/95 个逻辑 pass 为 **0 ULP、0 位差**。100 份 FP16 输出共 181,870,592 个值，Tail 共有 3,686,400 个 RGBA32F 值。14/14 个独立分段也全部逐位通过。

冻结输入为 1280×720 MARK24 4720 reset，逻辑帧 ID 24。固定 Dense M32×N16、Attention M16、C32 K=0，原生计划为 107 次发射。[已封存金标](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/mark24-4720-small-v2/fixture.json) · [95 发逐位日志](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/Replay-20261127-091340-7773988-18512/95-ordinal-check/native.log)

## 240 帧干净计时

| 路径 | 中位数 ms | p95 ms | p99 ms |
| --- | ---: | ---: | ---: |
| 冻结 K6-Small Vulkan network 设备，逐帧同步 | 7.8890 | 8.6755 | 9.0593 |
| 0–94 batch=64 设备 | 4.7767 | 5.1724 | 5.3642 |
| 0–94 batch=1 设备 | 4.7758 | 5.1166 | 5.2333 |
| 0–94 batch=1 主机录制至同步 | 4.9360 | 5.2708 | 5.4146 |
| 1–93 batch=64 设备 | 3.7762 | 4.0584 | 4.1678 |
| 1–93 batch=1 设备 | 3.7668 | 4.0281 | 4.2369 |
| 1–93 batch=1 主机录制至同步 | 3.9124 | 4.1952 | 4.4520 |

全图 batch=1 设备中位数较 K6-Small 设备网络基线缩短 39.46%。两条路径各自使用运行器的设备网络计时窗。[K6-Small 原始时间戳](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/All-20261127-091156-3062040-19500/k6-small-baseline/samples.csv) · [L0 实机收据](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/Replay-20261127-091340-7773988-18512/validation.json)

## 14 个独立分段

| ord | 家族 | 中位数 ms | p95 ms | p99 ms |
| --- | --- | ---: | ---: | ---: |
| 0–0 | Front | 0.4931 | 0.6244 | 0.7575 |
| 1–2 | C32 Encoder | 0.4099 | 0.4844 | 0.5274 |
| 3–6 | C64 Encoder | 0.3695 | 0.4643 | 0.5922 |
| 7–10 | C128 Encoder | 0.2525 | 0.2840 | 0.4455 |
| 11–16 | C256 Encoder | 0.1676 | 0.1854 | 0.2449 |
| 17–25 | Split16 Encoder + ViT Head | 0.1599 | 0.1843 | 0.2900 |
| 26–65 | ViT | 0.9900 | 1.1108 | 1.1992 |
| 66–66 | ViT Blend | 0.0104 | 0.0106 | 0.0114 |
| 67–74 | Split16 Decoder | 0.1332 | 0.1423 | 0.2421 |
| 75–82 | C256 Decoder | 0.1851 | 0.2096 | 0.2697 |
| 83–88 | C128 Decoder | 0.2838 | 0.3133 | 0.3986 |
| 89–91 | C64 Decoder | 0.3366 | 0.3713 | 0.5167 |
| 92–93 | C32 Decoder | 0.3456 | 0.4508 | 0.5716 |
| 94–94 | Tail | 0.4841 | 0.5801 | 0.6716 |

## VTune

24/24 项采集通过，8 个范围的 SLM bank conflicts 均为 0。下表的 DRAM 读写为采样窗口带宽。

| ord | XMX active % | SBID % | XVE idle % | ALU0+XMX % | DRAM R GB/s | DRAM W GB/s | L3 miss % | SLM BC |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 0–94 | 22.40 | 20.20 | 52.30 | 2.50 | 55.98 | 32.33 | 20.30 | 0 |
| 1–2 | 4.80 | 9.70 | 83.70 | 0.90 | 22.75 | 11.79 | 34.80 | 0 |
| 3–6 | 4.20 | 8.20 | 85.80 | 0.60 | 15.26 | 10.46 | 17.80 | 0 |
| 17–25 | 2.80 | 4.20 | 92.30 | 0.10 | 0.65 | 0.62 | 4.30 | 0 |
| 26–65 | 14.30 | 10.40 | 73.60 | 0.20 | 24.84 | 5.00 | 21.70 | 0 |
| 67–74 | 2.90 | 4.30 | 92.30 | 0.10 | 0.22 | 0.43 | 1.80 | 0 |
| 89–91 | 4.60 | 7.60 | 86.80 | 0.60 | 10.95 | 6.45 | 19.50 | 0 |
| 92–93 | 5.30 | 7.90 | 84.70 | 1.00 | 18.99 | 8.86 | 39.90 | 0 |

## 夹具修正与证据

首次比对只有 ord 14、15 报差。冻结 SPIR-V 在这两处均以 256 通道行步长写出，夹具解码此前按 16 通道分块处理。修正这两份张量的解码并复用同一份原始抓帧，另外 98 份解码张量的 SHA-256 保持一致。复验使用同一 EXE 和 ZEBIN，ord 6、14、15、75、89、92 及 Tail 全部逐位通过。[原始抓帧收据](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/All-20261127-091156-3062040-19500/capture/capture-receipt.json) · [首轮比对](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/All-20261127-091156-3062040-19500/95-ordinal-check/native.log) · [复验逐发日志](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/Replay-20261127-091340-7773988-18512/95-ordinal-check/native.log)

| GPU 锁 | 释放时间 |
| --- | --- |
| Capture 与首轮逐发 | 2026-11-27 18:12:29.5892896 JST |
| 复验、干净计时与 VTune | 2026-11-27 18:17:25.7164827 JST |

- EXE SHA-256 为 `bace579f9f30198b0f8a76d000026deb8ce9cfb07ba5465a6df67f16b9cdba5d`。
- ZEBIN SHA-256 为 `a419135d37848f8e12a0172704483fbf90c782e4d7b9c4010fdb4ece3b4aeaf8`。
- 实验目录 NTFS 分配 `11,091,464` B。

[首个锁收据](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/All-20261127-091156-3062040-19500/slot-receipt.json) · [最终锁收据](E:/NR-Workspaces-20261015/vulkan/cache/EXP-L0-ESIMD-SMALL-20261127-GPU/slots/Replay-20261127-091340-7773988-18512/slot-receipt.json) · [离线收据](E:/NR-Workspaces-20261015/vulkan/work/EXP-L0-ESIMD-SMALL-20261127/native/receipt.json)
