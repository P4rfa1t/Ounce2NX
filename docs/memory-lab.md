# Ounce2NX 内存压力测试

## 首选版本 · 由 o2n-game 驱动的 Switch NSP 3.1

安装 `build/runtime-lab/O2N-Runtime-Lab-3.1.0-运行时构建号-测试游戏构建号.nsp`，从 HOME 打开 **O2N 运行时内存测试**。它与 1.0 独立版使用不同的程序 ID，可同时保留。包内自带合成测试游戏，不需要游戏转储、着色器包或额外的 SD 游戏文件。建议预留至少 2 GiB 空间。先保存游戏进度，长测时请接电并保持散热。

1. 进入 Ounce2NX 启动画面后选择启动游戏。看到 `Running inside o2n-game` 后，上下选档，A 开始。先跑第一项 `Full cycle`，实际时长约 120 秒。B 停止并保存，+ 退出。进入和退出压力很高的阶段时可能需要等待映射或清理完成。
2. 核对 `Frames`、`Worker` 和 `Block checks` 持续变化，观察 `Errors`、`Refused` 和最低余量。第二档重复 1 小时。第 3 至 5 档各 10 分钟，分别侧重突增、堆积、分散释放与 NVN 池重叠。时间按实际经过的时间计算。请保持前台，避免把休眠时间算进压力时长。
3. 每次测试后复制 SD 卡上整个 `switch/ounce2nx/games/o2n-runtime-lab/logs/` 目录，尤其是 `last.log` 和对应的 `run-编号/trace-*.csv`。若程序没有进入菜单，也请保留启动日志。下一次启动前先保留本次记录，运行时会轮换日志。仅保留 CSV 会漏掉后台回收信息。

### 3.1 全项长测 · 2 小时

从第一项按一次上，选中第 14 项 `All systems / 2 h (4 x 30 min)`，按 A 开始。每轮 15 段，每段两分钟，连续四轮，共 60 段。屏幕显示轮次、段号和当前负载。B 提前停止并保存，+ 停止并退出。

三路 RomFS、DSP 音频、3D 绘制与回读、GPU 池轮换、并发堆校验、热页改写和每分钟一次的文件校验贯穿全程。每轮依次使用基础循环、突增、累积、碎片、高密度、读盘、热页、绘制、换区、音频、临界回收和耐久负载，再连续三段混合场景。沿用各模式的压力规律，不按原菜单时长逐个重启。前台停顿也计时；不要休眠。它不模拟游戏专属逻辑，也不提供真实游戏的帧生成测试。

同一目录内收齐所有 `trace-*.csv`。`leg_begin` 记录段号和原模式编号（从 0 开始）。`leg_audio`、三条 `leg_read` 的 bytes 是本段送流、各通道读取量；`leg_gpu` 的 id 是绘制步数，bytes 是本段微秒数；`leg_gap_us` 记录采样秒数和最大主循环间隔。`leg_end` 的 bytes 是本段最低可用内存。`leg_partial` 表示中途结束，`legs_missed` 表示时间跳过了整段。

`leg_end` 的 rc 非零是覆盖警告，按位相加：1 音频无进展，2/4/8 三路读取未增长，16 绘制无进展，32 后台校验未增长，64 热页未命中，128 未完成块校验，256 未做文件校验，512 采样不足 90 秒，1024 临界段未观测到低于 24 MiB。它们不是数据损坏。请结合 `failed`、`coverage_warning`、`last.log` 和各段卸载后的余量判断。

### 3.0 新增档位

时间紧时直接选择第 13 项 `Game mix`。第一档仍是原有的两分钟基础检查，不包含全部新模块。声音测试会播放低音量的合成噪声，建议先调低音量。程序在释放内存时更新画面，清理耗时计入最终记录。结果页继续刷新，按 + 返回系统。

