# Ounce2NX 双游戏 Runtime 优化报告

2026-12-17 · 实机基线 `c2e40008f9731502` · 候选版 `135fdf8dc0c062b7`

[基线日志分析](FE-P3R-runtime-c2e40008-analysis.md) · [待办与验收](TODO.md) · [开发交接](handoff.md)

**离线验证通过，尚未实机验证。** 本轮没有安装、替换主机配置、改动游戏存档或 Shader 包。持续 GPU 0% 与主观音量下降的根因仍未确认。所有帧号、余量和性能数据均来自旧版。

## 补丁和回滚

两个版本化 ZIP 放在原补丁输出目录，项目内副本位于 `build/dec17b/tmpuzncl071/`。原同名无版本 ZIP 和 `build/runtime-next/` 中的旧包保留。已有基线配置时只安装对应 NSP，回滚使用相同游戏的旧 NSP 和原配置。不要将另一款游戏的设置覆盖到当前目录。

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| Ounce2NX-Fire-Emblem-Fortunes-Weave-135fdf8d-Patch.zip | 3810995 | `8b909e199e39af53d71cfc0766515875e39b7f41bb47a09fe1cadd37ab7530d1` |
| Ounce2NX-Persona-3-Reload-135fdf8d-Patch.zip | 3793922 | `2dd352f8de60069456448f9d15f1ffb43256e6e6c9e59203e0dd5bd9dbb50a53` |

- `build/o2n-game.nso` 完整 Build ID 为 `135fdf8dc0c062b7bd8272020219253f47e71f3c`，SHA-256 为 `b12d985ed561fc6a4d1a53015576df4347799410c25ce7e533aa3650d0be17ee`。
- 火纹 NSP SHA-256 为 `cdb63ba284102a9727a0c73037b14e940b7ca85cd20710031d91e6fd8aa656f1`。
- P3R NSP SHA-256 为 `def2405a4d45c8594265a055cc5d6f4c4709faa883ddad8b165fec0c2acf4693`。
- 旧 ZIP 内 `game.ini`、两份设置和 NRO 均逐字节保留。两款均限 30 FPS，完整诊断与逐 Draw 默认关闭，火纹用户音频池 192 MiB，P3R 纹理池 640 MiB。个人实机设置以主机现有文件为准。

## 实现与边界

### P0 内存峰值、R6 与 R5

- `include/o2n/mem_wait.h`、`src/runtime/nvn.c`、`src/runtime/reclaim.c` 的 `nvnMemoryPoolInitialize`、`o2n_gpu_forecast`、`o2n_pool_margin`、`o2n_reclaim_tick` 处理非虚拟池提示。对至少 1 MiB 的池估计两个同规模池的需求，上限 64 MiB。7.5 MiB 请求对应 15 MiB 提示。监督线程消费后保留约 500 ms，在 256 MiB 加提示量以下缩短扫描间隔并请求安全 GPU 回收。提示不保证提前获得物理页，也不解除 16 MiB 应急预留。
- `include/o2n/zram.h`、`src/common/zram_pool.c`、`src/runtime/reclaim.c` 的 `card_reader`、`card_tick`、`o2n_card_read_begin/finish`、`release` 将需求读和监督线程写出分开。需求线程独占新增 48 KiB 缓冲，栈为 24 KiB。文件读取、CRC 在物理锁外完成，发布前重新获取所有权。解除映射取消读身份，旧数据不能覆盖新映射。线程启动失败时沿用原同步路径，退出前等待线程结束再关文件。底层文件系统仍可能串行执行 I/O。
- 同页重复等待共享当前请求。不同页仍按原重试规则竞争单个需求位。连续两个递增需求后最多再读相邻一块，不链式预取，不挤掉需求结果。已有预取、空间不足或出现压力请求时限制预取。`card demand` 记录合并、预取、命中与拒绝。`queue_us`、`read_us`、`publish_us` 分别观察最近需求排队、读取含校验及等待发布的时延，后两项可包含预取。它们不是分位数。
- `o2n_zram_restore` 对 5 秒内再次缺页增加区域热度，`o2n_zram_mature` 根据密度和历史热度延长后台保护。紧急回收仍可使用原路径，固定页、校验与 8 字节页元数据不变。热度桶碰撞和不同场景下的效果待测。

### 冻结采集与等待链

