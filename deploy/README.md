# 运行 Pulse

Pulse 源自 [zane-i/llm-gateway-rs](https://github.com/zane-i/llm-gateway-rs)。本页适用于 [GitHub Releases](https://github.com/EthanBird/pulse_gateway/releases) 中解压后的二进制包。v0.3.2 的 C11 网关内置 Web 管理台。直接运行发行包无需安装编译器或单独部署前端。

## Windows 原地升级

已有安装可用 `pulse-v0.3.2-windows-x86_64-update.zip`。校验 SHA-256 后停止 Pulse，备份原安装目录，将升级包内容解压到原来的 `pulse.exe` 所在目录，再用原 Windows 账号启动。升级包只有程序、配套 DLL 和许可证，不含 `config.json`、示例配置和凭据。首次安装请使用完整包。

## 本地体验

选择与系统和 CPU 匹配的文件。Linux 上 `uname -m` 的 `aarch64` 对应 arm64。下载同一版本的 `SHA256SUMS.txt`，按下表计算文件摘要，与清单对应行核对后解压到新目录。

| 平台 | SHA-256 校验示例 |
| --- | --- |
| Linux x86-64 | `sha256sum pulse-v0.3.2-linux-x86_64.tar.gz` |
| Linux ARM64 | `sha256sum pulse-v0.3.2-linux-arm64.tar.gz` |
| macOS Apple Silicon | `shasum -a 256 pulse-v0.3.2-macos-arm64.tar.gz` |
| Windows x64 PowerShell | `Get-FileHash .\pulse-v0.3.2-windows-x86_64.zip -Algorithm SHA256` |

进入新目录后，先执行 `./pulse --version` 或 `.\pulse.exe --version`，确认输出为 `Pulse 0.3.2 (C11)`。

- Linux 和 macOS 运行 `./pulse --config config.json`。
- Windows 在 PowerShell 运行 `.\pulse.exe --config config.json`，保留所有附带的 DLL。如提示缺少 MSVCP 或 VCRUNTIME，请安装[微软 x64 运行库](https://aka.ms/vs/17/release/vc_redist.x64.exe)。
- 访问 [http://127.0.0.1:8126/](http://127.0.0.1:8126/)。默认配置使用本机演示响应，不请求付费模型。直接运行时，本机用户无需密钥即可体验管理台和推理接口，适合单用户电脑。

Linux 静态包访问 HTTPS 需要系统 CA 证书。macOS 版本仅作本地签名，未经 Apple 公证。Windows 版未用发布者证书签名。请先验证下载来源和 SHA-256，再根据系统提示决定是否允许启动。

## Ubuntu 服务器安装

适用于使用 systemd、已安装 Python 3.8+ 和 ca-certificates 的 Linux 服务器。在解压目录中运行以下命令。端口 8126 必须空闲。安装程序遇到同名服务或数据目录会退出，避免覆盖已有安装。已有安装请使用[升级与回滚](#升级与回滚)步骤。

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

## 升级与回滚

升级前先检查新包的摘要和版本，安排停机窗口。重启会中断当前的 SSE 和 WebSocket 连接，并清空内存统计。保留旧版程序及配置备份，直到登录、模型目录和真实客户端调用都已验证。备份可能含有密钥或令牌，须限制读取权限。

### 手动运行的网关

1. 停止旧进程。备份现有配置、配置旁的 `<配置文件名>.pulse-secrets/`、密钥文件和指纹文件。保留原来的环境变量和相对目录结构。
2. 使用新目录内的程序，给 `--config` 传入原配置文件的绝对路径。继续使用原系统账号。Windows 需保留新包内的所有依赖 DLL，旧版的 `gateway.dll` 已停用。DPAPI 凭据依赖原 Windows 账号和机器，迁移到新环境时请准备重新授权。
3. 若原服务没有指定 `--threads`，新版默认按 CPU 选择 4 至 8 个 HTTP 工作线程。需要同时承载多条长时间 SSE 时可显式设置，例如 `--threads 32`。在浏览器中重新载入管理台，检查上游、路由和访问密钥。
4. 如需回滚，停止新进程，用旧版目录内的程序和原配置重启。若升级后已编辑配置或轮换凭据，先核对备份与当前授权状态，避免恢复已撤销的密钥。

### 通过 install.py 安装的 systemd 服务

`install.py` 只用于首次安装。以下命令适用于使用默认路径的 Linux 服务。先确认 `systemctl cat pulse-gateway` 的 `ExecStart` 指向 `/opt/pulse-gateway/pulse`。在已校验的新版解压目录执行，脚本会打印私有备份目录的路径，并保留当前服务单元、配置与环境变量。

```sh
sudo sh -eu <<'SH'
umask 077
backup=$(mktemp -d /var/backups/pulse-gateway.XXXXXXXX)
echo "$backup"
cp -p /opt/pulse-gateway/pulse "$backup/pulse"
cp -a /etc/pulse-gateway "$backup/etc"
cp -p /etc/systemd/system/pulse-gateway.service "$backup/"
install -m 0755 ./pulse /opt/pulse-gateway/pulse.next
systemctl stop pulse-gateway
mkdir "$backup/state"
cp -a /var/lib/pulse-gateway/. "$backup/state/"
mv -f /opt/pulse-gateway/pulse.next /opt/pulse-gateway/pulse
systemctl start pulse-gateway
SH
sudo systemctl status pulse-gateway --no-pager
curl -fsS --retry 5 --retry-connrefused http://127.0.0.1:8126/healthz
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:8126/v1/models
```

默认安装启用了客户端鉴权，最后一条未带密钥的请求应返回 `401`。再通过 SSH 隧道检查管理台，并用有效客户端密钥验证调用。若备份过程在停服后中断，先确认当前二进制和配置完整，再执行 `sudo systemctl start pulse-gateway`。

如果新程序无法启动，可先查看 `sudo journalctl -u pulse-gateway -n 50 --no-pager`。若尚未改动配置，可将下方的备份路径替换为上一步打印的实际路径，换回旧程序。

```sh
backup=/var/backups/pulse-gateway.XXXXXXXX
sudo install -m 0755 "$backup/pulse" /opt/pulse-gateway/pulse.rollback &&
sudo mv -f /opt/pulse-gateway/pulse.rollback /opt/pulse-gateway/pulse &&
sudo systemctl restart pulse-gateway
```

服务运行时的数据目录是 `/var/lib/pulse-gateway/`。如果额外引用了其他位置的 `file:` 文件，请单独备份。配置和凭据应按同一时间点成组恢复，并保留原所有者和权限。