| 序号 | 菜单 | 时长 | 观察重点 |
| --- | --- | --- | --- |
| 6 | Dense / incompressible data | 5 分钟 | 每页填充高密度伪随机载荷，50 秒施压、10 秒减载。核对实际压缩率及 RAW 换出 |
| 7 | RomFS contention | 5 分钟 | 三路读取与自制着色器注册、GPU 绘制及换页并发 |
| 8 | Hot pages + writes | 5 分钟 | 交替访问不同区域，逐级扩大活跃范围并改写页内计数 |
| 9 | NVN rendering + pools | 10 分钟 | 自制三维街区，轮换 64、128、256 像素方形目标，监测绘制与回读 |
| 10 | Zone A / B streaming | 10 分钟 | 每 15 秒更换文件读取区域和活跃块组，重叠加载并周期性卸载 |
| 11 | Audio DSP | 5 分钟 | 真实 audren 单声道 48 kHz 送流，每 30 秒切换音频源范围 |
| 12 | Reserve + recovery | 5 分钟 | 每轮 12 秒以 16 MiB 为目标、8 秒回升至 768 MiB，保留映射安全余量 |
| 13 | Game mix | 15 分钟 | 同时运行地图、冷热页、混合数据、三路读取、GPU、音频和每分钟文件校验 |

### 如何读日志

- `event` 决定 `id`、`bytes` 和 `rc` 的含义。`op_us` 为已计时操作的微秒数。`failed` 表示测试失败，`aborted` 表示主动或系统中止。`finished` 仍需检查 `coverage_warning`、拒绝次数和实际工作量。错误退出或外层缺少最终报告时，以最后一次同步的 CSV、同一次启动的运行时日志和冻结快照交叉判断。
- `payload_percent` 的 id 是新块填充比例，前五档为选取约五分之一的整块填充。新模式按每页比例写入。每页检查首尾、脏标记及部分填充字，未做整页逐字比对。`revisits` 的 id 和 bytes 分别是累计回访和写次数。`edge_not_seen` 表示指定采样时刻未观察到低于 24 MiB。不要把测试主动拒绝或释放后重试记为运行时 OOM。
- `zone_stream`、`texture_random`、`small_random` 分别记录 1 MiB、64 KiB、4 KiB 请求的累计成功次数和字节。读取 32 MiB 合成 RomFS，逐字核对内容。小读取目标每秒 50、200、500 次循环。`read_peak_us`、`read_over_33ms` 的 id 为 0 至 2 的通道号，bytes 是累计最慢耗时或超过 33 ms 的次数。实际吞吐按相邻记录差值计算。是否真的和 SD 发生争用还要看 `raw_block_romfs` 和 `ext_read_yields`。
- `gpu_pools` 的 id 是当前额外池数，bytes 是累计创建数。目标逐级为 100、500、1000、1700，低余量会减少申请。`gpu_blocks` 单列原有的 8 MiB 压力池。`draw_check` 的 id 是注册对号，bytes 是目标边长。每次校验中心绿色三角，不能检测全屏所有瑕疵。`gpu_step` 的 bytes 为相邻绘制开始间隔（微秒），包含 CPU 施压与同步。2048 个注册标识对应两段自制着色器，重复加载可能命中缓存。用 `last.log` 核对实际加载与绘制、跳过量及 `backing_short`。
- `audio_budget` 的 bytes 表示 250、192、160、128 MiB 的活跃源范围，源分配保持 250 MiB，实际 DSP 注册缓冲区共 32 KiB。`audio_streamed` 记录累计送流字节，`audio_voice_drops` 记录丢声计数。无法由此确认游戏专属补丁、完整引擎资源生命周期、帧生成或实际音频池缩容效果。

### 哪些代码在运行

外层 `exefs/main` 是原样的 `build/o2n-game.nso`。启动器按标准 packed title 流程处理 `packed.ini` 和 `game.ini`，加载 `game/base/exefs/rtld` 和 `main`。这里的 `rtld` 是本项目生成的三页入口，它直接跳入紧随其后、能自重定位的 libnx 测试游戏。主模块通过正常改写的 SVC 请求内存，后台监督和回收仍由 `o2n-game` 负责。切勿将内层 `main` 单独作为主程序安装。

