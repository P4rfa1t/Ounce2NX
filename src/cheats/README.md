# O2N-Cheats

在装有 devkitA64、libnx 和 Switch 打包工具的 Linux 或 WSL2 环境中，
从仓库根目录构建。

```sh
source scripts/env.sh
make -C src/cheats       # build/O2N-Cheats.nro
make -C src/cheats ovl   # build/O2N-Cheats.ovl
```

把 NRO 放入 SD 卡的 `/switch/`，从 Homebrew Menu 打开。把 OVL 放入
`/switch/.overlays/`，从 Ultrahand 或 Tesla 打开。OVL 使用
`external/libtesla/include/tesla.hpp` 和 Tesla 的简体中文共享字体。
可通过 `LIBTESLA` 覆盖头文件目录所在的检出路径。

## 游戏配置

将定义放在 `/switch/ounce2nx/games/<游戏目录>/cheats.ini`。如果该文件
不存在，也会查找 `/switch/ounce2nx/cheats/<游戏目录>.ini`。游戏目录来自
`/switch/ounce2nx/games/`。启动时自动发现并按显示名排序，新增游戏只需
添加配置。请使用 UTF-8。空行和以 `#` 或 `;` 开头的行是注释。

```ini
game = 示例游戏

[speed]
name = 移动速度
levels = 关闭 / 2倍 / 4倍
level = 1
# 在这里添加已验证的 patch = 和 code = 行
level = 2
# 在这里添加 4 倍对应的补丁
```

每个条目使用唯一的节名。`levels` 第一项是关闭，后续 `level` 使用从 0
开始的编号。档位可以包含多行 Ounce2NX 原生 `patch` 和 `code`，也可以
只定义实时槽值。非关闭档位至少需要一种操作。可选的 `build_id` 接受
32 个或 64 个十六进制字符，分别表示 16 或 32 字节。16 字节形式会补零到
NSO 的 32 字节字段。启用存盘补丁时，工具检查最高可用数字版本的
`updates/<版本>/exefs/main`，也可回退到 `base/exefs/main` 或
`exefs/main`。

要在每次保存时安装共用启动补丁，可在第一个条目前填写 `patch` 行。
即使全部条目都选在默认档，也会保存这些补丁。「移除区块」会一并移除它们。

[Persona 3 Reload 示例](examples/cheats.ini)提供 v262144
的 11 项实时金手指。金钱倍率与扣钱保护可以同时使用，作用于脚本加钱和
原生钱包增减入口。

## game.ini 区块模式

选择存盘档位后，在 OVL 选择「保存区块」，或在 NRO 按 `+`。要移除区块，
在 OVL 选择「移除区块」，或在 NRO 按 `X` 后按 `+`。改动在下次启动
游戏时生效。基础 `game.ini` 必须存在。保存同时处理所有已有的
`updates/*/game.ini`。

工具仅改写 `# BEGIN O2N-CHEATS` 和 `# END O2N-CHEATS` 所围成的区块，
保留其余字节、文件开头的 BOM 和原有换行。保存会检查标记和补丁地址
冲突。遇到旧定义无法识别的区块时，可先显式移除，再保存新档位。
变更先写入同目录临时文件并刷新，再逐份替换。如后续替换失败，会尝试
回滚已替换的文件。SD 驱动拒绝覆盖时会暂存 `.o2n-cheats.bak`，下次读取
时可恢复因中断而缺失的目标文件。

## 实时模式

打开 OVL 后选择当前运行的游戏。如果 Atmosphère 的 `dmnt:cht` 已接管
该进程，插件会分批扫描其可写内存。找到匹配的控制块后，选择带槽位的
档位会立即写入，存盘档位可在独立的区块页面管理。游戏延迟挂载控制块时，
可选择「重新扫描控制块」触发扫描。

实时模式要求游戏或运行时发布并读取以下控制块。首次使用 Persona 3 Reload
示例时，先保存区块并重启游戏。启动补丁会按保存的档位填入 11 个槽位并发布
控制块。实时写入仅影响当前游戏进程，启动档位在区块页面单独保存。

| 偏移 | 字段 |
| --- | --- |
| 0 | 16 字节 `magic`。填写 8 到 15 个 ASCII 字母、数字、下划线或连字符，末尾补零 |
| 16 | 4 字节 ASCII `O2N1`，表示控制块版本 |
| 20 | 小端 `uint32_t` 槽数，范围为 1 到 64 |
| 24 | 小端 `uint32_t` 槽数组 |

控制块按 4 字节对齐，完整位于同一片可读写的进程映射中，每个游戏定义
使用唯一的魔数，一个进程只发布一个同魔数的控制块。实时条目在首个
`level` 之前声明从 0 开始的 `slot`，包括关闭在内的每个档位填写不同的
`slot_val`。写入值为无符号 32 位整数，接受十进制和 `0x` 十六进制。

## 主机测试

```sh
mkdir -p src/cheats/.build
gcc -std=c11 -Wall -Wextra -Werror src/cheats/test_cheats_ini.c \
    src/cheats/cheats_ini.c src/cheats/catalog.c src/cheats/storage.c \
    -o src/cheats/.build/test_cheats_ini
./src/cheats/.build/test_cheats_ini
```
