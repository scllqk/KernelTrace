# Changelog

本文件保留 KernelTrace 各版本的详细变更与用法示例；项目当前下载与快速上手见 [README.md](README.md)。

## v0.1.7（ABI 2.9）

### 多入口、分片、压缩与内存 ELF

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

- 多入口：`--entry-extra <hex_off>`（相对模块基址）、`--entry-extra-va <hex_va>`、`--entry-extra-sym <sym>`（按 `so_name` 解析）；仅 PID 模式，不能与 `--once/--no-follow/--module/--uid/--pkg` 同用；多入口模式会禁用原子指令外跳快捷路径。入口清空后由下一次单步或调度在其他 CPU 重新装载；互斥状态由硬件 BRP 槽位检测，多线程可同时追踪不同入口（上限受 `KTRACE_MAX_ALT_ENTRIES=2` 与可用 BRP 槽限制，测试设备实测 2 个并发入口）。
- 分片：`--shard-mb <1..1024>`；记录按整条记录/落盘块边界滚动，第一片沿用 `--out` 路径，后续为 `<基名>.p0002.<扩展名>`；每片均有完整 header/trailer，非末片停止原因为 `shard`（Cortex `info` 显示 `stop: shard`，完整性为 `Complete`）。`stopped` 末尾追加 `shards=<片数>`；`--buf-mb` 越小分片越贴近阈值。
- 压缩：`--gzip`（别名 `--compress`）在落盘完成后用 zlib 以流式缓冲压缩为 gzip 文件，`--gzip-level <1..9>` 默认 6；与 `--shard-mb` 同用时每个分片各自压缩（如 `mshard.ktr.gz`、`mshard.ktr.p0002.gz`）。单文件时摘要追加 `gzip=<压缩后字节>`；步数/速率仍按未压缩 `.ktr` 语义。Cortex CLI/API/GUI 用 gzip magic 透明识别 `.gz`（不依赖后缀），自动解压到临时 `.ktr` 后分析；`.atr` 默认缓存路径为去掉原扩展再替换为 `.atr`（如 `trace.ktr.gz` → `trace.atr`）。
- 内存 ELF/JIT：PID 模式 `--entry-va` 在 `so_name` 不是映射文件时会按入口所在 VMA 自动建范围（匿名可执行/JIT 代码可直接追踪）；入口地址必须位于目标进程可执行映射，`--entry-va 0` 或未映射地址会在启动前直接报错，不再进入等待。`--mem-elf <hex_va>` 指定内存中 ELF header 的虚拟地址，配合 `--entry-sym <sym>` 从 `/proc/<pid>/mem` 解析符号（支持 mapped section symtab 或 PT_DYNAMIC + `DT_HASH`/`DT_GNU_HASH`，范围取 PT_LOAD 可执行段）。`--mem-elf` 仅 PID 模式，不能与 `--entry/--module/--once/--no-follow/--uid/--pkg/--entry-extra*` 同用；`--mem-elf` 输出的 `module_base` 为该 ELF header 地址，快照/解码可用。
- Cortex：`breakpoint`/`condition`/`shard` 停止原因在 `cortex info` / 完整性判定中视为完整采集；`cortex decode` 新增过滤 `--pc <start[-end]>`（绝对 PC 或模块内偏移均可匹配）、`--reg <x0..x30|sp|lr|fp|nzcv> --equals <num>`、`--mem read|write|snapshot`、`--min-depth/--max-depth <N>`；快照/内存值以 little-endian 打印可打印 ASCII 预览（CLI 文本与 GUI StepAccesses 同步），GUI MetaModal 识别新停止原因。
- ABI 升至 `2.9`，新增 `alt_entry_count/alt_entry_pc[]` 与 `KTRACE_STOP_SHARD`。改 Cortex 后需同时重建 CLI 与 GUI：`npm --prefix cortex/gui run release`（构建 workspace，包含 `cortex` CLI 与 `cortex-gui`）。

## v0.1.6（ABI 2.8）：补齐触发/断点边界