- 运行时日志的 `runtime (build ...)` 对应 NSP 文件名中的第一个构建号。`entering rtld` 表示准备进入测试游戏。2.0.1 由外层运行时管理性能设置，测试游戏不再重复打开 APM 会话。`O2N-LAB init` 记录各项服务的初始化结果。`game: O2N-LAB guest main entered` 表示进到测试代码。`nvnBootstrapLoader`、`NVN: device initialized` 和后续帧统计用于确认图形入口与提交进度。`O2N-LAB NVN setup failed` 表示没有成功初始化图形。建议保留 info 级别日志。
- 显示通过运行时的 NVN 设备、队列、双纹理和窗口提交。状态画面约每 250 毫秒刷新一次，`frames` 是测试程序发起的提交次数。它无法代替实际游戏的渲染帧率。`gpu_blocks` 是额外的压力内存池个数。没有直接调用独立版的压缩探针或 NVMap 注册逻辑。
- 测试游戏申请 512 MiB 逻辑堆，单独的 64 MiB 工作区由并发线程循环校验。`worker_checks` 和 `worker_peak_us` 记录累计访问次数和最慢一次的耗时。主线程以 8 MiB 为单位映射，写入和检查各 4 KiB 页的首尾标记，部分块还写入伪随机数据。释放前的读回可能触发真实缺页。当前轮次是否发生压缩、SD 换页和 OOM 等待，以 `last.log` 的 `memory pressure`、回收和等待统计为准。
- `total_bytes`、`used_bytes`、`free_bytes` 来自应用资源限额。`guest_total` 和 `guest_used` 是运行时向游戏报告的值，按采样更新。`tier` 是测试端按余量推算的等级。`reserve_denied` 表示测试程序在保留 16 MiB 的规则下主动拒绝下一块，`retry_ok` 表示释放后重新申请成功。不能把它算作系统 OOM 或运行时自动恢复。
- 余量允许时每分钟进行一次 `0x374000` 字节的文件写入和逐字节读回，缓冲区在 64 KiB 内交替偏移 `0x3000` 和 `0xf000`。`ipc_write`、`ipc_read`、`ipc_verify` 是应用层事件，底层文件服务可能拆分请求。临时文件 `ipc.tmp` 在正常清理时删除。CSV 每约 32 MiB 分卷，阶段切换和约每秒同步一次。掉电或强制关闭可能丢失最后几行。

默认压力策略见 [runtime-lab.ini](../config/runtime-lab.ini)，包括 512 MiB 交换区、提前压缩、自动突发回收和 5 秒 OOM 等待。首次启动会像普通 packed title 一样建立自己的 SD 游戏目录。沿用该目录已有的设置。包内不含设置应用，首次安装日志可能提示缺少可选的 `Ounce2NX.nro`。本包仅测试合成负载，实际游戏仍需单独复测。

### 重新构建 3.1

使用与项目相同的 devkitA64 环境生成 `build/o2n-game.nso`，再运行 `bash scripts/build-runtime-lab.sh`。在本机原有打包环境准备好 `external/bin/o2n-uam`（Windows 使用 `.exe`）。打包时会自动编译自制着色器，并用 `--pack` 生成内置 `romfs.o2n-pack/index` 和数据文件 `0`。3.0.0 使用了限于 SD 读取的 `romfs.o2n-img`，真机启动报 `0x2eea02`，请使用 3.0.1 或更高版本。主机验证程序需链接 `src/common/romfs.c` 以检查资源索引和读取偏移。可用 `--host` 指定已固定的运行时 NSO。

```powershell
py -3 -I -B -X utf8 scripts/pack-memory-lab.py --runtime
```

[主机验证程序](../tools/host/o2n_runtime_lab_check.c) 使用项目的加载器、改写器和挂钩代码。执行目录为 `build/runtime-lab/stage/测试游戏构建号前八位/romfs/ounce2nx/`。它不会执行 ARM 指令或调用 Switch 驱动。

## Switch 独立 NSP 1.0 · 底层对照版

安装 `build/memlab-switch/O2N-MemoryLab-版本-构建号.nsp`，从主菜单打开 **O2N 内存压力测试**。这是独立的自制应用，无需游戏文件。启动前请保存其他游戏进度并关闭游戏。建议先选第一项，长测请接电并保证散热。SD 卡建议预留 1 GiB 以上空间。测试有实际读写，余量低于 96 MiB 时会停止。未在实体机验证过的版本请先跑两分钟。

上、下选择，A 开始，B 停止并保存，+ 停止并退出。完成后按 + 退出。长测期间应用会请求系统临时关闭自动休眠。测试独占前台，切换到 HOME 或睡眠会影响实测时间。屏幕使用 libnx 内置英文字体。

