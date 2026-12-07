# Ounce2NX 开发约定

## 项目与目录

Ounce2NX 在 Switch 1 上原生执行用户自有 Switch 2 游戏转储中的 AArch64 代码。运行时适配 Cortex-A57 指令、SVC、IPC、内存、RomFS 和 NVN 图形接口。PC 端离线转换着色器、按需重编码视频，并为每个游戏打包独立 NSP。

| 目录 | 职责 |
| --- | --- |
| `src/game/` | 安装标题的 `main.c`，按 Program ID 查找游戏配置并调用 `o2n_boot` |
| `src/runtime/` | 加载、重写和启动游戏，适配系统服务、内存、图形、解码和诊断 |
| `src/common/` | 可移植 C 逻辑，含配置、设置模型、文件格式、补丁与内存管理 |
| `src/settings/` | Borealis 设置 NRO、桌面测试构建、Switch 服务适配层 |
| `src/gui/` | Borealis/SDL2 桌面应用，通过子进程调用 Python 后端 |
| `src/borealis_notify/` | 两个 UI 共用的 MIT 通知管理器替代实现 |
| `include/o2n/` | C 接口、ABI、数据结构、文件格式、配置和版本 |
| `app/` | devkitA64/libnx 运行时 Makefile |
| `config/` | NPDM 模板与用户设置示例 |
| `games/` | Game Profile、选项、补丁、Cave 汇编与自定义 GLSL |
| `scripts/` | 构建、打包、验证、许可证收集和 SD 卡传输 |
| `tools/shaders/` | NVN2 提取、C# 翻译器、补丁版 uam 与增量编译 |
| `tools/host/` | NUP 解包、着色器包与视频覆盖包 |
| `tools/engine/` | 桌面工作流后端和下载、载荷安装助手 |
| `third_party/` | 已纳入版本控制的第三方源码、补丁和许可证 |
| `docs/` | 构建、使用、Profile、GUI、FAQ 与许可证文档 |

## 环境与文本格式

- Switch 运行时、Settings NRO 和 Linux 发布使用 Linux x86-64 或 WSL2 Ubuntu。Windows 桌面应用、宿主工具和便携包使用原生 MSYS2 UCRT64。每次启动新 shell 后，从仓库根目录运行 `source scripts/env.sh`。
- 文本使用 UTF-8 无 BOM、LF、文件末尾换行和零尾随空白。默认缩进 4 空格，Markdown、JSON、YAML、TSV、TOML 用 2 空格，`Makefile` 用 Tab。Windows 的 `core.autocrlf=true` 可能使新文件或编辑器保存结果带 CRLF。以 `.gitattributes` 的 `eol=lf` 和 `.editorconfig` 为准，并检查实际文件字节。
- 初始化时运行 `git config core.hooksPath .githooks`，让 `.githooks/pre-commit` 执行公开树检查。
- 将大体积转储、输出包和重型中间产物放在仓库外。用 `O2N_OUTPUT` 指定包的输出目录，用 `O2N_WORK` 指定着色器工作目录。固定写入 `build/`、`app/build/` 或 `external/` 的构建可放在独立工作副本运行。WSL2 下优先把大文件和工作目录放在 Linux 文件系统，减少跨盘 I/O。

## 构建与验证

| 命令 | 用途 |
| --- | --- |
| `./scripts/bootstrap.sh` | 首次初始化。检查工具、准备 `.env`、获取依赖、启用 hook 并构建应用 |
| `source scripts/env.sh` | 在当前 shell 加载本地配置和工具链路径 |
| `./scripts/build-shader-tools.sh --uam-only` | 只构建补丁版 `o2n-uam` |
| `make shader-tools` | 构建补丁版 uam、翻译器和提取器 Python 环境 |
| `make` / `make app` | 构建 `build/o2n-game.nso`、模板 NPDM 和 `build/Ounce2NX.nro` |
| `make gui` | 构建 `build/gui/ounce2nx-gui` |
| `make game PROFILE=games/<folder>` | 使用对应 Profile 打包 NSP |
| `make clean` | 清理本地构建产物 |

