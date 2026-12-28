# 全局内存账本：只读设计与影响分析

全局账本仍在设计阶段。目标是解释进程内存峰值，不据此驱逐、调预算、调整预读或改变分配顺序。

已有的[物理分配跟踪](../include/o2n/phys_lifetime.h)覆盖游戏自行映射的地址区间。启用自有内存回收并通过启动自检后，运行时在物理锁内记录新增映射和实际解除的页。缺页恢复、临时归还、压缩及 SD 换出保留原代次。NVN 池按创建前的代次检查归还范围，冷页采样记录固定区间内最新代次和 GPU 目标。任一页重新分配都会让旧采样失效。

区间表固定占 64 KiB，另有计数和冷页记录开销。表满时只合并连续且合并后不超过 4 MiB 的区间，赋新代次，`root=0` 表示已失去精确归属。不能据此判定同一根分配。未能跟踪的范围不授权回收。`physical ownership` 中 `tracked_KiB` 只统计已知逻辑映射，不能计入 RAM 驻留合计。实机需核对 `missed`、`grouped`、`stale_samples` 和 `unknown_samples`，评估归因缺失对回收效率的影响。

## 1. 先回答哪三个问题

- **进程还剩多少？** 用同一次采样的系统 `TotalMemorySize - UsedMemorySize`，保留原始值、采样时刻和查询结果。`SystemResourceSize*` 是独立的内核资源口径，不能加进空闲 RAM。`memory_budget` 是报告给游戏的预算，不是物理上限。
- **是谁实际占着 RAM？** 按底层分配及其已驻留区间去重。CPU 地址、GPU pitch、图像别名、纹理和描述符是同一份存储的不同使用方式。只有独立分配的副本另计。
- **压力从哪来，恢复是否及时？** 分列逻辑需求、实际驻留、暂存和冷副本、等待及累计流量。分别报告快照与区间增量；不能把一段时间内释放过的字节当作当前余量。

## 2. 现有数据与缺口

“直接”指已有字段或成功事件，不等于都已输出日志；“派生”要求一致快照。所有地址范围均为半开区间，内部用字节，展示才换算 MiB。

