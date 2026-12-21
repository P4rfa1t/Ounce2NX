# Ounce2NX 优化待办

适用于 `v0.1.6.3-r2`。勾选表示代码已合入。发布和实机状态见[开发交接](handoff.md#v0163-r2-status)。

## 已实现

- [x] `cardlog.h` 支持顺序日志布局和固定偏移布局。SD 交换批量刷写脏槽，同页需求读合并并优先于预取。配置层仅接受 `memory_pack_card_read = blob` 和 `memory_pack_card_readahead = 0`。
- [x] `logflush.h` 按写入与同步间隔批量处理日志，有条件时使用专用 SD 会话。
- [x] `packpolicy.h` 依据近期快速回载率和 SD 读耗时调整低内存压缩。火纹和 P3R 默认设置 `memory_pack_burst = auto` 和 `gpu_cold = on`。
- [x] `dksh_edit` 在加载 Maxwell 着色器时识别潜在 image/global 写入，消除只读 SSBO 和无写入的无附件绘制触发的多余 `img_barrier`。实际写入保留回写。
- [x] 合并符合条件的 2D 纹理复制，在同步和缓存条件满足时复用 `copy_barrier`。NVN 提前提交队列信号，并复用已完成或已获取的跨队列同步。
- [x] 缩短 CPU Replay 绘制热路径，减少冗余绑定、UBO 和映射查找，并缩短 CAS 与 tick 转译 stub。
- [x] 火纹优化 Queue 2 的异步计算，包括 IBL、遮挡掩码、立方图重照明和曝光直方图。更新 `@spcf:ultra`、`@ibl:full`、`@ibl:fast`、`@gbuf:fast` 和 `@ao:off`。
- [x] P3R 更新 `@sfilter:fast`、`@reflect:lite`、`@gbuffer:fast` 和 `@contact:off`。262144 增加可选 `dshadow:64`，并加强 40 字节渲染列表扩容检查。
- [x] 标签 CI 加入 Linux Python 和严格 C11 回归测试，Windows 打包任务运行 Python 回归。`v0.1.6.3-r2` 已打标签。对应 Linux 主机回归、Switch 构建、Linux toolkit 和 AppImage 已通过。

## 发布与实机验收

- [ ] Windows 的着色器归档对照与 junction 测试通过后，复核 Windows 便携包并确认发布状态。当前发布任务因 Windows 测试失败跳过。[标签 CI](https://github.com/P4rfa1t/Ounce2NX/actions/runs/50826794492)
- [ ] 火纹同路线比较绘制和 Queue 2 耗时。核对等待队列对、`img_barrier`、`copy_barrier`、GPU 时间和长帧，并检查洞穴局部照明、角色材质、环境光和曝光。
- [ ] 复测 NVN 跨队列等待、间接绘制、复制后读取和无附件 image store。核对启动自检和捕获结果。
- [ ] 比较两种 SD 布局在相同 RomFS 负载下的排队与回载延迟。覆盖脏批次退出、快速回载、`auto` 的平稳与抑制状态、低内存应急路径、HOME 退出与看门狗日志。
- [ ] P3R 262144 同路线复测大额分配与 40 字节渲染列表，记录物理余量、冷 GPU backing 回载、白色占位和原崩溃点。单独对比投影阴影、反射和 G-buffer 的画面与耗时。
- [ ] 同设备、同存档、同路线、同频率和画质记录 P95/P99、长帧与最低内存余量。逐 Draw 计时后关闭诊断复测，并保留画面和声音对照。

## 后续性能调查

- [ ] 复测映射缓存未命中、局部解除映射和地址复用。比较顺序读预取的有效命中率，以及回收批次在整帧内的累计暂停。
- [ ] 复测硬件看门狗的事件编号、触发时刻和丢样计数。区分系统暂停恢复、线程饥饿、资源等待和真正的 GPU 阻塞。
- [ ] 用同设备同曲目外录比较火纹音频暂存和直接播放路径，核对回退原因与混音后电平。
- [ ] 用同机原生 deko3d 与 NVN 基准分测 CPU 回放、GPU 工作和帧率，并校准跨帧 GPU 时间归属。P3R 继续评估渲染目标复用与单 Mip 纹理离线缩小。

保留 16 MiB 缺页预留、48 MiB 启动器堆和 24 MiB 系统预留。替换着色器由本地 `prepare_shaders.py` 生成。更新主包时检查 SD 卡上的旧 `shaders.fix.pack`，以免它覆盖新模块。