| 菜单 | 实际运行时间和负载 |
| --- | --- |
| Full cycle | 2 分钟。热身、稳定负载、突增、累积、重叠、临界重试、分散释放、NVMap 注册、混合压力和卸载 |
| Endurance | 重复完整循环 1 小时 |
| Repeated bursts | 10 分钟。目标空闲量在 1024 和 32 MiB 之间切换 |
| Accumulation | 10 分钟。按每秒 24 MiB 收紧目标余量，末段压到 16 MiB 后再释放 |
| Fragment + NVMap | 10 分钟。轮换释放和重新分配，交替进行 GPU 驱动内存注册 |

测试通过 Switch 系统调用查询当前进程的总量和占用，以 8 MiB 为单位映射真实物理内存。在每个 4 KiB 页的首尾写入标记，释放前校验。申请前检查 16 MiB 余量，系统其他活动仍能改变实际余量。目标值受机器负载和映射速度影响。临界阶段如下一块会挤占保留区，记录 `reserve_denied`，主动释放一块，重试同一槽位并记录 `retry_ok` 或 `retry_failed`。`map_refused` 记录映射路径的失败。`nvmap` 记录驱动注册结果，不提交游戏渲染命令。

大约每 30 秒在余量允许时，独立的 4 MiB 探针使用项目的 `giveback` 和 `zram_pool`，测试压缩、撤销映射、写 SD 卡、CRC、按需读回以及全部 64 页的逐字节比对。遇到校验错误会停止并清理。程序不加载游戏，不运行完整游戏线程或后台回收器。`tier` 调用了项目的压力分级函数，仅供观察。日志中的时间与真实硬件和 SD 卡性能有关，不能直接当作游戏帧时间。

### 拿到真机日志

打开 SD 卡的 `switch/O2N-MemoryLab/run-编号/`，把整个文件夹打包保留。每次运行独立建目录。`trace-000.csv` 起按约 32 MiB 分卷，约每秒及阶段边界同步写入。硬退出可能丢失末尾记录。临时交换文件 `probe.tmp` 会在正常退出时移除。请保留 NSP 文件名中的构建号。真机 CSV 和下文的游戏账本日志是两种格式。

- `elapsed_us` 从本次运行开始计时。`phase` 是阶段，`event` 是具体动作。`sample` 尽量每 250 毫秒一次。`total_bytes`、`used_bytes` 和 `free_bytes` 是系统读数。`live_blocks`、`nvmap_blocks` 是测试持有的块数。
- `id` 在映射事件中是可复用的槽位，在探针事件中是页号或批量计数。`bytes` 在 `stage` 和 `sample` 中为目标空闲量，在结束行中为最低余量。`rc` 为操作返回码或校验状态，`zram_save` 使用项目回收枚举。`op_us` 记录被计时的操作，`max_gap_us` 为主循环最大间隔，包含日志写入和测试本身。
- 看最后一行的 `finished`、`aborted` 或 `failed`。核对 `live_blocks` 和 `nvmap_blocks` 回到 0，`errors` 为 0，`probes` 大于 0。`refused` 是映射或注册被拒的次数。`nv_ready` 非零说明驱动注册测试不可用。若缺少结束行，保留最后一个分卷和屏幕错误信息。

### 重新编译 NSP

在 Linux 或 devkitA64 容器中从仓库根目录运行 `bash scripts/build-memory-lab.sh`，需要 libnx 和 Switch 版 LZ4。然后在有 `npdmtool`、`nacptool`、`hacbrewpack` 和 Pillow 10.1+ 的电脑上运行下面的命令。使用项目已有的 `O2N_KEYS` 或家目录下 `.switch/prod.keys`，保持本机密钥在仓库外。

```powershell
py -3 -I -B -X utf8 scripts/pack-memory-lab.py
```

## 电脑辅助测试

在 Windows 项目根目录双击 [memory-lab.cmd](../memory-lab.cmd)，按回车就能跑快速测试。把一份或多份原始日志、日志 ZIP 拖到启动文件上，会先跑快速测试，再按各次启动的采样分开回放。所有操作在电脑上完成，不连接主机，不读游戏内容，不会实际占满电脑内存。

| 入口 | 模拟时长 | 每组原生轮数 |
| --- | --- | --- |
| 1 快速 | 20 个场景各 3 分钟 | 20 |
| 2 长测 | 20 个场景各 1 小时 | 200 |

每次会生成独立的 `build/memory-lab/时间-编号/` 和同名 ZIP。保留整包就能对照修改前后的结果。日志会持续写盘，长测前请留出空间。输入的原始真机日志不会被打进结果包，错误堆栈可能含本地路径，分享之前请检查。

