# Stage-2 Round 7 · 310.8 Full 离线验收

以 Round 6c 镜像为基线，`Run.ps1 -Mode Offline` 退出 0，`native/receipt.json` 为 `passed=true`。40/40 核均为 128 GRF，spill、scratch、private、a32.ss、间接 GRF、named barrier 均为 0。禁用缓存消息为 0，140 条权重预取均为 ca.ca。IGC 参数页的隐式 ca.cc 和像素参数的标量默认读使用编译器既有路径。C64 仍用 16,384 B SLM，普通与下采样路径的屏障分别为 6 / 8 道。[离线日志](../../cache/EXP-L0-ESIMD-STAGE2-20261126-GPU/round7-acceptance/offline-retest.log) · [逐核收据](native/receipt.json) · [ASM SHA-256](CARBON-ASM.sha256)

## 快解包与冻结材料

无损解包 256/256 个码字与原式逐位一致。66 个冷矩阵继续以 110,100,480 B u8 存储，294 个矩阵使用原生 FP16。150/150 原始材料逐位往返通过。已验收的 720p CPU 金标抽查为 0 ULP、0 位差。旧高精度 CPU 端点参照的 3 处历史舍入差异继续单列。下表是完整核指令数，涵盖快解包和运行时几何两个改动。

| 核符号 | Round 6c 指令 | Round 7 指令 | 变化 | Round 7 mad 128:w |
|---|---:|---:|---:|---:|
| `_ZTS11DeepVitHead` | 701 | 563 | -138 | 0 |
| `_ZTS12DeepVitBlend` | 383 | 443 | +60 | 0 |
| `_ZTS13DeepSplitDown` | 1150 | 961 | -189 | 0 |
| `_ZTS5DenseILi0EE` | 862 | 727 | -135 | 0 |
| `_ZTS5DenseILi3EE` | 801 | 661 | -140 | 0 |
| `_ZTS5DenseILi4EE` | 801 | 661 | -140 | 0 |
| `_ZTS6VitQkvILb0EE` | 1352 | 1039 | -313 | 0 |
| `_ZTS8DenseN16ILi1ELi16EE` | 387 | 315 | -72 | 0 |
| `_ZTS8DenseN16ILi1ELi32EE` | 503 | 436 | -67 | 0 |
| `_ZTS8DenseN16ILi2ELi16EE` | 381 | 315 | -66 | 0 |
| `_ZTS8DenseN16ILi2ELi32EE` | 501 | 436 | -65 | 0 |

仅将解包产生的 `mad … 128:w` 消除，其他运算仍可使用 acc0。Dense〈0〉的 FP16 cubic 和 VitQkv 归约保留编译器分配的 acc0。[解包前后 ISA 计数](../../cache/EXP-L0-ESIMD-STAGE2-20261126-GPU/round7-acceptance/codec-isa.json)

## 条带缓冲生命周期

初次设备验收的首错出现在 ord 4。原未分条带的显存池允许 block0_out 与 skip4 共用，同时也允许 skip4 与 block69_out 共用。条带录制使完整输入的读生命周期延长到最后一个条带。重放现在检查每条链的入口和出口地址，遇到冲突时为出口启用独立存储。720p 全图只需给 skip4 分配额外 16,515,072 B，无额外复制或发射。四种分辨率的 CPU 录制均验证入口与出口无重叠。修复只改主机绑定，全部 40 个核的 ISA 哈希一致。

## 动态条带与多分辨率

CPU 使用同一 AOT 镜像和读自 K6-MULTIRES 路由的推送参数，实际录制 193 个 ordinal，检查网格整除、Split16 窗口覆盖、ViT 映射、右侧与底部池化填充、条带依赖锥和出口唯一写入。两条 C32 链只把中间三发映射到临时双缓冲，Front 和 Tail 仍分别单次发射。在 720p，K=0 录下 217 次，K=3 录下 233 次，后者的两块条带暂存共 12,730,368 B。

| K6 网络输入 | L3 兜底容量 | auto K | 全图发射 | CPU |
|---|---:|---:|---:|---|
| 960x540 | 18 MiB | 2 | 225 | PASS |
| 1280x720 | 18 MiB | 3 | 233 | PASS |
| 1920x1080 | 18 MiB | 6 | 257 | PASS |
| 2560x1440 | 18 MiB | 11 | 297 | PASS |

Level Zero 可取缓存容量时按最大返回缓存计算 K。回放通过 `NR_STAGE2_C32_STRIPES=0|auto|K` 选择条带。四组 CPU 路由和绑定表由离线收据哈希封存。替代分辨率可由原生回放入口 `NR_STAGE2_ROUTE_DIR` 选择对应计划，配套输入与金标需匹配实际分辨率。正式设备验收使用既有 720p MARK24 4720。用户指定的 A/B 固定 M32×N16、Attention M16。[几何记录](../../cache/EXP-L0-ESIMD-STAGE2-20261126-GPU/round7-acceptance/geometry) · [计划收据](native/plan-receipt.json)

EXE SHA-256 为 `bf7a42ae985ae6636390cfce652e5915ab84b62e7f612f5d9d76e80ba78d1724`，zebin SHA-256 为 `df1f5f4bccc27ddf9dc6ebe35b093515cc6eb69556ab72f515c5740b9017e530`。Stage-2 实验目录最终 NTFS 分配 21,533,024 B。
