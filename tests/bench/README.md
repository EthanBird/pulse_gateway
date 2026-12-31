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
