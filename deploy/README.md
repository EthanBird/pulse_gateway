# 运行 Pulse

Pulse 源自 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs)。本页适用于 [GitHub Releases](https://github.com/EthanBird/pulse_gateway/releases) 中解压后的二进制包。程序已嵌入 Web 管理台，不需要另外安装 Blood 或 Node.js。

## 本地体验

从下载列表选择匹配 CPU 的文件。Linux 使用 `uname -m` 查看架构，`aarch64` 对应 arm64。校对 SHA256SUMS.txt 后解压，进入解压目录。

- Linux 和 macOS 运行 `./pulse --config config.json`。
- Windows 在 PowerShell 运行 `.\pulse.exe --config config.json`，保留所有附带的 DLL。如提示缺少 MSVCP 或 VCRUNTIME，请安装[微软 x64 运行库](https://aka.ms/vs/17/release/vc_redist.x64.exe)。
- 访问 [http://127.0.0.1:8126/](http://127.0.0.1:8126/)。默认配置使用本机演示响应，不请求付费模型。直接运行时，本机用户无需密钥即可体验管理台和推理接口，适合单用户电脑。

macOS 版本仅作本地签名，未经 Apple 公证。Windows 版未用发布者证书签名。请先验证下载来源和 SHA-256，再根据系统提示决定是否允许启动。

## Ubuntu 服务器安装

适用于使用 systemd、已安装 Python 3.8+ 和 ca-certificates 的 Linux 服务器。在解压目录中运行以下命令。端口 8126 必须空闲。安装程序遇到同名服务或数据目录会退出，避免覆盖已有安装。

```sh
sudo python3 -I install.py
sudo systemctl status pulse-gateway --no-pager
curl -fsS http://127.0.0.1:8126/healthz
```

服务以 systemd 动态用户运行，监听 `127.0.0.1:8126`，通过启动和鉴权检查后启用开机自启。它使用 demo.json 初始化配置，独立生成管理员和客户端两种随机凭据，不读取解压目录里个人修改过的 config.json。无需对公网开放 8126。

在自己的电脑上建立 SSH 隧道，替换用户名和服务器地址，保持该终端打开。

```sh
ssh -N -L 127.0.0.1:18126:127.0.0.1:8126 user@server
```

打开 [http://127.0.0.1:18126/](http://127.0.0.1:18126/)。从服务器私密终端执行 `sudo cat /etc/pulse-gateway/admin.env`，仅将等号后面的值填入管理台。客户端使用 `sudo cat /etc/pulse-gateway/client.key` 查看初始密钥，API 地址为 `http://127.0.0.1:18126/v1`。这些文件仅 root 可读。请勿截图或粘贴到工单。替换并撤销初始客户端密钥后，旧文件中的密钥不再有效。

### 接入真实模型

1. 打开「上游管理」，搜索厂商并添加。可以通过 SSH 隧道直接在表单里输入 API 密钥。若使用环境变量，在服务器用 `sudoedit /etc/pulse-gateway/upstream.env` 添加一行 `PULSE_UP_OPENAI=你的上游密钥`，保存后运行 `sudo systemctl restart pulse-gateway`。
2. 在添加窗口核对服务商的 HTTPS 地址和认证方式，选择上一步的变量或使用下方的订阅登录。保存后编辑上游可获取模型。检查其他演示上游是否还在路由中。
3. 在「请求调试」用已开通的模型测试。真实上游可能收费。配置保存在 `/var/lib/pulse-gateway/config.json`。重启会保留修改。
4. 用 `sudo journalctl -u pulse-gateway -n 50 --no-pager` 查看日志。需要停止时用 `sudo systemctl disable --now pulse-gateway`，这会保留数据和凭据。

### 服务器订阅登录

同时转发管理台和两个回调端口，先建立隧道，再在管理台登录。若已单独转发 18126，可只追加其余两个端口。

```sh
ssh -N -L 127.0.0.1:18126:127.0.0.1:8126 -L 127.0.0.1:1455:127.0.0.1:1455 -L 127.0.0.1:51121:127.0.0.1:51121 user@server
```

选择 OpenAI Codex 或 Agy 后，在登录页授权。Pulse 仅在登录期间监听服务器的回环地址。不需要开放公网回调端口。如果 Agy 的 51121 端口已被占用，Pulse 会另选空闲端口，按管理台本次给出的端口补充 SSH 转发。无法转发时，管理台在等待授权期间支持手动提交完整回调网址。该网址含一次性授权码，请勿转发。

Agy 首次使用需配置具备 Antigravity 权限的 Google 桌面 OAuth 应用。可导入应用 JSON，或在 `/etc/pulse-gateway/upstream.env` 设置 `PULSE_AGY_CLIENT_ID` 和 `PULSE_AGY_CLIENT_SECRET` 并重启服务。订阅、地区及项目权限由 Google 决定。请保护 `/var/lib/pulse-gateway/config.json.pulse-secrets/` 下的私密凭据。详细接入方式见 [上游说明](https://github.com/EthanBird/pulse_gateway/blob/main/docs/provider-catalog.md)。