| 范围和入口 | 直接可采集或复用 | 派生边界及需新增的跟踪 |
| --- | --- | --- |
| [进程和内核资源](../src/runtime/reclaim.c) `free_bytes`、`resource_left`、`g_low_run` | 系统总量、使用量、运行及窗口最低值和帧号；`g_reserve.held` 是已映射储备 | 查询失败当前可表现为 0，新增 `valid/rc`，不作为真实零余量。16 MiB 缺页准入余量不是另一笔已分配 RAM。48 MiB 启动堆与 24 MiB NPDM 系统资源分别列示，不能直接相加推算已用量。 |
| [懒堆](../include/o2n/commit.h) `O2nCommit`、[映射计数](../src/common/commit.c) | `base/limit/cap/shift`、`bitmap/chunks`、`holes/filling/cutting`、`zrec`、故障和 OOM 计数 | `o2n_commit_mapped_bytes` 按整块位图求和，不是精确驻留。排除已换出的原页；`PROBE` 仍有内存，`BUSY` 待确认。`holes` 只表示块有洞，需稀疏 4 KiB 掩码或限量核查。异常汇编、填页、解除映射和缩堆都要更新；缺一条路径就只能报上下界。 |
| [游戏自行映射](../include/o2n/gate.h) `O2nGatePhys`、[giveback](../include/o2n/giveback.h) | `mapped/peak` 是逻辑量；`out` 是当前归还量，`given/taken/deferred` 是历史量。`bits`、`fragment[256]`、`dropped` 和 `O2nGbKeep.bits/reused/lost` 提供区间状态 | 不从覆盖范围 `base+size` 推断所有页都分配过。仅同一范围、同一时刻、无过渡记录时可用逻辑量减当前未驻留量作核对。片段与整块互斥，不能从 `out` 再扣片段或 ZRAM 原页。已接入逻辑分配代次和局部拆分。仍需补齐回滚事件和独立驻留核算。 |
| [GPU 池和窗口](../src/runtime/nvn_priv.h) `NvnPoolHost/NvnRange/NvnTexHost`、[窗口用户](../src/runtime/nvn_range.h) | `slot/serial/cpu/size`、`alias/alias_off`、`range_revision`、`ranges/win/pins`、`share/users`、纹理 `gen/pool_serial/poff/bytes/ibytes`、`native_mb` | `range_bytes` 含重叠，`win` 是查询缓存。区分共享窗口、独立块、预映射、退休待完成。需将每段指向底层分配代次；`users.textures`、`has_buf`、注册次数不证明所有队列已完成。 |
| [GPU 索引](../include/o2n/spanset.h) `O2nSpanSet`、[虚拟映射](../src/runtime/nvn_vpool.c) `VpRun` | `seq/lost/tag/aux`；`voff/size/pslot/poff/backing_serial/pending/xmap`、`xgpu`、深度 `dkind/wanted` | 索引只做查找，不是全量所有权表。虚拟保留本身不占等量 RAM；待映射不证明物理池未驻留。需要别名边版本及失效原因。索引丢失、代次冲突或部分可见时不猜测、不补零。 |
| [物理压缩](../include/o2n/zram.h) `O2nZram`、[分配器](../src/common/zram_pool.c) | `slabs` 是已映射 slab 字节；`payload`、`O2nZramStats.allocated/align_waste/holes`、`spares` 是内部拆分。`chunks` 可跨 RAM、raw 和 SD。`PIN/pool_only` 提供部分来源信息 | 只把 `slabs` 计为这一存储区的 RAM，不能再加 payload 和备用 slab。按记录状态区分所在层。需要完整 pin 来源、有效期、最后访问证据、跨层转移编号；不能把累计节约当净驻留。 |
| [懒堆压缩](../src/runtime/zram.c) `g_store` 与 `g_z` | `g_store.store_pages × 4096`、`g_store.quarantined`、`buffer_held × chunk_size`、`now/made/back`、`pool_tags` | 32/64 MiB 仅为地址预留。共享尾页和解除失败的隔离页已计入 `store_pages`，直接恢复槽单列。待汇总各记录有效长度、转移中副本及实际释放结果。 |
| [SD 与堆换出](../src/common/heap_card.c)、[写线程](../src/runtime/card_writer.inc) | `card_bytes` 为有效载荷口径，`log.taken/nslots` 为日志槽位口径，`raw_pending/write_count`、`heap.written/saved`、`fallback_chunks`、`read_hits/read_evictions`、错误计数 | 槽预留、已发布、待读、退休待清理分列；非日志布局不能套用日志槽公式。`o2n_zram_card_bytes(count)` 包含内嵌 raw、读缓存、写缓冲和链接表；不要重复计入。另跟踪独立 age 表及其分配来源。`written` 是累计量，不是当前占用；缓存领取包含探测，不是避免读卡次数。 |
| [音频](../src/runtime/ipc.c) `AudStage`、[视频](../src/runtime/video_mem.c) | `handle/index/epoch/base/size/cap/active`、`slices/uncertain/live`；视频 `g_mapped/g_peak/g_returned`、warm 槽；movie 与 vdec 各自输入容量、队列和帧所有权 | 游戏原池先归到底层分配，DSP 暂存是另一份数据，但可能已包含在启动堆内；warm 是已映射视频内存的子集。补齐 malloc 回退、AVFrame、NV12/原生图像导入、DSP 确认/分离与分配来源。不要按理论槽位上限估算实占。 |
| [图形服务](../src/runtime/nvn_dk.c) `g_arena/g_code_*`、[FG](../src/runtime/nvn_fg.c)、[RomFS](../src/runtime/romfs_io.c) | arena 当前扩展量及峰值、代码块 used/size/备用块、队列 scratch、FG `armed/fence`、`BlockSlot` 及预读命中/绕过 | 区分父级 arena 和子分配；原始代码、转换后代码、临时副本分列。补齐 FG 工作区实际分配来源、跨队列完成值、读缓存实际容量及共享 scratch 标识。文件大小、缓存有效长度和读取流量均不是 RAM 实占。 |

## 3. 去重方案：存储、映射、引用分开

建议增加三个**逻辑视图**，优先从原表导出，不另建覆盖整个游戏的逐页表。

1. `Backing`：键为 `(进程启动代次, 分配来源, 分配序号)`，记录父分配、逻辑区间、驻留区间或上下界、用途、精度、最后一次成功变更。地址复用必须换代；部分解除只拆掉交集，保留两端的身份和偏移。只有根分配参与 RAM 总计。
2. `Mapping`：键为 `(池槽, serial, range_revision, 映射种类, 起止地址)`，另带 `backing_id/offset` 和 pending、共享、别名状态。对游戏提供内存的池，先用 CPU 区间匹配已有根；不能把池槽当物理分配 ID。对无 CPU 地址的导入块必须追到创建来源，否则标未知。
3. `Use`：纹理槽及代次、视图、CPU/SVC/DMA 引用、队列提交与完成序号、恢复来源、最近访问证据、恢复次数、所属场景。多用途共享区只记一次 RAM，可打多个标签，按用途展示时单列 shared，不把每个标签再相加。