- `src/runtime/boot.c`、`freeze_tiers.h`、`freeze_capture.h`、`stall.c`、`ipc.c` 中的 `o2n_freeze_due`、`o2n_freeze_request`、`freeze_capture`、`am_note` 使用 16 项单生产者队列，保存启动 tick、事件序号、触发时间、原始帧和监督轮次。正常保留 300、500、1000、2000、5000、10000 ms 六档。一次跨多个阈值只发最高档并记录跳过数。消息 16 或至少 1 秒的看门狗调度间隔重置计时，单独出现调度间隔不证明系统休眠。
- 对齐四份冻结文件的 `boot/event/origin/trigger/at`。`resume`、`scheduler-gap`、`late` 仅提供补充现场，过期、积压和跨帧请求不再暂停线程。采集不是全局原子快照，系统未调度期间不能恢复丢失的现场。
- `src/runtime/gate.c` 的 `o2n_gate_dispatch` 和 `o2n_gate_wait_snapshot` 利用已有在途槽记录睡眠、同步对象、互斥锁、条件变量、同步 IPC 与地址等待。按 TLS、序号、SVC、耗时和返回寄存器区分正在等待与已返回。`stall.c` 增加 CPU ticks。返回值可帮助判断超时或取消，不能直接识别内核中具体唤醒线程。无槽、非门控等待和两次采样之间的短操作可能漏记。
- `src/runtime/nvn_dk.c` 的 `observe_fence`、`wait_storage`、`big_dispatch`、`sync_poll`、`o2n_freeze_gpu` 关联发布队列空闲时长、最近提交和呈现、物理锁释放进度及真实 Fence 等待结果。来源 1 为排空，2 为同步轮询，3 为存储复用。成功数仅覆盖这些观测点，队列为空不代表 GPU 已完成全部工作。
- 已确认的代码缺陷是大计算切片原先忽略等待结果就解除占用。现在按 100 ms 分段等待，检查错误和停止状态，只有成功才复用。失败保留保护并返回失败。没有强制解锁或跳过 Fence。尚无证据证明旧版第 1905 帧走过此路径。

### R7 与 R12

- `src/runtime/nvn_range.h`、`nvn_dk.c` 的 `o2n_nvn_batch_cap`、`range_get` 采用 32 项分区查询缓存。检查池序列、版本、覆盖、对齐、类别和裁剪状态，释放前清除匹配项。相邻递增普通池映射可批量覆盖更多已驻留页，上限 2 MiB。保留原有别名、固定页、可归还范围、压力和映射失败回退检查。没有合并活跃资源的独立释放生命周期。
- `src/runtime/romfs_io.c` 的 `o2n_romfs_window` 在连续命中后允许更宽的向前间隔。上个窗口利用不足时缩小重填，至少覆盖当前需求，保留 1 MiB 总预算、文件边界、短读回退和目的地址复检。大块直接读取仍走原路径。

### R10 音频

- `src/runtime/ipc.c` 的 `stage_field`、`stage_voices`、`stage_prepare`、`stage_report`、`aud_finish` 区分非法范围、容量、布局、尾部可写引用、恢复失败和不可读输入。记录直接模式整池恢复、拒绝及附件确认，避免 Voice 数量缩小再扩展时复用上一轮范围之外的旧身份。
- `audio path` 的 PCM16 峰值只采新暂存波形前 64 个样本，属于累计局部峰值。`audio voices` 记录路径、活跃声部、最大增益浮点位、已播放样本和丢声计数。渲染器回复没有混音后的输出 PCM，无法从这些数据还原真实扬声器电平。未调高音量，未将第 1071 帧附近的回退判定为音量下降根因。

## 验证与下一轮验收

各阶段执行了针对性 C11 测试和 Switch Runtime 编译。最终以隔离对象目录重新构建 `FRONT=game`，无编译警告，`uam-kind` 为 `o2n`，运行时许可证映射检查通过。检查了每包三个 NCA 的内容哈希、PFS0、嵌入 NSO 全字节一致、NPDM 24 MiB 预留、ZIP CRC 和配置一致性。未改 48 MiB 启动器堆。未构建桌面应用或重新生成 NRO。

27 个主机程序通过 `-std=c11 -Wall -Wextra -Werror`。本轮扩展 `tests/test_mem_wait.c`、`test_freeze_tiers.c`、`test_zram_card.c`、`test_nvn_range.c`、`test_romfs_readahead.c`。覆盖预测上限、跨档、读取消、错误、同页合并、预取、映射边界和低利用率预读。另跑内存、IPC、图形生命周期与 RomFS 回归。主机测试不能覆盖真实 Switch 调度、GPU 驱动、音频 DSP 或 SD 卡并发。

1. 核对日志首行 Build ID 和 `zram demand reader` 的 `async=1`。同存档、频率和路线分别复测，保留完整日志及四份冻结文件。
2. 火纹同进度和整局分别看 5 秒快速缺页比例，基线 63.0%，目标低于 40%。比较每千帧重试、SD 等待 571、忙 8 与最低余量 85 MiB，避免增加映射失败或 I/O 错误。累计值必须按相近运行长度解释。
3. 系统暂停和恢复复测第 566、3627 帧现象，确认无六档补拍。第 1905 帧同类停顿对照 `post_empty_ms`、Submit、Fence、CPU ticks、SVC 返回和回载进度，分别记录 1 秒以上长帧与持续定格。
4. 第 936 帧同类加载比较 1049 块、613 ms 映射、304 次读取、835 ms 文件读取、缓存命中、P95/P99 和纹理完整性。音频同曲目、同输出设备、同系统音量对比路径切换前后录音，核查是否有丢声或实际增益变化。
5. P3R 保持 640 MiB 与现有画质，覆盖旧故障路线和连续 7.5 MiB 池。目标为无 400 次失败、无白色占位或 `svcBreak`，对照本轮旧基线最低 183 MiB、快速缺页 37.7% 和末段约 29 FPS。当前尚无候选版实测值。
