# Ounce2NX 全流程最终审查报告

**2026-12-20 · 全部 32 项已有代码修复 · 真机与发布验证另列**

**基线**：`main` 的 `2642d3f2907da47e4795802cf662792e68f29796` 与审查时工作区改动。原始位置按该快照保留；“当前定位”指本轮修复后工作区。

[项目索引](#index) · [火纹专项](#fe) · [P3R 专项](#p3r) · [最新崩溃](#new-crash) · [工程检查](#checks) · [修改文件](#files) · [逐项原文与证据](#details) · [待验证事项](#pending) · [原文核对](#audit)

## 审查结论

**32 项均已有代码修复和对应主机检查，含高影响 13 项、中影响 17 项、低影响 2 项。** 整套发布和真机验收尚未完成。原分级仍为 1 条 `important`、31 条 `pre_existing`、0 条 `nit`。引文中的 `Fix:` 保留首轮建议，实际实现见各项修复记录。

- **先处理真机风险**：P3R 的两次完整故障发生在相同的渲染列表首次外部分配，分别卡在提交检查与更早的地址范围检查。新日志未加载候选补丁。原崩溃是否彻底解决尚未确认。详见[新旧两局对照](#new-crash)。
- **高影响修复边界**：主机验证覆盖双记录低内存读回、线程与页回滚、文件完整性、断连及并发。火纹现用 385 条替换，旧上限 384 的程序不能配新配置；中断发布保护需要新版运行时。没有安装、写设备、提交或推送。
- **后续四项**　[R08](#r08) 的旧块按 GPU 完成信号回收，[R15](#r15) 可干净生成并编译全部 296 个替换目标，[R17](#r17) 可独立输出 317 个文件，[R26](#r26) 的两份设置在保存失败时一起回滚。[R30](#r30)、[R31](#r31) 已在后续复查中通过。

首轮沿 NUP 输入、离线资源处理、转译、打包、传输、启动与游戏运行检查主要调用链。第二轮对同一改动复查未覆盖的代码段、调用方、边界值和中断行为，排除锁文件、生成文件和第三方引入文件的差异。两轮均受 32 条上限约束；首轮已占满，第二轮保留原文并补充验证证据，不重复计数。该清单不是对全部代码或全部设备场景无缺陷的保证。

<a id="index"></a>

## 按项目与影响程度查阅

原分级保留不变。`pre_existing` 表示问题早已存在，并不表示影响轻微。下表的**影响程度**是本报告补充的处置依据，不改变原分级，也不代表发生概率：**高**为合并前回归、运行中断、错误操作对象或数据完整性风险；**中**为功能、性能、状态或验证能力受损；**低**为主要影响存储回收和残留清理。各组按高、中、低排列，同级按首轮编号排列。

| 项目 | 高 | 中 | 低 | 共计 | 已改 / 仍开放 |
| --- | --- | --- | --- | ---: | ---: |
| [火纹｜着色器与预设](#group1) | [R01](#r01) | [R15](#r15)、[R16](#r16) | — | 3 | 3 / 0 |
| [P3R｜着色器缓存](#group2) | — | [R17](#r17) | — | 1 | 1 / 0 |
| [运行时｜内存回收与线程](#group3) | [R02](#r02)、[R06](#r06)、[R07](#r07) | [R09](#r09) | — | 4 | 4 / 0 |
| [运行时｜NVN 与视频](#group4) | — | [R08](#r08)、[R10](#r10) | — | 2 | 2 / 0 |
| [PC 工具｜NUP 与转译器](#group5) | [R11](#r11) | [R05](#r05) | — | 2 | 2 / 0 |
| [传输｜MTP、FTP 与着色器部署](#group6) | [R03](#r03)、[R04](#r04)、[R12](#r12)、[R13](#r13) | [R14](#r14) | — | 5 | 5 / 0 |
| [SD 卡｜RomFS 与分类清理](#group7) | — | [R18](#r18)、[R19](#r19) | [R20](#r20)、[R21](#r21) | 4 | 4 / 0 |
| [构建｜NSP 与工具包更新](#group8) | [R22](#r22)、[R23](#r23)、[R27](#r27) | [R24](#r24) | — | 4 | 4 / 0 |
| [应用｜设置与桌面任务](#group9) | [R28](#r28) | [R25](#r25)、[R26](#r26)、[R29](#r29) | — | 4 | 4 / 0 |
| [质量保障｜主机测试与发布](#group10) | — | [R30](#r30)、[R31](#r31)、[R32](#r32) | — | 3 | 3 / 0 |
| **总计** | **13** | **17** | **2** | **32** | **32 / 0** |

**状态读法**　全部 32 个编号均已改。已改仅表示代码与对应主机检查通过，设备和完整发布仍按各项的验证范围判断。

**首轮证据口径（历史）**：规则核对 1 条；主机复现 4 条；代码路径 23 条；样本验证 1 条；编译失败 1 条；断言失败 1 条；流程核对 1 条。只有“主机复现”“样本验证”“编译失败”“断言失败”表示观察到了相应现象；规则、代码路径与流程核对仅证明所述逻辑或配置存在，不表示现场已经发生。

<a id="fe"></a>

## 专项一｜火纹着色器全量与增量对照

**全量 296/296 个替换目标均可从当前转译输入重建，增量 87/87 与全量逐字节一致。** 原有 140 个缺口已补齐。当前转译器生成的代码与旧版本存在差异，其中 139 个目标改用新摘要，共更新 223 条映射。两条接触阴影映射仍共用原来的一个目标。部署需要同步更新配置、着色器包和支持 400 条规则的程序，不能只复制新配置。

| 检查对象 | 观察结果 | 能说明什么 |
| --- | --- | --- |
| 全量生成 | 空目录生成 299 个文件，含 296 个唯一替换目标和 3 个原键覆盖 | 385 个选项与源键组合逐项匹配，缺失 0。旧结果为 156 个替换目标加 3 个原键覆盖 |
| 增量生成 | `extra_variants` 预期 87 项，实际 87 项；与全量同选项、同源键的文本及规则摘要对照，0 项不一致 | 增量子集完整，两个生成入口在该子集一致 |
| 已有变更 | `spcf:ultra` 128 条、`gbuf:fast` 4 条，合计 132/132 条保留并匹配原摘要 | 这批变更与 87 项增量范围有交集 |
| 输出结构 | 未发现重复的生成项组合；受查 Ultra、G-buffer 的有效输出写入及所查副作用操作次数无差异 | 比较排除了写入未定义值的分支，未验证像素等价 |
| 配置与预设 | C 解析器读入 385 条规则，五档阴影 × FXAA Console × 两档升频 × 四档音频池，40/40 通过 | 容量 400。逐组验证模式回读、计划生成和音频池补丁字 |
| 严格构建 | 隔离配置和输入，无历史包或自定义输出。`prepare_swaps` 与 `build_swaps` 首次编译 296 项，第二次复用 296 项，失败 0 | 两次测试包读取一致，SHA-256 均为 `f78827f4514d642ea472f83df539111e7717d623df743c8604b50f9d650e4632`。仅打包替换模块，未改玩家原包 |

关联 [R01](#r01)、[R15](#r15)、[R16](#r16)。三个原键覆盖与替换目标独立。自动编译入口和独立缓存已接入。升频为 5-Tap Catmull-Rom 和 FSR 1 EASU-only，音频池为 250、192、160、128 MiB。250 MiB 保留原指令，其余三档各改一处。仍需在设备上对照阴影、半透明材质、法线与实际帧时间。

依据：[生成器](games/fire-emblem-fortune-s-weave/prepare_shaders.py) · [阴影预设](games/fire-emblem-fortune-s-weave/patches/21-shadow-filter.ini) · [G-buffer 预设](games/fire-emblem-fortune-s-weave/patches/26-gbuffer.ini) · [常规编译入口](tools/shaders/o2n_shbuild.py)

<a id="p3r"></a>

## 专项二｜P3R 262144 渲染列表候选补丁

> **仍待真机复测，原崩溃是否彻底解决尚未确认。** 补丁已制作，未在本次审查中安装。它不是对正式清单任一条目的关闭证明。

**原始现场**：运行时 `9193927d45fee475`，本次日志为 `texpool:600`，上一场才是 640。游戏在 20,539 次画面提交后停止，调用栈指向渲染列表首次外部分配时的 UE 内存提交检查。原日志没有当时的请求字节数、UE 剩余额度和原始 Num/Max。不能由系统空闲量或累计等待次数推断本次申请失败的完整原因。

**候选处理**　保护 256 个内联槽位和首次扩容，保留提交额度检查，新增地址预留失败和首次大额申请两个探针。不改 UE 额度、纹理池或已有外部列表的扩容策略。异常计数触发重置时，当前帧可能局部缺绘。

| 检查 | 结果 | 边界 |
| --- | --- | --- |
| 模块与补丁布局 | 57/57 条 main 预期原指令在 45 个不同地址匹配。合成布局实装三个探针与一个日志入口，剩余 6,154 个补丁字 | 配置 48 个选项、317 条映射、56 条补丁、29 行代码、3 个读取区域、1 个条件，解析错误 0。未启动商业游戏 |
| 既有回归 | 11 组追加、18 组容量选择，共 29 组合成 AArch64 状态通过 | 测试入口见下方源码；不与补充矩阵相加作为独立用例数 |
| 第二轮补充矩阵 | **216/216 组模拟边界测试全部通过**：12 个计数 × 9 个容量 × 2 种外部指针状态 | 已固化为 `test_append_boundary_matrix`，用 Unicorn 检查追加保护，执行止于跳回调用方；不是 216 组完整分配或实机测试 |
| 新候选包 | 25,924 字节，CRC 通过，仅有两份各 40,713 字节的相同配置 | 不含个人 `local.ini` 或设置文件。旧候选保持原样 |

补充矩阵的旧计数取 −2³¹、−256、−1、0、1、2、254、255、256、257、258、2³¹−1；容量取 0、1、255、256、257、512、16,384、2³¹−1、2³²−1；外部指针取空和非空。实际断言覆盖返回位置、栈指针、相关寄存器、列表字段、分组统计、邻接值与日志触发次数。未覆盖完整 UE 分配器、并发写入、后续复制和真实绘制。

**本轮诊断候选包**　[下载 P3R 262144 双路径诊断包](build/p3r-diag-qwih1iyf/P3R-262144-list-reserve-diagnostics-SD.zip)

- 新包 SHA-256 为 `80b51c61e4235f8ffa994229f95b4b897af0891fe24b12607a9dc4a5dc7a0280`。
- [上一版列表保护候选包](build/p3r-sd-esn4fmdo/P3R-262144-list-guard-SD.zip) 仍待真机复测，旧标识为 `0x38c` 和 198 字。

- 旧包 SHA-256 为 `e01d5e1fbae36840a810264ef2b8b95badfd9d56c958914af39fd360457e8e3f`
- 仅含 `switch/ounce2nx/games/persona-3-reload/game.ini` 和 `switch/ounce2nx/games/persona-3-reload/updates/262144/game.ini`。本地构建目录不随报告分发。
- 相关资料：[版本补丁源码](games/persona-3-reload/versions/262144/asm/19-list-growth.s) · [基础回归测试](tests/test_p3r_list_growth.py) · [交接记录](handoff.md)

**真机验收条件（未执行）**：确认活动版本为 262144、备份两份原配置并保留个人设置。先确认日志记录 56 条补丁、下列新版代码区标识和三个探针。分别复测原 `texpool:600` 路线和新 `texpool:540` 路线，越过 20,539 与 33,323 次画面提交并继续经过同一场景，观察崩溃及局部缺绘。记录 `render list reset`、`render list growth`、`UE reserve`、`Render list first allocation` 和 `UE OOM`；若 OOM 探针命中，保留 x19 请求字节数和 x20 + 0x20 起的三个 64 位计数。单次越过原故障点只说明该次未复现，不能单独证明根因消失。

<a id="new-crash"></a>

## 最新崩溃｜P3R 262144，两次分配失败的区别

**本次提供的 `logs (2)` 中，完整崩溃在 `prev.log`。** `last-summary.txt` 说没有最终报告，`last.log` 第 2657–2658 行记录到至少第 512 次提交，之后仍有信息，不能把 512 定为崩溃帧。`freeze-report.txt` 仅含 0、4、177 帧；第 177 帧之后已有第 256 和 512 次提交，不能用这些早期采样解释前一局停机。最新一局究竟是关闭、挂起还是其他中断，材料不足。

| 核对项 | 前次 ZIP 的 `last.log` | 本次 `prev.log` |
| --- | --- | --- |
| 游戏 / 运行时 | 262144 / `9193927d45fee475` | 相同，非本轮隔离构建；本地主模块 Build ID 与两局一致 |
| 纹理池 / 关闭时累计提交 | 600 MiB / 20,539 | 540 MiB / 33,323；第 22、188、21728 行。不能按提交次数比较不同路线的疗效 |
| 共同的分配调用 | `main+0x2b0c4bc → 0x188e134` | 相同。列表此前没有外部存储，按每项 8 字节申请，最终均至 `main+0x18697c8`、`sdk+0x17b124` 的主动 `svcBreak` |
| 不同分支，按调用方向列返回地址 | `0x188a354 → 0x1826c24 → 0x183a3f8`，提交额度检查 | `0x188a340 → 0x1826618 → 0x1826844`，预留区间检查，早于提交；第 21641–21653、21661 行 |
| 候选是否加载 | 54 条，代码区 `0x294`，139 字、14 分支 | 新目录两局均是同一旧布局（第 18、154–155 行）；未见两个新增入口。不是候选补丁失败的复测 |

**为何判断为地址范围检查**：对相同 Build ID 的本地模块只读核对。新栈返回 `0x188a340`，在后面的提交调用之前；`0x1826818` 起取拟议起点与本轮预留跨度之和，若超过管理器的上界，`0x1826840` 调用 UE 的 OOM 处理。该处传给 OOM 的值是区间上、下界之差，不能把它直接当作本次申请大小。启动行 215 显示 48 GiB 的默认虚拟预留补丁，并不能由此推断实际区间必为 48 GiB、已经用尽，或需要直接扩大它。

**内存与图形证据**：故障前最近一次进程采样为 2,845 / 3,285 MiB，剩余约 440 MiB；整局记录的最低余量为 182 MiB。逻辑映射 3,005 MiB，61,784 次映射、0 次失败；`834 × 5 ms` 是另一路累计等待计数，最后三次状态及最终报告都相同。最终 ZRAM 净节省 468 MiB，备用块 8，存储失败、保护拒绝、块映射错误和卡 I/O 错误均为 0。队列错误状态 0，938 个着色器载入、0 缺失、0 跳过、0 deko3d 错误（行 21599–21617、21659–21665、21672–21706）。这些数据不支持把这次停止直接归因于物理内存耗尽、备用块清空或 GPU 通道错误；不能排除更早的状态异常。

**判断边界与下一次采证**：正常首次外扩的量级是数百个指针，两次却都进入大块路径。异常计数、量化容量异常或预留区压力值得区分；当时的计数、容量、请求字节数和地址边界都没有被记录，不能声称已证实某个哨兵值、内存泄漏或特定插件导致。降低到 540 MiB 也发生了同类故障，不能只靠继续降纹理池来验收。

- 新诊断候选生效应看到 `56 profile patch(es)`、代码区 `0x3b8`、209 字 / 19 分支，以及 `main+0x2b0c1d8` 与 `main+0x2b0c418` 两处入口。代码起点 `0x2a0` 已超过这两局实际加载的范围。不要只凭运行时编号判断配置补丁是否存在。
- `UE reserve` 位于 `main+0x1826828`，只在候选终点超过上界时触发。x19 指向管理器，x9 和 x8 为下界和上界，x21 是内部调整后的大小，x22、x24、x27 分别为拟议起点、跨度、终点。同步读取 x19 + 0x28 起的 40 字节。上界减下界为区间长度，不能当作申请量。
- `UE OOM` 保留在 `main+0x183a3e0`，记录提交阶段 x19 的请求量以及 x20 + 0x20 起的三个计数。预留失败可能根本不会走到这里。
- `main+0x2b0c4b0` 只在首次外部申请的 x1 超过 128 KiB 时打印，记录实际字节数、旧计数及列表指针、Num、Max。边界 131072 不打印，131073 和 17179869176 打印。若保护先拦下异常容量，`render list growth` 中的 `would_bytes` 是原本会申请的大小，实际改用 512 个槽。正常分配仍经过条件判断，硬件开销待测。

<a id="checks"></a>

## 工程检查汇总

本轮新增或更新的核心文件包括 [回收调度](src/runtime/reclaim.c)、[卡写线程](src/runtime/card_writer.inc)、[压缩池](src/common/zram_pool.c)、[事件通知](src/runtime/movie.c)、[解码线程](src/runtime/movie_vpx.c)、[RomFS 读取](src/runtime/romfs_io.c)、[NUP](tools/host/o2n_nup.py)、[桌面后端](tools/engine/o2n_engine.py)、[部署](scripts/sdftp.py)、[打包](scripts/pack-game.py)、[分类删除](src/common/remove.c)、[桌面退出](src/gui/engine.cpp) 和 [进程管理](src/gui/proc.cpp)。原始条目中的行号和修复前复查记录用于追溯。

12 月 20 日复查通过严格 C11 **76/76**、汇编一致性 **33/33**、Linux 视频并发测试、Windows GUI 构建与双平台进程测试。Windows Python 全量回归启用了火纹本地转译输入，共 311 项，310 项通过、1 项跳过、0 项失败或出错，耗时 591.973 秒。Windows 跳过的 Linux pthread 通知测试已在 WSL 单独通过。随后补入的时钟校验与可选替换专项 2/2 通过，未叠加到全量统计。

Switch 运行时交叉编译与链接许可清单检查通过，Build ID 为 `d6824be03f5bd3da876be764e7067d9dc9b71a0d`。公开树、翻译、Git 空白、源文件编码及报告链接检查通过。线上 CI、正式发行包与本轮真机测试尚未验收。

以下表格保留 12 月 19 日历史结果。12 月 20 日复查以各编号的最新记录为准。

| 本轮范围 | 结果 | 限制或例外 |
| --- | --- | --- |
| Windows Python | **295/295**，含本地火纹干净重建、P3R 缓存、Unicorn、UE 归档、NUP、发布与设置删除保护 | 已显式启用真实转译输入用例，未跳过该项 |
| WSL 主机 C11 | **73/75**，严格 `-std=c11 -Wall -Wextra -Werror`，新增加的队列回收和设置恢复均通过 | 上次 71/73。两项失败单独复测相同，见 [R30](#r30)、[R31](#r31)。主机 AVC 用本地校验后的源码离线构建；未禁用断言或降级警告 |
| 事务 / 进程 | Windows、Linux 各 **18/18** 发布用例，含 9 个中断点；两端 C++17 进程测试通过 | 模拟存储和自建子进程。未强制真实系统复用 PID、设备断电或真实 DLL 占用；未用实际游戏密钥打包 |
| 游戏配置 | 火纹 40/40 组合、增量 87/87、既有变更 132/132。P3R 全量 317/317、增量 270/270、平衡 8/8 | 新版火纹配置需要配套重建包。P3R 全量仍需 17 个已验证的本地替换文件。旧样本时钟问题见 [R25](#r25) |
| 工程守门 | `make check-cave` 33/33；`check-i18n` 两套界面通过；改动 Python 19 份 AST；`make check-public`、差异及字节检查 | 未改 Bash。字节检查针对改动文本，不修改或收集私有游戏输出 |
| Switch | 最终离线隔离编译通过。NSO 2,517,522 字节，NPDM 1,740 字节，Settings NRO 2,894,036 字节，运行时链接许可检查通过 | 中间一次 Settings 构建遇到 GCC 内部错误，独立重建成功。未安装或改变设备 |
| Windows | UCRT64 Settings 构建及 8 个 PE 文件依赖检查通过，设置回归在 Windows 和 Linux 都通过 | 前次 GUI 与旧载荷的安装冒烟结果只作历史记录，本轮未构建整套发行 ZIP 或 AppImage |
| 转译器 | 现有转译器自检通过，含 TXQ 分量 2。桌面检查仍把旧版报为可用，版本标记不匹配；前次完整对照 RawWindow min/max 旧 0/2、新 2/2 | 本轮未替换本机工具，未重做历史两套完整转译实验 |

<a id="files"></a>

### 本轮修改文件

累计 54 份非私有变动文本，含 32 份实现、接口或配置，20 份测试，2 份报告及交接。相对最初备份统计，排除原有且未再修改的 G-buffer 配置、私有着色器和临时构建物。

- `games/fire-emblem-fortune-s-weave/patches`　[21-shadow-filter.ini](games/fire-emblem-fortune-s-weave/patches/21-shadow-filter.ini)、[24-temporal-filter.ini](games/fire-emblem-fortune-s-weave/patches/24-temporal-filter.ini)、[25-ambient-occlusion.ini](games/fire-emblem-fortune-s-weave/patches/25-ambient-occlusion.ini)
- `games/fire-emblem-fortune-s-weave`　[prepare_shaders.py](games/fire-emblem-fortune-s-weave/prepare_shaders.py)
- `games/persona-3-reload`　[prepare_shaders.py](games/persona-3-reload/prepare_shaders.py)
- `games/persona-3-reload/versions/262144/asm`　[19-list-growth.s](games/persona-3-reload/versions/262144/asm/19-list-growth.s)
- `games/persona-3-reload/versions/262144/patches`　[19-list-growth.ini](games/persona-3-reload/versions/262144/patches/19-list-growth.ini)
- `根目录`　[handoff.md](handoff.md)、[Ounce2NX-final-review-20261219.md](Ounce2NX-final-review-20261219.md)
- `include/o2n`　[config.h](include/o2n/config.h)、[gate.h](include/o2n/gate.h)、[zram.h](include/o2n/zram.h)
- `scripts`　[o2n_card.py](scripts/o2n_card.py)、[pack-game.py](scripts/pack-game.py)、[sdftp.py](scripts/sdftp.py)
- `src/common`　[config.c](src/common/config.c)、[remove.c](src/common/remove.c)、[zram_pool.c](src/common/zram_pool.c)
- `src/gui`　[proc.cpp](src/gui/proc.cpp)、[proc.hpp](src/gui/proc.hpp)
- `src/runtime`　[boot.c](src/runtime/boot.c)、[gate.c](src/runtime/gate.c)、[lzram_review.h](src/runtime/lzram_review.h)、[nvn_dk.c](src/runtime/nvn_dk.c)、[nvn_queue_blocks.h](src/runtime/nvn_queue_blocks.h)、[reclaim.c](src/runtime/reclaim.c)、[shader_publication.h](src/runtime/shader_publication.h)、[stall.c](src/runtime/stall.c)、[zram.c](src/runtime/zram.c)、[zram_fault.c](src/runtime/zram_fault.c)
- `src/settings`　[game_tab.cpp](src/settings/game_tab.cpp)
- `tests`　[test_card_publication.py](tests/test_card_publication.py)、[test_config_ext.c](tests/test_config_ext.c)、[test_config_recovery.c](tests/test_config_recovery.c)、[test_fe_rebuild.py](tests/test_fe_rebuild.py)、[test_fe_shadow_presets.py](tests/test_fe_shadow_presets.py)、[test_gui_proc.cpp](tests/test_gui_proc.cpp)、[test_lzram_restore.c](tests/test_lzram_restore.c)、[test_nup_stream.py](tests/test_nup_stream.py)、[test_nvn_queue_blocks.c](tests/test_nvn_queue_blocks.c)、[test_p3r_list_growth.py](tests/test_p3r_list_growth.py)、[test_p3r_shader_cache.py](tests/test_p3r_shader_cache.py)、[test_package_publication.py](tests/test_package_publication.py)、[test_shader_identity.py](tests/test_shader_identity.py)、[test_shader_publication.c](tests/test_shader_publication.c)、[test_toolkit_publication.py](tests/test_toolkit_publication.py)、[test_unstarted_thread.c](tests/test_unstarted_thread.c)、[test_wave4_nvn.c](tests/test_wave4_nvn.c)、[test_win_mtp.py](tests/test_win_mtp.py)、[test_windows_compat.py](tests/test_windows_compat.py)、[test_zram_pool.c](tests/test_zram_pool.c)
- `tools/engine`　[o2n_engine.py](tools/engine/o2n_engine.py)、[o2n_fetch.py](tools/engine/o2n_fetch.py)
- `tools/host`　[o2n_nup.py](tools/host/o2n_nup.py)

<a id="details"></a>

## 逐项原文与证据

R01–R32 固定对应首轮顺序。每条标题、位置、原分级、类别及两段引文均取自原清单，未改写。引文第一段为问题与建议，第二段为触发场景；下方列表为本报告补充的状态与验证记录。原链接保留审查快照行号；改后函数请看“当前定位”。

<a id="group1"></a>

### 1. 火纹｜着色器与预设　[返回索引](#index)

<a id="r01"></a>

#### R01 · 火纹 Sharp 预设漏掉原有的前向阴影替换

[games/fire-emblem-fortune-s-weave/prepare_shaders.py:947](games/fire-emblem-fortune-s-weave/prepare_shaders.py#L947) · 原分级 `important` · 类别 `shader-regression` · 影响 **高**

> 选择 Sharp 后，一种原先使用中心采样的材质会回退到游戏原有的阴影过滤。生成器和 21-shadow-filter.ini 都删掉了 d3ed7186284839cb 的 Sharp 映射，界面仍承诺每簇只采样一次。Fix: 同步恢复映射和生成规则，处理已占满的 384 条容量并加入逐预设覆盖检查。
>
> 选择 spcf:sharp 后绘制该材质，运行时查不到对应替换。相同源在 fast、perf、perf2 和 ultra 下仍有映射。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[games/fire-emblem-fortune-s-weave/prepare_shaders.py:1187](games/fire-emblem-fortune-s-weave/prepare_shaders.py#L1187)。`standard_variants` 与 `patches/21-shadow-filter.ini` 同步恢复 Sharp → `520b93e5dd8c6a12`。C 头文件、部署和生成器容量同步升至 400，未删除现有映射。
- **验证结果**：`test_fe_shadow_presets.py` 校验五档；`test_wave4_nvn.c`、`test_windows_compat.py` 验证第 400 条接受、第 401 条拒绝。实际配置 385 条，八组均只命中一次 Sharp。
- **限制 / 待验证**：更新匹配版本的运行时与 Settings 后对照实机阴影、法线和帧耗时；旧版上限仍为 384。

<a id="r15"></a>

#### R15 · 火纹部分旧替换目标无法由现有生成器重新生成

[games/fire-emblem-fortune-s-weave/prepare_shaders.py:1037](games/fire-emblem-fortune-s-weave/prepare_shaders.py#L1037) · 原分级 `pre_existing` · 类别 `reproducibility` · 影响 **中**

> 换到没有历史修补包的新环境时，部分画质和性能选项会缺少替换文件。本机 296 个唯一目标中，生成器与现有本地源码合起来仍缺 140 个，当前成品包掩盖了缺口。Fix: 补齐由玩家本地转译结果生成旧目标的确定性规则，逐一核对目标摘要和覆盖范围。
>
> 用本机转译输入向空目录生成，得到 159 项，其中 3 项是原键覆盖。其余 156 个目标加本地 custom_shaders 仍无法覆盖若干旧阴影、时域和 AO 规则，本轮新改的映射均能生成。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**　[生成器](games/fire-emblem-fortune-s-weave/prepare_shaders.py#L1104) 的 `centered_variants` 和 [回归测试](tests/test_fe_rebuild.py)。新增 55 个源的四档阴影、两条接触阴影、两个时域模式与三采样 AO，共补 225 条映射。
- **验证结果**　空目录可重建 296/296 个唯一替换目标。零缓存编译和第二轮复用的替换包一致，详细计数见[火纹专项](#fe)。未引入商业游戏源码或以旧包作为生成输入。
- **验证边界**　139 个目标换用当前转译输入的新摘要，需配套重建。已比较阴影采样数量及输出写入，画面、性能和硬件兼容性仍待真机核验。

<a id="r16"></a>

#### R16 · 火纹三个原键优化未接入常规自动构建

[games/fire-emblem-fortune-s-weave/prepare_shaders.py:1051](games/fire-emblem-fortune-s-weave/prepare_shaders.py#L1051) · 原分级 `pre_existing` · 类别 `shader-pipeline` · 影响 **中**

> 普通自动构建可能生成了优化文件却仍把原始版本打进包。stock_overrides 使用原键输出三个文件，o2n_shbuild.py 只收集 shader_swap 目标，并且没有缺失目标时跳过生成器。Fix: 给原键覆盖加入明确的编译入口、缓存指纹和成品校验。
>
> 只运行标准 --profile 流程，不额外手工处理原键文件。三个后处理键没有对应替换规则，build_swaps 不会把它们作为新任务加入。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　[原键清单](games/fire-emblem-fortune-s-weave/stock.tsv) 分别指定 40、无上限、48 个寄存器。[构建器](tools/shaders/o2n_shbuild.py) 通过隔离目录编译并优先打包，原始 GLSL 及绑定保留。真实输入 296 个普通目标加 3 个原键，两轮 DKSH 包回读一致。无缺失替换时 3→1→3 个原键分别新编译 3、复用 1、复用 3。需在真机比较画面和耗时。
- **原复查记录（修复前）**
- **当前定位**：[games/fire-emblem-fortune-s-weave/prepare_shaders.py:736](games/fire-emblem-fortune-s-weave/prepare_shaders.py#L736)，`stock_overrides` / `o2n_shbuild.py:848 profile_swaps`、`:916 prepare_swaps`、`:996 build_swaps`。
- **验证结果**：重算 3 个原键覆盖与配置目标集合交集为 0；常规路径无缺项时跳过生成器，且拒绝把原始键当一般替换目标。不据此断定某个历史成品包内容。
- **复现方式**：仅使用标准 profile 构建，在无缺失替换时检查三键的实际编译输入。
- **验收条件**：原键覆盖有独立入口，缓存指纹包含修改，干净与增量构建均产出预期字节。

<a id="group2"></a>

### 2. P3R｜着色器缓存　[返回索引](#index)

<a id="r17"></a>

#### R17 · P3R 命中已验证缓存后遗漏独立输出和增量记录

[games/persona-3-reload/prepare_shaders.py:2139](games/persona-3-reload/prepare_shaders.py#L2139) · 原分级 `pre_existing` · 类别 `cache-correctness` · 影响 **中**

> 指定新输出目录时，脚本提示复用了文件，目录中却找不到这些目标。缓存命中后直接 continue，跳过 pending 和 pairs，增量清单也可能缺项。Fix: 把已验证内容加入同一输出流程，目标就是缓存本身时避免重复写入。
>
> 本地转译版本与预期输入摘要不同，已有缓存满足目标摘要。实际运行复用了 17 个缓存目标，独立目录只写出 300 个目标。若命中的是 balanced 项，还会影响完整性判断。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**　[生成器](games/persona-3-reload/prepare_shaders.py#L2139) 的 `prepare` 把缓存命中加入同一输出与清单流程。目标已有相同内容时跳过重写，缓存损坏时报错。
- **验证结果**　真实输入在全新目录生成 317/317，包含 17 个缓存命中。增量 270/270、平衡 8/8，文件摘要和 TSV 均通过。两种子集的真实输入没有命中缓存，[合成测试](tests/test_p3r_shader_cache.py) 覆盖子集缓存、同目录和损坏缓存。
- **验证边界**　仍需能提供已验证缓存的原始环境，未声称不同版本转译结果均可脱离缓存生成。

<a id="group3"></a>

### 3. 运行时｜内存回收与线程　[返回索引](#index)

<a id="r02"></a>

#### R02 · 普通读回会一次释放全部 ZRAM 备用块

[src/runtime/zram_fault.c:66](src/runtime/zram_fault.c#L66) · 原分级 `pre_existing` · 类别 `memory-management` · 影响 **高**

> 低内存下，成功读回一页也可能耗尽后续压缩需要的备用内存。普通恢复只允许释放一个多余块，却调用了 zram_pool.c 第 629 行的通用清理，在内存载荷为零时清空全部备用块和回收计数。Fix: 分开普通与紧急清理，普通路径最多释放一个多余块、保留两个常规备用块，并加入双卡记录回归。
>
> 用真实 C 压缩池和模拟卡写出两页，释放其余内存压缩页，在仅差 64 KiB 时走普通恢复。读回数据正确，卡上还剩一页，但备用块从 3 降到 0，释放了 768 KiB。尚未在真机重现。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[src/runtime/zram_fault.c:65](src/runtime/zram_fault.c#L65)。`restore` 仅在有需要时调用 `src/common/zram_pool.c:629` 的 `o2n_zram_trim_normal`；只归还一个多余块，失败不虚增余量。紧急故障与清空最后记录仍用原接口。
- **验证结果**：`test_zram_pool.c:497` 双卡记录、差 64 KiB：备用 3→2，首条数据正确、另一条仍在，下一次保存成功。清理本身不清信用；成功回载按原规则消耗 1。解映射失败不扣块。20,480 次压力循环通过。
- **限制 / 待验证**：实机逼近 16 MiB 保留线并反复读写，观察失败、空块与回填；不要把 P3R 的 UE 停机归因于此。

<a id="r06"></a>

#### R06 · 恢复游戏线程失败后仍会正常解锁返回

[src/runtime/zram_fault.c:115](src/runtime/zram_fault.c#L115) · 原分级 `pre_existing` · 类别 `thread-lifecycle` · 影响 **高**

> 回收完成后，仍存活的游戏线程有可能一直停在暂停态。这里和 reclaim.c 的 resume_game、boot.c 的同类循环均忽略恢复调用的返回值。Fix: 逐个核对恢复结果，区分线程已结束和恢复失败，保留错误码并执行有界恢复或明确停机。
>
> 暂停多个线程后，其中一个活线程恢复失败。当前代码释放暂停锁并返回原先的内存操作结果，其他线程可能一直等待这个线程持有的资源。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[src/runtime/gate.c:415](src/runtime/gate.c#L415)。`o2n_gate_resume_threads` 逐个恢复，单线程最多 3 次，零超时区分退出 / 无效句柄。先遍历所有同伴，再记录首个持续失败的句柄与返回码并请求停机。`zram_fault`、`reclaim`、`stall`、`boot` 共用，监督者自身无法恢复时看门狗直接退出。
- **验证结果**：`test_unstarted_thread.c:152` 覆盖正常、已关闭、已退出、第三次成功、持续失败仍恢复其他线程；原有部分暂停测试通过。核对锁与物理所有者释放路径；保留已完成映射的真实返回值，避免重映射。
- **限制 / 待验证**：主机仅模拟内核；真机确认故障记录、解锁、监督线程退出与看门狗行为。

<a id="r07"></a>

#### R07 · 懒加载堆压缩区解映射失败仍归还页号

[src/runtime/zram.c:244](src/runtime/zram.c#L244) · 原分级 `pre_existing` · 类别 `memory-accounting` · 影响 **高**

> 压缩区的实际占用可能高于统计值，后续分配还会重复选中未释放的地址。store_free 忽略普通存储页解映射的结果，随后无条件清位图并减少 store_pages。Fix: 成功解映射后才归还页号，失败时隔离这段空间并保留记账。
>
> 懒加载堆回载成功或压缩提交回滚时，底层 unmap 失败。记录已被释放，原映射仍然存在，下一次在同一地址重新映射可能失败。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[src/runtime/zram.c:238](src/runtime/zram.c#L238)。`store_free` 和 `o2n_lzram_squeeze` 回滚共用 `store_release` / `o2n_store_release`；先计入已占用页，成功才清位和减账。失败保留占用并计入 `quarantined_pages`；预映射保留区只释放使用权。
- **验证结果**：`test_lzram_restore.c` 注入跨位图字的三页解映射失败，邻页、计数和隔离正确；保留区未解映射、普通成功释放通过。启用并发观察的 3,000 次交错也通过。
- **限制 / 待验证**：隔离空间本次进程内不再分配，并非释放成功。设备长测核实计数、压力和故障后行为。

<a id="r09"></a>

#### R09 · 同步写卡和回读可单次超过回收时间预算

[src/runtime/reclaim.c:1954](src/runtime/reclaim.c#L1954) · 原分级 `pre_existing` · 类别 `io-latency` · 影响 **中**

> 慢卡上的一次交换写入就可能拖延整轮回收和等待内存的线程。card_tick 在管理线程同步刷新、回读并核验，外层只能在调用结束后检查 1.5 ms 软预算。Fix: 用有界后台写队列或分阶段调度，优先服务缺页读，核验成功前持续保留内存副本。
>
> 某次 SD 刷新耗时数十毫秒，即使本轮只执行一次写出，管理线程仍需等待刷新和回读全部完成。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　[写线程](src/runtime/card_writer.inc) 使用单槽队列，每次完成后至少让出 1 ms，需求读优先。校验之前 RAM 保留，撤销后由唯一写者归还槽位。模拟写卡被阻塞时完成 10,000 次调度，随后校验发布、退出。取消、复用、错误及 20,480 次压力回归通过。硬件在途 Flush 延迟和进程退出等待仍须测量。
- **原复查记录（修复前）**
- **当前定位**：[src/runtime/reclaim.c:1919](src/runtime/reclaim.c#L1919)，`card_tick` / `o2n_reclaim_tick`。
- **验证结果**：1954–1957 行同步刷新、回读，2032–2036 行才检查 1.5 ms 预算。R02 / R06 不改变 I/O 调度；独立读线程不消除同步写出。只有路径证据。
- **复现方式**：给单次写卡刷新引入数十毫秒延迟，测监督轮次和缺页读排队时间。
- **验收条件**：慢写不再占住监督轮次；优先处理缺页，读回及 CRC 通过前保留 RAM 唯一副本，失败可重试。

<a id="group4"></a>

### 4. 运行时｜NVN 与视频　[返回索引](#index)

<a id="r08"></a>

#### R08 · GPU 临时块累计八次替换后永久拒绝再增长

[src/runtime/nvn_dk.c:9871](src/runtime/nvn_dk.c#L9871) · 原分级 `pre_existing` · 类别 `gpu-memory` · 影响 **中**

> 长时间运行后，更大的三维纹理复制、缩放或清除操作可能被跳过。queue_block 每次按 64 KiB 向上取整，旧块一直保留到队列关闭，历史槽用满后直接失败。Fix: 根据 GPU 完成信号退役旧块，并采用有上限的分档增长和复用。
>
> 同一队列的同一种临时块连续遇到递增尺寸，首次创建后再替换八次。即使先前命令已全部完成且内存充足，下一次扩大仍会失败。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**　[队列回收](src/runtime/nvn_queue_blocks.h#L27)、[运行时接入](src/runtime/nvn_dk.c#L9870)、[模拟测试](tests/test_nvn_queue_blocks.c)。四类临时块共用每队列的回收记录。增长目标为原大小的 1.5 倍，额外空间最多 2 MiB，预留失败按精确需求重试。提交后设置同队列完成信号，零超时查询成功才释放。
- **验证结果**　原先第十档失败。现在 64 至 640 KiB 十档共分配 6 次，另测 512 次增长、跨队列和多批次、回绕、录制未提交、超时、队列错误、溢出、精确回退、失败和关闭。优化构建与 ASan/UBSan 均通过，590/590 个模拟块全部释放。
- **验证边界**　单队列 64 个尚未退役的旧块全部占用时会暂拒增长，完成回收后可重试。仍需在真机长时间验证切片复制、缩放与清除。

<a id="r10"></a>

#### R10 · 视频 Flush 返回后仍可能收到旧输入事件

[src/runtime/movie.c:592](src/runtime/movie.c#L592) · 原分级 `pre_existing` · 类别 `concurrency` · 影响 **中**

> 跳转或清空视频队列后，客户端可能在下一次 Start 前收到旧的输入可用通知。hk_flush 两次调用 events_drop，只删除排队事件，无法阻止通知线程已经取出的事件。Fix: 让 Flush 等待在途通知结束或按代次拒绝旧事件。
>
> notifier_main 已检查 started 并设置 g_sig_dec，随即被切走。另一线程完成 Flush 后，通知线程从第 211 行继续 deliver，旧事件仍被发送。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　[通知队列](src/runtime/movie.c) 使用独立代次。生产者在取任务时捕获代次，Flush 关停本代、丢弃队列并等在途信号结束，Start 重开。Linux pthread 测试在模拟 SDK 信号中暂停，连续 Flush 后拒绝迟到通知并恢复新通知。主机视频工作流 25 项另计。真机跳过、切换与退出待测。
- **原复查记录（修复前）**
- **当前定位**：[src/runtime/movie.c:583](src/runtime/movie.c#L583)，`hk_flush` / `notifier_main` / `events_drop`。
- **验证结果**：通知线程在 207 行设置在途状态，解锁后 211 行投递；Flush 仅前后清队列，未像 `events_off` 等待在途通知。AVC 测试通过不能排除这个并发窗口。
- **复现方式**：在通知出队而未发送时暂停通知线程，让另一线程完成 Flush 再恢复通知。
- **验收条件**：Flush 返回至下一次 Start 不投递旧代事件；新代仍可收到通知，不引入死锁。

<a id="group5"></a>

### 5. PC 工具｜NUP 与转译器　[返回索引](#index)

<a id="r11"></a>

#### R11 · 默认重新解包会跳过长度正确但内容错误的文件

[tools/host/o2n_nup.py:894](tools/host/o2n_nup.py#L894) · 原分级 `pre_existing` · 类别 `data-integrity` · 影响 **高**

> 中断后重新提取同一个 NUP，损坏的文件可能被保留并标记完成。已有 started 记录且未启用 resume 时，done_already 只比较长度，桌面提取默认走这个分支。Fix: 使用来源摘要或已验证的检查点判断复用，并让空间估算和待写列表共用校验结果。
>
> 在已开始的输出目录中，把一个已解包文件改成相同长度的错误内容。默认再次提取时该文件不会被重写。显式 resume 虽会验内容，但第 923 和 947 行会对通过的文件各读一遍。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[tools/host/o2n_nup.py:889](tools/host/o2n_nup.py#L889)。`extract.done_already` 校验来源摘要，显式续传还可用来源匹配的检查点；无证据则重写。空间估算与写入共享待写集合，改写前撤销受影响的完成标记。
- **验证结果**：`test_nup_stream.py` 模拟默认重提取和再次中断；同长度坏文件只重写 1 个，复查正常文件在两种模式下各读一次。整个 Python 套件通过。
- **限制 / 待验证**：大包重复校验增加顺序读取；本次仅合成样本，没有改动玩家原始包。

<a id="r05"></a>

#### R05 · 桌面工具检查无法识别落后于源码的转译器

[tools/engine/o2n_engine.py:609](tools/engine/o2n_engine.py#L609) · 原分级 `pre_existing` · 类别 `toolchain-version` · 影响 **中**

> 工具检查显示可用时，某些计算着色器仍会转译失败。这里仅检查 DLL 和 uam 文件存在，本机旧版通过自己的自测，却在当前源码新增的两项原子运算样例上都失败。Fix: 源码工作区核对工具构建标记和依赖版本，工具包安装核对清单，过期时明确提示重建。
>
> 分别让两套完整 Windows 转译器处理 GlobalMemoryTest 的 RawWindow min 和 max 样例。本机旧版报 Unexpected instruction type "0"，成功 0/2。当前源码重编版成功 2/2，均生成四个存储缓冲绑定与 atomicCompSwap。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　`shader_tools_current` 对照源码构建标记或工具包清单和依赖摘要。合成测试覆盖旧标记、源码变化和已安装依赖变动。检查本身不更新本机工具。
- **原复查记录（修复前）**
- **当前定位**：[tools/engine/o2n_engine.py:609](tools/engine/o2n_engine.py#L609)，`doctor_checks`。
- **验证结果**：本机旧标记 `943c9c5d755a5fb8-sc1-win-x64` 仍获 `ok`；源码按当前构建规则需要含 `map-nolink` 的不同标记。R27 校验安装完整性，不判定源码新旧。
- **复现方式**：保留旧的完整转译器，更新源码后查工具状态并运行 RawWindow min/max。
- **验收条件**：不匹配时明确阻止误判并提示重建；同版本自测及两个样例都通过。

<a id="group6"></a>

### 6. 传输｜MTP、FTP 与着色器部署　[返回索引](#index)

<a id="r03"></a>

#### R03 · MTP 会把同长度的旧内容直接判为已更新

[scripts/o2n_card.py:588](scripts/o2n_card.py#L588) · 原分级 `pre_existing` · 类别 `data-integrity` · 影响 **高**

> 桌面端可能提示复制成功，主机实际仍使用旧着色器、旧视频或旧资源分块。MtpCard.holds 在非完整校验时直接返回真，sdftp.py 第 2509、2448 行和第 343 行的快速复制都会走到这里。Fix: 对可原地变化的文件使用内容校验或可信的版本摘要，覆盖同长度改写用例。
>
> 重新生成长度相同、内容不同的 shaders.pack，通过 MTP 推送到含旧包的卡。Card.put 在发送前就返回成功，附表仍可能被单独上传。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[scripts/o2n_card.py:613](scripts/o2n_card.py#L613)。`MtpCard.holds` 不再以大小替代内容；普通和完整模式均读取设备副本，计算并核对整段 SHA-256。
- **验证结果**：`test_card_publication.py` 的相同长度不同内容实际替换成功，`test_win_mtp.py` 11 项通过。
- **限制 / 待验证**：真实 USB 需核实大包回读时间、临时空间和断连稳定性。增加一次完整读回是明确的成本。

<a id="r04"></a>

#### R04 · FTP 和 MTP 发布新文件前会先删除正式副本

[scripts/o2n_card.py:162](scripts/o2n_card.py#L162) · 原分级 `pre_existing` · 类别 `data-integrity` · 影响 **高**

> 传输最后一步失败可能让原本可用的配置或包从正式路径消失。基类 promote 在新文件改名成功前删除旧文件，FTP 和常规 MTP 路径都受影响。Fix: 支持原子替换的后端直接替换，其余后端先保留可恢复的旧副本，成功后再清理。
>
> 新 game.ini.part 校验成功，删除旧 game.ini 后连接断开或设备拒绝重命名。主机找不到正式配置。LocalCard 已单独使用 os.replace。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[scripts/o2n_card.py:169](scripts/o2n_card.py#L169)。`Card.promote` 先保存旧副本，改名失败尝试还原；断连后 `recover_promotion` 可重试。LocalCard 保持原子替换。
- **验证结果**：模拟远端在改名时掉线：正式路径暂缺但旧内容仍在备份，重连后还原内容一致。不是承诺远端始终无空档。
- **限制 / 待验证**：实测 FTP、Gio、Windows MTP 的改名语义。正式文件和备份同时存在时停止而不猜测；Gio 拒绝覆盖以短横线开头的已有文件。

<a id="r12"></a>

#### R12 · 新着色器包缺少附表时未删除卡上的旧表

[scripts/sdftp.py:2394](scripts/sdftp.py#L2394) · 原分级 `pre_existing` · 类别 `cache-invalidation` · 影响 **高**

> 更换主包后，主机可能继续套用旧的存储槽修正或几何着色器折叠规则。push_sbuf 和 push_gsfold 在本地缺文件时直接返回，旧表仍留在游戏目录。Fix: 完整更新主包时同步撤销已不存在的两张附表，保留单独推送时的缺文件报错。
>
> 旧版含 shaders.sbuf 和 shaders.gsfold，新版不再需要其中一张表，但仍使用相同着色器键。更新主包后运行时仍能找到旧修正。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[scripts/sdftp.py:2597](scripts/sdftp.py#L2597)。`push_pack` 按整套文件清单替换；未提供的 sbuf、gsfold、身份表、fix 和多余分卷随事务撤销。单独推送必需附表时仍报缺失。
- **验证结果**：`test_card_publication.py` 模拟旧表和多余分卷，验证完成后消失，失败时恢复；`test_shader_identity.py` 读回实际模拟卡中的身份表并验证下一版能撤销。
- **限制 / 待验证**：实机检查更换包后没有继续使用旧修正；独立更新与整组更新的语义不同。

<a id="r13"></a>

#### R13 · 多文件着色器更新中断会留下跨版本混用

[scripts/sdftp.py:2509](scripts/sdftp.py#L2509) · 原分级 `pre_existing` · 类别 `atomic-update` · 影响 **高**

> 更新中途断开后，游戏可能同时使用新主包、旧分卷和优先生效的旧修补包。push_pack 每写完一个文件就发布，甚至要等主包写入后才校验身份表。Fix: 写卡前先核验全套文件，采用分代暂存和可恢复的统一切换，完成后再清理旧分卷。
>
> 第一分卷发布成功后设备断开，或后面的 shaders.id 校验失败。已改写的文件不会回滚，下一次启动仍可读取这套不一致的文件。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[scripts/sdftp.py:2556](scripts/sdftp.py#L2556)。`shader_preflight`、`push_pack`、`recover_shader_publication` 整组预检、暂存、读回、保存旧文件，再在 `shaders.publish.pending` 保护下切换。`boot.c:2001`、`nvn_dk.c:1804/1868/2086` 在附表、内置修补包及主包读取前检查。
- **验证结果**：9 个切换中断位置逐个重连，验证旧集合复原再完成新集合；坏身份表与坏压缩分卷预检拒绝。`test_shader_publication.c` 验证标记存在、空标记、路径异常及移除。两游戏本地包均通过预检，Switch 编译通过。
- **限制 / 待验证**：游戏退出后单写者更新，需新版运行时和足够暂存空间。中断后重新推送完整包，勿手删标记。未验证真机断电、并发发布或运行中热切换。

<a id="r14"></a>

#### R14 · 可选着色器缺失时构建能过，部署却被拒绝

[scripts/sdftp.py:2379](scripts/sdftp.py#L2379) · 原分级 `pre_existing` · 类别 `workflow-consistency` · 影响 **中**

> 玩家可能完成长时间编译，直到复制时才被要求重新构建相同的包。构建器允许缺少可选替换并回退原着色器，check_swap_targets 却要求所有选项目标都存在。Fix: 共用一套必选、可选和严格模式规则，让构建与部署给出一致结果。
>
> 普通模式下某个未启用的 @option 替换没有生成，主包已成功产出。push-game 或 push-pack 发现本地包里缺这个目标便退出，即使游戏原着色器仍在。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　`available_swaps` 对照主包分卷和修补包，缺少可选项时告警并从生成配置去除。必选项和 `O2N_STRICT_SWAPS=1` 缺失时中止。离线未提供包时保留配置。可选、必选、严格与离线测试通过。
- **原复查记录（修复前）**
- **当前定位**：[scripts/sdftp.py:2375](scripts/sdftp.py#L2375)，`check_swap_targets` / `tools/shaders/o2n_shbuild.py:906 check_swaps`。
- **验证结果**：合成包保留原键、缺一个可选键：构建警告后继续，部署退出。R13 只改变发布事务，不改变可选策略。
- **复现方式**：设置未启用的可选替换，缺少对应目标，先普通构建再推送。
- **验收条件**：普通模式两端均提示并回退；无条件缺失及严格模式两端都拒绝，且失败不触碰正式包。

<a id="group7"></a>

### 7. SD 卡｜RomFS 与分类清理　[返回索引](#index)

<a id="r18"></a>

#### R18 · 原地修改 RomFS 不会使复制记录失效

[tools/engine/o2n_engine.py:3258](tools/engine/o2n_engine.py#L3258) · 原分级 `pre_existing` · 类别 `cache-invalidation` · 影响 **中**

> 桌面端可能持续显示资源已经复制，卡上仍是旧版本。copy_now 对普通 RomFS 只记录目录路径，存在裁剪覆盖时也仅额外记录覆盖目录名。Fix: 复用资源清单或目录指纹，跟踪实际要发送的文件和有效覆盖来源。
>
> 在相同 RomFS 路径下替换资源、增加文件或删除文件，不改变游戏版本或覆盖目录名。重新比较复制记录时本地标记没有变化。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　`romfs_source_stamp` 对最终生效的相对路径和内容求摘要。测试覆盖同名内容变化及覆盖来源。大目录重新检查需要读取文件内容，耗时需实测。
- **原复查记录（修复前）**
- **当前定位**：[tools/engine/o2n_engine.py:3230](tools/engine/o2n_engine.py#L3230)，`copy_now`。
- **验证结果**：临时 RomFS 同路径、同长度替换文件，隔离其余输入后两次记录完全相等。R03 只在真正触发传输时校验，不能让界面识别变更。
- **复现方式**：不换版本和路径，增删、原地替换资源，再比对复制标记。
- **验收条件**：生效的基础文件和覆盖发生变化即失效；内容不变不重复复制。

<a id="r19"></a>

#### R19 · 已成功复制的索引式 RomFS 被重新扫描为缺失

[tools/engine/o2n_engine.py:3860](tools/engine/o2n_engine.py#L3860) · 原分级 `pre_existing` · 类别 `state-tracking` · 影响 **中**

> 索引包复制成功后，桌面端再次扫描可能提示需要重传。indexed 和散文件都记录 image_id 为空，但这里仅接受散文件目录，索引包发布后该目录恰好被删除。Fix: 在记录中明确保存布局类型，按布局校验索引、分块或散文件，并兼容旧记录。
>
> 触发 sdftp.py 第 416 行自动索引分支或手动选择 indexed。传完只剩 romfs.o2n-pack，reconcile_copied 随后查找 romfs 目录并判定失败。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　`romfs_copy_present` 按镜像、散文件和索引布局核对。测试覆盖旧记录、索引缺块及布局标记，复制记录测试 3/3。
- **原复查记录（修复前）**
- **当前定位**：[tools/engine/o2n_engine.py:3842](tools/engine/o2n_engine.py#L3842)，`romfs_copy_present` / `scripts/sdftp.py:409 push_romfs`。
- **验证结果**：模拟卡实际完成 indexed 发布并确认索引存在，复扫却返回 false。indexed 与散目录都记录 `image_id=None`，前者按设计删除散目录。
- **复现方式**：强制 indexed，使用返回的复制记录重新扫描同一张模拟卡。
- **验收条件**：散文件、索引、镜像按各自清单校验，旧记录可识别；删掉任一必需分块后才报不完整。

<a id="r20"></a>

#### R20 · 重建 RomFS 镜像后旧分块持续占用 SD 卡

[scripts/sdftp.py:449](scripts/sdftp.py#L449) · 原分级 `pre_existing` · 类别 `storage-management` · 影响 **低**

> 反复更新资源会让卡上可用空间持续减少。发布新清单后仅删除传统索引，旧镜像 ID 对应且不再被引用的分块没有被回收。Fix: 保存旧清单，新镜像完整发布后只回收已确认无引用的旧分块，并保留中断恢复能力。
>
> 同一版本资源多次变化，每次生成不同镜像 ID 并推送。只有最新清单生效，先前文件仍留在镜像目录，直到手动清理游戏数据。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　[发布脚本](scripts/sdftp.py) 保存旧清单，确认新镜像完整后只移除旧清单独占块。清理中断、未发布和改用索引或散文件测试 3/3，镜像发布 6/6。真实断连待测。
- **原复查记录（修复前）**
- **当前定位**：[scripts/sdftp.py:449](scripts/sdftp.py#L449)，`push_romfs`。
- **验证结果**：模拟卡连续发布两个不同 ID 的小镜像，第二次发布后原来的 1 个数据块仍在。新着色器清理逻辑不影响 RomFS。
- **复现方式**：同一版本变更资源后再次以 pack 模式推送，列出两代清单引用和目录差集。
- **验收条件**：新镜像完整切换后只回收旧清单中已无引用的文件；共享块和回滚必需块不误删。

<a id="r21"></a>

#### R21 · 按类别删除资源时遗漏覆盖镜像和着色器身份表

[src/common/remove.c:401](src/common/remove.c#L401) · 原分级 `pre_existing` · 类别 `cleanup` · 影响 **低**

> 单独删除游戏资源以后，SD 卡上可能残留大块覆盖数据和旧身份表。Switch 的 RomFS 删除列表与 sdftp.py 第 2711 行都遗漏覆盖目录和清单，Switch 第 440 行的着色器列表还漏了 shaders.id。Fix: 补齐各类别的文件清单，并测试单项删除与重新安装。
>
> 先安装稀疏覆盖镜像，再仅删除 RomFS，romfs.overlay.o2n-img 和 overlay-manifest.ini 仍在。单删着色器包也会保留身份表，整游戏递归删除不受此限。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　Switch 和桌面分类删除补入覆盖目录、覆盖清单和着色器身份表。`test_config_ext` 和模拟卡回归通过。设备上的重新安装待测。
- **原复查记录（修复前）**
- **当前定位**：[src/common/remove.c:415](src/common/remove.c#L415)，`o2n_remove_plan_items` / `scripts/sdftp.py:2775 rm_targets`。
- **验证结果**：模拟卡的桌面 RomFS 删除计划未包含覆盖目录和清单。Switch 端 415–423、454–465 行同样不列覆盖和身份表；桌面已列身份表。分类删除与完整更新不同。
- **复现方式**：放入覆盖镜像、清单和身份表，分别预览 RomFS 与着色器分类，不执行整游戏删除。
- **验收条件**：两端按类别列全且不越界；同时区分未完成的发布事务，不能误删恢复所需的标记或备份。

<a id="group8"></a>

### 8. 构建｜NSP 与工具包更新　[返回索引](#index)

<a id="r22"></a>

#### R22 · 打包中断会截断已有的可用 NSP

[scripts/pack-game.py:525](scripts/pack-game.py#L525) · 原分级 `pre_existing` · 类别 `data-integrity` · 影响 **高**

> 磁盘写满或取消任务后，之前能安装的包可能变成残缺文件。构建完成后直接复制到正式路径，旁边的记录稍后才写入。Fix: 先在目标盘临时文件中完成复制和校验，再原子替换并绑定成品摘要，失败时保留旧包。
>
> 已有同名 NSP，第二次打包在最终 copyfile 写到一半时失败。旧目标已被截断，旧 JSON 仍可能让桌面端认为该文件有效。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[scripts/pack-game.py:480](scripts/pack-game.py#L480)。`publish_nsp` 同盘暂存、非空与摘要核验，备份旧包和记录后再替换。`validated_nsp_record` 在读取前恢复并比对摘要，桌面 `cmd_state` 只认匹配的成品，命令行拒推待恢复版本。
- **验证结果**：`test_package_publication.py` 模拟复制失败、记录替换失败、强制退出后恢复、内容损坏和旧记录。前一代保持可恢复，摘要不符不认作成功。
- **限制 / 待验证**：旧 JSON 无成品摘要需重打包。未用真实游戏密钥打包，未验证物理断电；暂存和备份需额外磁盘空间。

<a id="r23"></a>

#### R23 · 同一游戏并发打包会相互删除工作目录

[scripts/pack-game.py:462](scripts/pack-game.py#L462) · 原分级 `pre_existing` · 类别 `concurrency` · 影响 **高**

> 同时打包同一游戏时，一个任务可能删除另一个任务正在使用的文件。工作目录仅由游戏文件夹名决定，开始和结束都会递归清理。Fix: 每次构建使用独占临时目录，并对同名正式输出的发布加互斥保护。
>
> 两个桌面实例或桌面与命令行同时打包同一游戏。第二个任务启动时会清理第一个任务的控制文件、代码和中间产物。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[scripts/pack-game.py:554](scripts/pack-game.py#L554)。`cmd_pack` 独占临时目录，`_pack_in_work` 只在该目录内构建。`publication_lock` 在正式输出上做跨进程互斥，不将整个构建串行化。
- **验证结果**：8 个发布子进程后文件与记录配对；两个模拟失败构建用不同目录且均正确清理。Windows 和 Linux 的 6 项 NSP 测试均通过。
- **限制 / 待验证**：真实并行打包、外部工具占用与文件系统异常仍需环境验证。

<a id="r27"></a>

#### R27 · 工具包更新中断会留下混合版本

[tools/engine/o2n_fetch.py:425](tools/engine/o2n_fetch.py#L425) · 原分级 `pre_existing` · 类别 `atomic-update` · 影响 **高**

> 工具包安装失败后，原来的工具链也可能无法继续使用。文件校验完成后逐个替换到当前目录，直到最后才更新安装记录，中途失败没有整套恢复步骤。Fix: 使用按版本暂存并整体切换的目录，或保留回滚清单和每个被替换文件的旧副本。
>
> Windows 上有一个 DLL 正在使用，前几个文件已被替换，后续 os.replace 失败。旧安装记录仍在，新旧程序和依赖已经混在一起。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[tools/engine/o2n_fetch.py:495](tools/engine/o2n_fetch.py#L495)。`_publish_toolkit` 先保存受影响文件和安装记录，校验备份，锁内切换；`_recover_toolkit` 可从错误和强制退出恢复，`toolkit_installed` 比对实际文件摘要，桌面启动遇到恢复目录先处理。
- **验证结果**：`test_toolkit_publication.py` 两平台各 7 项通过：安装校验、模拟占用、强退、启动恢复、并发、恢复再失败和坏记录。旧版离线载荷配新安装脚本的便携包冒烟通过。
- **限制 / 待验证**：不是整套目录瞬间切换；无锁的外部读者仍可能在更新中看到中间态。未模拟物理掉电；发布时须带上新版安装器。

<a id="r24"></a>

#### R24 · NSP 过期判断遗漏实际打包输入

[tools/engine/o2n_engine.py:1261](tools/engine/o2n_engine.py#L1261) · 原分级 `pre_existing` · 类别 `cache-invalidation` · 影响 **中**

> 更改包装程序内容后，桌面端可能仍显示已有安装包可直接使用。状态检查主要比较运行时与图标，pack-game.py 还会写入控制信息、GPU 映射标记和可选内置修补包。Fix: 在构建记录里保存这些有效输入和模板的指纹，状态检查使用同一份计算逻辑。
>
> 保持运行时和图标不变，修改显示版本、作者、gpu_mapped_buffers 或内置 fix 包后刷新状态，旧 NSP 仍可能被标为最新。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　`wrapper_inputs` 统一记录和复核控制元数据、NPDM 模板、GPU 映射、打包脚本和内置修补包。合成测试覆盖元数据及内容变化，旧记录缺字段时提示重建。未制作新发行包。
- **原复查记录（修复前）**
- **当前定位**：[tools/engine/o2n_engine.py:1249](tools/engine/o2n_engine.py#L1249)，`cmd_state` / `scripts/pack-game.py:589 _pack_in_work`。
- **验证结果**：R22 增加的是成品摘要，而非所有有效输入摘要。作者、显示版本、模板、GPU 映射标记和内置修补包仍未完整纳入新旧判断。路径证据，未使用真实密钥。
- **复现方式**：保持原 NSP、运行时和图标不动，单独修改一项包装输入后刷新状态。
- **验收条件**：每种生效输入变化都提示重建；不变时仍能通过成品完整性检查。

<a id="group9"></a>

### 9. 应用｜设置与桌面任务　[返回索引](#index)

<a id="r28"></a>

#### R28 · 取消任务时没有同步进程标识的完整生命周期

[src/gui/proc.cpp:285](src/gui/proc.cpp#L285) · 原分级 `pre_existing` · 类别 `concurrency` · 影响 **高**

> 启动或退出过程中点击取消，可能漏掉子进程或向错误目标发出终止请求。Windows 在第 234 行发布普通句柄时与 stop 并发，POSIX 第 432 行判断和发送信号分别读取 pid，wait 可在中间改写它。Fix: 同步发布、取用和回收，使用一次取得且有效期受保护的进程或进程组标识。
>
> Windows 读线程正在给 job 和 process 赋值，界面线程同时调用 stop。POSIX 下第一次读取为正，wait 随后写入 -1，第二次读取取负后目标变成 1。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**：[src/gui/proc.cpp:291](src/gui/proc.cpp#L291)。`Process::start/stop/wait` 用生命周期锁协调取消和目标发布，启动前的请求会被记住。POSIX 在同一锁下检查并回收 PID，Windows 使用持有的任务和进程句柄。
- **验证结果**：`test_gui_proc.cpp` Windows UCRT64、Linux C++17 严格编译及运行通过：启动前 / 中、等待中、100 次自然退出交错和正常返回码。GUI 隔离构建通过。
- **限制 / 待验证**：未强制 PID 或句柄复用、未穷举多级子进程。POSIX 等待每 10 ms 检查一次；退出时限是独立的 R29。

<a id="r25"></a>

#### R25 · 掌机时钟选项被写成电脑绝对路径

[tools/engine/o2n_engine.py:1364](tools/engine/o2n_engine.py#L1364) · 原分级 `pre_existing` · 类别 `configuration` · 影响 **中**

> 时钟选择可能失效，生成的主机配置还会带上电脑本地路径。set-local 把 handheld_clocks 和路径键一起交给 abspath，主机解析器只接受规定的枚举值。Fix: 只对 PATH_KEYS 解析路径，时钟值按 CLOCKS 检查，生成配置时提示已有的无效值。
>
> 设置 handheld_clocks=system 后生成配置，枚举变为以 system 结尾的绝对目录。本机 Bananza 样本经真实 C 解析器检查返回 clocks_bad_line=256。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　`cmd_set_local` 按时钟枚举保存，拦截非法值，状态页提示历史坏值，直接生成配置也会拒绝无效路径。合法和非法输入的临时配置测试通过，没有改动个人配置。
- **原复查记录（修复前）**
- **当前定位**：[tools/engine/o2n_engine.py:1354](tools/engine/o2n_engine.py#L1354)，`cmd_set_local`。
- **验证结果**：在临时配置目录调用写入逻辑，`system` 实测变成绝对路径。`o2n_profile.py:55` 只允许三种枚举。旧 Bananza 样本坏行 256 是历史证据，不等同启动失败。
- **复现方式**：临时配置执行 `handheld_clocks=system`，检查写回值和生成配置，不操作个人配置。
- **验收条件**：三种合法值原样保存，非法值提示，只有路径键转绝对路径，C 解析无时钟坏行。

<a id="r26"></a>

#### R26 · 两份设置文件保存失败时可能混用新旧值

[src/common/config.c:1090](src/common/config.c#L1090) · 原分级 `pre_existing` · 类别 `atomic-update` · 影响 **中**

> 保存失败后，重启时可能只有部分设置生效。主文件先提交，扩展文件失败时没有整组回滚，game_tab.cpp 仍会按内存中的新值刷新界面。Fix: 两份文件都成功暂存再提交，保留可恢复的同代备份，失败后让界面反映磁盘状态。
>
> 同时修改主设置与扩展选项，第一份成功写入后 SD 卡空间不足。保存返回失败，但加载时会读到新主文件和旧扩展文件。

- **状态：代码已修复** · **验证：对应主机回归通过**（不等于设备验收）
- **当前定位**　[双文件保存](src/common/config.c#L1181)、[界面回退](src/settings/game_tab.cpp#L173)、[删除保护](src/common/remove.c#L352) 和 [桌面删除检查](scripts/sdftp.py#L2840)。两份设置先一起暂存，旧主文件、扩展与 `.bak` 一起保留。中断后重载、保存、重置均先恢复。失败时界面重读，仍不可读则保留上次成功状态。
- **原结论范围**　旧代码写扩展失败后，有标记重载实测 40/512。之后兼容版本无标记保存才可能混入旧 256。此次回归从旧 30/256 更新至 40/512，失败回到整套旧值，成功后无标记重载保持 40/512。
- **验证结果**　[故障注入](tests/test_config_recovery.c) 覆盖暂存空间不足、8 处重命名失败、保存或重置中断、回滚再失败、原文件缺失和旧备份。Windows 和 Linux 通过。两端各用两个写入进程和一个独立读取进程，250 次保存与 375 次加载后核对双文件一致。删除前发现未完成事务会停止，避免备份稍后复活。
- **验证边界**　检查覆盖程序中断和可报告的文件错误，未模拟 SD 物理断电、文件系统损坏或外部程序同时改写。Switch 文件锁与界面仍待真机验证。

<a id="r29"></a>

#### R29 · 关闭桌面程序可能无限等待后台任务退出

[src/gui/engine.cpp:877](src/gui/engine.cpp#L877) · 原分级 `pre_existing` · 类别 `shutdown` · 影响 **中**

> 退出桌面程序时，窗口可能一直无法关闭。POSIX 取消只发一次 SIGTERM，读取线程可能继续阻塞在管道上，shutdown 对所有线程执行没有时限的 join。Fix: 设定退出期限，超时后仅终止本任务拥有的进程组并解除管道阻塞，在任务锁外等待线程结束。
>
> 编码或转译子进程忽略终止信号，或仍有后代进程持有输出管道。关闭应用后读线程等不到 EOF，主线程一直等待读线程。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　线程移出任务锁后再回收。管道读取检查取消，POSIX 对拒绝退出的进程组升级终止，Windows 使用 Job。双平台严格 C++17 测试覆盖后代持管道，Linux 另测忽略终止请求。Windows GUI 构建通过。
- **原复查记录（修复前）**
- **当前定位**：[src/gui/engine.cpp:870](src/gui/engine.cpp#L870)，`shutdown` / `src/gui/proc.cpp:398 readLine`、`:451 stop`。
- **验证结果**：R28 保护了进程标识，但退出仍持任务锁无期限 join。Linux 自建子进程忽略 SIGTERM，读端在约 701 ms 自然退出时才收到 EOF。未故意制造永久挂起。
- **复现方式**：使用忽略终止信号或延迟关闭输出管道的自有子进程，发出取消并观测 EOF 和退出时间。
- **验收条件**：在明确时限内安全终止本任务的进程树，读管道可解除阻塞，等待时不占用全局任务锁。

<a id="group10"></a>

### 10. 质量保障｜主机测试与发布　[返回索引](#index)

<a id="r30"></a>

#### R30 · NVN 主机回归测试无法通过严格编译

[src/runtime/nvn_dk.c:12974](src/runtime/nvn_dk.c#L12974) · 原分级 `pre_existing` · 类别 `test-coverage` · 影响 **中**

> 测试套件无法执行 slotmap_nvn 的覆盖项。主机测试宏排除了 wait_storage 定义，却保留了 cs_ring_reserve 对它的调用，dkFenceWait 测试替身也失去引用。Fix: 统一主机测试的条件编译边界或提供同语义的等待替身，并保留严格编译选项。
>
> 以 C11、-Wall -Wextra -Werror 编译 tests/test_slotmap_nvn.c，实际报 implicit declaration of function ‘wait_storage’ 以及 ‘dkFenceWait’ defined but not used。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　[主机测试](tests/test_slotmap_nvn.c) 与运行时共用 [wait_storage](src/runtime/nvn_wait_storage.h)，模拟器检查 100 ms 分段等待。严格编译和计算环、光栅及数据交换测试通过。
- **原复查记录（修复前）**
- **当前定位**：[src/runtime/nvn_dk.c:12961](src/runtime/nvn_dk.c#L12961)，`cs_ring_reserve` / `wait_storage` / `tests/test_slotmap_nvn.c:94`。
- **验证结果**：两次严格编译均报 `implicit declaration of function ‘wait_storage’` 和 `‘dkFenceWait’ defined but not used`。主机宏排除 7461 行定义，调用仍在；新守卫仅移动了行号。
- **复现方式**：以主机宏和 deko3d 测试头编译 `test_slotmap_nvn.c`，保留 C11、Wall、Wextra、Werror。
- **验收条件**：主机与目标条件分支一致，严格编译并执行成功，保留等待超时及错误路径覆盖。

<a id="r31"></a>

#### R31 · PACGA 零寄存器用例与当前改写结果不一致

[tests/test_pacga.c:93](tests/test_pacga.c#L93) · 原分级 `pre_existing` · 类别 `test-coverage` · 影响 **中**

> PACGA 回归测试在目标为零寄存器时中止。测试要求精确的 NOP 编码，rewrite.c 第 244 行却产生写零寄存器的 MOV，当前证据仅表明编码约定不一致。Fix: 明确此处是否要求标准 NOP，按约定统一实现与断言，保留不占额外补丁空间的检查。
>
> 执行 test_pacga 的 rd=31 分支，实际字为 0xd280001f，断言要求 0xd503201f 且 patch_used 为 0。进程以断言失败退出。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　只在结果写入 XZR 时使用 NOP，普通目标仍走 trampoline。9 组向量、65,536 个组合、扫描和容量边界通过。
- **原复查记录（修复前）**
- **当前定位**：[tests/test_pacga.c:93](tests/test_pacga.c#L93)，`test_stub` / `src/runtime/rewrite.c:244 o2n_rewrite_inplace`。
- **验证结果**：两次执行均在 `text == 0xd503201f && target.patch_used == 0` 断言失败。另调用原地改写函数，实测 `0xd280001f`。仅确认约定不一致，不能推断真实游戏计算错误。
- **复现方式**：严格编译并运行 `test_pacga` 的 Rd=31 分支。
- **验收条件**：明确唯一编码或允许的等效语义，同时验证零额外补丁空间和无副作用；保留严格断言，不跳过该分支。

<a id="r32"></a>

#### R32 · 发布流程没有运行完整的主机回归测试

[.github/workflows/release.yml:196](.github/workflows/release.yml#L196) · 原分级 `pre_existing` · 类别 `test-coverage` · 影响 **中**

> 发布构建可以成功打包，同时遗漏可稳定复现的回归失败。现有流程运行转译器自测和部分 Python 测试，未将完整 C11、Python、汇编一致性及公开树检查统一设为发布前条件。Fix: 提供可重复运行的主机测试入口，分平台运行全部适用测试，并让发布依赖这些检查成功。
>
> 此次 Switch 和 Windows 目标都能编译，但 PACGA 断言失败且 slotmap_nvn 无法编译。当前发布流程没有调用这两个测试，因而无法据此阻止带问题的版本发布。

- **状态：已修复，主机已验证**
- **12 月 20 日修复与验证**　[发布流程](.github/workflows/release.yml) 增加公开树、汇编、Python 和 [C11](scripts/test-host-c11.py) 门槛。WSL 76/76，注入编译失败返回非零。`v0.1.6.3-r2` 的在线结果见[开发交接](handoff.md#v0163-r2-status)。
- **原复查记录（修复前）**
- **当前定位**：[.github/workflows/release.yml:196](.github/workflows/release.yml#L196)，`windows` / `linux` 构建与发布依赖。
- **早期验证记录**：当时工作流只运行转译器自测和部分 Python 测试。Switch 与 GUI 构建通过，两项 C11 在随后复查中修复。
- **复现方式**：检查 103、190、196–197、215 行的命令及依赖图，对照本地两项失败能否拦截发布。
- **验收条件**：独立、可复现的适用主机测试成为发布必经步骤；验证任一必需用例失败会阻止产物发布。

## 12 月 20 日性能与真机验证

- **P3R**　[复测步骤](games/persona-3-reload/versions/262144/retest.md) 对应当前 40 字节列表保护，7 项布局和 ARM64 模拟测试通过。需要重新生成配置并查验 59 处补丁、6 个普通探针和 2 个条件记录探针。原机早期 10,200 帧只证明此前版本加载。两条 OOM 路线和大额请求仍待真机复测。其他玩家 17,944 帧的 Scene_AddLight 首条空指针独立记录，缺少首个异常阶段的证据。禁止以某次未崩溃推断根因消失。
- **GPU**　[日志工具](tools/host/o2n_frame_costs.py) 按单次启动分析。原机同一采样版本的初始、Reflection、Skin 分别有 88、42、41 个绘制采样帧。三份日志中 1280×720 的同一像素着色器 `da326343f500e654` 均居已报告项首位，每采样帧的已报告贡献分别为 1.546、0.952、1.202 ms。只列前几名的窗口会漏计，采样自身也有开销，场景未对齐，不能据此比较选项收益。对应长帧的回收暂停峰值为 10、134、49 ms，RomFS 读取峰值为 199、124、211 ms，最长服务请求为 48.2、21.6、97.1 ms。这些时间可重叠。
- **内存与读取**　非紧急写卡最多检查 8 个队列项，优先选冷页，跳过的页保持顺序。紧急路径不等待降温。RomFS 同键窗口重叠时选择可用前缀最长的窗口，完整命中省去一次补读，不增加缓存。NUP 恢复并行校验最多 4 个文件，每批最多 256 个，主线程更新检查点，16 项回归通过。
- **尚未量化**　GPU 资源复用试验在迭代中被外部撤下，未擅自恢复。画质变体、动态分辨率、重复绑定、物理碎片整理、CPU 改写热点、IPC 等待、转换打包并行度与 MTP 断点续传仍需各自验证。当前按帧统计能关联服务等待、SVC、读取与暂停，无法推断每条 CPU 指令成本。未调整默认画质，也没有真机帧率收益结论。

<a id="pending"></a>

## 剩余待验证事项

| 验收范围 | 还需要什么证据 |
| --- | --- |
| 游戏真机 | 优先确认 P3R 候选确实加载并复测两条路线，分开采集预留与提交失败；火纹同一场景对照五档阴影、画面与耗时 |
| 内存、GPU 与视频 | 在低余量下验证备用块、线程恢复、隔离页；R08 已通过模拟，仍应验证真实 GPU 回收。慢卡尾延迟及 Flush 在途通知仍需硬件计时 |
| 传输与恢复 | 退出游戏后用匹配版本实测 USB、Gio、FTP 断连重试；保留回滚副本。核实大文件回读耗时与临时空间，不将模拟卡结果记为设备验证 |
| 桌面与发布 | `v0.1.6.3-r2` 的 Switch 构建、Linux 主机回归、toolkit 和 AppImage 已通过。Windows Python 回归失败，尚待便携包验证与发布。 |

本次另建诊断 ZIP，未修改旧候选、个人配置、私有着色器目录、游戏模块或设备文件。所有结论限于本次快照、所列测试和日志证据。没有将前后两个版本的测试混算成全部通过。

<a id="audit"></a>

## 原文核对与范围说明

**逐项对应：32/32 条，7 个原始字段共 224 个字段值；无遗漏、无重复、无字段改写。** 核对对象是首轮面板成功接收的 32 条正式清单，不包含被拒收的超限草稿。第二轮清单沿用这些原文。后续修复、范围修正和新增崩溃证据只写在补充栏，不改变原字段或增加编号。

按编号还原 `file`、`line`、`short_summary`、`summary`、`failure_scenario`、`severity`、`category`，与原记录逐字段比较。复核摘要采用原顺序 JSON 数组、对象键排序、UTF-8、中文不转义、紧凑分隔符、末尾无换行。此摘要只涵盖原始字段，不含报告补充说明。

原始清单 SHA-256：`95b683d4a47c1b83c7056b121736b5351905045be8e198559e586601bce3cb9a`

[返回项目索引](#index)
