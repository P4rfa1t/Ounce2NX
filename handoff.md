# Ounce2NX development handoff

## 2027-01-01 · Runtime & P3R Wave 10

- FG corrects 45 Hz flip timing using observed buffer release, uses a bounded
  GPU-time EMA for admission, and keeps resolution recovery headroom during
  FG bypass.
- Generic `shader_skip` suppresses eligible draws during replay. P3R
  `@mblur:off` skips three skinned velocity draws and retains their off-screen
  swaps as fallback. `skin:4bone` takes precedence over `depth:fast` on their
  10 shared skinned depth keys. `34-lod-bias.ini` adds four `lod:1` patches
  for version 262144.
- `write-ini` emitted 97 skin swaps, four LOD patches, and three motion blur
  skips with their fallback swaps. The 87 skin modules bring `shaders.fix.pack`
  to 6,508 entries. Raw SHA-256
  `045fb22f36c5cf2923088efb929793585e1fb240612d95cd9e5c49a322fbd215`.
  `shaders.fix.wave10.z.pack` SHA-256
  `8d2bc8edad422b917fe31c48c1a1d847c07cb56350d5779f989eb554f0024bf8`.
- The clean Docker build used `uam-kind=o2n` and finished with zero warnings
  or errors. The ELF and NSO agree on GNU Build ID
  `5b400e76bf87f3a8a0066fccc82311fa5190332c`. The runtime link map passed the
  license check for all 11 libraries.
- `build/o2n-game.nso` is 3,174,253 B, SHA-256
  `ebb072d00507a9d9098d4269c11046ad45ceefc40c75b2693771c75b141bf683`.
  `build/games/Persona 3 Reload.nsp` is 3,336,408 B, SHA-256
  `a78a79949a0c0251a2a68f803fe455e398f40a804df234c90905c75f36b295a6`.
  The publication record matches both files. Switch hardware verification
  is pending.
- Strict GCC C11 passed all 108 tests, including the four Wave 10 suites.
  The two Memory Lab tests passed on rerun from the full checkout. Windows
  Python discovery ran 573 tests with 561 passes, 12 skips, and zero failures
  or errors. The translation, byte, diff, and public-tree checks passed.

## 2027-01-01 · Persona 3 Reload Issue #36 clean rebuild

- All 16 remaining swaps accept the public translator's native load layout
  and the legacy SSBO layout in LF or CRLF. Both layouts reproduce the
  existing destination digests byte-for-byte.
- A clean run rebuilt 1,895 swaps with 1,635 distinct destinations and 557
  original-key shaders. It reported zero mismatches and zero cache fallbacks.

## 2027-01-01 · Runtime Wave 9

- At a 30 Hz native cadence, FG checks completed game-submit timestamps
  before signaling the ready fence. A sample over budget or two GPU-caused
  first-picture misses in four pairs sends the frame through the ordinary
  present path, with the live FG reserve cleared. The pending present
  carries the admission decision through display. The next admitted frame
  starts a new history with the same network and retained cost estimates.
- At interval 2, auto uses 60 Hz, 45 Hz or native presentation. Promotion
  takes 24 consecutive measured frames with 2.5 ms of headroom, including
  the next tier's cost. The fixed auto cadence shows a native endpoint for
  each input and a generated picture every other input at 45 Hz. Every
  push updates luma and alpha history. The first generate for that pair
  evaluates beta, saving five dispatches on the skipped input.
- A swap write or flush taking at least 12 ms and bursts of blocking card
  reads activate a 250 ms backoff. The writer caps subsequent pieces at
  32 KiB and new batches at eight records under pressure.
- A slow `nvnQueueFinish` logs the guest call site, thread, queue, submits
  since present and duration once per site. The memory summary logs
  protected spans in KiB by pool flags `0xe2`, `0xa1`, `0x21` and other.
- The clean Docker runtime build used `uam-kind=o2n` and reported zero
  compiler warnings or errors. The ELF and NSO agree on GNU Build ID
  `7e8babaf5222432759601b346d5a0fd3d321084c`. The runtime link map
  passed the license check for all 11 libraries. Switch hardware
  verification is pending.
- `build/o2n-game.nso` is 3,171,276 B, SHA-256
  `dd628ce8701a4b26012065425d76446749a78d53dc59b6829811db021fbedd4a`.
  `build/games/Persona 3 Reload.nsp` is 3,333,336 B, SHA-256
  `5e11dd32ea7179f942f887debcf54407be3913f2d7cbd6ab0abc571785a6e732`.
  The publication record matches both files.
- The four affected host C11 suites passed with GCC and warnings as
  errors. A host command trace compared eager and deferred guide
  dispatches and bindings across both networks, including skipped inputs,
  resets and subsequent generates. Windows Python discovery ran 566
  tests with 560 passes, six skips and zero failures or errors. The i18n,
  diff and byte checks passed. The public-content scan passed for 1,928
  present files. `make check-public` stopped at a pre-existing tracked
  deletion.
- The Persona 3 Reload Wave 9 shader sweep covered 5,608 previously
  untouched high-GPR shaders. It produced 259 new zero-spill PS wins and
  zero VS or CS wins. `maxregs.txt` grew from 4,821 to 5,080 unique caps.
  The raw `shaders.fix.pack` contains all 259 wins and 6,421 total entries.
  Its SHA-256 is
  `3c9c5fdd8d5815b4c37fa31107403a2e1d065a07af87bc5676690f991f4c7946`.

## 2027-01-01 · Runtime Wave 8 memory pressure audit

- Card reads, physical-owner and pause contention, changing thread lists,
  and busy ZRAM records keep distinct retry results. The fault, SVC, GPU and
  pool paths retain bounded retries. Actual map failures and measured reserve
  shortfalls still request reclaim.
- Failed or invalid free-memory samples no longer trigger pressure in physical
  map admission, NVN backing, cold-pool tails, ZRAM slab admission or AVC
  reclaim. NVN recalculates its shortfall after the cache flush and first-map
  hold. Speculative pool mappings and video warm buffers use pressure flags
  that exclude card and lock waits.
- Audio IPC preserves the backing result. Invalid local IPC buffers and
  vibration staging capacity have their own results. The exception entry
  passes the current fault's result to the crash report for OOM classification.
- P3R starts SD spill below 224 MiB and urgent reclaim below 192 MiB.
- Windows Python discovery had 553 passes and 13 skips with workspace temp
  handling and a fresh ZBIC decoder. The commit-range, deferred physical
  backing, audio IPC, ZRAM pool and ZRAM card C11 tests passed with UCRT64
  GCC. The full C11 retry in WSL was blocked by missing FFmpeg development
  packages. The i18n, diff and byte checks passed. The public-content scan
  passed for present files. `make check-public` stopped on an existing
  tracked deletion.
- The clean Docker runtime build passed with `uam-kind=o2n`.
  `build/o2n-game.nso` is 3,165,211 bytes. Its header matches ELF GNU Build ID
  `e2b05d0658bdde1afb0a222579ead6bfa00b1503`. The new link map passed the runtime
  license check for all 11 libraries. Switch hardware verification is pending.
- `build/games/Persona 3 Reload.nsp` is 3,327,192 bytes, SHA-256
  `a91c1381783d2bd94500b2e8193f2d4fab635014e8683ce2cc41ff1dbe1d4053`.
  The package's validated publication record matches the newly built NSO's
  SHA-256 to the copy staged as ExeFS `main`.

## 2027-01-01 · Persona 3 Reload Wave 7

- Three `pshadow:off` fragment swaps cover the Command Room projection and
  the two dual-path lights. The latter retain their 2D shadows and both
  lighting targets. Six deferred swaps test the material and lighting channels
  early and preserve zero RGBA through the original exposure multiply.
  `1d0189ca` shares the projected mask (12 to 11 lookup sites).
- Twelve deferred siblings have a composed `contact:off` swap before their
  `post:fast` swap. Each removes 20 contact lookups. The scattering schedules
  tied the existing 59 GPR and 10,752 code bytes at best, so `22126044`
  keeps its eight horizon taps and existing target.
- Strict `game_wave7.ini` generation emitted 1,895 swaps with 1,635 distinct
  targets, all present in the fix pack. The normal build reproduced all 21
  new fragment entries byte-for-byte with zero scratch. The 6,141 Wave 6
  entries also match byte-for-byte. The 6,162-entry `shaders.fix.wave7.pack`
  has SHA-256 `210d78e88c1e72ee70a387e0756ed48a84a22ac8c18a145e515c89370b2215aa`.
- Windows discovery ran 566 tests with 13 skips and zero failures or errors
  using workspace-local temp directories and a fresh ZBIC decoder. The i18n,
  diff and byte checks passed. Bash and make could not start in the sandbox.
  The fallback public-tree scan passed for 1,926 files in the checkout.
- Switch hardware verification of the Command Room floor stripes is pending.

## 2027-01-01 · Persona 3 Reload Wave 6

- Shortened the point-light shadow option group to `pshadow` in
  `45-point-shadow.ini` and the shader generator. The precedence test covers
  `mblur:off` before `gbuffer:fast` on the skinned velocity shader and
  `mblur:off` before `post:fast` on the motion tile shader.
- Strict `write-ini` against the Wave 6 overlay emitted 1,880 swaps with
  1,620 distinct targets. All targets are present. The 74 Wave 6 swaps map
  to six targets, and the generator reproduced all six pinned GLSL outputs.
- `shaders.fix.wave6.pack` has 6,141 entries and SHA-256
  `bc68413f9f7b26b19415674be48a155e259733e7f1e9095160a52c66ec6a094f`.
  All 444 Wave 6 skinning overrides and all graphics swap targets have zero
  scratch. Seven of the 5,955 graphics modules use 512 to 1,536 bytes of
  scratch per warp and match their base overlay entries byte-for-byte.
- Windows discovery ran 566 tests with 559 passes, seven skips and zero
  failures or errors using workspace-local temporary directories and a fresh
  ZBIC decoder. One skip was due to unavailable Bash. The i18n, diff and
  byte-level checks passed. Bash blocked `make check-public`. The public
  content scan passed for the 1,926 files present in the checkout.

## 2027-01-01 · PRAGMATA P29-stage1 · 三窗口首批补丁

- P28 真机确认 `canvas-720p.ini` 锁定 1280×720、30 FPS，节省约 357 MiB。Program 180 的 VS 和 FS 均为三个窗口，正常通过。下一次绘制 Program 181 的 VS `68395819bb2af7bb` 和 FS `a3ba2e76dfe13139` 均为零窗口，纹理单元 3 读取 `0x39c8730000` 时触发 GPU 缺页。
- 扫描 36,254 对 JSON 和 GLSL，两种判据命中相同的 28,554 项。P28 列表 819 项均已具备 0x80、0x82、0x83、0x84 绑定。新增 27,735 项，含 Program 181 两项。尚余 26,773 项可续编。
- P28 日志命中 93 个三窗口键，原包覆盖 89 个，缓存覆盖 Program 181 两个，另编译 `2dcf2337efbe5b40` 和 `851e7183c422dfba`。合并 962 项，保留前者的推送缓冲区布局及其余 873 项原包内容。全部 93 项绑定复核通过，962 项均无未转换的原始地址辅助函数。
- P29-stage1 `shaders.fix.pack` 共 1,835 项，349,634,104 B，SHA-256 `e9cd4bbcb1855293817fdda14dc7cfdbdf2dfef53b2ea67d2662336e4dc5c29c`。待真机复测 Program 181、主菜单及实机游玩。

## 2027-01-01 · PRAGMATA P28 · `3fa9bf92`

- 仅重打 PRAGMATA 基础版运行库 NSP。GNU Build ID `3fa9bf9275614f8cd5919e0104e94a3506e0f2e7`，NSO 3,163,328 B。归档 `pragmata-p28-3fa9bf92` 内的 `game.ini` 与 `shaders.fix.pack` 需随 NSP 一起部署。七个文件的 SHA-256 已复核。
- 原始窗口列表从 817 增至 819。仅重译并编译 `a01bfd77a5cf2e39`（VS）和 `b13ce6e71c5713e0`（FS）。旧包 872 项逐项字节一致，新包 874 项。两项均有 0x80、0x82、0x83、0x84 绑定，GLSL 通过映射表和三个窗口读取，无直通地址的 `o2nLoad`。SSBO 读取在 Maxwell 上仍会生成 LDG。
- `canvas-720p.ini` 的十处原始指令均匹配本地基础版 main。生成的配置共 11 项补丁，含原有音频补丁。仅调整显示和输出画布，保留内部渲染及 DLSS 替代路径。
- 平铺上传按虚拟偏移累积，采样时复核映射、所有权和完整覆盖，仅消费一次。缓冲区命中仅供诊断。分行记录转换字节数、延迟拒绝及丢弃原因。真机待测 Pool 6 + 0x350000、720p 裁剪和 UI 纹理，关注 `late_records`、`late_gap` 和 `discard_write`。
- 补丁版 UAM `6aa6fe181678562c`，译码器自检、运行库许可映射、41 个游戏线程对象的外部符号对比通过。上传及范围 C11 测试在 GCC 和 ASan/UBSan 下通过。使用系统 FFmpeg 时 Python 566 项通过检查，其中 6 项跳过。默认公共树检查受已有跟踪文件缺失影响。

## 2027-01-01 · 内存回收、图形服务与 P3R 着色器 · `39c76e84`

未提交工作树构建 `39c76e84` 已完成 Switch 1 真机核查。确认 `file=shared-rw rc=0`、`cores 0xe ideal core 3`、`rt_protect_rescues=0`，`submit_us > 150 ms` 从 853 次降至 1 次。GPU 频率为 614.4 MHz 时，高负载室内和 Dark Hour 场景已降至 `960x540` 分辨率下限，瓶颈完全在 GPU。

- `build/o2n-game.nso` 3,159,544 B，GNU Build ID `39c76e84f6d26e6975f911dba28bdc75aba70ac0`。`build/Ounce2NX.nro` 7,143,880 B，内嵌 `title/main`、`title/main.npdm` 与独立产物逐字节一致。`uam-kind=o2n`，补丁版 UAM 标记 `6aa6fe181678562c`，0 警告、0 错误。
- 修复 `scan_read_prio_boosts` 激增，每轮回收扫描首次读取时才提权，最多提权、恢复各一次。`reclaim_urgent_below_mib = 384` 不再单独触发 R05 热页保护旁路。仅突发时启用 2 ms 静默窗口。
- 修复 `pool restore ... reserve=1000` 重试死循环。空回收一轮后，待恢复量 ≤ 2 MiB 时可将保留水位降至 4 MiB。一次可释放多个空 slab，连续 10 轮无进展则停止重试，日志增加 `need_kib`、`free_kib`。Swap 统一打开一个读写文件（`file=shared-rw`），消除重复打开导致的 FS TargetLocked（`0x0e02`）。
- `gfx_service.c` 的 `fourth_core = service` 保留 Core 3 为首选核、优先级 26，动态避开绑定核，允许回退到其他核，避免 RomFS 突发读取时 `fsp-srv` 阻塞 `replay_cmd`。
- `gpumap.h`、`nvn_dk.c` 为连续多块 GPU backing 将紧急回收余量从 4 提至 16、32 MiB，间隔 ≥ 250 ms 后重置。`nvn.c` 的 `raw_swap_gaps` 合并连续已映射页，每段最多 64 KiB。`nvn_dk.c` 对永久不符合 `gpu_cold` 条件的池逐池限制重复日志频率。
- `third_party/ryujinx-shader` 修复 Ampere `0xf9b` 格式化 `SUST.P` 的统一寄存器句柄 `UR6`，此前失败的 31 个计算着色器通过。Maxwell `nv50_ir_ra.cpp` 将三寄存器组的对齐步长从 3 改为 4，解决另 2 个计算着色器的 `UAM -4`。
- `config.h`、`sdftp.py` 的 `O2N_SHADER_SWAP_MAX` / `SHADER_SWAP_MAX` 从 512 提至 2,048，`boot.c`、`main.c` 改用静态临时数组。`o2n_shbuild.py --auto-maxregs` 通过 `tools/shaders/o2n_maxregs.py` 自动扫描 Maxwell 寄存器上限，仅采纳不增加 scratch 的结果。
- P3R 前三轮外置包已验证 1,905 项，覆盖 Courtyard/Shop、Velvet Room、Train/School/Hallway、2 小时实玩、Wave 2B G-Buffer 及 83 个计算着色器优化、Wave 3A SSR 与 Deferred Reflection 循环（227/229）、Wave 3B 三重循环 Forward Glass Bosses（400/400）。
- Wave 4 完成，46/159 项验证有效，代码减少 158 KB，已用 `1,802 / 2,048` 个替换槽。`782c0dcc` / `48a869d6` 共享区域光查表结果，分别减少 10 / 11 次纹理调用。`f2a616cb` 从 92 降至 88 GPR，代码减少 4.6 KB。25 点双边滤波从 120 降至 30 GPR，两组加权模糊分别从 80 降至 29、77 降至 27 GPR。
- 已遍历 P3R 全库 32,253 个着色器，对 `>= 64 GPR` 的着色器完成零新增 scratch 扫描。新增 4,044 项经验证无溢出的结果（3,342 PS、635 VS、58 CS、9 GS）。外置 `shaders.fix.pack` 共验证 **5,993 项**，图形着色器新增 scratch 为 0 B。`games/persona-3-reload/maxregs.txt` 共 **4,806 项**。
- 主机 C11 107/107，Python `unittest discover -s tests` 566/566，运行库许可映射、i18n 和 `git diff --check` 均通过。

## 2026-12-31 · C1 / C2 / C3 集成构建 · `cbf5add0`

- P3R v262144 为规避崩溃，`page_cache`、`collect_calm` 均保持 `off`，待真机复测。P3R 等 4 个配置缺少 `game_version`，设置应用未内嵌其更新补丁。
- Docker 构建无编译警告，`uam-kind=o2n`。GNU Build ID `cbf5add07a0c278c336d12700efb0c89fe1d2477`。NSO SHA-256 `7ffd456a0f380a818d9837d1c329c6f76b8559aa27bc6f0096676148a18a2207`，NRO SHA-256 `cb63c460f6e5352b505c3edf089870d33b7a656a286cc10ded8d5b28144772c9`。RomFS 内嵌 NSO、NPDM 与构建文件逐字节一致。
- WSL C11 107/107，Python 552 项中通过 546 项、跳过 6 项。68 个 cave 源文件、两端翻译及 11 个运行库的许可映射检查通过。

## 2026-12-31 · M12 低内存下降保护 · `24903b60`

- `3936160d` 在 Runtime Lab 3.0.1（8 MiB/s，Full cycle）L3600 可用内存从 129 降到 107 MiB 时缩减了扫描预算。[M12](docs/memory-swap-fixes.md) 现于可用内存低于 192 MiB 且 `m12_free_delta_mib < 0` 时保留原预算，持平或回升时仍可降至 1/4。待同场景复测 72 秒峰值压力下的内存低点及后续四次限流。
- GNU Build ID `24903b6079c3d7631146ba7f31940d159ed6f691`，`uam-kind=o2n`。NSO SHA-256 `9fc96450cfd0276da09c0c41763a3902faca7bd81538884ad02d8a0d845b58f6`，NRO SHA-256 `85bc64d8e6658341288d21fe09693b2f34be7eb942b888d3351c2aa0560c9d5a`。内嵌 NSO、NPDM 逐字节一致。WSL C11 107/107，Python 536 通过、6 跳过，68 个 cave 源文件、翻译和运行库许可检查通过。

## 2026-12-31 · Swap 需求读诊断与 M12 · `3936160d`

- 旧日志的 `0xe02` 对应 FS 模块 2、描述 7（TargetLocked），未记录失败调用。开启诊断和信息日志后，在迁移日志前借用独立 SD 会话试开一次只读文件。实机核对 `step=fsFsOpenFile mode=Read writer=ReadWrite` 和 `rc`，会话初始化失败另记步骤。读写线程仍共用原文件，保留分片让读、刷盘和 CRC 校验。
- [M12](docs/memory-swap-fixes.md) 在低净释放、高快速回访且内存平稳时把普通物理扫描预算降至 1/4。看 `m12=full/throttled/bypass` 和累计次数，紧急回收、快速下降与预测均保留原预算。待实机对照。
- GNU Build ID `3936160ddc0965628a977dcb95c936dfaa17b0ba`，`uam-kind=o2n`。NSO SHA-256 `8dbbd684c435f41f214b982c2bf8619b9d147fceba70ff604e3f44d54d4effa1`，NRO SHA-256 `46e8dd074b651e3a5f1dcc280eadcc4d3c4022154ca31ad9d86a7a77f4466366`。内嵌 NSO、NPDM 逐字节一致。WSL C11 107/107，Python 536 通过、6 跳过，68 个 cave 源文件、翻译和运行库许可检查通过。

## 2026-12-31 — SD swap 限速设置 — `f2cec286`

- 设置应用的系统页和游戏性能页、桌面端设置页（读卡器）可选默认、自动、1、2、4 或 8 MiB/s（实验）。仅启动时继承，游戏显式值优先于全局值，再回退到游戏配置。未选择限速时保留 `raw_spill_adaptive = off`。
- NSO Build ID `f2cec2863b96cb1e2f805b47175831687509ee22`，SHA-256 `8729375fd9d2ff84b6164580c62e5c5166a249408aa76efbdf45fb5e5d14f0c2`。NRO SHA-256 `0161745f99c5daf0fa47364156332016781559cb893beb0124eac3627b6770c4`，内嵌 NSO、NPDM 逐字节一致。运行库许可、翻译、两端桌面构建通过。WSL C11 107/107，Python 528 通过、6 跳过。尚待真机验证。

## 2026-12-31 · Swap Batch 2 · `36426c25`

Runtime Lab 3.0.1 的 `905b2f62` 两分钟真机基线中，写入 / 刷盘持锁峰值为 218.3 / 75.1 ms，需求读等锁峰值 97.4 ms，暂存平均 / 峰值 123.3 / 340.7 ms，每批平均 / 最大 15 / 16 条。以下改动待同场景复测，重点看读等待、暂存周转、刷盘次数及净释放。

- M04 / M05 首批与续写均按压力选 16 / 8 / 4 条，唤醒阈值随批次收紧。低内存切片上限 64 KiB，极限压力或读竞争时 32 KiB。`batch_limit`、`write_piece_kib` 记录最近使用的上限。
- M07 需求读等锁改为原子计数，片间、记录间、刷盘及校验读前共享有界让步预算。M09 分开判断 RAM 回访、读写拥堵和样本有效性。低于 48 MiB 且保护条件满足时，写占用 50%～74% 允许每窗口 8 块，冷却 15 秒。详见[参数及验收](docs/memory-swap-fixes.md)。
- `build/o2n-game.nso` GNU Build ID `36426c25ffa05edda17ee0e5a8d99f99cb0fbc3a`，SHA-256 `662936ce6fa6eebf03442f9dffd98a3274bf3fcc6413228cde55c1d961e7b29e`，`uam-kind=o2n`。
- `build/Ounce2NX.nro` SHA-256 `314fc31d8c94b96558b75082d16ecc3e8a25a8d26e6b2808669b54cb88d6cf77`。内嵌 NSO、NPDM 与构建文件逐字节一致。WSL C11 107/107，Python 534 项中通过 528 项、跳过 6 项，69 个 cave 源文件、许可链接表、翻译和公开树检查通过。

## 2026-12-31 · Runtime Lab 3.0.1 · `905b2f62` / `afa748f0`

3.0.0 两次真机启动均在进入测试游戏前失败。`romfs.o2n-img` 的清单可读，但其分块通过 SD 文件系统打开，内置路径被截成 `:/ounce2nx/...`，报 `0x2eea02`。历史 crash.log 与 2.0.0 启动失败的旧记录完全相同。3.0.1 改用 `romfs.o2n-pack/index` 和 `0`，保留同一外层运行时和 13 档负载。主机检查器新增 `src/common/romfs.c` 链接输入，拒绝旧包目录并通过新包的资源发现、索引解析、重建文件偏移、8192 页数据、着色器和加载检查。`build/runtime-lab/O2N-Runtime-Lab-3.0.1-905b2f62-afa748f0.nsp` 的 SHA256 为 `b180942aaaf3d6df41fb4472f681e20ae5325a27fd5d0173f3dd01bed65c7336`。尚未真机验证 3.0.1。

## 2026-12-31 · Runtime Lab 3.0.0 · `905b2f62` / `b96a5b7f`

`build/runtime-lab/O2N-Runtime-Lab-3.0.0-905b2f62-b96a5b7f.nsp` 使用原样 M13 运行时，39,821,016 字节，SHA256 `ba3abc0ed9f735be3c88e8251d1fe087e7a7d6f287509527ad3150139d0a2878`。开发机验证通过，未安装或真机运行 3.0。详见 [测试说明](docs/memory-lab.md)。第 13 档为 15 分钟综合，新增压力档包含三路 IStorage 读取、两段自制 GLSL 的 2048 个注册标识、NVN 离屏绘制和中心像素校验、audren 送流、分区回访、脏页和高密度载荷。音频源范围与 DSP 缓冲大小分开记录和解释。主机检查 32 处 SVC、入口挂钩、资源页和全部着色器键；不证明实际驱动行为、真实游戏补丁或长时间稳定性。

上一版 2.0.2（`aaa831df`）真机综合、突增、碎片三轮均 finished，最低余量依次 16.08、23.92、36.08 MiB，20,680 次块校验无误。后两轮换出和读回各 157,228 块，日志无 SD 错误。最新冻结快照包含约 5 秒清理和结果画面长时间未更新，旧 crash.log 对应 2.0.0 启动失败。三轮均未覆盖 16 MiB 以下真实游戏故障。

## 2026-12-31 · M13 冷页换出限速 · `905b2f62`

基于 `8eaad7b2` 的未提交工作树构建。未做真机测试，8 MiB/s 是接收上限，实际写速和游戏读延迟仍须实测。

| 产物 | 标识 |
| --- | --- |
| `build/o2n-game.nso` GNU Build ID | `905b2f62e90f628c151c8dd0cb344e8e40cc2349`（`905b2f62`，`uam-kind=o2n`） |
| NSO SHA-256 | `b9fcf94812b5c499249df8806a7d03fc550bac88be0910da6800f23f98cd58ed` |
| `build/Ounce2NX.nro` SHA-256 | `98f979877a635efdfa55dad010eca21881760401737ba07c5d00527c9df46532` |

- `raw_spill_rate = auto | 1 | 2 | 4 | 8`。显式设置覆盖旧开关，缺省沿用 `raw_spill_adaptive`，保留 `off` 的固定基础档。自动策略保持 M01～M03。
- 手动档每 250 ms 接收 4 / 8 / 16 / 32 块，在途上限分别为 4 / 8 / 16 / 32，按布局可用冷页槽封顶。冷却至少 15 秒，保留内容、热页、近期恢复及 GPU 保护。遇需求读取或同步 RomFS 读取暂停接收，不累积跨窗口配额。检查对齐槽对和含预约的 75% 占用上限。
- 512 MiB Swap、16 + 32 槽暂存、12 个回退槽及 16 / 4 MiB 保护余量不变。冷页在途最多到 8 条即可唤醒写线程，每批最多 16 条，可连续处理 8 批。保留读优先让步预算、CRC、刷盘后发布和失败时的有效副本。
- 对照 `raw_rate_mode`、`raw_target_kib_s`、`raw_admitted_kib_s` 与 `raw_actual_kib_s`（同 `raw_kib_s`）。另看 `raw_pending_limit`、`raw_pending_peak`、四档 `raw_tier_windows` 和 `raw_block_romfs`。详见[内存回收与 Swap 修复结论表](docs/memory-swap-fixes.md)。

ELF 与 NSO 的 Build ID 一致。NRO RomFS 内 `title/main` 和 `title/main.npdm` 与构建产物逐字节一致。WSL C11 106/106 通过，Python 534 项中 528 通过、6 跳过。运行库映射 11 项、翻译检查、69 个洞代码源文件、公开树及差异检查通过。

## 2026-12-31 · Batch 1 内存回收、GPU 重试和重写器 · `8eaad7b2`

本次基于 `aaa831df` 的未提交工作树构建，保留 512 MiB Swap、16 + 32 个暂存槽、12 个回退槽和 16 / 4 MiB 恢复保护余量。保留需求读优先、写入及刷盘成功后发布、CRC 和可选回读校验、失败保留原件及退出刷盘。尚未真机复测，以下为构建和主机验证结果。

| 产物 | 标识 |
| --- | --- |
| `build/o2n-game.nso` GNU Build ID | `8eaad7b2bd705afaf8cf971af7dd70f76390ef0b`（`8eaad7b2`，`uam-kind=o2n`） |
| NSO SHA-256 | `3654da63aa8ecb46038f5aaff097fbb45b0f97b7a2dd5c2e498522806898d483` |
| `build/Ounce2NX.nro` SHA-256 | `7aecad1a1246de02c21beba87786edbbeb2b259cf3662ef593614264bf5b205b` |

已核对 ELF 和 NSO 的 Build ID。NRO RomFS 内 `title/main`、`title/main.npdm` 与独立 NSO、NPDM 逐字节相同。

- M01、M02、M03、M10 保留读占用 ≥15% 或写占用 ≥50% 的退避，先扣除待写预约，要求 packed log 的 `free_pairs > raw_pending`。高回访时保持 15 秒冷却，预约后占用 <75%、样本有效且无持续读阻塞时，低于 48 MiB 且读写占用分别 <10% / <40% 可升至 16 块，低于 96 MiB 或 urgent 可升至 8 块。沿用低于 128 MiB 的安静 SD 追赶。暂按连续两个有效样本读占用 ≥10% 判断持续阻塞，待实测标定。
- M06 将每 250 ms 的 4 / 8 / 16 块配额与 8 / 12 / 16 条在途上限分开。升降档均扣除窗口已用量，冷页达到在途上限可提前提交部分批次。未改写入批次上限和切片大小。
- M11 的 `memory pressure` 保留原字段，增加 `raw_tier_windows`（基础 / 一级 / 二级，按有决策的已结束窗口最高档归类）、`raw_emergency_promotions`（每窗口每个新急救高档计一次）、`raw_block_read`、`raw_block_write`、`raw_block_pairs`、`rej_pending_limit`、`rej_stage_full`。后两者合计为 `rej_staging`，暂存已达冷页可用容量时优先计入 `rej_stage_full`。
- M08 的 `zram card` 独立记录区间峰值 `write_lock_max_us`、`flush_lock_max_us`、`read_lock_wait_us`、`stage_residence_us`，以及 `read_lock_wait_count`、`stage_residence_mean_us`、`write_batch_records`（均值）、`write_batch_records_max`，另列对应的 `run` 全程统计，保留 `max_file_lock_us`。正常水位也采集。暂存时间只计成功发布的记录。
- R04 将同帧普通 GPU backing 无进展超时后的短重试范围扩至低于 16 MiB，保留关键目标、换帧、回收有进展和水位恢复时的正常预算。`backing_short` 记录 `start_free_kib` 和 `need`（字节）。同步 RomFS 和着色器包读取复用原子 `sync_readers` 和整批有界让行，新增 `ext_read_yields` 累计让行数。
- 重写器缓存键由 `stubs-5` 更新为 `stubs-6`。扩展常用 AArch64 整数运算、访存及标准 AAPCS64 返回分析。先排除所有读取，再判断完整覆盖，调用、分支、非标准返回和未知指令终止分析。真机关注 `save_free_stubs` / `total_stubs`、读锁峰值、有效换出和失败映射次数。
- 主机 C11 106/106，Python 533 项含 6 项跳过，Cave 69 个源文件一致。运行时链接许可、国际化、公开树与差异空白检查通过。

Release preparation for `0.1.8-r3`. Read
[AGENTS.md](AGENTS.md) for development rules and [TODO.md](TODO.md) for
the remaining checks.

## Resume here — 0.1.8-r3

### December 31 — Runtime Lab 2.0.2, screen orientation

The 2.0.1 Switch screenshot confirms the five-mode NVN menu rendered,
vertically inverted. Reversing scanlines alone restores readable text.
Guest `4febb1cd` reverses the upload row and scroll direction in the lab
renderer only. Host `aaa831df` is unchanged. The host pixel test covered
all 1280 × 720 pixels and scrolling. Confirm 2.0.2 orientation on hardware.
The menu screenshot does not establish any pressure run results.

### December 31 — Runtime Lab 2.0.1, guest startup

The first actual Switch log for host `aaa831df` and guest `51c7e055`
reached rtld and the guest's SetHeapSize. The host had configured APM.
Guest libnx then received `0x160a` opening another APM session, followed
by `0xe401` on handle zero and `0x3f59` from the applet initialization
failure branch. The process used 226 of 3285 MiB. No workload ran.
The new `56932628` guest leaves APM to the existing host, logs service
initialization results, and keeps five modes (120 s, 1 h and three 10 min
runs). The day-long preset is removed. The host binary is unchanged.
Verify `O2N-LAB init`, `guest main entered`, the NVN menu and a full
120-second cycle on Switch. Keep the `logs/` folder before restarting.

### December 31 — Runtime-driven Switch memory lab 2.0

The requested test title is the **Runtime Lab** in `build/runtime-lab/`,
with the unchanged `aaa831df` game host and `51c7e055` synthetic guest.
Keep the separate 1.0 application only as a baseline. The [guide](docs/memory-lab.md)
covers installation, the SD log folder, expected markers and build commands.
The guest enters through the standard packed title loader. It exports
`nvnBootstrapLoader`, uses the O2N NVN path for its display and additional
pools, and sends ordinary game SVCs for the worker, FSP and physical maps.
The 160 MiB guest heap is independent of the 48 MiB host launcher heap.
The guest reads application resource limits for workload control. Compare
its CSVs with the host ledger before interpreting pressure or stalls.

The staged ExeFS main matched the host byte for byte. The portable C
checker loaded both NSOs, verified the branch to main, rewrote 31 SVC
sites and installed the NVN hook. The six guest modes passed an isolated
host exercise with simulated platform and video calls (full first cycle,
stop paths for the other five). C11 passed 106/106. Windows Python ran
533 tests with six skips. The package passed content hash verification.
No console was available. Verify boot, frame output, actual compression,
SD restore and long-play behaviour on hardware. A synthetic run alone
cannot establish either game's long-session stability.

### December 31 — Standalone Switch memory lab

Use the independent NSP from `build/memlab-switch/`, build `92eb2307`.
See [Switch instructions](docs/memory-lab.md) for the six modes and the
SD log format. Build with `scripts/build-memory-lab.sh` under devkitA64
and `scripts/pack-memory-lab.py` using the local packaging toolchain.
The application owns only synthetic allocations and its SD test folder.
It exercises physical mappings, NVMap registration and a 4 MiB probe
through the common ZRAM, giveback and SD restore functions. It does not
run a game's renderer or the entire reclaim supervisor. The host model
also logs the memory ceiling at failed attempts and recognizes new IPC
and GPU diagnostics in game logs. Keep Switch test CSVs separate from
those game logs.

Verified the ELF link inventory and NSP content IDs. WSL C11 passed
106/106 including injected readback corruption. With stubbed Switch
interfaces, the full cycle and stop paths in all other modes ended with
zero owned blocks. No MTP storage was listed. Installation, real launch,
SD behaviour and console pressure outcomes are unverified. Check the
first 120-second cycle on hardware before long runs. Request the whole
`switch/O2N-MemoryLab/run-.../` folder, including all trace volumes.

### December 31 — Host memory lab and diagnostic logs

Run [memory-lab.cmd](memory-lab.cmd) or [the CLI](scripts/memory-stress.py).
See [the guide](docs/memory-lab.md) and [custom example](config/memory-lab.json).
Each run writes a separate directory and ZIP under ignored `build/memory-lab/`.
Keep generated traces private. The native test uses portable C with synthetic
pages and mock mapping and storage. The separate 250 ms model uses selected
C policy decisions. Logged time and headroom from six older captures matched
all 3096 replay samples. External relief and teardown are explicit in the log.

All three Windows menu modes and the log path with spaces worked. Tested a
custom workload under WSL. All 20 scenarios ran for 180 s and 3600 s each.
The 24 h mixed simulation (seed 12345) had 345600 samples and matched the
standalone first hour exactly. Its 35 modeled timeouts began at 2477 s
(request 5516). The separate five native runs verified 35283 restored chunks.
Strict-mode and missing-custom failures also produced diagnostic ZIPs.
WSL C11 passed 105/105 and the native probe passed ASan/UBSan. Windows
Python ran 533 with six skips. This host work changes no console binaries.
Long-play OOM and stall outcomes on `aaa831df` still need Switch evidence.

### December 31 — Fire Emblem long-session pressure and sync IPC

Two hardware runs on `5b1820db` stopped at the same SDK break with
`0x10801` after backing a `0x374000` buffer before `SendSyncRequest`
failed. They are separate runs, not duplicate logs. The two alignments
span 56 and 57 chunks of 64 KiB (actual missing backing unknown).
The earlier `c5171425` reports involved smaller buffers; do not use those
as evidence against the newer small-IPC fix.

- `crash.log` showed pressure at frame 44316. Four earlier eager maps waited
  about five seconds each below the 16 MiB reserve. The final pressure
  sample had 8 MiB free, 8234/16384 half-slots used and 54% weighted churn
  in the last policy window. `last.log` reached frame 14911; fault-time
  free memory was only 240 KiB, with 11409/16384 half-slots used in the
  last sample and 55% churn. Neither reported SD errors or missed physical
  ranges. Neither proves a leak. The second cannot be fixed by relaxing
  IPC admission alone. All 24 sub-16 MiB pressure samples showed quota 4.
- The current tree bounds temporary synchronous IPC by rounded span, up
  to 4 MiB with 4 MiB left for faults, including compressed and zero pages.
  Ordinary GPU and allocation reserves remain 16 MiB. Wait on the reader's
  result sequence outside the owner. Signal physical slab releases and
  count physical-first progress in OOM backoff. A failed repair of a
  concurrent heap pre-map no longer leaves the range fast path satisfied.
- Preserve aligned pairs in packed logs and bypass large blocked records.
  Fragmentation is a host reproduction, not established in the captures.
  Keep space for fresh samples while raw pages age, allow an 8-chunk
  catch-up at 15 seconds only on quiet SD windows during churn, and skip
  the extra physical pass at steady 32–64 MiB during auto thrash. Failed
  maps, rapid drops and active forecasts retain emergency work.
- GPU backing alone accumulated 8562 ms on frame 43654 and 4418 ms on
  frame 12806. In the two logs, 99 and 12 retries started below 12 MiB
  respectively; none succeeded. Across all free-memory levels, failed
  retries alone totalled 40.0 s (200 calls) and 8.6 s (43 calls), not
  necessarily consecutive. After a fruitless full timeout, ordinary
  same-frame GPU backing below 12 MiB gets an 8 ms recheck for 200 ms.
  A new frame, local reclaim progress or recovery to 12 MiB restores the
  normal budget. Critical targets are exempt. Watch `backing_short` and
  compare missing draws and placeholder recovery, not just wait time.
- Retest both routes beyond the old stop frames and through repeated
  transitions. Compare time below 16 MiB, failed map waits, frame gaps,
  `free_pairs`, raw throughput, refaults and SD latency. Check `sync IPC
  backing` for remaining demand, free KiB and elapsed time on failure.
  `net_kib` includes remaps of deferred pages, not just refaults; GPU
  spans may overlap. Verify rendering, audio and normal exit on hardware.

Switch build `aaa831df138fe936600f9dcc39372cf239c703bc` (`v0.1.8-r3-dirty`,
patched `uam-kind = o2n`) passed the runtime map license check. The NSO
module ID matches the ELF Build ID. The 7129592-byte Settings NRO contains
the exact 3150009-byte NSO and 1740-byte template NPDM. Check the runtime
build prefix at launch; the display version alone cannot identify this build.

Host validation: WSL C11 passed 104/104, including 6000 simulated
release/pre-map interleavings and 20000 isolated-slot reuse iterations.
The fragmented queue test failed before the fix. The randomized allocator
model passed with ASan/UBSan on WSL and Windows. Windows Python ran 524
tests with six skips and no failures; the 14 runtime wiring tests also
passed after the GPU change. No installation or hardware retest yet.

### Adaptive raw spill, memory status and OOM recovery

The `v0.1.8-r3-dirty` devkitA64 Docker build used `uam-kind = o2n`.
The ELF GNU Build ID matches the NSO module ID. The rebuilt settings NRO
contains byte-identical copies of both the NSO and the 1,740-byte NPDM.

- `build/o2n-game.nso` is 3,147,389 bytes. Build ID
  `5b1820db8026114b8b8073f2905457068d766def` (prefix `5b1820db`).
  SHA-256 `e831694758b17b553e28f14972e403683044784a5b38f9735860c8dba318a906`.
- `build/Ounce2NX.nro` is 7,126,968 bytes.
  SHA-256 `0ec91818a995e7bcf3590118e77407d7dd9c61cd33b7a6f19d1a58feda432493`.

`raw_spill_adaptive` defaults to on. Off in either settings or the profile
fixes the limit at 4 chunks per 250 ms with a 15 s cold floor. Elevated
pressure with incompressible demand or falling free memory allows 8 chunks
at 10 s. Urgent reclaim, less than 160 MiB free or a rapid fall with a
backlog allows 16 at 6 s. Read contention, churn and write saturation
restore the base limit. Pending demand blocks staging. The cap, hot-page
checks, verified staging copy and durable SD publication remain in force.

The periodic `memory pressure` line reports interval deltas for new
incompressible chunks, durable raw writes, seven rejection reasons,
physical giveback and remap KiB, signed net yield and free-memory change.
`raw_tier` is the last selected MiB/s limit. `sd_qdepth` is current/peak
raw staging depth. SD times are cumulative milliseconds in the interval.
GPU-visible NVN spans estimate pinned MiB and may overlap. `reserve_mib`
sums the 16 MiB remap and 4 MiB IPC thresholds, which are not allocations.

- P0-1 applies the 4 MiB floor to ZRAM restores for IPC requests up to
  2 MiB. Other non-fault restores keep the 16 MiB floor.
- P0-2 permits a first 256 KiB slab during physical-first reclaim when
  an active card has room and 2 MiB will remain. Subsequent slabs keep
  the normal physical reserve in that mode.
- P0-4 uses bounded backing recovery for eligible mixed shader/data pools,
  allows one targeted range sweep and checks lifetime and full coverage
  before returning a non-display-only address. Diagnostics include missing
  backing for both lazy and physical pools.

WSL C11 passed 104/104. Python ran 524 tests with 6 skips and no failures.
All 69 cave sources matched. Runtime license mapping, translations, public
content, diff whitespace and UTF-8/LF checks passed. Switch hardware and
long-session P3R behavior still need validation.

### P3R v262144 memory hook crash hotfix

Hardware running `cf07ec4d` faulted at `main+0x3b9e26c` while reading
an engine byte at offset `0xa4c`. The old collector wrapper copied the
engine pointer through a 32-bit register. The v262144 ABI review found
no incoming floating-point arguments at any of the four sites.

- `main+0x3b9e1dc` takes an engine pointer and the full-purge bit in
  `w1`. `o2n_collect_try` preserves both 64-bit registers and forwards
  every request. A full request sets an atomic flag so the next conditional
  check at `main+0x3b9e2b0` runs immediately. That check takes just the
  engine pointer. Both routines return void. The five-second window now
  starts at the last forwarded conditional check.
- `main+0x183a3a0` takes a cache pointer and 64-bit byte count and returns
  void. The wrapper only forwards. The game holds the outer lock and calls
  `main+0x183a6c0` with a sub-arena, byte deficit and writable arena ID
  pointer. The helper locks the sub-arena and returns freed bytes. The
  game owns both counters. Proactive flushing is disabled even below 96 MiB.

The `v0.1.8-r3-dirty` devkitA64 Docker build used `uam-kind = o2n`.
The ELF GNU Build ID matches the NSO module ID. Settings embeds the
standalone runtime and NPDM byte for byte.

- `build/o2n-game.nso` is 3,141,793 bytes. Build ID
  `52050ce1d1f3bd5dc9e9c39f5dd34248eb630b54` (prefix `52050ce1`).
  SHA-256 `076eaa5d73a843d9434a54cb534a422d9edea14df5baaa6db90643648998cb81`.
- `build/Ounce2NX.nro` is 7,121,384 bytes.
  SHA-256 `add8f276d30aca60c990b112314fd16e71bfe4acf9dcadf492ec05371677b73a`.

Disassembly of `app/build/game/mem_calm.o` confirms full-width forwarding,
16-byte stack alignment and no FP/SIMD instructions. WSL passed 103/103
C11 tests including high addresses, full-purge bypass, mock eviction and
wrap veneers. Windows Python ran 523 tests with 517 passes and six skips.
All 69 cave sources matched. Runtime licenses covered 11 archives. Both
locales passed for 814 Settings keys and 401 lookup sites and 760 GUI
keys and 637 lookup sites. Hardware retesting of this build is pending.

### P0-03 and P0-04 dynamic resolution verification

The preceding `v0.1.8-r3-dirty` devkitA64 Docker build used `uam-kind = o2n`.
Settings rebuilt `config.c`. Its RomFS contains byte-identical copies of
both the standalone runtime and the template NPDM.

- `build/o2n-game.nso` is 3,141,911 bytes. Its module ID matches ELF GNU
  Build ID `79c5c916d36dd8af3b97ab2f0ab8360ebcd0de05` (prefix `79c5c916`).
  SHA-256 `407b3a84c0dcaacc3fc49d663359d1eec6c5e660cc6305f279d167f45fac7e91`.
- `build/Ounce2NX.nro` is 7,121,496 bytes.
  SHA-256 `f3eefd3996bc12dbe3d6f22b7f959eb97942816b7f00c1c353e0d287eb8120ae`.

Both switches default to `on`. A profile or `settings.ini` can turn each
one off independently. P0-03 (`live_model`) fits fixed and full-size pixel
costs from two settled sizes. Two consecutive errors above 25% restore
width-squared targeting until the next fit. At 112% load or higher, two
clean frames can trigger a drop. A fixed-cost guard suppresses drops that
would save less than 1.5% of budget per step when fixed work fills the aim.

P0-04 (`live_fg_budget`) tracks completed generation work and missed
refreshes independently of the overlay. It takes the larger of filtered
non-GPU delay and generation headroom, capped at 25% of budget before
normalization. Paused or inactive generation contributes zero. The periodic
frame pacing report includes fixed and pixel costs, `fast_downs`,
`fixed_stops`, `fg_reserve_us`, combined reserve and `fg_late`.

WSL passed 103/103 C11 tests and 69/69 cave comparisons with the Docker
assembler. Windows Python ran 523 tests with 517 passes and six skips.
The runtime license map covered 11 archives. Translation checks passed for
814 Settings keys and 401 lookup sites and 760 GUI keys and 637 lookup
sites in both locales. The Switch `livesize.o` disassembly uses integer
instructions. Device timing, image quality and FG pacing remain unverified.

### Step 5 release candidate verification

The combined Wave 1, Wave 2 and P3R shader build used devkitA64 Docker
and patched `uam-kind = o2n`. The build reports `v0.1.8-r3-dirty`.

- `build/o2n-game.nso` is 3,137,807 bytes. Its module ID matches ELF GNU
  Build ID `cf07ec4d80e50cc5fe1cd9bc276b5aabd3cf2ef4` (prefix `cf07ec4d`).
  SHA-256 `fbceea70f6f8653789055a869c4274a6ac9882a92b6c1ad5947428b5de12d481`.
- `build/Ounce2NX.nro` is 7,117,384 bytes. Settings rebuilt `config.c` and
  embeds byte-identical copies of the NSO and NPDM, plus the Fire Emblem
  profile. Packaging skips P3R title patches because it lacks `game_version`.
  SHA-256 `ad70fcbe6ab24ec13e73e9be7127747b519d909dbbdf70f5db378aee41e8e653`.

Wave 1 enables `gpu_quad_clear` in both profiles. Neither supplies a
`quad_clear_zero` shader pair, so the runtime keeps the original draws.
P3R enables `gpu_present_direct`. Its only version, `262144`, adds
`page_cache` at 96 MiB, `collect_calm` at 256 MiB, `mip_bias` (one word)
and `costume_lazy` (66 words for 33 entries). Both patch options default on.

Wave 2 uses `stubs-5` with bounded register liveness for LSE and tick
stubs. The four memory hook sites stop analysis. Dynamic NRO rewriting
keeps liveness disabled. Both profiles enable `gpu_shader_warm`. P3R also
enables `gpu_point_fold` for eligible six-layer depth draws with mask
`0x3f`. Both switches default off globally.

P3R P0-05/P0-06/P1-07 covers shared shadow gathers, inactive post effects,
four-tap motion blur, outline variants and depth vertex work. The selected
options include `sfilter:fast`, `post:fast`, `mblur:fast`, `outline:game`
and `depth:fast`. `sdftp.ini_text` on the profile root and the explicit
`262144` pin produce the same public INI. The C parser and default patch
planner found no errors, conflicting words or duplicate active swap sources.

| Profile | Active / emitted shader swaps | Active patch words |
|---|---:|---:|
| P3R shared files alone | 371 / 382 | 0 |
| P3R root or pinned `262144` | 371 / 382 | 144 |
| Fire Emblem Fortune’s Weave | 188 / 466 | 28 |

- WSL passed 102/102 C11 tests, including rewrite liveness and cache,
  Wave 1, fastload, warming, point folding and DKSH writes. Standalone
  pack policy and config switches passed. The separate legacy Raiders
  ownpack check lacks `cardstore.h` and `ownpack.h` in this tree.
- Windows Python discovery ran 522 tests with 516 passes and six skips.
  The ThreadSanitizer and Linux pthread cases passed under WSL. One zstd
  backport test and three private shader translation tests remain skipped.
- Runtime license coverage passed for 11 archives. Translations, literal
  lookups, 69/69 cave sources, public tree, Git whitespace and text format
  checks passed. Hardware timing, image quality, shader warming, point
  folding and costume memory savings still need device verification.

### Earlier release candidate verification

`build/o2n-game.nso` (3,128,279 bytes) matches the ELF GNU Build ID
`a6fee368cbce270f161a99e3c73a451584d7bcc4` (prefix `a6fee368cbce270f`).
SHA-256 `46ee15493a234921c56dcf482152835c4677549457e9428997c4d5f8bb9f8efb`.
The devkitA64 Docker build used patched uam `6db37bcd13193f45` with
`uam-kind = o2n`. The ELF embeds `0.1.8-r3`. The build log describes the
uncommitted source tree relative to `v0.1.8-r2` at `6039e87`.

Release notes match for `0.1.8-r3` and `v0.1.8-r3`. The release workflow
passes the version without the tag prefix. Runtime license inventory,
translations, 69 cave sources and 98 host C11 tests passed. Python discovery
ran 520 tests with six skips and no failures. Hardware results remain pending.
The previous hardware test build below predates the version bump.

### Hardware test runtime and AO verification

`build/o2n-game.nso` (3,128,278 bytes) matches the ELF GNU Build ID
`c517142530781b494a73492651abcc8d0822aac7` (prefix `c517142530781b49`).
SHA-256 `6c91a7f2bab3f52ed75566d5a471af4c57158eb600a3b547624a77ecdf56e849`.
The devkitA64 Docker build used patched uam `6db37bcd13193f45` with
`uam-kind = o2n`.

Fire Emblem vertical AO `fa399bea470896c7` now preserves green at 1.0.
`ao:3tap` generates `92a58aa55543005b` with three fetches and eight GPRs.
`ao:off` generates `56b5a5b30f54fa58` with zero fetches and four GPRs.
Both compiled with zero local memory. The horizontal pass retains depth.

Runtime map licenses, translations, all 69 cave sources, public tree and
Git whitespace checks passed. Python discovery ran 520 tests with six
skips and no failures. Hardware verification remains pending.

### Shader profile follow-up

Fire Emblem now uses 466 of 512 swaps. Fast IBL uses 64 diffuse and 32
specular samples. Both AO blur passes retain double center weight
and preserve their original green channels. Fast vertical Gaussian filters preserve the full
kernel gain. Persona 3 Reload uses 356 swaps with a four-tap moving
pixel gather and two more G-buffer variants. All ten new destinations
compiled without local memory using the profile caps. Device timing and
visual checks remain pending. Earlier pack counts below predate these edits.

### Round 2 runtime and profile verification · 2026-12-30

`o2n-game.nso` (3,128,044 bytes) matches the ELF GNU Build ID
`1cfacf34a6e38e65413e3b10dd039fe05359ae03` (prefix `1cfacf34`).
SHA-256 `dbeed838bce0262b28e186ac8aadb4e1bad3f44409d8303d56b67259ac24d4f7`.
The NSO postdates all modified files under `src/` and `include/`.

- Elliot physical lifetime compaction preserves live pool boundaries so
  newer neighbors cannot raise a pool's epoch. `cold_opaque_ready()` skips
  stale units, including those detected during warmup. Explicit binds still fail.
- PRAGMATA rolled back five of nine new GPU defaults, retaining bind caching,
  smart target barriers, Z-cull retention and quick mapping. The CPU alias fault
  at dispatch 457978 involved compute key `5318516d206dba46`, already configured
  for three raw windows. Verify the installed shader and table coverage on hardware.
- SD swap now has 16,384 slots and supports direct spill to SD under
  memory pressure. `fast_unpack` has 16 slots and counts fallbacks by reason.
- Submits over 50 ms report per-stage timings. `HW_CPU` telemetry tracks
  render target touches.
- `o2n_shaudit.py` audits shader families and register caps. Fire Emblem
  uses 460 of 512 shader swaps. Persona 3 Reload lists 31 zero-spill
  register caps in `maxregs.txt`.
- Elliot's profile and settings are in sync. The Catmull-Rom translation
  test passes. PRAGMATA retains `tex_bind_convert` with `tiled-uploads.txt`.
- WSL passed 98/98 C11 tests, including `test_cold` and `test_phys_lifetime`.
  Windows Python discovery ran 520 tests with 514 passes and six skips.
  Both en-US and zh-Hans passed with 814 Settings strings and 401 lookup
  sites, plus 760 GUI strings and 637 lookup sites.
- Runtime license checks passed for all 11 linked archives. The devkitA64
  container matched 69/69 cave sources. The WSL public-tree check and
  `git diff --check` passed. Hardware validation remains open.

### Three-track integration · 2026-12-30

NSO build ID `1ba7f639c133094f6db33b060f38fdd43c21f0cf` (3,123,029 bytes).
SHA-256 `0e478c0c088e5a7e6b606ea300ae00134a9c37086d81989dc10edd64b3905740`.

- Fire Emblem now covers the same 134 keys in Ultra and No Shadows.
  The rebuilt fix pack covers 430/430 rules with 397 distinct targets
  and zero spills across 976 entries. Three audited caps yield 40, 48
  and 36 warps respectively without instruction growth.
- Runtime changes include fast loading, NVN shader replay, surface
  handling and reclaim updates. Clean devkitA64 Docker build with
  patched UAM and no warnings or errors. Runtime map licenses passed.
- `o2n_shaudit.py` reports shader families and tests register caps.
  WSL2 GCC 15.2 passed 98/98 strict C11 tests including fastload.
  Windows Python passed 513 with six skips. Caves matched 69/69.
  Translation, public-tree, diff and text-format checks passed.
- Persona 3 Reload covers 353/353 rules with 352 spill-free targets.
  Nine unrelated entries retain their previous local memory usage.
  Desktop TestPatch archives for both games passed layout, CRC,
  manifest and extracted NSO checks. Hardware validation remains open.

### Fire Emblem reclaim recovery · 2026-12-30

NSO build ID `c6d03bc6c26163edd28fba2df6732377de76746d` (3,121,868 bytes).
SHA-256 `9df02dd04460e48e3932555b055651a0e48d9d40d7a3736606cfc8355ddb4ddf`.
Clean devkitA64 Docker build in `app/build/feoom2` with patched UAM,
zero warnings or errors and a matching map in `app/build/game`.

- Fire Emblem hit 0x10801 and white placeholders in three runs on
  `1777ac2b`. Restore 128 KiB SD writes with demand handoffs. Start SD
  spill below 384 MiB and urgent reclaim below 192 MiB.
- Auto thrash uses a 10 s floor and protects restores for 12 s only
  above 192 MiB. Below 128 MiB or on falling, urgent, failed-map or OOM
  passes, bypass both age gates. Limit background physical packing to
  16 ms only at 224 MiB or more. Preserve caller emergency deadlines.
- WSL2 strict C11 passed 98/98. Windows ran 510 tests with six skips
  and no failures. Caves matched 69/69. Map licenses and i18n passed.
  Both Desktop TestPatch ZIPs passed CRC, SHA256SUMS and extracted main
  checks. P3R covers 353/353 swaps at a 960x540 floor and Fire Emblem
  covers 407/407. Both retain 48 MiB GPU own compression.
- Hardware pending. Repeat the failing scene and compare free memory,
  age skips, SD lock time, spill throughput, reclaim passes and own
  memory against the stable run. Check for 0x10801 and white images.

### Phase 3 integration and test packages · 2026-12-30

Previous NSO build ID `1777ac2b3a0dc7876cdf9bb7735bd25868c9f1e7` (3,121,853 bytes).
SHA-256 `c9d13c521f656f95a209cdb77d54e80fdefef99b29b5b781e96cffb2120165ba`.
The clean devkitA64 Docker build used patched UAM in `app/build/phase3clean`.
The map matches `app/build/game/o2n-game.map`. No warnings or errors.

- Both profiles enable `gpu_own_compression = 48`. Persona v262144 keeps
  the 960x540 floor and all three fastload settings. Three new reflect:off
  replacements bring the fix-pack to 402 entries and cover 353/353 swaps
  with the main pack. Fire Emblem v131072 adds seven entries for 952 total
  and covers 407/407 swaps. The shader capped at 56 registers is
  `602fa3076f2807ef`. Both pre-phase backups remain outside the tree.
- WSL2 strict C11 passed 98/98. Windows Python ran 510 tests with six
  skips and no failures. Caves matched 69/69. Map licenses and i18n passed.
- Both Desktop ZIPs ending in `1777ac2b-TestPatch.zip` passed CRC, manifest,
  extracted NSO, GPU settings, swap and compiled shader checks.
- Hardware pending. Check cold and warm launches, fastload fallbacks,
  reflection modes, shadow presets and compression counters on console.

### P3R rewrite and Maxwell compression · 2026-12-30

Previous NSO build ID `264929ad082ce822c5b9448a6459bdd5dcb17b20` (3,119,135 bytes).
SHA-256 `ea8621caf063cd34a08626e4450b43833a1361517fe6765e565ce30b22938483`.
The clean devkitA64 build used patched UAM in `app/build/hwfinal`. Its map
matches `app/build/game/o2n-game.map`. No build warnings or errors.

- Stock comparison passed all 122 Persona v262144 main entries, including
  15 read-only data words, and all 26 Fire Emblem v131072 main entries.
  Only four Persona RHI trim LSE instructions collided with rewriting.
  Validate those sites before cache lookup, mask them through emission
  and restore before hooks and normal patch application. Rules v2 rejects
  stale plans. The active patch digest covers option changes.
- The deko3d 0.5.0 format table yields 50 mapped renderable formats with
  special compressed kinds. Color R16F falls back to generic. Load/store
  is a separate capability check. Keep storage images excluded because
  later image registration is possible. A 64 KiB page has one kind per
  IOVA mapping. Only exact dedicated deko3d image blocks qualify, including
  private ranges with tracked users and no other texture or buffer users.
- C11 passed 98/98, Python ran 508 with six skips and no failures, caves
  matched 69/69, and i18n and map license checks passed. Desktop test ZIPs
  use suffix `264929ad-TestPatch.zip`. CRC, manifests, extracted runtime,
  INIs and all 350 Persona and 400 Fire Emblem swaps passed verification.
- Hardware pending. Check Persona cold and warm launches with RHI trim on
  and after toggling it. Capture per-format HwCompression lines in both
  games and check rendering and storage-image behavior. The previous
  aggregate counters cannot identify individual rejected allocations.

### Phase 2 combined audit and test packages · 2026-12-30

The previous runtime was `a14d15420386c66d` (3,117,750 bytes). SHA-256 is
`7e069d4d5bdf27e46c5d9d134da8fb945fb7dda630f9ae1dc85b0474dd1ff28c`.
A clean devkitA64 Docker build used patched UAM in `app/build/audit2`.
The map copied to `app/build/game/o2n-game.map` matches byte for byte.

- Both profiles enable compression, Z-cull retention, early cuts and
  barrier elision. The early cut uses the 96-draw threshold on leaving a
  multi-target pass. Skipped unseen draws now leave both counters unchanged.
  Barrier reuse requires adjacent compatible waits and covered flags.
- The two-pass, split and unseen replay paths now have matching profile
  serialization, explicit blur opt-out and duplicate-source checks.
  The shader builder supports declarative recipes and stock overrides.
  Keep the companion reclaim, cold raw spill, card feedback and urgent
  memory paths together. The low-firmware audio changes remain intact.
- Persona 3 Reload v262144 keeps the 960x540 floor, deferred tiled data,
  resolution and bloom caves, optional rendering and CPU patches, and
  material, contact, reflection and post-processing replacements.
  Active patches cannot occupy either loading hook or the format helper.
  The AES hook uses a fixed 32-byte key. The stock zlib branch ignores
  incoming w5 and uses w6 for window bits. Only zero flags accelerate.
  Other requests retain the original trampoline. Keep the format helper
  and eight boot-allocated decompression slots.
- Fire Emblem v131072 enables GPU block reuse and adds the no-shadow
  deferred lighting replacement plus two updated stock overrides.
  Original fix packs were backed up before merging. Persona compiled
  ten modules (390 to 399 entries), Fire Emblem three (944 to 945).
  Strict swap checks passed 350/350 and 400/400 respectively.
- Desktop test ZIPs use suffix `a14d1542-TestPatch.zip`. The 27 Persona
  and 11 Fire Emblem members follow the prior layouts, including the
  runtime-only NSP, Settings, cheats, overlay and network pack. Persona
  also carries the update INI, DLC markers and update overlay. Both ZIPs
  passed CRC, manifest hashes, INI checks and fix-pack module readback.
  Each extracted ExeFS contains the matching NSO and a nonempty NPDM.
- Verification passed with zero build warnings or errors, runtime map
  license coverage, WSL GCC C11 98/98, Windows Python 508 run (502 passed,
  six skipped), caves 69/69, i18n, Python AST, Bash syntax, diff, text
  format and public-tree checks. The earlier session also passed translator
  self-tests and emulated AES checks against two NIST blocks.
- No Switch deployment or measurements yet. Test loading, graphics,
  cut and barrier counters, frame timing and low-firmware audio on hardware.

### Previous combined runtime

The combined Route A/B/C + T0/T1 Base + T0/T1 P3R runtime is
`960dbb2626bdf596` (3,087,412 bytes). Its SHA-256 is
`4ae41f3f3c02b5fdf8fed0f9cf3e4978f2c6007e7c70d7d8d77bda94a5e7a895`.

- Both profiles enable `gpu_compression` for eligible GPU-only render
  targets and `gpu_zcull_keep` to reuse unchanged depth bindings. Only
  Persona 3 Reload defers tiled texture conversion with `tiled_data = use`.
  Fire Emblem retains the `init` default and `gpu_block_reuse = on`.
  The SD transfer tool writes all three new settings when specified.
- Persona 3 Reload v262144 enables `joy_dual` for detached Joy-Con pairs,
  `targets_floor` for a 720p scene allocation floor at 720p output and
  `bloom_kernel` to reuse the default FFT bloom texture. The dynamic
  rendering floor remains 960x540. Check controller input, memory use
  and bloom on hardware.

- NVN replay tracks lifecycle changes, checks copy ranges and records GPU
  phase timings. Fire Emblem reuses compatible GPU blocks across scene
  transitions and drains them under pressure.
- Fire Emblem uses `d590ecb810430d29` for the optional `spcf:noshadow`
  deferred pass. Persona 3 Reload adds material, reflection, contact
  shadow and post-processing shader replacements and register caps.
- Reclaim limits raw SD writes by age and time budget, yields to demand
  reads and adjusts work under pressure. The low-firmware audio device
  compatibility changes and their test remain intact.

The clean devkitA64 Docker build used patched UAM with zero warnings or
errors. The runtime license map, all 96 strict C11 tests, translator
self-tests, 69 cave checks, translations, public tree, diff and file
format checks passed. Windows Python discovery ran 492 tests with six
skips and no failures. Regenerate the shader packs and game INIs before
testing both games on Switch. The earlier desktop patches below still
refer to the boot test build.

### Previous boot test and release notes

The boot test build `0a1512ee0f6e7e38` skips the 2D pitch probe. Both
pitch paths use CE. The launcher flushes the SD log before and after
`appletExit`, after the appletOE probe and `smExit`, and before starting
the game thread. The watchdog records SP and X0–X3 with PC and LR.

The clean runtime build and six strict C11 tests passed. Python discovery
ran 492 tests with six skips. Both desktop test patches contain the exact
rebuilt NSO. Test both games on Switch and check the last boot checkpoint
if either stalls.

- NVN replay validates eight-byte interned vertex attribute and stream
  records against the state table. Atomic per-slot lifecycle state removes
  the texture teardown lock contention, tiled raw swaps run outside the
  raw lock, and busy native images are retired later. Replay reuses GPU
  spans and descriptor hints, deduplicates vertex state, reduces binding
  work and caches fault journal lookups. Frame generation reports signed
  net memory changes.
- Runtime-only NSPs stage `control/ounce2nx/version` in the Control NCA.
  The Settings reader preserves legacy values for diagnostics, draw
  timing, log level and video capture when the extended settings file
  omits them. ZRAM gives warm regions and fast refaults more time before
  eviction and bypasses the backoff under urgent pressure.
- Persona 3 Reload uses `dynamic_floor = 960x540`. The profile disables
  sparse GPU cold pools and late texture mapping. The default shadow
  caster threshold is `scull:006`, with optional `scull:008` and
  `shadow:512`. The optional CSM command and three culling hooks matched
  the verified NSO segments. The 614 MHz tuning includes 11 deterministic
  shader swaps and spill-free register caps.
- Fire Emblem: Fortune's Weave defaults to `spcf:ultra`. Optimized
  `spcf:perf2` and the 111-variant `spcf:noshadow` tier are optional.
  Patched UAM `cc640003d93cd62e` verified zero scratch across the 127
  changed pack entries. Regenerate both games' shader packs and game INIs
  for the release build.

Full Python discovery ran 492 tests with no failures and six skips.
Translation, release-note, public-tree and diff checks passed. All 67
cave INIs matched Clang AArch64 assembly.

Rebuild the Switch runtime and Settings NRO together, retest texture
teardown, shader output and frame pacing on Switch, then build the desktop
patch ZIPs. The coordinator handles the release commit, tag and push.

## Earlier integration notes · 2026-12-29

D14 Option 1 restores only the named-port and process-memory query
buffers to the lazy SVC table, with transient backing and in-flight
protection. The named-port diagnostic copy avoids the extra lazy pin.
D35 Option B restricts Remove all and individual removal plans to the
game's runtime folder, preserves installer NSPs and partial copies, and
keeps both Settings translation catalogs. The AArch64 gate object,
Settings C++ syntax, strict UCRT64 config_ext, gate_affinity, reclaim
and reclaim_sched tests, and translation checks passed. All eight card
publication tests passed with ordinary workspace temporary directories;
the requested direct invocation fails on Windows temporary-directory
permissions. MSYS2 signal-pipe permissions still block make check-public.
No Git staging or commits were performed.

D05-C and D06-C separate the GPU cold opt-in from fine-grained GPU backing
protection. Ordinary heap compression can take unheld CPU-side pool chunks
when the alias view is active and `zram_pools` is enabled. The lazy heap
default is direct. Pokopia and Bananza explicitly request aliases, and
Bananza explicitly enables `zram_pools`. The 64 KiB menu-memory loan still
requests an alias view. GPU cold candidates and sparse eviction require
`gpu_cold = on`. D14 and D35 are still awaiting decisions.

All five targeted UCRT64 C11 tests, the GPU cold pool and wave3b memory
tests, nine runtime wiring tests, AArch64 runtime syntax checks and the
portable public scan passed. The full `make check-public` target remains
blocked by MSYS2 signal-pipe permissions. Hardware verification and a
full Switch build remain pending. No Git staging or commit was performed.

The merge of upstream `78c3e25` into fork `85a7db2` has working-tree
fixes for TLS diagnostics, replay-keep modes, portable reclaim types, the
rewrite plan cache and GPU queue configuration. The cached site header is
version 2 (204 bytes). Wave 2 uses `stubs-5` for save-free LSE and tick
stubs. Both `gpu_shader_warm` and `gpu_point_fold` default to off and
still need hardware verification. CAS spin budgets now
use each live opcode. Queue defaults remain 32768 entries, x8 initial
command memory and adaptive spilling, with explicit profile overrides.
The public title patch builder excludes local.ini at every profile lookup.
It emits eight versioned patch INIs. Six legacy profiles without a known
`game_version` are skipped until their own version names are recorded.
The new Settings update, title and keys pages use both translation catalogs.

All six requested UCRT64 C11 tests passed, as did the rewrite plan, rewrite
cache, parallel rewrite and NVN P1/P2 tests. The Settings C++ syntax checks,
AArch64 Clang syntax checks with the local Switch SDK headers, eight runtime
wiring tests, translation checks, Python AST checks and diff checks passed.
The full devkitA64 Docker build and public-tree make target are blocked by
Docker and MSYS2 permissions. Full Python discovery still has widespread
Windows temporary-file permission failures and the existing RomFS record
and stale uam source-ID failures. No files have been staged or committed
by this session; pre-existing unmerged index entries remain.

The approved D01-A, D02-A and D36-C changes point Settings updates to the
fork releases, compare numeric fork revisions after the base version,
and use the translated update status directly. On macOS the Python
backend reuses the legacy work directory if the new default is absent,
with explicit work paths taking precedence. The UCRT64 C11 update test,
Settings C++ syntax check, translation check and five focused Python
tests passed. MSYS2 still cannot create its signal pipe for the public
tree check. The live Settings download and macOS behavior await testing
on their respective platforms.

## Resume here · 2026-12-28

The working tree includes uncommitted changes on `main` at `93d1a9a`.
The IDs below are runtime build IDs, not Git commits. Preserve the local
changes and private build directories. No new device transfer is pending
in the background.

The desktop asset controls allow audit and slimming during shader builds.
NUP extraction blocks both, and console card work blocks auto-slim.

### Hardware observations for 119a2523569b504a

All four full diagnostic logs confirm this runtime build. None contains
a final report. Frame intervals and supervisor CPU times below are from
the last complete pacing window in each log. Slot and slab counts are
from the last periodic memory census.

| Game | Run minimum free | Mean interval (frames) | Supervisor CPU | SD slots | Physical ZRAM slabs |
| --- | ---: | --- | ---: | --- | ---: |
| Elliot | 6 MiB at 3223 | 34.6 ms (2612–3189) | 5.9 ms/frame | 3629/12288 | 69 MiB |
| Raiders | 31 MiB at 1598 | 43.1 ms (1187–1650) | 18.4 ms/frame | 2447/12288 | 130 MiB |
| Fire Emblem | 66 MiB at 2224 | 53.9 ms (2226–2598) | 5.1 ms/frame | 1625/8192 | 17 MiB |
| P3R | 173 MiB at 3052 | 38.5 ms (2736–3256) | 2.5 ms/frame | 1034/8192 | 27 MiB |

- Raiders stalled at frame 1802 inside reclaim batches. The supervisor
  completed no round for 15 seconds and the watchdog ended the process.
  All five GPU channels reported no error. Several logged event waits
  already had matching values. Inspect pause/reclaim synchronization
  and supervisor progress. Physical ZRAM saved 652 MiB net, and sparse
  pools reclaimed 247 MiB net. The 768 MiB card has spare slots; the
  physical slabs are separate from the 64 MiB ordinary lazy store.
  Keep the 512 MiB spill threshold, 768 MiB urgent threshold and heap
  spill. The profile now uses `gpu_target_barrier = smart`. The old
  mode inserted 39.6 barriers per frame in 464 frames. Replay uses
  whole-image ranges and flushes on overlap, unresolved or bindless
  reads, transfers, compute and synchronization. No Raiders-specific
  exception was found. Retest ink, integer block views, reflections,
  capture passes and pacing on hardware before accepting the change.
- Elliot fell to 6 MiB during map loading. Pool restores failed against
  the 16 MiB fault reserve, white placeholders appeared, and queue 1
  faulted on a texture read at `0xd0000`, followed by `svcBreak`.
  Pressure retries recovered only 2 of 2964 attempts; identify the
  failed resource from the matching GPU capture and allocation epochs.
  The run saved 485 MiB net in physical ZRAM. The profile now uses
  `memory_pack_burst = auto` to moderate sustained low-memory packing
  after refaults, retaining full bursts on failed maps and rapid drops.
  Keep the 768 MiB card, 512 MiB spill and urgent thresholds, 30-second
  OOM wait and full textures. Ordinary lazy-heap spill is omitted;
  its store was unused in this run. Retest the same loading route.
- Fire Emblem used smart barriers (14.8 saved per frame). Its 99 cold
  eligibility snapshots produced zero candidates and zero compression.
  All 99 were blocked by texture and descriptor references and mapping
  or alias state. The profile now disables `gpu_cold` as well as the
  already disabled sparse cold pools and late textures. Verify purple
  texture regression, memory headroom and supervisor time. It retained
  a 512 MiB log swap and 384 MiB spill and urgent thresholds.
- P3R saved 61.2 smart barriers per frame. It had the largest memory
  runway and the lowest supervisor cost of these runs. Keep its profile
  and retest pool 10's allocation-epoch rejection and missing vertex
  buffer attributes. Its run reached at least frame 3454.
- All four independent SD demand readers failed to open (`active=0`,
  `rc=0xe02`), so the session implementation needs hardware repair and
  latency retesting. Physical demand read P95 buckets were at most 64 ms
  for Elliot and Raiders, 128 ms for Fire Emblem and 32 ms for P3R.
  Preserve demand priority and dirty-slot flushes on the fallback path.
- Hot guard, 50/100/250 ms reclaim velocity sampling and the `winrel`
  `seq_cst` pin veto are implemented. The logs show active hot guard
  counters and zero retired windows. Elliot, Fire Emblem and P3R reached
  the 8192-entry physical ownership peak with no missed entries. Check
  reclaim prediction's net yield and grouped/stale samples on the same
  routes. All 12 Elliot UE5 options and zh-Hans catalog entries are in
  place; the expanded settings ABI requires matching runtime and NRO.
  The profile rollout above needs new generated INIs and hardware tests.
- All four public profiles parsed and generated `game.ini` in memory,
  and the three profile option tests passed. The assigned files passed
  UTF-8/LF, whitespace, public content and `git diff --check` checks.
  Full Python discovery ran 455 tests (2 failures, 577 errors, 3 skips),
  with widespread Windows temporary-file access failures and runtime
  changes still in progress. MSYS2 signal-pipe creation blocked
  `make check-public`; the escalation request failed. Rerun both in
  the unrestricted build environment.

### Elliot map re-entry on build `6ac14a28689a5af4`

- Both captures used fourth_core on. One registered a white placeholder
  after pool 710 failed backing. The other rejected pool 34 on epoch and
  later skipped at least 256 invalid-buffer draws. The largest failed pool
  does not identify the source of a bad offset.
- Range compaction now preserves the highest constituent allocation serial.
  Busy reclaim attempts no longer spend the whole-pool scan allowance.
  Host tests cover compaction, actual remaps and raw slot reuse during I/O.
- Device verification pending. Repeat map re-entry with unchanged settings,
  then change only fourth_core to service. Check pool failures, placeholders,
  invalid buffers and geometry separately. The spikes remain unexplained.

### NVN follow-up to build `094922c86e4f61b4`

- Verify Raiders BC4 and BC5 integer targets through the one-block tail.
  The alias keeps the source mip chain and checks every footprint up to
  the selected level. A mismatch in odd dimensions still rejects the view.
- Deferred GPU runs now split at whole 64 KiB pages within a single kernel
  region. A page spanning two regions waits for a uniform mapping. Check
  pool 5631 for delayed texture use. Stale units stop warming until pool
  retirement. Fire Emblem pool 495 had a 48 KiB tail and no full pages.
- P3R pool 10 failed the logical allocation check before the RAM check.
  Whole-address diagnostics distinguish incomplete coverage from newer
  allocations and suppress repeated failures across callers. A partial
  GPU mapping alone cannot establish logical ownership.
- Host tests and AArch64 syntax checks passed. Device verification pending.

### Elliot boot failure on build `094922c86e4f61b4`

- The suffix patch area missed six unconditional foliage returns even
  with Half selected. All 18 code branches and all 15 possible entry
  patches reach the prefix. Boot now checks aligned free space and both
  branch directions after hooks and active patch selection. The log
  identifies the selected area.
- Rebuild the game runtime and verify that the cave lands in area 0 on
  hardware. The existing game.ini works with this fix. Host replay of the
  generated INI reproduced the original failure and verified all 18
  destinations with the logged choices and the profile defaults.
  UCRT64 layout, patch, partitioned rewrite and cache tests passed, as
  did AArch64 syntax. Docker's Linux engine was unavailable. MSYS2
  signal-pipe creation blocked `make check-public`.

### Elliot graphics options and Settings capacity

- Rebuild the runtime and Settings together. Both now accept 96 options,
  and the shared configuration structures changed size. Regenerate the
  Elliot game.ini for the new choices. Older builds accept only 48.
- The profile declares 77 choices and 77 notes in 31 groups. The 12 new
  controls in patch 17 default to game behavior. Effects and Draw distance
  retain their original sites. Settings now exposes the scene upscaler
  even when the game manages its own render size.
- Local verification matched all 214 stock words against the 1.1.0 main
  and decoded all 28 new replacements. The default plan has 140 writes.
  Every shared site belongs to distinct choices of one group. The host
  Settings model and both catalogs cover all 79 visible choices, including
  Default and None. Six UCRT64 C11 tests and the option tests passed.
- MSYS2 signal pipes and Python temporary directory permissions blocked
  the normal public scan and full discovery run. The portable scan passed.
  Check visuals and frame pacing on hardware, especially fog, lighting,
  particle density and TAA. No device update was performed.

### Persona and Fire Emblem memory profile rollout

The earlier local runtime NSO had build ID `1bc34dc2917e11a0`. Both profiles
then enabled cold sparse pools, late textures, quick GPU maps and compact
shader memory. Keep the default 128 MiB map headroom, 32 MiB lazy heap
store, and pack-selected queue scratch. Urgent reclaim and SD spill
start below 384 MiB, with 512 MiB log swap, verified ordinary heap spill
and a five-second OOM wait. Burst mode stays `auto`.

The configured main and fix packs were inspected module by module.
Persona's 32,253 main modules and 365 fix modules need at most 0x600
bytes of graphics scratch per warp (compute maximum 0x6a00). Fire
Emblem's 16,891 main modules and 821 fix modules need zero graphics
scratch (compute maximum 0x800). Both select the 0x2000-byte graphics
budget automatically. Persona's recent logs show a 6 MiB lazy heap,
so ordinary heap compression and heap spill remain dormant until the
heap reaches 64 MiB. Physical ZRAM and spill remain available.

Both generated INIs preserve all other lines and pass the runtime C
parser. UCRT64 `test_config_ext`, byte checks and `git diff --check`
passed. MSYS2 signal-pipe creation was denied and the escalation request
failed. The portable public scan found no violations in 1748 readable
files. Verify Tartarus transitions and Fire Emblem hub and battle loads
with the new runtime
and INIs, including cold and late pool admissions, remaps, GPU timeouts,
SD read latency, compression refaults and frame pacing. Hardware results
for these profile changes are pending.

### Raiders steady-gameplay reclaim after c50817c145071585

- At 720p the supervisor used 12.0 ms per frame while 282–347 MiB was
  free. Lazy heap compression and regular prescans still ran with burst
  plan `none`. Auto mode now spaces watch-tier lazy discovery by 50 ms
  and gives each regular prescan a low-priority time slice. Pressure
  requests and pending cleanup can run between discovery slices.
- Cold and late demand shared a 250 ms fixed retry. Repeated bad-input
  failures now back off per pool to 32 s. Duplicate idle attempts skip
  failed pools. Diagnostics distinguish backing and mapping failures.
- UCRT64 cold, reclaim scheduler, reclaim and wave3b memory tests passed.
  AArch64 syntax passed with the cached SDK headers. Rebuild and repeat
  the 720p scene to measure CPU time, pacing and the new failure details.

### Raiders lending after ef7172c9091c98c4 · rebuild pending

- Hardware lent 208128 KiB and loaded `dyn_ctl`. Pool 61 started at
  heap +0x5b37a000, so its last 0x11f000 bytes fell outside the loan.
  Pool 60 used the same flags successfully. NVN now drops optional padding
  at loan boundaries and diagnoses a required block crossing one.
- After pool 313 the SDK exhausted 64 stack mapping attempts for
  `EffectResLoadingThread` (128 KiB). The break precedes audio startup.
  The 152 MiB loan is the likely conflict. The source was absent from
  the log. Check the new `MapMemory: source` diagnostic on failure.
- Deploy the regenerated v65536 INI with the rebuilt runtime. Six whole
  GPU pools (2, 40, 60, 61, 317, 320) request 209492 KiB. The last two
  replace the broad loan and match three earlier boots. Verify their
  offsets again with the current patches. Check pool 61's full block,
  audio startup, first present, HOME, keyboard and helper exit.
- UCRT64 lend, reclaim, dynctl, config_ext and nvn_range passed, as did
  AArch64 Clang syntax, INI comparison outside the loans, byte checks
  and `git diff --check`. MSYS2 signal pipe denied. Portable public checks
  covered 1748 readable files. Rerun `make check-public` outside the
  sandbox, then Docker build, license map and device checks.

### Initial Raiders lending and dynamic resolution port

- Ported `menu_memory` and `dyn_ctl` from bl3ff0 revision `e9b0f9b4`.
  Rebuild the runtime and NPDM together. The four new SVCs require a
  new installation. The 24 MiB system reservation and `vi:u` remain.
- Check alias fault and reclaim probes and ZRAM restores.
  Keep Elliot on direct physical mappings. Its lazy heap had no mapped
  chunks and transfer memory cannot occupy the physical alias region.
- Check `NVN: dyn_ctl` steps in menus, demos and gameplay. Generated
  Raiders INI has 46 patch sites and 8 probes with no collisions. Elliot
  still has 178 patches. No protected settings changed.
- Eleven UCRT64 C11 programs and AArch64 Clang checks passed. Rerun
  Python discovery and `make check-public` outside the Windows sandbox.
  Python with build-local fixtures reported 456 tests, 7 failures, 15
  errors and 4 skips. MSYS2 could not create its signal pipe.
  Docker build, license map, hardware validation and transfer remain open.

### Raiders and Elliot after 4bcd55a76d7e3cb6

- Raiders v65536 adds four frame-rate patches and menu/demo dynamic
  resolution, bringing the generated INI to 50 distinct patch addresses.
  Compression now batches for 4 ms normally and 8 ms on urgent or OOM
  tiers, full bursts and hurried bands. All six targeted UCRT64 tests
  passed. Rebuild and check pause timing on hardware.
- Raiders v65536 now uses bl3ff0's `90-large-targets.ini`. It replaces
  `90-collection-pictures.ini` with the same six words plus ten for layer
  capture and customization. Both Raiders settings files are unchanged.
  Local INI generation emitted all 16 once, and 178 for Elliot.
- Elliot logged 481 pool rejections before layout (zero layout rejects).
  All 479 logged `0xa1` allocations fit the physical arena. 471 published
  whole blocks and eight failed backing. Pools 636–639 explicitly logged
  GetBufferAddress failures. 636 was depth and 637 was a colour target.
- Published pitch addresses stay resident. Eligible generic colour images
  can defer a separate mapping of the same whole block. Transient failures
  can defer sampled assets without a published address. Check `cold pools:`
  and `deferred 0xa1:` after rebuilding. Borrow and retry are subsets of
  late admissions. Check target binds and restore failures on hardware.
- Ten UCRT64 tests, mocked mapping lifetime, AArch64 syntax and both INIs
  passed. Rerun `make check-public` outside the sandbox (MSYS2 signal pipe
  denied). Portable checks covered readable files only. No build or push.

| Build | Role | Last confirmed state |
| --- | --- | --- |
| `c101845c45dc0804` | Sparse texture trial | Both titles failed the GPU give-back probe. Raiders ran out of memory. Elliot reported a texture-unit read fault at `0x93000`. |
| [855ed7e26db922a9](#hardware-observations-for-855ed7e26db922a9) | Shared tails and MAP adaptive stop | Raiders ran out of memory. Elliot closed after a GPU write fault. |
| [2d9aa63dc868f5dd](#local-nvdrv-candidate-2d9aa63dc868f5dd) | Isolated nvdrv refresh change | Built locally only. The earlier runs do not exercise this change. |
| [dfddd375e88834f3](#local-memory-cleanup-dfddd375e88834f3) | Cleanup including nvdrv refresh | Local control, not deployed. |
| [b007e37246dbf847](#local-elliot-candidate-b007e37246dbf847) | Cleanup plus replay diagnostics, packaged with four Elliot overrides | Local NSP only. No confirmation of installation, patch hits or visual correctness. |
| `b8daf61e878858c8` | GPU give-back passed on both titles | Raiders reached frame 2240 and 311 shaders before OOM. Elliot admitted no deferred textures. |

## Hardware observations for 0aec9271ace97ae9

Raiders reached frame 2922 with 54 MiB free. Cold reclaim reached
246 MiB net and ZRAM saved 597 MiB. Physical ownership missed and
grouped zero ranges. The late failure count included demand retries
during cooldown. It cannot measure idle probes. The longest read that
started behind a write took 172372 us.

Elliot failed whole-pool restores (0x10801), including 0xa1 pool 632.
The last census had zero cold and late admissions. Queue 1 reported a
texture-unit read at zero at record 2879467. The subsequent descriptor
scan found zero empty or zero-address TICs. Record 2879317 (indirect
compute, `0b8b11f58f5f2cd4`) had a sampled row 1 base of 0x30000 for
64 KiB. This is a store target. Neither it nor the last draw identifies
the faulting read. Collect the matching `gpu-fault.bin` on recurrence.

### Pending hardware retest

- Raiders now requests 768 MiB (12288 slots). Keep the 16 MiB fault
  reserve. Idle probes back off 250 ms under pressure. Only failed
  fills count. Blocking RomFS and shader reads share the writer's
  100 ms normal or 20 ms urgent budget per transaction.
- Elliot adds five digest-checked compute guards to the prior four.
  For Elliot only, set `O2N_WRAPPER_SHADER_FIX` to the absolute path of
  `build/verify-0aec9-897531/shaders.fix.pack` (84272 bytes) when
  packaging the wrapper. Rebuild the overrides if the base pack changes.
  Check SD precedence, actual patch hits, missing output and the
  indirect replay UBO notes. Guards omit unsafe work and cannot
  recover backing. The exact GPU instruction remains unconfirmed.
- All ten requested UCRT64 tests and `cardq` passed. Mocked cooldown
  checks passed. All nine modules compiled with matching base bindings
  and 0x800 scratch per warp. AArch64 syntax checks and eight focused
  Python tests passed. With inherited temporary directory permissions,
  Python discovery ran 456 tests (7 failures, 15 errors, 10 skips).
  Windows denied child process or file access in the remaining checks.
  Rerun discovery and `make check-public` outside the sandbox, rebuild
  the runtime and check its license map before packaging both titles.

## Sparse textures after b8daf61e878858c8

Raiders reported 749 MiB of textures and 126 MiB GPU-mapped. The
difference can include unbacked pages. Only 1451 chunks packed for 50 MiB
net, with 2332 prescan yields and 7383/8192 card slots occupied. Late
counts were 1110 idle, zero demand and 497 failures. Both titles peaked
at 4096 physical ranges. Elliot missed 33 and had 519 unknown samples.

Changes tested in `0aec9271ace97ae9`. A separate bitmap cursor prioritizes whole
unmapped chunks under pressure. The paused save rechecks ownership,
pins and writes. Idle warm-up requires normal pressure and at least
512 MiB free, also respecting the configured urgent threshold. Generic
sampled assets in `0xa1` pools qualify only for non-renderable formats.
Check admissions, partial tails, mixed pools and restore faults. Compare
8192-slot ownership counters and Raiders' 24 KiB scratch cap against
the 16896-byte graphics peak and two skipped draws.

P3R Floor 72 on r1 reported a PE read at `0x100000`. The unfinished
queue window contains 22 vertex bindings on that page after failed
10 MiB pool address queries. Record 238131789 binds slot 1 at
`0x100500` before an indexed draw using that slot. Current replay rejects
these unmapped offsets and skips dependent draws. The final quad does
not identify the faulting command. Verify the route on hardware.

The service uses a stable sparse GPU address
per pool for copied descriptors. Cold physical chunks go through the
existing paused ZRAM save and the gate restore path. The 16 MiB fault
reserve and 512 MiB card setting are unchanged.

Compare texture refusals at 4608 KiB with pool refusals
at 3072 KiB and the service stop at 1024 KiB. The 600-present window
census reports idle mapped bytes separately from reclaimed bytes. The
arena line includes the held reserve. All 12 requested UCRT64 C11 tests
and AArch64 Clang syntax checks for reclaim and NVN passed.
MSYS2 could not start in the sandbox, so rerun `make check-public` on
the build host.

Next, build with patched uam and check the runtime map. Compare the same
route with both switches off and on. Look for `NVN: cold pools` packed
chunks and net MiB alongside `NVN: late textures` demand and idle counts.
Check remaps, partial tails, copied views, image writes, queue timeouts
and teardown under card pressure. No device result or new package yet.

## Local Elliot candidate b007e37246dbf847

Built after the memory cleanup in `build/simplify-Hv4FIHlQ/diagnostic/`.
The local `titles/` NSP is 3215576 bytes. The build had no warnings,
matching ELF/NSO IDs and a clean runtime link inventory. Verified three
payload digests, original icon, runtime and embedded 24464-byte shader
patch. No test execution, upload or hardware verification.

Local artifact fingerprints (SHA-256):

- NSP: `4daf9b02767e2c6f489634dcbcb9b52bf3708b89b7d410f869ec355831fbde1c`
- Embedded patch: `077377579b6114b105ea1ed220e16092be4305ba04ac1809f522104e3f71ea69`

The two original overrides are unchanged. Both newly guarded DKSH inputs
match their local base pack entries. All four retain bindings and 0x800
scratch per warp. The new tables start at bank 3 word zero. Row 0 holds
the destination, row 1 the source, and the longer table has a second
source at row 2. The typed NVN checks validate the enclosing uniform
buffer. The shader guard now returns before any access if a nonempty
row points below the observed GPU VA floor. This can omit output. It
cannot restore backing or validate higher stale addresses.

For the next same-route run keep full textures and the current SD settings.
Confirm the new build, patch hits and no older SD override. Preserve
`last.log`, `last-summary.txt`, all four freeze files, and the matching
`gpu-fault.bin` before relaunch. Check pool failure serials and epochs,
`replay UBO` lines, the first incomplete checkpoint, and visible artifacts.
The diagnostic samples small CPU-readable whole-pool tables at direct
compute replay after a failed address lookup, with up to four notes per
loaded override. Its pool serial identifies the table, not the target.
A missing note cannot rule out a GPU-side change. The old flight recorder
for record 2890205 showed a reused 48-byte binding at a different address
from the 32-byte journal binding. Use the journal for dispatch identity.

## Local memory cleanup dfddd375e88834f3

Built in `build/simplify-Hv4FIHlQ/candidate/` with the nvdrv changes below.
No transfer or hardware run. Patched-uam Switch build completed without
compiler warnings. ELF and NSO IDs match, and the runtime link inventory
passed. Only build and static checks were requested. No tests were added
or run. Existing pack-policy expectations now use blob reads and zero
readahead. All 12 public profiles omit the four deprecated flags.

Nine unused compression entry points and their private state are gone.
The fault path still recognizes reserved record values. The ELF retains
fault, forget, publish, sweep and assembly probe functions. Pack-only scans
share a 4 ms budget. Early scans alone lower priority in that pair. The
full pass keeps separate service deadlines, SD slices, preemption and MAP
stopping rules. Compare the policy sample with the fresh post-compaction
sample before interpreting a change in the selected plan.

## Local nvdrv candidate 2d9aa63dc868f5dd

December 27, 2026. Built in `build/lzram-7_v3jht_/nvroom/`, not sent.
Both GPU mapping wrappers now refresh the driver headroom sample on age
or bursts. Handle creation still queries directly. The normal limits are
16 ms or 64 admitted attempts, reduced to 2 ms or eight below 6 MiB and
one attempt within 64 KiB of the relevant floor. A failed refresh defers
optional probes for 2 ms and rejects discretionary work. The command ring
keeps its separate floor. Observe cache probes, bursts, query failures,
queue progress and missing draws before adopting these tuning values.
The previous two logs never sampled the driver below 6 MiB. The earlier
USB fatal report implicates a different system service.

The patched-uam build had no compiler warnings, matching ELF/NSO IDs
and a clean link inventory. Linux nvroom passed ASan/UBSan and all four
wiring and policy tests. Windows Python ran 449 tests with four skips.
See the [scope review](docs/memory-comparison.md) for the three active
memory workstreams, dormant alias paths and host/runtime setting mismatch.
This candidate predates removal of the legacy paths and settings.

## Candidate 855ed7e26db922a9

December 27, 2026. DBI accepted Raiders (3689176 bytes) and Elliot
(3214040 bytes) in a single session, three seconds apart. All six payloads,
16 Raiders icons, the Elliot icon and its two-shader patch were verified
locally. No SD configuration changes or transfer readback. A later read-only session
confirmed both launches and matching freeze reports. The isolated
patched-uam build in `build/lzram-7_v3jht_/candidate/` passed the runtime
link inventory without compiler warnings. The ELF and NSO IDs match.
Linux C11 passed 88/88. The shared store passed ASan and UBSan with both
capacities, eight concurrent releases, real LZ4 round trips and simulated
map/unmap failures. Reclaim passed UBSan. All 47 cave sources matched.
Windows Python discovery ran 449 tests, four skipped and no failures.
The updated importer parsed both prior hardware logs without synthesizing
any shared-tail or adaptive counters.

- The ordinary direct heap shares compressed tails in 512-byte units
  inside the existing store bitmap. One map covers the prefix and a new
  tail page. Reusing a tail maps only the prefix. GPU-tagged copies and
  alias squeeze keep private pages. A separate fault input buffer lets
  restore and supervisor verification run independently. Initialization
  falls back to private pages if the auxiliary allocation fails.
- SD staging gathers both pieces under BUSY. A successful spill returns
  only the private run immediately. Supervisor ticks credit empty shared
  pages after unmap and deduct outstanding rollback costs. Quarantined
  pages keep their occupancy bits and charge. The last 64 pages stay
  outside both allocators for the direct restore slots.
- MAP pressure can stop after 16 MiB net since the last new wait. Repeat
  adaptive passes within two seconds increase the target to 32 then 64 MiB.
  GPU pressure, forecasts, rapid drops and service passes retain the prior
  policy. Check `RAM shared tails` and `memory reclaim: oom adaptive` in the
  [hardware comparison](docs/hardware-regression.md). Neither feature
  changes the shader guards.

### Hardware observations for 855ed7e26db922a9

Both runs reached 0 MiB free. Neither is a clean performance baseline.
Private capture directory `build/run855-th1mkw7n/`. No settings changed.

| Metric | Raiders | Elliot |
| --- | --- | --- |
| Presents | 2042 on window close | at least 1833 in the freeze report |
| Swap slots (512 MiB) | 7154/8192 | 2949/8192 |
| Physical ZRAM net | 328 MiB | 370 MiB |
| Physical failed stores / slab SVC errors | 241 / 0 | 245 / 0 |
| Ordinary store mapping failures | 662 | ordinary heap inactive |
| GPU pool remap failures / distinct pools | 8 / 8 | 27 / 20 |
| MAP adaptive passes / spare stops | 963 / 0 | 87 / 1 at 16 MiB |
| Adaptive targets (16 / 32 / 64 MiB) | 7 / 6 / 950 | 8 / 6 / 73 |
| Ownership peak / missed | 4096 / 0 | 4096 / 126 |
| Stale / unknown ownership samples | 0 / 0 | 265 / 4136 |
| SD I/O errors / flush errors | 0 / 0 | 0 / 0 |

Raiders exhausted remap retries on a reclaimed physical chunk at
`main+0x3506d6c` with zero physical KiB free. A separate lazy map also
failed. Emergency heap publication reached 750/750 with no full denials.
The 64 MiB heap ended with 842 live tails on 590 pages. Avoided last-page
rounding was 1008 KiB then and at most 5344 KiB in the samples, before
metadata. Elliot supplied no 32 MiB coverage. All seven Elliot pressure
retries failed. The last 22.5 MiB pool failure (348) precedes the GPU
error but does not identify the affected buffer.

The complete 8344-byte journal places queue 1 list 24909 record 2890206
inside dispatch `51d05aa55ccc499a` (11520 groups, slot 0 size 32). The GPU
reported a write at `0x4000`. The previous read at zero occurred with
`527ec0fac20441ad` (record 2672304, slot 0 size 48). Both entered at token
`0xd8` without a completion marker. Both access indirect addresses in
bank 3. Neither was among the two overrides loaded in this run. The
journal records the bindings, not the contents at execution. The matching
ELF at LR minus four shows `ring_submit_timed` calling
`dkQueueSubmitCommands` from `submit`. This is where the error surfaced.
The graphics service stopped after deko3d fatal `0x367`, then the game
called `svcBreak`. The user observed closure. No final report or final
frame count was written.

## Candidate 67cd4dad5017e83a

December 27, 2026. DBI received both runtime-only titles in one WPD
session, three seconds apart (Raiders 3684056 bytes, Elliot 3208920 bytes,
6892976 total). This includes the previous local ownership changes. Only
these two titles were sent. No transfer readback, settings or save changes.
The SD configuration sizes matched the previous uploads. No competing
Elliot SD patch was present. The next read-only session confirmed both
launches on this build with 512 MiB Swap and matching freeze reports.
Neither run exited normally. No card I/O or flush errors were reported.

- Raiders reached frame 2213 and 1071 MiB of mapped lazy heap before a
  64 KiB lazy map failed with `0x10801` at zero free memory. The 64 MiB
  store reported 1050 failed store maps and all four restore slots used.
  All 964 emergency copies queued were published. The ordinary heap
  released 15104 KiB in total. The emergency ceiling blocked 1949 scans.
  Combined usage reached 7233/8192 slots because physical spills also use
  the log. The old 6144-slot cutoff was crossed. The OOM remains open.
- Elliot kept full textures and loaded two fix-pack shaders. Remaps failed
  41 times across 27 pools, with eight pressure retries and no recoveries.
  The GPU read `0x0` on queue 1. The complete 41840-byte journal places
  the first unfinished dispatch at record `2672304`, key `527ec0fac20441ad`.
  Its end token 216 matches the front without a post marker. The journal
  identifies unfinished work but cannot establish which address caused
  the fault. Inspect live buffer values and pool identity before changing
  any other shader. The physical index peaked at 4096 entries with 64
  missed ranges and 5952 unknown samples. No ordinary lazy heap was active,
  so shared tails have no direct benefit on this recorded path.

### Changes and checks for this build

- Raiders had an independent 75% cutoff in the ordinary heap writer.
  At or below 16 MiB free, a map or GPU pressure request can persist past
  pending demand reads or a busy writer and authorize one bounded heap
  batch up to 7168/8192 slots. Raw staging still goes first. Early scans
  do not increase idle ages. The final eighth, 3 GiB write limit, per-slot
  verification, cancellation and rollback remain intact. Check the new
  heap emergency counters and actual RAM release at the failed 64 KiB map.
  A free log slot alone cannot guarantee eligible data or RAM recovery.
- Elliot's second incomplete dispatch had a 272-byte bank 3 binding.
  The recorded payloads identify the bindings but lack the live buffer
  contents. Both local original DKSH modules matched the main pack. The
  new digest-checked guards cover three aligned and fifteen offset rows,
  excluding native handles. A nonempty buffer below the target's first
  GPU VA region (64 MiB) returns before any indirect loads, stores or
  atomics. Check for missing output, descriptor faults or stale addresses
  above that floor. The ultimate fault source remains unconfirmed.
- Under pressure a repeat request for a transiently failed physical pool
  can now retry after its cooldown even below speculative premap headroom.
  Require original allocation coverage, no partial ranges, no compressed
  data or competing pressure, at most 16 MiB and the full fault reserve
  plus 4 MiB after backing. Inspect `NVN: pressure pool retries`.
- The warning-free patched-uam build passed link inventory and the NSO
  and ELF IDs match. Linux C11 passed 87/87 and the final targeted rerun
  passed 5/5. Windows Python ran 449 with four skipped. All 47 cave sources
  matched. Windows cold and warm builds and separate Linux compilation
  produced identical compute modules, each with 2048 bytes scratch. The
  19280-byte patch is embedded only in Elliot. Six NSP payloads and the
  original 16 Raiders icon slots passed verification. Follow the
  [hardware routes](docs/hardware-regression.md) for acceptance.

## Local candidate 36fd397aea48e157

December 27, 2026. This runtime has not been deployed. The isolated
patched-uam build in `build/ownership-arejsepz/candidate/` passed the link
inventory without compiler warnings. The NSO and ELF IDs match. Linux C11
passed 87/87, with separate UBSan runs for `phys_lifetime` and `gb_lazy_phys`.
The standalone NVN decoder tests passed on Windows and Linux. All 47 cave
sources matched. Windows Python discovery ran 448 tests with four skipped
and no failures. Public profile generation covered all 12 profiles without
local overrides. The private Bananza handheld clock override was invalid
and was left untouched.

- P0 tracks logical game physical allocations after the own-memory self-test.
  Recheck the original allocation before NVN give-back, finalized-pool
  reclaim and zero-page batches. A cold sample must still match both the
  allocation and GPU target. Partial unmaps retire successful spans only.
  The fixed 64 KiB range table loses root attribution when it coalesces
  neighbors. Measure coverage and missed opportunities on hardware. See
  [memory ledger](docs/memory-ledger.md) for outstanding ownership domains.
- P3 moved GPU channel, page fault, method and timeout formatting into
  `nvn_diagnostics.c`. The service retains ioctl access and queue history.
- P4 added [hardware regression routes](docs/hardware-regression.md) and
  `scripts/hardware_regression.py`. Two sets of four observed runs were
  imported locally. No pair qualifies as a passing baseline. No controlled
  runs of this candidate have been collected.
- All six profiles using SD spill now default to 512 MiB. The other six
  remain off. After the hardware logs below, the original Elliot game.ini
  matched the expected bytes. Only the capacity changed from 1024 to 512.
  DBI accepted 25198 bytes and reported the expected size. No readback,
  settings change or NSP installation in this update. Verify the effective
  512 MiB on the next boot. Orbitals was absent from the console.

## Candidate 5d48485795c1cf41

December 27, 2026. The patched-uam NSO and ELF IDs match. The build had
no warnings and passed the runtime link inventory. All 85 host C11 tests
and 47 cave comparisons passed. Python discovery ran 443 tests with four
skipped and no failures. The final wrappers are under
`build/mem-check-icfchz1j/verified-titles/`. Only this set includes the
Elliot compute guard. All 12 payload hashes matched their package entries.
The Raiders icon inputs matched the accepted baseline in all 16 slots.

The original SD card had the four expected game folders and no competing
Elliot fix pack. DBI accepted Elliot, Raiders, Fire Emblem and Persona in
one WPD session, three seconds apart, 13052768 of 13052768 bytes. No NSP
readback. Later startup logs confirm this build and presented frames in all
four games. Each freeze report matches its main log's boot token.

### Hardware observations for this build

- Elliot ran with full textures, one loaded fix and the previous 1024 MiB
  Swap setting. There were 28 remap failures across 18 pools. The GPU read
  failed at `0x60000`. The first incomplete dispatch was `#6213633` with
  compute key `45e96dbb2d2dd4ba`, distinct from the previous guarded key.
  The 75856-byte replay capture was complete. Establish the actual buffer
  ranges before considering any additional shader change.
- Raiders stopped out of memory after 2022 presents. One 64 KiB lazy map
  failed with `0x10801`. Free memory hit zero at some point. Final occupancy
  was 6144/8192, with 53 pool remap failures across 34 pools. All 28 slab
  reports had zero emergency stages and zero policy denials. The ordinary
  heap writer has its own 75% cutoff. The logs do not identify which pages
  were eligible to move at failure. Heap spill reported 4856 KiB released
  for 3052 KiB written. Physical demand P95 was at most 64 ms.
- Fire Emblem had a 5492 ms watchdog gap at frame 2070. Supervisor rounds
  advanced from 18036 to 18044. Supervisor and watchdog CPU deltas were
  299 and 17 microseconds. Completed pause time was zero. The gap alone
  cannot establish a continuous reclaim pause. Final exit unknown.
- Persona's last complete pacing window averaged 42.5 ms. The last timed
  GPU window averaged 35.3 ms against a 33.3 ms target. The last complete
  size report had six down and nine up steps. Final exit unknown.
- None of the enabled GPU cold scans yielded a candidate. All 38 Raiders
  samples lacked a fence, all 67 Fire Emblem samples had active textures
  and all 59 Persona samples had flags and fence blockers. Reasons overlap.
  All four last reported I/O and flush error counts were zero.

- Elliot now rechecks cached vertex and shader buffers after pool failure.
  The first incomplete checkpoint in the previous dump was dispatch
  `#3729500`. The matching local DKSH uses two uniform buffers and no
  explicit textures. Its translated copy pass uses three addresses in
  bank 3. A digest-checked stock override returns before offset arithmetic
  for a nonempty row with a null base. Fresh and cached builds matched the
  embedded 2352-byte fix pack's module. The dump lacks the actual row
  contents. Other indirect accesses and nonzero stale addresses remain
  possible. Check for missing output as well as channel errors.
- The SD game default already matched full. The sole 512 override was in
  settings.ini. The sidecar had no texture key. Compared the three files
  before changing just that setting. DBI accepted 717 bytes. Both inputs
  were loaded using the game's configuration functions, and all other
  fields matched. To isolate visual or memory effects use the same build
  for both settings.
- At or below the 16 MiB reserve under a pressure request, a failed slab
  store can stage raw pages from 75% up to 87.5% occupancy without pending
  demand. The final eighth, ordinary limit and cumulative budget remain.
  A simulated write failure retained the raw copy. Successful publication
  at the boundary restored identical bytes. Heap batches use up to four
  independent slots and verify each after a shared flush. The sparse mock
  wrote four 5-byte payloads in 20 bytes with one flush and four reads.
- Stable supervisor batches with at least 128 MiB free have a 120 ms
  scheduling budget with time reserved for compression. Failed maps,
  service calls and rapid drops keep their previous budgets. Watchdog gap
  reports capture trigger-time progress and CPU deltas. A scheduling gap
  alone cannot identify which thread stalled.
- Dynamic profiles require 16 light samples for the next rise after a rise
  reversed within 16 presents. Later rises return to eight samples. The
  three-sample overload response and profile size bounds are unchanged.

## Hardware 14974d7fe161ced5

December 27, 2026. The patched-uam candidate has matching NSO and ELF
build IDs. The link inventory and local payload hashes passed for this
build and all 12 runtime-only wrappers. See [TODO.md](TODO.md) for the
remaining deployment, hardware and design checks.

DBI accepted the Raiders 65536 NSP (3347160 bytes) through SD Card
install and the version-specific game.ini (8499 bytes). The top-level
write timed out. After reconnect, a metadata check showed the file was
absent. DBI accepted the matching top-level configuration on retry.
The NSP was sent only once. The previous swap file size was 192 MiB.
The later baseline run confirmed the configured 512 MiB. No controlled
comparison of memory gain has been completed.

The same SD card also has Persona 3 Reload, Fire Emblem, Elliot and
PRAGMATA. Persona has update 262144 with external ExeFS and RomFS.
The interruption occurred before any of those four transfers. The
reconnect watcher was stopped. The subsequent investigation read only
the Atmosphère reports. The later authorized update is recorded below.

### USB incident on December 27

Times use UTC+8. The PC completed the Raiders recovery batch at 17:11:23.
The next batch listed installed games and Persona, then timed out on the
Fire Emblem directory at 17:13:32. The next storage probe began at
17:13:47 and found no matching device. PC and console clocks were not
synchronized for this comparison.

The console recorded a fatal error in `usb` at 17:13:45, result
`2162-0002`, firmware 23.6.0, Atmosphère 1.12.3. The matching crash
report shows a user break. Reports for `ptm`, `hoc:clk` and `sysmodule`
followed at one-second intervals. The December 23 USB fatal report has
the same result, module-relative PC and first 13 return offsets. This
identifies a recurring USB failure path. The reports do not establish
which MTP operation triggered it or attribute it to the game runtime.

### Raiders icon correction

The 3347160-byte wrapper used the old A5 icon directory, overriding the
profile JPEG in all 16 slots. Do not redeploy it. The local replacement
is `build/o2n-verify-05xbcakf/corrected-icon/Splatoon Raiders.nsp`
(3674840 bytes). Only the localized icons changed in the input receipt.
All 16 staged icons matched the selected JPEG byte for byte. The runtime,
game.ini, names, save owner and three NSP payload hashes were checked.
For future Raiders builds use the current local profile icon in every
slot and verify the staged bytes against that source before deployment.

### Four-game SD update after the USB incident

After renewed authorization, verified active versions, external ExeFS
and RomFS and absence of packed.ini on the original SD card. In one
WPD MTP session, DBI accepted the corrected Raiders 65536 wrapper
(3674840 bytes), Persona 3 Reload 262144 (3085016), Fire Emblem 131072
(3101400) and Elliot base (3085016). Transfers were spaced three seconds
apart. The session ended normally with 12946272 of 12946272 bytes sent.
No installed-games enumeration, readback, SD configuration replacement
or other title transfer was performed in this batch. PRAGMATA remains
unchanged. This successful transfer does not resolve the USB failure.

The user confirmed the corrected HOME icon. Fresh logs from all four
games identify this build. Raiders exhausted memory on a 64 KiB lazy
map with 6144 of 8192 slots occupied, then stopped at frame 2009. Elliot
had 17 failed pool remaps before a texture-unit read at zero and a later
break. Fire Emblem recorded a 2628 ms watchdog gap. Persona's final
complete window averaged 35.5 ms of scene GPU time. Neither of the latter
two has a final report, so their exit status is unknown.

All three enabled titles had zero eligible periodic snapshots. Of 38
Raiders samples, 22 had active textures and 16 had zero tracked texture
bytes and no completed fence proof. All 43 Fire Emblem samples had active
textures. All 54 Persona samples were mixed shader pools (0xe2). These
are overlapping observations across time, not counts of unique pools.
The new blocker counters retain the existing eligibility rules.

## December 27 - Memory and swap follow-up (local, no hardware run)

The reader alternates physical and heap demand before prefetch. Four heap
buffers add 144 KiB of payload capacity to card metadata. A consumer holds
its buffer through decode. After a refused map the verified copy can serve
another retry. If all buffers are occupied, another page can replace an
unclaimed result after 20 ms. The durable slot survives until restore or
release. Heap scanning uses the full seconds counter. Failed 4 KiB cuts
leave existing hole information intact.

Before losing thread coverage the gate freezes lazy publication and drains
both stores. A failed drain preserves the handle or refuses creation. Lazy
compression stays frozen after a drain starts. Check live handle closure,
thread table overflow, SD delay and low memory together on hardware. The
16 MiB fault reserve and the configured swap capacity are unchanged.

`memory shadow` counts supervisor samples, with no change to admission.
Compare the same route and settings. `card demand latency` gives the
cumulative p95 bucket from admission into the read queue through result
publication, separately for physical and heap reads. `card occupancy`
separates current slots from cumulative heap writes. Cache acquisitions
include readiness probes. They do not count avoided reads.

H.264 output growth can retry for five seconds with a single backed slot.
The separate codec worker releases idle inputs on allocation failure.
Audio staging covers first-owner contention and deferred close cleanup.
Host tools stage UE payloads on the output drive and shader data beyond
32 MiB in temporary storage. BNTX job scheduling estimates a 512 MiB
budget and limits a single input or decoded archive to 2 GiB.

All 85 Linux C11 tests passed in the first round, with the thread helper
retested separately. Windows Python discovery ran 441 tests with four
skips. All 47 cave sources matched.

## December 27 - Reclaim and compute follow-up (local, no hardware run)

The seven remaining review items have code fixes and host regression
coverage. Reclaim distinguishes pool-only pins from device pins and
protects publishing and reused backing. It carries signed slab costs
across the pass and uses that pass's completion status for OOM retries.
Compute keeps writable storage separate from the shared zero buffer,
checks the current sampler pool and matches descriptors against live
images. Virtual images require full coverage of the actual image alias,
including depth page kinds and current backing generations.

Linux C11 passed 85/85 after the changes. The isolated patched-uam Switch
build and runtime link inventory passed. The BNTX suite passed 11/11 on
synthetic inputs. Hardware checks remain open for low-memory recovery,
card contention, missing storage retries and compute dispatch. Measure
frame time and skipped work on copied custom views and partially mapped
images. A missing registration can trigger a full texture search and a
valid view may be rejected if its layout or coverage cannot be proved.

The [memory ledger](docs/memory-ledger.md) describes how to count resident
backing once across CPU and GPU aliases. Shadow remains observational.
The [texture proposal](docs/texture-optimization.md) separates runtime mip
cuts, offline static assets and game-generated targets. No new eviction or
allocation policy was enabled. No game assets, console packages, device
settings or saves were changed for this follow-up.

Keep the existing local port and main at `93d1a9a` as separate controls.
For Raiders, record actual reflection and ink settings and change only
one at a time on the camp, island, return and reload route. Compare the
process low-water mark and frame times alongside visual and gameplay
checks. Active budgets, file-backed reconstruction and GPU reuse still
need ownership evidence and independent hardware baselines.

## December 27 - H.264 submission limit

The `nn::codec` H.264 submission hook shares the AVC worker's 4 MiB
input limit. Oversized packets now return bad argument before allocation
or queuing. Other codecs still accept up to 16 MiB, and empty drain packets
and the separate `movie` path are unchanged. Recent P3R logs exercised
`movie`, not this submission hook; they did not reproduce the older
video output allocation failure.

## December 27 - RomFS transfer integrity and OOM waits

RomFS scans now report unreadable paths. The loose DLC transfer keeps
its existing packed data selected until the loose files are complete.
The simulated card tests cover interrupted uploads and marker removal.

Configured OOM waits use one deadline per fault, not a process-wide
retry flag. The terminal fault retains the original exception context.
The interleaving regression and Switch build pass. This does not identify
the cause of the wait exhaustion in older Raiders logs without a retest.

## December 27 - Raiders memory and ink-map port

The native working tree includes four changes adapted from
[bl3ff0/Ounce2NX-Splatoon-Raiders](https://github.com/bl3ff0/Ounce2NX-Splatoon-Raiders/tree/e9b0f9b4fd).
The last two hardware logs used r4 `1033a189dde4869e`. The latest stopped
at a 64 KiB fault with zero free memory, 3,088 slab guard denials and no
card I/O errors. The denials count attempts. The latest reflection setting
was 256, versus 128 previously. Five matching arrays alone differ by about
97.5 MiB. Compare the same scene and settings before attributing a gain.

- Under raw staging pressure, verified physical chunks that cannot get a
  compression slab can use an existing 64 KiB staging slot. A failed write
  keeps the source. Watch `slab_fallback`, `raw_spilled` and `card_io_errors`.
- Raiders 1.1.0 (version 65536) defaults to `ink:adaptive`. Its 15 hooks
  cover allocation, sizing, clearing, scoring, area and ink detection.
  `ink:full` disables all 15. Check paint coverage, movement, scoring and
  island artifacts on hardware. The base camp retains its original density.
- Raiders opts into `memory_pack_card_heap = on` with the existing 512 MiB
  log swap. Ordinary compressed heap copies need two idle observations,
  or five after a restore, with 15 seconds between completed scans. GPU
  tags and restore slots are excluded. The writer flushes and reads back
  before releasing RAM. The reader handles demand before prefetch. Check
  `heap card` spill, restore and released KiB alongside fault retries.
- Below 350 MiB, early scans can run every 250 ms with more candidates and
  shorter steady cold age. Below 200 MiB, finalized runs get a bounded pass
  before a failed allocation. Reversible compression requires valid backing
  and excludes live, held, pinned and reused pages. `finalized pools packed`
  counts cumulative saved chunks. The 16 MiB physical fault reserve remains.

Nine focused C11 suites passed. Python discovery ran 433 tests with four
skips. All 47 cave sources matched. The generated 65536 configuration
passed the runtime patch planner with 15 adaptive hooks and zero original
mode hooks. The isolated patched-uam build and runtime link inventory passed.
The port awaits Switch 1 testing. No package was deployed.

Arthur's branch was reviewed separately. `rt_views` stops at the first
empty color target. The [sparse attachment fix](https://github.com/arthur-moebios/Ounce2NX/commit/6348556b68d455b30d58fcce3acc1f5bff9bcd32)
needs an attachment-gap reproduction.

[Arthur's 4 KiB mip reclamation](https://github.com/arthur-moebios/Ounce2NX/commit/c0c53d2d9b253cdc1b852c9dfffcfa73b745c45a)
is now in `cut_drop`. After the retained image is built, the direct lazy
heap can return resident pages wholly inside the omitted levels at either
edge. This requires the boot-tested hole table. Skip compressed or busy
chunks, shared pools, GPU blocks and their padding, pending maps, premaps,
retained blocks and non-plain mappings. The game's own memory still uses
64 KiB chunks. A later fill preserves the surrounding data.

`texture_size: lazy heap edge pages returned_KiB` is cumulative and already
included in the total given back. Compare it with free memory and remap
failures under identical settings. Host tests covered all byte alignments
for six cut lengths, failed unmaps, protected records and adjacent data.
A simulated mapping test covered repeat cuts and whole drops after partial
ones. Switch 1 texture readback, rendering and memory gains await testing.

## December 27 - r4 own-memory boot hotfix

The Switch 1 boot failure was caused by the stale eager-backing assertion in
`own_self_test`. Commit `cb73aea` changed partial zero-chunk unmaps to preserve
surviving pages as sparse deferred masks. The probe now checks the released
page, faults in a survivor, verifies its physical backing, then cleans up.
The host regression reproduces both cleanup runs from the failure trace and
checks sparse fault and hole accounting.

The four focused UCRT64 C11 suites passed at `-O2` with warnings as errors.
The patched-uam Docker build `fcfaa79f86d2f29a` passed runtime map, public-tree
and ELF/NSO Build ID checks. The rebuilt runtime awaits Switch 1 validation.

## December 27 - Issue 21 runtime checks

The timestamp ring now holds 1024 entries. FG close retains GPU resources
if its 500 ms fence fails. Log defaults are 1 s for writes and 2 s for syncs,
and logging alone enables the watchdog hang report. Restore waits count as
failed maps only for memory pressure. H.264 uses 1 MiB input slots. Cold pool
tracking starts at 16 MiB for flags `0x21` only. The unnamed NVN2 queries
`0x74` and `0x7a` return zero pending identification.

The 28 focused UCRT64 tests passed. Hardware checks remain for SD latency,
GPU stalls, peak timestamp occupancy and any H.264 packets above 1 MiB.

## December 27 - Packed titles (issue 26)

The local changes keep the file offset in the logical run of parts and apply
each title IStorage base once at the IPC boundary. Read-ahead stops at the end
of the current part. Pokopia now defaults to RAM compression on. A generated
`game.ini` and an explicit user override to off passed the configuration check.

Shader registration on main already receives the normalized 0x48-byte header.
The shared registration helper bounds placeholder lookup by the code size and
resolves the original key before variant selection. The host test uses two rows
from the packer and checks the constants boundary and ordinary hash fallback.
Three RomFS suites and the shader identity test passed with C11 and UBSan.
On `3419cb4` with only these changes, the patched-uam runtime built as
`39695a5ae0ef06ca` and passed the link inventory check. Python discovery
passed 420 tests and skipped 13.

On hardware, check the packed boot probe for `same as stdio`, missing shader
keys and rendering with placeholders enabled, then revisit the memory-heavy
Pokopia save with the default settings. These changes await hardware testing.

## December 27 - Main integration

The main tree adds 45 FPS frame generation, memory and GPU safety changes,
and the remaining native Raiders diagnostics and localized wrapper icons.
Raiders reflection, queue event and collection picture patches are scoped to
update 65536. The A6 generator and regression checks remain separate tools
for reproducing the reference build. These changes have not been deployed.

## December 27 - Raiders native integration validation

The focused native commit `e2c33d8` is on `origin/main` and credits the
reference port. A6 remains the installed comparison build.

The native candidate uses the existing P3R/FE-style reclaim, cold pools,
512 MiB SD swap and shader RAM compaction. It bounds optional diagnostic
pause acquisition and logs the first fault's mapping state without reading
the fault address. The Raiders profile offers the native Performance
frame generator with an automatic target when the local network pack is
present. Explicit player choices are preserved. Thanks to
[bl3ff0 for the reference port](https://github.com/bl3ff0/Ounce2NX/tree/5bccd710f8f3e70477d7078f3411eb0eb1f37f9c).

The isolated native build `00b81957a12742de` passed patched uam, ELF/NSO
Build ID matching and runtime library checks. The native pause timeout
and the existing main working-tree 45 FPS scheduling tests passed
C11/UBSan. The candidate profile's network gate and the explicit off
and target overrides passed a separate host test. All 26 Windows
compatibility tests passed. This native candidate was not deployed;
A6 `687979792fbf2a82` remains the hardware comparison build. The 45 FPS
changes were tested in the main working tree separately and are not
included in the focused native candidate build.

## December 27 - Raiders A6 runtime and loading comparison

A6 is generated from pinned reference `5bccd71` using
`scripts/raiders-reference.py MIRROR OUT --a6` in the Raiders worktree.
The generator's default still reproduces the A5 source. The A6 patch
and generated `game.ini` reproduced byte for byte with a clean input.
The Switch runtime build `687979792fbf2a82` uses patched uam, with matching
ELF and NSO Build IDs and a passing runtime library inventory check. The
local archive is `build/raiders-port/build/Raiders-A6-687979792fbf2a82-runtime.zip` relative
to the main checkout. It includes the NSO, template NPDM, game.ini and
checksums. The generated dynamic floor is 576x324. Keep the same effective
settings in A5 and A6 for the loading comparison.

A6 uses `zram_card_mib = 512`, `fourth_core = service`, 64 MiB launcher
heap, 24 MiB NPDM system resource and the existing 96 MiB texture-extra
budget. It retains A5's compression, cold pool, segmented audio and
shader overlays. The later reference's 768 MiB card, 320 MiB texture
reserve, accelerated cold scans and renewed SD aging were assessed and
excluded from this build.

- A5 first load touched 0 MiB free at frame 884 in `last.log:151944` and
  frame 934 in `prev.log:147290`. Respective reclaim totals were 899 and
  740 MiB by those samples. The runs recovered to 82 MiB at frame 1075
  (`last.log:161863`) and 171 MiB at frame 1118 (`prev.log:171618-171621`).
  The older log ends during resource reads. The latest run played through
  more than ten minutes and ultimately stopped at 18172 frames.
- The pinned fork reserves 48 MiB for kernel mapping metadata and
  configures part of its segmented audio allocation to use menu memory.
  The local variant uses a 24 MiB metadata reservation and keeps audio
  in application RAM. The fork's actual menu memory grant at first load
  is unknown. A5's late crash had 7864 KiB of mapping resource left, below
  the 8 MiB gate used by several reclaim paths. Its first-load trough
  still had 11660 KiB available. The published reference also had a
  lower dynamic resolution floor (576x324 versus A5's 864x486), different
  firmware and different runtime clocks. Compare the same route and
  settings before attributing the loading difference to any one factor.
- The A5 swap file had 573 of 768 blocks occupied at the late stop, with
  zero no-free-block reports. A larger swap can hold more eligible cold
  data. The first-load peak also includes live resources, which must
  stay resident until safe to evict.
- Ordinary covered maps preserve 16 MiB for real CPU fault recovery by
  checking physical headroom before the map. Unrelated allocations can
  race with this check. Restore decodes before a complete, guarded map
  and writeback. Failed reads, decodes and maps keep the compressed
  record. NVN stops on failed restoration immediately before resource
  use, or a failed GPU teardown that would let the game reuse backing.
  The watchdog checks progress independently of optional reports.
- The FE/P3R-derived shader changes compress eligible prefetched modules
  in RAM (up to 64 KiB with the pinned codec), with file-read fallback,
  and start small shader code allocations at 512 KiB when the first
  shader fits. Check the reported shader prefetch saved KiB during a
  hardware run. SD writes flush and verify before publishing a copy.
  Check restore times and stutter with SD I/O enabled.

C11/UBSan checks exercised malformed RAM copies, failed card reads,
failed holds, ordinary admission rejection, fault retry, successful
restoration and bounded diagnostic pause. Python discovery on the
worktree ran 391 tests (379 passed, 12 skipped) before the generator
opt-in was added. A5/A6 generator replay covered the final opt-in.
Neither first-load improvement nor long-run stability has been retested
on hardware. The localized runtime-only NSP used the user's corrected
JPEG in all 16 Control slots, retained the save owner and verified PFS0
payload hashes. DBI accepted the NSP and, after reconnect, accepted the
512 MiB game.ini at the existing Raiders path. No reread or second NSP
upload. Shader data, personal settings and saves were left untouched.
Verify runtime Build ID `687979792fbf2a82` before comparing first-load
behavior and keep frame generation off for that comparison.

## December 27 - Raiders A5 hardware results and A6 safety review

Both A5 logs in `build/raid-review-tqq9k0wt` identify runtime
`3b893f14efea1ef0`. Paths in this section refer to the main checkout's
local build directory. Both runs requested 1280x720 with dynamic resolution
(floor 864x486), no upscaling, texture limit 256, 30 FPS, debug logging
and diagnostics off. The latest run used `fourth_core = service`, the
previous run used `on`. The previous run has no conclusive termination
record. The freeze files belong to the older boot 131d5c66292. The A5
pause-lock fix still needs a diagnostics-on hardware retest.

- `last.log:313221` records a write translation fault (ESR 0x92000047)
  at `main+0x31c68e0`, FAR 0x6ac75a45a0. The instruction is
  `stp xzr,xzr,[x9,#0x20]!`; the target matches x9+0x20. Lines
  313211-313220 record repeated emergency reclaim passes saving zero MiB.
  Lines 313295-313299 report zero free physical memory, 4281 MiB logically
  mapped (4514 MiB peak), zero failed game maps, 18172 frames and launcher
  heap peak 55860/65536 KiB. Terminal fault restoration and page state
  are missing, so the direct cause is still unconfirmed.
- The 30 complete 600-frame windows cover 18000 frames in 615.84 s,
  averaging 29.228 FPS. Of these, 28 frames take at least 100 ms. Frame
  2342 takes 994 ms, including 935 ms blocked on a pool (line 170135).
  Frame 18141 spends 124 ms restoring 544 compressed chunks. The five
  queues have no reported GPU channel error at stop (313268-313269).
- Lines 313314-313342 record 2180 MiB currently given back from GPU-only
  and own memory, 832 MiB of idle chunks, 810 MiB in 241 cold pools
  (2 MiB mapped), and 675 hush attempts with 16 incomplete holds.
  The SD store is 192 MiB with 573/768 occupied 256 KiB blocks and zero
  lost/retried copies. Its largest write takes 164 ms and largest read
  takes 58 ms. These memory totals overlap. Preserve the successful
  compression and cold-pool mechanisms. Debug output also overflowed
  the log ring (line 180469).

Reference fork review: `bl3ff0/Ounce2NX` HEAD `a8ec308` (December 26)
adds six commits since the pinned `5bccd71`. Runtime memory changes in
`fa78733` and `5f13e7b` raise card spill from 192 to 768 MiB, raise the
texture reserve from 200 to 320 MiB, accelerate cold scans below 350 MiB
and allow sufficiently aged restored copies to spill again. The new
large own-chunk spill has explicit card occupancy and write budgets.
`1a4f589` adds experimental frame generation, disabled by default.
The other commits concern documentation and build support. The fork
reports 40/47-minute OOMs in older builds and 20/9-minute short runs in
its latest tested variant. Long endurance, island floor artifacts, and
online, full story, docked and packed-title modes remain open. Its
hardware, clocks, launcher budget and menu lending differ from A5.
No newer fork runtime code has been integrated in this review.

Initial A6 proposals, superseded by the implementation above:

1. Protect the 16 MiB fault-remap reserve across normal runtime and GPU
   admission. Let actual fault recovery consume the reserve. Record the
   full map/restore result, QueryMemory state, permissions, FAR, PC, free
   memory and ownership in terminal diagnostics. Use bounded waits and
   explicit outcomes for partial mappings.
2. Make ownpack decode, SD reads, BUSY publication and restoration
   transactional. Preserve the source copy and ownership on failure.
   Track protection rollback and prevent exposure of unfilled pages when
   hush holds are incomplete. Exercise injected decode/read/map failures.
3. Move watchdog progress and the existing 15-second stop condition out
   of the diagnostics-only branch. Bound optional report waits and keep
   progressing slow loads alive. Default the reference profile to core
   service mode, retain four-core NPDM and allow explicit overrides.
4. Propagate NVN unmap failures through run splits, aliases and pool
   finalization. Keep backing, handles and address reservations until
   all relevant GPU fences and unmaps complete. Track partial success,
   parent generations and retries, with a terminal safe stop if needed.
5. Integrate the newer card aging and cold strategies after integrity
   checks, preserving demand priority, dirty flush, write budgets and
   actual reclaimed-byte accounting. Test 768 MiB spill and separately
   compare texture_extra_mib 96 vs 48. Adapt FE/P3R shader RAM compaction,
   CRC/restore checks, early reclaim, hot backoff and safe GPU healing to
   the reference runtime. Preserve shader scratch compatibility and the
   existing audio subdivision. Game-specific FE/P3R addresses, shaders,
   audio sizes and FG masks are unsuitable for direct reuse.

Keep native 30 FPS and current A5 graphics settings for the first A6
comparison. Test diagnostics off/on in the same route, repeated menu,
equipment and island transitions, then 20/45/60-minute sessions with
memory pressure and actual Build IDs. Record minimum free memory,
failed maps/restores, card-copy integrity, long frames, GPU errors and
compression net savings. Reproduce the reported colored floor on a
fixed island before changing shaders, with draw/texture format and
shader-key diagnostics. The current A5 log shows unsupported VRS and
shader scratch limitations but establishes no cause for the colored
floor. Keep frame generation off during native stability tests.

### Localized A5 wrapper

`build/Raiders-A5-localized.nsp` is a runtime-only package (2046168 bytes,
SHA-256 `bb980aae87d71b05579220f919733b830e5293e0fc667a9fae2b8e1fdf5a4bc7`).
The archive pointer is `build/raid-a5-localized-out`. NSO, ELF, game.ini
and the five-shader overlay match A5 byte for byte. Both game profiles
now include Japanese, Korean, Traditional Chinese and Simplified Chinese
names, with English fallback. The isolated worktree packer accepts local
`icon_dir` for runtime-only wrappers; `scripts/raiders-icons.py` prepares
five original Ounce2NX compatibility icons and
`scripts/raiders-package-localized.py` reuses an existing reference build.
Original game Control art was unavailable in the local dump. All 16 NACP
names, 16 staged icons (five distinct hashes), language flags, save owner,
PFS0/NCA content hashes and archive checksums passed. The produced wrapper
has not been installed or checked on HOME hardware. Full Python discovery
ran 391 tests (379 passed, 12 skipped); the final Windows compatibility
suite passed all 27 tests after the runtime-only guard was added.

## December 26 - Raiders A5 bounded diagnostic pause (build history)

A4 (`cc6015ece1f12823`) reached full 3D play on the CampShip deck with
254 MiB free, zero failed maps, a 55,232 / 65,536 KiB launcher heap peak,
zero GPU errors across all five queues, matching cross-queue events and
660 MiB in cold pools. At 99 seconds and frame 1,799, diagnostic sample 1
blocked in `report()` waiting on the pause lock until the 15-second
supervisor watchdog ended the game.

A5 adds the bounded pause lock transformation to
`scripts/raiders-reference.py` in the isolated Raiders worktree. The report,
freeze sample and both freeze and play profiles wait up to 500 ms for
that lock, log the current owner on timeout and skip the snapshot.
Reclaim, starvation relief and `sv_pause` publish their owner tags.
The A4 64 MiB heap, A3 on-demand framebuffer, A2 NSO streaming and all 75
reference entries are retained. Only the reclaim header, reclaim runtime
and stall runtime differ from the A4 generated source.

Build `3b893f14efea1ef0` (full GNU ID
`3b893f14efea1ef088f98468c7a3d9e0a9292e92`) is in `build/raid-ref08`.
The `reference-out` file points to the archive containing the runtime-only
`titles/Splatoon Raiders.nsp`, NSO, ELF, `game.ini`, `shaders.fix.pack` and
`SHA256SUMS`. The configuration and shader overlay match A4 byte for byte.
The NSP SHA-256 is
`cb3eb88eee9736f559646d5d2eb2645e80f1c2bf814d10679f1abe02dff9da41`.

The focused C11/UBSan test in `tests/check_raiders_pause_lock.py` passed
against the generated source, covering timeout, owner tracking, immediate
try, early release, deadline release and tick wraparound. Python syntax,
UTF-8/LF, patched uam (`limitlessNX shaders: 8`), runtime license map,
matching ELF/NSO build IDs, NSP PFS0/NCA hashes and archive SHA-256 checks
passed. Subsequent diagnostics-off hardware results are recorded in the
December 27 section above. Diagnostic sample skipping under contention
still requires a diagnostics-on retest.

## December 26 - Raiders A4 built and installed (64 MiB launcher heap)

A3 (`261bedb8e06c990d`) booted cleanly with `framebuffer on demand`, zero
`0x559`/`0x1159`, zero GPU channel errors across all five queues, zero
failed game maps, 415 MiB managed by cold pools (2 MiB resident), ~30 FPS
through frames 1–600 and 143 MiB free at stop. It stopped during CampShip
loading when the 48 MiB launcher heap hit 49,136 / 49,152 KiB (24 MiB
nvdrv transfermem + 17.2 MiB reference tables left <6 MiB headroom),
causing `NVN: texture table full` then `NVN: program table full` and a
NULL dereference at `main+0x7dbba4`.
Build `cc6015ece1f12823` in `build/raid-ref07` (`reference-out` points to
the package directory) raises the isolated reference launcher heap from
48 MiB to 64 MiB (+16 MiB runtime headroom, still 16 MiB smaller than
upstream's 80 MiB), built with patched `o2n-uam` (`limitlessNX shaders: 8`).
License map, PFS0/NSP packaging and SHA-256 checksums passed; A4 NSP
installed to Switch (`hr=0x00000000`). Same A3 `game.ini` and five-entry
`shaders.fix.pack` retained. Verify CampShip loading, runtime heap peak
and sustained play on hardware.

## December 26 - Raiders A3 built, hardware boot pending

Build 261bedb8e06c990d in build/raid-ref06 (reference-out points to the
package directory) uses the raiders-port reference generator. A2 config,
shader overlay, streaming NSO support and 48 MiB launcher heap unchanged.
Graphics startup and DLC budgeting reserve driver transfer memory only.
The game opens its layer without a synthetic black frame. Only explicit
SHOW requests allocate a solid-colour framebuffer until NVN takes over.
Host C11/UBSan mocks check-fb.c and check-start.c covered failure, retry,
window handoff, reservation cleanup and thread fallback. NSO stream tests,
Docker build, runtime map, PFS0 and checksum checks passed. No deployment.
Verify the new build and 'framebuffer on demand' in the next device log,
then NVN selftest, layer open and first game present. Check for recurrence
of 0x559, 0x1159 and sdk+0x1a4540. Host mocks do not validate Switch VI.

## December 26 - Raiders A2 stops before first present

Both last.log and prev.log in build/raidA2-run-tsqkmp5a confirm build
81d00a52711e6594 passed NSO loading. Line 341 shows default framebuffer
creation failed with libnx OutOfMemory (0x559). The reference startup
estimate is 7680 KiB for two padded 1280x720 RGBA buffers versus a largest
block of 7360 KiB in the 48 MiB launcher heap. Each run then logged 274
NVN service calls failing with NotInitialized (0x1159) and svcBreak at
sdk+0x1a4540 on line 991. Lines 1028-1029 show 67 maps, zero failures,
2807 MiB free and zero presents. Ignore stale freeze boot 131d5c66292.
Next test local on-demand framebuffer creation in the reference generator.
Keep the launcher heap unchanged. Confirm graphics startup and first present.

## December 26 - Raiders A2 transfer history

Reference generator in the raiders-port worktree now imports the local
NSO/codec pair and streaming boot reader. Build 81d00a52711e6594 is in
build/raid-ref05 (reference-out points to the separate package directory).
The original A game.ini and shaders.fix.pack are byte-identical to A2.
Host C11 stream tests passed. The actual update 65536 main decoded with
flags 0x7f and segment hashes checked, peak read 65536 bytes. Unknown
bits 7 through 31 were rejected individually. Runtime map, package entries
and checksums passed. Python discovery in the port worktree ran 390 tests,
377 passed and 13 skipped (build/raid-ref05-tests.log).
DBI accepted the verified 1849048-byte A2 NSP via SD Card install (put
returned zero). No device readback or changes to configuration or shaders.
Both subsequent logs confirmed this build.

## December 26 - Raiders reference blocked at NSO header

The 22:03:20 screenshot and last.log in build/raidA-screen-bsz_vlji agree.
Build 2bf1c1f73716bea0 passed selftest and read 52 profile patches for
update 65536 before rejecting main flags 0x7f. The reference parser accepts
only 0x3f. Port the local ExecuteOnlyMemory bit (0x40) handling into the
reference generator and test unknown-bit rejection before rebuilding.
Game execution and memory behavior remain untested. Device read only.

## December 26 - Raiders reference transfer history

DBI accepted reference 2bf1c1f73716bea0 and its 13488-byte shaders.fix.pack.
After the initial config timeout, directory metadata on reconnect showed
both shader packs and no game.ini. Direct upload of the 8536-byte reference
configuration succeeded. No file readback, repeat installation or personal
settings changes. Enhanced not transferred. Build confirmed in the later boot log.

Isolated branch `feature/raiders-full-port`, worktree `build/raiders-port`,
based on 1353fe3 without the main checkout's concurrent uncommitted changes.
Do not clean build directories: the worktree holds uncommitted source.
Local pointers `build/raid1226-6trz74xh/reference-out` and `enhanced-out`
select separate directories with SHA256SUMS, NSO, ELF, wrapper and game.ini.
Same local program ID, not two titles. Do not mix configurations.

- Reference 2bf1c1f73716bea0: pinned bl3ff0/Ounce2NX 5bccd71, MIT, isolated
  runtime, not merged into the shared engine. Generate via the worktree's
  scripts/raiders-reference.py with the bare mirror and a new output path.
  Use the local patched uam. The generated prepare_shaders.py takes the
  local translation directory and --out; use the five-entry shaders.fix.pack
  with this profile. Do not replace an existing overlay without checking its
  keys. Alias heap, hush, audio parts, cold pools, late textures, dynamic
  resolution, TAA and ink patches are in this variant. No menu borrowing or
  additional process privileges. Local 48/24 MiB limits, 8 MiB prefetch,
  4 MiB small-map floor, 1 MiB lazy threshold, 16 MiB admission reserve.
  This is not identical to upstream. No local diagnostic probes in this mode.
- Enhanced e08ae7d7f58bd769: local runtime with 32 MiB GPU headroom, quick
  ordinary GPU mappings and watchdog pause target. Preserves local probes,
  512 MiB swap, compact shaders and normal restore safeguards. No reference
  overlay required. This does not include the alias runtime or ink changes.
- Both builds passed map/license checks and runtime configuration parsing.
  Checked 61 and 48 unique main sites against update 65536 respectively,
  cave assembly, five shader round trips, enhanced nvn_range boundaries,
  wrapper manifest and three PFS0 content hashes each. No Switch test, GUI
  integration, or other-title end-to-end regression yet. Check active settings
  overrides, shader overlay and SD data compatibility before first boot.
  Compare frame 1799, pause progress, character hands, camp, ink interactions,
  transitions, audio and sustained memory at 30/60 minutes.

## December 26 - High audit follow-up (local verification)

- Runtime `99bebfba4f965fc3` and Settings built locally. Runtime link inventory,
  build ID, public tree, translation lookups and 46 caves passed. No deployment,
  hardware run, remote CI run or release change. The earlier runs below predate
  these edits.
- Default Windows Python ran 426 tests with 422 passes and four skips (FE and
  P3R local translations, ThreadSanitizer and Linux pthreads). The pthreads
  movie test passed separately on Linux. All 83 Linux C11 tests passed.
  The separate MSYS2 Python run failed the audio trim path comparison and
  skipped 26 tests. The same audio test passed with default Windows Python.
  All 23 selected real-tool regressions passed without skips. Native UCRT64
  built MTP and ZBIC and both passed the Windows import check.
- H1–H6 cover the encoder contract, movie ranges and archive lookup, download
  paths, paired LAN installation, NUP output ancestry and converted RomFS.
  Update both LAN endpoints together. Compare the displayed code on a trusted
  network and confirm each title. USB keeps its existing flow. Exercise real
  movie, picture and placeholder inputs on all three transfer layouts.
- H7–H8 use journaled publication, checked readers and owned build directories.
  Recovery tests use synthetic artifacts. A reader outside the lock can still
  observe a transition. Allow space for staging and the previous generation.
- H9–H13 and H15 retain the earlier GPU fixes. H14 bounds each presentation
  fence wait to 500 ms and keeps an unconfirmed slot armed. Test cross-queue
  changes, generation wrap, placeholder recovery and FG fallback on hardware.
- H16 pins only successful persistent memory calls under the physical owner.
  H17 can split deferred zero chunks into faultable page masks. Compressed
  boundaries and fragment-slot collisions may still need backing. Test memory
  pressure and retry after partial releases on hardware. H18 rolls back local
  audio refusals and keeps uncertain submissions alive. H19 defers successful
  close cleanup across attachment and updates. Retest renderer churn on device.
- H20–H25 add push and PR checks, patch checksums, the verified runtime FFmpeg
  source, real-tool integration tests, index checks and Windows packaging
  changes. Historical release assets have not been replaced. A complete
  portable build and hosted jobs still need verification.

## December 26 - Review follow-up (pending hardware)

- This worktree supersedes the 1 MiB H.264 experiment below. Input slots
  are back to 4 MiB until the stream's maximum packet size is known. Retest
  the P3R cut-in and flush during initial decode. Check Elliot's small maps
  under pressure and compare SD demand latency with prefetch active.
- Retest cached and cross-queue raw bindings (including large compute),
  event waits, descriptor repair and texture uploads on hardware. Re-extract
  and rebuild shader packs from original inputs for control variants; an
  old pack cannot identify which variant it originally contained.
- Twelve focused Linux C11 tests passed. The initial Python run had five
  skips and two shader failures. Rebuilding the stale Windows translator
  restored the expected range error and its selftest passed. Windows and
  Linux uam `6db37bcd13193f45` produced identical DKSH on both sides of
  the TGSI merge threshold and rejected the oversized case. The test now
  checks both outputs with the current scheduler.
- Windows Python discovery then passed 398 of 402 tests with zero failures.
  Four skips require local FE or P3R translations, ThreadSanitizer or Linux
  pthreads. Linux public-tree passed. Windows exceeded the command-line
  limit inside the check despite its final clean message. No hardware run
  or deployment was performed for this follow-up.

## December 26 - NVN copy GPU address guard and H.264 cut-in optimization (pending hardware)

- `src/runtime/nvn_dk.c` now guards `OP_COPY_BUF`, `OP_COPY_B2T`,
  `OP_COPY_T2B` and `clear_buffer()` against null GPU addresses and unmapped
  `0 + sub_offset` addresses from failed OOM pools. The copy checks include
  texel-buffer addresses `dh->gpu` and `sh->gpu`. If `o2n_nvn_gpu_pool()`
  returns `-1`, the guard scans live pools, including virtual reservations
  and partial ranges. It also checks display, stand-in and native texture
  ranges. The frame benchmark preserves `FP_NO_SET` and bounds pass IDs.
- `src/runtime/movie_priv.h` and `src/runtime/movie.c` set `MV_INCAP_H264`
  to 1 MiB per input buffer, down from 4 MiB, saving 12 MiB across four
  slots. In `src/runtime/video_mem.c`, `o2n_video_mem_alloc()` retries OOM
  maps up to 16 times using `o2n_reclaim_release_reserve()` and
  `o2n_commit_oom_wait()`. The object passed the FP/SIMD check for
  `GAME_THREAD_OBJS`. In `src/runtime/movie_vpx.c`, `decode_avc()` uses
  `o2n_vpx_alloc_buffer()` for launcher-heap fallback and publishes the
  first frame's `fmt_sent` only after allocation and conversion succeed.
- All 25 UCRT64 C11 host tests passed, including `tests/test_movie_core.c`
  and `tests/test_video_mem.c`. The focused copy-guard harness also passed.
  The devkitA64 Docker build produced `o2n-game.nso` with build ID
  `cc4f7fbf8f456515`. License map, build-ID, movie epoch regression and
  `check-public-tree.sh` checks passed. Switch hardware retest is pending,
  especially the Persona 3 Reload battle Persona-change cut-in under
  memory pressure.

## December 26 - Raiders Phase 27 hardware and fork comparison

- `build/raid1226-6trz74xh` has 11 size-checked files, no screen BMPs.
  `last.log` boot 131d5c66292 is 2bab5517c175de35, not D4 or local HEAD.
  Debug, diagnostics, fourth core on, 360p, texture 128, 30 FPS. Both
  Player00 requests returned the same non-null object at frame 1523.
  Last status at 38089 had zero failed maps. No final report. `prev.log`
  is d4a779c33ac4ffca with a separate SDK abort at line 49473.
- Lines 39256–39273: Phase 27 archived ELF Build ID matched. Supervisor in
  svcSetThreadActivity via pause_thread, pause_game, o2n_reclaim_lazy_publish,
  o2n_lzram_tick; graphics service in wait_bell. At frame 1799, event 29,
  pause owner and sequence stayed fixed from 300 ms to 10 s, lock retries
  979 to 1978, 74485/74485 submits complete, 1799/1799 queued presents,
  no kick or fence timeout. Watchdog terminated after 15 s. Identify the
  pause target and phase next; one PC sample cannot prove a kernel deadlock.
- Compared bl3ff0/Ounce2NX 5bccd71. Prioritize its alias-backed ordinary
  heap live publication, NOT skipping pauses on the current direct heap.
  Physical restore hush is a separate path. Queue patches already present.
  Local gpu_commit_as counts quick maps but does not reduce keep before the
  slow branch. Of 48 logged slow maps (22604 ms), 40 meet size and room
  conditions at 32 MiB headroom and a conservative 4 MiB floor (18428 ms
  observed, not predicted savings). Keep virtual/buffer/window exclusions,
  fallback, fault reserve and GPU ownership checks. No runtime or SD changes.

## December 26 - Phase 27 PRAGMATA and Splatoon Raiders (build notes)

- Raiders stopped at frame 1860, with queue 1 progress at 6071 of 6131
  lists. Its oldest incomplete record range (917958-918144) starts with
  an exact wait for 1 at 0x5be0b0000, before signaling 1866 at 0x550f4000c.
  Queues 2 and 4 waited for that signal; queue 2 also waited for 1863 at
  0x550f40000 and queue 1 for 1865 at 0x550f40008. All three frame
  counters read four below the requested values. A private queue's flush
  completed while these queues made no progress. The first wait's word
  and producer were not captured, so its cause remains unconfirmed.
- Both deko3d errors were failed 32 MiB scratch-block allocations at
  essentially zero free memory, after a graphics shader needed 0x4200
  scratch bytes per warp. Compact graphics scratch now grows to the
  aligned shader requirement using the queue's fenced retirement path.
  The compute scratch stays independent. Retest the expansion and
  skipped draws under pressure.
- Ported the fork's ten queue-event patches to accept a frame counter
  equal to or later than the target. All ten original instructions match
  update 65536 and all 48 patch, scene-size and probe addresses are
  distinct. A ring with an outstanding event wait now spills after at
  most 8 ms, using the existing quarantined command storage and refusing
  unsafe reuse. The driver-kick rollback remains in place.
- Status reports include current and peak simultaneous pool slots and
  GPU span index entries, their capacities and the index's lost flag.
  The span peak survives removal and clear; host coverage checks this.
- Build 2bab5517c175de35 passed the devkitA64 Docker build with patched
  uam, embedded build ID, license map and all 29 game-thread objects.
  Host C11 checks passed 33/33. Python discovery ran 390 tests (383
  passed, five skipped, the same two shader-tool failures as Phase 26).
  Both runtime-only wrappers, matching game.ini snapshots, the unchanged
  920-module PRAGMATA shader overlay and runtime artifacts are archived
  in phase27-2bab5517. The embedded files and SHA256SUMS passed.
  PRAGMATA's INI matches Phase 26 byte for byte. Deploy with each matching
  SD game.ini. Confirm event progress and pool/span peaks on hardware.

## December 26 - Phase 26 PRAGMATA and Splatoon Raiders

- Splatoon Raiders update 65536 now offers 128x128 six-level reflection cube
  arrays by default, with the original 256x256 size selectable. Six collection
  picture writes reduce the three targets to 1280x720. The existing eight
  captured-layer and customization writes retain their resolution settings.
  All seven new words matched the dump, and the generated configuration has
  10 word patches, 20 scene-size writes and eight probes at unique addresses.
- Buffer finalization uses the census index recorded at initialization.
  Texture finalization uses the generation-checked host texture's pool slot.
  Both avoid reading an unmapped game pool object during scene destruction.
- Raw-table generation and frame publication now follow successful construction.
  Temporary allocation failures log once and retry; affected draws and
  dispatches are skipped until a build succeeds. The four-slot, once-per-frame
  rotation remains in place because earlier GPU work can still read a slot.
- Runtime build `d4a779c33ac4ffca` passed the Docker build-ID check, patched
  uam build, license map and 29 game-thread object checks. Both runtime-only
  NSPs were rebuilt and their embedded runtimes and configuration snapshots
  verified, along with the PRAGMATA 920-module shader fix pack and all archive
  hashes. Set `O2N_WRAPPER_GAME_INI` to a generated game.ini to include its
  snapshot in a runtime-only NSP. The runtime-only launcher still reads the
  SD game.ini, so use the matching archived configuration when deploying.
- Host C11 checks passed 33/33; ASan/UBSan passed 32/33 with a misaligned
  uint64_t load in the existing giveback path under zram_card. Focused
  finalizer and failed-build publication host harnesses passed both normal
  and sanitized checks. Python discovery ran 390 tests (383 passed,
  five skipped, two shader tool failures reproduced individually: translator
  invalid-range exception mismatch and TGSI output hash mismatch).
  No cave assembly was changed. Switch hardware verification remains pending.

## December 26 - Runtime follow-up after round 15 (pending hardware)

Round 15 exhausted physical memory before compression caught up. NVN
now rejects unmapped offsets below the largest failed pool size. Check
the per-kind skip counts, successful rebinds and queue errors on hardware.
A logged pool is a candidate because offsets alone lose pool identity.

Early packing primes eight releasable slabs (2 MiB). During a rapid fall
below the configured urgent threshold, check the 100 ms cadence and
compare first compression, guard denials and fast refaults. The pressure
age is four seconds. Host tests passed. The Switch build and hardware
transition still need verification.

## December 26 - Elliot rounds 16-18 (hardware)

- Round 18 confirmed a 30 s OOM budget and wake signals. A 4 KiB map
  failed near 15 MiB free before recovery to 19 MiB. The log lacks the
  failed call's wait count. Configured game-thread reserve retries now
  use elapsed time across empty passes and early wakes. NVN signals the
  supervisor after reserve refusal within existing retry limits. Rebuild
  and retest the transition, checking map admission times and pool retries.

- Round 17 recorded zero GPU page faults and zero deko3d errors. The GPU
  pool fell to 1,086 MiB and DF Atlas usage dropped to zero. With
  `zram_hot_backoff = on`, cold pages were reclassified as hot or warm
  (`hot=57111`, `warm=14821`, `early_pack_skips=4986`), limiting net zram
  savings to 248 MiB. A 4 KiB `MapPhysicalMemory` request failed with
  14 MiB free.
- Round 18 changes only `zram_hot_backoff` to `off`. Compare net zram
  savings and minimum free memory against round 17.

- Round 16 used runtime build `62d9e7f3c239cbee` and reached 2,857 frames
  and 635 shaders. P0 skipped 945 times. The spare slab held for 22 cycles.
- Round 17 keeps 720p, the 256 MiB streaming pool, memory tuning and the
  16 MiB Pak cache. Binned3 requests 8 MiB once pending pages reach 16 MiB.
- Patch 11 defaults to 512 x 512 Cascade simulation textures and a 32 MiB
  whole-scene shadow cache. The third switch disables mesh distance fields
  through the platform mask, support predicate and AO and shadow reads.
  The atlas and upload paths share the guarded update. Patch 04 remains
  independent for tests with distance fields enabled.
- All 78 original words matched the base executable. The eight new switch
  combinations have distinct active sites. On hardware check particle density,
  lighting, shadow redraws, brick atlas and upload allocations and peak memory.

## December 26 - Elliot round 15 (pending hardware)

The streaming texture pool now defaults to 256 MiB. A 224 MiB option
is available for tighter memory budgets. Binned3 requests an 8 MiB
release as soon as pending bytes reach 8 MiB, down from 16 MiB.
Watch for texture reloads and stalls on the same map transition.

## December 26 - Elliot round 14 (hardware)

With PakCache at 16 MiB (two blocks) and the Binned3 release threshold
at 16 MiB, the run recorded 17,402 unmaps. Memory usage dropped by
660 MiB in the palace. The game reached the new large map with 731 shaders.

## December 26 - Elliot round 13 (pending hardware)

The 320/480/640 MiB presets now also set the initial RHI budget and
dynamic update value. Test 320 MiB first with gpu_cold off. Check the
budget at the first map change and track free memory and map failures.
Keep the round 12 texture hook until upload traces identify the source
layout and written ranges for the opening and palace artifacts.

## December 25 v0.1.7.1-r2 release

- **Raw SD swap spill optimization** (`include/o2n/zram.h`,
  `src/common/zram_pool.c`): expanded `O2N_CARD_BATCH` from 8 to 16
  (1 MiB), raised `o2n_card_raw_pressure` to 128 MiB free, and stopped
  penalizing incompressible chunks with `skips`/`repeats`/cooldown when
  only the raw staging batch is temporarily full.
- **Audio staging optimization** (`src/runtime/ipc.c`): expanded
  `AUD_STAGE_SIZE` from 8 MiB to 12 MiB and added safe `AUD_DETACH` +
  immediate `g_stage_free` retirement of the compact staging buffer after
  a direct fallback `full_ack`.
- **Fire Emblem `spcf:perf2` indoor lighting fix**
  (`games/fire-emblem-fortune-s-weave/prepare_shaders.py`,
  `patches/21-shadow-filter.ini`): switched the 24 secondary deferred
  lighting shaders under `spcf:perf2` from `global_lighting` to
  probe-preserving `local_specular(clean(centered_deferred(text)), key)`
  so indoor rooms retain local probes and lights instead of falling back
  to outdoor sky IBL.
- **DBI MTP direct NSP install** (`src/mtp/main.cpp`,
  `scripts/o2n_nspinstall.py`, `tools/engine/o2n_engine.py`, `src/gui/`):
  added `Install over MTP (DBI)` with progress reporting and skipped
  probing virtual install storages for `/switch`.
- **Release CI** (`.github/workflows/release.yml`): restricted `macos` to
  explicit `workflow_dispatch` runs so tag releases do not wait on Apple
  Silicon runners.
- Verified on Switch 1 hardware (runtime build `6f86f72c56db61d1`): Fire
  Emblem ran 4,467 frames with 0 crashes/errors, `incompressible skips`
  dropped from 19,967 to 20, `raw_spilled = 505`, `12 MiB` audio stage
  held `4,780 KiB` active with `fallbacks = 0` (`503,753` hits), and the
  previously overbright indoor cutscene room rendered at normal exposure
  under `spcf:perf2`.
- Host & repo checks passed: C11 tests (`zram_card`, `zram_pool`,
  `ipc_audio_device`, `reclaim`, `oom_reserve`, `lzram_restore`,
  `gb_lazy_phys`), Python tests (`test_fe_rebuild`, `test_fe_shadow_presets`,
  `test_shbuild_swaps`, `test_mtp_install`), `check-i18n.py` (583/583
  settings, 753/753 gui), `release-notes.sh v0.1.7.1-r2`, `make
  check-public`, and Docker `o2n-game.nso` + runtime license map check.

## December 25 v0.1.7-r1 release

- Merged upstream `v0.1.7` (`86e591e`) into fork `20f6346` while
  preserving fork reclaim, raw SD swap spill, OOM fault retry split,
  shader code give-back guard, movie acceleration settings (`movie_speed`
  and `movie_encoder`), and profile extensions.
- Fixed SaltyNX / StatusMonitor FPS and resolution updates on
  non-frame-generation presents (`shown_one()` in `src/runtime/nvn_dk.c`)
  and restored `display.w` / `display.h` matching in `scripts/sdftp.py`
  `SCENE_RE` so Splatoon Raiders packs cleanly.
- Enabled opt-in `limitlessNX` frame generation (`frame_generation = off`
  by default) for Persona 3 Reload, Fire Emblem: Fortune's Weave,
  PRAGMATA, and Splatoon Raiders, and allowed `lsfg_convert.py` to
  proceed when all 46 baked LSFG3 GLSL sources match under the fork's
  optimized `o2n-uam`.
- Verified on Switch 1 hardware (runtime build `81de58c5cea95803`):
  Fire Emblem: Fortune's Weave ran `limitlessNX` Performance mode with
  454/454 presents generating frames, 0 restarts, 0.04 ms trigger
  latency, 0.6–2.2 ms FG GPU list time, and 262 MiB minimum free RAM;
  Persona 3 Reload and Fire Emblem loaded rebuilt `v0.1.7` `o2n-uam`
  `shaders.fix.pack` with 0 missing shaders.
- Verification passed: `scripts/check-i18n.py` (Settings 517/517, GUI
  749/749), `scripts/release-notes.sh v0.1.7-r1`, `git diff --check`,
  `scripts/check-public-tree.sh`, `scripts/collect-licenses.py
  --check-runtime-map`, Windows PE checks, and MSYS2/Docker builds.

## December 25 shader code give-back (hardware retest pending)

- `shader_code_giveback` defaults to `on`. Both shader paths keep CPU/GPU
  cached pools larger than 64 MiB or used for other data. Mixed use
  retires the coverage bitmap until the pool is recreated.
- Retest Kirby Save/Continue with the default and with `off`. Check the
  mixed-pool message and shader control headers. Compare dedicated pool
  give-back in Persona 3 Reload, Fire Emblem and PRAGMATA. Host checks
  loaded those profiles and tested synthetic pool sizes. AArch64 syntax
  passed. MSYS2 could not start Bash or make. A portable tree scan passed.

## December 24 SD swap and fault retries (hardware retest pending)

- Cold incompressible chunks can use raw 64 KiB log slots below 64 MiB
  free or on urgent reclaim. The 48 KiB scatter layout remains compressed
  only. Swap metadata grows by about 672 KiB for staging and reads.
  Check `raw_spilled`, free memory, card errors and refaults on the next
  Persona 3 Reload Velvet Room transition.
- Mapped repeats retain the 520 limit. Reclaimed faults allow 4,000
  repeats and legacy restore maps allow 1,000 waits of up to 5 ms.
  Check the separate restore exhaustion count and fault address.
- Ten strict host C11 suites and AArch64 assembly passed. MSYS2 Bash
  and WSL access failed. A portable public-tree scan passed. Switch
  runtime build and hardware validation remain outstanding.

## December 24 Phase 25 PRAGMATA and Raiders (hardware retest pending)

Runtime 0.1.6.3, module ID `aa182223288e093a4eae883a4b840a708053454e`.
Archive `phase25-aa182223` contains both wrappers, runtime artifacts,
matching INIs, the 920-entry PRAGMATA overlay and checksums. The INIs
and overlay match Phase 24 byte for byte. The patched-UAM Docker build,
embedded build ID, license map, 29 game-thread objects, both NSP payloads
and archived checksums passed verification.

- Raiders Round 24 q2 and q4 driver refusals reported `0xd5c` and status
  2. Four-entry batches grew to 164–166 entries after replay dropped
  its tail while libnx retained the pending entries. The runtime now
  seals one batch per channel through the retry deadline. It reports
  accepted and completed lists and matching event producers and consumers.
  Retries can retire completed work on other queues. Fresh producer
  replay still waits behind an active replay stack. On exhaustion the
  runtime clears libnx entries and unaccepted fence increments for an
  explicit refusal and stops. It keeps command storage quarantined
  because earlier entries or fences may already be in flight.
- PRAGMATA can evaluate a single mapped indirect count on the GPU with
  a per-queue predicate and barriers around the count copy. Unsupported
  ranges, an active game predicate and larger counts use the bounded CPU
  path. Verify both zero and nonzero counts and frame pacing on Switch 1.
  Diagnostic MRT draws record the actual raw bindings, table generation,
  descriptor pool, resolved handles, TICs and image generations. The
  Round 24 previous-run Pool 6 fault came from texture unit 1. The latest
  table had a translation for the CPU-form fault address, but its age
  relative to the draw was unknown. Both recorded graphics modules have
  native raw loads in the local translation. The capture does not tie the
  fault to a particular descriptor or instruction.
- In the last PRAGMATA run, q1 list 9339 entered dispatch 993277,
  `a39d5e8748386dea`, at frame 2036 with 128 groups of 32 lanes. The
  11,120-byte journal shows an incomplete dispatch checkpoint and no
  channel error. The indirect count at record 993351 surfaced the stall.
  The installed DKSH matches the three-window override. Its translated
  source has six guarded loops, shared and global atomics and two
  memory barriers. The journal lacks live table rows, loop counters and
  the faulting instruction. The shader overlay was reused.
- Raiders can return empty compressed slabs before eager physical
  admission and favor slab-emptying SD spill on a map forecast under
  pressure. Demand reads still take priority. The admission check keeps
  the 16 MiB fault-remap reserve. Target 9 stays at full size. Its
  256×256×78 RG11B10 cube arrays have a separate mip chain per face.
  One contiguous cut would change the TIC face stride and misaddress
  later faces and copies. The 256 px preset already fits these textures.

## December 24 Phase 24 PRAGMATA and Raiders (hardware retest pending)

Runtime 0.1.6.3, module ID `0a7ec1464f4806f0b4f47ad4fd5400c04ae1ba24`.
Archive `phase24-0a7ec146` contains both wrappers, their matching INIs,
the PRAGMATA 920-entry shader overlay, the runtime artifacts and checksums.
Both INIs and the overlay match Phase 23 byte for byte. Install only the
matching wrappers and keep the existing game data and personal settings.

- PRAGMATA Round 23 reached 1,940 presents with zero channel errors on
  all four queues. The 8,784-byte binary is identical to Round 22. It
  decodes as 164 records from q1 list 10062 and q2 list 22411. The Round
  23 ELF resolves the graphics thread to `multi_draw_count` waiting on
  the queue's idle fence. The Round 23 flight recorder brackets the
  stall to q1 list 9961, whose record 976084 is the count read. The list
  has three indirect dispatches and no recorded semaphore or sync wait.
  Other queues passed their latest submitted lists, and the supervisor
  continued running while GPU reclaim requests accumulated. The capture
  cannot identify which dispatch or GPU operation stalled. The count
  read now uses a bounded fence and saves `gpu-timeout.bin` before
  stopping replay if the fence fails. Check progress past list 9961 or
  use the new capture to select the next GPU fix.
- The log has 13 verified virtual BC texture samples with unknown writers,
  including textures spanning several physical pool runs. The candidate
  flag checks format and layout eligibility. Of 116,032 eligible copy
  records, 115,980 were protected as buffer ranges, 51 were pending and
  one had no resolved destination. Late conversion now checks actual
  shader bindings, including bank 2, before discarding the pending batch.
  It checks complete, non-overlapping coverage in virtual address order
  and revalidates physical backing before exchanging sectors. Confirm
  `tiled upload at sample` entries and compare the warning, logos and
  autosave UI on hardware. The original captures do not prove that any
  pending batch wrote those particular textures.
- Raiders reached 1,487 presents with zero data aborts. The pool
  restore `card=0` counts reads needed for those inputs. The writer
  completed 165 flushes and spilled 1,296 chunks without SD I/O errors.
  Pool restore hit the fault-reserve guard during a long period near
  zero free bytes. The IPC range also needed physical backing before
  `SendSyncRequest`, with the same reserve requirement. A FIFO spill
  can release compressed bytes without returning a slab, and the pool
  retry loop used 400 sleeps despite the configured five-second budget.
  At low headroom, prefer a bounded spill batch that can empty a slab,
  return empty slabs after a durable write, and use the short GPU poll
  while the writer is active. Pool restore now honors the configured
  budget. Check `freed_KiB`, restore retries and progress past frame 1487.

The patched-UAM Docker runtime build, build ID, linker map license check,
29 game-thread object checks, both wrapper payloads and checksums passed.
All 19 selected host C11 tests passed. Python discovery with the
current-source translator ran 370 tests with four skips and no failures.

## December 24 Phase 23 PRAGMATA and Raiders (hardware retest pending)

Runtime 0.1.6.3, module ID `13580269c4f56b4d6f2913ea69d8db174c42e5f2`.
Archive `phase23-13580269` contains only these wrappers, both INIs, the
PRAGMATA overlay, runtime files, journal, shader audit and SHA256SUMS.
Install both wrappers and INIs together. Replace the SD PRAGMATA
`shaders.fix.pack` too. It takes precedence over the embedded copy.
Keep personal settings. The new three-window shaders need this runtime.

- Round 22 Raiders had zero failed maps. The L3 write translation fault
  at 0x2fa62fe010 hit a fresh 4 KiB page at +0x10. Complementing a 32-bit
  page mask truncated the lookup to 0xa62fe000. The high-address test
  failed before the fix. Alignment now preserves the full FAR. The
  0xfffe diagnostic is the aside retry sentinel, not a kernel map result.
  Retest first touch, unmap and subsequent pressure with the 16 MiB
  reserve intact. Watch for a separate owner wait or retry exhaustion.
- Both profiles use early packing, automatic bursts, compression, hot
  backoff, GPU cold reclaim and the service core. Keep 512 MiB card swap,
  256/512 MiB spill thresholds respectively, 768 MiB urgent reclaim,
  wake and five-second waits. Raiders D4 already ran GPU cold with five
  opaque skips and zero candidates. Keep pool 661 excluded while live.
  PRAGMATA pool 307 is 0x24. Its 34 MiB 0x21 pool 2 generation 19 was
  finalized at frame zero. Neither qualifies for cold reclaim.
- PRAGMATA reached 1,997 presents. Both lists decoded (164 records,
  8,784 bytes). First incomplete q1 dispatch 971159 in list 10062 used
  CS `99c378c3a1ca4c9f`, 128 x 1 x 1, no texture or image bindings.
  The main shader used native loads, stores and atomics. The CPU read
  at 0x568fd31000 is pool 307 + 0x331000. Its expanded mapping implies
  GPU 0x721a11000, beyond the two windows. The latest table had no row.
  The checkpoint cannot identify an individual instruction or prove
  the mapping was still current. Nine newly observed main shaders now
  use three windows. All 911 prior overrides are unchanged. Check the
  920-entry overlay loads, pool tail hits and progress past this dispatch.
  Legacy shaders retain narrower tables. Raw tables cost 1 MiB more.
- Handheld already logged render 1280x720 and API scale 10. The actual
  DLSS substitute copied 640x360 to 1280x720. RE Engine separately
  allocated 1920x1080 window images and used 1080p, 720p and 900p crops
  from presents 1, 2 and 42. No verified scene size or UI layout patch
  exists. Clamping the crop would cut the image without saving storage.
- Of 225 UI records, 128 pool and 69 UBO candidates included 38 unknown
  raw observations. All four raw bank-2 samples among 28 verified handles
  already reported bind-swap (36, 43, 47, 48). Slot 44 was a candidate.
  The warning, logos and autosave border remain unresolved. Compare
  `UI backing` endpoints for unknown virtual samples with uploads and
  presents. Keep buffer protection. Of 119,611 eligible records, 119,501
  were buffer ranges, 109 pending and one unresolved. None converted.

Patched-UAM Docker build, build ID, license map, 29 general-register
objects and both wrapper payload checks passed. Translator self-tests,
nine shader binding audits and Python discovery passed (370 run, 17
skipped). The 32 regular and sanitized C11 tests passed, plus zram_burst
with high-address sanitizer placement for its wide alias fixture.

## December 23 Persona 3 Reload frame pacing (hardware retest pending)

The default spill piece is 128 KiB. The writer already checked readers
before the first piece. It now skips urgent waits and accounts for the
whole run. Supervisor passes above 32 MiB free without a rapid drop use
at most a 4 ms budget and at least a 16 ms gap unless a map failed.
The GPU arena range check, span updates and texture slot search changed.
Queue fences and decoder cache invalidation are unchanged.

Six focused host C11 tests passed. Docker and Bash access was blocked.
Rebuild the NSO, check its link map and run check-public before deployment.
Compare SD read tails, reclaim totals per frame and service waits on hardware.

## December 23 Phase 22 PRAGMATA and Raiders (hardware retest pending)

Runtime 0.1.6.3, module ID `0e2dafb3d7ed82e45c49131461320580b262a9d3`.
The archive `phase22-0e2dafb3` contains only the two requested wrappers,
matching Phase 21 INIs, PRAGMATA overlay, runtime artifacts, decoded
journal, shader audit and checksum manifest. Install both wrappers and
replace the SD PRAGMATA fix pack too, since it takes precedence. Keep
personal settings and the Raiders D4 configuration.

- Round 21 q1 list 7180 contains 24 records in 1,200 bytes after the
  tag and header. First incomplete draw 769460 uses GPU addresses
  0x71c18e870, 0x574ed03d4 and 0x505793000 for indices, arguments and
  count. Entry has a depth target and no ordinary texture or SSBO
  bindings. The faulting read at pool 6 CPU + 0x3af000 would translate
  to 0x5d1cdf000 using the earlier expanded mapping. No instruction
  trace or complete bindless descriptor snapshot was captured.
- The per-key loaded file marks VS `9dcf51e5897a95af` and FS
  `7dfbd89743f4e339` as main. The four preceding fixes account for
  the increase to 73. Both shaders use native raw loads without window
  bindings. All 35 affected main-pack shaders loaded in this run were
  rebuilt locally with the profile's raw-window host settings.
  The 911-entry fix pack preserves all 876 old entries and the tiled
  upload flag for `9d5de89b049f5915`. Confirm the new keys load from
  fix. On another fault compare the latest raw table row and address
  with the checkpoint, allowing for newer submissions.
- The first 120 presents included non-target slots 44 and 47. Neither
  can be tied to the broken frame from those logs. With bind conversion
  on, collect `NVN: UI` entries through present 2399. Compare bound and
  bank-2 handles with UBO and pool candidates, writer, generation and
  screenshot timing. Candidate matches alone never trigger conversion.
- Raiders frame 1487 already planned 508 deferred chunks. Only the
  24 KiB tail failed admission with 4,042,752 bytes free. The three
  4 KiB requests also exhausted 1,000 waits under the 16 MiB reserve.
  Fresh kernel-free maps can now defer their edge pages under pressure
  using 256 sparse masks. Collisions retain the ordinary retry path.
  Faults back the addressed page and unmaps preserve neighboring pages.
  Check `map admission: deferred fragments`, subsequent restore pressure,
  and whether the crash at main+0x15a69b0 (FAR 0x78, frame 2060) recurs.
  The crash occurred on another thread and causality remains open.

The patched-UAM Docker build, module ID, runtime license map, 29
general-register objects and both packaged payloads passed verification.
Current-source translator self-tests passed and all 35 new translations
and bindings matched. Python discovery with that translator ran 369 tests
with 12 skipped. The older local translator failed the worker's invalid
slice diagnostic. All 33 selected C11 tests passed in regular and
ASan/UBSan builds. A sanitized host replay passed 765 page-range cases
and reproduced the expected raw address translation.

## December 22 live cheats and P3R HP hooks

The overlay uses Atmosphère's `ForceOpenCheatProcess` command and verifies
the application PID when `pm:dmnt` is available. The fallback scan reads
up to 16 chunks per poll after the tail-page probe.

The P3R v262144 profile hooks `AddUnitHP` at main+0xdf9ee8 and the
`SetUnitHP` store at main+0xdf98d8. Both preserve healing and construction
and clamp scaled damage. The cave bounds and live control layout match the
previous profile. All patch words matched the decoded NSO and zero-filled
text padding. Unicorn covered 100 cases across both hooks, and the host
INI suite and AArch64 `live.c` compile passed. The portable public-tree
scan and Clang cave check passed. Console behavior and scan timing remain
unverified.

## December 22 Phase 21 PRAGMATA and Raiders (hardware retest pending)

Runtime 0.1.6.3, module ID `70181248f47c8ac5746b2d73734749073279cca8`.
The two wrappers, staged configurations, PRAGMATA overlay, runtime artifacts
and checksum manifest are in the archive named `phase21-70181248`. Use the
matching PRAGMATA SD fix pack because it takes precedence over the embedded
copy. The Raiders configuration matches the Round 20 D4 setup, including
GPU cold on, auto packing and the eight existing probes. Keep personal
settings.

- Both PRAGMATA replay lists decoded, covering 90 records and 4,280 bytes.
  The first incomplete q1 checkpoint is list 8460 record 892638, indexed
  indirect count. Index, arguments and count are 0x71e291970, 0x574ed03c0
  and 0x6127904fc. The journal also reports a list-end timestamp, and
  later draw 892656 reuses all three addresses. The MMU read at 0xbba6ef000
  is pool 6's CPU address plus 0x2ef000. The pool mapping reported earlier
  in the run translates it to 0x5d1c1f000. No texture descriptor at the
  fault address was recorded. The packet snapshots do not identify the
  precise shader instruction.
- The checkpoint's vertex and fragment keys are `77a64dd00ad67b51` and
  `81daab1000d48a32`. Both and the next pair, `5c732960735967eb` and
  `c4fd6f4bb3104646`, contain raw global accesses and came from the main
  pack without raw-window bindings. Retranslate those four locally from
  the NVN2 extraction using the profile's raw-window host settings.
  The updated 876-entry overlay preserves all 872 previous entries and
  the `9d5de89b049f5915` upload flag. Verify the four new keys load from
  fix and collect any new raw-window miss or GPU fault. All 17 captures
  matched their keys and report control stage 7 and SPH 000c0481 (mesh).
  The archive contains their classification and the decoded fault journal.
- The 15 changed textures are counted before bind conversion. Slot 46 had
  all 128 GOBs converted before its sampled-bind diagnostic. The logged
  buffer-range examples were in pool 99 and had no texture owner. Across
  the run 113,997 records overlapped registered buffer ranges and the
  other eligible record was queued for a later bind, with zero converted
  batches. The CPU bind path now hashes 128-byte units so a partial GOB
  rewrite leaves its already-swizzled neighbors intact. Compare the same
  600-present splash crop and early texture binds after reinstall.
- All eight logged Raiders 0x10801 map failures requested 4 to 48 KiB
  below the 16 MiB reserve. At frame 5629 submissions and presents had
  drained, with 8 to 32 KiB free in the late freeze samples. Restore waits
  continued with no GPU fence or SD I/O errors recorded. With early/auto
  packing, map pressure qualified by restore may poll a pending GPU reclaim
  ticket for one 5 ms interval at or below the fault reserve even when the
  current CPU pass freed nothing. Explicit GPU pressure keeps its original
  wait. Compaction savings also count when pacing retries and deciding
  whether a pass was empty. Compare map failures, restore short polls,
  published compaction savings, end-of-stall free bytes and whether frame
  5629 is passed. The 16 MiB reserve and saved settings are preserved.

The isolated Docker build used the current working tree at `a0986c0` and
patched UAM. The runtime map, 29 general-register objects, archive hashes
and both wrappers' embedded payloads passed. All 32 selected host C11
tests passed in both regular and ASan/UBSan runs. Current-source translator
self-tests passed and reproduced the four shaders byte for byte. Windows
Python discovery ran 368 tests with 12 skipped. The public-tree, diff
and byte checks passed.

## December 22 Raiders D4 (transferred, boot pending)

Runtime `af0f21179aefb984`, local pointer `build/raid1222work/d4-outdir`.
Wrapper 2774744 bytes, D config 3453 bytes. Non-probe settings match D3.
Patched UAM build, license map, runtime digest, three content hashes, eight
probe signatures and returns, nested virtual-call simulation with UBSan and
nine C11 suites passed. DBI accepted the D4 wrapper once. Rename timed out
again after removing D3 config. The directory showed only the staged config.
Direct upload to `game.ini` succeeded and the temporary file was removed.
No file readback. Confirm the build and `init19` probes in the next run.

- D4 moves the two worker probes to main+0x351d874 (x8 vtable, x20 object,
  x19 resource) and 0x351d88c (w0 raw return, w9 selected state before store).
  The former reads the +0x58 slot with the guarded copy. Compare `init-call`
  and `init-return` by ID against `decision`, status and end21. The return's
  low bit selects 14 if set or 15 if clear. A snapshot of the slot precedes
  the game's own load. Missing probes may indicate another writer or a race
  with dispatch. Keep the full log even if request order changes.
- `map-active` tracks open calls on the mapping thread independently of x29
  walking. `map-worker` additionally checks the frame chain. Compare resource
  and frame to `worker`, and size/address to `map-scan`. Nested calls do not
  prove which allocation was required. Check the 32536 KiB map and the pool
  failures before inferring a dependency. No forced game return or retry.
- The ordinary heap tick now returns its published net bytes. These count for
  pressure pacing and prevent a productive pass from advancing `oom_empty`.
  Pressure reposts retain the restore bit. Early/auto profiles with map and
  restore bits, no GPU pressure bit and some CPU or heap progress poll a
  pending range ticket for one 5 ms interval instead of up to 150 ms. Bits
  may be coalesced across threads. This changes supervisor scheduling only.
  Check `restore pressure` counters, admission free/need, pool reserve denials,
  card and GPU errors, restore churn and long frames versus D3. No changes to
  fault reserve, fence semantics, cold eligibility or retry ceilings.

## December 22 Raiders D3 (hardware confirmed)

`build/raidD3-sxnx0evu` contains 14 size-checked files, boot `10550118fc`.
`last.log` confirms `c36dd56c376634ae`, debug, diagnostics, cold on, 360p,
texture 128 and 30 FPS. `prev.log` matches D2 byte for byte.

- Lines 20663–20667 and 23500–23528 show Player00 request 1 on thread
  1102, resource e440742c8, with its model read inside the 1075 worker.
  That worker exited before thread 1074 failed the 32536 KiB map at frame
  1547 (32066–32070), 4783442 us, 3801088 free, short 12.398 MiB. None
  of six 10-frame scans matched. No map-worker evidence of nested loading.
- Lines 32071–32076 confirm resource state 15 with flags 0x630000, handle
  still 4 with +8 present, then handle 9 with +8 cleared, end21 zero.
  This selects 0x34f5298 -> 0x34f57d0, store 0x34f57e8, clear 0x34f585c.
  A candidate upstream writer at 0x351d88c selects 14/15 from bit 0 of
  the virtual +0x58 call at 0x351d878. Trace target, return and resource
  there before concluding why it failed. Requests 2/3/5/6 have the same
  flags but 14 -> 1. Second Player00 (4, lines 33908–33942) has worker exit
  but no final decision or result. The successful scan at 34095 lacks size.
  Same crash on 1102 at 38984, FAR 0x78, 2111 presents, loading captures.
- Lines 39095–39112 show five failed maps, 34023 ms total retries, 670
  restore failures, 16408 KiB early plus only 560 KiB topup (25 slices,
  11 attempts). Six pools exhausted retries before frame 1547, including
  0x64 at 23042. Reserve accounted for 2363/2406 attempts. One placeholder
  unhealed at 38841. Two >=1 s frames (1416/1547), 2192/1484 ms and
  3068 ms backing combined. No recorded GPU timeout, SD errors or cold
  savings. No device writes during collection.

### D3 build and probe reference

Runtime `c36dd56c376634ae`, local pointer `build/raid1222work/d3-outdir`.
Wrapper 2773720 bytes, D config 3453 bytes. Non-probe settings match D2.
Patched UAM build, runtime license map, three content hashes, runtime digest,
eight probe words and returns, nested worker simulation with UBSan and nine
C11 suites (D2 set plus zheat) passed. DBI accepted the package once. Config rename
timed out after removal of D2. Once the device returned, directory metadata
showed only the staged file. Direct upload to `game.ini` succeeded and the
staged file was removed. No config readback. D3 confirmed by the next boot log.

- On main 65536, handle +4 = 9 is ambiguous. At main+0x34f5230 w9 is
  resource +0x10, w10 is the prior handle state. Resource state 9 enters
  0x34f5600 where flags +0xc bit 10 (without higher priority bits 8/9)
  selects handle 9 at 0x34f56a4, then +8 can clear at 0x34f5718. States
  12 and 15 directly write 9 at 0x34f5748 and 0x34f57e8 and can clear +8
  at 0x34f57bc and 0x34f585c. A failed 0x351d6f0 check can write 9 at
  0x34f5a10 then clear at 0x34f5ad0. Prior handle errors can bypass the
  decision and clear at 0x34f5204. D2 alone cannot select the branch.
- D3 replaces wait, raw result and publish probes. Join `diag decision`
  (state decimal, flags hex only if valid) to dispatch, status and end21.
  `work19-in/out` bracket 0x351ec60. Compare `diag map-worker` resource
  and frame to the active worker and dispatch +8. A resource-match alone
  is weaker. Absence can mean a different loader, dropped sample, dispatch
  race or shallow stack. Check both Player00 requests and both large maps.
- Under early/auto packing with a 64 MiB store, pressure below 64 MiB until
  recovery to 96 MiB allows extra CPU reviews with at least 20 MiB free.
  Extra slices check a 500 us budget between candidates, at most two attempts
  every 10 ms. No changes to reserve, GPU eligibility, SD priorities or map
  retry limits. Compare `RAM heap topup`, failures, restore pressure and free
  bytes at admission against D2. No guarantee that savings persist.

## December 22 Raiders D run 2 (BFRES, hardware confirmed)

`build/raidD2-6hv_a3g9/last.log` confirms `011a2806b77813e0`, debug,
diagnostics, 360p, texture 128 and GPU cold on. All 14 files copied and
size checked. `prev.log` matches D run 1 byte for byte. Freeze boot 353070b6.

- Lines 20689–20693, 23732, 31975–31986. Request 1 on thread 696 for
  `Model/Player00.Player00.bfres` starts at frame 1114 with handle +4 = 4
  and nonzero +8. Dispatch and wait both return 1. At frame 1510 status
  is 9, +8 is zero, raw result already null before conversion, parent
  3301e32790 gets zero. No readable wait word snapshot for this request.
  Same thread and parent crash at main+0x15a69b0, FAR 0x78, lines 39050–39070.
- Lines 33948–33952, 38649–38655. Same path request 3 on thread 688 at
  frames 1710–2089 has a different handle. Dispatch and wait also return 1,
  status becomes 1 with +8 retained and nonzero raw and final objects.
  Five of six requests returned status 1. Trace writes of handle +4 = 9
  and clearing +8 next. Do not conflate it with the resource's +0x10 enum.
- Thread 667 failed a 32536 KiB map at 1510 after 1000 waits, 4699225 us,
  4001792 free, 24576 needed plus reserve, short 12.207 MiB. Another map
  of that size at a different address succeeded during request 3 after 9
  waits, 35971 us, 17199104 free (388 KiB above threshold), lines 34112–34113.
  All seven scans reached ten frames without a match. Association remains
  unproved. Trace worker-side resource identity at assignment and completion.
- Lines 11814, 39149–39182. Early heap published 16408 KiB in 218 slices.
  Six map failures, 35182 ms summed retries, 1038 restore failures. No diag
  pool exhaustion but GPU mapping errors at 24224, 24273, 31881 and two
  placeholders, none healed in last sample. Cold candidates 0/16, net 0.
  Three recorded frames >=1 s (1433, 1434, 1500), 6556 ms total, 6394 ms
  backing, worst 2504 ms. No recorded GPU timeout or SD errors. 2118 presents,
  all three captures show loading. No device writes during this log read.

### December 22 Raiders BFRES follow-up build

Runtime `011a2806b77813e0` and matching D settings are staged outside the
repo (local pointer `build/raid1222work/request-outdir`, `titles/` and
`game.ini`). DBI accepted the 2771672-byte wrapper via SD Card install.
The 3453-byte D configuration was uploaded and renamed to `game.ini`.
No backup or readback. D run 2 confirmed installation. Keep the D run 1
package and configuration separate. New probes require both new files. No change to
shader memory, GPU eligibility, SD ordering or the 16 MiB fault reserve.

- Main 65536 builds `Model/%s.%s.bfres` at main+0x2546eec. The D log at
  23487 shows a read of `Model/Player00.Player00.bfres.zs`, followed by a
  separate animation file. File access alone cannot identify the task.
  The caller sets mode 1 and passes a null status destination, so 0x10941c0
  uses a local status and calls 0x34f4eb0. That path can reject the result
  before the virtual type check or return an empty payload after it.
- Replaced the old eight probes. Join `diag request id` with `hit` on
  scoped sites and `diag words id`. Compare the two Player00 paths, x23's
  handle passed through x21 at bind, dispatch and wait return x0, low w8
  at status (handle +4), x0 at result, x19 at end21, then publish x0 by
  thread and order. The normal path goes through 0x3500b40, 0x34f5430,
  0x34f5020 and readiness test 0x34f4d60. A nonzero raw result followed by
  zero at end narrows it to type conversion or payload. Do not assign error
  meanings without evidence. A missing status can indicate a different exit.
  Handle words include +8 resource pointer, +0x10 state and +0x18 task field.
  Map scans sample up to 12 frames for an exact live handle, including on
  successful large maps. Stack matches may be stale. Missing matches are
  inconclusive. D lines 31539–31544 still establish timing only.
- With early packing, auto burst and a 64 MiB heap store, begin reviewing
  ordinary stable CPU pages at 1280 to 768 MiB free for this profile. Up to
  four attempts per 1 ms slice, stop extra work at 16 MiB cumulative savings.
  `RAM early heap` measures savings at publication, not retained headroom.
  Compare map admission free/need, waits, failures, restores, placeholders and
  long frames against D. D line 628 already trimmed 40 MiB from the GPU arena,
  line 21315 showed 6 MiB free internally. Keep driver transfer memory live.
- Patched UAM build and license map, all eight original words and veneer
  returns, local simulated concurrent scopes, reuse and stack matching,
  C11 mem_wait, gb_lazy_phys, lzram_restore, zram_pool, zram_card, zram_burst,
  reclaim and gpu_cold_pool passed. Wrapper 2771672 bytes, runtime digest and
  three PFS0 entries verified. See D run 2 above for the first
  hardware results.

## December 22 Raiders candidate and hardware test matrix

The local baseline is `a0986c0` plus uncommitted changes, including the new
`games/splatoon-raiders/versions/65536/patches/player.ini` and
`src/runtime/nvn_query_log.h`. The four isolated runtime builds were
`f6ffa3ec97eb81dd`, `c0974fcc05fdc86b`, `f5fd6b1fa1657a6d` and finally
`742cf232d665a183`. Only the final build is the test candidate. The previous
hardware baseline remains `39c9a0647257d4c0`. The user selected D first.
Pre-transfer logs in `build/raidD-eonqp8hw` matched both December 22 baseline
logs byte for byte and showed `gpu_cold=0`. DBI accepted the 2770648-byte
candidate via SD Card install and the 3440-byte `on/game.ini` was promoted.
No post-transfer readback or change to personal settings. D was subsequently
confirmed on hardware. A same-build C run remains outstanding.

### D run 1, December 22

Local `build/raidD-run-21u8144y/last.log` confirms `742cf232d665a183`, 360p,
texture 128, 30 FPS, no upscale, service core, diagnostics and debug on,
`gpu_cold=1`. The previous log matches the older baseline byte for byte.

- Lines 20628–20630 show thread 2632 selecting Player00 with capacity 2/10
  and a nonempty name. At 31539–31544 (frame 1473) thread 2605 failed a
  32536 KiB lazy map after 1000 retries (4792970 us). Its 24 KiB tail plus
  the 16 MiB reserve exceeded the 3694592 bytes free by 12.5 MiB. Thread
  2632 then logged `lookup-null` with LR main+0x2546fb4 and x0 zero. The
  call at main+0x2546fb0 to main+0x10941c0 had returned null before object
  construction. `publish` stored zero at parent 0x7c18439790 + 0x20. The same
  parent and thread faulted at main+0x15a69b0 (lines 38896–38916, FAR 0x78).
  A separate Player00 request by 2626 succeeded (33190–33192, 37316–37322).
  Next trace the return paths of main+0x10941c0 and match the request identity
  to the allocator thread. The same frame does not prove shared ownership.
- 2062 presents, six failed physical maps, two exhausted 0x21 pools. Six logged
  frames over one second took 10853 ms, 10671 ms in backing, maximum 2187 ms.
  Ahead attempts 20 yielded 5544 KiB. 618 pressure requests, 683 passes.
  The last placeholder report showed two created and none healed. All 41
  shaders loaded. No kickoff or fence timeout. Queue 4 reached submit 2048.
- All 14 pool snapshots had zero eligible candidates. No cold saves or restores,
  net zero KiB. Pool 5 lacked texture history, 661 retained a live descriptor.
  Compare against C on the same route before attributing timing differences.

### Verification on host

- All four stages linked with patched uam and passed runtime map checks. The
  final NSP SHA-256 is `d27d224caa64252edfdab643b253174e4c4069ed42455c8df223a1dbecb5d5a4`.
  PFS0 entries and runtime digest verified. Both config variants parsed in C,
  all eight signatures matched the local main, and all veneers retained their
  instruction and returned to the following word. No hardware probes run yet.
- Strict C11 tests passed for mem_wait, gb_lazy_phys, zram_pool (20480 cycles),
  zram_card, zram_burst, lzram_restore, reclaim, gpu_cold_pool, nvn_event,
  freeze_tiers and nvn_kickoff. Replaying 157033 identical alignment queries
  produced 39 logging decisions. Device timing effects remain unmeasured.
- The existing local translator returned EndOfStreamException instead of
  JsonException for invalid c1 range (one failure, five skips). Isolated rebuild
  from this checkout passed translator selftest and Python discovery (368 tests,
  11 skipped). The installed translator was not replaced. All 33 cave sources
  matched under devkitA64. WSL lacks the assembler. Public tree, diff and text
  format checks passed.

### What changed and what to look for

1. The 65536 main ID is `663c2e087a083f05307f229dfc4042d5`. At `last.log:196070`
   the faulting load uses zero x21 plus 0x78. `main+0x15a685c` resumes a loop
   after an indirect call. `main+0x15a68f0` or `main+0x15a6998` loads x21 from
   `[x19+0x20]`. `main+0x15a63f8` calls `main+0x2546ca0` and the next instruction
   stores x0 there. `last.log:160202` reads the Player00 model. Pools 6318 and
   6319 fail backing at lines 160617–160653, texture 5955 gets a white substitute
   at 160656 and the 32536 KiB request fails at 181241–181242. These are different
   addresses. Their ownership by this call has not been established.

   Diagnostics on installs eight signature-checked probes. Group `diag` lines by
   tid and frame, from `capacity` through `publish` for the first form. Registers
   are hexadecimal before execution. Compare signed low 32 bits of x8 (x21 used
   plus x0 requested in internal units) and x9 (limit). Greater followed by
   `rejected-null` means capacity. Otherwise `selector` x8 indexes Player00–03
   for x10=0. `name` x9 is the address, low byte of x8 zero means empty name.
   `lookup-null` means lookup or validation rejected the resource, before the
   return register is cleared. `construct` and `finalize` report x0 after the
   downstream calls. The final zero at `main+0x254755c` also selects null.
   `publish` x0 is the first object result, x19 the parent. A nonzero publication
   followed by a null field requires investigating later writes or reuse.
   Match `diag map` / `diag pool` tid, frame, address, requested bytes and rc.
   Time proximity alone does not establish which allocation belongs to a player.
2. Early pack now receives large physical map hints and can start short background
   passes during a rapid fall or large burst below the configured 768 MiB mark.
   Auto burst retains priority for urgent maps. The aligned 32536 KiB example
   has a 24 KiB tail if eligible for lazy mapping. `map admission` distinguishes
   edges, eager mapping and restore/lock retries. The 16 MiB reserve still applies.
   `map pressure` gives aggregate retry time across callers. `GPU forecast` reports
   ahead attempts, CPU yield and elapsed time. The old 602/643 pressure statistic
   includes requests after successful low-headroom maps. It is not a failure count.
3. Keep `gpu_cold = off` as the control. Eight periodic samples per pool showed
   pool 5 with 16 resident pages, no texture history or completed fence, and pool
   661 with one live descriptor and active texture. Neither is eligible. The on
   case uses the FE/P3R path below 192 MiB, restricted to partially resident,
   chunk-aligned 0x21 lazy pools of at least 32 MiB with texture history, idle for
   300 frames, fenced, drained and read-only. Pins, aliases, ambiguous descriptors,
   stale generations and GPU-held chunks must stay excluded. Compare `gpu_cold
   eligibility` snapshots and candidates with actual saves, restores and net KiB.
4. `prev.log:4142–4144` shows queue 4 spilling while list 4 waits for exact value
   4. CPU and the last queue 1 signal showed 19. This suggests a missed equality
   but does not identify the stalled command at `prev.log:11143`. Records 453–490
   were OP_EVENT. Both logs have ordered signals. Info enables the flight recorder
   even without diagnostics. Diagnostics adds captures, profiling and probes.
   On sampled timeouts collect `event timeout` and `event replay` (epoch, list,
   completion, wait/signal, address, pool generation). Passed -1 is unknown.
   A replayed signal need not have reached the GPU. No forced completion or change
   to equality semantics. Debug device queries log first, changes and every 4096th.

### Run the same save through the loading transition

`build/raid1222work/outdir` points to the local output directory. Use its
`titles/Splatoon Raiders.nsp` (2770648 bytes) and the row's `game.ini` in the
Raiders SD folder. Keep existing personal settings files, original shaders.pack,
no stale shader fix pack, game update 65536, same clocks, save and input sequence.
Check the first log line, actual scene size and switches per run. Use 640x360,
texture 128, upscaling none, 30 FPS, dynamic off, fourth core service, overlay off,
RAM compression on, 64 MiB store, SD swap 512 MiB, compact shaders on,
`memory_pack_burst = auto`, ordered events and draw timing off.

| Run | Diagnostics | Log | Config | Purpose |
| --- | --- | --- | --- | --- |
| A | off | info | `off/game.ini` | Match early queue failure conditions |
| B | on | info | `off/game.ini` | Isolate diagnostics and trace player creation |
| C | on | debug | `off/game.ini` | Match prior pressure log and check query rate |
| D | on | debug | `on/game.ini` | Compare cold eligibility and net savings with C |
| E | off | info | `on/game.ini` | Compare early event progress with A |

Cold launch twice per row, fully closing between runs. Check queue 4 near frames
430–520, then the same Player00 loading transition (historically frames 1370–1827).
If frozen, allow at least 15 seconds. If playable, stay in the scene for 60 seconds
and revisit once to exercise restoration. Capture the hands and body. Before another
launch save each run separately with actual boot ID, settings, first bad frame,
`last.log`, `last-summary.txt`, `prev.log`, `heartbeat.txt`, `shaders-loaded.txt`,
`shader-images.txt` and, when produced, `freeze-{report,threads,memory,gpu}.txt`,
`play-profile.txt` and `screen-{1,2,3}.bmp`. Match freeze boot IDs, never carry
old captures into a diagnostics-off row.

- Player acceptance requires a visible working player and nonzero first publication
  in traced rows. On failure retain the entire probe sequence, nearby pool and map
  failures, fault PC, FAR, register dump and stack.
- Pressure target is zero failed physical maps and pool recoveries exhausted, no
  multi-second backing waits and longest logged gameplay frame below 1000 ms
  versus 6091 ms. Compare the four historical backing times (2157, 3710, 1295,
  2202 ms), total waits, elapsed retry time, pressure passes and SD I/O counters.
  Do not sum overlapping GPU and service times. Missing timings are unmeasured.
- Require zero kickoff/fence timeouts, dropped submits and deko3d errors. Save
  first busy result, status flags, queue, record, replay lines and spill history.
- Require no unhealed placeholders, skipped draws, invalid pools or missing body
  textures. Keep texture ID, pool generation, format, healing counters and screens.
  Require zero bad copies, swap read/write or flush errors. A cold benefit requires
  positive measured net KiB under pressure, restored content on reuse and no new
  faults or stalls. Zero candidates is inconclusive for savings. Leave cold off.

## December 22 Raiders hardware diagnostics

Both runs in local `build/raid1222-z45ehu4q` used 0.1.6.3 `39c9a0647257d4c0`, 640x360, texture 128, no upscale, 30 FPS and fourth core service. This supersedes the older Raiders test instructions. No device writes.

- `prev.log` (info, diagnostics off) first timed out near frame 452 with about 943 MiB free in the preceding sample. Queue 4 op 50 dropped the remainder of 38 submissions (76564 ms cumulative). The log ends there without a crash report.
- `last.log` (debug, diagnostics on) reached 2173 presents. Frames 1494, 1495, 1513 and 1520 totalled 11812 ms, including 9364 ms of GPU block backing. Frame 1495 took 6091 ms with no RomFS reads or shader loads. No kick or fence timeouts were recorded. Seven physical maps failed. Two 0x21 pools exhausted retries, with 800 reserve denials and two owner waits. One white placeholder survived three repair attempts.
- Compact mode was active (2 MiB main scratch, 512 KiB code block). All six logged 0x64 restore retries eventually succeeded. All 41 requested shader loads succeeded. The same null player resource at object offset +0x20 still led to main+0x15a69b0, FAR 0x78. Trace the first player constructor return and its capacity and lookup checks before assigning causality to a failed allocation. The debug log includes 157033 identical device queries for parameter 0x4. Timing impact is unmeasured.

## v0.1.6.3-r2 status

The fork tag points to `dbd9806`. The runtime version in
`include/o2n/version.h` is `0.1.6.3`. Switch, Linux toolkit and AppImage
jobs passed, including the AppImage distribution smoke tests. The Linux
`host-tests` job passed Python discovery (368 cases, 31 skipped) and all
80 strict C11 tests. Python discovery on Windows ran 368 cases and reported
one shader archive comparison failure and one junction setup error
(`test_linked_profile_refused`), with 27 skips. The Windows job stopped
before bundle verification and the release job was skipped. GitHub
Releases had no `v0.1.6.3-r2` entry at this check.
[Tag workflow and job logs](https://github.com/P4rfa1t/Ounce2NX/actions/runs/50826794492)

- **SD and memory.** `cardlog.h` supports sequential slot allocation
  and warm-page ordering. The deployed read path uses blobs, merges
  same-page demand reads, and can issue its own prefetch. The runtime
  accepts only `memory_pack_card_read = blob` and
  `memory_pack_card_readahead = 0` from profiles. `logflush.h` batches
  writes and syncs, with a dedicated SD session when available.
  `packpolicy.h` adapts background bursts. Both profiles set
  `memory_pack_burst = auto` and `gpu_cold = on`.
- **NVN and CPU.** `dksh_edit` identifies possible Maxwell stores at
  load time, so read-only SSBOs and attachmentless draws without stores
  avoid false `img_barrier` waits. Eligible copies share an exit barrier
  and reuse `copy_barrier` synchronization when it covers the next
  operation. Replay reduces redundant target and buffer binds, descriptor
  work and mapping lookups. CAS and tick stubs are shorter.
- **Fire Emblem 1.1.1.** Queue 2 compute changes cover IBL, spherical
  occlusion, cubemap relighting and auto-exposure. Rebuild the main
  shader pack for `@ibl:full`, `@ibl:fast`, `@spcf:ultra`, `@gbuf:fast`
  and `@ao:off`, then remove any stale patch pack.
- **Persona 3 Reload 262144.** The profile enables `@sfilter:fast`,
  `@reflect:lite`, `@gbuffer:fast` and `@contact:off`. The optional
  `dshadow:64` cap remains off by default. Retest large allocations and
  both protected render-list growth paths on hardware.

Console validation of the combined tag remains open. Compare wait pairs,
barrier and replay time, SD demand-read delay and visual output under
matched settings. The dated records below describe individual changes
and earlier hardware builds.

## December 21 host C11 regression fixes

- Updated the movie speed assertions for three levels and supplied the RomFS runtime fixture with shared card queue state. The stall sampler recognizes both current SWPAL stub layouts and samples only the exclusive loop, where aliased result registers still hold the address or source. The GL check loads tracked shader sources and applies the runtime variant defines in memory.
- Native Windows GCC with strict C11 warnings passed 78 of 80 tests through a local adaptation of the CI runner. The two remaining executions need compatible FFmpeg development libraries (`movie_avc`) and Mesa EGL/GL (`upscale_gl`). `upscale_gl` compiled separately, and its GLSL loader produced all 32 checked source and define combinations. WSL, Docker and the Bash public-tree check were blocked in the sandbox. The public-tree fallback passed. The tagged Linux CI execution subsequently passed all 80 C11 programs.

## December 21 NVN wait and draw replay

- `OP_WAIT` records a deko3d GPU semaphore acquire in the current command list. The early producer prefix still flushes every in-list signal before the next record, and the original submit handles a trailing signal. Keep cross-queue waits unless the actual baked semaphore passed or the consumer already acquired an equal or later publication of that producer's live semaphore. The acquisition cache includes queue lifetime and publication serial. Abandoned recordings discard their proof. A same-queue full game barrier can certify an earlier signal after other replay records and across list splits.
- Draw timing keeps its existing `op_wait` totals and adds producer-to-consumer queue pairs, using the same timestamps. The full-window report counts actual acquires, CPU-passed fences, same-queue ordering and prior acquires by pair, and reports the total command fences baked alongside the early-prefix count. Queue zero denotes unknown provenance.
- Vertex buffer replay compares both extent fields before marking a slot dirty, cancels a pending bind that returns to its emitted extent, and preserves submit and held-state invalidation. Draw preparation checks raw table generations once per draw instead of dirtying stages on repeated UBO records. Unaligned UBO source bytes still get staged on each use. Loaded program stages and sparse descriptor occupancy reduce repeated scans. Slim display targets are tracked at render-target bind time and rechecked on their creation epoch. Direct draws avoid fold and conditional-render loops when both features are idle.
- Sixteen GCC C11 checks passed with optimization and strict warnings, including null-dereference checks. The four affected AArch64 objects compiled with the local Switch headers. The public-tree fallback examined 1,542 Git-visible paths without violations. MSYS2 Bash could not create its signal pipe in the sandbox, and escalation for `make check-public` was rejected. Console verification remains pending. Compare the wait pair counts and timing alongside the four original intervals, and exercise cross-queue producer/consumer chains, reused syncs, image-store boot checks, indirect draws and the 37.5k-record route.

## December 21 graphics image and copy barriers

- Independent full-surface 2D texture copies now share one exit barrier, including eligible scaled and converted blits. The service closes the batch at overlapping backing ranges, consumers, game barriers, capture/service boundaries and list submission. A direct CE-only T2T run can use the return semaphore plus image/Zcull invalidation when its entry and return acquires succeeded. Deferred indirect command prefetch still gets a full boundary. The depth draw keeps its own descriptor, image and Zcull barriers.
- An in-list fence now ends the producer prefix before the next record is replayed, so deko3d bakes and flushes the signal ahead of subsequent CPU replay. Trailing fences flush with their original submit. The frame log counts early fence cuts, joined 2D copies and saved CE exit waits. The matching ten strict GCC C11 runs passed. Hardware verification of copy dependencies, indirect consumers, cross-queue waits and frame timings remains pending.
- Graphics replay classifies possible image and global-memory stores once from each loaded Maxwell DKSH. Read-only SSBO slots and attachmentless targets no longer mark a draw as a writer. The null render target and full writeback before consumers are still used for attachmentless image stores. The boot array-store check uses the same classifier as replay.
- Staged slices and buffer fills rely on non-pipelined, flushing copy-engine launches for ordering within the copy engine. Cross-engine waits remain. An adjacent copy can reuse a certified full wait and issue only missing cache invalidations. Compute upload and CPU readback retain their writeback requirements.
- Strict GCC C11 checks passed for DKSH, replay cache, uploads, pass capacity, scene stretch and Wave 4 NVN. Local DKSH checks covered read-only SSBO and graphics image-store modules. AArch64 object builds, diff, file format and the public-tree fallback passed. The MSYS2 Bash check could not start in the sandbox, and the escalation request was rejected. Rebuild and compare the barrier timings on hardware. Verify the array-image boot checks, texture copies and indirect consumers on the same route.

## December 21 runtime null and bounds audit

- Replay validates record headers and variable payload sizes before logging or dispatch. Device reset releases and clears the frame, draw and compute timing buffers. The command walker, spanset, target cache, swap allocator and reclaim cursor reject missing storage or invalid bounds.
- SD startup checks the filesystem session before creating the swap file. Logging, rewrite output, spin register loads and Settings metadata now handle missing inputs at their entry points.
- Strict GNU C11 with `-Wnull-dereference` passed 36 of 37 selected runs, including the threaded swap writer. `test_stall_swap` also fails against the rewrite source before this audit at its existing decoded register assertion. AArch64 objects and the three affected Settings C++ units compiled. i18n, file format, diff and the public-tree fallback passed. The sandbox blocked the Bash public-tree check. Full runtime linking and hardware validation of this audit are pending.

## December 21 CPU rewrite and Fire Emblem packing default

- Fire Emblem now defaults to `memory_pack_burst = auto`. Offline `write-ini` emitted it, and the C parser verified auto packing, FXAA 3.11 Console, Catmull-Rom, EASU and all four audio pool choices.
- Single CAS now compares with EOR and CBNZ and shares the comparison and exclusive-store status register. The normal W/X stub shrinks from 15 to 11 words and 32 to 16 bytes of scratch stack. With spin sleep it shrinks from 20 to 16 words. Narrow CAS truncates the XOR result, and SP CAS preserves the original address. Every CAS keeps the failure counter when spin sleep is enabled. The flagless counter grows by four shared words; the slow path saves NZCV in the old state padding. Keep the exact failure-tail decoder synchronized with the emitter. The plan cache stub ABI is `stubs-3`.
- Tick scaling uses the exact high product of `0xAAAAAAAAAAAAAAAB` followed by a shift of 8 to obtain the quotient by 384. The remainder uses `106667 * r >> 16` for its scaled contribution. The emitted stub is 16 words with a 16-byte stack frame and no UDIV. It matches the gate's unsigned 64-bit result for the full input domain, with strict monotonicity until the scaled result wraps at tick `0x9d495182a9930be1`.
- Strict GCC C11 CAS, spinlook, layout, plan persistence, cache, partition, parallel rewrite, PACGA, config sidecar/switches and packing-policy checks passed. The CAS encoding matrix covered 1,048,576 combinations. Four Unicorn cases passed, including the real spin entry, forced STXR retry with and without a competing write, and tick boundaries. The six AArch64 runtime/common/assembly objects compiled, and the five FE rebuild/preset tests passed with local translated inputs. Full Python discovery ran 353 tests with 7 failures, 14 errors and 9 skips, involving Windows sandbox permissions for publication fixtures and ZBIC subprocesses. Escalation for the full suite and `make check-public` was rejected. The public-tree fallback, byte format and diff checks passed.
- Rebuild and test on console before measuring contention, SVC sleeps or tick latency. The boot self-test now includes an executable CAS size/order/alias matrix and injected tick boundary values. No hardware timing or real-console starvation result is available yet.

## December 21 Fire Emblem fragment hotspots

- Ultra deferred lighting now generates `9db5424322b48273` from `88d7f48d93663021`. The replacement keeps point, spot, area and volume lights, both RGB sums, local probes and the centered cascade blend. It clears light-list bits before processing records, shares point and spot math, skips out-of-range lights and zero-weight probes, and delays volume-specific fields until needed. The existing ultra local-shadow and specular approximations still apply.
- With UAM `6cb043dd33bf0018`, the old and new Ultra variants compile to 132 and 93 GPRs, 12 and 20 estimated warps, 2,531 and 2,085 instructions, 26 texture instructions in both, 572 and 446 waits, and zero scratch. The new key uses a 112-register cap. The old 128 cap spills 5,632 bytes per warp.
- G-buffer Fast `4667d1ae128f4173` now generates `24a47cea3aefaffc`. The normal fold and material flags use equivalent selects and exact float flags. Old and new compile to 119 and 114 instructions, 44 and 43 waits, 21 GPRs, 64 warps, three texture instructions and zero scratch. The projected mask `ab3eb3a6cadd4881` uses a stock override to remove the dead export after a discard (77 to 72 instructions, 18 to 16 waits). Depth deinterleave `c283b5dd97822fe2` keeps its gather and four image stores, with a 24-register cap (14 to 13 GPRs, 63 to 62 instructions, zero scratch).
- All three generated hotspot replacements retained the original binding and varying declarations. The five FE tests, including private full and delta preparation, and six swap tests passed using inherited temporary-directory ACLs. Profile activation for the two new swaps, FXAA 3.11 Console, Catmull-Rom, EASU and four audio pools passed. Full Python discovery ran 349 tests with seven failures, 14 errors and three skips involving the Windows sandbox's temporary directories and ZBIC subprocess access. AST, i18n, diff and the public-tree fallback passed. The MSYS2 and Git Bash public-tree command could not start in the sandbox, and escalation was rejected.
- Rebuild the main shader pack and remove an outdated patch pack before measuring on console. Check cave and indoor local illumination, shadow transitions, character emissive materials and depth deinterleave artifacts. GPU timings and visual regression require hardware verification.

## December 21 P3R deferred lighting

- The contact-off replacements now dispatch the pinned material models directly and share equivalent sphere-light geometry across their independent temporary ranges. The hot fragment replacement is `caddc52f08db1685` (previously `4698bb69bc02d856`). The same patched UAM compiled 3,213 to 2,717 instructions, 71 to 58 GPRs, 28 to 32 estimated warps, 749 to 647 waits, 10 texture instructions and zero scratch in both. Its constant shadow and unused custom-data paths skip the corresponding G-buffer fetches.
- All 17 deferred lighting replacements compiled with identical declarations, zero scratch and no warp regression. Total instructions fell from 56,375 to 48,842. Full preparation produced 319 shaders, with the other 302 byte-identical. The balanced and G-buffer delta preparation paths also passed. Keep the generated GLSL private and rebuild the shader packs before measuring console performance.
- The version 262144 `dshadow:64` option is disabled by default. The original `512` and `1024` bytes matched the decompressed main NSO, and the shorter commands have the correct NUL padding. English and Simplified Chinese catalogs passed i18n.
- Fourteen focused shader swap, cache, geometry and patch-byte tests passed with inherited ACLs for test directories. Full Python discovery ran 349 tests with 7 failures, 14 errors and 4 skips under that test setup, including Windows sandbox temporary-directory and ZBIC subprocess access errors. The public-tree Python fallback found no violations in the enumerated files, but the MSYS2 and Git Bash check could not start in the sandbox. GPU frame time and material appearance still require console verification.

## December 21 logging and packing integration

- Boot configures the log write and sync intervals before opening the file. With SD swap configured, boot attempts a dedicated log write session before closing sm. Keep the session alive through file close. If the log writer times out on shutdown, leave the session to process teardown.
- The swap file uses the configured layout and warm-page ordering. The supervisor samples physical compression, young refaults and cumulative swap-read time every 10 seconds when it can take the physical owner. Auto packing uses a gentle target or holds bursts when low free memory is the sole trigger. Failed maps and fast drops still take the urgent path.
- Fourteen strict host C11 runs passed, including the threaded and portable card variants. The AArch64 runtime objects compiled against the local Switch headers. Full devkitA64 linking and console verification remain pending. Check HOME and watchdog logs, card startup failure, both layouts, and auto transitions on hardware.

## December 21 SD swap

- The shared swap file tracks up to eight dirty slots. Reads of dirty slots flush first, idle batches flush after 30 ms, and shutdown flushes before close. Diagnostics keeps full spill readback. Normal demand reads check the compressed CRC and restore checks the decoded contents.
- Eight demand entries merge by page and are served before new prefetches. The physical owner protects queue mutations and staging. Request and result sequences wake the workers and aside faults, with timeouts covering lost progress. Nine staging buffers add 240 KiB to the optional SD metadata.
- Five strict host C11 suites passed, along with the portable card variant and 20 additional threaded runs. The three changed runtime objects compiled against the Switch headers with Clang. The public-tree fallback and byte checks passed.
- Compare hardware queue time, flushes per spill and longest read behind write under matched RomFS load. Exercise Diagnostics, rapid refaults and shutdown with a dirty batch. Console behavior and latency remain unverified.

## December 21 NVN memory safety review

- RPC requests with borrowed arguments now retain them through service completion after a timeout. The mailbox closes permanently on timeout and changes its wait word before waking contenders. A service call that never completes can keep its caller waiting.
- Native texture creation returns its generation. Finalization, descriptor registration, raw bind conversion and sparse registration hints check the generation before using a slot. Descriptor CPU writes recheck the backing under the raw lock. The registration table adds 640 KiB of static storage, plus 8 KiB for the wider hints. Queue creation requires its support-buffer allocation, and compute dispatch requires a live constant ring.
- The command walker rejects null piece and link addresses. Untagged deferred detection checks all records in each piece. Multi-bind counts are bounded by stage and slot capacity. SPH header reads check the part length before seeking.
- Windows strict C11 focused suites, AArch64 object compilation with the local Switch headers, translator Release self-test, malformed translator input checks, 33 cave checks and i18n passed. Python shader-focused tests ran 72 cases with one skip. Full discovery ran 334 tests with 6 failures, 16 errors and 3 skips, including sandbox permission errors, unavailable ThreadSanitizer and a ZBIC test diagnostic TypeError. Public-tree fallback and formatting checks passed. Full devkitA64 linking and console replay remain pending.

## SVC statistics

- Gate dispatch reuses the thread's TLS address to select one of four 64-byte-aligned counter shards. Each diagnostic read sums the shards with relaxed atomic loads. Out-of-range numbers count toward the overall total and read as zero in the per-SVC accessor.
- The affected C11 tests, an eight-writer stress run, and AArch64 compilation of gate, boot, stall and NVN passed. WSL and Docker access were denied in the Windows sandbox, so the full devkitA64 runtime build and Switch verification are pending.
- Translator Release build and self-test, i18n, the Clang cave check and a fallback public-tree scan passed. Python discovery still reported temporary-directory and subprocess permission errors, missing sanitizer runtimes and NACP save-size assertions.

## P3R 262144 pool and render list follow-up

- Rebuild the runtime and regenerate game.ini together. Raw conversion now checks full storage and pool generation under the raw lock. Finalization retires candidates even with bind conversion disabled.
- The list cave ends at 0x934. It checks both ResizeTo paths and recomputes both reserve counts from worker headers. Resets log object and external addresses. The 1,048,576-item pass limit can drop draws. Detached suspect allocations are never freed through an untrusted pointer.
- The generated code passed the Unicorn cases for Issue #10 and corrupt worker counts. Hardware replay and identification of the first writer are still pending. The NVN faults can corrupt memory, but the traces do not establish that either one wrote these lists.

## December 20 review follow-up and hardware boundary

- Integrated runtime Build ID `d6824be03f5bd3da876be764e7067d9dc9b71a0d` passed the runtime map inventory. Windows Python discovery ran 311 tests with local FE inputs, 310 passed and one Linux-only test skipped. The pthread test passed separately on WSL. Public tree and 33 cave checks passed. This build has not been installed.

- See [the updated review](Ounce2NX-final-review-20261219.md) for all 32 original items. The strict host C11 suite now passes 76/76. Use `scripts/test-host-c11.py` with the deko3d include directory and FFmpeg development libraries. Both historical failures have production-path tests. CI execution and release packaging remain unverified.
- The SD writer now owns one pending spill through verification and publication. Never return a cancelled slot to the free list while its write is outstanding. Both workers must start before spill. Test real card latency and exit under pressure. Check demand read queue time, spills, fast refaults and stalls on matched hardware runs. The background selector checks at most eight cold candidates. The 16 MiB fault reserve is unchanged.
- Movie notification epochs are independent of the decoder key. Flush mutes posts until Start and drains in-flight delivery. Linux simulated signal interleaving passed. Verify skip, restart and video switching on console.
- Fire Emblem `stock.tsv` specifies register limits for three fragment overrides compiled in a separate cache. The 299-module clean and incremental checks were for replacements and overrides only. Keep translated inputs private. Rebuild the profile pack before hardware comparison.
- Analyze individual boot logs with `tools/host/o2n_frame_costs.py`. Timed draws are sampled, and times can overlap. Keep the external Scene_AddLight sample separate. No console deployment or verified FPS gain in this iteration.

## December 20 P3R 262144 series of 40-byte render items

- Verified both append loads, the common growth selection and first allocation probe against the local main. The guard resets damaged inline indices, forces growth at 256 and bounds both allocation and copy. An invalid old count means zero copied items. External lists retain the game path. This can discard draws and leaves the source of corruption open.
- Regenerate game.ini for the updated 19-list-growth cave. Expect 59 patches, cave end 0x538, six ordinary probes plus two record hooks, four conditions and four dumps. The merged C parser, Clang ARMv8-A assembly through o2n_cave.py and seven host tests passed. Hardware replay of the 0x920dd3000 request remains pending. See [retest instructions](games/persona-3-reload/versions/262144/retest.md).

## December 19 P3R 262144 large allocation retest

- Rebuild the runtime and regenerate the 262144 game.ini together. Keep the two list guards and all five ordinary probes. With Diagnostics on, expect two additional record probes and the three-signature verification. The existing record descriptor is unchanged. The new allocator probes compare unsigned w1 and x20 against 32 MiB and show four matching hits each. Filtered register dumps now include a frame walk with Diagnostics on.
- Search for `MapPhysicalMemory large:` (first 24 requests of at least 64 MiB, then 24 size transitions) and `MapPhysicalMemory watermark:` (first peak at or above 3584, 4096 and 6144 MiB). These samples do not change admission. See [the test procedure](games/persona-3-reload/versions/262144/retest.md).
- Generated game.ini parsed on the host with 48 options, 317 swaps, 56 patches and three probe conditions. Threshold, mask, synthetic quota and crossing checks passed along with the list, record and lazy physical tests. Switch build and hardware captures remain pending.

## December 19 P3R 262144 external Scene_AddLight sample

- Independent third-party capture only. Firmware 20.5.0, runtime `1dc147d0cbefdc43`, 540 MiB pool, game main `d6c415c3d1ff71490b10784f46ec5c2a`. `last.log` lines 12173–12220 and 12317 report a read of 0x2e after 17944 presents. The logged words match the local main. Scene_AddLight → main+0x2aa9c24 → 0x2a78c0c → 0x285e1b4 → 0x289c890 → 0x289c744. The load at 0x289c698 took x28 from record +8. x26 was zero and x27 was 0x18c0, the first of 99 64-byte records. The earlier 26812-present sample has the same symptom. Neither observation identifies the first bad write. No UE reserve, commit or oversized first-list hit. The original OOM routes still need hardware runs.
- Data flow in main: 0x2a3fcac forms the source pair. 0x2a4c11c initializes node storage with count 0 and capacity 256. The record table is at tree +0x50, stride 0x4010, with external/count/capacity at +0x4000/+0x4008/+0x400c. 0x2a4bd64 and 0x2a4bf04 increment count before 0x2a4bf44/48 copy 64 bytes, then 0x2a4bf58 publishes a backlink. Removal at 0x2a40a60 moves the tail, decrements count and updates the moved backlink. Splits reinsert records at 0x2a4bec0, merges copy at 0x2a4c540, destruction frees external storage and the table at 0x2a75060/70. The preceding 29/256 cannot be taken for this node's header. Confirm the table pointer and current node header before inferring inline storage or a race.
- The block had compress then restore events. 450 MiB free at stop, low 360 MiB, zero failed physical maps and zero reported compression or GPU errors. No per-stage contents in this capture. Host interleaving independently reproduced a remap clearing out bits during zero-page publication. Physical zero and kept runs now take the physical owner before pause, and a barrier precedes peer wakeup. No evidence that this race caused the scene failure. Hardware coverage still needed for concurrent service accesses, true kernel permission changes and writes after resume.
- Local diagnostic build `89bdc6fc72f06dddd7a519f29fcd7d9c67c441b3` and paired profile fragments are in `build/scene-audit-94rsd5gj/P3R-262144-record-trace-89bdc6fc.zip`. Repack locally and keep both existing list guards and all three probes. No installation or device access. With Diagnostics on, verify ExeFS 262144, main ID and three words, then look for the two filtered probe installations and `zram audit`. `record_trace` samples the first publication at 0x2a4bf4c and a null object at 0x289c69c without modifying the fault instruction. Compare first put/save/decode/copy/resume pairs and current values with matching block and sequence IDs. A relocated array, same-address reuse, a missed registration, a busy owner or an evicted hash can leave gaps. See [the profile guide](docs/profile.md#record-diagnostics) for the optional hold control. Keep the same external device, route, settings, overlay and save across paired runs. Retain each capture separately. No claim of hardware resolution.
- Strict C11 passed 74/76. Unchanged failures are the PACGA assertion and host-only slotmap wait_storage compilation. ASan/UBSan copy fault injection plus 20480 cycles, physical publication rollback, SD staging, synthetic record snapshots, 32 filtered ARM64 branch cases, the 216-case list matrix, 33 cave checks, translator TXQ component 2 and the runtime link inventory passed. These tests do not measure console timing or prove the first record's provenance.

## December 19 P3R 262144 first post-deployment capture

- The first post-install launch is confirmed. Read-only DBI collection in `build/p3r-retest-8cb11lig/capture`. Both reads of `last.log` matched. `prev.log` is byte-identical to the pre-install log, and the SD configuration matches the deployed copy. Version 262144, 600 MiB texture pool, both guards applied, three probes installed, 56 patches, cave 0x3b8, 209 words, 19 branches (last.log lines 18–23, 68, 154–161, 226–227). Runtime `1dc147d0cbefdc43` differs from the previous `9193927d45fee475` despite the same main build. Do not attribute differences to the SD patch alone.
- At least 10200 presents (line 8545), at least 355 s from entry to the last explicit frame uptime. No list reset/growth messages, qualifying first-allocation hits, UE reserve/commit hits or svcBreak in the captured log. The last summary is the default written at entry, not an exit diagnosis. Same-boot freeze snapshots cover frames 0 and 4 only. No matching title report in the SD crash/fatal indexes. Neither the exit mechanism nor the two original failure routes is verified. Retest the original scenes beyond 20539 and 33323 presents, separately at 600 and 540 MiB.
- Last memory sample: 210 MiB free, minimum 136 MiB at frame 8908. 56269 maps, 0 failed, 1 succeeded after a wait. No logged ZRAM store, guard, slab SVC or card I/O failures. The 17 complete windows through frame 9762 averaged about 28.7 FPS. Frames 9278–9762 averaged 41.3 ms, with 40.8 ms GPU busy and a live scene size of 960x540 (lines 8052–8066). This is evidence of a GPU-limited interval, not a GPU crash.

## December 19 P3R 262144 SD deployment

- Supersedes the earlier no-install status. Verified the original DBI device against the prior backup manifest. Two reads of the top game.ini and both settings files matched. The version directory had no game.ini. Staged and verified both diagnostic files, then activated and re-read them. Each is 40772 bytes, SHA-256 `bddf8f1301436e5b62c2bb142241c1a91ca3161a8a2d535e3541977027f1fd2f`. The extra line versus the clean package preserves the existing retail handheld clocks. Personal settings still match byte for byte, with the 600 MiB texture pool selected. No NSP, runtime, Settings app, other game, saves or NAND changes.
- The old 38931-byte top configuration is retained on SD as `game.ini.before-diag-kgo8tlmx.bak`. For rollback with the game closed, remove the added `updates/262144/game.ini` after verifying it is still the installed diagnostic version, then restore the original top file. Otherwise version repair can reinstate the new file. Local backup pointer and readbacks are in `build/p3r-dbi-kgo8tlmx`.
- The log at readback was unchanged from before deployment (54 patches, 0x294, 139 words, 14 branches). **No post-install launch or gameplay verification yet.** Check the next fresh log for 56 patches, 0x3b8, 209 words, 19 branches and the probe sites below before drawing any conclusion about the crashes.

## December 19 follow-up and P3R reservation diagnostics

- The current review totals are 17 code fixes with host coverage and 15 open items. See [the updated review](Ounce2NX-final-review-20261219.md). Windows Python passed 295/295 with local FE input enabled. Host C11 passed 73/75. The existing `slotmap_nvn` compile error and `pacga` encoding assertion remain open. Earlier entries below describe their own snapshots.
- Queue scratch now retires on a same-queue fence recorded after submission. Ten size steps used six allocations. The stress fixture released 590/590 blocks. A full queue of 64 outstanding replacements can temporarily reject growth. Check GPU lifetime on device. Settings stage both files and preserve both legacy backups until commit. On seeing `settings.ini.o2n-pending`, open Settings to recover before deleting individual files. Windows and Linux failure injection passed. Still check Switch storage and real interruptions.
- Rebuild Fire Emblem shaders with the updated profile before deploying. The same 385 mappings now use 139 new unique destination keys across 223 rows. Strict clean compilation and the incremental run both produced 296/296 identical replacement modules. The separate three stock-key overrides still need their own build integration (R16). Check the active fix pack, matched runtime and Settings, and compare visuals on hardware. P3R writes all 317 outputs including 17 verified cache hits, with 270 delta and 8 balanced entries.
- P3R 262144 latest candidate is [the diagnostic SD ZIP](build/p3r-diag-qwih1iyf/P3R-262144-list-reserve-diagnostics-SD.zip). It should show 56 patches, cave 0x3b8, 209 words, 19 branches and three probes. Both original captures lack the guard. Keep backups and personal settings. Retest the same routes with 600 and 540 MiB past 20539 and 33323 presents. Watch for missing draws after a pass reset. Neither candidate has device acceptance.
- `UE reserve` at main+0x1826828 logs the class in x21, candidate start in x22, span in x24, end in x27, bounds in x9/x8 and allocator fields at x19+0x28. `UE OOM` still checks commit at main+0x183a3e0. At main+0x2b0c4b0 only actual requests above 128 KiB log x1 and the list header. A guarded growth logs the pre-fallback `would_bytes`, Num and Max. The range length passed to the fatal handler is not the allocation size. No installation, personal configuration changes or device writes.

## December 19 review repairs and second P3R crash

- The 13 high-impact review items have code changes and host checks, not device acceptance. Deploy matching runtime, Settings and host tools together: Fire Emblem now needs 385 swaps (limit 400). A `shaders.publish.pending` journal blocks boot until a full pack retry recovers or finishes the transfer. Do not update a running game. MTP reads back content; allow temporary space. Older NSP records without a digest need rebuilding for desktop validation.
- Ordinary low-memory ZRAM readback released only the third spare in the two-record test. The restore itself still spends one credit. Failed lazy-store unmaps quarantine pages until exit. Persistent peer resume failures request a stop. Verify these paths on hardware. Windows Python 285/285; host C11 71/73: `slotmap_nvn` lacks host `wait_storage`, `pacga` fails its exact zero-destination encoding assertion. No weakening of either test. GPU queue scratch still rejects the tenth increasing allocation in the host stub.
- Second P3R 262144 capture: the complete break is in `prev.log` (33323 presents, `texpool:540`, runtime `9193927d45fee475`). The latest `last.log` has no terminal report. Both loaded 54 profile patches, cave 0x294, 139 words and 14 branches: **no 19-list-growth**. The candidate should show 56, 0x38c, 198 and 19 respectively. The 216 append states are now a permanent Unicorn test. No deployment or device retest.
- Both breaks reach the first external render-list allocation. The new return chain uses main+0x188a340 / 0x1826618 / 0x1826844: reservation end above the allocator bound, before the older commit check. The existing main+0x183a3e0 probe cannot observe this branch. Capture requested size, proposed start/end and bounds, plus list count/capacity before inferring exhaustion or corrupt growth. Do not assume the 48 GiB default was entirely consumed.

## December 19 Persona 3 Reload 262144 candidate

- Runtime `9193927d45fee475` stopped after 20539 presents with `texpool:600` active. The stack reaches the UE commit limit check during the first external allocation of a render list. The log lacks the requested size, UE balance and original list counters. The source of the abnormal allocation is still open.
- Version patch `19-list-growth` checks the 256 inline slots before append and bounds the first allocation. An invalid count restarts just that pass, which can omit some draws for one frame. The patch leaves the UE limit, external lists, texture pool and runtime unchanged.
- All 55 expected main words matched the local module. The host checked both hooks, branch reach and 29 synthetic AArch64 states. No device test yet. Back up both game.ini files and keep personal settings. Retest the same route past 20539 presents and look for `render list reset`, `render list growth` or `UE OOM`. On the first OOM probe hit, capture x19 and the three counters at x20 + 0x20.

## December 19 Phase 20 PRAGMATA and Raiders

Runtime v0.1.6 candidate `7efbb2ca781483df0e2c6f4d19a8645c66a9f200`. Reinstall both wrappers and update the SD fix pack for PRAGMATA. No device test yet. Keep personal settings.

### PRAGMATA

- The complete Round 19 journal covers q1 list 3787 and q2 list 9990. Dispatches 394016 and 394020 used `8ccc5ad89181ea36` and `9d5de89b049f5915`. The first unfinished dispatch 394030 used slot 98, `0be0e552f40caf19`, groups 128 by 1 by 1. The later dispatch 394039 uses `12a52b683eec95c1`. The patch keeps the 855 prior entries and the upload flag, adding 17 loaded compute programs translated in window mode. Verify the faulting key loads from fix.
- The read used a CPU address at pool 300 offset 0x3f8000. Row zero means the last page was missing at table build even with the expanded GPU range. The first two omissions were CPU and identity aliases of one 2 MiB block beyond both windows. The entry count was not the cause. The shader can reject missing rows but cannot recover their data. Check the new hit and GPU address fields. Do not assume the first omitted block is pool 300.
- The warning counts watched writes before bind conversion. Slots 45, 47, 48 and 39 converted at present 71. The byte edge proxy rose from 643661 to 728244 across mixed formats and cannot establish orientation. The 12 old sample reports repeated a single binding. Compare the new generation-deduplicated fragment bind records, unflushed slots, per-slot edge proxies and buffer range probes. Init swap 1 indicates exchange and 2 indicates reuse. The old 58285 non-texture records conflated shared buffer ranges and unmatched destinations. No speculative conversion of shared buffers. Splash correctness remains unverified.

### Splatoon Raiders

- Round 19 reached 2115 presents with eight failed maps. The aggregate 1988 failures tracked 2042 slab guard denials with zero slab SVC or card errors. A store needs RAM before FIFO spill. The card held 33003104 bytes after 2883 spills. Early packing now bypasses the FIFO age delay below 384 MiB and allows up to 12 writes per idle tick above or at 64 MiB within the existing 1.5 ms soft budget. Monitor failed stores separately, guard denials, staged reads, free memory and frame pacing. The 16 MiB remap reserve is unchanged.
- With texture size 128, rejected storage totals were 2107 single-level textures (869950464 bytes), 33 shape rejects (215351296) and 25 NPOT (97668096). Pool 661 still owns a live 11000 by 8000 image despite no recorded draw. The 78-layer arrays and pool 320's two live BC chains have no verified safe cut. No new eviction or trimming. These counters measure creation traffic, not additional recoverable RAM.

## December 18 Phase 19 PRAGMATA and Raiders

Runtime v0.1.6 candidate `1900a2c8efdf6e70cd3cab813d7dd60e75741165`. Both wrappers need reinstalling. Keep the existing personal settings. The generated Raiders profile defaults remain 320x180 and texture 128. Hardware results are pending.

### PRAGMATA

- Dispatch 457978 named compute key `5318516d206dba46`. The fault address was a CPU pointer at pool 205 offset 0x3f4000. The two lost raw entries at line 1959 predate the replacement pool at 2006 and its 4 MiB GPU mapping at 2015. The old log cannot identify those entries. CPU aliases now enter the table first. Check raw window misses and the expanded pool last-page row. The two 4 GiB windows and once-per-present table rotation remain limits.
- The 855-entry fix pack adds this compute key and the three nearby raw-load compute programs `251426e9d44fd558`, `b0b8f2f4bf044490` and `8c48c7ffd257c63d`. All 851 existing entries match, including the upload tag. Replace the SD patch pack as well as the wrapper.
- The uploader checks backing spans before exchanging sectors through a pitch address. A pending upload may be consumed at a same-queue sampled bind only with complete coverage and revalidated ownership. It expires on intervening dispatch, copy, common draw operations or present. Check the early sample logs, terminal counts, late records, splash text and logos against Phase 18. A queued record alone does not prove conversion.

### Splatoon Raiders

- Eight failed maps requested 4, 32536, 16, 12, 28, 12, 72 and 32 KiB. The second saw 2 MiB free. The later null read at main+0x15a69b0 after 2557 presents does not prove which allocation failed. Two placeholders remained unhealed.
- At the first failure ZRAM had 46 MiB of slabs, no spare slabs, 846 guard denials and no slab SVC errors. The final counts were 1158 denials, 1054 compression failures, 910 lazy restore failures and 839 lazy store failures. Card I/O had zero errors. With early packing the supervisor can write up to six records per tick below 512 MiB, checking a 1.5 ms soft limit between writes and yielding to demand. Compare free space and spills at the first failure with 1563 spilled chunks. Preserve the 16 MiB remap reserve.
- Host BC layout tests reproduce the 71558144 and 15919104 byte chain totals in pool 320. The runtime supplies storage size from its own layout. No independent source mip offsets were available. NPOT trimming remains disabled. The 4096 bucket records traffic before filtering. The DSP peak 0x200bbbf covers only startup, so the 75 MiB audio heap remains unchanged. No measured memory saving or crash fix yet.

## December 18 Phase 18 Raiders and PRAGMATA

The v0.1.6 candidate on the current c429711 working tree is `add7c658767b92356429432b5ea6d57e6e629586` (boot prefix `add7c658767b9235`). The build history script describes the nearest Git tag. Both the runtime header and app version specify 0.1.6. Only the two requested wrappers were packed. No deployment, commit or push.

### PRAGMATA

- List 3054 wrote an eight-byte header at 0x100 and ten buffer rows at 0x108. Row six addressed the last 256 bytes of pool 81 on the fault page. The old prefix check missed every row. Replay now validates the shifted compute array, translates a private copy and preserves the header. All 22 push packets across both captured lists passed the host test with synthetic GPU mappings. Check the dispatch using `12a52b683eec95c1` and subsequent work on hardware.
- The tagged uploader needs bank 4 only from group 2048 onward. The 19-group example fits bank 3 exactly. Its first record is a fill. The old capture gives no positive conversion evidence. The runtime now accepts the image access flag on otherwise eligible tiled virtual images and logs shader activation and upload counts. Verify the SD fix pack against SHA256SUMS because it takes priority over the embedded copy. The rebuilt 851-entry pack matches Phase 17. Check for matched dispatches, eligible records, converted batches and the actual splash picture.
- Four missing keys have explicit mesh headers with SPH 000c0481. The other four occupy the mesh slot of stage mask 0x82. The old normal log stopped after four identities. The new limit is 16. Check the remaining headers on the next run. No recoverable ordinary stage was identified.

### Splatoon Raiders

- R6 logged one failed physical map versus eight previously. At frame 1427 submits and presents had drained. The supervisor sampled prescan at 300 ms and other work later in the two-second gap. Map and restore counts are cumulative wait notifications. One own-memory pass made 17615 queries for zero whole zero chunks. With card spill configured and less than 96 MiB free, supervisor scans now give the heap and physical ranges separate 8 and 4 ms soft budgets and retain the failed-map fallback.
- Slab growth hit 3740 guard denials and zero slab SVC errors alongside 3652 ZRAM failures. Lazy compression separately counted 1381 restore and 402 store failures. Spill processes individual compressed records on supervisor ticks. There were 930 spills and no card errors. Check stall duration, failed maps, minimum free, spill progress and placeholder healing.
- Pool 315 already returned 87232 KiB. Pool 320 lacks verified NPOT source offsets. Pool 661 is a single-level ASTC 4x4 sRGB texture with a live descriptor. Preserve both. The earlier creator run had 11 placeholders and no successful heals in 30 attempts. No draw trace ties these to the skin. Compare skin, eyes and silhouettes with the R6 personal settings preserved at 640x360 and texture 256. The generated profile defaults remain 320x180 and 128.
- Both wrappers passed extracted NSO and NPDM reservation checks. Patched uam, link inventory, 29 general-register objects, 14 strict and sanitized C tests, and 260 Python tests passed. Hardware validation remains open.

## December 18 FE and P3R candidate 16211dd9

Keep this work separate from the Raiders changes in the main checkout. The tested source baseline for compilation was `71ad164908db971f` in `build/velvet-09589o0d/final`. The isolated candidate is `build/passes-zf_n9j97/final`, Build ID `16211dd95c762bdd`, NSO SHA256 `6a26ff641aa3be38cd4bc7d1310ea322729c60727e49e8553bc4319453f07da4`. Preserve the ignored build directories. To reconstruct in a separate clean checkout of `154583f`, apply `build/passes-zf_n9j97/passes-on-154583f.patch` alone. The smaller `passes-on-71ad1649.patch` applies to the isolated baseline only. Neither patch includes this handoff or the other ongoing work. No commit or push.

### Deployment and evidence

- Both installed wrappers were exported twice and all three NCA hashes per game matched `71ad1649`. The seven SD files matched both reads and the previously verified packaging inputs. The complete backup folder is `Ounce2NX-rollback-71ad1649-g9jpwf2g` in the local package output directory. Ignore the incomplete `j5roizcx` attempt. The candidate directory's `backup-path.txt` points to the completed backup.
- Both ZIPs and the `titles` directory are in `build/passes-zf_n9j97/tmptrt5s9wu`. Both DBI SD installation uploads succeeded. The same session still listed the old sizes. On reconnect check FE 2689752 bytes and P3R 2673368 bytes, then verify both first log lines against the full new Build ID. Do not immediately export a just-uploaded NSP. Space MTP calls by three seconds. No SD settings were changed.
- The latest logs downloaded before upload matched the old `1b81399073059037` runs byte for byte. No new hardware timing or visual validation is available. Prior P3R summaries ended at frame 7276, before the final slow frames. Neither the clock nor the Velvet Room has a verified frame marker. FE frame 483 mapped 1055 blocks in 634 ms and spent 889 ms on 304 reads. The 717 command exclusions belong to the whole window.

### Changes and next hardware checks

- `scene_stretch_find` now rejects partial writes, blending, clipping, discard, multisampling and shader image or storage buffer use before changing the viewport. Existing producer, depth, descriptor and format checks still apply. Local analysis found screen-coordinate dependencies in `0b0dcd934d3ee178`, `871b30ec40a639db` and `b52ef19d45f1e0f6`, with integer fetches in the first two. No new reduced-resolution pass, shader replacement or occluded draw removal was enabled. Do not infer UI ownership or safe scaling from target dimensions alone.
- For a separate P3R capture use `draw_timing = on`, `log_level = info`, `diagnostics = off`, then restore timing to off. Record the clock and room separately with frame markers or timed captures. Correlate `GPU sample` top four intervals with `GPU coverage` top twelve fragment groups by frame, shader and pass where available. Group totals can span different states. Only the peak mark describes the logged slot, viewport, target, blend, depth attachment and display flag. A full candidate is a heuristic. Inspect text edges, portrait alpha, UI and transition alignment against baseline. Treat sampled frames as instrumented.
- `5603441cee0facd1` transforms vertex color and passes alpha through. Inspect repeated blended coverage. `4ebcf1b0b0518298` has many texture reads. `f245be5abd12fc53` writes six outputs and the previous log already mapped it to `cb19468c38e70680` under the fast G-buffer option. Confirm the active replacement before tuning.
- `o2n_gpu_pretrim` permits a CPU batch of at most 16 MiB with an 8 ms soft deadline, at least 64 ms after a previous batch or regular pass, on fresh burst hints with at least 96 MiB free. Compare `GPU pretrim`, minimum free, backing failures, placeholders and pause totals against frame 6998. GPU retirement and the 16 MiB fault reserve are unchanged.
- `range_get` prunes impossible suffixes of the mapping list. This does not merge command memory. `o2n_heat_defer_hash` defers early hot revisits and requires a new comparison before saving. Check `range suffix skips`, `heat deferred hashes`, five-second refaults, nvmap creation, RomFS hits and visual integrity. Read-ahead remains 1 MiB.
- Final verification passed 26 strict host programs, 20480 ZRAM cycles, 20480 range comparisons, 128 overwrite combinations, 31 caves, patched UAM and runtime link-map checks. Rebuild using the isolated source and the same external dependencies. The local `compile.sh` helper assumes the repository root and a log label.

## December 18 Raiders shader RAM candidate R6

The goal is lower resident RAM. Keep the original v1 `shaders.pack` (267642256 bytes) active. Leave `shaders.r5.tmp` inactive. The R5 disk compression experiment is superseded. No shader pack swap is pending.

### Deployment checkpoint

- After reconnect, the original DBI device listed 2635480 bytes, matching the R6 package. No repeat install. SD `game.ini` was staged, verified and activated. The 2699-byte readback differs from the old file only by `shader_memory_compact = on`. Both personal settings files matched their backups byte for byte (640x360, texture 256, Catmull-Rom Sharp). The original v1 shader pack stays in use.
- Do not rerun activation. The prior INI is retained as `game.ini.before-de1aabf2.bak` on SD and the R5 wrapper and three INIs have verified double backups. Restore the previous INI to disable compact mode. Next, check the actual boot ID `de1aabf2965aa322` and runtime metrics after the user retests.
- Source changes are uncommitted on main. As in R5 the isolated candidate uses 154583f plus `build/raid1218/r6/runtime.patch` applied to a clean archive, plus the two untracked runtime headers `src/runtime/lzram_review.h` and `src/runtime/shader_memory.h`. The local `tree` and `verified` marker under that build directory identify the exact build and external double backup. Neither the build directory nor private game data belongs in Git.

### Evidence and next hardware check

- Last measured boot `effade33aaeeae77` at 360p and texture 256 reached 3229 presents, 14 failed physical maps and the same null read at main+0x15a69b0. All four lazy restore buffer releases recovered a mapping. The 41 loaded keys matched 33 graphics modules with zero scratch and eight compute modules with 2048 bytes per warp. The original queue reserved 32 MiB for main and 2 MiB each for four secondary queues. The first code block was 4 MiB for 108800 bytes of code.
- R6 uses a 2 MiB main scratch allocation and a 512 KiB initial code block. Expected initial reduction is 33.5 MiB for that workload. Large graphics programs can allocate a separate full 3D scratch block retained until queue teardown. This can cost 2 MiB above the original main allocation after expansion. Compute keeps its existing dispatch tiers. Allocation failure can skip draws. The expanded 3D binding and its synchronization have not been exercised on hardware.
- The prefetch worker compresses eligible raw entries in RAM with LZ4. Loads decode outside the prefetch lock and fall back to reading the original pack. Host round trips matched all 27195 entries. The 41-key sample went from 119928 to 62797 payload bytes, unrelated to total resident savings. Four C suites, 260 Python tests, runtime build and license map passed.
- Confirm the new boot ID, `compact shader RAM`, queue 1 at 2048 KiB and `shader code block 1` at 512 KiB. Check `shader RAM prefetch now`, `expanded graphics scratch`, allocation failures, skipped draws, GPU timeouts, physical map failures and whether the player instance is still null. Save the new screens and compare the character scene if reached. Hardware savings and crash recovery are pending.

## December 18 Raiders player initialization

Both 540p/128 crashes have a null first player resource at object offset +0x20. The first call at main+0x15a63f8 stores the result of main+0x2546ca0 there. Capacity checks, name selection and the downstream constructor are distinct possible failure points. Texture reads do not prove object construction. No game instructions changed.

The direct heap now uses up to four unused tail slots for a bounded retry on failed restore mappings during early packing with hot backoff. A first restore stays protected through the following lap. Compare RAM restore buffer releases and recoveries, repeated restores, failed physical maps and the player initialization path with the previous run. Host checks covered nine C suites, a threaded restore test, simulated slot failures and 258 Python tests.

Candidate `effade33aaeeae77` built on the same isolated baseline and passed the runtime map check. Double backup verified, SD install transfer completed and three configuration files matched. The later 360p boot confirmed this candidate. See the R6 checkpoint for current deployment state.

## December 18 P3R profiling and FE read-ahead

The isolated `71ad164908db971f` candidate protects active RomFS windows from one-off reads, responds to two consecutive severe overloads within the existing dynamic size bounds and logs the top four timed intervals per sample with viewport and target dimensions. The local delta is `build/velvet-09589o0d/velvet-on-1b813990.patch`. Both DBI uploads returned success after a busy error on the first P3R write. Listings retained old sizes. Check boot IDs before evaluating performance. Sampling was restored to off and verified.

On `1b81399073059037`, 49 timed P3R frames were summarized through frame 7276. The log reached at least 7307. Frame 6998 had 16 MiB free and 187 ms of reclaim pauses. Frame 7281 had 56.1 ms GPU busy. Neither scene has a precise frame marker. Avoid assigning the final mixed window to one scene. FE log was unchanged.

## December 18 Raiders memory retest

At 540p and texture 128, `fd5fdccf19a7fc94` reached 2677 presents before a null read at main+0x15a69b0. Free memory hit zero at 1108 presents before the first lazy compression lap. Two of 32 failed pool restores were shader pools followed by invalid shader addresses. Causality for the final crash remains open.

Candidate `5b1390842a10a015` uses the previous isolated 154583f baseline with the Raiders changes from main and `src/runtime/lzram_review.h`. Early packing revisits ordinary heap samples after 250 ms within the existing slice budget. Nonfault restores may trim one surplus empty slab for a small shortfall and recheck the 16 MiB reserve. Compare pool failure reasons and RAM compression detail on retest. Eight host C suites, 258 Python tests and the runtime map check passed. Double backup verified, transfer completed, three SD files unchanged. After reconnecting, DBI listed the expected 2633944 bytes instead of the old 2632920. All three SD files matched both backups. No reinstall needed. Boot confirmed `5b1390842a10a015` at 540p and texture 128. After 2825 presents the same null read recurred with matching first 12 main frames. Pool failures fell from 32 to 6, including two shader pools still failing. Of 2406 unsuccessful attempts in those six pools, 2394 hit the reserve guard. Failed physical maps rose from 9 to 19. Lazy compression reported 6905 restore failures and 653 store mapping failures, no store exhaustion. At frame 1290 present age exceeded 10 s with static RomFS reads, active reclaim and no recorded kick or fence timeout. Check restore pressure and allocation failures before attributing the null object to any one pool. Screens still show the loading background.

## December 18 isolated runtime testing

Both games booted `e8f4ecc3032b0649` on hardware. FE averaged 22.05 FPS with six stalls over one second. P3R averaged 28.29 FPS with five unsuccessful backing retries and two recovered placeholders. These runs cover different scenes. Earlier hardware status below refers to the time of integration.

The isolated candidate `1b81399073059037` adds resident range batching and rejection counters, range demand forecasting, bounded recovery for small deficits, emergency scan budgets, pressure-sensitive heat protection, historical wait sites and opt-in draw profiling. The source delta lives in `build/perf8-fpd2dyqf/perf8-on-e8f4ecc3.patch` locally, separate from main. Preserve it before clearing build output.

The runtime build, 25 host checks, link map, patched UAM and 31 caves passed. Both DBI transfers returned success after verified backups. After reconnection both installed sizes matched and both logs confirmed `1b81399073059037`.

FE averaged 19.92 FPS across 2395 summarized frames. Frame 483 still mapped 1055 blocks in 634 ms. P3R averaged 28.66 FPS across 6309 frames with three failed retry sequences and one healed placeholder. Its frames 3984–4509 reached a maximum reported viewport of 1920×1080, without a scene marker or per-draw timing to identify the clock background. The earlier sustained 17.83 FPS window on `a033ace6` reported 864×486 throughout. Enable draw timing only for separate profiling runs.

## December 18 upstream v0.1.6 integration

The pre-merge snapshot is `7d917bf` on `backup/local-before-v0.1.6`. Upstream `d42c9c4` adds DLC images, versioned Pokopia profiles, experimental Mewgenics support and scheduling options. The merge retains the fork’s asynchronous card reader, freeze reports, PACGA and partitioned rewrite cache. Heap-free batches skip compressed and busy chunks. The fork’s lazy heap still declines alias mode. The GPU-first window applies to ordinary new lazy faults. Pinned faults retain the fork’s separate restore path.

Offline checks covered 258 Python tests, 36 C11 programs, 31 cave sources, both Windows UIs, Switch Settings, the game runtime and its link map, translations and translator self-tests. The candidate UAM patch produced the same patched source tree as the fork patch, so the existing `6cb043dd33bf0018` compiler ID stays valid.

No merged build has run on hardware yet. Check DLC reads alongside the base image, GPU block reuse and memory pressure in Mewgenics, then compare FE and P3R against the December 17 logs. The earlier ZIPs remain pre-merge builds.

## December 17 follow-up 8a2f4271

Both games ran 135fdf8d. FE frame 1751 showed 37051 supervisor iterations in 691 ms with no new GPU submissions. The previous card path reposted its own wake bit. Candidate `8a2f427172ecf08b` removes that loop, adds conditional refault protection and collects CPU ticks even when register capture is busy. Offline checks passed. No device run of this fix yet. Historical notes below predate the latest tests.

## December 17 candidate 135fdf8d

Build `135fdf8dc0c062b7` supersedes the tested `c2e40008` for the next hardware run only. The clean devkitA64 game build, patched uam marker, runtime library map, 27 host programs and both archives passed offline checks. No console run yet.

Watch for the asynchronous card reader startup line and CRC or cancellation failures. Keep the 640 MiB P3R texture pool. Test FE resume, queue starvation, loading and audio separately. A successful fence sample covers only its observed wait. Renderer replies do not carry mixed output PCM. Neither the final FE freeze nor the reported volume loss has a confirmed cause.

## December 17 hardware follow-up for c2e40008

Both games ran build `c2e40008f9731502` on firmware 23.5.0. Neither wrote a final report. FE reached a complete window ending at 6027. Frames 566 and 3627 ended within 2 and 26 ms of resume messages. At 1905 submissions stopped temporarily while supervisor and card work progressed. Fast refaults within five seconds reached 638/1012, above the target. P3R reached frame 31813 with a 640 MiB texture pool and 183 MiB minimum headroom. The earlier allocation failure chain was absent in this run. Matched-route validation remains open.

Use the [current retest checklist](TODO.md) for matched-route comparisons.

## December 17 dual-game freeze and thermal sampling candidate

Runtime `c2e40008f9731502`, NSO SHA-256
`ed17402e1fce88a4c91bb60f60df801038ecfe287564e05b59a579209da83c90`.
An isolated devkitA64 build, patched uam, license map and 16 strict host
programs passed. Hardware validation is pending. The old FE run reached
2122 presents with 903 physical ZRAM faults, 723 within 5 s and 880 within
30 s. No snapshot records the final 0% GPU interval. Use info logging and
collect all four freeze-*.txt files before restarting. Distinguish a lack
of new submissions from outstanding queue work. Physical-owner retry,
restore-first pre-SVC retry and wake-reason coalescing changed; check both
titles for regressions near the 16 MiB reserve. Compare the same route and
free-memory low point; below 40% fast refaults is a target, not a result.

Draw sampling is separate from replay diagnostics. For the FE MRT pass,
logical pixel key `4667d1ae128f4173` ran as `1a41de6d0035bd7d` with fast
G-buffer settings. Do not add inclusive VS and PS totals. No shader pack
was changed. The P3R failure was a separate 7.5 MiB pool restore after
400 retries in the older build. Verify a like-for-like run before changing
the 640 MiB streaming budget. DBI was unavailable at packaging; local
rollback artifacts are not a fresh dump of installed NSPs.

## December 17 Fire Emblem memory test package

Runtime `ba6eb5c8744a6566`, NSO SHA-256
`ee49c7799b0a6ce9560c5ba59c69824bd8b5f8a4851b7a289e2fa5dd6af43f55`.
The last diagnostic run had 154 MiB minimum free, 1151 fast refaults in
five seconds of compression and 625 ms of reclaim pauses in frame 3842.
No final report was written. The quieter audio has not been attributed to a
specific path; the 192 MiB audio option is unchanged.

The test package uses the reference settings (960x540, diagnostics off).
It enables gated cold GPU pages, not eviction of live physical pools. The
roughly 86 MiB in two idle-looking pools is not a measured saving. Recheck
`memory fault retries`, frame pauses, texture integrity and audio on hardware.
The supervisor limits failed-map batches with at least 128 MiB free; this is
not a frame-wide deadline. Retained nonzero texture data no longer qualifies
for destructive failed-map top-up. Eight C11 test programs, the devkitA64
runtime build and the runtime license map check passed. No hardware test yet.

## December 17 Fire Emblem copy and lock spinning

The runtime can use graphics SrcCopy for full-surface, unflagged 1:1
RGBA16F copies after a boot readback compares all eight bytes per texel.
The probe has its own queue and verdict. A passing copy stays on the
graphics queue so the next depth copy can evaluate its draw path.
Fire Emblem enables `lock_spin = on`. The generated game INI loaded with
all 67 `bad_line` fields clear. Three strict C11 host tests and AArch64
object builds passed. All 258 Python tests passed with a locally rebuilt
ZBIC helper. The boot readback still needs Switch 1 validation.

Three Fire Emblem fragment modules were rebuilt as stock-key overrides.
The local GLSL recipe reproduced all 38 outputs across two runs.

| Stock key | GPRs before → after | Instructions before → after | Code bytes before → after |
| --- | ---: | ---: | ---: |
| `b379732fd2d58b51` | 41 → 40 | 414 → 376 | 4608 → 4352 |
| `56298d779c82cf9f` | 62 → 47 | 931 → 676 | 10240 → 7424 |
| `e8c6740ddc1bbd9e` | 63 → 47 | 341 → 310 | 3840 → 3584 |

Each module uses zero scratch and is staged in `build/fe-postopt/` for
the separate fix-pack merge. The current fix pack contains 181 zero-scratch
graphics modules and three compute modules with scratch, up to 2048 bytes
per warp.

## December 17 Phase 17 hardware candidates

Build `b9178c66bed8d3e7423e03bda18a2b134a052954`, NSO SHA-256
`20f7c3467c93ec4587f1dad94685a937428a523087121336ff0b5694b9948ecf`.
Both packaged ExeFS images match the rebuilt NSO and both NPDMs reserve
24 MiB. Install the PRAGMATA and Splatoon Raiders wrappers and sync each
title's `game.ini`. PRAGMATA embeds the revised 851-entry fix pack,
SHA-256 `abbc7b38180e8cd4a30bb98dbaba4a824eeb7474d833a91382cd484422019b0a`.
An SD copy of `shaders.fix.pack` takes priority and needs the same update.

PRAGMATA Round 16 reached 1188 presents and 70164 draws and dispatches.
The first incomplete checkpoint was queue 1 list 3539. The write to
`0x6c26dff000` used a CPU pointer into pool 158. The exact journal
contains seven compute and one graphics buffer-array write. Staging now
recognizes complete address-and-extent arrays in compute block 1 and
graphics stage blocks 1–5 when the profile opts in. It validates the
rows against live pool ranges and keeps other push values as recorded.
Replay of all 14 push records covered 23 CPU translations, 19 preserved
GPU addresses and six non-descriptor writes. Both previous per-shader
layouts remain compatible. All five missing keys are mesh stages. The
fifth key, `2fecff6cfe84677c`, is paired with pixel shader
`ca69c08036deb659`. The mesh path still needs support.

The tagged upload shader `9d5de89b049f5915` copies or fills raw bytes
from 32-byte batch records. These dispatches bypass CPU texture flush
and bind conversion. The revised pack flags it for a GPU pass that
exchanges the middle two 32-byte sectors in each aligned 128-byte
group written from CPU staging into a uniquely owned tiled virtual
texture. A host model matches the Maxwell address permutation for an
entire GOB. The Round 16 logs lack the complete early upload batches,
so the splash texture matches and the picture still need console
validation. Early packing, RAM compression, a 512 MiB SD spill store,
and five-second OOM waits are enabled for the new loading test.

Splatoon Raiders Round 16 confirmed 1571 presents, the queue 4 event fix,
and uncropped 1280×720 output. After confirming the difficulty, both
failed maps exhausted 400 legacy wait slices at zero free RAM. The
extended wait probe found 24 corrupted vector registers. The trampoline
now saves all 32 vector registers plus FPCR and FPSR before leaving the
first exception and restores them during the second. The new profile
starts SD spill below 512 MiB and caps eligible mip chains at 1024. The
sampled first-tutorial bake did not qualify for the default offline mip
trim. The 75 MiB audio pool is still sized for later audio loads.

The Raiders BC5 render-target views now use one RGBA32_UINT pixel per
compressed block. For the reported 400×240 surfaces this gives a 100×60
view over the same storage. A mismatched view previously dropped the
render-target bind and related operations. The log confirms the Chinese
font archive read and successful built-in font responses. Test whether
the repaired render pass restores the two confirmation labels and
whether the memory changes reach live 3D gameplay. No Phase 17 console
run has been performed.

The Docker runtime build with patched uam, runtime license map, 23
general-register objects, exception disassembly, 25 cave checks,
translation catalogs, 258 Python tests, and 66 host C11 tests in both
regular and ASan/UBSan builds passed. The archive checksum manifest
covers both wrappers, both INIs, the fix pack, NSO, NPDM, ELF and map.

## December 17 Phase 16 hardware candidates

Build `f3be60400bc346b067f749cfd474661f85ebe31a`, NSO SHA-256
`5757b680232462142201b32076ff5fd8e8ee259d36500ff61ed98aeb5b85d799`.
Only PRAGMATA and Splatoon Raiders were packed. Both installed ExeFS
images match the rebuilt NSO and both NPDMs reserve 24 MiB. The PRAGMATA
wrapper embeds its new 851-entry fix pack, SHA-256
`a409b70c88299c6ff35b62979ed51a0dc396950eb5cf5683a81b6e27c1b712c4`.
Sync `/switch/ounce2nx/games/splatoon-raiders/game.ini` and
`/switch/ounce2nx/games/pragmata/shaders.fix.pack`. An SD fix pack takes
priority over the embedded one. Console validation is pending.

Splatoon Raiders Round 13 reached 3139 presents. Round 14 exhausted
command spill storage, and Round 15 first spilled on queue 4 at list 32
with list 16 outstanding. Each queue 4 submit contains one event record.
Op 50 is OP_EVENT. The game emits exact waits on event tickets and
bottom-of-pipe writes on the producer. The capture stops
short of identifying the blocked list's semaphore and its producer.
The cause of the missed release and the Phase 13 to 14 change that
exposed it remain unconfirmed. Phase 16 enables ordered event publication
for Raiders. The producer drains and writes back before a command-processor
release. Exact wait semantics are retained. If it spills again, the
first spill logs the affected list's event address, value and CPU sample
with the last matching-address signals. Check progress past list 16,
the initial difficulty screen and 3139 presents.

PRAGMATA Round 15 played the AVC intro and reached frame 2080. The exact
fault payload has six buffer rows in compute push block 1. The first two
rows are CPU addresses and the first points beyond pool 114's mapped
blocks. The other four already name GPU addresses. The faulting shader
`2dcf2337efbe5b40` takes its addresses from bank 24. The
pack declares the buffer rows for that shader and `9049969788825c42`.
The runtime stages those rows with GPU addresses and can map and pin
missing pool ranges. Other push words retain their original bits. Check
the reported push-buffer mappings and whether the title scene passes
dispatch 1095967 without a GPU fault.

The upload shader `9d5de89b049f5915` copies bytes from CPU staging into
virtual pool 16. Those writes bypass CPU flush and bind conversion.
The affected UI texture ranges and pool 200 uploads remain unverified.
Match the copy destinations with live texture ranges and their mip layout
before swizzling verified Switch 2 GOBs on the GPU. The four missing keys are
mesh stages. The examined device initialization queries the NVN API
version. The mesh draw's neighboring branch rejoins the mesh call.
A classic vertex path for those passes remains unverified.

The Docker runtime build, patched uam, license map, 23 general-register
objects, both translation catalogs, 25 caves and 257 Python tests passed.
All 65 host tests passed in strict C11 and with ASan/UBSan. The event
mock covered 3139 publications.

## December 17 Phase 15 hardware candidates

Build `95c09765d2dd4f4fb4c911664b49e7104b9ca6c3`, NSO SHA-256
`6403e1eba215acf0a4670c3dba0ff01cb9f8f25a1f2bf1297944dba739c517e7`.
Only PRAGMATA and Splatoon Raiders were packed. Install both NSPs over
Round 14. There are no SD changes. Keep the Round 14 Splatoon Raiders
game.ini and the existing PRAGMATA configuration. The embedded 850-entry
fix pack is unchanged. Both extracted NSOs matched the build and both
NPDMs reserve 24 MiB. No console deployment or Phase 15 hardware result yet.

PRAGMATA reached frame 363 with 57 shaders and no GPU errors. Its movie
initializer dispatches on the decoder type. The H.264 work-buffer branch
and AV1 branch shared a rejecting hook. Result 0xfa86f (module 111,
description 2004) took the SDK abort path. Round 14 omitted the selector,
but all 89 detected MP4 headers in the base PAK advertised AVC. The
nn::codec H.264 hooks now use the linked software decoder, retain the
codec record across flushes and drain reordered frames before EOS.
AV1 remains unsupported. A private 720p sample produced 111 of 111 frames
in timestamp order after reserving two reorder slots. Check the first
decoder type, picture, EOS, audio timing and progress beyond frame 363.

Splatoon Raiders reached frame 152. The 720p crop, 75 MiB audio pool and
20056 KiB launcher peak were confirmed. The guarded service aborted in
ring_take at submit entry. No uniform staging was logged. The GPU arena
grew through 184 MiB and the queue reached the 128-block limit. Queues
2 through 5 recorded 3, 2, 1 and 0 records per submit through submit 128.
Each list previously held at least 256 KiB. The log cannot identify the
blocked queue or its dependency. Watch for the first spill per queue,
oldest list, event list and journal pause. Verify progress beyond 3139
presents and check that the backlog retires.

Secondary rings poll without a quarter-second service stall. Spill lists
start with separate 4 KiB ranges and callbacks can request full blocks.
The newest same-queue fence covers the live prefix. Timestamp ownership
replaces age-based completion guesses. A saturated diagnostic journal
can pause during spill and resume when the queue drains. A host replay
with mocked fences held 3155 lists, used 50 spill blocks and checked
abandoned recording and retirement. A permanently stalled queue can
still fill the bounded storage.

Docker runtime build, patched uam, license map, 23 general-register
objects, 251 Python tests and 63 regular and sanitized host C11 tests
passed. The AVC tests were rerun after the reorder adjustment.

## December 17 Phase 14 hardware candidates

Build `5a86444223a217497b00e8c5cdaad0255da6114d`, NSO SHA-256
`7598909baa67e363f1c26f14c4ac98d9d7d9a7a86cfe5e19868edd05e81f6e9d`.
Only PRAGMATA and Splatoon Raiders were packed. Install both titles and
replace `/switch/ounce2nx/games/splatoon-raiders/game.ini`. The PRAGMATA
INI and 850-entry fix pack are unchanged. Round 13 used the embedded copy.
An SD fix pack takes priority if present. No console deployment or Phase 14
hardware result yet.

PRAGMATA reached 45 shaders with zero missing. The Maxwell selector failure
matched the low word of a 32-byte fragment binding at records 7017 and
7046. The binary snapshot starts at record 6816 and does not contain the
faulting address. Item 4 already returns 256. Round 13 info logging cannot
establish which queries ran. Look for the new item 4 and 0x7c query notes
and uniform staging messages. The replay copies unaligned ranges on the
GPU before each use, including cached bindings and large compute queues.
Updates write the original bytes. Check for selector faults and new stalls.

Splatoon Raiders reached 3139 presents. The 720p swapchain had a 1080p
crop. The resolved mode, viewport input and both paths to the window
rectangle now use the display dimensions. Verify a complete difficulty
screen, 1280x720 crop and matching viewport. The old voice count change
affected pool 2. It is reverted. The SoundResource MiB conversion now
requests 75 MiB for pool 3. Round 13 reached offset 0x258dbb3 with a
peak active and queued span of 0x264000. Check later levels for audio loss.

The guarded service stopped in ring_take after GPU arena growth failed
and a 256 KiB command spill failed with 18 blocks live. The 48 MiB
launcher peaked at 49068 KiB. The 24 MiB nvdrv transfer now prefers
the lazy GPU arena. Look for the transfer log and compare the runtime
heap before frame one and past the old stop. The packed RomFS metadata,
tables and paths account for about 10 MiB before allocation overhead.
The 27195-entry shader index costs 435120 bytes. Round 13 did not trace
individual allocations. The card spill path saved 257 MiB with no errors.

Docker runtime, patched uam, runtime map, 23 general-register objects,
251 Python tests and 62 host C11 tests in regular and ASan/UBSan builds
passed. The config sidecar test needed remove.c linked separately.
Both INIs parsed, all 24 original words matched and the 20 display sites
were checked at 720p and 1080p. Extracted ExeFS copies match the NSO,
both NPDMs reserve 24 MiB and PRAGMATA RomFS matches the archived fix.

## December 17 Phase 13 hardware candidates

Build `fa4c47dc6891e23409190cc618de97ec8f32fa21`, NSO SHA-256
`9f122fcf78005a6ccbbcd5f64663d9efd9176719b2e5071bdde9833ef32d9fdd`.
Only PRAGMATA base and Splatoon Raiders update 65536 were packed.
Both ExeFS copies match and both NPDMs reserve 24 MiB. Install both
wrappers and sync the Splatoon Raiders game.ini. PRAGMATA game.ini
is unchanged. The SD fix pack wins over the embedded one. Replace
any existing PRAGMATA SD override with the archived fix or remove it.
No hardware verdict yet.

PRAGMATA passed Wwise and reached frame 64. Dispatch 6984 used
`0f9d239bbb488411` to store zero through the pointer at push offset
0x100. The fault binary identifies this program. Pool 6 blocks 3 and
4 both covered offset 0x14b000 before raw table construction. The
original shader bypassed that table. Verify the fix hit and writes
on hardware. Pool 16 already had a depth range. It now retains requested
page kinds across holes and replacements separately from live mappings.

The full cache scan found 28554 shaders with native global operations.
The compact override covers 748 raw keys including all observed in Round
12, small compute modules and selected direct push-pointer accesses.
Large unobserved variants remain in the main pack. Signed min and max
use atomic compare-and-swap in GLSL windows. Rebuild the translator
before regenerating. The missing PS `5367453d98983dab` matched both
hashes in another OCIO member at offset 0x94a0. The two members give
102 unique shaders. All 850 entries verified, fix pack SHA-256
`e71dc3c11fe504b8da8d572595cf1eba246bf2e793ce2bfd266644047323ca8e`.

Splatoon Raiders reached 632 presents. The wave queue count is reduced
before sizing the free list and allocating the attached DSP buffer.
Expect about 75 MiB in pool 3. Check for voice loss and later exhaustion.
The old spill error combined allocation and filesystem failures. The
alias link index alone needed about 7 MiB contiguous in the launcher.
Spill bookkeeping now has a separate hidden mapping and stage diagnostics.
Check for the 512 MiB open, spill and stage-back counts. Watch for
refaults below the new 768 MiB urgent threshold. A denied refill keeps
published credit. Spill can keep eight releasable slabs. The 16 MiB
fault reserve and 48 MiB launcher are unchanged. Single-mip rejection
is intentional. Lazy heap compression is separate from alias zram.

Docker build, runtime map, patched uam, 23 general-register objects,
translator self-tests, 251 Python tests and 60 C11 tests in normal and
ASan/UBSan builds passed. Both generated INIs parsed and all 14 original
instruction words matched. No deployment was performed.

## December 17 local shader preparation

CLI and desktop shader builds now run the selected version's or profile's
`prepare_shaders.py` after translation when sources and the fix pack leave
unresolved swaps. Generated GLSL stays in the work directory. Missing
optional swaps warn and use the originals. Unconditional swaps are required.
Use `--strict-swaps` to catch script failures and incomplete optional coverage.

Fire Emblem generated 35 replacements in memory from local translations.
The sandbox denied writes to the requested scratch folder. Six swap tests
passed with inherited temporary directory permissions. Windows blocked the
ZBIC executable and MSYS2 signal pipe, so repeat full discovery and
`make check-public` outside the sandbox. No hardware or full pack run.

## December 17 Phase 12 hardware candidates

Build `452a007ce3d8772cb6e9baf916150872043aafc5`, NSO SHA-256
`87db8ee1a94c56ef370f2b8bcac194266d0cb0a715f566e5dcafd38250a7ead2`.
Only PRAGMATA base and Splatoon Raiders update 65536 were packed.
Both ExeFS copies match the runtime and both NPDMs reserve 24 MiB.
Sync both generated game.ini files. The PRAGMATA wrapper includes the
same 70-shader fix and mapped buffer marker. No SD shader changes.
No deployment or hardware verdict yet.

PRAGMATA Round 11 shows a recursive output query on worker 697.
The event stream open at main+0x47df018 failed on the virtual output
stub. The sink returned 2 and called the failure notification at
main+0x47660bc. It queried readiness inside initialization. The 5 ms
loop at main+0x46fe120 waits for the initial result or output count
to become nonzero. Both are zero until the caller can finish. This
held up thread 695, then 690 and the two exchange waiters. The base
profile skips that failure notification while preserving cleanup and
fallback. The opt-in AudioOut bridge uses a real buffer release event.
Check for the audout stereo line, sound and bank progress. Gain is
fixed, statistics are zero and auxiliary output is silent. Bind
conversion covers the three reported late CPU writes. Watch the
unknown counter type 17 and subsequent texture loads.

Splatoon Raiders was handheld with 720p presentation. The engine
allocated 4K images independently. Twelve display size sites cover
window setup, the ceiling, CapturedLayerDrawer and Layer3DCustomize,
including level calculations. Verify actual dimensions and the
derived RenderDisplay target. All 32 recorded shaders used at most
0x800 scratch per warp. The 0xf7000 pack maximum remains a later risk.
Pool 5 had zero mapped bytes in the lazy pool report. Do not evict
opaque bindless images. Of 2589 MiB logically mapped, 775 MiB lacked
backing at the last map report. The lazy heap reached 1169 MiB.
Compression saw 11512 slab guard denials and zero slab SVC errors.
Early packing now honors the opt-in urgent threshold for age checks
and resampling. Check active budget clamps, free memory, compression,
card traffic and frame time past frame 559. The 2304 MiB budget
applies to logical game maps. Allow 512 MiB for spill. Check saved
player overrides for RAM compression and the 2048 texture limit.

Host checks covered 60 strict and sanitized C tests, 245 Python tests,
a mock AudioOut lifecycle, both generated configs and both display sizes.

## December 16 inline depth copies and colour conversion

Build `de97140e3d9eeff7` passed raw ZF32 and the control draw. After a
zero clear and 2D SrcCopy, Less left 1.0 at (1,0) instead of 0.5. The
new path writes depth through a fullscreen draw on the replay command
buffer. Each device probes the actual origin and requires exact raw,
control and Less results for 128x32, 64x16 and 96x24 into 128x32.
Look for `3D depth copy fmt=0x34 + nearest scale/depth test/Zcull passed`.

The probe retains its code and one data block with separate descriptor
slices for each queue. Replay restores the game targets, layers, graphics
state, descriptor pools, fragment texture zero and tiled mode. A
`draw-state` rejection includes incomplete bindings, stale targets,
pending queries or deferred state. Failed gates keep the existing copy
run, including the old scaled blit. Full 0x29 to 0x3f colour conversions
retain the direct BlitImage call and skip CE outside an existing run.

Nine strict C11 host tests passed. An isolated mock checked nine draws
including layer and attachmentless restoration. Patched uam compiled
both shaders and the isolated Makefile rules rebuilt both on a compiler
change. AArch64 Clang built both runtime objects with staged headers.
WSL and Docker access blocked the devkitA64 link. Bash signal pipes were
denied, so the public-tree rules were checked separately.

On Switch, check both origins, the first game draw and clear after a copy,
the two 256x256 copies, the 960x540 to 1280x720 nearest blit and the
960x540 conversion followed by depth. Compare whole passes and entry
waits with `3D-depth-copy`, `2D-copy-fast` and `SrcCopy gate` diagnostics.
No new hardware verdict or timing is available.

## December 17 Phase 11 hardware candidates

Build `1709664367887f24eb17b1c01da9e315a80cac4d`, NSO SHA-256
`0c1e0f00b997a2c36283f4bca8fae3e980ff2eea2847b7b2a6bc8645ecc090c4`. All three wrappers
verified against the NSO and 24 MiB NPDM reservation. Patched uam, runtime
map, 23 general-register objects, 59 strict and sanitized host tests, 245
Python tests, both catalogs and 25 caves passed. No deployment or console
test. The following conclusions use Round 10 only.

Splatoon Raiders update 65536 returns from graphics startup at the NVN
version gate. It accepts major 231 and minor at least 39. The old default
30 skipped the singleton store at main+0x31b87a4. The virtual startup call
then dereferenced null at main+0x31bb864. Default minor is now 39 for all
titles. Verify the next device, TLS and window setup calls on hardware.

Orbitals has a working menu over black at 30 FPS. The two replayed draws
were at present 301, before the films and far earlier than presents 7200
and 7800. Their fragment handle expressions combine words from slot zero.
The generic handle warnings for slots four and five do not prove a bad
binding. All eleven later missing keys failed uam at vertex location 16.
The wrapper includes 305 recovered vertex shaders. An older SD fix pack
would take precedence. Sync the generated Orbitals game.ini. It enables
bind conversion for late CPU uploads, a five-second OOM retry setting and
256 MiB of SD spill below 192 MiB free. Check conversion and spill counts,
the background, and memory while entering a level.

The Round 10 compressed store filled at 192 MiB. A 4 KiB map failed with
15 MiB free. The physical allocator's failure handler re-entered allocation
while holding its region mutex. Another thread held the bin mutex and
waited for the region mutex during free. Command recording was a third
waiter. The pressure changes aim to avoid this path. They cannot break an
existing cycle. Verify progress beyond frame 9747.

PRAGMATA base only. Keep the embedded 70-shader override and mapped buffer
default. Two workers spin during audio bank registration on the exchange
word at manager offset 0x1380 guarding 64-byte entries. Both insertion
and removal must release it. No owner stack was captured. The sole failed
IPC was appletOE command 321. No evidence connects it to the lock.
The supervisor now recognizes the exchange stub's surrounding instructions
and takes one peer snapshot independently of the exact PC when a worker
exceeds 90 percent CPU for over ten seconds with stable screen probes.
Check exchange addresses and peer stacks if the grey frame persists.
Five sampled pixels cannot establish whole-frame identity.

## December 16 Phase 10 hardware candidates

Build `8c11143ba08b04c4553a298bbc3739e4970254f9` has NSO SHA-256
`d8810df818964818cb30f7e2792797c226f17146f044a7e5552b0f6739b82d09`.
All three wrappers contain that NSO and reserve 24 MiB. Patched uam,
the map inventory, 23 general-register objects, 59 strict and sanitized
host tests, 244 Python tests, both catalogs and 25 caves passed.

Splatoon Raiders base and update 65536 use ExecuteOnlyMemory on main.
Switch 1 uses RX. All 24 raw LZ4 segments matched their digests. Host
load, rewrite and hook installation passed both builds. The update used
487266 of 492544 patch words including 80 graphics and 77 decoder hooks.
Check actual startup and memory pressure on hardware.

PRAGMATA regressed before the first present when the new address option
was absent on SD. Phase 10 carries the profile default in wrapper RomFS.
Explicit game.ini settings win. Check gpu_mapped_buffers on, the mapped
buffer note and the unchanged 70-shader override. AArch64 replay reproduced
the old fault and passed the corrected header write. Phase 9 shared
exchange relief remains active. Check for exchange peer reports after load.

Orbitals stopped after 937 presents. The virtual audio device query waited
in sm for auddmg:u. The SDK would abort on a failed lookup. Hooks return
empty device names and fail stream open with the SDK audio result.
The caller took its error branch in replay. Check progress and sound on
hardware. The 521 friend invitation polls after eight earlier IPC failures
ended before the stall report. BSD polling continued.

The second movie was already being read at local present 256. The 60
black grids through 299 preceded the control capture. Its triangle cleared
vertex attributes behind the replay cache, invalidating both original
draw measurements. Restore now forces an attribute bind. Check coverage
and follow-up grids 30, 90 and 180 presents after the trigger. The earlier
black interval and the late packaged texture warning remain unconfirmed
on hardware. No installation or console test was performed.

## December 16 smart barriers and depth copy verification

The supplied excerpts from build `e7aba18251f883d1` show P3R using
`gpu_target_barrier on` and FE rejecting one colour copy at `view` and
depth work at `self-test`, `open-CE` and `scale`. Both profiles now select
`smart`, verified with the SD transfer script's profile reader. The old
`f/f` masks describe which fields were set, not their values. The old
depth verdict did not identify the failed stage.

Full single-level, single-layer 2D copies accept zero counts and paired
linear/sRGB RGBA8 aliases. Effective format conversions keep their old
path. Slow view rejections show both recorded views. Standalone verified
2D transfers retain graphics ordering, tile flushes and image/Zcull
invalidation while skipping CE handoffs. Existing CE batches stay intact.

The boot test explicitly joins CE uploads and readbacks. It checks raw
ZF32 bits and a Less draw at 0.5 after a zero clear and copy, for 128x32,
64x16 and 96x24 sources into 128x32. A separate draw over a clear of 1
checks the draw setup. All checks must pass for depth acceleration.
On hardware, check the first failing stage or pixel, the two 256x256
copies, the 960x540 to 1280x720 blit and queue overlap. Compare whole
passes and smart barrier counters. No new Switch timings are available.

Missing-buffer diagnostics cache slot occupancy and report each of up
to 16 shader and attribute-mask pairs once. Render target binds skip
base-slice texture lookups and clear only stale layer registers.

Eight C11 host tests passed. AArch64 Clang compiled both runtime objects
against the staged Switch headers. The full devkitA64 link and hardware
run remain outstanding. Windows denied Bash signal pipes, so the public
tree rules were checked separately.

## December 16 FE depth and colour copies and pool ranges

Hardware baseline `828fc1d6e5ae30a9` reached 39.8 ms in FE W4 (GPU 36.6,
service 20.0). P3R W7-W8 held 928x522 at 30 FPS. These results predate
the following changes.

The sampled 256x256 depth run contains two copies. Its 3509 us entry
includes prior graphics work, ordering, tile flushes and the CE handoff.
The 2077 us middle interval includes the return acquire. The timestamps
cannot isolate transfer cost or attribute the entire stall to CE. Check
the pass time again with graphics-channel SrcCopy and with queue 2 busy.

deko3d 0.5.0 supports ZF32 through its 2D R32Float engine format on the
original depth mapping (kind 0x7b, while 0x46 is Z24S8). The boot probe
checks exact bytes, then clears the bound depth target, copies again,
invalidates image and Zcull state and verifies depth-tested writes.
RGBA8 sRGB uses two linear RGBA8 views. NVN 0x05 is R16F and 0x01 is
R8. Check each 2D SrcCopy verdict separately. Failed formats and
already open CE batches stay on the original path.

All four FE windows had zero CPU translations in pool range other.
Notes and virtual requests have separate counts. The old log cannot
establish pin exhaustion. A permanent buffer mapping now publishes
its full display-checked span or just the checked request if padding
aliases display storage. Both strict and stand-in-eligible lookups
can reuse real pins. Each start window can hold 128 immutable entries.
Check W4 against 30597 calls at 1545 us/frame. The new subset counts
overlap and report saturation after the service lookup.

Passed 21 strict GCC C11 tests and Clang AArch64 compilation of nvn,
nvn_dk and nvn_selftest. Local mocks covered 30 copy probe cases,
four concurrent pin readers and 128000 cached address lookups.
MSYS2 could not create its signal pipe. Native make check-public and
the Docker NSO build remain with the coordinator. Verify the new boot
verdicts, shadow correctness, copy counts and frame times on hardware.

## December 16 FE buffer addresses, SrcCopy and P3R live size

The matching `c1e15de8b820a82d` ELF places +0x3c700..+0x3c744 in
`cpu_pool`, with a call to `o2n_cpuaddr_in_pool` at +0x3c740. The return
addresses +0x43084 and +0x4373c lead through `game_buf_addr_slow` to
`nvnCommandBufferBindUniformBuffer`. The first bad run (`752197afb636da8c`)
and this run both log pool 1 mapped pointers and CPU-to-GPU uniform binds
at offset 0x200500. The two good runs have zero shared-grain slow calls.
Returning CPU pointers from GetAddress made ordinary binds translate them
again. Pool 1 (flags 0x22) has at least 32 blocks in its first 2 MiB.
One largest-block slot plus a single first-buffer pin missed other intervals
and sent repeated requests to the service. The shared-grain count includes
local lookups. The old range-other totals include all non-note, nonvirtual
requests without block creation. New logs count CPU translations within
that total separately.

GPU addresses are again the default. Regenerate PRAGMATA game.ini with
`gpu_mapped_buffers = on` to keep CPU header writes working. The service
publishes up to 64 checked intervals per fragmented or retireable window.
No unchecked padding, display-only blocks or stand-ins enter this cache.
The block stays pinned until pool destruction, which frees the window
tables. Cache misses and allocation failures use the existing service path.

FE slow copies at 348x28 and 41x53 used CE despite matching RGBA8 block
images. The logs omit the views, rectangles and overlap checks. Explicit
identity base views now use the same defaults as the boot readback.
Inspect `SrcCopy gate` and view masks on hardware before relaxing any
other constraints. Depth and open CE runs keep the existing path.

P3R W5 averaged 26.1 ms GPU plus 7.4 ms estimated overhead. Limiter sleep
was already removed. The old late-frame estimate decayed by only 1/32
on timely frames. The filter now requires consecutive late frames, caps
samples at 1/8 budget, halves on timely frames and resets on hitches.
Eight frames below 89% restore one step. Three over 95% still drop quickly
toward 91%. Check the floor occupancy and frame pacing on hardware.

Verification covered 20 strict GCC C11 tests and a mock service running
the actual address functions for 32 buffers over 1,000 iterations. Clang
compiled the AArch64 NVN and boot objects. All 25 cave outputs matched
using Clang with the project checker. A Python public-tree scan, byte
checks and git diff --check passed. Python discovery hit Windows temp
permissions. With workspace temp directories 235 of 244 passed and all
nine remaining cases passed separately with a rebuilt host decoder.

No final NSO build ID yet. The intermediate build
`011fa9e799acd12cf0428372474d432bfba27f2f` passed the runtime map license
check but lacks the final cache and diagnostics. Windows denied Docker
and MSYS2 pipe access. Rebuild with patched uam and devkitA64, rerun the
map check, make check-cave and make check-public, then compare FE bind
and range counts and P3R resolution on hardware.

## December 16 FE copy and pool ranges

Build `752197afb636da8c` logged 24 slow runs. Queue 2 was pending at CPU
replay in 19, complete in three and unknown in two. Two had timed overlap.
The CE semaphore belongs to the submitting queue. Preemption is unproven.
Check the new RGBA8 SrcCopy startup readback and `2D-copy-fast` / `CE-copy`
counts on hardware. Only standalone full, disjoint RGBA8 copies without
view overrides or flags can skip CE. Depth stays on CE with Zcull invalidation.

Frames 797 and 1163 spent 83 and 643 ms in nvmap/block creation across
165 and 991 blocks. W4/W6 creation took only 1.2/0.2 ms per frame against
8.9/6.1 ms in pool range. Compare the new note, virtual, new block and
other timings after pinned buffer reuse, duplicate note suppression and
resident buffer growth up to 2 MiB. Hardware gains remain unmeasured.

## December 16 FE copy and draw replay

Hardware baseline `15fd0a0bfbc5d497` confirmed P3R's finalize improvement.
FE W4 replay took 22.2 ms/frame. Depth #3 spent 2,652 us entering copies
and 2,449 us through return acquire. Colour #2 spent 170 and 1,790 us.
These include synchronization. Queue 2 preemption remains unproven.

Pending hardware comparison with diagnostics on. Optional early cuts now
defer through open CE runs. Mandatory list limits still apply. Draw replay
reuses validated shaders and unchanged graphics SSBO tables and shares
live descriptor reads. Shader swaps now allow 384 entries.

`slow copy` shows the worst sampled run per pass for up to four passes
at or above 500 us, up to three ops each (128 snapshots per sampled frame).
Events before/inside/after use a 32-record radius, with bits 1 early,
2 list split, 4 queue wait and 8 command fence wait. Queue 2 pending is
the last compute list's progress at CPU replay (-1 unknown). Overlap bits
1/2/4 indicate entry/work through acquire/final barrier. Only timed dispatches
in the same or adjacent frames count. Zero cannot exclude untimed work.

## December 16 PRAGMATA and Orbitals

Runtime build `308b998996dbf157` keeps the existing layouts when reachable.
Oversized modules use ordered text ranges in private prefix areas. The
rewrite plan format is unchanged. The rules fingerprint triggers a rescan.
Host cache replay and branch checks passed for PRAGMATA (181,022 stubs),
Orbitals (189,298), Fire Emblem and Persona 3 Reload.

Round 3 hardware passed both earlier blockers with runtime
`d6f792125feacb5d`. PRAGMATA passed the CPU overclock query. Orbitals
update 327680 passed allocator startup and reached NVN. Keep its 48 GiB
game.ini. Both games then stalled opening chat:u.

Round 4 `99941fbac890d750` passed chat:u session and event setup on both
games. The SDK then tried to lock a null GSV session. Round 5
`05472f29902ed460` handles GameChat graphics initialization and virtual
display open/close offline. Both SDKs reproduced the original faults in
AArch64 replay and completed all five opens with the compiled hooks.
Orbitals camera acquisition uses a PID and 64-bit applet resource ID.
Both games passed offline GameChat startup on hardware. No capture or
sharing is provided.
Orbitals NVN queries 0x69 and 0xa4 through 0xa6 still return zero.

Round 6 `bd694f889d86a948` handles Orbitals' latest-frame query on the
runtime layer before it can branch through an empty VI dispatch slot.
Frame history is empty. PRAGMATA used the first ordinary buffer's GPU
address as a CPU header pointer. Mapped buffers now expose their backing
bytes while retaining GPU translation. Generic virtual images can precede
their first mapping. Device item `0x3a` reports the 64 KiB mapping page.
Hardware reached three presents in Orbitals and two in PRAGMATA.

Phase 7 `670a27eb0d08e21c` reached 35 presents and 150 audio updates
in Orbitals. PRAGMATA presented 1,026 grey frames with no GPU fault.
Keep the five raw-window compute shaders and the local hwopus client.

Phase 8 `9a7a50715e5b14b8` passed both prior faults. Orbitals saved the
GPU address of a CPU-inaccessible compressible pool for allocator release.
GetBufferAddress now returns its backing address as an allocation token.
Check movie startup and late packaged texture uploads.

PRAGMATA's missing compute shader `2ceb3ec288321a37` builds a 3D color
lookup table. Extractor format 8 scans inline OCIO shaders in KPKA members.
The wrapper embeds 65 OCIO shaders plus the five raw-window overrides.
An SD fix pack takes priority. Replace any older copy before testing.
Phase 8 loaded the missing compute shader. Orbitals showed startup video.

Phase 9 `011fa9e799acd12c` awaits hardware testing. Orbitals stopped at
64 presents. Empty VI history prevented the display worker from signaling
the frame queue. Publish one completed frame with timestamps estimated
from present completion in guest ticks. The compiled hook passed replay
through the game's status and frame-number checks.

PRAGMATA's busy workers repeatedly exchanged a lock after a timed sleep.
The generated acquisition and release stubs passed AArch64 replay.
Repeated samples of two workers exchanging one at the same address now
trigger a bounded pause of both and a one-time peer stack report. Check
for shared exchange and exchange peer lines if loading still stops.
The lock holder is unconfirmed. Keep the 70-shader override unchanged.

## December 16 NVN replay and streaming

Build `5908d32b6085e8dd` charged 116 and 160 ms to P3R texture finalize.
The service timer includes earlier waits. Slow calls now report those
separately from eviction. Texture slot release uses an atomic bitmap.
Unchanged single-range images release their reference directly. Aliases
and changed range lists retain the overlap walk.

FE measured 9.708 ms of sampled copy runs and 22.9 ms of CPU replay.
Check per-pass transfer totals, CE runs and joined state gaps on hardware.
Buffer binds, scissors and depth ranges can share a run. Image routes
and explicit synchronization remain intact. Compare control frames since
CROP timestamps can flush tiles. Per-op CPU times sample one call in 16
unless draw timing is enabled. Counts and submit timing cover all calls.
Console timing and rendering verification are pending.

## December 16 PRAGMATA shader verification

The Windows self-contained translator now uses output version 10. Extractor
format 8 triggers automatic re-extraction on resume. Keep the by-source
compiler cache. The translator regenerates GLSL and the scheduler reuses
matching modules before admitting fresh work.

With the original UAM binary, 132 corrected inputs compiled and packed as
148 keys (40 CS, 108 PS) with no dropped bindings. This includes both
previously compiled compute shaders with unresolved push-block images.
All 300 unaffected sample keys retained identical GLSL. The block table
reader decoded 3,046 previously skipped entries without finding more
shaders. The 614 mesh-stage occurrences still lack a runtime path.

Fragment barycentrics remain explicitly unsupported. The affected shader
uses interpolated barycentrics and derivatives for per-sample triangle
coverage, then divides an intensity between the first target's red and
green channels using a warp ballot. A constant replacement is unsafe.
The full pending compile and console validation are still outstanding.
On hardware verify bank 24 image writes and atomics, combined bank 2
samplers, mip offsets and the compacted uniform bindings.

## December 16 Settings launch investigation

The failing Settings NRO has SHA-256 prefix `babe760babc20fae` and ELF build
ID `b72bec7892a766588eedf6954959a4e4e9b2e62f`. Preserve the matching ELF
before rebuilding. The linked C and C++ layouts agree, all three UI shaders
are embedded and the four copied profiles passed host selector checks.
Settings now tracks shader outputs and propagates compiler errors. This
build fix does not establish the cause of the hardware failure.

Retest a clean devkitA64 build in the same launch mode. For a crash, match
the report's module ID to the ELF and symbolize the module-relative PC and
return addresses. Record whether startup reaches the first game tab.

## December 16 runtime retest

Build a2b7526882b76add repeatedly evicted a 6 MiB lazy heap. The bitmap
retains logical ownership while a compressed record owns the bytes. The
pinned exception path charged each restore to the same-address retry limit.
A successful restore now resets the matching run before publishing resident
memory. Lazy compression waits for a heap of at least 64 MiB. Recheck that
Persona 3 Reload skips lazy compression and physical zram remains available.

Fire Emblem used target barriers on and tiled cache off. Replay compares
resolved uniform bindings again and gates target checks at submit. Repeat
the same scene at matching clocks and diagnostics settings. Compare records,
requested and changed slots, emitted calls and time per record. The old
counters excluded early uniform skips. Retest smart barriers, MRT and
half-rate rendering separately.

Shader builds read profile maxregs.txt before explicit caps. Fire Emblem's
4-MRT shader 0deeac2deeae077e compiled at 128 GPRs with zero scratch.
The 80, 96 and 112 caps spilled across the tested hot shaders. The perf2
lighting replacement used 159 GPRs. Retest the capped pack on hardware.
Half-rate skips leave clears and other writes intact. The attachmentless
AO image store is excluded by the runtime.

Build e5cd895fdc710260 showed excessive smart waits in Fire Emblem and
Persona 3 Reload. Only written target switches now add pending ranges.
Retest both scenes against on and check for stale textures and flicker.

Per-game vibration defaults to on and supports half, low (25%), soft and off.
Soft caps attacks at 451/1024, shifts low-band 135-190 Hz to 105 Hz and adds
a quarter-strength 245 Hz tone to low-only cues. Without updates it halves
the fitted attack at 90 ms and stops at 650 ms. The supervisor caps its wait
at 20 ms in soft mode. Retest short cues and long pulses in Persona 3 Reload.
Other active modes retain the 400 ms strong-pulse decay and 900 ms cutoff.
A motor mutes after 2.5 seconds of identical sends or 6 seconds of changing
active sends until a game zero. Check the new vibration totals and recovery on hardware.

The host simulation emitted 48 smart waits versus 64 on across 32,768 draws.
Movie/vibration, config and NVN host tests passed. Clang AArch64 disassembly
showed no FP/SIMD instructions in all 23 game-thread objects. The Python suite needed writable temporary
directories and an isolated rerun of decoder and shader extraction tests.
Bash and Docker were unavailable in the sandbox. Repeat the public-tree script and full Switch build before release.
No new hardware measurements yet.

## Private shader replacements

Fire Emblem's private fix pack supplied all 140 distinct replacement keys
in a read-only GUI argument check. Full builds retain only required private
entries in the fix pack. Incremental builds also include changed modules.
The three focused tests passed. A live GUI rebuild remains untested.

## Render target protection and placeholder recovery

Critical image backing requests use the urgent burst path first, with the
existing 4 MiB cushion, 24 MiB burst cap and 16 MiB fault reserve. Missing
attachments suppress draws and attachment clears until a valid bind.
Intentional attachmentless passes still use the null color target.

Recoverable physical images retain the layout and mapping parameters on
the service thread. Present considers one candidate every four frames.
Bind, clear, copy and resolve share a two-attempt frame budget with Present.
Failed attempts back off for 2 to 32 frames. Lazy backing retries use a
3 ms deadline. Descriptor refresh checks the texture generation, storage
serial, physical slot and dummy bytes. Each queue invalidates image and
descriptor caches before subsequent use. Skipped GPU work is not replayed.

The six focused C11 tests passed under GCC and Clang ASan+UBSan. Both NVN
objects compiled with AArch64 Clang against cached Switch headers. Python
public-tree and file byte checks passed. The parent build still needs the
NSO, runtime map, official public and cave checks, repack and deployment.
On hardware, revisit the Fire Emblem white screen and Persona 3 Reload
channel faults under pressure. Check the six periodic NVN counters, the
descriptor refresh count per heal, and frame pacing during recovery.
Host tests do not exercise deko3d or measure GPU timing.

## Switch profile options

Persona 3 Reload 262144 defaults to a 640 MiB streaming texture pool.
Game / PAK leaves both update instructions untouched. Fire Emblem adds
512 and 256 character shadows and keeps 1024 as the default. The shared
scale code ends at the audio cave boundary. Both generated game.ini files
passed host settings selection and rollback checks. Refresh game.ini and
relaunch each title for hardware testing. Check texture residency and
memory pressure, then shadow allocation and sampling at both new sizes.

## Wave B GPU backing and descriptor tracking

GPU backing retries use the burst policy within the existing 55 ms budget.
Large GPU-only cached pools report generation-specific descriptor counts,
texture formats, dimensions, writes, retained textures and completed fence
rounds. A negative live count means tracking was incomplete. Explicit binds
can coexist with opaque descriptor reads.

Live GPU eviction remains disabled. Recorded GPU addresses can outlive
texture finalization and the backing aliases pinned guest pages. Enabling
release needs exclusive ownership, interception of every future use and
cache invalidation before restored mappings become visible. The portable
64 KiB LZ4 store passed host probe, round-trip and rollback tests with
simulated backing. No Switch memory savings have been measured.

GCC and Clang ASan+UBSan passed the eight focused tests. The broader GCC
run passed 32 of 34. Native FFmpeg and EGL headers were missing. Rebuild
the NSO, check the linker map and public tree, then verify lifecycle counts
and retry timing on hardware.

Windows UCRT64 `o2n-uam` source `e79c5720f25eda3f` merges plain TGSI
temporaries only above 65,472. Keep the empty rule and explicit fallback
reuse together. Orbitals has one successful module built without
`precise` that would otherwise retry. Read-only compiler reuse checks kept
8,832 Orbitals and 24,602 Persona 3 Reload successes. The current default
translator matches Orbitals, while Persona 3 Reload has a different saved
translator fingerprint and may retranslate on a full resume. Old/new DKSH
matched for 41 runtime and 180 Orbitals sources. The Linux compiler and
runtime were left unchanged.

For a local Windows bundle with uncommitted fixes, prepare a reviewed Git tree
in a temporary index. Pass its ID to both `build-toolkit.py --commit` and
`build-windows-bundle.py --source-tree`. The installer uses the tree ID for
a separate checkout. The optional Windows Oodle DLL travels with its notices
and a matching extractor copy under `build/ooz-source/`. The active extractor
comes from the source archive. Release builds still default to HEAD.

`v0.1.4` points to `6f7e4c8` on `main` and includes Plan A and Plan B.
The Maxwell compiler fix (`7749df3`) and attachmentless image-store runtime
fix (`ca0583b`) landed after the tag. The follow-up needs the rebuilt runtime
and shader pack together.

Automatic HOME icon extraction, packaging and the standalone Settings NRO
release asset remain paused alongside other game profile work. The original
working files and ignored game settings have a verified local backup.

## Switch 1 results and next hardware run

The Persona 3 Reload diagnostic config PAK (`de98215bf3daa87e`) passed
encrypted host read-back. It keeps the 480 MiB pool and sets
`LimitPoolSizeToVRAM=0`, `UseFixedPoolSize=1` and `FullyLoadUsedTextures=1`
under Sage SystemSettings. Deployment and hardware testing are pending.
Compare texture detail and memory pressure against the previous PAK.

**Fire Emblem: Fortune's Weave** is playable through battles and the
Chapter 4 hub and town. Dialogue and hub scenes ran at roughly 10–20+ FPS.
`audiopool:192` saved 58 MiB with zero audio allocation failures. With
`texture_size = 512`, build `98c803ad601918a3` stalled at 52 MiB of full
slabs after free RAM fell below 16 MiB around frame 3,186. Two pool restores
exhausted 400 retries. The run ended at frame 3,339. The old slab guard
required 16.25 MiB free before issuing an SVC. The 1,256 failures were
aggregate and cannot be assigned individually to the guard or kernel.

Build `dd2b600e3bcf315450321849dc03fac6593a3714` keeps up to two spare
slabs, uses five returned chunks to fund a refill and can release a spare
on a failed fault map. The deferred physical map reserve remains 16 MiB.
Cold sampling accelerates below 192 MiB. Pool waits signal the supervisor
for both retryable results after releasing the physical owner. Check spare
slabs, guard denials, slab SVC errors and fault restores on the next run.

The host pressure replay grew from 13,312 occupied slots to 160 MiB of
payload slabs with two spares and zero failures under a 6 MiB ceiling.
Both wrappers passed decrypted main, 59 DKSH, 24 MiB NPDM, NACP and icon
checks. Fire Emblem retains `audiopool:192`, `gpu_bind_cache = on` and
the staged 256 texture default. Retest at 512. Persona retains its localized
titles and official icon. Neither repack has been deployed or tested on
hardware.

**Persona 3 Reload** used a local, untracked profile. Build `a3a89cf9`
ran for 26,812 continuous frames (about 15 minutes) from the title screen
through the opening H.264 video, Iwatodai Station, Strip Mall 1F and the
dorm to Gekkoukan High on April 7. Scene rates ranged from 22 to 29 FPS
and averaged 26.45 FPS across the timing windows.

- The rewrite scan fell from 783 ms to 53 ms on a warm boot (14.8×).
- Zram saved 316 MiB net, peaked at 335 MiB and restored 6,796 chunks on
  fault with zero restore failures. GPU backing failures are separate.
- CB16 bindless scene stretch used input-sized AA buffers at 960×540
  for 1920×1080 output. SMAA 1x Fast with 5-Tap Catmull-Rom + Sharp
  used 5.86 MiB of intermediate memory versus 25.38 MiB with EASU.
- The apparent binding reduction was about 56.65%. Compare `requested_slots`,
  `changed_slots`, `emitted_calls` and render-target coalescing rejection
  reasons on the next run. No adjacent pair was skipped in the measured run.

Build `72daf1041eb911ba` logged 221,040 adjacent target pairs across eight
windows. Every pair started with an empty unbind and none were skipped.
Build `98c803ad601918a3` defers eligible empty binds until the next command
or list end. Active attachmentless mode still forces immediate binding.
On hardware, check the boot image-store readbacks, lighting and SSAO,
then compare `rt_eligible_pairs` with skipped binds and total adjacent pairs.
The latest repack includes these changes.

### Runtime changes since `fc83ae2`

- **Memory.** After zero reclaim, the CPU compresses cold heap chunks
  with `switch-lz4`. A1 backs off incompressible chunks for 60, 300 and
  then 1,800 seconds independently of restore cooldowns. B counts internal
  alignment waste and external holes in bytes. Below 64 MiB free, bounded
  compaction moves live payloads out of sparse slabs to release backing.
- **Pressure.** C1 briefly protects one large range for reuse when there
  is headroom. C2 adds a deadline and progress checks to `gb_back_wait`.
  It measures the deficit, requests bounded synchronous reclaim through
  `o2n_reclaim_emergency` and checks the reclaim generation before retrying.
  The regular map path retains `o2n_reclaim_now`. Below 64 MiB free the
  supervisor starts early reclaim toward 96 MiB, preserving the 16 MiB
  fault reserve. Small-FAR data aborts report candidate null records and
  consult a 512-entry chunk history ring. The original fault still stops play.
- **Startup.** After checking `rewrite-plan.bin`, the loader emits stubs
  at current addresses. The follow-up indexes requested hook names in one
  pass per module over `.dynsym`, avoiding repeated linear searches across
  roughly 111,000 symbols. Compare hook time separately from scan time.
- **Graphics.** The translator recognizes Ampere triangle-input geometry
  shaders. `nvnDeviceGetInteger(0x67)` returns `DK_SHADER_CODE_ALIGNMENT`
  (256). Indirect draws synchronize `BaseInstance` at `0x644` and the next
  direct draw restores it. Timestamp polling checks for slot reuse before
  writing a conversion and counts completed, unaddressable, cleared,
  reused and overflow reports separately. The pass table classifies 512
  GPU passes plus reserved entries.
- **Packaging.** Profile `name.<language>` overrides populate HOME titles
  with `SupportedLanguageFlag = 0x0000FFFF`. The Unreal v11 PAK tool
  accepts point and spot shadow controls, streaming and dynamic resolution
  settings. See [profile configuration](docs/profile.md).

## Persona 3 Reload frame 26,812 and follow-up

Hardware build `a3a89cf93b118ca5` hit the rewrite plan in 53 ms for
363,728 sites. Hooks and patches took 1,838 ms. The 50 timing windows end
at frame 26,489 and average 26.45 fps, 31.35 ms GPU busy and 2.185 ms
per measured SMAA Fast and Catmull-Rom Sharp upscale. None of 1,863,857
consecutive target pairs was skipped. No pre-slot restore retry was logged.
Five mixed pools reported ten backing failures around the low of 24 MiB.
Frame 23,546 took 365 ms with 78 ms of reclaim pauses. At 26,812 the
Scene_AddLight traversal read through a null pointer in the first of 99
records. The earlier mapping failures have no proven link to this crash.

Locally verified build `72daf1041eb911ba` awaits hardware testing. It adds bounded GPU backing retries, generation
polling, a short reuse hint for one large range and earlier low-memory
passes. The 16 MiB fault reserve remains intact. Zram reports alignment
and hole bytes separately, backs off incompressible pages for 60, 300
and 1,800 seconds and can evacuate sparse slabs under the physical owner.
Only cold candidates observed twice are eligible. Small-offset data aborts
report candidate records and recent chunk events without skipping the fault.
Check the split boot timings, binding slot totals and rejection counters.

The local wrapper was repacked and read back with the original icon,
16 localized title slots, matching program and save IDs and all 59 shader
objects. The regenerated profile selects SMAA Fast and Catmull-Rom Sharp.
Saved settings can override both. The three encrypted Plan A2 entries
retain 50% resolution and a 320 MiB streaming pool. The Sage device profile
sets point and spot shadow texels per pixel to 0.5 and each cache update
limit to one per frame. Global and CSM shadow limits remain 512.
Override SHA-256 `d80837e6d2af87cc52bc12816ff9bf0ce2213e07e614916e9497ca14d32b5a97`.

All 30 host C11 tests passed in strict and ASan/UBSan builds, including
software EGL. All 171 Python tests passed. No deployment. Replay the same
route and check minimum free memory, actual backing deficits, retry time,
slab yield, point and spot shadow quality and the 2048 square depth target.
Check for missing images and null records beyond the previous stop.
Hardware timing and stability of the follow-up remain unverified.

## Persona 3 Reload frame 11,896

Hardware build `85ca865fbae40600` stopped in the v262144 pool initializer.
The call at main+0x401c6ac tests the low byte and reports a failed
MemoryPool::Initialize at line 382 before the fatal call at main+0x401c6e4.
The last logged mixed shader pool had already passed initialization and
received a full data block. Its synthetic shader identifier is expected.
No slot exhaustion or service failure was logged. The silent pre-slot
zram restore could propagate a transient pause or map failure. The old
log lacks the rejected range and return code.

Build `a3a89cf93b118ca5` retries recoverable restores outside the physical
owner before publishing a pool. Check for "pool restore" and "pool premap
invalidation" on the next run and continue past the same scene. Hardware
confirmation pending. Local NSP readback verified the NSO, 59 DKSH objects,
original icon, localized control data and IDs. All 29 C11 programs and
170 Python tests passed. No deployment.

The old build presented 11,896 frames and issued 6,735,091 draws and
dispatches with zero skips or deko3d errors. Free memory reached 66 MiB
and ended at 151 MiB. Zram saved up to 333 MiB and ended at 327 MiB with
4,300 faults. Longest reclaim pause was 8,928 us. Frame 11,525 accumulated
98 ms of pauses. The 236,556 ms gap at frame 8,093 recorded none.
Timing windows end at frame 11,471. From frame 3,460, windows reporting
only 960x540 excluding the gap averaged 25.14 fps, GPU busy 34.52 ms,
Catmull-Rom Sharp 1.49 ms and reclaim 0.80 ms per frame. Both 1024 and
2048 square depth passes remained. No pass overflow line appeared.
Across all windows 725,916 overwritten target binds were detected and
none skipped. Timestamp reports counted 65,477 delivered, 10,185 cleared,
zero reused, overflow or unaddressable, peak occupancy 16/256.
Cold rewrite scan took 783 ms and saving 363,728 sites took 131 ms.
Cache-hit latency remains unmeasured.

## Persona 3 Reload Stage 3

Combined runtime `85ca865fbae40600` includes Stages 1 and 2. Repacked the
local NSP and regenerated game.ini for v262144. Verified the embedded
runtime, all 59 DKSH objects, control languages, publisher, original icon,
program and save owner IDs, the 32 lighting volume and both timing hooks.
The Plan A2 override below is unchanged. No console deployment.

The first boot writes rewrite-plan.bin beside game.ini. Each module uses
SHA-256 over the build and module keys, counts and ordered 32-bit sites.
A hit validates live opcodes and emits stubs at the current addresses.
A stale or invalid file triggers one scan. Allocation failures fall back
to linear emission. The upscaler already guards setup and checks HDR
separately.

All 29 host C11 programs and 170 Python tests passed. A host replay of
the four v262144 modules matched full rewrite text, stubs and statistics
byte for byte (363,728 sites, 1,455,840 bytes including headers). Compare
read+lz4, scan/cache-hit, rewrite, hooks+patches and map+rx on consecutive
hardware boots. The later warm-boot measurement is recorded above.

## Persona 3 Reload Stage 2

Runtime `9174140a70cb5b48` adds CPU-only cold heap compression after zero
reclaim. The toolchain supplies switch-lz4. Payloads use a dedicated
192 MiB VA reservation with 256 KiB slabs. Two paused observations,
a read-only recheck and the physical owner protect eviction. Device and
SVC pins last through partial unmaps. Restores pause peer game threads.
Repeated restores extend the 30 second cooldown up to 480 seconds.

All 59 embedded DKSH objects match the patched-uam build. Host checks
covered 28 C11 tests and 170 Python tests, including 5,120 zram cycles
also run with ASan and UBSan. No console deployment. On hardware check
both boot fault probes, peer pause latency, fault counts, slab usage and
net savings under pressure. See the later net savings above.

## Persona 3 Reload Stage 1

Switch runtime `d33ad84dea1c6d1c` built with patched uam. All 59 DKSH
objects match the NSO. All 27 host C11 programs (including Mesa EGL)
and 170 Python tests passed. No console deployment or packaging yet.

The v262144 Plan A2 override contains three verified encrypted INIs.
SHA-256 `3c7ec91ba8697526d2c29496ff27a6ed7012194d7329c6bda7fc1908109dc645`.
Both preceding overrides are backed up outside the tree. Test fixed 50%,
streaming pool 320, temporary budget 20, boost 1 and whole-scene shadow
cache 16. The profile enables graphics binding reuse, consecutive target
coalescing and Catmull-Rom Sharp. Saved FXAA and EASU settings override
profile defaults. Check the actual options on the next hardware run.

The previous run reached school and failed after six 4 MiB depth targets.
Verify the depth target lifetimes, the remaining memory and the separate
cleared, reused and overflow timestamp counters. Old logs combined cleared
reports with overflow. Compare the 512 classified pass slots, skipped binds
and scene staging sizes at matched clocks. No hardware gains verified yet.

## Persona 3 Reload boot retest

Runtime `5980adaa` stopped during rewrite because the timing cave could
not reach the sleep helper. The v262144 INI now hooks both barriers
after sleep and replays them on retry. All nine branches fit patch
area 1 and eight AArch64 polling cases passed. Retest boot and the
dorm with only the updated game.ini. Keep the existing NSO and NSP.

## Persona 3 Reload HOME metadata

The v262144 NUP lacks HOME assets. The repacked 5980adaa wrapper uses
the supplied external JPEG via local.ini and profile title overrides
for ja, ko, zh-Hant and zh-Hans with SEGA in all slots. Verified the
final NSP by reading the program and control NCAs. The NSO and NACP
bytes after the language table match the prior wrapper. NSP SHA-256
is b1086273239d7078694b2badb8d4584585447f7a627371f305dcf20f5755db06.
Console display remains untested.

## Persona 3 Reload bindless scene stretch

Retest runtime `5980adaa799c7a0614682414da2e296e6032ee6a` with the
version 262144 game.ini, existing shader packs and the 45–55% stream2
override. Keep ue_limit and dynamic on, 1280x720 render, 864x486 floor,
30 fps, CAS and FXAA Console for the first comparison. The previous
50% stream2 and DOF-off variants remain available for comparison.

The prior log shows a split texture and sampler in CB16, a preceding
color pass and independent vertex and fragment bounds. The new path
keeps that draw at its active size, then applies AA and scaling before
UI. Look for `CB16 scene stretch replaced` and the cumulative replaced
and cropped counts in gameplay. Check both the 960x540 allocation case
and smaller active rectangles, color order, UI, frame time and minimum
free memory. Software GL passed the filter combinations. Hardware
interception and the higher allocation ceiling remain unverified.

The old 16.3 ms reading meant approximately 32.6 ms of estimated work
at 30 fps. The controller still uses 95% down and 80% up thresholds.
Its load now includes the fenced bindless scaling interval. UE has its
own 33 ms budget and range of 864x486 to 1056x594. The live patch caps
its chosen fraction and cannot raise it above the engine ceiling.
The new hardware log ended before frame 8589. Retest past the dorm.

## Previous Persona 3 Reload frame 8589 and streaming retest

Build `718eb3e2` restored the coffins and escalator, with 98 MiB minimum
free and no failed maps. At frame 8589 the presenting thread polled the
first pair of GPU report timestamps at main+0x40185d8. All nine syncs
had passed. The watchdog fault followed about 25 seconds later. The log
does not distinguish a missing GPU write from reuse of a cleared slot.

Retest `9e36a26b889fcd221267833925eb2201ae48a718` with the new version
262144 game.ini. Conversion leaves cleared and superseded reports alone.
Both timing loops discard the sample after 2^25 system ticks per pair
via the existing empty-list path. The watchdog stays active. AArch64
emulation covered normal, delayed and missing timestamps. Check for
cleared report warnings and continued presents through the dorm on hardware.

Keep the existing L2 override for the first run. Compare the same moon
and storefront frames with the stream2 and dof0 overrides separately.
Each changes one Sage device setting (streaming boost 2 or DOF 0).
Both retain the 384 MiB pool and 24 MiB temporary budget. Mip creation
totals are cumulative. Neither the sampled LOD nor the effect of these
changes has been confirmed on hardware. Keep both shader packs.

## Previous Persona 3 Reload station load and exposure

Runtime `718eb3e2ae7f8010af64fd648144b1feaceb1f44` is packaged for Switch 1
retest. Deploy the wrapper, regenerated version 262144 game.ini and revised
L2 override together. Keep existing shader packs. The console command
overrides the device profile, so the guarded profile patch also sets its
translucency volume dimension to 32. The override keeps 50% resolution,
AA quality 1 and mip bias 0 with a conservative 384 MiB streaming pool.

The previous build stopped at frame 2285 with physical memory exhausted.
Two thread samples point to shader pool retries. Device query 0x67 returned
zero, collapsing aligned shader lengths to zero. It now reports 256 bytes.
Keep the 16 MiB remap reserve. Verify station entry through the dorm, map
growth, free memory and 32 by 32 volume passes before raising the pool.
The exposure output stores current scale, target scale, metered luminance
and compensation. The high target near the fade is consistent with low
luminance. Check consecutive settled frames before adjusting exposure.

## Previous Persona 3 Reload L2 and instance diagnostics

Runtime `6d49543c27056b043c3f5b2e1aa3b546eb98d341` is built and packaged.
Switch 1 reached the station load and ran out of memory. The control NCA matches the
previous package byte for byte. Retain the main pack, identity table and
18,532-entry triangle override. No translator or shader pack change.

- NSO SHA-256 `79fe3a72cba1161c46fb1f5264b30fa95c2e4d821698a3b855a1bc3bef103e7f`
- NSP SHA-256 `21f9439d358111c90b8a4d5dac6ef6822c555189cdc51e5bde342ffac3955148`
- L2 SHA-256 `265a1304a5150bc1a4224276ea3b6956da73787c41ea3127d51aeab4a9e7e20f`
- L2 55 SHA-256 `926063b6f4893d35b3e00833b6cc19e2395d62ae8993f9e02e3a71ee07b1de67`

Both private variants were rebuilt from Balanced and decrypted for validation.
Use one as `pakchunk0-Sage_P.pak`. The original L1 is backed up as
`pakchunk0-Sage_P.l1.pak.bak`. All three are 9,021 bytes. Check hashes.
L2 requests 50% (960 by 540), L2 55 allows 50 to 55%. Both keep the 512 MiB
pool, 24 MiB temporary budget and 128 MiB RT pool minimum. Mip bias is zero
with per-texture bias enabled. Console and handheld lighting volumes request
32 cubed. One shadow cascade, both shadow limits 512, AA group 1, SSR and
AO zero. Default AA remains temporal. Check actual viewport, AA dispatch,
lighting volume size, shadow atlas, minimum free memory and GPU time.

Indirect and counted indirect draws now copy firstInstance on the GPU to
the vertex driver bank and invalidate its cached CPU value. Use diagnostics
for the station, escalator and mall. Look for `NVN: fetch` (indirect counts,
up to 16 MRT samples, clip deltas, descriptor and buffer heads),
`NVN: exposure` (up to 12 fenced RGBA32F samples) and `NVN: raw overlap`
(operation and destination). A registry lookup by ID alone spans pools.
Compare the active descriptor and actual instance index before attributing
missing or distorted geometry to a particular shader. The affected draws
have not been identified. Check L1 on the same runtime for comparison.

Keep runtime upscaling and dynamic control off for baseline timing. The
observed game stretch uses a bindless source with no static texture slots,
so the current scene stretch detector cannot select it. Measure performance
with diagnostics off separately. The 25 to 30 fps goal remains unverified.

## Persona 3 Reload triangle input and volume checks

Build `6961e9e37b97647536bfb94dcff1bea173729997` passed host checks.
Install the new runtime and 18,532-entry override together. Keep the
main pack and identity table. Switch 1 passed all four volume test rows
and seven in-game captures, including all 32 center rows and 32,768
fragment invocations each. The run reached the dorm. Free memory fell to
93 MiB with no failed maps. The log ended without a final exit report.

- NSO SHA-256 `116883025ae05df21314b191b4160716c83613bd212a9181c5540f52cae9b1d6`
- NSP SHA-256 `f831ec8f5f352cfc3fb8a633513e5366d8b27e1e1ab35c6205d76817c659ce5f`
- Override SHA-256 `f83e700cf92249b0adca018226630910765982a6ea6de6e50bf44b191f1e6d9c`
- Optional 65rt PAK SHA-256 `9e219362ca79742ed1131389e56cb69f8ab2180f7ab144cbb3928df382acb229`

The offline translator used point input for a geometry shader that
reads three primitive vertices. The old Maxwell module reused the
same position across all three emissions. Translator output version 7
recognizes the Ampere triangle fetch pattern unless the job specifies
a topology. All 71 geometry modules compiled and retained their binding
metadata. The LUT vertex and fragment modules and both tonemappers
recompiled byte-identically. No uam changes.

Check the four volume self-test rows for agreement between copies,
direct sampling and bindless sampling. With diagnostics enabled, look
for `NVN: volume round` and `NVN: volume frame`. Up to seven captures
cover the first cubic draw and subsequent six-target MRT frames spaced
480 presents apart. Each includes up to eight following screen draws in
the same present. Compare the image IOVA with the consumer TIC, using
the fenced CB16 words to validate CPU descriptor notes. The earlier
probe printed the pitch address. Inspect clip and fragment counts, the
32 row hashes, HDR inputs and the tonemap and upscale outputs together.
The probe has no knowledge of game locations.

Test L1 first. The optional 65rt variant changes only the streaming
budget to 512 MiB and maximum screen percentage to 65 relative to
Balanced. Its device profile keeps SSR at 2 and AO at 1. Use the normal
patch filename when deploying one variant at a time.

## Previous Persona 3 Reload scene color diagnostics

Build `2e1452db` with L1 used 1248 by 704 scene targets with a 1248 by
702 viewport. The lowest logged free memory was 171 MiB. No maps failed
before the log stopped without a final report. All 32 central rows
sampled from the grading volume matched zero on frame 4. On frame 1336
a tonemapper received nonzero HDR data but returned black at the sample
points. Slots ran out before the station. Runtime scene replacement was
inactive. Video samples broadly agreed with the shader conversion.

- L1 PAK SHA-256 `432fd411cba46ff0ef7e4f12f8665b58d78c0a526e30cdc81da13562a8197981`
- Staged game.ini SHA-256 `a864beeda930f6f156e02970235117cf8987aa718ee4ce78ec0ca4eabffe1eaa`

On hardware build `edff6b89` the title scene and station rendered with
severe color bands behind a normal HUD. The opening played. All 268
loaded modules resolved, 95 from the override. Of 23 snapshot misses,
21 recovered to 20 distinct keys. The run issued 528,484 draws and
dispatches with zero skips and zero deko3d errors. Six-target geometry
passed clipping. Some live buffer TICs disagreed with the cross-pool
registry. All six video probes matched both sampled upload rows and
returned finite, nonzero RGB. The source of the discoloration is open.

After 3,939 presents, two 4 KiB physical maps failed with 0x10801 at
15 MiB free. The game then took a data abort writing address 3 at
main+0x18959a4. The 303 live pools with flags 0xe2 held 360,151
resident 4 KiB pages. Preserve the fault reserve.

## Previous Persona 3 Reload shader registration work

Generate a private index for the matching extraction with
`python3 -I tools/host/o2n_shader_identity.py EXTRACT OUTPUT/shaders.id`.
It contains 31,636 unique full-control hashes and keys for modules without
embedded constants. Exact key matches take priority. Recovery requires a
matching control and an available packed module. Never import the old
mixed captures as replacement shaders.

On build `29171357`, 22 of 27 captures failed key recomputation and 19
differed from the logged code digest. All 25 skipped graphics controls
resolved offline to existing main-pack modules. Two global compute
modules failed register allocation but had no recorded skips. Registration
now snapshots code before hashing and scopes cached addresses by pool
generation. With diagnostics on, check snapshot recovery and recent
overlapping copies. The prior trace did not identify the writer.

On that earlier run two six-target passes had 40,294,276 clip inputs and zero outputs. Native
global vertex loads consumed a synthetic pool address in bank 16. Mixed
shader/data buffers now expose real GPU mappings. Check the buffer range,
TIC words and clip totals on hardware. For black video, compare the fenced
Y and UV upload samples with both textures, the fragment bank 16 handles
and the RGB output. The earlier CPU Y comparison had zero mismatches in
3,328 samples. The cause of the black output remains unverified.

The earlier run read the patch 12 times and used a 4096 by 2048 depth
atlas. The 1080p targets persisted. Free memory bottomed at 371 MiB,
with no failed maps. Investigate the separate data abort at address 3
after 4,232 presents if it repeats.

## Previous Persona 3 Reload memory test

Build `291713574468d1bfd78dfa18058ea998319b93e1` includes the rendering
follow-up below. Keep the 18,463-entry shader override and staged game.ini
unchanged. The Balanced patch and runtime have passed host verification.
The later hardware observations are recorded above. Individual setting overrides remain unverified.

- NSO SHA-256 `a135740ae6d5832c89131ee205ade74360891421dde382e9370e411b92f57a74`
- NSP SHA-256 `b8ad2c5beb01cc9c1702d31aaae15ee7524910ba06423fb8bd8260155001adb2`
- Private Balanced PAK SHA-256 `1d3f21c2426f67b5a09f4f82d18ecca1f8c5d50e462ca765242ffc03f8f706f1`

For the loose update RomFS, place the 8,973-byte `pakchunk0-Sage_P.pak`
beside the base PAK parts directory in `xrd777/Content/Paks/`. Keep the
original parts intact. Remove only the patch to restore the baseline.
The executable recognizes the patch suffix and adds 100 to the ordinary
patch's mount order. Confirm actual discovery on hardware.

`tools/host/o2n_ue_config.py` takes a UE v11 source PAK, a new patch path,
a local key file when needed and repeated `--set MEMBER SECTION CVAR=VALUE`.
Use small stored or single-block zlib INIs. The patch preserves index and
member encryption. Keep generated PAKs, keys and game data outside Git.
Balanced requests 1280x720, streaming pool 800 MiB, streaming temporary
budget 35 MiB, render target pool minimum 200 MiB and two shadow cascades
with both shadow limits at 1024.

Run the same station transition with and without the patch using
`diagnostics = on`. Compare backing deltas, map size bins, target sizes,
pool address unions and resident pages. Mip buckets count full storage
created before the pool veto, including repeated resource creation.
Reclaim scan coverage is bounded. Check for at least 200 MiB free through
player control, then revisit the scene. No allocation or eviction policy
changed. The previous run grew from 2,854 to 3,269 MiB after teardown.

All 22 host C11 programs, 165 Python tests, translator self-tests, the
runtime license map, 16 caves and both UI language checks passed.
The embedded main matches the NSO, all 55 shader payloads match and
the embedded NPDM reserves 24 MiB.

## Persona 3 Reload rendering follow-up

Runtime `fd0914af61cda5a771c4de4824df66bd9b0c2707` and the 18,463-entry
override await hardware testing together. The main pack stays unchanged.

- NSO SHA-256 `de385dfcf1ca7fa098ef67f9f20c632cceb62039cdf65a542cc95a0b1746ab72`
- Override SHA-256 `216bd0cdd5f19000b43e04a148a5edf5c7e338cfee54a73fd5b8ca146c1ac2db`

The previous hardware run decoded 2,589 H.264 pictures but the player
reported audio with a black screen. It reached exploration with a sharp
HUD and a black or blurred world. A 12 KiB map failed at 15 MiB free
before the SDK break after 5,549 presents. Memory pressure remains open.

The old override missed static texture and image bindings sourced from
game uniform buffers. Retranslation adds 3,685 modules and supersedes
four fragment modules. The packer rejects stale game UBO bindings.
The video output now cleans CPU cache lines before handing buffers back.
Check guest NV12 samples, texel-fetch CPU comparisons, MRT vertex inputs
and unrounded clip counts on the next run. The dominant six-target VS
matched its previous translated module. Its live inputs remain unverified.

The earlier 40 missing keys were absent in the offline scan. Check capture
integrity and control identity before attempting any imports.
All 22 C tests and 155 Python tests passed, along with translator self-tests,
the runtime map check, cave and translation checks.

## Previous Persona 3 Reload movie playback build

Build `71c33ab44ce3903f56185a174a3962d2614cef57` adds H.264 decoding to
the movie worker. Deploy the repacked NSP with the same 14,778-entry
shader override. Settings and the staged game configuration are unchanged.

- NSO SHA-256 `d055f55aaa2c16ff4dd42c25108eeea57d9b7610fc8b523adcbffc1a011b00c6`
- NSP SHA-256 `6d9938866d65c80051028552b5bb6780baa96bdfe00c025e847a723cb92675e0`

On hardware `2018ce7b` reached 1,915 presents with a healthy GPU queue,
three override hits and no missing shaders or skipped work. The H.264
constructor rejected CPU NV12, leaving event registration to fail and
the game to assert. The SDK configuration helper supplies lowercase
`avcc`. Both OP streams use Annex B High profile level 4.0, CABAC,
1920×1088 at 29.97 fps. Both decoded fully on the host (6,516 pictures).
The host also passed a 45-picture reordering and drain test with 33 B frames.

The first runtime build compiles pinned LGPL FFmpeg with only the H.264
decoder. See docs/building.md and docs/licences.md for dependencies and
relinking. Large allocations use the existing video reservation. The
separate codec service still supports VP8/VP9 only. The new runtime passed
the map check, 55 shader comparisons, 22 host C tests, 152 Python tests,
16 caves and the translation checks. NSP main matched and NPDM was 24 MiB.

Next hardware run should check event registration, Configure, first picture,
output cadence, video memory peak on teardown, audio sync and progress to
the title and gameplay. CPU decode speed and thermal behaviour are unmeasured.

## Present and scene filters

Runtime `fd053f0eb8bb7efcabeb25e0ec6f6932f58d6bf3` (SHA-256
`658ae3f5980aaefc90211cb57aaa4c5a61d459b8f796b79fb62ecf3b6496f0c9`)
and Settings were built in devkitA64 Docker. All 55 DKSH payloads matched
the decompressed runtime with patched uam. Fire Emblem exposes
`catrom_sharp`, `cas` and `scene_smaa_fast` without changing defaults.
CAS switches to sharpened Catmull-Rom above 4× area per draw.

Fire Emblem was subsequently repacked with runtime `2018ce7b`. Extracted
`main` matched the NSO byte for byte. The 24 MiB NPDM reservation, all
16 NACP language entries and the icon matched the previous package.
NSP SHA-256 is `1cab79c11e9d64d2a1dc05e0b2cc4719cd83152940b3d242a2045f70eaca2c47`.
Install the NSP and sync only the staged game.ini for this profile
(`2f8ded7783d914f2e68a2aca0c07084383440a5627c9349f992108cd94e24e23`).
Keep settings.ini. Transfer and console testing remain pending.

The 20 portable C tests and 150 Python tests passed. The additional
`tests/test_upscale_gl.c` test uses Mesa EGL and the generated GLSL
variants after the game build. SDR and HDR boot patterns passed in software.
Console boot, image quality and GPU timings still need hardware checks.

## Persona 3 Reload embedded GPU pointers

Build `2018ce7b68fada85c6c2d536d65d6ba81cea61e0` introduced the updated
`shaders.fix.pack`. The SD override is required. The clean runtime
contains all 55 patched-uam payloads and the repacked NSP has identical main
bytes and a 24 MiB NPDM reservation. SHA-256 values follow.

- NSO `3de379ede3ea6a5f0479e222196dbb2f1790ed2fbfc0d397d2ba9b8f0c838f6a`
- NSP `315740bd1ddab06806886ea053266a1c45b57edb3b0115370459a74818ae98e4`
- Fix pack `75ebab438045af6d525e2b6982965f8be66ac6c57302ed8d18d8402d3d03b2fe`

The staged override matches the 158,652,048-byte output. The retained
compute entries include `b9363f8b98d7e3ca`. In vertex shader
`49f665fc39d6bcce`, CB16 words 16 and 17 supply the native pointer and
words 12 and 8 supply bindless buffer handles. Settings remains current
at build `4117114174e667a8895528e1c5b0b2ee1cae5073` with NRO SHA-256
`0c9c69ca2d721e66e7c6c904485fc42be856b47be2b1306024dbdcc8cf77c123`.

The previous run hit a GPU page fault at address zero. The old shader
pipeline lost game UBO pointers by assigning unbindable storage slots.
GLSL translation now keeps native 64-bit addresses and the packer rejects
unresolved SSBOs. Of 32,197 metadata files, 13,794 fragment, 925 vertex and
two geometry shaders needed recompilation. The override retains the 57
existing entries byte for byte and contains 14,778 entries. The original
translation cache predates this fix. Regenerate it before a full repack.

Translator self-tests, 152 Python tests, 21 host C tests including software
EGL, the license map, 16 caves and both translation catalogs passed.
The hardware run above passed the prior GPU fault. With INFO logging, collect
`gpu-fault.bin` for page or method errors and `gpu-timeout.bin` for timeouts
when a list snapshot is available. The prior run does not isolate one draw.

## Persona 3 Reload GPU error and stop diagnostics

Build `9a86cc73c5075b1c58fdc46fbf112b75d0752116` produced the page fault above.
Only Persona was repacked. All 49 shader payloads matched the decompressed
NSO in the clean patched-uam build. The NSP's main matched the NSO and
the embedded NPDM reserves 24 MiB. The license map, 20 host C11 tests,
150 Python tests, 16 caves and both translation catalogs passed.

| Artifact | SHA-256 |
| --- | --- |
| Runtime NSO | `d691210cd35cdf19acb6647378064c34fb848bba3938c7ba20835dfbc9a7869c` |
| Persona NSP | `134014b3aa8e142e8d999addc51327883fd7fff012e29870fad0d1666953eed0` |
| Staged Persona game.ini | `21a442ca0c6dc1332b7d7328e64e1a4bca772f79d28e384d93f4a81be8d04a90` |

On hardware `68603243` had 1,076 nonblack grids of 1,135 through present
1200, with 298 consecutive. The network applet returned and the game
regained focus. After 1,269 presents the SDK worker called svcBreak.
The matching SDK's GPU error callback saw the system event from
IApplicationFunctions command 130 signalled. The sampled IPC was in
the abort observer. The log cannot identify the underlying GPU fault.
Minimum free memory was 690 MiB and no physical maps failed.

Repeat with info logging and diagnostics enabled. Collect the final
queue state, channel notification and error info, failed record range
and any fault capture before changing replay. The graphics service now
checks live channels before teardown even without another submit. The
supervisor reports shader and draw/dispatch totals on stops. Startup
removes the previous missing-shader list. A clean run may have no file.

### Previous shader unbind build

GNU build ID `68603243b6a18b8c70803225a36b40cdeb5cce38` (1,353,315 bytes).
Only Persona was repacked. The clean devkitA64 build used patched uam.
All 49 shader objects matched the decompressed NSO. The final NSP's main
matched the NSO byte for byte and its NPDM reserves 24 MiB. The license
map, 16 caves, 20 host C11 tests, 150 Python tests and both translation
catalogs passed.

| Artifact | SHA-256 |
| --- | --- |
| Runtime NSO | `dfeaa806a83b6d0d6ef890f8d0b027a473dcdadec01a5a77c8fbfc3abf2f9c00` |
| Persona NSP | `c417a724fa7e1fc7645a90399ac72255782b2889d2297ad3aeca0d722b0013d5` |
| Staged Persona game.ini | `21a442ca0c6dc1332b7d7328e64e1a4bca772f79d28e384d93f4a81be8d04a90` |

The staged configuration retains the 48 GiB patch with hold zero, bypass
off and UI bisection off. Scheduled writer captures at 66 and 900 still
run. Visual confirmation and Fire Emblem performance comparison are pending.

### Hardware result from c6aff59d

The dialog flashed briefly. Of 1,135 grids, 33 were nonblack including
66 and 900. In the second sweep only program, state and full restored
186/576 RGB for all six frames each. The 60-draw UI pass went from zero
to 4,746,489 fragment invocations with 252 VS invocations and 153 clipper
inputs and outputs in both cases. The first sweep showed smaller content.
Readbacks skipped the full intervention on 259 and 261.

Replay recorded a live geometry program followed by explicit null binds.
bind_program cleared the software slot but returned before disabling the
GPU stage. The diagnostic full graphics mask disabled absent stages.
The new replay path disables previously occupied optional stages on null
binds and cancels a folded geometry restore. No per-draw rebind or wait.

## Previous Persona 3 Reload scanout test

Persona-only GNU build ID `a06041fcbc0dbed8a8a315c0df65509d67c1bcec`
(1,349,473 bytes). Package readback matched main byte for byte and confirmed
the 24 MiB NPDM reservation. Patched uam and the 48 MiB heap remain in use.
Fire Emblem's package and memory work are unchanged.

| Artifact | SHA-256 |
| --- | --- |
| Runtime NSO | `810f681b7d821a4841206849bfdf833cc034bda2d6c7fcfbd9be001ed8be60bd` |
| Persona NSP | `152f8154ecbd4cd53c66268b2d1d4b8dcd3c530eab55fc397363cfe47a5f78a9` |
| Staged Persona game.ini | `2bdfdee2cee685569682a803009500d5ad62c2ed1809c62682766ed54e151717` |

Both 7812c723 captures show focus 1, one successful managed layer (AM 40),
Default OpenLayer (VI 2020), a 60-byte parcel and binder 20. Persona opens
layer 180 during NVN bootstrap. CreateLayer reuses it. Fire Emblem opens
188 during CreateLayer and reuses its two-buffer chain after one present.
Persona has three buffers, upper-left origin at window creation and a zero
guest crop that selects the full 1920x1080 source. Both output 1280x720.
Neither requests vi:u directly in the captured guest service trace.
Persona main references VI frame history and vsync in addition to the
hooked calls. No visibility or Z setter surfaced in main or sdk.
The DLSS and display slimming self-test errors are separate from VI setup.

The linked libnx path initializes binder references and connects the producer.
Deko3d configures dimensions, slots and transform, dequeues and requests
buffers, then queues through Binder transactions. No VI defect was established.
The old post-copy grids had RGB at 10/576 points on 66 and 186/576 on 900,
all alpha 255. The user saw black. Physical scanout remains unverified.
Diagnostics log FitToLayer, actual window geometry, crop, transform, interval,
slot and QueueBuffer result. AM controls visibility and Z, which remain
unqueried. A successful queue alone cannot prove panel visibility.

## Persona startup and Fire Emblem hitch investigation

The previous shared runtime has GNU ID
`7812c723000d7115ce951ba00f5df264a96a3a2e`, patched uam
`3f0066b76e0e1d78`, a 48 MiB launcher heap and a 24 MiB NPDM reservation.
Both NSPs contain the same NSO. The Fire Emblem patch ZIP preserves the
official icon, all 16 UTF-8 control slots, the Settings NRO, game configuration
and 876 shader overrides. Its installation notes describe the new runtime.
The older build notes below describe earlier snapshots.

### Unified hardware test build

The 1,346,633-byte NSO and both installed-title packages passed host
readback. The ZIP contains the same Fire Emblem NSP. Nothing was deployed.
The Chapter 4 dialogue and the Persona frontend still need hardware tests.

| Artifact | SHA-256 |
| --- | --- |
| Runtime NSO | `34a63937d4ba4ad7019256f5f31271c7ed628535dff39cdaaa29243f0dc0eca8` |
| Fire Emblem NSP | ec592277a7cd0fd2d54a9616ccc54254a0654f2f2e9853e93a44d0a350108477 |
| Persona NSP | 2faa1d21cc35f9f87785ea11d003bffb97762a89bcdd6008d25cc6dd5df142be |
| Fire Emblem patch ZIP | 9f2f09e8b071b7e83be51998fde442fe015b90ae0cae83a4a4b30d90f727304e |

On the previous build (fb504afa), 23,080 DSP updates produced 166,928
hits, 106 copies, no fallbacks and no errors. Peak active data was
3,402 KiB across 933 pages. The new arena reserves 8 MiB instead of
16 MiB per staged pool. Both renderer revisions passed host checks for
capacity, pinned loop data, LRU eviction on the third 3 MiB slice and
direct fallback at 8 MiB plus one byte. Check copies, fallbacks, errors
and playback through Chapter 4 dialogue, loops, pauses and scene changes.

One large sparse pool can use the shared video side allocator at a time.
A 32 MiB minimum, more than 8 MiB unbacked and the fault reserve gate
admission. Other pools retain direct backing. The cache retains submitted
wave and context slices through the next acknowledged update. New data
at reused addresses is compared before reuse. The synchronous IPC restores
guest fields even on transport failure. A direct fallback after attach
requires a spare renderer slot for the original pool. Both attachments
must detach before release. If there is no spare or the slot is claimed,
the update fails closed. The auxiliary pointer scan and spare-slot protocol
still need real renderer validation.

Large GPU pool reports count 4 KiB pages using kernel region queries
and log texture/image descriptor writes. A failed walk reports -1.
Each pool is a separate virtual range snapshot. Shared backing across
pools may overlap. The four old cold pools had 477 live textures and
312.86 MiB logical capacity. Descriptor registration writes GPU addresses
and a shader can compute a handle after the last observed bind. A drained
queue cannot prevent that later read. No live GPU pool is swapped out.
The existing zero reclaim remains available for eligible guest audio pages.
The fault handler maps writable zero pages directly. Other cores can read
those pages before a decompressor finishes, even under the physical-map
lock. Nonzero CPU spill remains disabled. No swap round trip was tested.

### Persona compute shaders and first frame

Use the new Persona `shaders.fix.pack` alongside the existing base pack.
All 57 affected compute entries compiled, including the only missing key
in the hardware trace, `b9363f8b98d7e3ca`. Its DKSH is 2048 bytes.
The first six LDG instructions fetch three pointers through compute
uniform slot 13. Five further LDGs and four STGs use their native GPU
addresses. All 57 modules passed pack readback and SM53 disassembly.
The other 33 compute failures are outside this group. Confirm a visible
picture and check for GPU faults on hardware.

Translator output version 5 needs the matching patched uam. Static
descriptors still use normal buffer bindings. For untraced addresses,
the private GLSL builtins carry the upper and lower words separately.
The compiler uses an internal TGSI buffer index outside the 16 deko3d
slots and builds a native address pair. A small store preserves neighboring
bytes through compare-and-swap. Unsupported subword atomics fail explicitly.
The SPIR-V pool lookup stays separate. Full-width game UBO handles for
buffers and images now use the descriptor pools, including surface atomics.
The packer reports 63 skipped static image bindings for these synthetic
pool entries. The generated shaders consume their handles directly.
The all-module invalidation for `43e3240feb0a9a98` remains in the history.

### Active frame probe and isolated Persona test

With shaders loaded, 60 consecutive complete black grids and five dark
display samples still trigger a capture. Gaps and startup transitions reset
the streak. With diagnostics on, presents 65 and 899 arm captures for
66 and 900. Check the actual frame number after the queue fences complete.
Up to eight shader, blend or mask transitions per captured window writer
include the original state and a post-draw grid. The bypass flag identifies
temporary RGB One/Zero/Add and alpha Zero/One/Add substitution for enabled
window target-zero DstAlpha/InvDstAlpha/Add draws. Replay restores the
original blend immediately. The game.ini switch diag_ui_dst_alpha_bypass
overrides settings.ini and defaults to off.

On fb504afa, frame 900 pass 35 wrote center RGBA 00074600 with
9/16 nonblack samples under normal blending. The staged Persona game.ini
keeps the 48 GiB patch with bypass off. Keep the base pack and the clean
57-entry shaders.fix.pack. Enable diagnostics and info logging.

For frames 66 and 900 compare the final writer with the pre-copy and
post-copy writer grids. They use the same normalized points in the window
crop and display area. Both present stages also report a 32 by 18 grid.
The display readback precedes overlays. The original raw-format blit or
fenced upscale is followed by a swapchain-only alpha clear with mask A.
Expect center alpha ff, a_nz 576/576 and a=255..255 on the display.
Check RGB, quarter points and visible output on hardware. The host mock
checks the mask, target, scissor and clear value only.

All 20 host C11 programs and 150 Python tests passed, along with translator
self-tests, cave, i18n, public tree, runtime license map and text checks.

For the previous isolation experiment only, copy the external `shaders.fix.diag.pack`
to the SD game directory as `shaders.fix.pack`. Set `diagnostics = on`.
Restore the clean pack under that same SD name after testing. The diagnostic
filename alone is never loaded. All 57 compute blobs match the clean backup.
The diagnostic fragment module for `5199e5f62b777c76` is now a 512-byte
DKSH with a single opaque magenta output at location zero. It has no
resource bindings or branches. All 58 DKSH entries passed readback.
The old four-quadrant shader is retired.

The first successful draw of each window pass is captured in submission
order, up to 12 candidates on four queues. Only writers of the actual
presented texture are reported. Locate the first writer by VS and PS,
since pass numbering can change. The two controls require a single
noninteger 4-byte window color target, base mip and layer, single sampling,
available GPU backup memory and a valid VS and PS. The queue saves all
pixels, clears to magenta (A), clears to transparent black and draws the
embedded vertex-ID triangle in cyan (B), then restores pixels and state
before the actual game draw (C). Each has an independent 16-point grid.
A failed backup or unsupported target skips A and B. Counters are deltas
around B and C with no reset. Check B's coverage before trusting zeroes.
VS, clipper input/output and FS invocations help distinguish vertex input,
clipping and rasterization. Check masks, scissor, culling and depth before
blaming a shader. Magenta in C confirms coverage with the replacement PS.
Compare with the clean run and later writers to isolate the original PS.
A sparse grid can miss small primitives. Hardware confirmation is pending.

Draw, raster, index, vertex and VS UBO lines describe the first successful
draw. Indirect arguments and buffer words are CPU snapshots at replay and
can lag GPU writes. The writer summary, state and PS bindings describe
the last successful draw. Color and alpha use deko3d source
factor, destination factor and equation. Depth shows test then write.
Words are hexadecimal in offset order from 0x00 through 0x3c. Every
referenced game UBO is a candidate. The probe ORs words 8 and 12 and
checks the active descriptor pools. Sampler `present` means in range,
mapped and nonempty. There is no separate sampler registration history.
Texture `valid` requires a matching registered descriptor. Producer means
the latest earlier captured draw pass targeting that slot, mip and layer,
including MRT outputs. Copies, resolves and compute writes can intervene.
The 192 ordinary grids have 48 extra slots for window readbacks. Unreadable samples are
inconclusive and nonzero bytes may include alpha.

```text
black writer pass %u tex %u %ux%u fmt %x draws %u skipped %u last VS %016lx PS %016lx %s
black draw pass %u first VS %016lx PS %016lx prim %u %s count %u first %u base_vertex %d instances %u base_instance %u indirect %lx%s
black index type %u gpu %lx values %s
black attr %u stream %u offset %u size %u type %u fixed %u raw %08x
black VB slot %u gpu %lx size %lu stride %u divisor %u words %s
black VS UBO slot %u gpu %lx size %lu words %s
black first pass %u viewport (%s) scissor (%u,%u,%u,%u) mask %x blend %u depth %u/%u stencil %u
black raster pass %u discard %u sample_mask %04x polygon %u/%u front_face %u depth_clamp %u depth_clip %u cull %u
black counters pass %u %s samples %s vs %s clip_in %s clip_out %s fs %s
black iso clear pass %u tex %u %s
black iso known_tri pass %u tex %u %s
black iso orig_draw pass %u tex %u samples_passed %s %s
black state pass %u viewport (%s) scissor (%u,%u,%u,%u) mask %x blend %u color %u/%u/%u alpha %u/%u/%u depth %u/%u stencil %u cull %u
black pools tex %lx count %lu samp %lx count %lu
black PS UBO slot %u gpu %lx size %lu words %s
black handle slot %u value %08x tex_id %u %s samp_id %u %s
black source tex %u %ux%u fmt %x mip %u layer %u %s
black producer pass %u color %u tex %u draws %u VS %016lx PS %016lx
black producer none tex %u
black bound PS slot %u tex %u fmt %x %s
black intermediate pass %u tex %u %ux%u fmt %x draws %u %s
black frame %lu presented tex %u writers %u intermediate %s%s
black skipped %s key %016lx count %u
```

Viewport expands to `%g,%g,%g,%g`. Short UBOs print all complete words up to 16.
An inaccessible range prints `unmapped`. PS handle decoding needs 13 words. Four-byte grids report center bytes, rgb_nz, a_nz and the alpha range. Missing copies print unreadable.
Both NSPs passed embedded main and NPDM checks. The Fire Emblem ZIP
passed CRC and payload comparison. All 20 host C11 tests, 150 Python
tests, translator self-tests, cave, i18n and runtime license map checks
passed. A temporary host harness exercised invalid UBO ranges, handle
decoding, descriptor mismatch and pool bounds.

Persona update 262144 defines VP9 output properties with a 32-bit ColorSpace
output before the timestamp. The decoder slot is the ninth argument. The SDK
also exports a second initializer taking two sizes. The SDK defines all 20
mandatory hooks, all five ABI groups and eight required helpers. All 13 VP9
imports in subsdk0 have matching hooks. The new properties adapter returns
zero for color metadata pending confirmation of the SDK enum. Watch for
first init, libvpx open and decode, then the first picture. Hardware must
still establish whether the decoder participates in the black screen.

The first eight distinct synchronous IPC failures include the immediate SVC
caller. With zero shader loads, 60 consecutive complete black 32 by 18 grids
and five black display samples arm three command summaries and six thread
creation traces once. Gaps reset the streak. The SDK trampoline signature
and stack bounds gate the ThreadType callback lookup. Sampling can miss
small visible elements. Device queries now report 2048 layers, 16384 for
2D and cube dimensions, and no image access through texture handles.
Items 0x74 and 0x7a remain unknown and return zero.

### Fire Emblem transition and lighting

On the previous hardware build, 45 of 204 speculative maps were reused
and 159 expired unused. The transition took 1193 ms against 1059 ms
before speculation. Blind 0x24 offers now stop before the residency
walk and service call. Demand mapping, reclaim pins and the 16 MiB
fault-remap reserve remain. The opt-in experiment counts time, attempts
and pending slots separately. A full pending list can reopen on promotion
within the same frame. Recheck frame 418 on hardware. The 16-slot
64 KiB RomFS page cache is unchanged.

| Fragment shader | Active override GPRs | Scratch bytes | SASS override / base | Cached GLSL |
| --- | --- | --- | --- | --- |
| Deferred lighting `88d7f48d93663021` | 160 | 0 | 4488 / 4674 | 135 fetch sites, one size query, three loops |
| Five-target G-buffer `4667d1ae128f4173` | 21 | 0 | 181 / 206 | Four 2D samples, no loops |

The cached lighting GLSL reproduced the active override byte for byte.
Hoisting repeated constant UBO handles gave identical DKSH. The 128
register cap produced 97 GPRs, 15872 scratch bytes per warp and 5540
active instructions. The 96 cap produced 90 GPRs, 19968 bytes and 5855
instructions. Both spilled. Keep the original override. Counts exclude
scheduling words, NOPs and padding. The inner loop spans 1474 active
instructions including 373 FMUL, 252 FFMA, 13 TEX and one TXQ.
Dynamic trip counts and actual GPU time require hardware. The 9.68 ms
G-buffer measurement covers the entire pass.

Across 1531 locally available Fire Emblem inputs, the previous and new
translators produced identical GLSL and binding JSON. This includes 740
of the 876 override keys and all 960 keys in the separate load trace.
The remaining override sources are available as cached GLSL. Across
all 876 cached inputs, `o2n_uamcheck.py` found byte-identical output
for all 874 distinct sources, zero baseline failures and zero misses. The final Windows compiler reproduced
the exact lighting binaries for the baseline, handle hoist and register
caps. The translator self-test includes a compute pointer chain, an
atomic and a store.

All 20 host C11 tests, 150 Windows Python tests, 16 caves, both translation
checks and the runtime map license check passed.

## Local HDR and diagnostics build

Runtime GNU ID `55ebc11e7548fae6327ae81886124a4120fb2eda` uses patched
uam `43e3240feb0a9a98`. The Catmull-Rom HDR regression reproduces the
first failure at (4,4) before bounding the mapped five-tap result and
passes the unchanged readback check afterwards. Both local wrappers
contain the rebuilt NSO. The local Persona profile embeds its update
patch in the staged game.ini. Deploy that file with the wrapper.

Hardware verification remains open. Check Persona startup and the two
float checks on Fire Emblem, then capture hitch reads, pre-map reasons
and depth-only timings with diagnostics on. Read-ahead totals count
packed pieces. The per-frame maximum covers whole IStorage reads and
reports their starting chunk (-1 for loose or overlay) and path. The
snapshot is best effort under contention. Diagnostics include timed
512 and 1024 square depth binds outside the usual top 32.

## Large module verification for v0.1.4.1-r1

The fork release tag uses the `-r1` suffix to distinguish it from upstream.
The runtime version stays at `0.1.4.1`. All 20 host C11 tests and 150
Python tests passed before packaging.

The patched devkitA64 build has GNU ID
`496b7c7a9b405dfc5876282484ace542d1c8e856` and a 24 MiB NPDM reservation.
The launcher heap remains 48 MiB. Compressed NSO segments use a 64 KiB
input window and decoded output for matches. Raw reads go to the arena.

The host loaded, hash-checked, scanned and rewrote all four Persona 3
Reload modules from update 262144. The images total 168.5625 MiB.
The two patch areas bound branch spans to 10.37, 96.70, 17.62 and
15.18 MiB in load order. The six Fire Emblem images retained their
offsets and trailing patch area. No geometry shaders appeared among
1,945 translated shaders, so the patch needs no folding sidecar.
Verify both titles on Switch 1 before claiming gameplay compatibility.

Use the Unreal archive extractor and translator format 4 for Persona 3
Reload, including TXQ `.b` depth queries. Fire Emblem defaults to a
250 MiB audio pool and also offers 192, 160 and 128 MiB. Check dialogue
and scene transitions when trying the smaller pools.

## Stage 2 runtime and shader optimizations

The `integrate/upstream-v0.1.4.1` branch carries four changes on top of
`648ca23`. Settings and the Fire Emblem profile offer FXAA 3.11 Console,
5-Tap Catmull-Rom and FSR 1 (EASU-only). EASU-only keeps edge analysis and
writes the upscaled result directly to its target, skipping RCAS. The
embedded SDR and HDR shaders compiled with patched `o2n-uam`.

`o2n_xlate glsl --relax-frag-precise` and the equivalent worker option
permit contraction in eligible fragment FP32 add and multiply chains.
The pass keeps precision for depth, integer and address dependencies,
and vertex and geometry stages. On a synthetic fragment shader compiled
with Windows `o2n-uam` `43e3240feb0a9a98`, strict and relaxed both used
4 GPRs and 6 SASS instructions, excluding scheduling words and padding.
The FFMA count changed from 0 to 1.

The scratch Fire Emblem run translated the same extracted jobs in strict
and opt-in modes and compiled both with Windows o2n-uam
`43e3240feb0a9a98`. Maxwell SASS counts omit NOP padding and scheduling
words. Every measured module used zero scratch bytes.

| Loaded fragment shader | GPRs, strict to opt-in | SASS instructions, strict to opt-in |
| --- | --- | --- |
| Deferred Lighting `483e0c58e2da6484` | 160 → 160 | 4511 → 4511 |
| Deferred Lighting `88d7f48d93663021` | 160 → 160 | 4488 → 4488 |
| Deferred Lighting `5d2e3e3ccfabc61b` | 160 → 160 | 4453 → 4453 |
| Deferred Lighting `173d95cb07426281` | 160 → 160 | 4038 → 4038 |
| Deferred Lighting `cbf185d2a91a6f42` | 160 → 160 | 3999 → 3999 |
| Deferred Lighting `5a58439ca7b47135` | 160 → 160 | 3999 → 3999 |
| HBAO `b6726be4afc44691` | 43 → 43 | 314 → 314 |

The 128-GPR Deferred Lighting and 40-GPR HBAO goals remain open.
The Windows translator self-test passed both the fragment precision and
Persona 3 Reload TXQ and computed bindless regressions. Format 4
invalidates cached translator output. Desktop shader jobs can use a pack
with individually reported failures after the pack and its geometry
folding sidecar are written successfully.

Packed RomFS uses one 256 KiB static read-ahead window. Sequential small
reads can refill or reuse it within the same chunk. Seeks, large reads,
contention and speculative-read failures use direct IPC as needed.

The NVN service can pre-map fully resident `0x24` pools under the
512 KiB default `O2N_NVN_PREMAP_CAP`. It skips managed returnable pages
and pools with cut mips, and checks available memory before mapping.
It admits up to eight attempts per frame within a 2 ms start budget,
with up to eight pending maps. Unclaimed maps age out after four frames
and can be discarded under pressure. Frame pacing logs report maps,
promotions, drops and skips. The 2.72 MiB repeat-map example exceeds
the default cap.

Pools flagged `0x21` at 32 MiB and up report their size, slot generation,
creation frame, most recent observed texture and draw or dispatch frames,
active mapped texture count, finalization frame and the reason they
remain live or were released. Snapshots run every 300 frames and on OOM
reclaim. A frame of -1 means the event has yet to be observed.
GPU-computed bindless accesses are outside the draw observations.
A seamless-transition replay on Switch 1 is pending.

The Switch build uses patched uam and a 24 MiB NPDM reservation.
The Settings NACP reports version 0.1.4.1. The Windows translator was
published self-contained with .NET 10.

The public-tree check, both UI translation checks, 16 caves, runtime
linker map license check, 18 host C11 tests, 149 Windows Python tests,
translator self-tests and byte-format checks passed.

## Stage 1 upstream integration

This branch merges upstream v0.1.4.1 with the fork's Maxwell compiler fix,
attachmentless graphics image stores, Fire Emblem AA and upscalers, and
six separately committed follow-ups for memory, reclaim, GPU and DSP
telemetry, Fire Emblem audio, bindless translation and Unreal extraction.
The HOME icon, standalone NRO release asset and other game profile work
remain paused in the original checkout.

The combined runtime keeps the 128 px setting and wide-texture rule from
upstream alongside the fork's power-of-two mip-cut guard. Command-memory
spills share the existing 160-byte object with callback enable flags and
skip counters. Cached swapchains honor the configured image count and
reuse a successful fallback for compatible reopens. Geometry shader
folding and render conditions share replay with attachmentless targets and
image-store writeback. The GPU span index records offsets for coalesced
blocks as well as ordinary blocks. The extractor cache uses format 5 so
existing format 4 extractions pick up loose GLSLC shaders and archive
fallbacks. The translator output remains format 3.

The devkitA64 Docker build produced the runtime NSO and 24 MiB NPDM
with `uam-kind = o2n`. The GNU build ID is
`b61c0b54afc00dfa580b1eb245b6bc022a9054f6`. The Borealis Settings NRO
built with `switch-glm`, and its NACP reports 0.1.4.1. The Windows
UCRT64 desktop GUI build also passed.

The public-tree and i18n checks passed, as did all 16 generated caves,
17 standalone C11 tests, 149 Windows Python tests, the translator
self-tests and the runtime linker map license check. The host texture
test covers the 128 px setting, elongated textures and the power-of-two
guard. Switch gameplay and hardware boot self-tests for the combined
runtime remain pending.

## Plan A runtime memory work

Plan A defers the 64 KiB interior of free game alias mappings from 1 MiB onward, or for smaller requests under memory pressure. The boot self-test enables the path before the game thread starts. The gate budgets 16 MiB for fault remaps, requests early reclaim below 64 MiB, and reports logical coverage separately from backing. Explicit unmap handles partial chunks and invalidates finalized-pool notes. Prior pool reuse still protects the data.

The host C11 regression models the two adjacent scene mappings and verifies they need only 72 KiB eagerly. The boot self-test covers deferred backing, a CPU fault and a partial unmap. The Plan A Switch runtime built in `devkitpro/devkita64:latest` with patched `o2n-uam`. The runtime linker map license check passed, and the v14 NSP was built and installed on Switch 1 through DBI MTP before the source version bump.

## Repository and build snapshot

| Item | Status at handoff |
| --- | --- |
| Branch and version | `main`. Source version `0.1.4` in `include/o2n/version.h`. The lighting fixes follow the `v0.1.4` tag. |
| Latest verified Switch runtime | `build/o2n-game.nso` is 1,244,151 bytes. The devkitA64 Docker build used patched `o2n-uam` `43e3240feb0a9a98` and `uam-kind = o2n`. |
| Latest Fire Emblem lighting test | Switch 1 ran runtime `04ddfc483537d641` and recompiled shader pack `a14cf17a6ea2d87d`. Indoor SSAO and Obelisk Sanctuary lighting passed. Extended gameplay testing is pending. |
| Prior Switch runtime (Plan A, v14) | `build/o2n-game.nso` was 1,235,873 bytes before the `0.1.4` bump. DBI MTP installed the v14 NSP for testing with the 256 px split RomFS and v13.2 `shaders.fix.pack`. |
| Latest Switch Settings (scene AA and upscale) | `build/Ounce2NX.nro` is 2,831,812 bytes. GNU build ID `4117114174e667a8895528e1c5b0b2ee1cae5073`. SHA-256 `0c9c69ca2d721e66e7c6c904485fc42be856b47be2b1306024dbdcc8cf77c123`. Built in devkitA64 Docker. |
| Prior Switch runtime (scene AA and upscale) | `build/o2n-game.nso` was 1,231,564 bytes. GNU build ID `dd457f5d62a67d6170863845ce8d8e9ad9e1bd08`. SHA-256 `e88450662bd7648771ff5335c6b1eed42fa2f5dc8859412cc59d082c058c3e49`. Built in devkitA64 Docker with `uam-kind = o2n`. |
| Prior Switch runtime (v11) | `build/o2n-game.nso` is 1,218,618 bytes. GNU build ID `0917e44f347e3e63a2deb637df9a49185980e828`. SHA-256 `b0161407cf81f32b4e376dc53c441d82b98f0b16cdde859e93261a083adaa91b`. Built in devkitA64 Docker with `uam-kind = o2n`. |
| Prior Switch Settings (v11) | `build/Ounce2NX.nro` is 2,822,884 bytes. GNU build ID `e47d81cea64d584ef5f579b378fc7892484791d2`. SHA-256 `6599de27161858c8fc8ad76fcbb4d37819dca0ace9667f432264c3a82d40dbd0`. Built with Borealis in devkitA64 Docker with the 128-swap parser and the `256` texture-size choice. |
| Fire Emblem NSP (v11) | `Fire Emblem Fortunes Weave.nsp` under the local `O2N_OUTPUT` titles directory is 1,346,776 bytes. SHA-256 `a7e87d07d5d5109dd74d532efd4ce898e8da9bc1a18c3257338d67ecc42b04d0`. The pack receipt matches v11 and all three local NCA payload hashes passed. DBI SD Card install returned exit code 0. |
| Switch 1 display-slimming run (v10) | Runtime log ID `99c739267cbc5db7`. The display-slimming self-test passed on Switch 1. |
| Remotes | `origin` is `https://github.com/P4rfa1t/Ounce2NX.git`. `upstream` is `https://github.com/traumzip/Ounce2NX.git` |
| Local PR branches | `pr/fix-bindless-txq-size` and `pr/shader-perf` |
| Runtime for earlier timeout reproductions | Build `b4bdd27d05d501d1` corresponds to the runtime source in `0270305`, with `uam-kind = o2n`. The local NSO was 1,180,135 bytes and its verified SHA-256 was `61ee010e00c0fa59134cc93ffa830275c71baa77dd9ede2710d79153b0e4b9b2`. Both Switch logs identify that runtime by build ID |
| Diagnostic runtime tested on Switch 1 | GNU build ID `f46e19e1090a8853cbbed0bdd9d4dedb25cdc57a` (log prefix `f46e19e1090a8853`). The 1,194,411-byte `build/o2n-game.nso` has SHA-256 `d6963b1d4254d1f88c436c64f524bf6dbf0452a55f185a125ef542c563839fe3`. Built from the uncommitted diagnostics on `dc6ee34` with `uam-kind = o2n` |
| Earlier runtime with tight mip mappings | The NSO was 1,195,064 bytes. GNU build ID `b61a092d7b459703f2128d551d5093a664c1c4f3`, SHA-256 `5afdc4f64ea06047285f82b35fd5751966425de47f792fedd43cfdf5824e727d`. Built in devkitA64 Docker with `uam-kind = o2n` and the Linux compiler stamped `9e21c614a274679b`. |
| Upstream release | [Author's GBAtemp release thread](https://gbatemp.net/threads/release-ounce2nx-play-your-switch-2-game-dumps-natively-on-a-switch-1.687303/) |

GitHub links for checking remote status. [Repository](https://github.com/P4rfa1t/Ounce2NX) · [Tags](https://github.com/P4rfa1t/Ounce2NX/tags) · [Releases](https://github.com/P4rfa1t/Ounce2NX/releases) · [Open issues](https://github.com/P4rfa1t/Ounce2NX/issues?q=is%3Aissue+is%3Aopen) · [Open pull requests](https://github.com/P4rfa1t/Ounce2NX/pulls?q=is%3Apr+is%3Aopen)

| Commit | Change |
| --- | --- |
| `0c37579` | Initial codebase |
| `9ff2870` | Marked the game support list as a work in progress in the README |
| `e78d1a6` | Fixed a GPU crash caused by depth textures and bumped the version to `0.1.1` |
| `9054027` | Fixed `dFdy` in the shader compiler, added support for recompiling only affected shaders and bumped the version to `0.1.2` |
| `bb9c6c2`, `538f425` | Added Windows releases and bilingual UIs, then wrote the development and handoff docs in English |
| `b13b241`, `77a4656` | Added Windows MTP, fixed bundles and host compatibility, sped up shader processing and fixed prebuilt tool discovery in release CI |
| `e671189`, `afe23d2` | Released upstream `0.1.3` with anti-aliasing, more render sizes and game removal. Merged it while preserving Windows, internationalization and shader changes |
| `2de2294`, `db03e55` | Fixed standalone update NUP profile versioning and added the standalone host ZBIC decoder and NSO normalization |
| `a2ea9a9`, `e747047` | Sped up shader extraction from loose RomFS files and added a dynamic memory budget and bilingual shader ETA |
| `26bb7fe` | Fixed bindless `TextureQuerySize` operand type lookup |
| `f1bbeca`, `e5ad903` | Sped up movie pack builds, added encoding speed controls and retried oversized encodes to fit original slots |
| `eaca3cd`, `8e595af` | Added split RomFS images on SD and removed duplicate host scripts from the toolkit archive |
| `365b767` | Translated `PACGA` using QARMA5-64 |
| `0270305` | Harden runtime, add VP9 native bridge, fix startup flash, and bracket GPU faults |
| `1146fca` | Populate all NACP language slots in game wrapper |
| `dc6ee34` | Update development guidelines and handoff for the runtime changes |
| `7022266`, `96ed2e9`, `6386453` | Add GPU timeout diagnostics, fix the `uam` `CFGIterator` epilogue, and record the game UBO texture binding findings |
| `97321ad`, `7cd1568` | Restrict `texture_size` mip cuts to power-of-two textures and top up failed-map reclaims with finalized-pool data |
| `7aacf49`, `42aebed` | Add scene anti-aliasing and upscalers, KPKA and UE Pak shader extraction, and host tooling updates |
| `26c0fdd`, `ce8a93a` | Add the tracked Fire Emblem profile and patches, then update the README and handoff |
| `221d46e`, `e8a5d4d`, `6f7e4c8` | Add lazy physical backing and offline BNTX trimming, then bump the source version to `0.1.4` |
| `7749df3`, `ca0583b` | Fix Maxwell signed multiply lowering and support attachmentless fragment image stores with cache writeback and boot readbacks |

## Recent runtime and wrapper changes (0270305, 1146fca)

The runtime changes landed in `0270305` and the wrapper language change landed in `1146fca` on `main`.

| Group | Files and behavior |
| --- | --- |
| Reference runtime adaptations | `src/runtime/gate.c` and the new `src/runtime/gate_affinity.h` adapt thread affinity and the SVC gate. `src/runtime/ipc.c` and `include/o2n/ipc.h` adapt Switch 2 `IAudioDevice` IPC for Switch 1. |
| Logging and stalls | `src/runtime/logfile.c`, `src/common/log.c`, `src/runtime/stall.c`, `src/runtime/boot.c`, `include/o2n/boot.h` and `include/o2n/log.h` cover logging, the play-time log writer and stall reporting. |
| NVN and memory hardening | `src/common/nvn_cmd.c`, `include/o2n/nvn_cmd.h`, `src/common/nvn_fmt.c`, `src/runtime/nvn.c`, `src/runtime/nvn_dk.c` and `src/runtime/nvn_vpool.c` cover command-buffer handling, NVN info, binding and virtual-pool mapping. `src/runtime/reclaim.c` and `include/o2n/reclaim.h` harden reclaim. The hook limit also changes in `include/o2n/hook.h`, `src/common/nro.c` and `src/runtime/boot.c`. |
| New runtime host tests | `tests/test_gate_affinity.c`, `tests/test_ipc_audio_device.c`, `tests/test_log_and_nvn_info.c` and `tests/test_nvn_cmd_cb.c`. |
| VP9 native video bridge | `vdec → NVNnativeImage → NVNtexture` spans the new `include/o2n/vdec_native.h`, `include/o2n/vdec.h`, `src/runtime/vdec_priv.h`, `src/runtime/vdec.c`, `src/runtime/vdec_vpx.c`, `include/o2n/nvn_abi.h`, `src/runtime/nvn_priv.h`, `src/runtime/nvn.c` and `src/runtime/nvn_dk.c`. `src/runtime/boot.c` selects compatible decoder hooks and defers decoder startup. The new `tests/test_vdec_native.c` covers the native image bridge. |
| Wrapper language | `fix_nacp` in `scripts/pack-game.py` sets the 16-language mask and fills empty title and publisher slots. `tests/test_windows_compat.py` covers it. |
| Startup display | `app/Makefile` wraps `__nx_win_init` and `__nx_win_exit`. `config/game.npdm.json` grants `vi:u`. `include/o2n/gfx.h`, `src/game/main.c`, `src/runtime/gfx.c`, `src/runtime/gfx_service.c`, `src/runtime/boot.c`, `src/runtime/nvn_priv.h` and `src/runtime/nvn_dk.c` defer the boot console, manage VI lifetime and retain a compatible swapchain in `g_sc_cache` across same-layer reopens. |
| GPU fault and timeout diagnostics | In `src/runtime/nvn_dk.c`, `gpu_channel_log()` returns the NV error type. Both `gpu_error_report()` and `gpu_error_poll()` use `gpu_fault_bracket_dump()` to log the failed and sibling queue list tables. On a type 4 timeout with a known last completed list, the dump prioritizes full records for the first unpassed list within the retained record range. |

### Local untracked workspace files

Local WIP consists of `games/fire-emblem-fortune-s-weave/game.ini`, `games/pragmata/`, `games/stellar-blade-complete-edition/` and `games/the-legend-of-zelda-ocarina-of-time/`. Leave them unstaged and outside the release commits.

## Scene AA and upscaling

- SGSR 1, NIS and cubic B-spline upscaling run in one pass each. SMAA 1x
  uses scene-resolution edges and analytic coverage weights before
  neighborhood blending. The runtime checks RGBA8 and tone-mapped RGBA16F
  on first use of the respective format.
- The tracked Fire Emblem profile exposes SMAA 1x, FXAA and Off alongside
  six scale choices, with FXAA and Bilinear + sharpening as defaults.
  On-device timings for the new options are pending.
- Mesa software readback passed the runtime checks for SGSR 1, NIS,
  Bicubic and SMAA in both formats. SMAA blended 28 RGBA8 and 24 RGBA16F
  texels with no wrong pixels, including an offset crop. The three C11
  tests, 132 Python unit tests, 11 cave checks, translations, public-tree
  check, runtime license map and embedded build ID checks passed.

## Display and dynamic resolution (v9–v10)

- Switch 1 testing of Fire Emblem Update 1.1.1 on v9 confirmed that `display.w/h` reduced pool 4's first four GPU blocks from 127 MiB to 15 MiB, saving 112 MiB. The game reached at least 11,065 frames and 5,584 MiB cumulatively mapped without a crash or GPU error.
- In v9 the live controller recorded 12 down steps and 51 up steps, moving from 1280×720 to 416×234 and back up to 1152×648. DLSS network 3 kept its 1280×720 input and output. The previous hook was at the final initialization call. The NSO registers `main+0x64a660` through the function pointer loaded at `main+0x1812840` for `Gfx->PostUpdate`. Profile 5 supplies the renderer's `+0x40e8` pointer.
- v10 hooks `main+0x64a684` inside the renderer routine before it compares the pending and current sizes. The cave restores the displaced load and branches to `main+0x64a688`. Both branches fit the actual ExeFS layout, with 15.36 MiB of reach remaining after the rewrite scan and a 1 MiB reserve for boot hooks.
- The v9 display self-test mapped under 8 MiB and read back `0xffbf7f40` after drawing. Its color check stopped the test before promotion. v10 accepts one LSB of rounding in RGB, checks the deferred clear outside the slim area, requires promotion to preserve the original drawn pixel exactly, and checks that one full GPU block remains. Successful slimming and promotion messages now use info level.
- All 12 standalone C11 tests, 123 Python tests, both UI translation checks, 10 cave sources, the build-ID check and the runtime map license check passed. The INI and NSP were deployed and read back in full over FTP. The 2,998-byte `game.ini` has SHA-256 `ed143b03ae6a6027dc1be3f6d1fd4c05bb03242459f2bb7d8bd8b831fcdcae9c`.
- The v10 log pulled through DBI confirms the display-slimming self-test used under 8 MiB and passed the 4K clear, 720p draw and readback, and 4K promotion and readback with zero GPU errors.

## Fire Emblem v12 test build history

- v11 ran at 960×540 with dynamic resolution disabled. At frame 8,571 it
  failed a 3,032 KiB physical allocation with about 1 MiB free. v12 lets a
  failed-map pass top up a partial zero-page yield with finalized data,
  using one cumulative target of up to 32 MiB and the existing pause,
  resource and lock limits.
- The first v11 finalized-data report counted 33 reuse skips. The final
  cumulative count was 363 skip events, with 138 runs and 47 MiB reclaimed.
  Recreating a pool over a noted chunk marks it reused until unmap.
  A later pool can read unchanged bytes without uploading them again.
  Earlier removal of finalized data led to 45 textures reading zeros.
- NPOT mip cuts remain disabled. v11 identifies both map chains as
  `0x49` (BC4), with 13 levels each. For 5150×4840 and 5196×2776, deko3d
  level 1 starts at 13,189,120 and 8,011,776 bytes respectively, with
  81 and 82 GOBs across and a 16-GOB block height. With that height
  inherited, deko3d's cut chain has identical per-level layout. At level 5
  of a 5150×4840 BC7 image, 160×151 rounds to 40×38 blocks. The inherited
  height is 8 GOBs, while NVN's standalone size heuristic gives 4.
  Both layouts consume 40,960 bytes for that mip. At byte x=64, row 0
  they address 4,096 and 2,048 bytes respectively. The runtime inherits
  the full-chain height. The Switch 2 source mip offsets and the cause of
  the v10 seams still need a hardware or source-data check.
- The v12 Performance mode replaced the clustered-light and local-probe
  blocks with their existing empty-list paths in all 25 centered deferred shaders.
  Directional lighting, global environment, material inputs, emissive
  and fog stay active. The 30 forward entries reuse the centered 1-tap
  shaders. The hot deferred shaders go from 42,496 bytes and 166/167 GPRs
  to 17,920/18,176 bytes and 68/66 GPRs. Both contact-shadow passes swap
  to a white RGBA mask (256 bytes, 4 GPRs).
- The updated runtime, Settings and host generator support 256 shader
  swap rows. The v12 profile generated 167 rows targeting 136 unique
  replacements. Its 157-entry fix pack retained the 21 image conversions
  byte-for-byte. The profile sets 960×540, a 640×360 floor, 256 textures
  and the GPU bind cache. The runtime defaults to dynamic resolution and
  30 FPS, and the upscale group defaults to sharp.
- The per-installation `local.ini` explicitly selects
  `handheld_clocks = system`. The generator writes it to `game.ini`, so
  boot leaves the handheld APM configuration alone. The IPC bridge
  forwards Switch 2 FastLoad mode 2 as Switch 1 mode 1. v11 measured
  1964 MHz while loading and 714–918 MHz during gameplay, with memory at
  2400 MHz. These are consistent with external clock control. The log
  records the actual rates and leaves the clock tool's policy unknown.

## Fire Emblem quality settings and v11 validation

- Shadow map sizes are 1536, 768 (default), 512 and 256. The patch changes Profile 5's shadow-map side length at initialization, which both the target allocation and the texel-offset calculations use.
- At `texture_size = 256` the old mip cut could reduce the 5150×4840 world map to 160×151, exposing seams in its block-compressed mip layout. The retained v8 log reports two NPOT world-map textures totaling 27 MiB and two 1920×1080 backgrounds totaling 6 MiB. The runtime now keeps both dimensions of NPOT textures at full resolution and continues cutting eligible power-of-two textures.
- The old shadow variants kept samples from the far left of the Poisson disk and rotated those offsets per pixel. Fast now uses a fixed four-tap grid centered at the projected UV in each deferred block. Both Fast and Sharp use a centered tap in the forward blocks, and Sharp uses one centered tap in the deferred blocks as well. The existing depth comparisons and cascade selection are preserved. The verified 2D shadow lookups have zero noise-driven rotation. Deferred cubemap shadows retain their original filtering.
- The v11 profile used 110 of the 128 shader-swap slots for 25 deferred and 30 forward shaders, with 55 swaps per mode. The forward list included the four supplied keys plus 26 matches selected from retained hardware logs and the warm list because the raw v9 log was unavailable. All 110 variants compiled with zero diagnostics and valid DKSH headers. The v11 patch pack contained all 110 replacement keys and all 21 original image entries byte-for-byte.
- Profile 5's field at `+0x30` sets the character shadow map scale. The code at `main+0xc09dfc` and `main+0xc0a04c` derives allocation dimensions from the scale. The calculation at `main+0xc0a918` stores the same per-slot dimensions. The cave preserves the adjacent field and retains Half (1024) as the default. The profile enables the per-queue graphics bind cache, which omits unchanged bindings within a submission and clears at submission and device-reset boundaries.
- The two v10 GPU candidates require different changes. `6125d3ebdbf8ca8b` blends material samples and writes G-buffer outputs. `50461cd65da128e6` jitters a ray along screen-space depth for contact shadows. Neither has the Poisson cascade sampling pattern.
- DBI `s10001` full readbacks matched the new Settings NRO, `game.ini` (13,528 bytes, SHA-256 `fedbadabb4e57f9d4a467d8edd1e1dbee83ecfb3ff3c156022c6df4e2cd750d5`) and `shaders.fix.pack` (4,331,944 bytes, SHA-256 `a85af9cf0fd349a3f869bcd130d5e01ab1b4de483cb6562806b9d718cbefe045`). The v11 NSP was sent through `s10005` with exit code 0. DBI listed the installed title, then disconnected during the optional installed-NSP export.

### Windows portable bundle (v11)

The refreshed portable ZIP bundles the v11 NSO and NRO, the UCRT64 GUI and the public v11 working-tree source changes, including the host-side 128-swap limit. The isolated bundle test passed installation, PE imports, licenses, Python, doctor and the native tools. The desktop portable installation was updated and all 1,543 replacement files matched the ZIP by SHA-256. The ZIP SHA-256 is `111cb671b82f0c8a22b52e5b3dcae13da3ecfe7067c72617e8644d87ca44538e`.

## Switch 1 hardware status

The December 9–11 reports cover *Fire Emblem: Fortune's Weave* with Update 1.1.1.

### Verified on hardware

| Change | Observed result |
| --- | --- |
| VP9 opening cutscene, build `ee72b05369542f98` or later | Held 30.0 FPS over 600/600 frames at 33.3 ms per frame, with zero black frames and zero deko3d errors. |
| Wrapper language selection, build `258c20124d4a727f` or later | `GetDesiredLanguage` returned `"zh-Hans"` automatically without a manual language override. |
| Startup flash, build `3f0e7e8f5eb19f72` or later | The user confirmed the flash was gone. `window 1` reused the cached swapchain across a window reopen. |
| Post-dialogue 147 MiB allocation failure | With per-game `texture_size = 512` in `settings.ini`, the runtime skipped 554 MiB of larger mip levels and returned 239 MiB. It loaded pools 463–486 and reached frame 2075 with 106 MiB free and zero failed maps. |
| v13.2 `shaders.fix.pack` | Deployed to Switch 1, 754 entries and 29,850,632 bytes. Dynamic shadow-bias scaling (`1536 / textureSize(cascade0)`) eliminated black shadow-acne blotches at `Shadow map: 512` on hardware. The rebuilt non-black `spcf:perf` keeps clustered dynamic lights and local probes and skips only point and spot shadow-map taps. |
| Indoor and dungeon SSAO lighting | Runtime `04ddfc483537d641` and recompiled shader pack `a14cf17a6ea2d87d` restored the lighting in Obelisk Sanctuary and the tested indoor scenes. |

### Perceived loading time

Measured startup times were comparable before and after the flash fix.

| Interval | Before (`258c2012`) | After (`3f0e7e8f`) |
| --- | --- | --- |
| Self-test to `rtld` | 2.89 s | 2.91 s |
| `rtld` to present 1 | 4.40 s | 4.51 s |
| `rtld` to present 64 | 9.35 s | 9.41 s |
| `rtld` to present 512 | 24.66 s | 24.69 s |

Removing the boot and layer-swap flashes merged startup and the game's first 60-plus pure-black frames into one continuous black screen. The separate 4.51 s wait after dialogue in earlier runs came from the GPU timeout resolved below.

### Resolved post-dialogue GPU timeout in `uam`

On diagnostic build `f46e19e1090a8853`, per-draw checkpoints isolated `q1 list 7537 #1437623` (`DRAW prim 5 count 4`, program slot `1931`, VS `04c5d3efd8a12f18`, FS `04865110b5bd18b8`, `front 0x2010`, `CROP 0x1558`). `q2` advanced through lists `2646..2650` only after the `q1` channel fault released its fences.

Disassembly of `04865110b5bd18b8` showed `PRET 0x0000` at `0x0008`, `BRA 0x0008` at `0x1ef8`, `RET` at `0x2568` and zero `EXIT` instructions. Every fragment entered an unconditional infinite loop. This was the only shader among all 16,888 in the pack with the missing `EXIT`, `PRET 0` and `BRA 8` pattern.

In `mesa-imported/codegen/nv50_ir_graph.cpp`, `CFGIterator::search()` uses `incidentCountFwd()`, which counts all non-`BACK` incoming edges (`TREE`, `FORWARD` and `CROSS`). When the normal `END` (`TREE`) predecessor reached the exit before the early `RET` (`CROSS`) predecessor, the `TREE` edge incremented `cfgExit->tag` to `1`, below `incidentCountFwd()`. The `CROSS` edge then incremented it to `2`, failing the `tag == 1` test. The iterator skipped `cfgExit`, omitting `exportOutputs()` and `OP_EXIT` and leaving `binPos == 0`.

The `nv50_ir_graph.cpp` fix in `tools/shaders/uam/o2n-uam.patch` restores the epilogue. The rebuilt `o2n-uam` (`77016ace85149b0c`) has a matching `changes.json` rule. `tests/test_shader_perf.py` adds an early-return regression with five GLSL lines after `#version`. See [Verification and CI](#verification-and-ci) for the test and shader comparison results.

On Switch 1, deploying the minimal 10,048-byte `shaders.fix.pack` containing the rebuilt `04865110b5bd18b8` (SHA-256 `88e84ce525d33fca769175507aec6538b189bf651541662402b37ecd393f0b5c`) eliminated the post-dialogue timeout. The game passed dialogue and ran for 3,000+ frames into 3D scenes and the world map with zero GPU timeouts and zero deko3d errors.

### 3D and world-map rendering fix pending Switch 1 verification

Switch 1 screenshots show crisp, full-color 2D UI and portraits, dark 3D character silhouettes over a black background, and incorrect world-map textures. The map shows a black-and-white noise or foam texture and an orange 6×3 particle cloud flipbook sheet.

The original shader metadata and TGSI showed 23,303 regular sampler bindings from game UBOs across 1,945 shaders. The affected banks were 4, 5, 6, 7, 11, 14, 15 and 16. The packer skipped those bindings because the runtime can bind regular samplers from NVN's bank-2 driver table. The draws therefore read zero descriptors or descriptors left over from earlier draws.

The Windows translator now emits native bindless pool handles for game UBO reads, including handles encoded directly in Ampere texture instructions. Translator output version 2 invalidates older translation caches. All 22 sampled Fire Emblem shaders translated and compiled with patched uam. `04865110b5bd18b8` and `c38fb87f76956273` each have zero residual non-pool UBO sampler bindings and retain their original bank-2 bindings 0, 1 and 2. A synthetic compute shader confirmed that a handle loaded through compute's uniform address table is read from the original SSBO.

From about frame 2,700 in the same run with `texture_size = 512`, `MapPhysicalMemory(204800 KiB)` calls failed with `0x10801` as free memory fell to about 41 MiB. Reclaim subsequently stabilized free memory around 130 MiB.

### Post-world-map allocation failure

The latest Switch 1 report for `f46e19e1090a8853` with `shaders.fix.pack` found zero GPU timeouts across 3,000–4,200 frames. Around frame 2,246, both 200 MiB physical allocations failed after their reclaim waits. The log reported 554 MiB of mip levels left out, 239 MiB returned and 295 MiB pinned by GPU blocks.

The runtime now maps kept mip chains in partial GPU blocks aligned to the backing chunk, with a 64 KiB minimum. Adjacent textures and buffers use tight blocks if their normal windows intersect a recorded cut or would recommit extra memory. Reclaim checks every overlapping block, and the GPU address fallback covers all partial blocks in a window. The boot mip self-test now copies from a cut texture mapped in one chunk of a larger pool. WSL2 C11 checks passed for `test_nvn_range`, `test_nvn_fault`, `test_nvn_cmd_cb` and `test_log_and_nvn_info`. The Docker build and runtime license map check passed.

### Physical RAM exhaustion after skipping dialogue

The hardware report for `6f88bcb19b1bf45a` verified the cubemap TIC and folded affinity fixes. Skipping dialogue increased the game's mapped physical memory by 472 MiB to 4,440 MiB. Process use reached 3,276 of 3,285 MiB with 0–12 MiB free. Eight physical maps failed with `0x10801` and 128 consecutive nvdrv submissions failed with `0xd5c`. The game aborted at `sdk+0x1a5500` with `0x2f5e02`. Pool 4 held 584 MiB in partial GPU blocks and retired none. Earlier runs also recorded reuse of discarded finalized-pool data. The log reports that loss when a later pool or texture reads it.

Pool buffer reservations now mark exact 64 KiB physical chunks in a lazy bitmap. The graphics service can evict finalized partial-pool textures after four frames or one second, or after one frame or 100 ms under pressure. A failed map permits a forced pass if the urgent pass returns no physical bytes. Eviction checks bound render targets and waits for GPU fences. Retirement removes GPU block lookups and image mappings before returning whole originally empty chunks that no remaining block or live pool shares. The service logs evicted textures, retired blocks and recovered KiB.

The supervisor rings the graphics service before pausing game threads for CPU reclaim. For an OOM pass that returns less than 32 MiB from CPU reclaim, it waits up to 150 ms for GPU progress and counts returned GPU bytes before marking the pass empty. Partial GPU block creation can retry after urgent reclaim with the requested span protected. The CPU-inaccessible texture table holds 16,384 entries. Its linked BSS symbol grew from 96 to 384 KiB, an increase of 288 KiB.

The Fire Emblem ZBIC `main` NSO shows that `main+0x18102a4` and `main+0x18102b4` build the 3840×2160 pair. The constructor stores it in globals at `main+0x6467f0` and `main+0x6467f8`. `main+0x648098` and `main+0x64809c` load those globals for the two swapchain textures. `main+0x5e06c` loads the descriptor size for their texture builder, `main+0x5e19c` reloads the loop count after initialization, and `main+0x5e324` passes the texture array to the window builder. The other texture constructor reads the descriptor at `main+0x53e8c` and `main+0x53ea0`. `main+0x54058` follows the texture initialization call. One caller at `main+0x647514` uses the global dimensions. The nearby calls at `main+0x6475a8` and `main+0x647640` build their descriptors from renderer fields.

The present wrapper at `main+0x5d1c8` passes the window and a texture index to `nvnQueuePresentTexture`. The crop calls at `main+0x6498f0` and `main+0x64991c` select dimensions from two renderer field pairs. The DLSS output builder at `main+0x1913c10` takes dimensions from its own descriptor. The existing sites at `main+0xaa97ac` through `main+0xaa97cc` build and store the separate profile-5 1280×720 output and 640×360 render sizes. The disassembly did not establish that the viewport, crop and DLSS dimensions would follow a 720p allocation across all four targets. The render-size patch file and installed `game.ini` were left as they were.

### Graphics and compute push constants

The packer now retains bank 24 bindings for existing DKSH modules. The runtime records inline graphics and compute pushes for index 0, replays partial writes into separate 1 KiB banks per queue, and binds them at the slots declared in the pack. Graphics stages share one command-ordered block. Compute uploads use the shared constant ring and invalidate cached bindings on wrap. Repack the affected modules with their binding JSON to add bank 24 metadata.

The packer regression and native GCC checks passed, including a host harness with mocked deko3d calls for recording, replay, graphics uploads, and compute ring reuse. The latest Switch runtime build includes the bank 24 changes. Hardware verification is pending.

### deko3d cubemap face views

The runtime builds `o2n_dk_tic.o` from deko3d 0.5.0's TIC generator with `o2n-deko3d-tic.patch`. The patch applies the view's `layerOffset` to the descriptor address for a 2D view of a cubemap face. The NVN startup check `dk_tic_check` compares the TIC addresses for faces 0 and 2 of a 16×16 cubemap. A native GCC harness with stubbed memory and layout calls confirmed that the original generator aliases face 0 and the patched one passes the check.

The Docker build applied the patch and compiled the replacement. The linker map shows `o2n_dk_tic.o` provides `dkImageDescriptorInitialize` and excludes `libdeko3d.a(tic_generate.o)`. The runtime map license check passed. The hardware run of `6f88bcb19b1bf45a` verified the TIC fix.

### Horizon OS single-core thread starvation

`o2n_gate_fold_mask` lets workers folded from Switch 2-only cores run on multiple Switch 1 application cores, addressing starvation when equal-priority workers share a single core. The default mask uses the spare cores for equal, higher, or unknown worker priorities and all application cores for known lower-priority workers. The SVC gate uses it for folded `CreateThread` affinity and `SetThreadCoreMask` requests. The C11 affinity regression passed in WSL2. The hardware run of `6f88bcb19b1bf45a` verified the battle transition.

### v5 hardware findings and Step 2

The v5 `last.log` read back from Switch 1 identifies runtime `3d4771ef9307964d`. The pool 4 overhaul retired more than 600 MiB of churned render targets. The game reached full 3D combat and 7,618 presents before a data abort.

Step 1 is deployed on `s10001`. `shaders.fix.pack` contains the 21 shaders reported in `shader-images.txt` rebuilt with their bound `R11G11B10Float`, `RGBA16Float` and `R16Float` formats. The pack is 162,600 bytes and `shaders-warm.txt` is 17,404 bytes with 916 shader entries. Pre- and post-transfer SD readbacks of both files and the 68-byte `settings.ini` match by SHA-256. The settings readback confirms `texture_size = 512`.

| v5 observation | Step 2 change |
| --- | --- |
| `O2nGbKeep` returned 48 MiB of finalized-pool data. Later pool reuse read zeros in 45 textures. | Reclaim falls back to `O2nGbKeep` only after a failed map and an uninterrupted zero-yield CPU pass. It stops requesting fallback batches when one returns memory. |
| At 0–10 MiB free, a CPU prescan read 753 MiB across 2,357 memory queries and yielded zero. Core 0 frame spikes reached 230–242 ms. | Track CPU zero-page yield separately from GPU and finalized-pool bytes. After a yield below 32 MiB, prescan at priority `0x3B` on application cores `0x7`, even for urgent passes. Keep the urgent batch pause schedule. |
| Nine texture initializations took 1,013–1,033 ms with no reclaim progress. | Retry `o2n_gb_back` immediately when reclaim returns memory. Bound failed-map polling to nine 5 ms waits and skip the second `gpu_commit` when GPU reclaim returns zero. |
| Eight 510–796-entry submissions with flags `0x104` failed with `0xd5c` at about 486 MiB free. One present call took 559 ms. | Submit at most 256 entries at a time, route waiting to the first chunk and fence output to the last, and use scratch fence storage on earlier chunks. Retry `0xd5c` at 2 ms intervals with 16 retries per kickoff. Libnx 4.12.0 maps the logged result to `LibnxNvidiaError_Timeout`. If a chunk fails after earlier chunks landed, compact the pending entries so libnx can submit the remaining commands without replaying the accepted prefix. |

DBI installed Step 2 through `5: SD Card install` (`s10005`). A readback of the 1,332,952-byte base NSP from `4: Installed games` (`s10004`) matched every PFS0 entry name and all three NCA payloads byte-for-byte against the packaged NSP. DBI's exported NSP has its own container SHA-256 `fc4755bd9f92fb3c824b7ef39d482e464d170c8a92df2d5d80c714a96af99afb`. The v6 run below verified Step 2 in gameplay.

### v6 hardware findings and v7

The v6 `last.log` from Switch 1 identifies runtime `a77eb479f190f1d0`. It recorded 20,381 presents with zero `0xd5c` errors, zero one-second `NC_TEX_INIT` freezes and 28 frames at or above 200 ms. Retirement freed 1,378.5 MiB across 1,168 GPU blocks. The game loaded 20 of the 21 shaders in `shaders.fix.pack`.

| v6 observation | v7 runtime change |
| --- | --- |
| At log lines 1936–1943, fragment shaders `d3e4e8759508cdf9` and `22e1069408ac5b9e` read unbound bank 7 for the Volcano Eruption particle alpha fade. Stale constants could turn the blend alpha into NaN or a large value, producing opaque black quads or a white HDR blast. | Bind a single lazily allocated 64 KiB zero-initialized block for empty game UBO and storage slots, including storage bindings sourced from a UBO. Both bindings use the existing graphics bind cache and preserve missing-slot logs. |
| Log lines 1321–1933 show unordered image dispatches, including successive `ff282a018acabdf9` HDR mip passes and a draw after `6f7220a5132ba132` with only a fragment wait. | Track outstanding image dispatches per queue. Before the next image dispatch or draw, emit `DkBarrier_Full` with `DkInvalidateFlags_Image` when a compute-waiting barrier is missing. Game ordering diagnostics still run, and SSBO-only dispatches add no wait. An existing game compute wait also invalidates the image cache when an image dispatch is pending. |
| At frame 20,380 the chapter transition added about 215 MiB in `0x21` pools. Log line 16327 shows 1,046 MiB of larger mip levels omitted, 533 MiB returned and 183 MiB of whole chunks still pinned. `MapPhysicalMemory` and pool 4 recommits later failed with `0x10801` at 0–2 MiB free. | Use 256 KiB windows in CPU-inaccessible, non-virtual, non-shader pools with `texture_size` enabled and no `range_gb`. Cut textures keep their 64 KiB chunk alignment in this game. The 2 MiB lookup slots still cache one covering block, with a service-thread range-list lookup on a miss. |

The Docker deko3d 0.5.0 header at `libnx/include/deko3d.h` defines full ordering and image cache invalidation independently. The implementation prevents command prefetch across a full wait and treats L2 writeback and system-memory invalidation as separate operations. The new automatic wait uses image invalidation for GPU consumers on the same queue. [deko3d barrier implementation](https://github.com/devkitPro/deko3d/blob/v0.5.0/source/maxwell/gpu_base.cpp#L49)

The GPU span index now holds 8,192 entries with 96 KiB more static storage and retains binary-search reads. The host tests fill the index, find and remove the last span, and show that an earlier 256 KiB block leaves 11 full neighboring mip chunks available for giveback in the regression case. The v6 `nvdrv` status near the transition showed about 20 MiB available in the existing 24 MiB transfer memory. The smaller windows can increase the number of live GPU mappings, so measure driver usage and the pinned-mip total on the v7 replay.

DBI installed the v7 NSP through `s10005`. Its runtime build ID was `966d8b6bd9fb5d34edb7925576c69abda042bd5f`. After MTP reconnected, the base NSP exported through `s10004` matched all three packaged PFS0 entry names and NCA payloads byte-for-byte. The 1,332,952-byte DBI export has SHA-256 `782d4bc588cb5d7d5eed14247756c141c84566b5b3b59f9790d833c5375b9766`.

Pre- and post-install reads from `s10001` matched byte-for-byte for `settings.ini`, `shaders.fix.pack` and `shaders-warm.txt`. The settings specify `texture_size = 512` and the fix pack is 162,600 bytes. The warm file preserves the 17,404-byte prefix containing the original 916 entries, followed by 273 entries that v6 appended before the v7 install. The full 22,045-byte file has SHA-256 `18b8f1ec7ea00acd36d915602acb9a2818d67a66c5f566aa930cfcaafa454284`.

### v8 texture limit and Fire Emblem camera jitter

The runtime and Settings share the `full`, `2048`, `1024`, `512`, `256` choices. The existing mip-cut logic uses `256` directly as the longest-side limit for eligible textures. The local Fire Emblem profile defaults to `256`, and the regenerated `game.ini` includes the limit and five jitter patches. Its SHA-256 is `6dd5df991e59c5e32cefe589ec0d93ae9ee06e5ba55f701e0444a34127736432`.

The retained v6 hardware log shows DLSS network 2 evaluating at 960×540 with 1280×720 output. The single-frame stand-in used FXAA, bilinear filtering and sharpening while the 3D render size remained at 960×540. In Update 1.1.1, `main+0xab0500` computes Halton(2, 3) jitter and stores the current pair at camera offsets `+0x4c4` and `+0x4c8`. It keeps the previous pair at `+0x4cc` and `+0x4d0`. At `main+0xab085c` it subtracts the pair scaled by `(2/width, -2/height)` from the projection. The pass at `main+0xbc39a0` reads the same pair for `SetJitterOffset` at `main+0xb71130`, then `EvaluateDlss` at `main+0xb711e0`.

The tracked `37-jitter.ini` zeroes both components before their stores and projection use on the Halton and negative-phase paths. All five expected words were checked against the hash-verified, decompressed `main`. The patch retains the phase update, viewport dimensions and projection operations. Its visual effect and memory usage at `256` await Switch 1 verification.

## Earlier Fire Emblem follow-ups (parked)

- Continue extended gameplay on the verified lighting runtime and rebuilt
  shaders with Plan B's 256 px trimmed RomFS. Record memory headroom, frame
  times, map seams and shadow quality, including the chapter transition
  that exhausted memory in v11.
- If more RAM headroom is needed later, investigate trimming BNTX textures
  embedded in BFRES files.

## Main workflows

1. **Offline PC builds, shaders and video.** Use the ExeFS and RomFS from your own game dump, or restore the dump directory from a `.nup` with `o2n_nup.py`. `pack-game.py` reads the profile, generates a per-title NPDM and NACP, and packages the shared `o2n-game.nso` into an NSP. With `exefs` configured, the packer verifies the dump's module build ID. Deploy ExeFS, RomFS and resource packs separately on the SD card. `o2n_romfs_pack.py` can package loose RomFS files as a split image. `o2n_shextract.py` extracts NVN2 programs, `o2n_xlate` translates Ampere instructions to GLSL using vendored Ryujinx code, and patched `o2n-uam` compiles GLSL to Maxwell DKSH. `o2n_shbuild.py` manages caching, parallel compilation and custom shaders. `o2n_shpack.py` collects DKSH and binding metadata. The optional `o2n_movies.py` uses FFmpeg and libvpx VP9 to re-encode larger WebM files and keeps overlay entries at the original file lengths.
2. **Switch 1 game runtime.** The installed title's `src/game/main.c` reads the current Program ID, locates the matching `game.ini` on the SD card, loads `settings.ini` and calls `o2n_boot`. The runtime verifies the NPDM, NSO and module build ID, loads, rewrites and maps modules, sets up SVC and IPC adapters, RomFS and memory, then starts the game thread. The game's AArch64 code runs natively. The game thread records commands through the NVN compatibility layer. The graphics service thread uses deko3d to manage resources, submit work and present frames. It loads Maxwell shaders from the offline pack. The supervisor loop handles exits, crashes, stalls and diagnostics.
3. **Settings NRO and desktop management.** Use `Ounce2NX.nro` to edit each game's `settings.ini`, check runtime status, stop titles that are still running and clear the HOME icon cache. The desktop GUI launches `tools/engine/o2n_engine.py` through `engine.cpp`/`proc.cpp` and reads progress, logs, results and errors over the JSON Lines protocol. The Python backend reuses the CLI implementation to select dumps, build NSPs, start or track shader jobs, prepare video packs and transfer files. `o2n_fetch.py` ships with the GUI, resolves GitHub refs, installs a toolkit for the matching commit and verifies the payloads bundled in the AppImage and Windows portable ZIP.

## Architecture and entry points

### Native modules

| Location | Key files and responsibilities |
| --- | --- |
| `src/game/` | `main.c` is the entry point for installed titles. It opens the boot console on error or early stop and displays the reason |
| `src/runtime/` | `boot.c` manages startup and cleanup. `layout.c`, `loader.c`, `rewrite.c` and `ro.c` handle module layout, mapping, Cortex-A57 adaptation and dynamic modules. `gate.c`/`gate_asm.s`, `ipc.c`, `iface.c`, `hook.c`/`hook_asm.s` and `s2only.c` handle system calls and SDK services. `commit_boot.c`/`commit_asm.s`, `reclaim.c` and `zerofill.c` handle lazy memory. `romfs_boot.c`/`romfs_io.c` handle RomFS. `gfx_service.c`, `nvn.c`, `nvn_dk.c`, `nvn_vpool.c` and `nvn_upscale.c` handle graphics. `movie*` and `vdec*` handle media. `crash.c`, `stall.c` and `logfile.c` provide diagnostics. `shaders/` contains built-in GLSL |
| `src/common/` | `config.c` and `settings_model.c` handle configuration and settings. `dump.c`, `nso.c`, `nro.c`, `npdm.c`, `codec.c`, `patch.c` and `romfs.c` handle file formats and validation. `commit.c`, `slab.c` and `spanset.c` manage memory. `nvn_cmd.c`, `nvn_fmt.c`, `nvn_state.c` and `nvn_vmap.c` provide portable graphics logic. `movie_core.c`, `vdec_core.c` and `yuv.c` provide core video logic |
| `src/settings/` | `main.cpp`, `game_tab.cpp`, `console_tab.cpp`, `kit.*` and `games.*` implement the UI. `platform_switch.c` uses Switch services, and `platform_desktop.c` provides test data driven by environment variables. `script.cpp` supports scripted desktop UI actions and screenshots |
| `src/gui/` | `main.cpp`, `app.cpp` and `*_tab.cpp` organize the screens. `engine.*`, `proc.*`, `json.*` and `tasks.*` handle subprocesses and the protocol. `desk.*`, `widgets.*`, `pick.*` and `icon.*` provide shared UI, file selection and icon conversion |
| `src/mtp/` | Implements the Windows Portable Devices helper used for USB MTP transfer |
| `src/borealis_notify/` | Contains `notification_manager.cpp`, its header and `notification_manager.cmake`. CMake replaces the upstream notification manager for both UIs |
| `include/o2n/` | `boot.h`, `gate.h`, `loader.h` and `rewrite.h` define runtime interfaces. `config.h`, `settings_model.h` and `patch.h` handle configuration. `nvn_abi.h`, `nvn_pack.h`, `nvn_cmd.h`, `romfs.h` and `movie_core.h` define ABI and data formats. `vdec_native.h` defines the native image bridge |
| `app/Makefile` | Builds with devkitA64/libnx using `-std=gnu11`, `-march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE`, `-O2 -g` and section flags. Produces the runtime NSO, template NPDM and linker map. Builds the deko3d replacement objects separately with `-std=gnu++17 -fno-rtti -fno-exceptions` |
| `src/settings/CMakeLists.txt` and `src/gui/CMakeLists.txt` | Require CMake 3.20 or later. Settings uses C11/C++17, with deko3d on Switch and SDL2 for desktop tests. ASan is off by default on Windows. The GUI uses C++17 and SDL2, defaults to Release and uses bundled SDL2 for the Windows portable ZIP |
| `src/settings/i18n.*` and both UIs' `res/i18n/` | The UIs share language resolution for `en-US` and `zh-Hans` and CJK font fallback. CMake copies the built-in Borealis resources, then adds each UI's translation JSON |
| `config/` | `game.npdm.json` is the 64-bit application metadata template. It defines threads, service access, memory and kernel capabilities. The packer fills in each title's Program ID. `settings.ini.example` shows version 3 of the user settings, including diagnostics, rendering, upscaling, dynamic resolution and frame rate |

### Game profiles

| Directory | `profile.ini` | `asm/` | `patches/` | `custom_shaders/` | `versions/` |
| --- | --- | --- | --- | --- | --- |
| `games/fast-fusion/` (Fast Fusion) | Yes | 8 `.s` files | 15 `.ini` files | None | None |
| `games/fire-emblem-fortune-s-weave/` (Fire Emblem: Fortune's Weave) | Yes | 2 `.s` files | 9 `.ini` files | None | None |
| `games/mariotennis/` (Mario Tennis Fever) | Yes | None | 8 `.ini` files | None | None |
| `games/pokopia/` (Pokopia) | Yes | 1 `.s` file | 12 `.ini` files | 9 `.glsl` files | None |

The table lists tracked profiles. For the local WIP profiles, see [Local untracked workspace files](#local-untracked-workspace-files).

`games/local.ini.template` lists paths for the local ExeFS, game icon, shader pack and video pack, along with clock and video preferences. Copy it into the matching profile directory as the ignored `local.ini`. The public `patches/*.ini` files load in filename order. Multi-version profiles support `versions/<version>/version.ini` and per-version `patches/`, `asm/` and `custom_shaders/` directories. Each tracked profile targets a single version. Module build IDs and expected original patch values constrain the target code. See the [profile guide](docs/profile.md).

### PC tools and scripts

`o2n_shextract.py` scans Capcom RE Engine KPKA v4 archives for SDF NVN2,
GLSLC and BNSH shaders. It also reads v2 shader archives in Unreal Engine v11
paks for LSLGS* NVN2, GLSLC and BNSH shaders. Large archives use parallel entry
ranges. Extraction cache version 3 rebuilds older indexes to pick up graphics
shaders with stage-specific LSLGS prefixes. The engine also retries extraction
when the cached shader index has only its header or is empty.

| Location | Contents and responsibilities |
| --- | --- |
| `tools/shaders/` | `o2n_cra.py` reads CRA, `o2n_shextract.py` extracts NVN2, `o2n_shbuild.py` translates, compiles and packs shaders, and `o2n_uamcheck.py` verifies incremental rules. `requirements.txt` pins `lz4` and, for Python versions earlier than 3.14, `backports.zstd`. `LICENSE-nxnative.txt` records the source. `uam/` contains `o2n-uam.patch` and `changes.json` |
| `tools/shaders/xlate/` | `Program.cs` supports GLSL or SPIR-V output and binding JSON. `o2n_xlate.csproj` defines a `net10.0` executable, enables unsafe code, disables nullable analysis and references the vendored Ryujinx code. `selftest` includes `HalfLaneTest.cs` and `PredLutTest.cs` |
| `tools/host/` | `o2n_nup.py` validates and unpacks NUP files. `o2n_movies.py` re-encodes video and builds overlay packs. `o2n_shpack.py` writes the main DKSH pack, split volumes, patch packs and storage-buffer correction tables. `o2n_bntx_trim.py` trims standalone BNTX mip chains, and `o2n_romfs_pack.py` builds split RomFS images with optional `--override` directories. `o2n_zbic.c` and `o2n_zbic.py` provide standalone ZBIC decoding and NSO preparation |
| `tools/engine/` | `o2n_engine.py` connects the local CLI to the GUI. `o2n_fetch.py` fetches source and a toolkit for the matching commit or installs the payload bundled in a desktop release |
| `scripts/bootstrap.sh`, `env.sh` and `build.sh` | Set up a new checkout and check tools, load the environment, and forward to `make`, respectively |
| `scripts/build-settings.sh`, `build-gui.sh`, `build-shader-tools.sh` and `build-hacbrewpack.sh` | Build Settings, the desktop GUI, the offline shader tools and the standalone NSP packer, respectively |
| `scripts/build-switch-tools.sh`, `build-windows-bundle.py`, `test-windows-bundle.py` and `o2n_pe.py` | Build Windows host tools in UCRT64, assemble the portable ZIP and verify isolated installation and PE dependencies |
| `scripts/build-mtp.sh` | Builds the UCRT64 USB MTP helper at `external/bin/o2n-mtp.exe` |
| `scripts/build-zbic.sh` | Builds the standalone host ZBIC decoder. The root Makefile exposes it as `make zbic` |
| `scripts/fetch-borealis.sh`, `fetch-fonts.sh` and `fetch-pfd.sh` | Fetch pinned versions of Borealis, IBM Plex and portable-file-dialogs, respectively |
| `scripts/build-toolkit.py`, `build-appimage.sh` and `test-appimage.sh` | Assemble prebuilt tools with matching source, package the AppImage and run isolated smoke tests, respectively |
| `scripts/pack-game.py`, `o2n_profile.py` and `o2n_cave.py` | Create profiles and package NSPs, parse profiles, and generate and validate patch INI files from cave assembly, respectively |
| `scripts/o2n_card.py` and `sdftp.py` | Wrap FTP, mounted directories and USB MTP through Windows Portable Devices or Linux GIO. Provide commands for generating configuration, syncing to the SD card and downloading logs |
| `scripts/collect-licenses.py` and `check-public-tree.sh` | Generate the license inventory and check the linker map, and scan the public tree for privacy and distribution violations, respectively |
| `tests/` | Python unittest modules cover movies (`test_movies.py`), NUP (`test_nup.py`), split RomFS (`test_romfs_pack.py`), shader performance (`test_shader_perf.py`), WPD MTP (`test_win_mtp.py`), Windows workflows (`test_windows_compat.py`) and ZBIC preparation (`test_zbic_preparation.py`). Standalone C11 tests cover split RomFS reads (`romfs_image.c`), `PACGA` (`test_pacga.c`) and the runtime changes listed above |

`third_party/` contains a subset of the deko3d 0.5.0 source and two patches, the VP8/VP9 decoding subset of libvpx 1.17.0, the Ryujinx 1.3.2 Shader/Common/Spv.Generator projects with nxnative and Ounce2NX changes, stb image headers and license texts. The ignored `external/` holds downloaded or built copies of Borealis, portable-file-dialogs, IBM Plex, hacBrewPack, Mbed TLS and uam, along with translator output and the shader Python virtual environment. devkitPro supplies the remaining runtime deko3d objects, libnx, stock uam and switch-tools. See the [build guide](docs/building.md), [command-line guide](docs/usage.md), [desktop GUI guide](docs/gui.md), [profile guide](docs/profile.md), [FAQ](docs/faq.md) and [licenses](docs/licences.md).

## Windows builds and internationalization

- MSYS2 UCRT64 builds the native `build/gui/ounce2nx-gui.exe`, `build/settings-desktop/Ounce2NX.exe`, `npdmtool.exe` and `nacptool.exe`, as well as hacBrewPack, patched uam and the self-contained translator. The portable ZIP bundles SDL2 and Python and installs the payload to `%LOCALAPPDATA%\Ounce2NX` on first launch. The GUI writes its settings to `%APPDATA%\Ounce2NX\desktop.ini`.
- Both UIs support `en-US` and `zh-Hans` and use the system language by default. Choose a language manually under **Settings** in the desktop GUI or **System** in the Settings NRO, then restart the app. For desktop tests, `O2N_LANG` can override the system language in **Auto** mode. The Settings NRO reads `ui.ini` from the Ounce2NX directory on the SD card. Set `O2N_SD_ROOT` to use an isolated directory in the desktop test build.
- Use WSL2 Ubuntu for Linux builds and public-tree checks. For a runtime-only build without local devkitPro, use a devkitA64 Docker container with the patched `external/bin/o2n-uam` on `PATH`, then run `make -C app FRONT=game`. Switch runtime and NRO builds, cave verification and linker map coverage checks need the corresponding devkitPro tools or build outputs.
- Use `py -3 -I -X utf8 scripts/pack-game.py pack ...` when a legacy Windows code page cannot print a game's title. With DBI MTP, use `put DEVICE STORAGE MTP_PATH LOCAL_PATH`. Remove an existing destination with `rm DEVICE STORAGE MTP_PATH` before sending its replacement.

## Development setup runbook

1. In WSL2 Ubuntu, go to the repository root and run `git config core.hooksPath .githooks`. Verify the setup with `git config --get core.hooksPath` and `git ls-files --eol`, and check new files' bytes separately. Run `make check-public`.
2. Install dependencies for the target. The Switch runtime needs devkitPro, devkitA64, libnx, deko3d, stock uam and switch-tools. The shader tools need Meson, Bison, Flex, Mako and the .NET 10 SDK. The desktop GUI needs SDL2 development files and working OpenGL through WSLg/Mesa. Video re-encoding needs FFmpeg. See `.github/workflows/release.yml` for additional AppImage dependencies.
3. Run `./scripts/bootstrap.sh`. It checks tools, fetches Borealis, creates `.env` from `.env.example` if needed, attempts to build hacBrewPack and patched uam, and runs `make app`. Edit the ignored `.env` as needed to set `O2N_KEYS`, the transfer method `O2N_VIA` and any corresponding FTP parameters, and the package output directory `O2N_OUTPUT`. In each new shell, run `source scripts/env.sh` from the repository root. To enable the upscaler, make sure `./scripts/build-shader-tools.sh --uam-only` or `make shader-tools` succeeds before running `make app`.
4. Run `make gui` or `make game PROFILE=games/<folder>` as needed. Use your own dumps and keys. Keep large files, output packages and shader work directories outside the repository, preferably on the WSL2 Linux file system. Set `O2N_OUTPUT` for package output and `O2N_WORK` for shader work.
5. Ubuntu 26.04.1 is suitable for local development. Official Linux x86-64 releases target Ubuntu 22.04 and use GitHub Actions. For local packaging tests on newer distributions, you can pass `--allow-libs` to `scripts/build-toolkit.py` and `scripts/build-appimage.sh`. This option skips release compatibility checks. Use the resulting artifacts only for local verification.
6. On Windows, build the desktop apps and host tools from a UCRT64 shell. Package with Switch artifacts from the same commit. Build the toolkit first, then build and verify the portable ZIP. See the [Windows build guide](docs/building.md#windows-msys2-ucrt64).

## Verification and CI

This matrix records pre-r2 checks. See [tag status](#v0163-r2-status) for the current CI results.

| Check | Coverage | Status at handoff |
| --- | --- | --- |
| `make check-public` and `git diff --check` | Scan the public tree and check patch whitespace | `git diff --check` and a fallback scan of 1,097 Git-visible paths passed. The Windows sandbox blocks Git Bash, MSYS2 Bash and WSL. |
| `py -3 -I -B scripts/check-i18n.py` / `make check-i18n` | Check translation keys, placeholders and literal lookup calls | Both UIs passed with both languages. Earlier desktop checks also matched the copied Borealis resources and project JSON to their sources |
| `py -3 -I -B -m unittest discover -s tests` | Host tools, MTP, shader extraction and compilation, movies, NUP, ZBIC, BNTX and split RomFS | All 145 passed during Plan B validation. The release-prep Windows sandbox blocks temporary-directory and process operations needed by the full suite. All 11 BNTX and RomFS tests passed with inherited permissions on temporary test directories. |
| Standalone host C11 tests | Build with `gcc -std=c11 -Wall -Wextra -Werror` and run with the needed project sources | The lazy physical memory, reclaim and gate affinity tests passed in release preparation. The RomFS C fixture passed in the Windows Python suite. |
| `make -C app FRONT=game` and `scripts/check-build-id.py` | Build the runtime and verify the ID the boot log reads | Plan A built in devkitA64 Docker with `uam-kind = o2n`. The release rebuild follows the version bump. The earlier v11 build-ID check passed for `0917e44f347e3e63`. |
| `scripts/build-settings.sh switch` | Build the Settings NRO | Passed for v11 in devkitA64 Docker. The embedded build ID matches the linked ELF and the installed SD readback matches the local SHA-256. |
| `make check-cave` | Assemble with devkitA64 and compare generated patch INI files | All 11 cave sources matched in Docker, including the two tracked Fire Emblem caves. |
| `external/xlate/o2n_xlate selftest` or `external/xlate/o2n_xlate.exe selftest` | Half-precision lane folding, all 256 PLOP3 truth tables and operand constraints | The Windows translator passed in the portable ZIP smoke test |
| `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` | Check that the license inventory covers every statically linked library | Passed for the pre-bump Plan A runtime. |
| `scripts/test-appimage.sh <AppImage>` | Unpack and install with an isolated temporary HOME and PATH, then check tools, licenses, Python dependencies, selftest, a DKSH sample, the uam ID and shared libraries | Passed in the GitHub Actions `appimage` job. Verify window behavior separately |
| `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` | Check installation, PE imports, licenses, doctor and tools in an isolated directory | Passed for the v11 Windows portable ZIP. |
| `python3 -I tools/shaders/o2n_uamcheck.py <old-uam> <new-uam> <work-dir>` | Compare output from two uam versions to find shaders missed by the `changes.json` rules | Zero misses in a 300-shader sample for `77016ace85149b0c` |
| `python3 -I tools/engine/o2n_engine.py --repo . doctor` | Report the current checkout's tools, payload and prerequisites for each step | Passed in the isolated installation of the Windows portable ZIP |
| Byte inspection and `python3 -I -B` with `ast.parse` | Check UTF-8 without BOM, LF, final newlines, whitespace and changed Python syntax | Passed for the 19 release files, including syntax checks for three Python files. |
| `boot_stop=selftest` / `boot_stop=map` | On Switch 1, stop after the synthetic CPU self-test or at the end of mapping to isolate startup problems | Available for targeted hardware checks |
| `src/runtime/selftest.c`, `commit_boot.c`, `nvn_selftest.c` and `nvn_cstest.c` | Verify rewriting, mapping and the SVC gate, lazy memory fault recovery, NVN and compute shaders on hardware. Additional self-tests cover upscaling and YUV | The v10 display-slimming self-test passed on Switch 1. Check the v14 deferred physical memory self-test and gameplay logs during the combined hardware replay. |
| `O2N_LANG` and `O2N_UI_SCRIPT` | Verify Settings choices through the desktop test build | Native UCRT64 Settings selected `256` from `512` and saved it in `en-US`, then reloaded and displayed `256` in `zh-Hans`. |

The release workflow, `.github/workflows/release.yml`, runs manually or when a `v*` tag is pushed. The `switch` job builds the runtime and NRO in a devkitA64 container and checks patched uam and linker map license coverage. The `linux` job builds the Linux x86-64 toolkit. The `appimage` job builds and tests the AppImage on Ubuntu 22.04, with additional smoke tests on Debian 12, Fedora 41 and Arch. The `windows` job reuses the `switch` artifacts, builds the native tools and GUI in UCRT64, produces the toolkit and portable ZIP, and runs smoke tests. A tag run collects the artifacts from both platforms and creates a draft release. Manual run 47878644765 for `bb9c6c2` passed `switch`, `linux`, `appimage` and `windows` with the built Switch NSO and NRO. The `release` job was skipped as expected for `workflow_dispatch`. [GitHub Actions run 47878644765](https://github.com/P4rfa1t/Ounce2NX/actions/runs/47878644765)

## Plan B offline BNTX trimming

`tools/host/o2n_bntx_trim.py` trims standalone Switch 2 and Switch 1 archives in a
loose RomFS tree. It copies retained block-linear mip data verbatim, rewrites
BRTD image offsets and relocations, and publishes only files that shrink. Give
each run a new or empty output directory. Use `trim-dir --dry-run --verify` to
measure recompressed sizes and verify retained bytes without creating an output
tree. The `verify` command checks an existing file or tree. Zstd uses Python 3.14's
standard library or the optional `zstandard` package.

```sh
python3 -I tools/host/o2n_bntx_trim.py trim-dir romfs --out romfs-256 --max-size 256 --verify
python3 -I tools/host/o2n_romfs_pack.py romfs romfs.o2n-img --override romfs-256
```

Repeated `--override` directories replace matching base paths in order. The
last match supplies the file and size. Keep the dump, overrides and split image
in separate directories.

Fire Emblem Update 1.1.1 has 4,564 standalone `.bntx.zst` archives
and no loose `.bntx`. The fresh scan found 12,211 textures including
3,950 with a non-power-of-two dimension. All 84 textures in
`UI/Gmap/gmap_textures.bntx.zst` are in that group and remain unchanged.
The first embedded BNTX in each of 738 particle containers parsed successfully
with 9,949 additional textures in total. Those containers remain untouched.

All three verified runs passed with zero errors. The tool requires an
explicit maximum size. Input totals were 4,840,502,603 bytes on disk and
9,417,968,312 bytes decoded.

| Cap | Changed archives | Changed textures | File MiB saved | Decoded MiB saved |
| --- | ---: | ---: | ---: | ---: |
| 512 | 216 | 3,270 | 2,381.67 | 4,307.59 |
| 256 | 245 | 5,921 | 2,965.70 | 5,126.21 |
| 128 | 264 | 6,322 | 3,126.58 | 5,343.60 |

The new external `bntx-trim-override` uses 256 px. It saves 3,109,765,451
file bytes and 5,375,215,840 decoded bytes versus the dump. All 245 files
match both the earlier override and the bytes inside split image
`3f14beac2a30b4d8` (252,686 files, 13 chunks, 25,947,249,436 bytes).
No rebuild is needed. The existing image was previously deployed through
DBI MTP. The external inventory lists every archive and marks replacements.

## RG16F array image stores and vertex remainder

`ca0583b` binds a null color target for attachmentless draws and writes back
pending graphics image stores before dependent work. Its boot readbacks
exercise fragment stores without attachments as well as four-layer RG16F
stores, sampling and primitive IDs.

Switch 1 read back all four layers in the B store, B sample and C primitive
ID boot checks. The expected red half words now match the hardware's
truncation. In the game, Deinterleave's four R32F layers contained -20000
while HBAO's RG16F layers stayed zero even with the byte-identical B store
fragment module.

The HBAO vertex module used `ISCADD.PO` for the signed product in its vertex
ID remainder. That encoding computed `5*q + 1` in place of `-3*q`. Each of
the four resulting triangles touched the clip rectangle at one corner, with
zero covered pixels. The capture recorded the same raster state in both
passes and a different fragment image handle in slot 0. The image-store
readback ran after writeback on the same queue. The temporary register and
live array probes have been removed.

In `7749df3`, patched uam `43e3240feb0a9a98` keeps the sign on the full
product and falls back to multiplication when `ISCADD` cannot encode both
negations. Recompiling the captured vertex module changed one bit in the
DKSH. The `changes.json` entry invalidates all cached modules because the
optimizer can introduce the affected multiplication. Existing shader packs
need recompilation with that compiler, including any active patch pack.
`app/Makefile` tracks the patched compiler binary for embedded upscaler
and image-store self-test shaders as well as the `uam-kind` stamp.
Boot test D uses the same signed remainder path in a synthetic 12-vertex
draw and verifies primitive IDs in all four layers.

Switch 1 hardware verification passed. Lighting in Obelisk Sanctuary and
indoor SSAO rendered correctly with runtime `04ddfc483537d641` and the
recompiled shader pack `a14cf17a6ea2d87d`.

The devkitA64 Docker build produced a 1,244,151-byte `build/o2n-game.nso`
with GNU build ID `04ddfc483537d641fce416655438058e5dfe6aa0`.
The embedded ID, runtime linker map license inventory and `uam-kind = o2n`
checks passed. The old/new uam comparison covered 349 unique sources,
with two changed modules and zero cache-rule misses.

## Maintenance pitfalls

- **Patched uam and caching.** Game shader packs and runtime upscaling depend on the project's patched `o2n-uam`. `app/Makefile` records `uam-kind` and rebuilds the relevant shaders and `nvn_upscale.o` when switching between stock and patched uam. After changing the patch, update the last entry in `changes.json`. It uses source IDs and matching rules to decide whether to reuse cached output. Rules can match GLSL or constant data in an old module. An empty rule list means zero shaders are affected. Missing rules or an unknown compiler ID trigger a full rebuild.
- **Game threads and memory.** `GAME_THREAD_OBJS` uses `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`. NVN, movie and vdec use per-object rules for FP/NEON. Game threads avoid newlib and libnx thread state and blocking locks. Return the appropriate error type for unimplemented operations and log each kind only once. The default `memory = lazy` reserves a larger virtual heap, commits memory on demand and reclaims zero-filled pages when eligible. Initialization or self-test failures fall back to the real heap. `memory = real` uses the available real heap directly.
- **FAT32 splitting and overlay precedence.** Large files in loose RomFS go in `<name>.o2n-parts/` with parts named `0`, `1` and so on. Each part is 4,294,901,760 bytes, and the final part may be shorter. Packed RomFS images use `romfs.o2n-img/manifest.ini` and the image chunks it describes. Keep that manifest and its chunks together when syncing. Shader packs use `shaders.pack` and `shaders.<n>.pack`, with a default split threshold of 3,584 MiB. `shaders.fix.pack` takes precedence over the main pack. A stale patch pack can override newer modules after a pack update.
- **Display and native video.** Keep the boot console lazy and reuse the swapchain only when the VI layer, dimensions and image count match. Native video uploads can be sampled across queues, so keep the per-queue image cache invalidation keyed to `g_native_tex_ver`.
- **Licenses and the public tree.** Both UIs use the MIT-licensed `src/borealis_notify/` to replace the GPL-3.0 notification manager. The standalone GPL-2.0 `hacBrewPack` links against Mbed TLS 2.16.12 and ships with the corresponding source. Release symbol ceilings are glibc 2.35 and `GLIBCXX_3.4.30`. `o2n-uam` must never link against `jemalloc`. The public-tree check rejects keys, game data, game icons, logs, specific private or generated directories, files larger than 4 MiB, machine-specific user paths and game `title_id` values outside allowed locations. See `scripts/check-public-tree.sh` and the [licenses guide](docs/licences.md).
- **Outdated documentation.** The header of `fetch-pfd.sh` incorrectly names bootstrap as the caller. The GUI build and packaging scripts call it. Use the root `Makefile`, the scripts and the release workflow to determine the current entry points.
- **WSL2 memory and cross-drive performance.** Large shader builds use both memory and disk bandwidth. Keep dumps and work directories on the WSL2 Linux file system when possible. If a build runs out of memory, check the WSL2 memory limit and build parallelism. Adjust `O2N_SHADER_JOBS` and `O2N_SHADER_MEM_GIB` as needed, and restart WSL if required after changing its settings.

## December 20 runtime review and P1 follow-up

The texture allocation floor now covers lazy generic and depth mappings on existing handles, including display images. Rebuild the runtime before testing this change on hardware.

Pending moebios work

- Compare the now-enabled `memory_pack_burst = auto` policy on hardware.
- Reduce core mask logging in `gate.c` (`c855703562`).
- Review BC alias handling (`121e92bacb`).
