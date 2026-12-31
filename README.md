# Pulse · C11 大模型网关

> **原项目 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs)** · [MIT 许可](https://github.com/zane-i/llm-gateway-rs/blob/a88187798a657031eeb319a3af51d40ff66a3ae0/LICENSE)
>
> 感谢 [zane-i](https://github.com/zane-i) 开源 Rust 网关和协议测试。Pulse 以原项目的 [a881877](https://github.com/zane-i/llm-gateway-rs/tree/a88187798a657031eeb319a3af51d40ff66a3ae0) 为兼容性基线，用 C11 实现网关，并加入内置 Web 管理台。

上游目录参考 [1jehuang/jcode](https://github.com/1jehuang/jcode) 的登录入口和模型元数据。Pulse 收录 jcode 的 55 个模型服务，另列 Agy 直连、MiniMax 中国站和 Azure Entra ID 三种接法。58 个模板中 49 个支持直接配置，9 个需要[外部桥接](docs/provider-catalog.md)。

Pulse 为多个模型服务提供统一的 OpenAI 兼容入口。你可以在管理台配置上游和模型路由、签发访问密钥、调试请求、查看流量与延迟。

**v0.3.2** 的网关、协议适配和管理 API 全部使用 C11。图表计算模块也由 C 编译成 WebAssembly，与 HTML、CSS、JavaScript、字体和图标一起嵌入程序。运行发行包只需启动网关进程。

[下载各平台运行包](https://github.com/EthanBird/pulse_gateway/releases) · [安装和服务器部署](deploy/README.md) · [兼容性测试](docs/verification.md) · [Windows 与 Linux 压测](docs/performance.md) · [Windows 11 三方复测](docs/windows-8745h.md)

![Pulse 管理台，显示本地演示数据](docs/dashboard.png)

[手机布局](docs/mobile.png) · [真实上游示例](config.example.json)

## 启动

从 [Releases](https://github.com/EthanBird/pulse_gateway/releases) 选择与系统和 CPU 对应的发行包，核对同一版本的 `SHA256SUMS.txt` 后解压。已有安装请先看[升级与回滚](deploy/README.md#升级与回滚)。首次体验可在解压目录中运行以下命令。

| 使用场景 | 启动方式 |
| --- | --- |
| Linux、macOS 本机体验 | `./pulse --config config.json` |
| Windows PowerShell | `.\pulse.exe --config config.json` |
| Ubuntu 服务器 | `sudo python3 -I install.py` 安装 [systemd 服务](deploy/README.md#ubuntu-服务器安装)，仅监听回环并自动生成管理令牌和客户端密钥 |

Linux 发行包采用静态链接，访问 HTTPS 上游时系统应安装 CA 证书。macOS 包使用本地签名，未经 Apple 公证。Windows 包附带依赖 DLL，请将它们与新版 EXE 保存在同一目录。若缺少 MSVC 运行库请按[运行说明](deploy/README.md)安装。

### 从源码启动

按[跨平台构建](#跨平台构建)准备依赖后，在 v0.3.2 源码目录运行。以下命令适用于 Linux 和 macOS。

```sh
python3 build.py
./build/pulse --version
./build/pulse --config config.json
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
3. 保存上游后，打开「模型路由」查找模型。支持从列表直接添加别名或指定上游调试。「请求调试」会展示实际目标和模型支持的推理选项。真实上游可能计费。该页经管理员会话测试路由。客户端密钥鉴权请再用普通 API 请求验证。
4. 在「访问密钥」创建客户端密钥，明文只显示一次。第一把密钥创建后，推理和统计接口立即要求 `Authorization: Bearer …` 或 `x-api-key`。可为每把密钥设置 IP/CIDR 和过期时间。撤销最后一把密钥前须先创建替代密钥，以免意外变成开放网关。
5. 客户端使用 `OPENAI_BASE_URL=http://127.0.0.1:8126/v1` 和本地网关密钥。绑定特定上游可改为 `http://127.0.0.1:8126/p/primary/v1`。

### 模型发现与调试

- 「上游管理」支持置顶、按启用状态筛选、按地址和模型搜索。置顶偏好仅在当前浏览器保存上游名。「清除 Demo」经确认后移除所有 `demo://` 上游及关联别名和前缀规则，保留真实上游。清空后仍可在管理台添加新上游。
- 新增上游默认开启「自动同步模型」。保存后、进入「模型路由」或「请求调试」时按需读取目录。管理台最多同时查询 3 个上游，成功结果在当前页面会话中可复用 5 分钟。点击「重新检测」可立即更新。关闭管理台后不会定时访问模型服务。
- 只有开启 `auto_models: true` 的上游会把成功获取的模型 ID 写回配置，程序重启后可直接使用。空目录、超时或超过 4096 项时保留原有配置。手动改选模型会关闭自动同步。旧配置保留手动选择，检测到的其他模型仍可用于创建别名和指定上游调试。
- 既有别名、显式上游和前缀规则优先。随后按完整模型 ID 查找已启用的上游。同名时若默认上游也提供该模型，就使用默认上游，否则返回 HTTP 409，请用 `上游名/模型ID` 或别名。未知模型沿用默认上游。网关在配置更新时建索引，转发请求时不拉取目录。
- 「请求调试」中选择「自动路由」可验证别名或前缀。手动指定上游会直接使用输入的模型 ID。推理强度优先参考实时目录，再使用已知厂商规则。选择默认或没有已知档位时不添加推理字段。支持 Ctrl / ⌘ + Enter 发送，成功后可在回答与原始 JSON 间切换或复制。

![从上游模板中选择登录方式](docs/providers.png)

直输的密钥、OAuth 应用和令牌保存在配置文件旁的 `<配置文件名>.pulse-secrets/`。迁移和备份须同时保护该目录。Unix 依靠文件所有者和目录权限隔离，Windows 使用当前用户的 DPAPI。更换地址会移除原密钥和高级覆盖字段。登录令牌仅用于固定的 OAuth 服务端点。

使用 [config.example.json](config.example.json) 前，先给网关进程设置 `PULSE_UP_OPENAI`，并在配置文件旁的 `keys/developer.sha256` 写入客户端密钥的 64 位十六进制 SHA-256 摘要。示例的 `fast` 别名指向本机 `11434` 端口。配置文件支持 `env:NAME`、`${NAME}`、`file:PATH` 和旧式明文密钥，优先使用密钥引用和客户端摘要。相对文件路径从配置文件所在目录解析。更换进程环境需要重启，文件引用支持热更新。

## 访问控制

- 默认管理 API 只接受本机来源与本机 Host，并检查 Origin 和 `X-Pulse-UI: 1`。本机的其他进程仍可能发起管理请求。共享机器请设置高强度 `PULSE_ADMIN_TOKEN` 并重启，此后本机和远端管理员均须登录。浏览器把令牌保存在当前标签页 sessionStorage。
- 管理员可以改上游地址、访问内部网络和发放客户端密钥。只向可信运维人员开放管理入口。不要把管理令牌用作推理密钥。
- 若要远程使用，先配置管理员令牌和非空客户端密钥，再经受控网络或带 TLS 的反向代理访问。前端监听使用 HTTP，HTTPS/WSS 出站证书校验由 libcurl 执行。**不要直接暴露到公网**。反向代理应保留 Host，限制管理入口。来源 IP 使用 TCP 对端，不信任 X-Forwarded-For。
- 进程内保存活跃配置和必要的会话历史。请求和回复正文不写入日志或磁盘。HTTP 桥接池最多 32 个空闲会话，90 秒过期，单会话续传基线小于 4 MiB。上游地址、路径和别名等可在界面显示，请避免在其中放置密钥。

## API 与兼容范围

| 入口 | 行为 |
| --- | --- |
| `/p/<name>/…`、`/providers/<name>/…` | 固定上游。普通透传保留查询参数和请求体中的模型名。已知长度的大请求可流式上传，协议转换先读取完整请求体 |
| `/v1/chat/completions` 及 `/v1/*` | 别名、provider/model、模型名前缀、已配置的精确模型 ID、默认上游。仅改名时替换 JSON 的 model 值。支持上游代理、HTTP/1.1、静态头和会话头 |
| `/v1/models` | 默认优先返回别名与 `models_publish`。设置 `models_include_upstream: true` 可合并静态清单、已登录订阅的目录或实时查询结果 |
| `/v1/responses` | 支持普通 HTTP。上游配置了 `ws_base_url` 或 `ws_path` 时可直接升级 WebSocket。启用 `ws_http_bridge` 后，符合条件的 HTTP 请求可复用上游 WS，历史前缀匹配时发送 `previous_response_id` 与新增输入 |
| `/healthz` | 无鉴权健康检查、运行时间、活动数、配置版本与最近一次加载状态 |
| `/stats`、`/stats.json`、`/stats.txt` | 通过 `stats.enabled` 控制。省略 `stats` 时关闭，演示配置已开启。按客户端、上游、模型、协议汇总，保留最近 256 条请求。`DELETE /stats/reset` 清空内存统计 |
| `/admin/providers/sync`、`/admin/resolve` | 同步已开启自动发现的模型目录，或仅解析路由。均需管理员权限 |
| `/admin/providers/test`、`/admin/providers/detect`、`/admin/oauth/*` | 查询已保存上游的模型、检测允许的变量名、发起或完成登录、注销。均需管理员权限 |
| `/admin/state`、`/admin/edit`、`/admin/probe`、`/admin/reset` | 脱敏状态、配置更新、聊天调试、统计重置，独立管理员权限 |

协议适配器为 Codex、Agy 和 Anthropic 提供单候选 Chat Completions 转换。Codex 还支持 HTTP Responses，Anthropic 支持原生 `/v1/messages`。订阅适配器只使用固定的 HTTP 服务端点。工具调用、图片及流式回复的支持范围见[上游协议说明](docs/provider-catalog.md)。

配置文件上限为 4 MiB，默认每 5 秒重新校验一次，演示配置为 3 秒。`reload_secs: 0` 可禁用轮询。管理台保存时先校验，再原子替换文件并发布快照。校验失败会保留当前配置。更改监听地址或端口后要重启。已建立的 WebSocket 沿用握手时的配置。

管理请求体上限为 1 MiB。需要完整读取的推理请求体上限为 64 MiB。普通路由默认仅对 8 MiB 以内的请求做模型探测和改写，可调整 `max_rewrite_bytes`。固定上游的透传请求有明确的 `Content-Length` 且超过 48 KiB 时可流式上传。一般 HTTP 模型目录与非流式响应折叠的缓冲上限为 16 MiB。

当前版本覆盖主链路。尚未移植原版全部功能，尤其是自动模型分级及冷却、跨时段的别名会话记忆、统计快照及价格结算、DNS 回退、通用模型目录缓存、部分指纹工具规则和复杂多选工具调用的 SSE 折叠。高级配置迁移前请逐项核对，未知字段可能被忽略。

## 并发与性能

直接启动时，Pulse 根据可用 CPU 选择 4 至 8 个 HTTP 工作线程。Linux 还会检查 cgroup v2 的 CPU 配额。可通过 `--threads N` 指定 1 至 1024 个线程。附带的 systemd 服务沿用自动选择，旧版已安装的服务则仍可能显式指定 32 个线程。SSE 和 HTTP 转 WebSocket 的桥接请求会占用 HTTP 工作线程，请为管理台和普通请求留出容量。直接升级的 WebSocket 在握手后交给独立的事件循环，多个连接共享一个线程。

[性能对比与复测方法](docs/performance.md)说明如何在同一台机器上比较 Pulse 与 rustgw 的 HTTP 和 WebSocket 负载。压测器位于 [tests/bench](tests/bench/)，使用临时配置和回环模拟上游。吞吐和延迟受 CPU 配额、并发、统计开关和请求体大小影响。

## 跨平台构建

使用 C11 编译器、Python 3.12+、CMake 3.20+、OpenSSL 开发库和支持 `ws`、`wss` 的 libcurl 8.13+。图表模块需要支持 wasm32 目标的 Clang 和 `wasm-ld`。若两者不在 PATH 中，可设置 `WASM_CC` 和 `WASM_LD` 指向相应可执行文件。

[build.py](build.py) 下载并校验固定版本的 CivetWeb 1.16、cJSON 1.7.19 和 picohttpparser。离线构建可按脚本中的 SHA-256 预备 `build/server.tar.gz`、`build/cdeps/cjson.tgz` 和 `build/cdeps/pico.tgz`。完整构建会生成 `build/pulse` 或 `build/pulse.exe`。`--core-only` 仅准备源码依赖、WebAssembly 和静态资源，用于自定义链接流程。

### Linux x86-64 与 ARM64

以下示例适用于 Debian 13。其他发行版请先检查软件源中的 libcurl 版本和协议支持。发行包使用 [Alpine 与 musl 静态链接流程](tools/unix-release.sh)，本地 CMake 构建使用系统开发库。

```sh
sudo apt-get update
sudo apt-get install build-essential python3 cmake clang lld libssl-dev libcurl4-openssl-dev ca-certificates
python3 build.py
./build/pulse --config config.json
```

### macOS Apple Silicon

安装 Xcode Command Line Tools 及 Homebrew 后运行。发行构建的部署目标为 macOS 15，系统兼容性还受所链接依赖的最低版本限制。

```sh
brew install python llvm lld cmake curl openssl@3
export PATH="$(brew --prefix llvm)/bin:$(brew --prefix lld)/bin:$PATH"
python3 build.py "-DCMAKE_PREFIX_PATH=$(brew --prefix curl);$(brew --prefix openssl@3)"
./build/pulse --config config.json
```

### Windows x64

安装支持 C11 原子操作的较新 MSVC、Windows SDK、Python、CMake、LLVM 和 vcpkg。在 x64 Developer PowerShell 中确认可运行 `clang.exe`、`wasm-ld.exe` 和 `vcpkg`。将 `VCPKG_ROOT` 设为自己的 vcpkg 安装目录。

```powershell
vcpkg install "curl[websockets]:x64-windows" openssl:x64-windows
python build.py "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
.\build\pulse.exe --version
.\build\pulse.exe --config config.json
```

[跨平台构建工作流](.github/workflows/portability.yml)使用 Linux x86-64、Linux ARM64、macOS ARM64 和 Windows x64 原生运行器。详见[协议回归、登录模拟和打包验证](docs/verification.md)。

## 代码位置

- [native](native/) 包含 HTTP 服务和连接调度、路由、配置快照、鉴权、管理 API、统计和订阅登录。[adapters.c](native/adapters.c) 处理协议及 SSE 转换，[ws.c](native/ws.c) 处理 WebSocket 中继、桥接和续传。
- [graphics/visual.c](graphics/visual.c) 在浏览器端计算曲线和时间桶。[web](web/) 包含管理台和上游模板。统计开启后，网关按 15 秒聚合最近 24 小时的数据，重启后清空。
- [tests](tests/) 包含 C11 离线协议用例、Python 集成与浏览器测试和独立的 Rust 压测器。

## 许可

Pulse 采用 [MIT 许可](LICENSE)，保留原项目 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs) 的版权声明。字体、图标、CivetWeb、cJSON、picohttpparser 及其他依赖的许可见 [licenses](licenses/)。