## 怎么定位一次超时

1. 打开 `run.log`，找到出现问题的场景名。`summary.json` 的 `scenes` 包含首次受阻和首次超时的毫秒数、峰值、等待、恢复和退出前占用。`settings`、`workloads`、`sha256` 记录参数、事件表和程序指纹。
2. 在 `<场景>-events.csv` 找 `timeout` 或 `gpu_denied`，按 `request_id` 筛选，沿着 `request`、`blocked`、`retry` 找到 `recovered`、`release` 或失败。编号只在单个场景内有效。`wait_ms` 是等待时长，`detail` 里的 `event` 从 0 开始，对应事件表位置。`target` 指向被重新访问的内存组。`read_part`、`read_done` 和 `read_pending` 分别表示部分完成、读完和测试结束时仍未读完。
3. 回到 `<场景>.csv` 查看同一 `time_ms` 前后几秒。每 250 毫秒一行，不抽样。`start_free_kib` 是这一步开始时的余量，`free_before_kib` 是回收前的余量，`free_after_kib` 是回收并重试后的余量。`pending_before_kib` 和 `pending_kib` 对应重试前后。`tier` 从 0 到 4 依次表示正常、观察、紧张、紧急、有申请等待。等级 4 本身不能算作超时。

例如在默认 `avalanche` 中，第 35 秒编号 74 的 CPU 请求要 512 MiB，首次受阻时余量约 404 MiB。第 40 秒仍未满足，记录为一次 5 秒超时。对照编号 71 的读队列和编号 75 的 GPU 申请，就能检查大块分配、读卡和回收是否撞在同一时间窗内。

- 时间线中的 `oom` 和 `gpu_denied` 是累计次数。`packed_kib`、`spilled_kib`、`restored_kib`、`first_touch_kib`、`blocked_touch_kib` 是本步按原始数据量计算的变化。`zram_kib` 和 `sd_kib` 是实际计费容量。`read_pct` 和 `write_pct` 是本步带宽占比，策略使用上一步的写入占比。`own_chunks`、`raw_chunks` 是预算，单位 64 KiB。
- `end_live_kib` 是强制清理前超出基线的 RAM 占用，含压缩区。`end_sd_kib` 单独记录。`end_retained_kib` 是没有设置释放时间的逻辑大小，可能包含有意常驻的资源。`cleanup` 表示测试器收尾。`residual_kib=0` 只能说明测试器完成清理。判断泄漏需要看清理前的占用和周期卸载后的基线。
- `native-*.csv` 和 `capture-N.csv` 逐页记录原生模块的行为。按 `phase`、`round`、`step`、`page` 关联，页号从 0 开始，`-1` 表示整批。`sample` 为当轮外部余量。`write` 后的 `publish` 表示持久化成功，`torn_write` 会触发 `rollback`，`crc_error` 是注入的坏读。`restore_verified` 已逐字节验证，`external_relief` 表示测试器主动补足一页供重试。`cleanup_verified` 检查了残余页、槽位和请求。`slots` 是已用半槽，`free_pairs` 是仍能放下整页的空闲对数。
- `capture-N-samples.csv` 保留原始帧号、时钟、总量、已用量、空闲 KiB 和间隔毫秒。对应 `summary.json` 中的 `captures`，按输入顺序和成员名区分。没有有效采样的日志仅汇总，不记为回放通过。ZIP 仅读取 `crash.log`、`last.log` 和 `prev.log`，最多 12 份，单份上限 128 MiB，总计 256 MiB，每场最多 10 万个采样点。

`completed` 表示校验完成，允许故意施压引发超时。`strict_failed` 表示严格模式检测到超时、GPU 拒绝、访问受阻或未处理完的申请或读队列。`failed` 和 `interrupted` 记录程序错误或中断。`summary.json` 在每组结束时更新。正常异常退出会尝试打包。强制结束进程、断电或磁盘写满时，请查看已写入的目录，最后几行和 ZIP 可能不完整。

## 覆盖范围