**解析顺序**：先校验非空、加法不溢出、代次和完整覆盖；虚拟池按每个 run 切段，转换为 `poff + (voff_in_request - run.voff)`；校验物理槽和 `backing_serial`。普通别名按 `alias_off` 转换，共享窗口按实际 CPU 偏移还原。pitch、generic、depth、ximg、块视图都指向同一根的相应子区间。缺页、pending、无 xmap、过期 serial、环形引用或缺失导入来源，标记 `unknown`，不能从首地址外推。映射是否可用与后备是否仍驻留是两个问题。

在各根内合并相交区间，再与驻留区间求交；不同根之间只有明确共享证据才合并。不能以内容哈希、相同长度、相同虚拟地址或相邻地址认定共享。设备导入若无法证明独立分配，进入未归因项而不是新增收费项。

**核对示例**：同一 64 MiB 根有 CPU 映射、GPU pitch 和 generic 别名，另有两个 40 MiB 窗口重叠 16 MiB，窗口并集仍为 64 MiB。若其中 16 MiB 已换出、独立 slab 实际占 8 MiB，相关 RAM 为 48 + 8 = 56 MiB，不再加 16 MiB 原始记录或窗口。若 slab 已存在，单次回收净额应按前后实际变化计算，不能套用 8 MiB 比例。

## 4. 时间口径与采样成本

- 当前 [Shadow](../include/o2n/mem_wait.h) 用 `max(free - hint, 0)` 估算扣除潜在需求后的余量。收到 `O2N_WAIT_PRESSURE` 或余量低于 96 MiB 时进入紧张状态，已紧张时低于 160 MiB 保持。快速下降或低于 256 MiB 时进入观察状态，稳定一秒再恢复。`samples[]` 记录轮询次数。`peak_hint` 记录采样期间最大的需求提示值。`o2n_gpu_forecast` 同时接收大额物理映射和 NVN 建池提示，不能把两次提示相加当两笔实际申请。
- [读卡延迟](../src/runtime/reclaim.c) 从已入队到结果发布，按物理/懒堆分别累计 15 桶，P95 是桶上界，最后一桶仅表示大于 8192 ms。不含入队前竞争和发布后解压、映射等待；新增 `fault_id`、首次等待、排队、发布、映射成功/终止及重试原因，按窗口差分再算分位数，不平均各窗口 P95。
- 每个来源附 `epoch/seq/tick/frame/quality`。服务线程导出稳定摘要，主管线程只读；物理所有者下只拷贝计数，释放后再整理。禁止在暂停区等物理锁、在异常入口等待或分配、在游戏线程扫描全表。版本变化、锁忙、队列溢出标为不完整，下一轮重采；旧数据不冒充当前值。
- 建议先复用现有日志节拍，限量导出变更区间；试验上限为双缓冲各 1024 条、每条最多 48 字节，共 96 KiB 记录空间，不含索引。满时记录丢失并停止归因，不扩容、不背压。排序与区间并集尽量放在 PC 离线做。新增开销必须单列，测量采样前后 CPU 时间、日志量、帧时间和最低空闲值。
- 对账量为 `系统已用 - 同期可证明的独立驻留并集`。保留有符号差值；负值提示重复、时序错位或口径错误，正值包含未观测分配、驱动及其他开销，均不能直接判定为泄漏。分配/释放、压缩、写卡、恢复只在成功后记状态转移，撤销和失败保留旧状态。写入、flush、校验和发布期间同时存在的独立副本按各层分别记账。

## 5. 评审和验收条件

- 合成用例：三种别名、局部重叠、跨两个物理池、同址换代、窗口撤销但原页仍在、4 KiB 残页、DMA 与 GPU 共用、异步写失败、已读未恢复、计数器回绕及不完整快照。查证未归因量不会变成可释放量。
- 真机分开比较主线、原本地移植、仅诊断版；同一游戏固定配置、素材、频率、显示模式和 SD，记录进场前、加载峰值、退场及二次加载。对齐进程余量、虚拟映射、内核余量、slab、当前卡槽、故障恢复和音画表现。不同游戏不共用结论。
- 未证明别名身份、写入状态、跨队列完成和可重建性之前，账本只有解释权，没有释放权。当前设计没有新增任何主动策略。
