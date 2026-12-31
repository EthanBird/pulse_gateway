# Pulse HTTP 回环压测

在同一台电脑上用相同客户端和上游比较两个可执行文件。仅需 Rust stable 和解压后的发行包。所有监听端口由系统临时分配，固定使用 IPv4 回环。每个测试点启动独立网关进程并生成临时配置，不读取生产配置、客户端密钥或上游凭据。

在仓库根目录执行以下命令。请替换两个程序路径，Windows 保留各自发行包的 DLL。

```sh
cargo run --locked --release --manifest-path tests/bench/Cargo.toml -- --baseline ./old/pulse --candidate ./new/pulse --concurrency 16,32,64,128 --warmup 1 --seconds 5 --output bench.json
```

```powershell
cargo run --locked --release --manifest-path tests/bench/Cargo.toml -- --baseline .\old\pulse.exe --candidate .\new\pulse.exe --concurrency 16,32,64,128 --warmup 1 --seconds 5 --output bench.json
```

- 仅测一个版本可省略 `--baseline`。也可传入兼容配置的 rustgw 可执行文件。建议均使用 release 构建。
- 默认跑两个路径及两种统计设置。可加 `--path scoped` 或 `--path alias`、`--stats off` 或 `--stats on` 缩小范围。
- `--repeat 3` 每轮交换两版测试顺序。默认不指定线程数。可加 `--threads 128` 测指定线程数，这会传给每个网关，仅适用于都支持该选项的程序。
- 默认先以 32 并发直连模拟上游，校验压测器吞吐能力。快速调试可加 `--skip-direct`。输出 JSON 每个点更新一次，请确保目标目录存在。

## 方法和指标

每个客户端保持一条 HTTP/1.1 连接，收到完整响应后立刻开始下一请求。每次 POST 恰好 32 KiB 的 JSON，携带测试 Bearer 密钥及 `x-session-id`，配置 CIDR 为 `127.0.0.1/32`。预检无密钥访问必须返回 401。模拟上游对比接收到的路径、每个请求体字节、上游密钥和会话头。透明路径 `/p/alpha/v1/bench` 原样转发请求体，解析路径 `/v1/chat/completions` 仅允许顶层模型 `fast` 改写为 `pro`。所有成功请求必须收到指定的 200 响应及完整 JSON。响应携带固定的 usage 字段。

| 字段 | 含义 |
| --- | --- |
| `success`、`rps`、`p50_ms`、`p99_ms` | 计时窗口内完成且校验通过的请求数、每秒成功数和端到端延迟分位数 |
| `wall_seconds`、`effective_rps` | 从预热结束到所有客户端排空并回收的秒数，以及窗口内成功数除以该时长。该统计包含等待尾部请求的时间，排除排序和网关进程启动时间。所有客户端均须有成功响应且没有重连，否则此次测试失败 |
| `clients_with_completions` | 窗口内至少收到过一个有效响应的客户端数。远小于 `concurrency` 时，部分连接可能一直在等待可用工作线程 |
| `drained`、`max_ms` | 停止发起新请求后才成功返回的请求数，以及包含这些请求的最大延迟。单请求超时 30 秒 |
| `errors`、`reconnects` | 包括预热阶段在内的错误数和检测到连接关闭的次数。任一点出现错误或没有成功样本，程序以非零状态结束 |
| `cpu_cores`、`cpu_ms_per_request` | 网关子进程用户态和内核态 CPU 时间之和除以实测采样时长，再按成功吞吐折算为毫秒/请求。直连对照没有网关，这两项为空 |

压测器和模拟上游也会消耗同机资源。先看直连对照，再比较同平台、同负载、同统计设置的多轮结果。请保留 `clients_with_completions` 与 `max_ms`，仅看窗口内 p99 容易遗漏被长时间阻塞的客户端。

## Windows 三方轮换

在同一台机器上准备原版 Pulse、优化版 Pulse 和 rustgw。使用同一份依赖和编译设置构建两份 Pulse，各自目录保留所需 DLL。Rust 压测器是独立进程，网关不链接这些测试代码。在仓库根目录运行以下 PowerShell 命令。

```powershell
cargo build --release --locked --manifest-path tests/bench/Cargo.toml
cargo build --release --locked --manifest-path tests/bench/ws/Cargo.toml
python tests/bench/compare.py --http tests/bench/target/release/pulse-bench.exe `
  --ws tests/bench/ws/target/release/pulse-wsbench.exe `
  --rust old/rustgw.exe --original old/pulse.exe --pulse build/pulse.exe `
  --out build/matrix --warmup 0.65 --seconds 1.6
```

输出目录必须是新目录。程序会记录五个可执行文件的 SHA-256，每组以 Rust、原版 C、新版 C 为起始顺序，每轮将第一项移到末尾，三轮各占一次首位。每次单独调用压测器，原始 JSON 的 candidate 对应文件名末尾指定的程序。每组分别取三个吞吐、CPU、P50、P99 样本的中位数。HTTP 使用排空后的有效吞吐，WS 用计时窗口内完成的回合数。每轮在 rustgw 运行 16 并发、关闭统计的透传组前，额外跑一次 32 并发直连对照。短窗口用于本机筛查，正式评估可增大预热与计时时长。

除 16 组 HTTP 外，脚本还覆盖 8、16、32、64、128 会话的 WebSocket，及 32 会话下的短历史（256 B × 8）、长历史（4096 B × 64）和开启统计。具体校验规则见 [WS 压测说明](ws/README.md)。完成后可在输出目录查看逐轮数据 samples.csv。需要复测时，可在上面的命令里更换输出目录并加上 `--case ws-32 --case ws-long-32 --case scoped-off-128`，延长到 `--warmup 1.5 --seconds 5`。

## 单线程 WebSocket 帧处理

在已完成原生 Release 构建、DLL 可用的工作区中运行。可选目标 `ws_frames` 不进入默认构建。对照旧版时只将该测试文件和对应 CMake 目标加入旧版源码，保留其 native 目录的原文件。

```powershell
cmake --build build/native --config Release --target ws_frames
.\build\ws_frames.exe
```

从预制的掩码帧开始计时，包含复制到接收队列、帧解析、历史比对、增量构造、逐字节核对上行内容、处理完成事件。每档先预热一条完整历史。用内容校验函数替换向上游写入的调用，不含网络、TLS、真实套接字写入或多线程竞争。该结果只用于定位 C 代码内部的耗时，端到端吞吐和尾延迟见三方轮换。
