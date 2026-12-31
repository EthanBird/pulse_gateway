# Pulse v0.3.1 验证指南

本文介绍如何验证 C11 网关、管理台与发行包。各平台的实际构建状态以对应提交的 [Actions 运行记录](https://github.com/EthanBird/pulse_gateway/actions)为准。性能实验及复测方法见[HTTP 与 WebSocket 性能对比](performance.md)。旧版验证记录可在 [v0.2.1 文档](https://github.com/EthanBird/pulse_gateway/blob/v0.2.1/docs/verification.md)查阅。

[Linux 和 Windows 原生构建](https://github.com/EthanBird/pulse_gateway/actions/runs/52990389477) · [systemd 安装与重启](https://github.com/EthanBird/pulse_gateway/actions/runs/52990271437) · [压力与升级验证](https://github.com/EthanBird/pulse_gateway/actions/runs/52990847454)

各平台以同一份 [1985771 源码](https://github.com/EthanBird/pulse_gateway/commit/198577195642b88eb8d3bfc65619792c9be32a9c) 构建。可单独查看 [Windows x64](https://github.com/EthanBird/pulse_gateway/actions/runs/52990389477/job/164071265637)、[Linux x86-64](https://github.com/EthanBird/pulse_gateway/actions/runs/52990389477/job/164071266510)、[Linux ARM64](https://github.com/EthanBird/pulse_gateway/actions/runs/52990389477/job/164071265639) 和 [macOS ARM64](https://github.com/EthanBird/pulse_gateway/actions/runs/52989919893/job/164069686648) 的原生任务。首次 Windows 桌面模拟登录等待回调页面时超时。同一提交重新构建后，桌面登录、管理台和协议回归均通过，没有延长超时或移除断言。

## 本机构建与测试

在仓库根目录执行。先按 [跨平台构建](../README.md#跨平台构建)安装 C11、CMake、Clang、wasm-ld、OpenSSL 和带 WebSocket 支持的 libcurl。以下示例使用 Python 3.12+。推理策略测试还需要 Node.js 20+，无需安装 npm 包。如果已经运行过 `build.py`，可复用生成的 `build/native`。

### Linux 和 macOS

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r tests/requirements.txt
python -m playwright install chromium
python build.py
cmake --build build/native --config Release --target adapter_tests pulse_identity_fixture --parallel 2
./build/pulse --version
./build/adapter_tests
python tests/integration.py
python tests/http_regression.py
python tests/catalog.py
python tests/providers.py
python tests/oauth.py --exe build/pulse_identity_fixture
python tests/desktop_login.py build/pulse_identity_fixture
python tests/ui.py
python tests/demo_cleanup.py
python tests/model_discovery.py
python tests/reasoning.py
python tests/routing_ui.py
```

macOS 如果使用 Homebrew 的 curl 和 OpenSSL，首次执行 `python build.py` 时追加 `"-DCMAKE_PREFIX_PATH=$(brew --prefix curl);$(brew --prefix openssl@3)"`。Linux 精简系统可用 `python -m playwright install --with-deps chromium` 安装浏览器所需的系统依赖。

### Windows x64

使用 x64 Developer PowerShell。按 README 配置 LLVM 和 vcpkg 路径并安装依赖库。以下命令直接调用虚拟环境的 Python，便于在未启用 PowerShell 激活脚本的环境中运行。

```powershell
python -m venv .venv
$py = ".\.venv\Scripts\python.exe"
& $py -m pip install -r tests/requirements.txt
& $py -m playwright install chromium
& $py build.py "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
cmake --build build/native --config Release --target adapter_tests pulse_identity_fixture --parallel 2
.\build\pulse.exe --version
.\build\adapter_tests.exe
& $py tests/integration.py
& $py tests/http_regression.py
& $py tests/catalog.py
& $py tests/providers.py
& $py tests/oauth.py --exe build/pulse_identity_fixture.exe
& $py tests/desktop_login.py build/pulse_identity_fixture.exe
& $py tests/ui.py
& $py tests/demo_cleanup.py
& $py tests/model_discovery.py
& $py tests/reasoning.py
& $py tests/routing_ui.py
```

### 测试范围

| 入口 | 验证内容 |
| --- | --- |
| [adapter_tests](../tests/adapters.c) | C11 离线协议转换。用本地函数替代网络收发，检查 Codex、Agy 和 Anthropic 的历史消息、工具参数、图片、用量、长 SSE 聚合、错误脱敏和不完整事件流 |
| [demo_cleanup.py](../tests/demo_cleanup.py) | 单删、批量删除、关联规则清理、空配置和增量恢复，保留真实上游及凭据 |
| [model_discovery.py](../tests/model_discovery.py) | 并发目录同步、超时与冲突保护、配置重启、同名模型路由和转发一致性 |
| [reasoning.py](../tests/reasoning.py) 和 [routing_ui.py](../tests/routing_ui.py) | 不同模型的档位与请求体、跨宽度布局、复制和快捷发送、别名与实际上游的联动，测试只使用本地数据 |
| [upgrade.py](../tests/upgrade.py) | 启动 v0.3.0 保存模拟上游密钥，再以同一用户启动 C11 版，检查目录发现、脱敏及凭据兼容。Windows 覆盖 DPAPI。使用 `python tests/upgrade.py --previous 旧程序路径`，无需真实账号 |
| [stress.py](../tests/stress.py) | 两个 HTTP 工作线程接入 154 条 WebSocket，拆分帧与 12 MiB 双向背压，旧连接存活期间的配置编辑、密钥轮换与回滚。独立执行 `python tests/stress.py`，也可运行[跨平台压力测试](../.github/workflows/stress.yml) |
| [integration.py](../tests/integration.py) | 本地 HTTP 和 WebSocket 模拟上游、鉴权、CIDR、会话、别名、模型合并、SSE 首段与折叠、429、统计、热重载与管理台写入 |
| [http_regression.py](../tests/http_regression.py) | 通过原始 TCP 连接检查长连接调度、流水线、HEAD、分块、分片上传、截断与请求大小限制。还会在同一个管理连接上查询 Agy 状态，等待 3.25 秒后获取演示目录，同时检查普通代理连接的空闲超时 |
| [catalog.py](../tests/catalog.py) | 离线核对模板、别名、认证方式和协议端点。可附加 jcode 检出目录进行源数据比对 |
| [providers.py](../tests/providers.py) | 直接密钥、环境变量、地址变更后的密钥清除、四种 HTTP 认证方式、模型发现、Anthropic 原生与转换请求、拆分 UTF-8 的流式响应 |
| [oauth.py](../tests/oauth.py) | PKCE、回调校验、重放拒绝、端口冲突、令牌轮换与注销、Codex 目录可见性和并发刷新、失败后的缓存保留 |
| [desktop_login.py](../tests/desktop_login.py) 与 [ui.py](../tests/ui.py) | 在 Chromium 内操作嵌入式管理台，覆盖模拟登录、回调、重新获取模型、上游编辑、路由、访问密钥、日志、统计和手机布局 |

OAuth 和桌面登录用例需依次运行。请先释放本机回环端口 1455、51121。`tests/oauth.py` 会主动占用 51121 来检查 Agy 的端口回退。两个脚本都必须使用 `pulse_identity_fixture`，该目标通过 `PULSE_TEST_IDENTITY` 将固定的身份服务地址转到测试进程启动的本机模拟服务。**请勿将该测试程序部署或打包**。生产程序和测试程序各自独立，模拟登录无需提供真实服务商账号，无法验证线上订阅权益、配额或计费。

## 与原版 Rust 网关做协议比对

[tests/compat.py](../tests/compat.py) 使用 [zane-i/llm-gateway-rs v1.0.1](https://github.com/zane-i/llm-gateway-rs/tree/a88187798a657031eeb319a3af51d40ff66a3ae0) 的测试脚本。准备 Rust stable 和 Cargo，在已激活的 Python 虚拟环境中执行。下例适用于 Linux 或 macOS，需要一个尚未使用的 `../rustgw` 目录。

```sh
git clone --depth 1 --branch v1.0.1 https://github.com/zane-i/llm-gateway-rs.git ../rustgw
test "$(git -C ../rustgw rev-parse HEAD)" = a88187798a657031eeb319a3af51d40ff66a3ae0 &&
  (cd ../rustgw && cargo build --locked --bin rustgw) &&
  python tests/compat.py ../rustgw
```

脚本在临时目录运行上游的 HTTP 桥接与直接 WebSocket 测试，涉及增量续传、逐回合统计、失败回合和缺失 reasoning 项。仅当 `../rustgw/target/debug/rustgw` 存在时才会执行 `semantic_diff.py`，Windows 的程序名带 `.exe`。为这一步预留 18601 至 18608、19992 和 19993 端口，并检查输出中的 `SEMANTIC_DIFF_OK`。差分结论仅适用于相应样本。

## 平台与发行包

1. 在 `main` 或 `pure-c` 分支手动运行 [Native release builds](../.github/workflows/portability.yml)。Linux x86-64 和 ARM64 在 Alpine 上链接 musl 静态包，macOS ARM64 静态链接 libcurl 与 OpenSSL，Windows x64 使用 MSVC 和 vcpkg。构建流程检查发布程序中未包含测试专用地址重定向，并运行 HTTP、WebSocket、模板、上游和连接回归。Windows 任务还运行 C11 协议用例及浏览器登录测试。
2. 使用同一分支的构建编号运行 [Test systemd installation](../.github/workflows/service.yml)。该工作流在两个 Linux 架构的独立运行器中验证安装、鉴权、启动、重启和重复安装保护。安装步骤见[部署指南](../deploy/README.md)。
3. 复建压缩包时，将四份原始 Actions ZIP 放到 `build/artifacts/`，文件名分别为 `pulse-linux-x86_64.zip`、`pulse-linux-arm64.zip`、`pulse-macos-arm64.zip` 和 `pulse-windows-x86_64.zip`。执行 `python tools/package.py`，检查 `build/dist/` 中的发行包与 `SHA256SUMS.txt`。版本取自 [VERSION](../VERSION)，打包脚本会拒绝测试专用可执行文件和旧版网关 DLL。
4. 正式打包使用 `main` 分支的构建。维护者先创建与 `VERSION` 一致的 Release 草稿，例如 `v0.3.1`。在 [Assemble release draft](../.github/workflows/package.yml) 中填入 Linux 与 Windows 的构建编号和 macOS 构建编号。同一次构建可填相同编号。如 Apple 运行器排队，可将 Apple 编号填为 `defer`，先打包已通过校验的 Linux、Windows 完整包与 Windows 升级包。工作流核对来源、源码、目标任务状态和产物 SHA-256，上传到现有草稿。发布由维护者另行执行。

需要在同一台机器上复测时，使用与当前分支、提交完全匹配的构建编号运行[性能工作流](../.github/workflows/benchmark.yml)。Linux 与 Windows 分开运行，每个平台依次测量原版 rustgw 和 Pulse 的 HTTP 与 WebSocket 请求。详见[性能文档](performance.md)。
