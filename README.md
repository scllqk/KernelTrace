# KernelTrace

KernelTrace 是一套面向 Android ARM64 的指令级跟踪与分析工具，支持从应用冷启动开始记录原生函数的执行过程，能在**多线程**日志中单独查看某一次调用

[内核模块][release] 基于 KernelPatch 实现单步跟踪，[ktrace][release] 在设备端将记录写入 `.ktr`，Cortex 在电脑上提供[命令行][release]和[图形界面][release]，支持将分析结果保存为 `.atr` 并复用索引

## 内核 Trace 性能与稳定性

**单次实测平均每分钟约 1.78 亿条指令，采集端报告零丢失**

本次共记录 537,337,730 条指令，生成 23.81 GiB 日志，总耗时 181.01 秒。平均速度按全程耗时计算，包含冷启动和等待操作的时间

内核默认启用背压机制，配合用户态异步写盘，在磁盘写入速度波动时保持采集稳定。采集结束后可分别核对指令与快照丢失数、Q/V 寄存器覆盖情况和停止原因

![KernelTrace 实测吞吐量与采集耗时](docs/images/trace-speed.png)

## 下载与安装（v0.1.7）

最新发布：[KernelTrace v0.1.7](https://github.com/scllqk/KernelTrace/releases/latest)

| Release 附件 | 平台 / 用途 |
| --- | --- |
| `ktrace.kpm` | Android ARM64 · KernelPatch 内核采集模块 |
| `ktrace` | Android ARM64 · 设备端采集 CLI（生成 `.ktr`） |
| `cortex-cli-mac-arm64` | macOS Apple Silicon · Cortex 离线分析 CLI（可重命名为 `cortex`） |
| `cortex-gui-mac-arm64` | macOS Apple Silicon · Cortex 可视化分析 GUI |
| `cortex-cli-win-x64.exe` | Windows x64 · Cortex 离线分析 CLI |
| `cortex-gui-win-x64.exe` | Windows x64 · Cortex 可视化分析 GUI（需系统已安装 WebView2 运行时） |
| `sha256sums.txt` | 以上附件的 SHA-256 校验和 |

**配套要求**：`ktrace.kpm` 与 `ktrace` 必须使用同一版本（本页命令以 v0.1.7 为准）；分析 0.1.7 生成的分片、gzip `.ktr.gz` 或使用新增过滤/停止原因时，请使用同版本 Cortex。macOS 附件为 ad-hoc 签名且未经 Apple 公证，如被 Gatekeeper 拦截可执行 `xattr -d com.apple.quarantine <文件>`。Windows 附件为未签名的独立 `.exe`，可能触发 SmartScreen 提示；GUI 需系统已安装 WebView2 运行时。Windows 版本由 GitHub Actions 的 `windows-latest` 构建，CLI 已做 `--help` 与 `--api 1 schema` 启动冒烟测试。

设备端加载与检查（需要已安装 KernelPatch；`kpatch` 路径按实际环境调整）：

```sh
adb push ktrace ktrace.kpm /data/local/tmp/
adb shell su -c 'chmod 755 /data/local/tmp/ktrace'
adb shell su -c '/data/adb/modules/KPatch-Next/bin/kpatch kpm load /data/local/tmp/ktrace.kpm'
adb shell su -c '/data/local/tmp/ktrace status'
```

Cortex 附件可直接运行，例如 macOS `./cortex-cli-mac-arm64 info demo.ktr`，或 Windows `cortex-cli-win-x64.exe info demo.ktr`（下文示例中的 `cortex` 即对应 CLI 附件）。

## ktrace · 设备端采集

- **启动时机**　支持按 PID 跟踪已运行的进程，也能按包名或 UID 等待动态库加载，捕获 `JNI_OnLoad` 等启动早期调用
- **采集范围**　支持按函数入口、模块或地址范围跟踪，可选择是否跟进子函数
- **多线程与多次调用**　同一次采集可记录多个线程和多次入口调用，支持按调用次数、指令步数或时长结束
- **执行现场**　记录 ARM64 指令、通用寄存器和 Q/V 向量寄存器变化，支持符号采集、内存快照和自定义快照规则
- **多入口、分片与压缩（0.1.7）**　可同时追踪多个入口（符号/偏移/绝对地址，多线程并发）；支持按大小流式分片输出 `.ktr`，以及 gzip 压缩输出 `.ktr.gz`；Cortex 透明读取 `.gz`
- **内存 ELF / JIT（0.1.7）**　`--mem-elf` 解析匿名映射或 memfd 中的 ELF；`--entry-va` 可在无模块名的可执行 VMA 中自动回退追踪 JIT/匿名代码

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
- `--watch <va>:<len>[:r|w|rw]`：真实 ARM64 硬件 watchpoint（`len` 1/2/4/8，默认写；需要内核 `watchpoint_handler` 可 hook，当前设备支持 4 个 WRP、最多 4 条规则）；`--watch-dump 0` 可关闭命中自动 dump。0.1.5 仅支持 PID 独立 watch 模式。
- 快照 `ptr_expr` 现支持多级解引用：`[expr]` 读取 64 位指针，`u32[expr]` 读取 32 位，`[[x0+0x10]+0x8]` 等链式表达式最多 3 层；`--dump` 与 `--snap-fn` 共用该语法。
- `status` / `stopped` 输出新增 `watch_hits`、`cond_hits`、`bp_hits`；PID 模式 `status` 的 `base` 现在显示真实模块基址。
- `--entry-sym` 在 PID 模式下也支持 APK 内映射的 `.so`（如酷安 `libauth.so!JNI_OnLoad`）。

### 0.1.6 补齐触发/断点边界

```sh
# 0.1.6: watchpoint 可与正常入口追踪组合（once/count/no-follow/module/deferred 均可）
./ktrace trace 15224 compwatch --entry-sym work --count 2 \
  --watch 0x564f572be8:8:w --watch-dump 16 --out compwatch.ktr

# 0.1.6: 不指定入口的硬件执行断点模式（使用可用 BRP 槽，本机 3 个）
./ktrace trace 15224 compwatch --bp 0x1894:dump --bp 0x18a0:dump \
  --dump 'x0:64' --duration 1 --out bp.ktr
./ktrace trace 15224 compwatch --bp 0x1894:stop --out bp_stop.ktr

# 0.1.6: 条件命中直接停止（无需 --dump；也可与 --no-snap 并用）
./ktrace trace 15281 condtest --entry-sym work --once \
  --cond 'x0 == 0x1234' --cond-stop --no-snap --out condstop.ktr

# 0.1.6: 指定 Activity 启动 + 重试
./ktrace trace --pkg com.coolapk.market libauth.so --entry-sym JNI_OnLoad \
  --launch --launch-activity com.coolapk.market/.view.main.MainActivity \
  --launch-retries 3 --once --out launch.ktr
```

- `--watch` 与入口追踪组合时：watchpoint 命中会在原 PC 追加一条 FULL_REGS 记录并 dump（主指令流继续单步，不改变返回/外调跳过状态）；`--once/--count/--no-follow/--module/--uid/--pkg` 均可用。独立 watch 模式（不写 `--entry/--entry-sym`）仍保持 PID-only。`--watch` 最多 4 条规则，`--watch-dump 0` 可关闭自动 dump。
- 不指定入口而只给 `--bp/--bp-va`（PID 模式）为**硬件断点模式**：直接占用 BRP 槽，不逐指令记录；`--bp` 相对模块 `so_name`，`--bp-va` 绝对地址；每个命中记录 FULL_REGS 并按 `:dump`/`:stop` 执行动作，支持最多 3 条硬件规则。此模式不能和 `--entry/--entry-sym/--once/--count/--no-follow/--module/--uid/--pkg` 同用；`--cond` + `--dump`/`--cond-stop` 可用于断点命中时的附加判断。
- `--cond-stop`：条件命中时以 `reason=condition` 停止；`--cond` 现在可只配 `--cond-stop`（不需要 `--dump`），且 `--no-snap` + `--cond-stop` 可用（仅做寄存器/内存条件判断，不产生快照）。`--cond-max` 限制条件命中次数（0 不限）。
- `--launch-activity <pkg/.Activity>`：用 `am start -n` 启动指定 Activity；不传则仍用 monkey LAUNCHER；`--launch-retries <1..10>` 控制启动失败重试（默认 1）。
- `status` 输出新增硬件槽位 `brp_slots` / `wrp_slots`；watch 规则数超过 WRP 槽位、或独立断点规则数超过 BRP 槽位时，CLI/内核在启动前/校验时直接报错（CLI 预检查提示 `hardware ... slots`），不再静默空跟踪。
- ABI 升至 `2.8`；0.1.6 新增 `--cond-stop` 停止原因 `condition` 与硬件槽位状态字段。

### 0.1.7 多入口、分片、内存 ELF 与 Cortex 增强

```sh
# 同时追踪两个入口函数（任一入口命中都会启动一次调用追踪，可多线程并发）
./ktrace trace 18368 multientry --entry-sym workA --entry-extra-sym workB \
  --count 2 --out multi.ktr

# 绝对地址或模块内偏移作为第二入口
./ktrace trace 18368 libdemo.so --entry-sym hot --entry-extra 0x1a20 --out multi.ktr

# 已映射但无模块名的 JIT/匿名代码：用绝对入口自动定位所属 VMA
./ktrace trace 18368 jitmod --entry-va 0x620639491c --once --out jit.ktr

# 内存中 ELF（匿名 mmap / memfd 加载）：从内存解析符号和 PT_LOAD 范围
./ktrace trace 18439 memelf --mem-elf 0x73389dd000 --entry-sym mem_work \
  --count 3 --out memelf.ktr

# 流式分片：每片到达约 N MB 后滚动为独立完整 .ktr（后续片名为 <out>.p0002.ktr ...）
./ktrace trace 18368 multientry --entry-sym workA --count 1500 \
  --shard-mb 1 --out mshard.ktr

# gzip 压缩（可与分片同用；每个分片各自压缩）
./ktrace trace 18368 multientry --entry-sym workA --count 1500 \
  --gzip --gzip-level 6 --shard-mb 1 --out mshard.ktr.gz
cortex info mshard.ktr.gz
cortex decode mshard.ktr.gz --pc 0x191c-0x1928

# Cortex decode 高级过滤与快照 ASCII
cortex decode demo.ktr --pc 0x191c-0x1928
cortex decode demo.ktr --reg x0 --equals 0xe07
cortex decode demo.ktr --mem write --min-depth 1 --max-depth 3
```

- 多入口：`--entry-extra <hex_off>`（相对模块基址）、`--entry-extra-va <hex_va>`、`--entry-extra-sym <sym>`（按 `so_name` 解析）；最多同时 `1 + 额外` 个入口，当前设备 3 个 BRP 槽中保留 1 个用于追踪、最多 2 个入口；仅 PID 模式，不能与 `--once/--no-follow/--module/--uid/--pkg` 同用；多入口模式会禁用原子指令外跳快捷路径。入口清空后由下一次单步或调度在其他 CPU 重新装载；互斥状态由硬件 BRP 槽位检测，多线程可同时追踪不同入口。
- 分片：`--shard-mb <1..1024>`；记录按整条记录/落盘块边界滚动，第一片沿用 `--out` 路径，后续为 `<基名>.p0002.<扩展名>`；每片均有完整 header/trailer，非末片停止原因为 `shard`（Cortex `info` 显示 `stop: shard`，完整性为 `Complete`）。`stopped` 末尾追加 `shards=<片数>`；`--buf-mb` 越小分片越贴近阈值。
- 压缩：`--gzip`（别名 `--compress`）在落盘完成后用 zlib 以流式 256KB 缓冲压缩为 gzip 文件，`--gzip-level <1..9>` 默认 6；与 `--shard-mb` 同用时每个分片各自压缩（如 `mshard.ktr.gz`、`mshard.ktr.p0002.gz`）。单文件时摘要追加 `gzip=<压缩后字节>`；步数/速率仍按未压缩 `.ktr` 语义。Cortex CLI/API/GUI 用 gzip magic 透明识别 `.gz`，自动解压到临时 `.ktr` 后分析（原路径保留显示；`.atr` 缓存会去掉 `.gz` 再换 `.atr` 后缀）。
- 内存 ELF/JIT：PID 模式 `--entry-va` 在 `so_name` 不是映射文件时会按入口所在 VMA 自动建范围（匿名可执行/JIT 代码可直接追踪）；入口地址必须位于目标进程可执行映射，`--entry-va 0` 或未映射地址会在启动前直接报错，不会进入等待。`--mem-elf <hex_va>` 指定内存中 ELF header 的虚拟地址，配合 `--entry-sym <sym>` 从 `/proc/<pid>/mem` 解析符号（支持 mapped section symtab 或 PT_DYNAMIC + DT_HASH/DT_GNU_HASH，范围取 PT_LOAD 可执行段）。`--mem-elf` 仅 PID 模式，不能与 `--entry/--module/--once/--no-follow/--uid/--pkg/--entry-extra*` 同用；`--mem-elf` 输出的 `module_base` 为该 ELF header 地址，快照/解码可用。
- Cortex 上游：`breakpoint`/`condition`/`shard` 停止原因在 `cortex info` / 完整性判定中视为完整采集；`cortex decode` 新增过滤 `--pc <start[-end]>`（绝对 PC 或模块内偏移均可匹配）、`--reg <x0..x30|sp|lr|fp|nzcv> --equals <num>`、`--mem read|write|snapshot`、`--min-depth/--max-depth <N>`；快照/内存值以 little-endian 打印可打印 ASCII 预览（CLI 文本与 GUI StepAccesses 同步），GUI MetaModal 识别新停止原因。
- ABI 升至 `2.9`，新增 `alt_entry_count/alt_entry_pc[]` 与 `KTRACE_STOP_SHARD`。改 Cortex 后需同时重建 CLI 与 GUI：`npm --prefix cortex/gui run release`（构建 workspace，包含 `cortex` CLI 与 `cortex-gui`）。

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

[release]: https://github.com/scllqk/KernelTrace/releases/latest