| 场景 | 观察点 |
| --- | --- |
| `steady`、`leak`、`unload`、`recovery` | 稳定基线、每秒永久占用 32 MiB、周期卸载、压力解除后重试 |
| `spike`、`burst-train`、`pileup`、`avalanche` | 同一时刻突增 1003.5 MiB、连续随机峰值、缓存堆积、堆积后同时读卡和申请大块内存 |
| `lifecycle`、`overlap`、`fence`、`concurrent` | 加载与退出循环、新旧场景重叠、GPU 延迟释放、音视频和多路请求同时到达 |
| `churn`、`lazy`、`ipc-edge`、`mixed` | 反复换入换出、先申请后实际访问、同步请求临界点、带种子的混合负载 |
| `slow-sd`、`sd-blocked`、`sd-full`、`no-sd` | 2 MiB/s 慢卡、1 MiB/s 读队列拥堵、16 MiB 交换区、禁用交换。各场景会覆盖对应的速度或容量参数 |

原生部分每次用五组余量和噪声比例，扫描 8193 个边界点，注入映射及解除映射失败、写到一半中断和读回损坏。实际运行项目的 C 压缩、分页、槽位管理、归还和恢复代码。合成内存为 128 页共 8 MiB，另有 4 MiB 压缩区和 2 MiB 模拟卡。持续写入时用固定原始页预算测试存储路径。回放将真机采样的空闲量和时间间隔应用到这一小组测试页，没有原游戏指令、地址和访问顺序。

时间线单独使用项目的 C 准入、压力等级、预测和部分回收预算。默认总量 3285 MiB，基线 2240 MiB，交换区 512 MiB，读写共用 32 MiB/s。模型假设缓存压缩比 2:1，随机数据为 1:1，只有 `cache` 和 `raw` 可回收。它用资源持有时间近似 GPU 延后释放，用同一时间片内的请求模拟竞争。按需读回优先，随后处理普通读，再用剩余带宽写出。GPU 拒绝按 200 毫秒计，其余申请最多等待 5 秒。模型继续运行以收集后续失败，因此超时次数不等于崩溃次数。真实线程交错、驱动、系统调度、卡延迟和帧耗时仍需真机验证。

## 定制与复现

Windows 需要 64 位 Python 3.10+ 和 MSYS2 UCRT64 的 GCC、LZ4 开发库。启动器会查找标准 UCRT64 安装目录，也可设置 `MSYSTEM_PREFIX`。Linux/WSL 需要 Python 3、GCC 和 `liblz4-dev`，在项目环境中用 `python3` 替换下面的 `py -3`。临时编译的可执行文件和策略库只在本次运行中使用。

用固定种子重复两种负载。`--scene` 可重复，`--rounds` 控制原生轮数，`--seconds` 控制每个场景的模拟秒数。

```powershell
py -3 -I -B -X utf8 scripts/memory-stress.py --scene avalanche --scene mixed --seconds 3600 --rounds 200 --seed 12345
```

用严格模式检查预期稳定的场景。它不适用于故意泄漏的对照组。

```powershell
py -3 -I -B -X utf8 scripts/memory-stress.py --scene steady --strict --ram 3285 --base 2240 --swap 512 --speed 32
```

[自定义示例](../config/memory-lab.json) 从持续堆积开始，在第 35 秒同时加入 CPU、GPU 和同步请求。调整数值后从项目根目录运行。

```powershell
py -3 -I -B -X utf8 scripts/memory-stress.py --custom config/memory-lab.json --seconds 180
```

JSON 顶层为 1 至 128 条事件的数组，文件最大 64 KiB。每条必须有 `kind` 和 `mib`。大小按 1/16 MiB 递增，最大 16384 MiB。可用 `jitter` 指定同单位的随机浮动幅度，须小于 `mib`。`at` 是首次发生时间，`hold` 是申请成功后的持有时间，0 表示留到结束。`every` 是间隔，`count` 默认 1，0 表示持续重复。重复事件必须指定正间隔。时间单位为秒，按 0.25 递增。

`kind` 可取 `cpu`、`gpu`、`audio`、`video`、`ipc`、`pinned`、`cache`、`raw`、`lazy`、`read`、`touch`。`lazy` 只增加逻辑大小。`touch` 在本步新分配前按已有内存组的顺序尝试首次访问或换回，未找到目标记作 `no_target`，受阻部分单独统计。`read` 追加普通读任务。`read` 和 `touch` 不使用 `hold`。最多同时存在 4096 个已分配或等待的内存组、10 万个未完成读请求。