Windows 在 UCRT64 shell 中运行下列命令。依赖和完整流程见 [构建文档](docs/building.md#windows-msys2-ucrt64)。

| 命令 | 用途 |
| --- | --- |
| `O2N_GUI_SYSTEM_SDL2=OFF ./scripts/build-gui.sh` | 构建使用内置 SDL2 的 `build/gui/ounce2nx-gui.exe` |
| `./scripts/build-settings.sh desktop` | 构建 `build/settings-desktop/Ounce2NX.exe` |
| `./scripts/build-switch-tools.sh` | 构建 Windows 版 `npdmtool.exe` 和 `nacptool.exe` |
| `./scripts/build-hacbrewpack.sh` | 构建 Windows 版 `hacbrewpack.exe` |
| `O2N_XLATE_SELF_CONTAINED=1 ./scripts/build-shader-tools.sh` | 构建 Windows 着色器工具并为翻译器捆绑 .NET |
| `python3 -I scripts/build-toolkit.py --out dist` | 将宿主工具与同版本 Switch NSO、NRO 打包为 toolkit |
| `python3 -I scripts/build-windows-bundle.py --toolkit dist --out out` | 组装含 Python 和 toolkit 的便携 ZIP |
| `python3 -I scripts/test-windows-bundle.py out/Ounce2NX-windows-x86_64.zip` | 在隔离目录中检查安装、依赖和工具 |
| `python3 -I scripts/build-toolkit.py --check build/gui build/settings-desktop` | 通过 `scripts/o2n_pe.py` 检查 Windows PE 导入及 DLL 依赖 |

先运行 `./scripts/build-shader-tools.sh --uam-only` 或 `make shader-tools`，再运行 `make app`。用 stock uam 构建的运行时会禁用画面上采样器。`uam-kind` 记录编译器类型并触发相关对象重建。

| 改动范围 | 必跑验证 |
| --- | --- |
| 所有改动，含文档 | `make check-public` |
| UI 翻译或查找调用 | `make check-i18n`，或在 Windows 运行 `py -3 -I -B scripts/check-i18n.py` |
| Profile Cave 汇编或生成文件 | `make check-cave` |
| 翻译器或其依赖 | `external/xlate/o2n_xlate selftest` 或 `dotnet external/xlate/o2n_xlate.dll selftest` |
| 运行时链接输入或静态库 | 构建后运行 `python3 -I scripts/collect-licenses.py --check-runtime-map app/build/game/o2n-game.map` |
| Python 或 Bash | Python 用 `python3 -I -B` 和 `ast.parse` 检查改动文件，Bash 对改动脚本逐个运行 `bash -n` |
| 桌面发布、载荷或打包流程 | 构建后在对应平台运行 `scripts/test-appimage.sh <AppImage>` 或 `python3 -I scripts/test-windows-bundle.py <Windows ZIP>` |

缺少工具链或实机时，在交付中记录受阻的命令、原因和已运行的检查。

## 工程红线

- **公开树。** 禁止提交密钥、游戏代码或数据、游戏图标、日志、`.env`、`private/`、`data/`、`external/`、`games/*/local.ini`、`games/*/copied.json`、超过 4 MiB 的文件和本机用户路径。游戏 `title_id` 仅可出现在 `games/` 和未改动的 `third_party/` 上游文件中。按 `scripts/check-public-tree.sh` 核对拦截范围。`src/runtime/` 和 `src/game/` 禁止硬编码 `title_id`、固定游戏地址及单游戏参数。
- **游戏线程。** `GAME_THREAD_OBJS` 及 NVN、movie、vdec 游戏线程路径禁止依赖 newlib 或 libnx 的线程状态及阻塞锁。按 `app/Makefile` 保留 `GAME_THREAD_OBJS` 的 `-mgeneral-regs-only -fno-tree-loop-distribute-patterns`。NVN 和媒体的 FP/NEON 路径保留各自的目标文件 flags。未实现操作返回对应类型的错误，每类操作仅记录一次日志。
- **许可证。** Settings 和 GUI 保留 `src/borealis_notify/` 的 MIT 实现，排除 Borealis 上游 GPL-3.0 通知管理器。GPL-2.0 的 `hacBrewPack` 作为独立工具使用 Mbed TLS 2.16.12。新增或变更静态链接库时，同步 `scripts/collect-licenses.py` 的清单和 `third_party/licenses/` 的许可证覆盖。
- **国际化。** 同步两套 UI 资源中 `en-US` 和 `zh-Hans` JSON 的键与格式占位符。翻译查找和格式化留在 C++ UI 层，`src/common/` 保持可移植 C，避免引入 Borealis 或 C++ 国际化依赖。桌面 `zh-Hans` 模式优先回退到系统简体中文字体，再尝试其他 CJK 字体和 Borealis 字体。Switch 的 `zh-Hans` 模式优先使用系统简体中文及扩展字体。
- **着色器。** 修改 `tools/shaders/uam/o2n-uam.patch` 时，同步 `tools/shaders/uam/changes.json` 的末尾条目及影响规则。用 `o2n_uamcheck.py` 比较新旧编译器输出。运行时优先读取 `shaders.fix.pack`，更新主包时核对旧补丁包是否已清理。
- **Game Profile 与 Cave。** 按 `docs/profile.md` 将键写入 `profile.ini`、`patches/*.ini` 或忽略的 `local.ini`。多版本差异放在 `versions/<version>/`。修改 `asm/*.s` 后运行 `python3 -I scripts/o2n_cave.py <source.s>` 重新生成配套 INI，再运行 `make check-cave`。
- **发布。** Linux x86-64 发布基线为 Ubuntu 22.04，符号上限为 glibc 2.35 和 `GLIBCXX_3.4.30`。`o2n-uam` 禁止链接 `jemalloc`。较新发行版上的本地打包测试可用 `--allow-libs`。

## 代码与 Git 协作

- C 使用 GNU11（运行时）或 C11（Settings），沿用函数 `o2n_`、类型 `O2n`、宏 `O2N_` 和头文件 `#pragma once`。C++17 沿用 `o2n::gui`、`o2n::ui`、`o2n::desk`。Switch 运行时的 C++ 对象保留 `-fno-rtti -fno-exceptions`。Python CLI 用 `python3 -I`。C# 翻译器使用 `net10.0`，启用 `AllowUnsafeBlocks`，禁用 nullable 分析。
- 旧文档与构建行为冲突时，以根 `Makefile`、`scripts/` 和 `.github/workflows/release.yml` 为准。`third_party/deko3d/README.md` 提到的 `make check` 和 `check-build` 是当前树中已不存在的目标。
- 禁止自动 `git commit` 或 push。提交前运行 `make check-public`。提交主题沿用项目的英文祈使句风格。
