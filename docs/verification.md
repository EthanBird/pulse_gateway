# Pulse 验证记录

## 0.2.1 Windows 管理台与模型目录回归

- `tests/http_regression.py` 在同一个 TCP 连接上查询 Agy 状态，空闲 3.25 秒后获取演示上游目录。管理台连接须保持可用，普通代理连接沿用 3 秒空闲超时。
- `tests/oauth.py` 启动回调监听后主动关闭管理连接，让工作线程立即返回等待队列，验证 Windows 下的线程状态恢复。测试使用独立的本机模拟服务检查 Codex 目录版本、可见性、长模型列表、失败时保留缓存、敏感错误脱敏及 Agy 回调端口冲突。
- `tests/desktop_login.py` 用浏览器操作嵌入式管理台，在模拟授权网页点确认，再经过真实回调监听器登录。保存 Codex 后重新获取模型，切换 Agy，配置应用并完成第二次登录。`tests/ui.py` 另测连接中断和 OpenCode Go 图标。没有使用真实服务商账号。

在源码构建后执行以下命令。Windows 的测试程序名为 `build/pulse_identity_fixture.exe`。独立测试程序不进入发行包。

```sh
cmake --build build/native --config Release --target pulse_identity_fixture
python3 tests/oauth.py --exe build/pulse_identity_fixture
python3 tests/desktop_login.py build/pulse_identity_fixture
python3 tests/ui.py
python3 tests/http_regression.py
```

## 0.2.0 上游管理与登录

本地回归覆盖 58 个模板和 55 个 jcode 模型入口、上游凭据清除与脱敏、四种 HTTP 认证、模型发现、Anthropic 原生与流式转换、Codex 和 Agy 的授权流程及请求转换。浏览器测试使用模拟登录页。OAuth 测试编译独立程序，将固定服务的请求送到本机模拟服务器，验证 PKCE、无效及重复回调、手动完成、令牌轮换和注销。没有使用真实账号，未核验服务商的实时权限和计费。

