# 上游模板与接入方式

供应商目录参考 [jcode 1.12.0 的登录与模型元数据](https://github.com/1jehuang/jcode/tree/8c262f13079dc917da3200840b76494e670abe79/crates/jcode-provider-metadata/src)，固定提交 `8c262f13079dc917da3200840b76494e670abe79`。上游采用 MIT 许可，版权声明见 [licenses/jcode.txt](../licenses/jcode.txt)。Pulse 单独实现网关转发与管理界面。

在「上游管理」中打开模板列表。按名称、模型或别名搜索，确认接入地址和认证方式，保存后可从上游获取模型。目录共 **58 个模板**，其中 **49 个可直接配置，9 个需要外部桥接**。目录里的模型是供选择的示例，每个账号可用的模型、额度和区域由服务商决定。留空模型列表可让网关查询上游，手动填写时请使用上游接受的完整模型 ID。

## 如何选择

| 现有凭据或服务 | 模板 | 接入要点 |
| --- | --- | --- |
| ChatGPT 订阅 | `openai-codex` | 搜索 `openai` 或 `codex`，通过 OpenAI 授权。账号需有 Codex 权限。 |
| OpenAI 平台 API 密钥 | `openai-api` | 使用项目密钥，平台独立计费。 |
| Google One 与 Antigravity 访问权限 | `agy` | 需要获准访问 Antigravity 的 Google OAuth 客户端与账号。个人订阅本身不保证项目可用。 |
| Google AI Studio API 密钥 | `gemini-api` | 使用 Google 的 OpenAI 兼容路径 `/v1beta/openai`。 |
| Anthropic API 密钥 | `anthropic-api` | 使用 `x-api-key`。可发送原生 `/v1/messages` 或兼容聊天请求。 |
| Azure OpenAI API 密钥 | `azure` | 地址填 `https://<resource>.openai.azure.com/openai/v1`，认证选择 `api-key`，模型名填部署名。 |
| OpenCode Zen 或 Go 密钥 | `opencode`、`opencode-go` | 两个入口路径不同。保留模板的 `x-opencode-session` 会话头。新 Go 模板使用 `https://opencode.ai/inference/go/openai/v1`。Pulse 读取[官方公开目录](https://opencode.ai/inference/go/v1/models)时不带密钥，目录可见性不代表账号权限。 |
| Kimi、智谱、阿里云编程套餐 | `kimi`、`zai`、`alibaba-coding-plan` | 分别使用对应的编程套餐入口。请确认服务商允许当前客户端和网关用法。 |
| Moonshot、MiniMax | `moonshotai`、`minimax`、`minimax-cn` | Moonshot 使用国际站通用接口。MiniMax 需手动选择国际站或中国站，网关不会尝试把密钥发送到其他域名。 |
| Meta 按量 API | `meta-muse` | 搜索 `muse`，使用 Meta Model API 密钥。设备订阅另见桥接表。 |
| jcode 订阅密钥 | `jcode` | 使用 jcode 路由服务，密钥和模型目录独立于 OpenRouter。 |
| 本地推理或私有 API | `ollama`、`lmstudio`、`openai-compatible` | `localhost` 指网关所在主机。本地服务默认无认证。自定义服务务必先核对地址，再提供密钥。 |

普通 API 模板的 `env` 字段对应网关进程中的环境变量名，例如 `PULSE_UP_OPENAI`。通过环境变量接入时，先给网关进程设置对应变量。模板中的 Azure `endpoint_env`、`model_env` 对应 jcode 配置项 `AZURE_OPENAI_ENDPOINT`、`AZURE_OPENAI_MODEL`，方便迁移时核对。请将实际资源地址和部署名填入表单。Pulse 不读取 jcode 的登录文件。

## 从模板到第一条请求

1. 在「上游管理」里选模板，核对名称、主机、协议和模型。直输 API 密钥会写入服务账号私有目录。选择环境变量时，管理台仅检测以 `PULSE_UP_` 开头的变量是否已配置。自动检测不会读取 jcode、浏览器或其他程序的密钥，也不会自动创建上游。
2. 对于订阅登录，选择 **OpenAI Codex · ChatGPT** 或 **Agy · Google One**。设置上游名称后，在新窗口完成授权。浏览器拦截弹窗时使用表单中的备用入口。Pulse 检查模型目录后显示结果，再点「保存并应用」。每个账号用不同的上游名称。
3. 用固定上游路径验证。例如名为 `work` 的上游可用 `/p/work/v1/models` 和 `/p/work/v1/chat/completions`。普通 `/v1/chat/completions` 可把模型写成 `work/模型ID`，也可在管理台设置别名、前缀或默认上游。存在更具体的演示规则时，仅变更默认上游不会覆盖那些规则。
4. 保存后可在编辑窗口点击「获取模型」，用**已保存**的地址和认证查询模型。部分兼容服务没有模型列表 API，请手动填写。新上游登录和查询目录均不会自动发送聊天测试。实际推理可能消耗额度。

### OAuth 登录与订阅

- **OpenAI** 采用 Codex 公共客户端的授权码流程，可用 `PULSE_OPENAI_CLIENT_ID` 指定支持同一回调的客户端。登录后访问 ChatGPT 的 Codex 模型和 Responses 接口。无需提供平台 API 密钥。账号需有使用 Codex 的权限。
- **Agy** 通过 Google OAuth 和 Antigravity Cloud Code 接口加载项目、查询模型并推理，不使用 AI Studio 的 Gemini API 密钥。首次需提供获准访问该服务的 Google 桌面 OAuth 客户端。可导入桌面应用 JSON，浏览器只取 `installed.client_id`、`installed.client_secret` 并等待手动保存。也可给服务进程设置 `PULSE_AGY_CLIENT_ID` 和 `PULSE_AGY_CLIENT_SECRET`，环境变量优先。一个网关的 Agy 账号共用这组应用配置。请核对 Google 授权页，`cloud-platform` 是范围广泛的 Google Cloud 权限，Pulse 在此用于项目、模型查询和推理。
- **订阅范围** 由服务商决定。Agy 需要能够返回 Antigravity 项目及非空模型目录。仅开通 Google One 或创建普通 Google OAuth 应用不保证具备访问权。「已连接」表示登录时取到了模型列表，不证明任何具体付费档位、剩余额度或某次请求会成功。若仅可使用官方 `agy acp`，请选择对应的外部桥接方式。
- **回调** 在本机运行时，Pulse 仅在授权期间监听回环接口，使用 S256 PKCE、一次性 state 和十分钟超时。OpenAI 使用 `http://localhost:1455/auth/callback`。Agy 优先使用 `http://127.0.0.1:51121/oauth-callback`，端口已占用时自动申请另一个本机端口。转发和手动提交请以本次登录显示的地址为准。不要将这些端口暴露到公网。服务器部署可按下方命令从浏览器所在电脑转发端口，打开 `http://127.0.0.1:18126/`。无法转发回调时，若服务商跳转后浏览器显示连接失败，可将**完整网址**粘贴到该次登录的「远程网关或未自动返回」中。只能提交到你信任的本机、SSH 隧道或 HTTPS 管理台。网址包含一次性授权码，切勿分享。

```sh
ssh -N -L 127.0.0.1:18126:127.0.0.1:8126 -L 127.0.0.1:1455:127.0.0.1:1455 -L 127.0.0.1:51121:127.0.0.1:51121 user@server
```

OAuth 令牌在同名账号的请求间复用。服务商提供刷新令牌时，网关会在临近到期的下一次请求中刷新。刷新失效请重新登录。「退出」清除网关本机保存的账号授权，远端应用授权需在服务商安全设置中撤销。通过管理台删除 OAuth 上游也会移除相应的本机令牌。配置目录不可写时，凭据不会回退到普通 JSON。

### Windows 本机升级和排查

1. 关闭正在运行的旧版 Pulse，把新版发行包解压至新目录。在同一台电脑、同一个 Windows 用户下，将旧配置文件及同名的 `.pulse-secrets` 目录一起复制过去，例如 `config.json` 和 `config.json.pulse-secrets`。请保留新包自带的 `pulse.exe` 与所有 DLL。启动新版后刷新浏览器。
2. 如果 Codex 已连接，直接编辑上游并点「获取模型」。旧版误收录的内部模型 `codex-auto-review` 已过滤。获取到的模型会出现在候选区。原列表为空时填入草稿，确认后点「保存并应用」。已有手填模型不会自动覆盖。出现「账号缓存」时，表示此次未成功获取实时目录。
3. Agy 的「配置 Google 登录」说明缺少桌面 OAuth 应用配置。点击后导入有权访问 Antigravity 的桌面客户端 JSON，或填写对应的客户端 ID 和密钥。保存客户端后再点「使用 Google 账号登录」。OpenAI 和 Google 使用各自的凭据。请勿把两种应用的凭据混用。若显示「状态待确认」，先点「重新检查」恢复管理台连接。
4. 如果只设置了一个 `PULSE_AGY_CLIENT_` 变量，需要补齐或同时移除 ID 与密钥后重启。不要把密钥、令牌、私有目录或回调网址发给他人。

### 请求兼容性

| 类型 | 可以发送的接口 |
| --- | --- |
| OpenAI 兼容 | 默认透传，模板指定聊天和模型查询路径，可按上游调整 |
| Codex 订阅 | `/v1/responses` 或 `/v1/chat/completions`，上游用 Responses 流式传输，按需合成单次 JSON |
| Agy 直连 | `/v1/chat/completions`，转换为 Cloud Code 的 `generateContent` 或 `streamGenerateContent` |
| Anthropic API | 原生 `/v1/messages` 或 `/v1/chat/completions`，使用 `x-api-key` 和 `anthropic-version` |

协议转换覆盖常用的单候选文本对话、工具声明与结果、部分图片输入、流式增量及用量。各协议支持的可选参数不同，不能保证保留供应商私有字段。订阅适配器只访问固定服务端点，不能另指定 API 地址或 WebSocket。未收到终结事件的流会断开，不按正常结束处理。

## 外部桥接

以下入口不预填 HTTP 地址。使用前需要独立部署一个兼容的 HTTP 服务，并在 Pulse 填写其地址、协议和凭据。桥接服务负责第三方登录、会话或协议转换。无需把外部 CLI 的令牌交给 Pulse。

| 模板 | 需要外部处理的能力 |
| --- | --- |
| `claude` | Claude 订阅 OAuth 和相关请求要求 |
| `antigravity` | 官方 `agy acp` 进程、工具权限和会话管理 |
| `gemini` | Google Cloud Code Assist 的项目与组织授权 |
| `azure-entra` | Microsoft Entra ID 凭据链和令牌更新 |
| `bedrock` | AWS 区域、Bedrock 协议与 API 密钥或 AWS 签名 |
| `copilot` | GitHub 设备授权和 Copilot 会话 |
| `cursor` | Cursor 登录、密钥交换与专用协议 |
| `grok-build` | Grok CLI 订阅身份与会话 |
| `muse-subscription` | Meta Muse 原生设备授权和订阅凭据管理 |

## 覆盖范围与校验

[jcode 登录目录](https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/crates/jcode-provider-metadata/src/catalog.rs) 的 57 项中有 55 个模型入口，Pulse 收录这些入口和其 86 个登录别名。另两项 `auto-import`（`import`、`reuse`、`autoimport`）用于导入凭据，`google`（`gmail`）用于邮箱，均无模型推理服务。jcode 的 `openai` 登录 ID 在 Pulse 保留为 `openai-codex` 的别名。45 个 OpenAI 兼容配置中，43 个保留原始接口地址，OpenCode Go 使用当前官方地址，Muse 设备订阅采用桥接。

Pulse 单列了三个变体。MiniMax 中国站和 Azure Entra ID 从原配置分拆。另增的 `agy` 使用 [Cloud Code 接口](https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/crates/jcode-provider-antigravity/src/lib.rs)。原 jcode 的 [Antigravity 运行方式](https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#antigravity-official-agent-via-acp) 仍对应 `antigravity` 外部桥接。

[全部模板](../web/catalog.js) 随 Pulse 打包。以下校验在仓库根目录运行，第一条检查目录结构、别名冲突、认证方式和固定地址。第二条可选，需要已检出上述提交的 jcode 源码，用来逐项比对登录别名、接口地址和默认模型。两条命令都不会访问外部模型服务。

```sh
python3 tests/catalog.py
python3 tests/catalog.py /path/to/jcode
```
