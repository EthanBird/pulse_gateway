# Pulse · Blood 大模型网关

> **原项目 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs)** · [MIT 许可](https://github.com/zane-i/llm-gateway-rs/blob/a88187798a657031eeb319a3af51d40ff66a3ae0/LICENSE)
>
> 感谢 [zane-i](https://github.com/zane-i) 开源 Rust 网关和协议测试。Pulse 以原项目的 [a881877](https://github.com/zane-i/llm-gateway-rs/tree/a88187798a657031eeb319a3af51d40ff66a3ae0) 为兼容性基线，用 [Blood](https://github.com/anomalyco/blood) 重写网关核心，并加入内置 Web 管理台。

Pulse 为多个模型服务提供统一的 OpenAI 兼容入口。你可以在管理台配置上游和模型路由、签发访问密钥、调试请求、查看流量与延迟。

Blood 负责推理接口、路由、鉴权、配置校验、管理 API、SSE 转换和 WebSocket 续传。管理台的图表计算由 Blood 编译成 WebAssembly，与前端资源一起嵌入网关。部署时无需运行原版 rustgw、Python 或 Node 服务。

![Pulse 管理台，显示本地演示数据](docs/dashboard.png)

[手机布局](docs/mobile.png) · [测试与性能](docs/verification.md) · [真实上游示例](config.example.json)

## 启动

先按[跨平台构建](#跨平台构建)准备依赖。在 Debian 13 x86-64 上可直接从源码启动演示网关。

```sh
git clone https://github.com/EthanBird/pulse_gateway.git
cd pulse_gateway
python3 build.py
./build/pulse --config config.json --threads 32
```

若已下载 Linux x86-64 运行包，在解压目录执行 `./pulse --config config.json`。运行包使用 Debian 13 的动态库，要求带 WebSocket 的 libcurl 8.13+、libcrypto 3、glibc 和 libstdc++。

构建脚本首次运行会复制 [demo.json](demo.json) 到被 Git 忽略的 config.json，已有配置保持原样。浏览器打开 [本机管理台](http://127.0.0.1:8126/) 或 `/panel/`。默认只监听回环，演示上游均使用内置响应，不会向模型服务发送网络请求。概览标有「演示数据」时，指标和拓扑使用预设样本。点击标签切换成实际流量。请求日志始终显示经过网关的请求。接入真实地址会自动关闭样本视图。

```sh
curl http://127.0.0.1:8126/healthz
curl http://127.0.0.1:8126/v1/models
curl http://127.0.0.1:8126/v1/chat/completions \
  -H 'Content-Type: application/json' \
  -d '{"model":"fast","messages":[{"role":"user","content":"Hello"}],"stream":true}'
```

## 接入真实模型

1. 在启动进程前，通过环境或密钥管理器提供上游密钥，例如 `PULSE_UP_OPENAI`。可为每个上游指定不同的变量。切勿把真实凭据提交到仓库。
2. 打开「上游管理」，将演示地址改成实际的 OpenAI 兼容接口，例如 `https://api.openai.com/v1`。密钥栏填写 `env:PULSE_UP_OPENAI`。管理台只接受 `PULSE_UP_` 前缀的环境引用。修改地址会移除旧上游的凭据和高级字段。复杂配置请直接编辑 JSON。
3. 在「模型路由」设置前缀和别名，再到「请求调试」发送一条消息。真实上游可能计费。该页经管理员会话测试路由。客户端密钥鉴权请再用普通 API 请求验证。
4. 在「访问密钥」创建客户端密钥，明文只显示一次。第一把密钥创建后，推理和统计接口立即要求 `Authorization: Bearer …` 或 `x-api-key`。可为每把密钥设置 IP/CIDR 和过期时间。撤销最后一把密钥前须先创建替代密钥，以免意外变成开放网关。
5. 客户端使用 `OPENAI_BASE_URL=http://127.0.0.1:8126/v1` 和本地网关密钥。绑定特定上游可改为 `http://127.0.0.1:8126/p/primary/v1`。

[config.example.json](config.example.json) 是独立示例。运行它前还需在配置文件相对路径 `keys/developer.sha256` 写入客户端密钥的 64 位十六进制 SHA-256 摘要。配置文件支持上游和客户端凭据的 `env:NAME`、`${NAME}`、`file:PATH`，也兼容原版的旧式明文 key。优先使用密钥引用和客户端摘要。更换进程环境需要重启，文件引用支持热更新。

## 访问控制

- 默认管理 API 只接受本机来源与本机 Host，并检查 Origin 和 `X-Pulse-UI: 1`。本机的其他进程仍可能发起管理请求。共享机器请设置高强度 `PULSE_ADMIN_TOKEN` 并重启，此后本机和远端管理员均须登录。浏览器把令牌保存在当前标签页 sessionStorage。
- 管理员可以改上游地址、访问内部网络和发放客户端密钥。只向可信运维人员开放管理入口。不要把管理令牌用作推理密钥。
- 若要远程使用，先配置管理员令牌和非空客户端密钥，再经受控网络或带 TLS 的反向代理访问。前端监听使用 HTTP，HTTPS/WSS 出站证书校验由 libcurl 执行。**不要直接暴露到公网**。反向代理应保留 Host，限制管理入口。来源 IP 使用 TCP 对端，不信任 X-Forwarded-For。
- 进程内保存活跃配置和必要的会话历史。请求和回复正文不写入日志或磁盘。HTTP 桥接池最多 32 个空闲会话，90 秒过期，单会话续传基线小于 4 MiB。上游地址、路径和别名等可在界面显示，请避免在其中放置密钥。

## API 与兼容范围

| 入口 | 行为 |
| --- | --- |
| `/p/<name>/…`、`/providers/<name>/…` | 固定上游。已知长度的请求体直接流式上传，路径保留查询参数，普通推理请求体不做模型改写 |
| `/v1/chat/completions` 及 `/v1/*` | 别名、provider/model、模型名前缀、默认上游。仅改名时替换 JSON 的 model 值。支持上游代理、HTTP/1.1、静态头和会话头 |
| `/v1/models` | 静态清单、别名、发布清单、实时目录与过滤。精选模式按需设置 models_include_upstream |
| `/v1/responses` | 普通 HTTP、直接升级 WebSocket，或配置 ws_http_bridge 与 ws_base_url 后复用上游 WS。验证历史前缀，安全时发送 previous_response_id 与新增输入 |
| `/healthz` | 无鉴权健康检查、运行时间、活动数、配置版本与最近一次加载状态 |
| `/stats`、`/stats.json`、`/stats.txt` | 由 stats.enabled 开启，默认关闭。按客户端、上游、模型、协议汇总，保留最近 256 条请求。DELETE /stats/reset 清空内存统计 |
| `/admin/state`、`/admin/edit`、`/admin/probe`、`/admin/reset` | 脱敏状态、配置更新、聊天调试、统计重置，独立管理员权限 |

配置默认每 5 秒重新校验，`reload_secs: 0` 可禁用轮询。管理台保存时先校验，再原子替换文件并发布快照。错误配置保留前一版。监听地址和端口变更需要重启。已建立的 WebSocket 继续使用握手时的配置。普通解析请求最大 64 MiB，默认超过 8 MiB 跳过模型探测。实时目录和非流式 SSE 折叠缓冲上限为 16 MiB。

当前版本覆盖主链路。尚未移植原版全部功能，尤其是自动模型分级及冷却、跨时段的别名会话记忆、统计快照及价格结算、DNS 回退、模型目录缓存、部分指纹工具规则和复杂多选工具调用的 SSE 折叠。高级配置迁移前请逐项核对，未知字段可能被忽略。Blood 本身仍处于 pre-alpha。

## 跨平台构建

共同依赖为 Blood 0.0.28、Clang 16+、wasm-ld、CMake 3.20+、C++17、Python 3.12+、OpenSSL 开发包和支持 ws/wss 的 libcurl 8.13+。用 `curl -V` 确认协议。首次构建从官方 codeload 获取 CivetWeb 1.16 并校验 SHA-256。离线构建可预先将对应归档放在 `build/server.tar.gz`。编译选项默认 `BLOOD_CPU=generic`。

| 目标 | 路径与验证情况 |
| --- | --- |
| Linux x86-64 | Debian 13 完整构建和测试通过。系统包包括 clang、lld、cmake、g++、libcurl4-openssl-dev、libssl-dev |
| Linux ARM64 | 已从 x86-64 交叉编译 Blood 核心静态库，整机联调待验证 |
| macOS Apple Silicon | 目标为 macOS 15+，需 Xcode 命令行工具。使用 Apple libtool 归档，整机构建待验证 |
| Windows 10/11 x64 | Blood 的 Windows 支持处于实验阶段。单独构建 gateway.dll 和导入库，使用原生 MSVC 工具链，整机构建待验证 |

macOS 安装 [Blood](https://github.com/anomalyco/blood) 后执行

```sh
brew install llvm lld cmake curl openssl@3
export PATH="$HOME/.blood/bin:$(brew --prefix llvm)/bin:$(brew --prefix lld)/bin:$PATH"
python3 build.py "-DCMAKE_PREFIX_PATH=$(brew --prefix curl);$(brew --prefix openssl@3)"
./build/pulse --config config.json
```

Windows 按 [Blood 官方指南](https://github.com/anomalyco/blood/blob/v0.0.28/docs/windows-bootstrap.md) 安装，并在 x64 Native Tools Developer PowerShell 中运行。请确保 LLVM 的 clang.exe、lld-link.exe、wasm-ld.exe、MSVC 的 lib.exe 以及 vcpkg 在路径中。

```powershell
vcpkg install curl:x64-windows openssl:x64-windows
python build.py "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
.\build\pulse.exe --config config.json
```

Windows 运行时请保留同目录的 gateway.dll 和依赖 DLL。仓库内提供手动触发的 [跨平台工作流](.github/workflows/portability.yml)。已完成的验证见[测试记录](docs/verification.md)。

## 代码位置

- [src](src/) 包含鉴权、路由、配置、热更新策略、统计提取、协议转换及 Web 管理 API。Blood 的 JSON Cursor 用于字段定位，std.hot 保存线程私有的配置快照。
- [native](native/) 通过 Blood 的 C ABI 对接 C++17、CivetWeb、libcurl 和 OpenSSL，管理连接、文件替换、线程、WebSocket 池与内存计数器。每个活动下游连接占用一个工作线程，长连接较多时应按压测结果设置 `--threads`。
- [graphics](graphics/) 用 Blood 编译 WebAssembly，计算实时曲线与时间桶。原生 HTML、CSS、JavaScript、字体和图标与 WASM 一起嵌入网关。界面每 3 秒读取状态，保留最近 24 小时的 15 秒汇总，模型分布取最近 256 条内的记录。拓扑显示最多五个上游，全部上游可在管理页操作。

## 许可

Pulse 采用 [MIT 许可](LICENSE)，保留原项目 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs) 的版权声明。字体、界面图标和 CivetWeb 的许可见 [licenses](licenses/)。
