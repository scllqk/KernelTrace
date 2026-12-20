# KernelTrace

KernelTrace 是一套面向 Android ARM64 的指令级跟踪与分析工具，支持从应用冷启动开始记录原生函数的执行过程，能在**多线程**日志中单独查看某一次调用

[内核模块][release] 基于 KernelPatch 实现单步跟踪，[ktrace][release] 在设备端将记录写入 `.ktr`，Cortex 在电脑上提供[命令行][release]和[图形界面][release]，支持将分析结果保存为 `.atr` 并复用索引

## 内核 Trace 性能与稳定性

**单次实测平均每分钟约 1.78 亿条指令，采集端报告零丢失**

本次共记录 537,337,730 条指令，生成 23.81 GiB 日志，总耗时 181.01 秒。平均速度按全程耗时计算，包含冷启动和等待操作的时间

内核默认启用背压机制，配合用户态异步写盘，在磁盘写入速度波动时保持采集稳定。采集结束后可分别核对指令与快照丢失数、Q/V 寄存器覆盖情况和停止原因

![KernelTrace 实测吞吐量与采集耗时](docs/images/trace-speed.png)

## ktrace · 设备端采集

- **启动时机**　支持按 PID 跟踪已运行的进程，也能按包名或 UID 等待动态库加载，捕获 `JNI_OnLoad` 等启动早期调用
- **采集范围**　支持按函数入口、模块或地址范围跟踪，可选择是否跟进子函数
- **多线程与多次调用**　同一次采集可记录多个线程和多次入口调用，支持按调用次数、指令步数或时长结束
- **执行现场**　记录 ARM64 指令、通用寄存器和 Q/V 向量寄存器变化，支持符号采集、内存快照和自定义快照规则

加载 [`ktrace.kpm`][release] 后，可按 PID 采集下一次调用，也可用 `--launch` 强制停止并重新启动测试应用。下方偏移仅作示例

```sh
./ktrace trace 1234 libdemo.so --entry 0x1200 --once --out demo.ktr
./ktrace trace --pkg com.example.demo libdemo.so --entry 0x2400 --once --launch --out startup.ktr

# 0.1.4: 直接按 ELF/APK 符号表定位函数入口
./ktrace trace 1234 libdemo.so --entry-sym JNI_OnLoad --once --out demo.ktr
./ktrace trace --pkg com.example.demo libdemo.so --entry-sym JNI_OnLoad --once --launch --out startup.ktr

# 0.1.4: 快照指针支持偏移，长度支持 C 字符串自动扫描
./ktrace trace 1234 libdemo.so --entry-sym hot --once \
  --snap-fn 'libc.so!memcpy:exit:x0-0x10:str:64' --out snap.ktr
```

`--entry-sym <sym>` 也可写成 `--entry-sym <lib.so!sym>`；`--uid` 延迟挂载会自动在 `/data/local/tmp`、系统/APEX 常见库目录中查找同名 ELF（仍可显式 `--so-path`）。`--module` 需要配合 `--entry` 或 `--entry-sym`。

### 0.1.5 触发、快照与 watchpoint

```sh
# 任意 PC 断点：默认命中即停，:dump 先按 --dump 抓内存再继续，:stop 只停
./ktrace trace 1234 libdemo.so --entry-sym hot --once \
  --bp 0x1b48:stop --out bp.ktr

# 条件触发：多条 --cond 为 AND；命中时执行 --dump；--cond-max 限制命中次数
./ktrace trace 1234 condtest --entry-sym work --once \
  --cond 'x0 == 0x1234' --cond 'mem64[x1+0x20] == 0x1234' \
  --dump 'x1:str:64' --out cond.ktr

# 硬件 watchpoint：对绝对地址连续写/读追踪；命中自动 dump 该地址处 64 字节
./ktrace trace 1234 any --watch 0x62e4b96bd0:8:w --watch-dump 64 \
  --duration 5 --out watch.ktr
```

- `--cond <lhs><op><rhs>`：`lhs` 支持 `x0..x30`、`sp`、`lr`、`pc`、`mem32[reg+off]`、`mem64[reg+off]`、`mem32[abs]`；`op` 为 `== != < <= > >=`；重复即 AND；`--cond-max 0` 表示不限。
- `--dump <ptr_expr>:<len|str>[:max]`：用于条件命中、断点 dump、watchpoint 的附加 dump；字面量长度如 `64`、字符串扫描 `str`；`--dump 'x1:64'`、`--dump 'x1:str:128'`。
- `--bp <hex_off>[:dump|stop|dump+stop]` 相对模块基址；`--bp-va <hex_va>[:...]` 绝对地址；默认 `stop`；停止原因 `breakpoint`。
- `--watch <va>:<len>[:r|w|rw]`：真实 ARM64 硬件 watchpoint（`len` 1/2/4/8，默认写；需要内核 `watchpoint_handler` 可 hook，当前设备支持 4 个 WRP、最多 4 条规则），仅支持 PID 模式且不能与 `--entry/--module/--once/--count/--no-follow` 同用；`--watch-dump 0` 可关闭命中自动 dump。
- 快照 `ptr_expr` 现支持多级解引用：`[expr]` 读取 64 位指针，`u32[expr]` 读取 32 位，`[[x0+0x10]+0x8]` 等链式表达式最多 3 层；`--dump` 与 `--snap-fn` 共用该语法。
- `status` / `stopped` 输出新增 `watch_hits`、`cond_hits`、`bp_hits`；PID 模式 `status` 的 `base` 现在显示真实模块基址。
- `--entry-sym` 在 PID 模式下也支持 APK 内映射的 `.so`（如酷安 `libauth.so!JNI_OnLoad`）。

## Cortex CLI · 离线分析

[`cortex-cli`][release] 的可执行文件名为 `cortex`，支持直接查看日志，也支持通过 JSON API 和批量查询接入分析脚本

| 功能 | 支持的分析 | 命令 |
| --- | --- | --- |
| 指令与调用 | 按线程、入口调用或步号筛选指令，查看调用树、函数参数和返回值 | `decode` · `calls` |
| 控制流与热点 | 还原动态控制流图，分析循环与控制依赖，统计函数自身和含子调用的总步数 | `cfg` · `stats` |
| 内存与字符串 | 还原指定步号的内存内容，查看动态字符串的变化过程与生命周期 | `memory` · `strings` |
| 搜索与引用 | 跨线程搜索数值和立即数，查询内存区间读写历史、寄存器的定义与使用位置 | `search` · `references` |
| 数据依赖 | 正向追踪数据去向，反向追溯数据来源，支持依赖分组、中断诊断和动态切片导出 | `taint` |
| 日志对比 | 定位两次执行首次分歧的步号，对比函数统计 | `diff` |
| 大文件分析 | 检查采集完整性，保存索引，在同一会话内复用已加载的日志 | `check` · `index` · `batch` |

```sh
cortex info demo.ktr
cortex --api 1 index demo.ktr --out demo.atr
cortex --api 1 calls demo.atr --sort-by total_steps --page-size 10
```

## Cortex GUI · 可视化分析

选择线程和调用后，指令、寄存器与内存视图同步定位到同一步。支持调用图、控制流图、时间线、火焰图、污点分析 和 Trace Diff

![Cortex 的指令视图、寄存器变化和多线程时间线](docs/images/trace-view.png)

[release]: https://github.com/SoyBeanMilkx/KernelTrace/releases/latest
