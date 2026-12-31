# Pulse 0.1.0 验证记录

## 发行包验证

下表记录已在 GitHub 托管运行器上执行的测试。每个原生构建都在通过 `tests/integration.py` 后才会上传可执行文件。它覆盖本机 HTTP、鉴权、SSE、WS 续传和热更新，使用模拟上游。各平台的测试范围和压力测试范围不同。

| 平台 | 构建和测试 |
| --- | --- |
| Linux x86-64 | [Ubuntu 24.04](https://github.com/EthanBird/pulse_gateway/actions/runs/52945342749/job/163921502060) · 静态包通过集成测试。在 Debian 上复测界面、原版协议及新旧差分 |
| Linux ARM64 | [Ubuntu 24.04 ARM64](https://github.com/EthanBird/pulse_gateway/actions/runs/52945342749/job/163921502073) · 原生静态包通过集成测试 |
| macOS ARM64 | [macOS 26](https://github.com/EthanBird/pulse_gateway/actions/runs/52946218938/job/163924404595) · 静态链接 OpenSSL 和 libcurl，通过集成测试。部分 OpenSSL 对象使用 macOS 26 构建，macOS 15 兼容性待验证 |
| Windows x64 | [Windows Server 2025](https://github.com/EthanBird/pulse_gateway/actions/runs/52945342749/job/163921502069) · EXE、Blood DLL 和配套 DLL 通过集成测试 |

[两个 Linux 架构的安装测试](https://github.com/EthanBird/pulse_gateway/actions/runs/52945817326)使用实际构建产物，验证 systemd 启动、Web 入口、管理员与客户端凭据、未鉴权访问限制、重启后健康检查、开机启用以及防止重复覆盖。Windows 桌面版本尚未逐一验证。

## 复现

在仓库根目录执行。原版测试脚本位于 [上游提交 a881877](https://github.com/zane-i/llm-gateway-rs/commit/a88187798a657031eeb319a3af51d40ff66a3ae0)。Rust 仅用于生成对比基线。

```sh
python3 build.py
blood check && blood test && blood lint
(cd graphics && blood check && blood test && blood lint)
python3 -m pip install -r tests/requirements.txt
python3 -m playwright install chromium
python3 tests/integration.py --bench
python3 tests/ui.py
git clone https://github.com/zane-i/llm-gateway-rs ../rustgw
git -C ../rustgw checkout a88187798a657031eeb319a3af51d40ff66a3ae0
(cd ../rustgw && cargo build --locked --bin rustgw)
python3 tests/compat.py ../rustgw
```

测试使用本机模拟 HTTP 和 WebSocket 上游，不读取实际网关配置和用户密钥。运行前请释放原版差分脚本使用的 18601–18608、19992 和 19993 端口。compat.py 在临时目录中执行原版直连及桥接脚本，仅在存在 target/debug/rustgw 时追加新旧差分。请确认最终出现 `SEMANTIC_DIFF_OK`。

## 结果

- Debian 13 x86-64，Blood 0.0.28，Clang 19.1.7，libcurl 8.14.1，OpenSSL 3.5.7。Linux 服务使用 CMake Release 和 Blood release 编译，CPU 选项为 generic。
- 网关核心 8 项测试、图形模块 2 项测试通过，两包的 blood lint 均为 0 项。浏览器通过 Chromium 无头测试，覆盖 360 至 1440 像素视口、调试请求、图表切换、新增和停用上游、别名编辑、前缀路由、密钥创建和验证、日志筛选、统计开关。
- 本地集成测试验证了输入字节、查询串、会话、凭据替换、CIDR、过期时间、鉴权和脱敏、模型合并、SSE 首段及折叠、429 状态码、统计、长连接、热重载回滚和密钥轮换。
- 原项目的 HTTP 桥接、直接 WS、逐回合统计、增量白名单、缺失 reasoning 项、失败后整轮重发等脚本通过。上游 relay_client 的 40 组填充历史用例首轮 89,452 B，显式续传 267 B。另有自动续传测试验证网关只发一个新增输入项。
- Rust 基线使用 rustc 1.101.0 的 debug 构建。原版 semantic_diff.py 在统计开启和关闭时分别对比 15 个上游 WS 帧与 15 个客户端回复，以及流式、非流式、上游错误、提前断开四个 SSE 场景。两组均报告 BYTE_IDENTICAL。该结论限于测试样本。原版 Rust 进程内单元测试没有完整迁移。
- [原版兼容性日志](compatibility.txt) · [回环负载日志](benchmark.txt)

## HTTP 回环负载

在同一台配额为 2 个 CPU、8 GiB 内存的云主机运行 Python aiohttp 客户端、Pulse 和本地 mock。每轮预热 160 次，16 并发，32 KiB 请求体，走透明路径 /p/alpha/v1/bench。开启统计、客户端鉴权、CIDR 和会话头，模拟上游返回短 JSON。

| 轮次 | 成功请求 | 请求/秒 | P50 | P99 |
| --- | ---: | ---: | ---: | ---: |
| 1 | 2,400 | 2,337 | 6.21 ms | 24.91 ms |
| 2 | 2,400 | 2,758 | 5.63 ms | 9.00 ms |
| 3 | 2,400 | 2,374 | 6.39 ms | 11.48 ms |

7,200 次计时请求均通过响应体与状态码校验。中位吞吐为 2,374 请求/秒。这组数据包含负载发生器、网关、上游和网络栈消耗。负载规模、硬件和客户端实现均与上游 README 的基准有差异，无法据此判断相对 Rust 版本的性能。真实供应商、长时间稳定性、TLS 远程链路以及 Windows 和 macOS 的整机性能尚待验证。

## 复建发行包

1. 在 GitHub Actions 手动运行 [Native release builds](../.github/workflows/portability.yml)，默认用四台原生运行器构建。构建所用的 Blood 压缩包按平台固定 SHA-256。Linux 使用 Alpine 环境链接 musl，macOS 链接静态 libcurl 和 OpenSSL，Windows 通过 vcpkg 启用 curl 的 WebSocket 特性。每个成功的任务会生成一个名为 `pulse-平台-架构` 的构建产物。
2. 用本次运行的编号触发 [Test systemd installation](../.github/workflows/service.yml) 在两个 Linux 架构下安装验证。在本机复建时，将四份原始 Actions ZIP 文件保存至 `build/artifacts`，例如 `build/artifacts/pulse-linux-x86_64.zip`。运行 `python3 tools/package.py` 后可在 `build/dist` 找到发行包和校验清单。
3. 维护者可先创建与 package.blood 版本相符的 Release 草稿，例如 `v0.1.0`。在 [Assemble release draft](../.github/workflows/package.yml) 中输入 Linux、Windows 的构建运行编号和 macOS 构建运行编号。同一次构建可填相同编号。工作流检查来源仓库、主分支、原生任务状态、程序源码和构建产物 SHA-256，随后组装并上传到草稿。公开发布仍由维护者执行。
