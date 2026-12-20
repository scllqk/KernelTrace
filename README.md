# KernelTrace

面向 Android ARM64 的指令级动态追踪与分析工具：KernelPatch 内核模块以硬件单步采集指令、通用寄存器、Q/V 向量寄存器和内存快照，设备端 `ktrace` 将记录写入 `.ktr`，桌面端 **Cortex** 提供离线 CLI、JSON API 与图形界面分析。

**当前版本：v0.1.7（ABI 2.9）** · [下载最新版](https://github.com/scllqk/KernelTrace/releases/latest) · [完整更新日志](CHANGELOG.md)

## 亮点

- **无需 BTF**：运行时探测内核 `task_struct` 与 FPSIMD 保存态偏移，适配无 BTF 的 4.19 内核。
- **多线程、多次调用、多入口**：同一次采集可跟踪多个线程和多个入口（符号/偏移/绝对地址），支持并发入口追踪。
- **冷启动就绪**：按 PID、包名或 UID 等待目标动态库加载，配合 `--launch` 捕获 `JNI_OnLoad` 等启动早期调用。
- **真实硬件触发**：支持硬件执行断点、条件触发（寄存器/内存表达式）、硬件读/写/读写 watchpoint，以及链式指针解引用快照。
- **大文件友好**：支持按大小流式分片（`--shard-mb`）和 gzip 压缩（`--gzip`），Cortex 透明读取 `.gz` 并支持 `.atr` 索引复用。
- **内存 ELF / JIT**：可从 `/proc/<pid>/mem` 解析内存中 ELF（含匿名 `mmap`/memfd）的符号与 PT_LOAD 范围；无模块名时可追踪 JIT/匿名可执行 VMA。
- **分析能力完整**：调用树、控制流图、内存与字符串、寄存器定义/使用、前后向污点、Trace Diff、搜索、批量 JSON API 和 GUI 可视化。

## 下载与安装（v0.1.7）

| Release 附件 | 平台 / 用途 |
| --- | --- |
| `ktrace.kpm` | Android ARM64 · KernelPatch 内核采集模块 |
| `ktrace` | Android ARM64 · 设备端采集 CLI，生成 `.ktr` |
| `cortex-cli-mac-arm64` | macOS Apple Silicon · Cortex 离线分析 CLI（可重命名为 `cortex`） |
| `cortex-gui-mac-arm64` | macOS Apple Silicon · Cortex 可视化分析 GUI |
| `cortex-cli-win-x64.exe` | Windows x64 · Cortex 离线分析 CLI |
| `cortex-gui-win-x64.exe` | Windows x64 · Cortex 可视化分析 GUI（需系统已安装 WebView2 运行时） |
| `sha256sums.txt` | 以上附件的 SHA-256 校验和 |

**版本配套**：`ktrace.kpm` 与 `ktrace` 必须使用同一版本；分析 0.1.7 生成的分片、`.ktr.gz`，或使用新增过滤器和停止原因时，请使用同版本 Cortex。

### 设备端加载

需要 Android ARM64 设备和已安装的 KernelPatch（以下 `kpatch` 路径按实际环境调整）：

```sh
adb push ktrace ktrace.kpm /data/local/tmp/
adb shell su -c 'chmod 755 /data/local/tmp/ktrace'
adb shell su -c '/data/adb/modules/KPatch-Next/bin/kpatch kpm load /data/local/tmp/ktrace.kpm'
adb shell su -c '/data/local/tmp/ktrace status'
```

卸载模块：`adb shell su -c '/data/adb/modules/KPatch-Next/bin/kpatch kpm unload ktrace'`。`status` 会输出版本、ABI、CPU/BRP/WRP 槽位、采集计数与停止原因等状态。

### Cortex 附件说明

- macOS 附件为 **ad-hoc 签名、未经 Apple 公证**的独立可执行文件；如被 Gatekeeper 拦截，可执行 `xattr -d com.apple.quarantine <文件>`。
- Windows 附件为**未签名**的独立 `.exe`，可能触发 SmartScreen 提示；Windows GUI 需要系统已安装 WebView2 运行时。
- macOS CLI 可以直接运行，例如 `./cortex-cli-mac-arm64 info demo.ktr`；Windows CLI 例如 `cortex-cli-win-x64.exe info demo.ktr`（下文示例用 `cortex` 代称 CLI 附件）。

## 快速开始

### 1. 采集一次调用

假设目标进程 PID 为 `1234`，动态库名为 `libdemo.so`：

```sh
# 下一次 hot() 调用，最多采集 3 次
ktrace trace 1234 libdemo.so --entry-sym hot --count 3 --out demo.ktr

# 待到返回即结束
ktrace trace 1234 libdemo.so --entry-sym hot --once --out demo.ktr
```

### 2. 冷启动 / 延迟挂载

```sh
# 启动指定 Activity，等待 libdemo.so 加载并捕获 JNI_OnLoad（只抓一次）
ktrace trace --pkg com.example.demo libdemo.so --entry-sym JNI_OnLoad \
  --launch --launch-activity com.example.demo/.MainActivity --once --out startup.ktr

# 未知文件名时自动在 /data/local/tmp、系统与 APEX 常见库目录查找
ktrace trace --uid 2000 libdemo.so --entry-sym hot --count 2 --out uid.ktr

# 不传 --launch-activity 时 --launch 使用 monkey LAUNCHER 启动；--launch-retries 1..10
```

`--launch` 会先强制停止并重新启动目标应用；`--entry-sym <sym>` 也可以写作 `--entry-sym <lib.so!sym>`。APK 内映射的 `.so` 同样支持 `PID` 模式解析。

### 3. 多入口、分片与压缩

```sh
# 同时监听 workA 与 workB 两个入口（多线程并发）
ktrace trace 1234 multientry --entry-sym workA --entry-extra-sym workB \
  --count 2 --out multi.ktr

# 每片约 1 MB，流式分片；每片都是独立完整 .ktr
ktrace trace 1234 multientry --entry-sym workA --count 2500 \
  --shard-mb 1 --out shard.ktr

# 分片 + gzip 压缩（每片各自压缩：shard.ktr.gz、shard.ktr.p0002.gz ...）
ktrace trace 1234 multientry --entry-sym workA --count 2500 \
  --shard-mb 1 --gzip --gzip-level 6 --out shard.ktr.gz
```

### 4. 分析

```sh
cortex info demo.ktr
cortex decode demo.ktr --pc 0x191c-0x1928
cortex --api 1 info shard.ktr.gz
cortex decode shard.ktr.gz --mem write --min-depth 1 --max-depth 3
```

## ktrace · 设备端采集

### 入口定位与范围

| 选项 | 说明 |
| --- | --- |
| `--entry <hex_off>` | 相对模块基址的入口偏移 |
| `--entry-sym <sym>` | 从 ELF/APK 符号表解析入口；支持 `lib.so!sym` |
| `--entry-va <hex_va>` | 绝对入口地址；目标必须位于可执行映射，`0` 或未映射地址会在启动前报错 |
| `--no-follow` | 不跟进子函数调用 |
| `--module` | 按整个模块范围采集；需配合 `--entry` 或 `--entry-sym` |
| `--range <start_hex>-<end_hex>` | 指定采集地址范围 |

### 停止条件与输出

- `--once` / `--count N`：捕获一次或 N 次入口调用后停止。
- `--max-steps N`：限制指令步数；`--loop-limit N`：限制循环回边次数；`--duration <sec>`：按时长停止。
- `--out <file.ktr>`：输出文件；`--buf-mb <MB>` 调整缓冲；`--no-lossless` 关闭无损等待；`--pin-big` 适用于大缓冲区。
- `--no-syms` 关闭符号采集；`--no-snap`、`--snap-raw`、`--snap-cap <bytes>` 控制快照。
- `ktrace status` 查看当前状态，`ktrace stop` / `ktrace drain-stop` 停止或排空停止，`ktrace ping` 检查模块是否已加载。

### 条件触发、断点与 watchpoint

```sh
# 条件：多条 --cond 为 AND；命中时按 --dump 抓取内存
ktrace trace 1234 condtest --entry-sym work --once \
  --cond 'x0 == 0x1234' --cond 'mem64[x1+0x20] == 0x1234' \
  --dump 'x1:str:64' --out cond.ktr

# 任意 PC 断点：默认命中即停；:dump 先抓内存再继续
ktrace trace 1234 libdemo.so --entry-sym hot --once \
  --bp 0x1b48:stop --out bp.ktr

# 硬件 watchpoint：持续监控指定地址的写入（r/w/rw 可选）
ktrace trace 1234 any --watch 0x62e4b96bd0:8:w --watch-dump 64 \
  --duration 5 --out watch.ktr
```

- `--cond <lhs><op><rhs>`：`lhs` 支持 `x0..x30`、`sp`、`lr`、`pc`、`mem32[reg+off]`、`mem64[reg+off]`、`mem32[abs]`；`op` 为 `== != < <= > >=`；重复出现即 AND。`--cond-max <N>` 限制命中次数（`0` 不限），`--cond-stop` 命中即停（无需 `--dump`，也可配合 `--no-snap`）。
- `--bp <hex_off>[:dump|stop|dump+stop]` 相对模块基址，`--bp-va <hex_va>[:...]` 为绝对地址；默认动作为 `stop`。不指定入口而只给 `--bp/--bp-va` 时为独立硬件断点模式（仅 PID 模式，不逐指令记录，受可用 BRP 槽限制）。
- `--watch <va>:<len>[:r|w|rw]`：`len` 为 1/2/4/8，默认 `w`；`--watch-dump 0` 可关闭命中时自动 dump。watchpoint 可与入口追踪（once/count/no-follow/module/deferred）组合；不指定入口时为独立 PID watch 模式。最多使用硬件允许的 WRP 槽位（测试设备为 4 条规则，超出会在启动前报错）。
- `--dump <ptr_expr>:<len|str>[:max]`：用于条件/断点/watchpoint 命中时的附加内存 dump，例如 `'x1:64'`、`'x1:str:128'`。指针表达式支持多级解引用：`[expr]`、`[[x0+0x10]+0x8]`、`u32[expr]` 等（最多 3 层）。

### 多入口、内存 ELF 与 JIT

```sh
# 主入口 + 额外入口（偏移/被跟踪模块内符号/绝对地址）
ktrace trace 1234 multientry --entry-sym workA --entry-extra 0x1930 --count 2 --out multi.ktr

# 无模块名的 JIT/匿名可执行代码：按绝对入口自动定位可执行 VMA
ktrace trace 1234 jitmod --entry-va 0x620639491c --once --out jit.ktr

# 匿名 mmap / memfd 中的 ELF：从内存解析符号与 PT_LOAD 范围
ktrace trace 1234 memelf --mem-elf 0x73389dd000 --entry-sym mem_work --count 3 --out memelf.ktr
```

- 多入口：`--entry-extra <hex_off>`、`--entry-extra-va <hex_va>`、`--entry-extra-sym <sym>`；仅 PID 模式，不能与 `--once/--no-follow/--module/--uid/--pkg` 同用；实际可用入口数受 `status` 中的 BRP 槽位限制（测试设备总共 2 个并发入口）。
- `--mem-elf <hex_va>`：指定内存中 ELF header 虚拟地址，配合 `--entry-sym` 解析符号；优先使用映射的 section symtab，缺失时回退到 `PT_DYNAMIC` 的 `DT_HASH` / `DT_GNU_HASH`。仅 PID 模式，不能与 `--entry/--module/--once/--no-follow/--uid/--pkg/--entry-extra*` 同用。
- `--entry-va`：当 `so_name` 不是映射文件时按入口所在 VMA 自动建立范围；入口必须位于可执行映射。`--entry-va 0` 或未映射地址会在启动前直接报错。

### 快照与自定义快照函数

- `--snap-fn '<lib!sym:when:<ptr_expr>:<len|str>[:max]>'`：在指定函数入口/退出（如 `exit`）抓取快照；长度支持寄存器、解引用、寄存器乘积、`str` 自动扫描等。
- `--watch-dump` / `--dump` / `--snap-fn` 共用指针解引用与内存读取语法；收集结果写入 `.ktr`，Cortex 可查看 ASCII 预览。

### 分片与 gzip

- `--shard-mb <1..1024>`：记录达到阈值后在下一批记录时滚动为独立完整 `.ktr`；第一片沿用 `--out` 路径，后续为 `<基名>.p0002.<扩展名>`、`<基名>.p0003.<扩展名>`……。非末片停止原因为 `shard`，`stopped` 摘要末尾显示 `shards=<片数>`。
- `--gzip`（别名 `--compress`）：输出落盘后流式压缩为 gzip；`--gzip-level <1..9>` 默认 6。每个分片独立压缩；单文件摘要追加 `gzip=<压缩后字节>`。
- Cortex 依 gzip magic 透明识别并解压（不依赖 `.gz` 后缀）；启用 `--prefer-atr` 时，默认 ATR 路径由源文件名去掉最后一个扩展后替换为 `.atr`（如 `trace.ktr.gz` → `trace.atr`）。

## Cortex · 离线分析

Cortex 支持直接分析 `.ktr` / 分片 `.ktr` / `.ktr.gz` / `.atr`，CLI、JSON API 与 GUI 共用同一 `cortex-core`。

### CLI 能力

| 功能 | 支持的分析 | 命令 |
| --- | --- | --- |
| 指令与调用 | 按线程、入口调用或步号筛选指令，查看调用树、参数和返回值 | `decode` · `calls` |
| 控制流与热点 | 动态控制流图、循环与控制依赖、函数自身/含子调用步数统计 | `cfg` · `stats` |
| 内存与字符串 | 还原指定步号内存内容，查看动态字符串变化与生命周期 | `memory` · `strings` |
| 搜索与引用 | 跨线程搜索数值/立即数，查询内存读写历史、寄存器定义与使用 | `search` · `references` |
| 数据依赖 | 正向/反向污点追踪、依赖分组、动态切片导出 | `taint` |
| 日志对比 | 定位两次执行首次分歧的步号并对比函数统计 | `diff` |
| 大文件与 API | 完整性检查、ATR 索引、批量 JSONL 请求、会话复用 | `check` · `index` · `batch` · `session` |

```sh
# 常用 CLI
cortex info demo.ktr
cortex calls demo.ktr
cortex decode demo.ktr --tid 1234 --limit 50
cortex split demo.ktr --out-dir pieces --limit 5

# 0.1.7 新增过滤（--pc 可同时匹配绝对 PC 或模块内偏移）
cortex decode demo.ktr --pc 0x191c-0x1928
cortex decode demo.ktr --reg x0 --equals 0x1234
cortex decode demo.ktr --mem write --min-depth 1 --max-depth 3

# JSON API 与 ATR
cortex --api 1 schema
cortex --api 1 info demo.ktr
cortex --api 1 index demo.ktr --out demo.atr
cortex --api 1 calls demo.atr --sort-by total_steps --page-size 10
```

`cortex --api 1 <command> --help` 可查看各命令参数；`batch` 从 stdin 读取逐行 JSONL 请求（`id` 为字符串，格式 `{"id":"1","command":"info","args":{...}}`），首个成功请求可通过 `args.input` 绑定输入文件。

### 停止原因与完整性

`info` / 采集摘要中的停止原因包括：`request`、`return`、`step-limit`、`loop-limit`、`range-exit`、`error`、`breakpoint`、`condition`、`shard`。`breakpoint`/`condition`/`shard` 在 Cortex 完整性判定中视为完整采集；`loop-limit`、`error` 会标记为不完整采集。

### GUI

选择线程和调用后，指令、寄存器与内存视图同步定位到同一步；支持调用图、控制流图、时间线、火焰图、污点分析与 Trace Diff，并同步显示快照/内存值的 ASCII 预览及新增停止原因。

![Cortex 的指令视图、寄存器变化和多线程时间线](docs/images/trace-view.png)

## 性能实测

**单次实测平均每分钟约 1.78 亿条指令，采集端报告零丢失。**

本次共记录 537,337,730 条指令，生成 23.81 GiB 日志，总耗时 181.01 秒（平均速度按全程耗时计算，包含冷启动与等待操作时间）。内核默认启用背压机制，配合用户态异步写盘，在磁盘写入速度波动时保持采集稳定；采集结束后可核对指令/快照丢失数、Q/V 寄存器覆盖率与停止原因。

![KernelTrace 实测吞吐量与采集耗时](docs/images/trace-speed.png)

## 构建

### GitHub Actions

`.github/workflows/build.yml` 包含两个 job：

- **build**（Ubuntu）：使用 Android NDK r28c 与 KernelPatch 头文件（commit `cccf06f67a0522ed122b524f0e3f6740154e3899`）构建 `ktrace.kpm` 与设备端 `ktrace`，产物上传为 `ktrace-arm64`。
- **cortex-windows**（Windows）：使用 Node 22 + Rust stable 构建 Windows x64 Cortex CLI/GUI，并在 Windows runner 上执行 CLI 启动冒烟，产物上传为 `cortex-win-x64`。

### 本地构建 Cortex

需要 Rust（edition 2024）与 Node.js：

```sh
npm --prefix cortex/gui ci
npm --prefix cortex/gui run release
```

产物位于 `cortex/target/release/cortex` 与 `cortex/target/release/cortex-gui`（Windows 为 `.exe`）。

## 兼容性与限制

- **平台**：Android ARM64（KernelPatch KPM + `ktrace`）；macOS Apple Silicon CLI/GUI；Windows x64 CLI/GUI。未提供 macOS Intel 或 Linux 桌面预编译附件。
- **内核**：无需 BTF，运行时探测 `task_struct`/FPSIMD 偏移；已在 OnePlus 8T（KB2003，Android 14，4.19 无 BTF 内核）完成 v0.1.7 全量回归。
- **硬件槽位**：BRP/WRP 数量随设备/内核能力变化，以 `ktrace status` 的 `brp_slots` / `wrp_slots` 为准（测试设备为 3 / 4）；规则数超限会在启动前报错。
- **多入口/独立断点/`--mem-elf`**：均仅支持 PID 模式；多入口禁用原子外跳快捷路径；`--mem-elf` 不能与 `--entry/--module/--once/--no-follow/--uid/--pkg/--entry-extra*` 同用。
- **多线程采集**：同一采集可包含多个线程和多次调用；多入口并发由硬件断点槽位保证互斥，并在下一次单步/调度时重新装载。
- **验证**：v0.1.7 Release 附件通过 130 项 Android/Cortex 回归测试；Windows CLI 在真实 `.ktr.gz` 上完成 info/decode/过滤/index/ATR 复用测试，Windows GUI 完成启动冒烟（测试运行见 GitHub Actions 历史）。

## 仓库结构

```
kernel/     KernelPatch 内核模块（ktrace.kpm）
user/       设备端采集 CLI（ktrace）
cortex/     桌面分析工具（core / cli / gui）
docs/       截图与图片
.github/    GitHub Actions 构建流程
```

## 鸣谢

本项目基于 [SoyBeanMilkx/KernelTrace](https://github.com/SoyBeanMilkx/KernelTrace) 的原始实现进行适配与扩展，感谢原项目作者及所有贡献者。

同时感谢 [bmax121/KernelPatch](https://github.com/bmax121/KernelPatch) 提供的内核模块框架。

## 相关链接

- [Releases](https://github.com/scllqk/KernelTrace/releases/latest)
- [CHANGELOG.md](CHANGELOG.md)
- [Issues](https://github.com/scllqk/KernelTrace/issues)