在 Debian 13 执行 [下方源码构建](#复现) 后，可运行以下命令。OAuth 测试需本机端口 1455 和 51121 空闲，测试程序不可部署。

```sh
python3 tests/catalog.py
python3 tests/providers.py
python3 tests/ui.py
mkdir -p build/providers
c++ -O1 -std=c++17 -DPULSE_TEST_IDENTITY -Ibuild -Ibuild/civetweb-1.16/include native/host.cpp -o build/providers/fixture build/native/libcivet.a -lcurl -lcrypto -ldl build/gateway.a -lm -lcurl -pthread
python3 tests/oauth.py
```

## 0.1.1 原生构建


下表记录已在 GitHub 托管运行器上执行的测试。各平台使用模拟上游验证 HTTP、鉴权、SSE、WebSocket 续传和热更新。原生程序还必须通过 HTTP 长连接及报文边界测试，才会上传至 Actions。吞吐与延迟另见[同机对比](performance.md)。

| 平台 | 构建和测试 |
| --- | --- |
| Linux x86-64 | [Ubuntu 24.04](https://github.com/EthanBird/pulse_gateway/actions/runs/52960500329/job/163971965623) · 静态包通过集成测试。在 Debian 上复测界面、原版协议及新旧差分 |
| Linux ARM64 | [Ubuntu 24.04 ARM64](https://github.com/EthanBird/pulse_gateway/actions/runs/52960500329/job/163971965509) · 原生静态包通过集成测试 |
| macOS ARM64 | [macOS 26](https://github.com/EthanBird/pulse_gateway/actions/runs/52960500329/job/163971965585) · 静态链接 OpenSSL 和 libcurl，通过集成测试。部分 OpenSSL 对象使用 macOS 26 构建，macOS 15 兼容性待验证 |
| Windows x64 | [Windows Server 2025](https://github.com/EthanBird/pulse_gateway/actions/runs/52960500329/job/163971965457) · EXE、Blood DLL 和配套 DLL 通过集成测试 |

[两个 Linux 架构的安装测试](https://github.com/EthanBird/pulse_gateway/actions/runs/52960771577)使用实际构建产物，验证 systemd 启动、Web 入口、管理员与客户端凭据、未鉴权访问限制、重启后健康检查、开机启用以及防止重复覆盖。Windows 桌面版本尚未逐一验证。

## 复现

在仓库根目录执行。原版测试脚本位于 [上游提交 a881877](https://github.com/zane-i/llm-gateway-rs/commit/a88187798a657031eeb319a3af51d40ff66a3ae0)。下列命令中，Rust 用于生成对比基线。

```sh
python3 build.py
blood check && blood test && blood lint
(cd graphics && blood check && blood test && blood lint)
python3 -m pip install -r tests/requirements.txt
python3 -m playwright install chromium
python3 tests/integration.py
python3 tests/http_regression.py
python3 tests/ui.py
git clone https://github.com/zane-i/llm-gateway-rs ../rustgw
git -C ../rustgw checkout a88187798a657031eeb319a3af51d40ff66a3ae0
(cd ../rustgw && cargo build --locked --bin rustgw)
python3 tests/compat.py ../rustgw
```

测试使用本机模拟 HTTP 和 WebSocket 上游，不读取实际网关配置和用户密钥。运行前请释放原版差分脚本使用的 18601–18608、19992 和 19993 端口。compat.py 在临时目录中执行原版直连及桥接脚本，仅在存在 target/debug/rustgw 时追加新旧差分。请确认最终出现 `SEMANTIC_DIFF_OK`。

## 结果

- Debian 13 x86-64，Blood 0.0.28，Clang 19.1.7，libcurl 8.14.1，OpenSSL 3.5.7。本地动态链接版本使用 CMake Release 和 Blood release 编译，CPU 选项为 generic，核心启用完整链接时优化。
- 网关核心 14 项测试、图形模块 2 项测试通过，两包的 blood lint 均为 0 项。浏览器通过 Chromium 无头测试，覆盖 360 至 1440 像素视口、调试请求、图表切换、新增和停用上游、别名编辑、前缀路由、密钥创建和验证、日志筛选、统计开关。
- 本地集成测试验证了输入字节、查询串、会话、凭据替换、CIDR、过期时间、鉴权和脱敏、模型合并、SSE 首段及折叠、429 状态码、统计、长连接、热重载回滚和密钥轮换。
- HTTP 回归用 2 个线程交替处理 6 条长连接，检查不同客户端的上游凭据和会话隔离。还覆盖流水线请求、HEAD、响应分块、32 KiB 及分片上传、别名替换、上游截断、超长请求头和超限上传。另有 2 个慢请求占满线程超过 3 秒的用例，已发送的下一请求应在上游释放后继续处理。
- 原项目的 HTTP 桥接、直接 WS、逐回合统计、增量白名单、缺失 reasoning 项、失败后整轮重发等脚本通过。上游 relay_client 的 40 组填充历史用例首轮 89,452 B，显式续传 267 B。自动续传测试验证网关只发一个新增输入项。
- Rust 基线使用 rustc 1.101.0 的 debug 构建。原版 semantic_diff.py 在统计开启和关闭时分别对比 15 个上游 WS 帧与 15 个客户端回复，以及流式、非流式、上游错误、提前断开四个 SSE 场景。两组均报告 BYTE_IDENTICAL。该结论限于测试样本。原版 Rust 进程内单元测试没有完整迁移。
- [原版协议样例日志](compatibility.txt) · [v0.1.0 回环负载日志](benchmark.txt)

## HTTP 回环负载

[同机对比与原始样本](performance.md)记录了两版 Pulse 在 Windows 与 Linux 上的测试方法及结果。使用 [Rust 压测器](../tests/bench/) 可以复测自己的硬件，网关本身无需安装 Rust。旧版 [Python 回环测试](https://github.com/EthanBird/pulse_gateway/blob/v0.1.0/docs/verification.md#http-回环负载) 使用不同的压测器和样本规模，建议只在同一套测试内比较。

## 复建发行包

1. 在 GitHub Actions 手动运行 [Native release builds](../.github/workflows/portability.yml)，默认用四台原生运行器构建。构建所用的 Blood 压缩包按平台固定 SHA-256。Linux 使用 Alpine 环境链接 musl，macOS 链接静态 libcurl 和 OpenSSL，Windows 通过 vcpkg 启用 curl 的 WebSocket 特性。每个成功的任务会生成一个名为 `pulse-平台-架构` 的构建产物。
2. 用本次运行的编号触发 [Test systemd installation](../.github/workflows/service.yml) 在两个 Linux 架构下安装验证。在本机复建时，将四份原始 Actions ZIP 文件保存至 `build/artifacts`，例如 `build/artifacts/pulse-linux-x86_64.zip`。运行 `python3 tools/package.py` 后可在 `build/dist` 找到发行包和校验清单。
3. 维护者可先创建与 package.blood 版本相符的 Release 草稿，例如 `v0.1.1`。在 [Assemble release draft](../.github/workflows/package.yml) 中输入 Linux、Windows 的构建运行编号和 macOS 构建运行编号。同一次构建可填相同编号。工作流检查来源仓库、主分支、原生任务状态、程序源码和构建产物 SHA-256，随后组装并上传到草稿。公开发布仍由维护者执行。
