# Stage-2 Small 310.9.16.0 离线验收

`Run.ps1 -Mode Offline` 退出 0，`native/receipt.json` 为 `passed=true`。冻结 K6-Small 路由由 76 rows、222 buffers、108 个基础 pass 生成 95 个逻辑 pass。720p 路由核对 41 个 SPV，默认 K=0 录制 107 次原生发射。

## 资源与材料

- oneAPI 2026.1 BMG AOT、IGA 和宿主 ABI 通过 42/42 核。全部 128 GRF，spill、scratch、private、a32.ss、间接 GRF、named barrier 均为 0。最大 SLM 为 16,384 B。C64 常驻核用 16 KiB SLM 和 6 道动态屏障。ord 6 拆为 Output、PoolDown、DownProjection 三次发射。
- 153 条权重预取全为 `.ca.ca`，`.uc.ca`、`.ca.uc`、`.uc.uc` 均为 0。九个 u8 读取核的 `mad 128:w` 均为 0。29 个设备 ELF 代码段与 Full 封板逐字节一致。
- 70/70 份原始材料逐位往返，合计 112,800,768 个 FP16 字。去重后 42 个冷矩阵用无损 u8 存储，计 103,809,024 B。110 个其余矩阵用 FP16，计 17,983,488 B。256 个编码字节的新旧解包公式逐位一致。
- ord 6 的跨 tile 池化及 ord 75、89、92 的 `sx=-1` 坐标、OOB 处理和 CPU 边界取样通过。CPU 边界算例为 0 ULP、0 位差。MARK24 实机复验确认 95/95 逐位通过，VTune 采样范围内 SLM bank conflicts 为 0。

| 分辨率 | ViT 活跃 / padding token | 默认发射 | C32 auto K（双向） | auto 发射 |
| --- | ---: | ---: | ---: | ---: |
| 960×540 | 192 / 0 | 107 | 2 | 111 |
| 1280×720 | 288 / 32 | 107 | 3 | 115 |
| 1920×1080 | 640 / 0 | 107 | 6 | 127 |
| 2560×1440 | 960 / 0 | 107 | 11 | 147 |

## 封存

| 产物 | SHA-256 |
| --- | --- |
| stage2_small.exe | `bace579f9f30198b0f8a76d000026deb8ce9cfb07ba5465a6df67f16b9cdba5d` |
| native/bmg.zebin | `a419135d37848f8e12a0172704483fbf90c782e4d7b9c4010fdb4ece3b4aeaf8` |

实验目录 NTFS 分配 `11,091,464` B，50,000,000 B 为验收上限。42 份反汇编 SHA-256 已逐一核对。[CARBON-ASM.sha256](E:/NR-Workspaces-20261015/vulkan/work/EXP-L0-ESIMD-SMALL-20261127/CARBON-ASM.sha256) · [plan-receipt.json](E:/NR-Workspaces-20261015/vulkan/work/EXP-L0-ESIMD-SMALL-20261127/native/plan-receipt.json)

MARK24 抓帧计划含 100 个 FP16 张量、1 份 Front 控制和最终 Tail RGBA32F。观察层及 host 已编译并通过 CPU 自检，位于指定外部缓存。已完成 Small 独占实测。[GPU 工单](E:/NR-Workspaces-20261015/vulkan/tickets/L0-ESIMD-SMALL-20261127-GPU.md)

实机验收通过。[GPU 实机报告](E:/NR-Workspaces-20261015/vulkan/work/EXP-L0-ESIMD-SMALL-20261127/GPU-REPORT.md)
