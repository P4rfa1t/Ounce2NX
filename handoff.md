# Ounce2NX 开发交接

## 1. 仓库快照

| 项目 | 交接状态 |
| --- | --- |
| 本地工作区 | 从仓库根目录运行构建和验证命令 |
| 分支与版本 | `main` 的基线为 `9054027`，源码版本 `0.1.2`。Windows 构建、发布及国际化改动在本地工作树中 |
| 远程 | `origin` 指向 `https://github.com/P4rfa1t/Ounce2NX.git`，fetch 与 push 相同 |
| GitHub 状态 | 2026-12-07 查询结果为空，0 个 tag、Release、Open Issue 和 Open PR |

远程状态可在 GitHub 复核。[仓库](https://github.com/P4rfa1t/Ounce2NX) · [Tags](https://github.com/P4rfa1t/Ounce2NX/tags) · [Releases](https://github.com/P4rfa1t/Ounce2NX/releases) · [Open Issues](https://github.com/P4rfa1t/Ounce2NX/issues?q=is%3Aissue+is%3Aopen) · [Open PRs](https://github.com/P4rfa1t/Ounce2NX/pulls?q=is%3Apr+is%3Aopen)

| 提交 | 脉络 |
| --- | --- |
| `0c37579` | 初始代码库 |
| `9ff2870` | README 将游戏支持列表标为开发中 |
| `e78d1a6` | 修复深度纹理导致的 GPU 崩溃，版本升至 `0.1.1` |
| `9054027` | 修复着色器编译器的 `dFdy`，支持仅重编译受变更影响的着色器，版本升至 `0.1.2` |

## 2. 三条主链路

1. **PC 离线构建、着色器与视频。** 使用自有游戏的 ExeFS/RomFS，或用 `o2n_nup.py` 从 `.nup` 恢复转储目录。`pack-game.py` 读取 Game Profile，生成每个标题的 NPDM/NACP，并把共用的 `o2n-game.nso` 打成 NSP。配置了 `exefs` 时，打包器还会校验转储的模块构建 ID。游戏 ExeFS、RomFS 和资源包通过 SD 卡单独部署。着色器由 `o2n_shextract.py` 提取 NVN2 程序，经 `o2n_xlate` 和 vendored Ryujinx 把 Ampere 指令转换为 GLSL，再用补丁版 `o2n-uam` 编译为 Maxwell DKSH。`o2n_shbuild.py` 管理缓存、并行编译和自定义着色器，`o2n_shpack.py` 汇总 DKSH 和绑定元数据。可选的 `o2n_movies.py` 用 FFmpeg/libvpx VP9 重编码较大的 WebM，输出与原文件长度匹配的 RomFS 覆盖包。
2. **Switch 1 游戏运行时。** 已安装标题的 `src/game/main.c` 读取当前 Program ID，在 SD 卡上定位对应的 `game.ini`，加载 `settings.ini` 后进入 `o2n_boot`。运行时验证 NPDM/NSO 和模块构建 ID，加载、重写并映射模块，配置 SVC/IPC 适配、RomFS 和内存，再启动游戏线程。游戏 AArch64 代码原生执行。游戏线程进入 NVN 兼容层记录命令，图形服务线程用 deko3d 处理资源、提交和显示，从离线包取用 Maxwell 着色器。监督循环处理退出、崩溃、卡顿和诊断。
3. **Settings NRO 与桌面管理。** `Ounce2NX.nro` 用于编辑每个游戏的 `settings.ini`、查看运行状态、结束仍在运行的标题、清理 HOME 图标缓存。桌面 GUI 通过 `engine.cpp`/`proc.cpp` 启动 `tools/engine/o2n_engine.py`，消费 JSON lines 协议中的进度、日志、结果和错误。Python 后端复用 CLI 实现，负责选择转储、构建 NSP、启动或跟踪着色器任务、准备视频包和传输文件。随 GUI 分发的 `o2n_fetch.py` 解析 GitHub ref、安装匹配提交的工具包，并验证 AppImage 和 Windows 便携 ZIP 的内置载荷。

## 3. 代码与构建入口

### 原生模块

| 位置 | 关键文件与边界 |
| --- | --- |
| `src/game/` | `main.c` 是安装标题的入口。配置缺失或启动提前停止时显示原因 |
| `src/runtime/` | `boot.c` 管理启动和清理。`layout.c`、`loader.c`、`rewrite.c`、`ro.c` 负责模块布局、映射、Cortex-A57 适配和动态模块。`gate.c`/`gate_asm.s`、`ipc.c`、`iface.c`、`hook.c`/`hook_asm.s` 和 `s2only.c` 处理系统调用与 SDK 服务。`commit_boot.c`/`commit_asm.s`、`reclaim.c`、`zerofill.c` 处理延迟内存。`romfs_boot.c`/`romfs_io.c` 服务 RomFS。`gfx_service.c`、`nvn.c`、`nvn_dk.c`、`nvn_vpool.c`、`nvn_upscale.c` 处理图形。`movie*`、`vdec*` 处理媒体。`crash.c`、`stall.c` 和 `logfile.c` 提供诊断。`shaders/` 包含内置 GLSL |
| `src/common/` | `config.c`、`settings_model.c` 是配置和设置项逻辑。`dump.c`、`nso.c`、`nro.c`、`npdm.c`、`codec.c`、`patch.c`、`romfs.c` 负责格式与校验。`commit.c`、`slab.c`、`spanset.c` 管理内存。`nvn_cmd.c`、`nvn_fmt.c`、`nvn_state.c`、`nvn_vmap.c` 提供可移植图形逻辑。`movie_core.c`、`vdec_core.c` 和 `yuv.c` 提供视频核心逻辑 |
| `src/settings/` | `main.cpp`、`game_tab.cpp`、`console_tab.cpp`、`kit.*`、`games.*` 负责 UI。`platform_switch.c` 使用 Switch 服务，`platform_desktop.c` 提供环境驱动的测试数据。`script.cpp` 支持桌面脚本操作和截图 |
| `src/gui/` | `main.cpp`、`app.cpp`、`*_tab.cpp` 组织页面，`engine.*`、`proc.*`、`json.*`、`tasks.*` 负责进程和协议。`desk.*`、`widgets.*`、`pick.*`、`icon.*` 提供通用 UI、文件选择与图标转换 |
| `src/borealis_notify/` | `notification_manager.cpp`、对应头文件和 `notification_manager.cmake`。CMake 为两个 UI 替换上游通知管理器 |
| `include/o2n/` | `boot.h`、`gate.h`、`loader.h`、`rewrite.h` 是运行时接口。`config.h`、`settings_model.h`、`patch.h` 管理配置。`nvn_abi.h`、`nvn_pack.h`、`nvn_cmd.h`、`romfs.h`、`movie_core.h` 等定义 ABI 和数据格式 |
| `app/Makefile` | devkitA64/libnx 构建，使用 `-std=gnu11`、`-march=armv8-a -mtune=cortex-a57 -mtp=soft -fPIE`、`-O2 -g` 和分段标志。生成运行时 NSO、模板 NPDM 和链接 map。deko3d 替换对象以 `-std=gnu++17 -fno-rtti -fno-exceptions` 单独编译 |
| `src/settings/CMakeLists.txt`、`src/gui/CMakeLists.txt` | CMake 3.20 起。Settings 采用 C11/C++17，Switch 用 deko3d，桌面测试构建用 SDL2，Windows 默认关闭 ASan。GUI 用 C++17 和 SDL2，默认 Release，Windows 便携包使用内置 SDL2 |
| `src/settings/i18n.*`、两套 UI 的 `res/i18n/` | 两套 UI 共用 `en-US`、`zh-Hans` 的语言解析和 CJK 字体回退。CMake 复制 Borealis 的内置资源，再加入各自的翻译 JSON |
| `config/` | `game.npdm.json` 为 64 位应用元数据模板，定义线程、服务访问、内存和 kernel capabilities，由打包器填充每个标题的 Program ID。`settings.ini.example` 是版本 3 的用户设置示例，涵盖诊断、渲染、上采样、动态分辨率、帧率等 |

### 游戏 Profile

| 目录 | `profile.ini` | `asm/` | `patches/` | `custom_shaders/` | `versions/` |
| --- | --- | --- | --- | --- | --- |
| `games/fast-fusion/`（Fast Fusion） | 有 | 8 个 `.s` | 14 个 `.ini` | 无 | 无 |
| `games/mariotennis/`（Mario Tennis Fever） | 有 | 无 | 8 个 `.ini` | 无 | 无 |
| `games/pokopia/`（Pokopia） | 有 | 1 个 `.s` | 12 个 `.ini` | 9 个 `.glsl` | 无 |

`games/local.ini.template` 记录本地 ExeFS、图标、着色器包和视频包路径，以及时钟和视频偏好。将它复制为对应 Profile 下被忽略的 `local.ini`。公共 `patches/*.ini` 按文件名顺序读取。多版本 Profile 支持 `versions/<version>/version.ini`、`patches/`、`asm/` 和 `custom_shaders/`，当前三个 Profile 均为单版本。模块构建 ID 与补丁预期旧值共同约束目标代码。详见 [Profile 文档](docs/profile.md)。

### PC 工具与脚本

| 位置 | 内容与职责 |
| --- | --- |
| `tools/shaders/` | `o2n_cra.py` 读 CRA，`o2n_shextract.py` 提取 NVN2，`o2n_shbuild.py` 转换、编译和打包，`o2n_uamcheck.py` 验证增量规则。`requirements.txt` 固定 `lz4` 和 Python 3.14 以下的 `backports.zstd`，`LICENSE-nxnative.txt` 记录来源。`uam/` 包含 `o2n-uam.patch` 和 `changes.json` |
| `tools/shaders/xlate/` | `Program.cs` 支持 GLSL 或 SPIR-V 输出及绑定 JSON。`o2n_xlate.csproj` 为 `net10.0` 可执行项目，启用 unsafe、关闭 nullable，引用 vendored Ryujinx。`HalfLaneTest.cs` 和 `PredLutTest.cs` 汇入 `selftest` |
| `tools/host/` | `o2n_nup.py` 验证并解包 NUP，`o2n_movies.py` 重编码视频并生成覆盖包，`o2n_shpack.py` 写 DKSH 主包、分卷、补丁包及存储缓冲区修正表 |
| `tools/engine/` | `o2n_engine.py` 串联本地 CLI 与 GUI，`o2n_fetch.py` 获取匹配提交的源代码与工具包，或安装桌面发布包的内置载荷 |
| `scripts/bootstrap.sh`、`env.sh`、`build.sh` | 首次初始化与工具检查、加载环境、转发到 `make` |
| `scripts/build-settings.sh`、`build-gui.sh`、`build-shader-tools.sh`、`build-hacbrewpack.sh` | 分别构建 settings、桌面 GUI、离线 shader 工具和独立 NSP 打包工具 |
| `scripts/build-switch-tools.sh`、`build-windows-bundle.py`、`test-windows-bundle.py`、`o2n_pe.py` | 用 UCRT64 构建 Windows 宿主工具、组装便携 ZIP、验证隔离安装和 PE 依赖 |
| `scripts/fetch-borealis.sh`、`fetch-fonts.sh`、`fetch-pfd.sh` | 分别获取固定版本的 Borealis、IBM Plex 和 portable-file-dialogs |
| `scripts/build-toolkit.py`、`build-appimage.sh`、`test-appimage.sh` | 组装预构建工具及对应源代码、打包 AppImage、运行隔离环境冒烟测试 |
| `scripts/pack-game.py`、`o2n_profile.py`、`o2n_cave.py` | 创建 Profile 与打包 NSP、解析 Profile、从 Cave 汇编生成并校验补丁 INI |
| `scripts/o2n_card.py`、`sdftp.py` | 封装 FTP、GIO/MTP 和挂载目录，提供配置生成、SD 卡同步与日志下载等命令 |
| `scripts/collect-licenses.py`、`check-public-tree.sh` | 生成许可证清单和核对链接 map，扫描公开树内隐私与分发违规内容 |

`third_party/` 保存 deko3d 0.5.0 的源码子集和两份补丁、libvpx 1.17.0 的 VP8/VP9 解码子集、Ryujinx 1.3.2 的 Shader/Common/Spv.Generator 项目及 nxnative 和 Ounce2NX 修改、stb 图像头文件和许可证文本。忽略的 `external/` 保存获取或构建的 Borealis、portable-file-dialogs、IBM Plex、hacBrewPack、Mbed TLS、uam、翻译器输出和 shader venv。运行时的其余 deko3d 对象、libnx、stock uam 及 switch-tools 来自 devkitPro。主要文档包括 [构建](docs/building.md)、[命令行](docs/usage.md)、[桌面 GUI](docs/gui.md)、[Profile](docs/profile.md)、[FAQ](docs/faq.md) 和 [许可证](docs/licences.md)。

## 4. Windows 构建与国际化

- MSYS2 UCRT64 可构建原生 `build/gui/ounce2nx-gui.exe`、`build/settings-desktop/Ounce2NX.exe`、`npdmtool.exe`、`nacptool.exe`、hacBrewPack、补丁版 uam 和自包含翻译器。便携 ZIP 使用内置 SDL2 和 Python，首次启动将载荷安装到 `%LOCALAPPDATA%\Ounce2NX`，GUI 设置写入 `%APPDATA%\Ounce2NX\desktop.ini`。
- 两套 UI 支持 `en-US` 和 `zh-Hans`，默认按系统语言选择。桌面 GUI 的 **Settings** 与 Settings NRO 的 **System** 可手动选择，重启后生效。桌面测试可在 **Auto** 下用 `O2N_LANG` 覆盖系统语言。Settings NRO 从 SD 卡的 Ounce2NX 目录读取 `ui.ini`，桌面测试版可用 `O2N_SD_ROOT` 指定隔离目录。
- WSL2 Ubuntu 用于 Linux 构建和公开树检查。本机仍需安装 devkitPro、devkitA64、libnx、deko3d、stock uam 和 switch-tools，才能在本地构建真实 Switch 运行时与 NRO，并验证 Cave 和运行时链接 map。

## 5. 开发准备 Runbook

1. 在 WSL2 Ubuntu 进入仓库根目录，运行 `git config core.hooksPath .githooks`。用 `git config --get core.hooksPath` 和 `git ls-files --eol` 复核，新增文件另查实际字节。运行 `make check-public`。
2. 按目标配齐依赖。Switch 运行时需 devkitPro、devkitA64、libnx、deko3d、stock uam 和 switch-tools。shader 工具需 Meson、Bison、Flex、Mako 和 .NET 10 SDK。桌面 GUI 需 SDL2 开发文件与可用的 WSLg/Mesa OpenGL，视频重编码需 FFmpeg。AppImage 的额外依赖见 `.github/workflows/release.yml`。
3. 运行 `./scripts/bootstrap.sh`。脚本会检查工具、获取 Borealis、在缺失时由 `.env.example` 创建 `.env`、尝试构建 hacBrewPack 和补丁版 uam，并构建 `make app`。按需编辑忽略的 `.env`，设置 `O2N_KEYS`、传输方式 `O2N_VIA` 与相应 FTP 参数、包输出 `O2N_OUTPUT`。每次新 shell 在根目录运行 `source scripts/env.sh`。确认 `./scripts/build-shader-tools.sh --uam-only` 或 `make shader-tools` 成功后，再运行 `make app` 以启用画面上采样器。
4. 根据任务构建 `make gui` 或 `make game PROFILE=games/<folder>`。使用自有转储和密钥，把大文件、输出包和着色器工作目录放在仓库外，优先选 WSL2 的 Linux 文件系统。可用 `O2N_OUTPUT` 和 `O2N_WORK` 分别指定输出和 shader 工作位置。
5. Ubuntu 26.04.1 适合本地开发。正式 Linux x86-64 发布使用 Ubuntu 22.04 基线和 GitHub Actions。较新发行版仅做本地打包测试时，可向 `scripts/build-toolkit.py` 与 `scripts/build-appimage.sh` 传 `--allow-libs`。该选项跳过发布兼容检查，产物只用于本地验证。
6. Windows 从 UCRT64 shell 按 [构建文档](docs/building.md#windows-msys2-ucrt64) 编译桌面程序和宿主工具。打包时使用同一提交的 Switch 产物，先生成 toolkit，再生成并验证便携 ZIP。

## 6. 验证与 CI

| 检查 | 内容 | 本次交接状态 |
| --- | --- | --- |
| `make check-public`、`scripts/check-public-tree.sh` | 扫描公开树。hook 使用同一脚本 | WSL2 Ubuntu 检查 |
| `py -3 -I -B scripts/check-i18n.py` / `make check-i18n` | 检查翻译键、占位符及字面量查找 | 两套 UI 的双语资源通过。构建目录内的 Borealis 资源和项目 JSON 均与源文件一致 |
| `make check-cave` | 用 devkitA64 汇编并比对生成的补丁 INI | 找到 9 个 `.s`，因缺 `aarch64-none-elf-as` 受阻 |
| `external/xlate/o2n_xlate selftest` 或 `external/xlate/o2n_xlate.exe selftest` | 半精度 lane 折叠、全部 256 个 PLOP3 真值表及操作数约束 | Windows 翻译器在便携 ZIP 冒烟测试中通过 |
| `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` | 检查静态链接库是否全在许可证清单 | 待生成运行时链接 map |
| `scripts/test-appimage.sh <AppImage>` | 在隔离的临时 HOME/PATH 中解包和安装，检查工具、许可证、Python 依赖、selftest、DKSH 样例、uam ID 和动态库 | 待 AppImage 产物。窗口行为单独验证 |
| `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` | 在隔离目录检查安装、PE 导入、许可证、doctor 和工具 | 本地 ZIP 使用 Switch 占位产物通过，待用真实 NSO 和 NRO 验证 |
| `python3 -I tools/shaders/o2n_uamcheck.py <old-uam> <new-uam> <work-dir>` | 对比两版 uam 输出，找出被 `changes.json` 规则漏掉的着色器 | 待两版编译器及 GLSL 工作目录 |
| `python3 -I tools/engine/o2n_engine.py --repo . doctor` | 汇报当前 checkout 的工具、载荷和各步骤前置依赖 | Windows 便携 ZIP 的隔离安装检查通过 |
| `py -3 -I -B`、`bash -n`、`git diff --check` | 核对改动文件的字节格式、Python/JSON/YAML、Bash 语法及差异空白 | 最终工作树检查 |
| `boot_stop=selftest` / `boot_stop=map` | 在 Switch 1 上分别停在 CPU 合成自测之后或映射阶段结束，便于定位启动问题 | 待运行时、合规转储和实机 |
| `src/runtime/selftest.c`、`commit_boot.c`、`nvn_selftest.c`、`nvn_cstest.c` | 实机验证重写、映射与 SVC gate，lazy memory 故障恢复，NVN 及计算着色器。另有上采样与 YUV 自测 | 待实机 |
| `O2N_LANG`、`O2N_UI_SCRIPT`、`O2N_UI_SHOTS` | 启动桌面 UI、确认语言并截图退出 | 两个 Windows 程序在 `en-US` 和 `zh-Hans` 下均正常退出。在隔离目录通过界面保存 `zh-Hans`，重启时从 `desktop.ini` 和 `ui.ini` 恢复 |

发布工作流为 `.github/workflows/release.yml`，支持手动触发或推送 `v*` tag。`switch` job 在 devkitA64 容器内构建运行时与 NRO，并检查补丁版 uam 和许可证 map。`linux` job 生成 Linux x86-64 toolkit，`appimage` job 在 Ubuntu 22.04 构建并测试 AppImage，并在 Debian 12、Fedora 41 和 Arch 上补充冒烟测试。`windows` job 复用 `switch` 产物，在 Windows 的 UCRT64 环境中构建原生工具和 GUI，生成 toolkit 与便携 ZIP 后运行冒烟测试。tag 流程汇总两平台产物并创建草稿 Release。仍需在 GitHub Actions 上用真实 Switch 产物跑完整流程，并在实机验证运行时及 NRO。

## 7. 维护陷阱

- **补丁版 uam 与缓存。** 游戏 shader pack 和运行时画面上采样依赖项目补丁版 `o2n-uam`。`app/Makefile` 记录 `uam-kind`，stock 与补丁版切换时重编相应 shader 和 `nvn_upscale.o`。变更补丁后更新 `changes.json` 的末尾条目。该文件按源码 ID 和匹配规则判断缓存是否可复用。规则可匹配 GLSL 或旧模块的 constant data。空规则列表表示无着色器受影响，缺规则或未知编译器 ID 会触发全量重编。
- **游戏线程与内存。** `GAME_THREAD_OBJS` 使用 `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`，NVN、movie、vdec 按各自目标文件规则处理 FP/NEON。游戏线程避免 newlib/libnx 线程状态及阻塞锁，未实现操作返回对应类型错误并只记录一次。默认 `memory = lazy` 保留较大虚拟堆、按需提交内存并在符合条件时回收全零页。初始化或自测失败时回退 real heap，`memory = real` 则直接使用可用的真实堆。
- **FAT32 分卷和覆盖优先级。** 大 RomFS 文件放到 `<name>.o2n-parts/`，分片名为 `0`、`1` 等，每片 4,294,901,760 字节，末片可更短。shader pack 用 `shaders.pack` 和 `shaders.<n>.pack`，默认 3,584 MiB 分卷阈值。`shaders.fix.pack` 优先于主包，换包后遗留的旧补丁包可能覆盖新模块。
- **许可证和公开树。** 两个 UI 使用 MIT 的 `src/borealis_notify/` 替换 GPL-3.0 通知管理器。独立的 GPL-2.0 `hacBrewPack` 链接 Mbed TLS 2.16.12 并分发对应源码。发布基线为 glibc 2.35、`GLIBCXX_3.4.30`，`o2n-uam` 禁止链接 `jemalloc`。公开树拦截密钥、游戏数据/图标/日志、特定私有或生成目录、超过 4 MiB 的文件、本机用户路径及越界的游戏 `title_id`。规则见 `scripts/check-public-tree.sh` 和 [许可证文档](docs/licences.md)。
- **文档偏差。** `third_party/deko3d/README.md` 提及当前不存在的 `make check`/`check-build`。`fetch-pfd.sh` 头部把 bootstrap 写成调用者，实际由 GUI 构建和打包路径调用。以根 `Makefile`、实际脚本和发布工作流判断可执行入口。
- **WSL2 内存与跨盘性能。** 大型 shader 构建会同时占用内存和磁盘带宽。转储和工作目录优先放 WSL2 Linux 文件系统。遇到 OOM 时检查 WSL2 内存配额与并行度，可用 `O2N_SHADER_JOBS` 和 `O2N_SHADER_MEM_GIB` 调整，修改 WSL 设置后按需重启 WSL。
