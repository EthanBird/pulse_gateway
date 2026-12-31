# Pulse WebSocket 回环压测

使用 Rust stable 编译。测试包有独立的清单和锁文件，HTTP 压测仍使用上一级目录。请从仓库根目录运行，Windows 的程序保留发行包里的 DLL。

```sh
cargo run --locked --release --manifest-path tests/bench/ws/Cargo.toml -- --baseline ./old/pulse --candidate ./new/pulse --concurrency 8,32,128 --warmup 1 --seconds 3 --output ws.json
```

可省略 `--baseline` 只跑新版本。设为 `--warmup 1.5 --seconds 5` 可采用原报告的计时窗口。默认关闭网关统计，传入 `--stats` 即可开启。`--threads N` 会传给每个被测程序，适合单独验证旧版 Pulse 的工作线程限制。

每个测试点在 IPv4 回环临时端口启动独立网关和模拟上游。Rust 客户端与模拟上游共用 Tokio 运行时。每个会话维护一条连接，向 `/p/mock/v1/responses` 连续发送包含完整用户消息历史的 `response.create`。收到一条带独立 ID、空输出数组的 `response.completed` 后立即发下一回合。默认每条消息的正文是 1024 字节，同一连接每 32 回合重置历史。可用 `--size 256 --chain 8` 或 `--size 4096 --chain 64` 改变负载。

模拟上游检查路径、凭据、会话头、模型、每条消息的字节与序号。新链首回合不能携带旧 ID，后续每次只能有一条新消息和上次返回的 `previous_response_id`。计时结束后再核对两端的首回合和增量帧数。只要任一会话在窗口内没有完成请求、发生错误或重连、未观察到增量或计数不一致，程序都会标记 `valid: false`，写出 JSON 并在全部点完成后以非零状态退出。

- `success`、`delta`、`rps`、`p50_ms`、`p99_ms` 只统计窗口内收到并验证通过的回合。每秒回合数按固定计时长度计算。
- `warmup` 和 `drained` 分别记录计时前和计时后完成的回合。`max_ms` 也包含晚到的响应。`sessions` 逐会话记录进展和首个错误。
- `cpu_cores` 和 `cpu_ms_per_turn` 使用网关子进程所有线程的用户态与内核态 CPU 时间。`rss_start_bytes` 与 `rss_bytes` 是计时起止时刻的常驻内存。客户端与模拟端也消耗同机资源，跨机器或跨工具的吞吐数字不能直接比较。
