# Pulse · Blood 大模型网关

> **原项目 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs)** · [MIT 许可](https://github.com/zane-i/llm-gateway-rs/blob/a88187798a657031eeb319a3af51d40ff66a3ae0/LICENSE)
>
> 感谢 [zane-i](https://github.com/zane-i) 开源 Rust 网关和协议测试。Pulse 以原项目的 [a881877](https://github.com/zane-i/llm-gateway-rs/tree/a88187798a657031eeb319a3af51d40ff66a3ae0) 为兼容性基线，用 [Blood](https://github.com/anomalyco/blood) 重写网关核心，并加入内置 Web 管理台。

上游目录参考 [1jehuang/jcode](https://github.com/1jehuang/jcode) 的登录入口和模型元数据。Pulse 收录 jcode 的 55 个模型服务，另列 Agy 直连、MiniMax 中国站和 Azure Entra ID 三种接法。58 个模板中 49 个支持直接配置，9 个需要[外部桥接](docs/provider-catalog.md)。

Pulse 为多个模型服务提供统一的 OpenAI 兼容入口。你可以在管理台配置上游和模型路由、签发访问密钥、调试请求、查看流量与延迟。

Blood 负责推理接口、路由、鉴权、配置校验、管理 API、SSE 转换和 WebSocket 续传。管理台的图表计算由 Blood 编译成 WebAssembly，与前端资源一起嵌入网关。部署时无需运行原版 rustgw、Python 或 Node 服务。

[下载各平台运行包](https://github.com/EthanBird/pulse_gateway/releases/latest) · [安装和服务器部署](deploy/README.md) · [兼容性测试](docs/verification.md) · [Windows 与 Linux 压测](docs/performance.md)

![Pulse 管理台，显示本地演示数据](docs/dashboard.png)

[手机布局](docs/mobile.png) · [真实上游示例](config.example.json)

## 启动

在 [Releases](https://github.com/EthanBird/pulse_gateway/releases/latest) 下载与系统和 CPU 对应的压缩包，核对 SHA256SUMS.txt 并完整解压。在解压目录中运行以下命令。

| 使用场景 | 启动方式 |
| --- | --- |
| Linux、macOS 本机体验 | `./pulse --config config.json` |
| Windows PowerShell | `.\pulse.exe --config config.json` |
| Ubuntu 服务器 | `sudo python3 -I install.py` 安装 [systemd 服务](deploy/README.md#ubuntu-服务器安装)，仅监听回环并自动生成管理令牌和客户端密钥 |

Linux 发行包采用静态链接，访问 HTTPS 上游时系统应安装 CA 证书。macOS 包使用本地签名，未经 Apple 公证。Windows 包附带应用 DLL，若缺少 MSVC 运行库请按[运行说明](deploy/README.md)安装。

### 从源码启动

下面的命令适用于 Debian 13 x86-64。请先按[跨平台构建](#跨平台构建)准备依赖。

```sh
git clone https://github.com/EthanBird/pulse_gateway.git
cd pulse_gateway
python3 build.py
./build/pulse --config config.json --threads 32
```

构建脚本首次运行会复制 [demo.json](demo.json) 到被 Git 忽略的 config.json，已有配置保持原样。浏览器打开 [本机管理台](http://127.0.0.1:8126/) 或 `/panel/`。默认只监听回环，演示上游均使用内置响应，不会向模型服务发送网络请求。概览标有「演示数据」时，指标和拓扑使用预设样本。点击标签切换成实际流量。请求日志始终显示经过网关的请求。接入真实地址会自动关闭样本视图。

```sh
curl http://127.0.0.1:8126/healthz
curl http://127.0.0.1:8126/v1/models
curl http://127.0.0.1:8126/v1/chat/completions \
  -H 'Content-Type: application/json' \
  -d '{"model":"fast","messages":[{"role":"user","content":"Hello"}],"stream":true}'
```

## 接入真实模型

1. 打开「上游管理」添加上游，按厂商、别名或模型 ID 搜索。模板会预填地址、协议、认证头和模型示例。保存前请核对目标域名。
2. 选择一种认证方式。API 密钥可直接输入，也可引用网关进程中的 `PULSE_UP_` 环境变量。管理台会识别模板对应的已配置变量，只显示名称。OpenAI Codex 或 Agy 用户可在新窗口授权，账号连接后保存上游。Agy 需要有权访问 Antigravity 的 Google OAuth 桌面客户端，首次可导入应用 JSON。详见[厂商目录、登录及回调说明](docs/provider-catalog.md)。保存后从编辑窗口点击「获取模型」可刷新模型列表。
3. 在「模型路由」设置前缀和别名，再到「请求调试」发送一条消息。真实上游可能计费。该页经管理员会话测试路由。客户端密钥鉴权请再用普通 API 请求验证。
4. 在「访问密钥」创建客户端密钥，明文只显示一次。第一把密钥创建后，推理和统计接口立即要求 `Authorization: Bearer …` 或 `x-api-key`。可为每把密钥设置 IP/CIDR 和过期时间。撤销最后一把密钥前须先创建替代密钥，以免意外变成开放网关。
5. 客户端使用 `OPENAI_BASE_URL=http://127.0.0.1:8126/v1` 和本地网关密钥。绑定特定上游可改为 `http://127.0.0.1:8126/p/primary/v1`。

![从上游模板中选择登录方式](docs/providers.png)

直输的密钥、OAuth 应用和令牌保存在配置文件旁的 `<配置文件名>.pulse-secrets/`。迁移和备份须同时保护该目录。Unix 依靠文件所有者和目录权限隔离，Windows 使用当前用户的 DPAPI。更换地址会移除原密钥和高级覆盖字段。登录令牌仅用于固定的 OAuth 服务端点。

[config.example.json](config.example.json) 是独立示例。运行它前还需在配置文件相对路径 `keys/developer.sha256` 写入客户端密钥的 64 位十六进制 SHA-256 摘要。配置文件支持上游和客户端凭据的 `env:NAME`、`${NAME}`、`file:PATH`，也兼容原版的旧式明文 key。优先使用密钥引用和客户端摘要。更换进程环境需要重启，文件引用支持热更新。

## 访问控制

- 默认管理 API 只接受本机来源与本机 Host，并检查 Origin 和 `X-Pulse-UI: 1`。本机的其他进程仍可能发起管理请求。共享机器请设置高强度 `PULSE_ADMIN_TOKEN` 并重启，此后本机和远端管理员均须登录。浏览器把令牌保存在当前标签页 sessionStorage。
- 管理员可以改上游地址、访问内部网络和发放客户端密钥。只向可信运维人员开放管理入口。不要把管理令牌用作推理密钥。
- 若要远程使用，先配置管理员令牌和非空客户端密钥，再经受控网络或带 TLS 的反向代理访问。前端监听使用 HTTP，HTTPS/WSS 出站证书校验由 libcurl 执行。**不要直接暴露到公网**。反向代理应保留 Host，限制管理入口。来源 IP 使用 TCP 对端，不信任 X-Forwarded-For。
- 进程内保存活跃配置和必要的会话历史。请求和回复正文不写入日志或磁盘。HTTP 桥接池最多 32 个空闲会话，90 秒过期，单会话续传基线小于 4 MiB。上游地址、路径和别名等可在界面显示，请避免在其中放置密钥。

## API 与兼容范围

| 入口 | 行为 |
| --- | --- |
| `/p/<name>/…`、`/providers/<name>/…` | 固定上游。协议转换会先读取请求体。透传模式下已完整预读的短 POST 可直接转发，其余已知长度请求体流式上传，路径保留查询参数，普通推理请求体不做模型改写 |
| `/v1/chat/completions` 及 `/v1/*` | 别名、provider/model、模型名前缀、默认上游。仅改名时替换 JSON 的 model 值。支持上游代理、HTTP/1.1、静态头和会话头 |
| `/v1/models` | 静态清单、别名、发布清单、实时目录与过滤。精选模式按需设置 models_include_upstream |
| `/v1/responses` | 普通 HTTP、直接升级 WebSocket，或配置 ws_http_bridge 与 ws_base_url 后复用上游 WS。验证历史前缀，安全时发送 previous_response_id 与新增输入 |
| `/healthz` | 无鉴权健康检查、运行时间、活动数、配置版本与最近一次加载状态 |
| `/stats`、`/stats.json`、`/stats.txt` | 由 stats.enabled 开启，默认关闭。按客户端、上游、模型、协议汇总，保留最近 256 条请求。DELETE /stats/reset 清空内存统计 |
| `/admin/providers/test`、`/admin/providers/detect`、`/admin/oauth/*` | 查询已保存上游的模型、检测允许的变量名、发起或完成登录、注销。均需管理员权限 |
| `/admin/state`、`/admin/edit`、`/admin/probe`、`/admin/reset` | 脱敏状态、配置更新、聊天调试、统计重置，独立管理员权限 |

配置默认每 5 秒重新校验，`reload_secs: 0` 可禁用轮询。管理台保存时先校验，再原子替换文件并发布快照。错误配置保留前一版。监听地址和端口变更需要重启。已建立的 WebSocket 继续使用握手时的配置。普通解析请求最大 64 MiB，默认超过 8 MiB 跳过模型探测。实时目录和非流式 SSE 折叠缓冲上限为 16 MiB。

当前版本覆盖主链路。尚未移植原版全部功能，尤其是自动模型分级及冷却、跨时段的别名会话记忆、统计快照及价格结算、DNS 回退、模型目录缓存、部分指纹工具规则和复杂多选工具调用的 SSE 折叠。高级配置迁移前请逐项核对，未知字段可能被忽略。Blood 本身仍处于 pre-alpha。

## 性能与复测

Pulse 在载入配置时建立上游索引。推理路径借用 Blood 快照中的值，HTTP 别名替换只定位顶层 `model`，将前后原始字节和新值分段送给 libcurl。上游返回 SSE 时才检查是否需要折叠事件。统计开启时记录数值，管理台查询时再格式化 JSON。

- [端到端压测](docs/performance.md) 在同一台机器上比较发行包，记录每请求 CPU、实际收到响应的客户端数和尾延迟。
- [核心微基准](tests/corebench/) 用同一组编译选项比较 Blood 源码，单独测量路由、鉴权分支、改写和统计开销。Linux 可额外[训练 PGO 构建](tests/corebench/README.md#可选的-linux-pgo-构建)，训练数据不进入通用发行包。
- [复测工具](tests/bench/) 允许指定 `--threads`、并发数、统计开关、预热和采样时间，只使用回环地址及临时配置。

## 跨平台构建

共同依赖为 Blood 0.0.28、Clang 16+、wasm-ld、CMake 3.20+、C++17、Python 3.12+、OpenSSL 开发包和支持 ws/wss 的 libcurl 8.13+。用 `curl -V` 确认协议。首次构建下载 CivetWeb 1.16 和 nlohmann/json 3.12.0 单头文件，分别校验 SHA-256。[构建脚本](tools/civet.py) 在副本中接入[连接调度逻辑](native/keepalive.inc)，若上游源码与预期不符则中止。离线构建可预先将对应归档和头文件放在 `build/server.tar.gz` 和 `build/pulse_json.hpp`。发行版核心默认使用 `BLOOD_CPU=generic`、`--opt 3` 和 `--lto full`。只在本机使用时可设置 `BLOOD_CPU=native` 复测，编译结果可能依赖当前 CPU 指令集。

| 目标 | 路径与验证情况 |
| --- | --- |
| Linux x86-64 | Debian 13 源码构建和 Ubuntu 24.04 静态包、systemd 服务测试通过。源码构建依赖包括 clang、lld、cmake、g++、libcurl4-openssl-dev、libssl-dev |
| Linux ARM64 | Ubuntu 24.04 ARM64 原生编译，HTTP、WebSocket 集成测试与 systemd 服务测试通过 |
| macOS Apple Silicon | macOS 26 原生构建和集成测试通过。虽然部署目标设置为 15，但 OpenSSL 来自 macOS 26，早期系统尚未验证。源码编译需要 Xcode 命令行工具 |
| Windows 10/11 x64 | Windows Server 2025 x64 上使用 MSVC 构建 EXE 和 Blood DLL，HTTP 和 WebSocket 集成测试通过。Blood Windows 支持处于实验阶段 |

macOS 安装 [Blood](https://github.com/anomalyco/blood) 后执行

```sh
brew install llvm lld cmake curl openssl@3
export PATH="$HOME/.blood/bin:$(brew --prefix llvm)/bin:$(brew --prefix lld)/bin:$PATH"
python3 build.py "-DCMAKE_PREFIX_PATH=$(brew --prefix curl);$(brew --prefix openssl@3)"
./build/pulse --config config.json
```

Windows 按 [Blood 官方指南](https://github.com/anomalyco/blood/blob/v0.0.28/docs/windows-bootstrap.md) 安装，并在 x64 Native Tools Developer PowerShell 中运行。请确保 LLVM 的 clang.exe、lld-link.exe、wasm-ld.exe、MSVC 的 lib.exe 以及 vcpkg 在路径中。

```powershell
vcpkg install "curl[websockets]:x64-windows" openssl:x64-windows
python build.py "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
.\build\pulse.exe --config config.json
```

Windows 运行时请保留同目录的 gateway.dll 和依赖 DLL。仓库内提供手动触发的 [跨平台工作流](.github/workflows/portability.yml)。已完成的验证见[测试记录](docs/verification.md)。

## 代码位置

- [src](src/) 包含鉴权、路由、配置、热更新策略、统计提取、协议转换及 Web 管理 API。Blood 的 JSON Cursor 用于字段定位，std.hot 保存线程私有的配置快照。
- [native](native/) 通过 Blood 的 C ABI 对接 C++17、CivetWeb、libcurl 和 OpenSSL，管理连接、文件替换、线程、WebSocket 池与内存计数器。HTTP/1.1 长连接可在请求之间轮换工作线程。进行中的上游请求、SSE 和 WebSocket 仍占用工作线程。默认 `--threads 32`，请为同时进行的流式会话、常规请求和管理入口预留容量。
- [graphics](graphics/) 用 Blood 编译 WebAssembly，计算实时曲线与时间桶。原生 HTML、CSS、JavaScript、字体和图标与 WASM 一起嵌入网关。界面每 3 秒读取状态，保留最近 24 小时的 15 秒汇总，模型分布取最近 256 条内的记录。拓扑显示最多五个上游，全部上游可在管理页操作。

## 许可

Pulse 采用 [MIT 许可](LICENSE)，保留原项目 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs) 的版权声明。Blood、字体、图标、CivetWeb 及发行包所用依赖的许可见 [licenses](licenses/)。