```sh
# watchpoint 可与正常入口追踪组合（once/count/no-follow/module/deferred 均可）
./ktrace trace 15224 compwatch --entry-sym work --count 2 \
  --watch 0x564f572be8:8:w --watch-dump 16 --out compwatch.ktr

# 不指定入口的硬件执行断点模式（使用可用 BRP 槽，本机 3 个）
./ktrace trace 15224 compwatch --bp 0x1894:dump --bp 0x18a0:dump \
  --dump 'x0:64' --duration 1 --out bp.ktr
./ktrace trace 15224 compwatch --bp 0x1894:stop --out bp_stop.ktr

# 条件命中直接停止（无需 --dump；也可与 --no-snap 并用）
./ktrace trace 15281 condtest --entry-sym work --once \
  --cond 'x0 == 0x1234' --cond-stop --no-snap --out condstop.ktr

# 指定 Activity 启动 + 重试
./ktrace trace --pkg com.coolapk.market libauth.so --entry-sym JNI_OnLoad \
  --launch --launch-activity com.coolapk.market/.view.main.MainActivity \
  --launch-retries 3 --once --out launch.ktr
```

- `--watch` 与入口追踪组合时：watchpoint 命中会在原 PC 追加一条 FULL_REGS 记录并 dump（主指令流继续单步，不改变返回/外调跳过状态）；`--once/--count/--no-follow/--module/--uid/--pkg` 均可用。独立 watch 模式（不写 `--entry/--entry-sym`）保持 PID-only。`--watch` 最多 4 条规则，`--watch-dump 0` 可关闭自动 dump。
- 不指定入口而只给 `--bp/--bp-va`（PID 模式）为**硬件断点模式**：直接占用 BRP 槽，不逐指令记录；`--bp` 相对模块 `so_name`，`--bp-va` 绝对地址；每个命中记录 FULL_REGS 并按 `:dump`/`:stop` 执行动作，最多可用硬件 BRP 槽条规则。此模式不能和 `--entry/--entry-sym/--once/--count/--no-follow/--module/--uid/--pkg` 同用；`--cond` + `--dump`/`--cond-stop` 可用于断点命中时的附加判断。
- `--cond-stop`：条件命中时以 `reason=condition` 停止；`--cond` 可只配 `--cond-stop`（不需要 `--dump`），且 `--no-snap` + `--cond-stop` 可用。`--cond-max` 限制条件命中次数（0 不限）。
- `--launch-activity <pkg/.Activity>`：用 `am start -n` 启动指定 Activity；不传则仍用 monkey LAUNCHER；`--launch-retries <1..10>` 控制启动失败重试（默认 1）。
- `status` 输出新增硬件槽位 `brp_slots` / `wrp_slots`；watch 规则数超过 WRP 槽位、或独立断点规则数超过 BRP 槽位时，CLI/内核在启动前直接报错。
- ABI 升至 `2.8`；新增停止原因 `condition` 与硬件槽位状态字段。

## v0.1.5（ABI 2.7）：触发、快照与 watchpoint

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
- 快照 `ptr_expr` 支持多级解引用：`[expr]` 读取 64 位指针，`u32[expr]` 读取 32 位，`[[x0+0x10]+0x8]` 等链式表达式最多 3 层；`--dump` 与 `--snap-fn` 共用该语法。
- `status` / `stopped` 输出新增 `watch_hits`、`cond_hits`、`bp_hits`；PID 模式 `status` 的 `base` 显示真实模块基址。
- `--entry-sym` 在 PID 模式下也支持 APK 内映射的 `.so`（如酷安 `libauth.so!JNI_OnLoad`）。

## v0.1.4（ABI 2.6）：符号入口、快照扩展与延迟挂载

- `--entry-sym <sym>` 直接按 ELF/APK 符号表定位函数入口；支持 `lib.so!sym`。
- `--uid` 延迟挂载自动在 `/data/local/tmp`、系统/APEX 常见库目录查找同名 ELF；仍可显式 `--so-path`。
- 快照指针支持偏移，字符串长度支持 C 字符串自动扫描：`--snap-fn 'libc.so!memcpy:exit:x0-0x10:str:64'`。
- 新增 APK `.so` 解析和 ABI 2.6 字段。

## v0.1.1 – v0.1.3：无 BTF 内核适配

- **0.1.1**：运行期发现内核 `task_struct` pid/tgid 偏移，无需 BTF。
- **0.1.2**：调整 KPM 退出路径，避免在调用方 RCU 读锁内同步等待/睡眠。
- **0.1.3**：运行期发现 FPSIMD 保存态偏移，无 BTF 内核下 Q/V 向量寄存器快照可用。

## v0.1.0

- 首个版本：KernelPatch 内核单步采集模块、`ktrace` 设备端 CLI、Cortex macOS/Windows 离线分析 CLI/GUI。
