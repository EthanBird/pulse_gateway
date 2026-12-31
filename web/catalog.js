window.PULSE_CATALOG = [
  {
    "id": "openai-codex",
    "label": "OpenAI Codex · ChatGPT",
    "group": "订阅登录",
    "description": "通过 ChatGPT 账号授权 Codex，使用订阅允许的 Responses 模型。",
    "base_url": "https://chatgpt.com/backend-api/codex",
    "models": [
      "gpt-6.3-astra",
      "gpt-5.4",
      "gpt-5.3-codex"
    ],
    "env": "",
    "auth": "openai",
    "protocol": "codex",
    "aliases": [
      "openai",
      "openai-oauth",
      "chatgpt",
      "codex"
    ],
    "docs": "https://developers.openai.com/codex/auth/"
  },
  {
    "id": "agy",
    "label": "Agy · Google One",
    "group": "订阅登录",
    "description": "使用 Google 账号授权。模型与额度由 Google One 的 AI Pro 或 Ultra 权益决定。",
    "base_url": "https://daily-cloudcode-pa.googleapis.com",
    "models": [
      "gemini-4-neon-low",
      "gemini-3.1-pro-high",
      "gemini-3-flash"
    ],
    "env": "",
    "auth": "agy",
    "protocol": "agy",
    "aliases": [
      "google-one",
      "agy-google-one",
      "google-ai-pro",
      "google-ai-ultra",
      "google-antigravity"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/crates/jcode-provider-antigravity/src/lib.rs"
  },
  {
    "id": "openai-api",
    "label": "OpenAI API",
    "group": "模型 API",
    "description": "使用 OpenAI 平台 API 密钥，按项目计费。支持 Chat Completions 和 Responses。",
    "base_url": "https://api.openai.com/v1",
    "models": [
      "gpt-5.4",
      "gpt-5.3-codex"
    ],
    "env": "PULSE_UP_OPENAI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "openai-key",
      "openai-apikey",
      "openai-platform",
      "platform-openai",
      "openai-api-key"
    ],
    "docs": "https://platform.openai.com/api-keys",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "anthropic-api",
    "label": "Anthropic · Claude API",
    "group": "模型 API",
    "description": "使用 Anthropic 密钥，支持原生 Messages 和 OpenAI 兼容聊天接口。",
    "base_url": "https://api.anthropic.com/v1",
    "models": [
      "claude-sonnet-4-6",
      "claude-opus-4-6"
    ],
    "env": "PULSE_UP_ANTHROPIC",
    "auth": "x-api-key",
    "protocol": "anthropic",
    "aliases": [
      "claude-api",
      "anthropic-key",
      "claude-key",
      "anthropic-api-key",
      "claude-api-key",
      "api-key"
    ],
    "docs": "https://docs.anthropic.com/en/api/openai-sdk",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "gemini-api",
    "label": "Google Gemini API",
    "group": "模型 API",
    "description": "使用 Google AI Studio 密钥，访问 Gemini 开发者 API 的 OpenAI 兼容接口。",
    "base_url": "https://generativelanguage.googleapis.com/v1beta/openai",
    "models": [
      "gemini-2.5-flash"
    ],
    "env": "PULSE_UP_GEMINI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "gemini-key",
      "gemini-apikey",
      "google-ai-studio",
      "ai-studio",
      "gemini-api-key"
    ],
    "docs": "https://ai.google.dev/gemini-api/docs/openai",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "deepseek",
    "label": "DeepSeek",
    "group": "模型 API",
    "description": "DeepSeek 官方推理接口，使用开放平台密钥。",
    "base_url": "https://api.deepseek.com",
    "models": [
      "deepseek-v4-flash"
    ],
    "env": "PULSE_UP_DEEPSEEK",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://api-docs.deepseek.com/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "moonshotai",
    "label": "Moonshot AI",
    "group": "模型 API",
    "description": "Moonshot 国际站的 Kimi 通用接口，按量计费。",
    "base_url": "https://api.moonshot.ai/v1",
    "models": [
      "kimi-k2.5"
    ],
    "env": "PULSE_UP_MOONSHOTAI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "moonshot"
    ],
    "docs": "https://platform.moonshot.ai/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "xai",
    "label": "xAI · Grok",
    "group": "模型 API",
    "description": "使用 xAI 控制台密钥访问 Grok 模型。",
    "base_url": "https://api.x.ai/v1",
    "models": [
      "grok-code-fast-1"
    ],
    "env": "PULSE_UP_XAI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "x.ai",
      "x-ai",
      "grok"
    ],
    "docs": "https://docs.x.ai/developers/quickstart",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "mistral",
    "label": "Mistral",
    "group": "模型 API",
    "description": "使用 Mistral 平台密钥调用聊天和代码模型。",
    "base_url": "https://api.mistral.ai/v1",
    "models": [
      "devstral-medium-2507"
    ],
    "env": "PULSE_UP_MISTRAL",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "mistralai"
    ],
    "docs": "https://docs.mistral.ai/getting-started/models/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "perplexity",
    "label": "Perplexity",
    "group": "模型 API",
    "description": "使用 Sonar 模型进行联网搜索和问答。",
    "base_url": "https://api.perplexity.ai",
    "models": [
      "sonar"
    ],
    "env": "PULSE_UP_PERPLEXITY",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "pplx"
    ],
    "docs": "https://docs.perplexity.ai/docs/agent-api/openai-compatibility",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "minimax",
    "label": "MiniMax 国际站",
    "group": "模型 API",
    "description": "使用 MiniMax 国际站密钥，请根据开户地区选择接口。",
    "base_url": "https://api.minimax.io/v1",
    "models": [
      "MiniMax-M2.7"
    ],
    "env": "PULSE_UP_MINIMAX",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "minimaxi",
      "minimax-ai"
    ],
    "docs": "https://platform.minimax.io/docs/guides/text-generation",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "minimax-cn",
    "label": "MiniMax 中国站",
    "group": "模型 API",
    "description": "面向 MiniMax 中国站账户，密钥与国际站分开配置。",
    "base_url": "https://api.minimaxi.com/v1",
    "models": [
      "MiniMax-M2.7"
    ],
    "env": "PULSE_UP_MINIMAX_CN",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "minimax-china",
      "minimaxi-cn"
    ],
    "docs": "https://platform.minimaxi.com/docs/llms.txt",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "meta-muse",
    "label": "Meta Model API",
    "group": "模型 API",
    "description": "Meta Model API 按量计费密钥，适用于 Muse 系列模型。",
    "base_url": "https://api.meta.ai/v1",
    "models": [
      "muse-spark-1.2"
    ],
    "env": "PULSE_UP_META_MUSE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "meta",
      "muse",
      "muse-spark",
      "meta-model-api",
      "meta-ai"
    ],
    "docs": "https://dev.meta.ai/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "xiaomi-mimo",
    "label": "Xiaomi MiMo",
    "group": "模型 API",
    "description": "使用小米开放平台的 MiMo API 密钥调用模型。",
    "base_url": "https://api.xiaomimimo.com/v1",
    "models": [
      "mimo-v2.5"
    ],
    "env": "PULSE_UP_XIAOMI_MIMO",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "xiaomi",
      "mimo",
      "xiaomi-mimo-api"
    ],
    "docs": "https://platform.xiaomimimo.com",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "celeris",
    "label": "Celeris",
    "group": "模型 API",
    "description": "低延迟推理服务。模型名同时出现在接口地址中，换模型时请核对地址。",
    "base_url": "https://inference.celeris.ai/celeris-1/v1",
    "models": [
      "celeris-1"
    ],
    "env": "PULSE_UP_CELERIS",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "celeris-ai",
      "celeris1",
      "celeris-1"
    ],
    "docs": "https://docs.celeris.ai/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "opencode",
    "label": "OpenCode Zen",
    "group": "编程套餐",
    "description": "Zen 统一模型网关，按会话发送 x-opencode-session。",
    "base_url": "https://opencode.ai/zen/v1",
    "models": [
      "minimax-m2.7"
    ],
    "env": "PULSE_UP_OPENCODE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "opencode-zen",
      "zen"
    ],
    "docs": "https://opencode.ai/docs/zen/",
    "default_path": "/chat/completions",
    "models_upstream": "/models",
    "session_header": "x-opencode-session"
  },
  {
    "id": "opencode-go",
    "label": "OpenCode Go",
    "group": "编程套餐",
    "description": "使用 Go 套餐入口和对应密钥，保留独立会话标识。",
    "base_url": "https://opencode.ai/zen/go/v1",
    "models": [
      "kimi-k2.5"
    ],
    "env": "PULSE_UP_OPENCODE_GO",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "opencodego"
    ],
    "docs": "https://opencode.ai/docs/go/",
    "default_path": "/chat/completions",
    "models_upstream": "/models",
    "session_header": "x-opencode-session"
  },
  {
    "id": "zai",
    "label": "Z.AI · GLM Coding Plan",
    "group": "编程套餐",
    "description": "智谱国际站 GLM 编程套餐，请确认客户端符合套餐要求。",
    "base_url": "https://api.z.ai/api/coding/paas/v4",
    "models": [
      "glm-4.5"
    ],
    "env": "PULSE_UP_ZAI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "z.ai",
      "z-ai",
      "zai-coding",
      "zhipu"
    ],
    "docs": "https://docs.z.ai/devpack/quick-start",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "kimi",
    "label": "Kimi Code",
    "group": "编程套餐",
    "description": "Kimi Code 专用入口，需具备有效编程套餐和受支持的客户端。",
    "base_url": "https://api.kimi.com/coding/v1",
    "models": [
      "kimi-for-coding"
    ],
    "env": "PULSE_UP_KIMI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "kimi-code",
      "kimi-coding",
      "kimi-coding-plan",
      "kimi-for-coding",
      "moonshot-coding"
    ],
    "docs": "https://www.kimi.com/coding/docs/en/more/third-party-agents.html",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "alibaba-coding-plan",
    "label": "阿里云百炼 · Coding Plan",
    "group": "编程套餐",
    "description": "阿里云百炼国际站的编程套餐，使用 Coding Plan 专属密钥。",
    "base_url": "https://coding-intl.dashscope.aliyuncs.com/v1",
    "models": [
      "qwen3-coder-plus"
    ],
    "env": "PULSE_UP_ALIBABA_CODING_PLAN",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "bailian",
      "aliyun-bailian",
      "coding-plan",
      "alibaba-coding"
    ],
    "docs": "https://www.alibabacloud.com/help/en/model-studio/coding-plan-quickstart",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "jcode",
    "label": "Jcode Subscription",
    "group": "编程套餐",
    "description": "使用 jcode 订阅密钥，模型范围由 jcode 账户决定。",
    "base_url": "https://api.jcode.sh/v1",
    "models": [
      "claude-opus-5-5",
      "claude-sonnet-4-6"
    ],
    "env": "PULSE_UP_JCODE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "subscription",
      "jcode-subscription"
    ],
    "docs": "https://jcode.sh/account",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "azure",
    "label": "Azure OpenAI · API Key",
    "group": "云端推理",
    "description": "填写 https://资源名.openai.azure.com/openai/v1，模型名使用 Azure 部署名。",
    "base_url": "",
    "models": [],
    "env": "PULSE_UP_AZURE",
    "auth": "api-key",
    "protocol": "openai",
    "aliases": [
      "azure-openai",
      "azure_openai",
      "aoai"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#azure-openai",
    "default_path": "/chat/completions",
    "models_upstream": "/models",
    "endpoint_env": "AZURE_OPENAI_ENDPOINT",
    "model_env": "AZURE_OPENAI_MODEL"
  },
  {
    "id": "nvidia-nim",
    "label": "NVIDIA NIM",
    "group": "云端推理",
    "description": "使用 NVIDIA API 目录提供的集成推理接口。",
    "base_url": "https://integrate.api.nvidia.com/v1",
    "models": [
      "nvidia/llama-3.1-nemotron-ultra-253b-v1"
    ],
    "env": "PULSE_UP_NVIDIA_NIM",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "nvidia",
      "nim"
    ],
    "docs": "https://build.nvidia.com/explore/discover",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "groq",
    "label": "Groq",
    "group": "云端推理",
    "description": "使用 GroqCloud 密钥调用低延迟推理模型。",
    "base_url": "https://api.groq.com/openai/v1",
    "models": [
      "llama-3.1-8b-instant"
    ],
    "env": "PULSE_UP_GROQ",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://console.groq.com/docs/openai",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "cerebras",
    "label": "Cerebras",
    "group": "云端推理",
    "description": "使用 Cerebras Inference 云端推理接口。",
    "base_url": "https://api.cerebras.ai/v1",
    "models": [
      "gpt-oss-120b"
    ],
    "env": "PULSE_UP_CEREBRAS",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "cerebrascode",
      "cerberascode"
    ],
    "docs": "https://inference-docs.cerebras.ai/introduction",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "baseten",
    "label": "Baseten",
    "group": "云端推理",
    "description": "使用 Baseten 推理服务，模型 ID 包括发布者前缀。",
    "base_url": "https://inference.baseten.co/v1",
    "models": [
      "zai-org/GLM-4.7"
    ],
    "env": "PULSE_UP_BASETEN",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://docs.baseten.co/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "chutes",
    "label": "Chutes",
    "group": "云端推理",
    "description": "模型受容量和密钥权限影响，请登录后查询实时列表。",
    "base_url": "https://llm.chutes.ai/v1",
    "models": [],
    "env": "PULSE_UP_CHUTES",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://chutes.ai",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "comtegra",
    "label": "Comtegra GPU Cloud",
    "group": "云端推理",
    "description": "使用 Comtegra GPU Cloud 托管的语言模型接口。",
    "base_url": "https://llm.comtegra.cloud/v1",
    "models": [
      "glm-51-nvfp4"
    ],
    "env": "PULSE_UP_COMTEGRA",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "cgc",
      "comtegra-gpu-cloud"
    ],
    "docs": "https://docs.cgc.comtegra.cloud/llm-api",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "fpt",
    "label": "FPT AI Marketplace",
    "group": "云端推理",
    "description": "使用 FPT AI Marketplace 授权访问语言模型。",
    "base_url": "https://mkp-api.fptcloud.com",
    "models": [
      "GLM-5.1"
    ],
    "env": "PULSE_UP_FPT",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "fpt-ai",
      "fptcloud",
      "fpt-cloud"
    ],
    "docs": "https://ai-docs.fptcloud.com/api-reference/ai-marketplace/api-reference/api-integration-large-language-model-md",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "nebius",
    "label": "Nebius Token Factory",
    "group": "云端推理",
    "description": "使用 Nebius Token Factory 托管的开源模型。",
    "base_url": "https://api.tokenfactory.nebius.com/v1",
    "models": [
      "openai/gpt-oss-120b"
    ],
    "env": "PULSE_UP_NEBIUS",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://docs.nebius.com/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "scaleway",
    "label": "Scaleway",
    "group": "云端推理",
    "description": "使用 Scaleway 生成式 API 和项目密钥。",
    "base_url": "https://api.scaleway.ai/v1",
    "models": [
      "qwen3-coder-30b-a3b-instruct"
    ],
    "env": "PULSE_UP_SCALEWAY",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://www.scaleway.com/en/docs/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "stackit",
    "label": "STACKIT",
    "group": "云端推理",
    "description": "使用 STACKIT 欧洲区域模型服务的兼容接口。",
    "base_url": "https://api.openai-compat.model-serving.eu01.onstackit.cloud/v1",
    "models": [
      "openai/gpt-oss-120b"
    ],
    "env": "PULSE_UP_STACKIT",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://docs.stackit.cloud/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "togetherai",
    "label": "Together AI",
    "group": "云端推理",
    "description": "Together 托管推理服务，请填写完整模型 ID。",
    "base_url": "https://api.together.xyz/v1",
    "models": [
      "moonshotai/Kimi-K2-Instruct"
    ],
    "env": "PULSE_UP_TOGETHERAI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "together",
      "together-ai"
    ],
    "docs": "https://docs.together.ai/docs/openai-api-compatibility",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "deepinfra",
    "label": "Deep Infra",
    "group": "云端推理",
    "description": "使用 Deep Infra 托管模型的 OpenAI 兼容接口。",
    "base_url": "https://api.deepinfra.com/v1/openai",
    "models": [
      "moonshotai/Kimi-K2-Instruct"
    ],
    "env": "PULSE_UP_DEEPINFRA",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "deep-infra"
    ],
    "docs": "https://deepinfra.com/docs/api-reference",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "fireworks",
    "label": "Fireworks",
    "group": "云端推理",
    "description": "使用 Fireworks 推理路由，保留 accounts 开头的完整模型名。",
    "base_url": "https://api.fireworks.ai/inference/v1",
    "models": [
      "accounts/fireworks/routers/kimi-k2p5-turbo"
    ],
    "env": "PULSE_UP_FIREWORKS",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "fireworks-ai",
      "fireworks.ai"
    ],
    "docs": "https://docs.fireworks.ai/tools-sdks/openai-compatibility",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "novita",
    "label": "Novita AI",
    "group": "云端推理",
    "description": "Novita AI 按量计费接口，需使用平台分配的 API 密钥。",
    "base_url": "https://api.novita.ai/openai",
    "models": [
      "zai-org/glm-5.3"
    ],
    "env": "PULSE_UP_NOVITA",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "novita-ai",
      "novita.ai"
    ],
    "docs": "https://novita.ai/settings/key-management",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "venice",
    "label": "Venice AI",
    "group": "云端推理",
    "description": "使用 Venice API 访问账户允许的模型，可查询实时目录。",
    "base_url": "https://api.venice.ai/api/v1",
    "models": [],
    "env": "PULSE_UP_VENICE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "venice-ai",
      "veniceai",
      "venice.ai"
    ],
    "docs": "https://venice.ai/settings/api",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "openrouter",
    "label": "OpenRouter",
    "group": "聚合路由",
    "description": "通过 OpenRouter 访问多家模型，模型名一般包含供应商前缀。",
    "base_url": "https://openrouter.ai/api/v1",
    "models": [],
    "env": "PULSE_UP_OPENROUTER",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "openrouter-byok",
      "openrouter_byok",
      "openrouter-api-key"
    ],
    "docs": "https://openrouter.ai/keys",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "orcarouter",
    "label": "OrcaRouter",
    "group": "聚合路由",
    "description": "OrcaRouter 统一模型接口，按账号权限查询模型。",
    "base_url": "https://api.orcarouter.ai/v1",
    "models": [],
    "env": "PULSE_UP_ORCAROUTER",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "orca-router"
    ],
    "docs": "https://www.orcarouter.ai",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "huggingface",
    "label": "Hugging Face",
    "group": "聚合路由",
    "description": "通过 Inference Providers 路由，需具备推理权限的 Hugging Face 令牌。",
    "base_url": "https://router.huggingface.co/v1",
    "models": [
      "zai-org/GLM-4.7"
    ],
    "env": "PULSE_UP_HUGGINGFACE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "hugging-face",
      "hf"
    ],
    "docs": "https://huggingface.co/docs/inference-providers/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "302ai",
    "label": "302.AI",
    "group": "聚合路由",
    "description": "通过 302.AI 的统一接口调用已开通的模型。",
    "base_url": "https://api.302.ai/v1",
    "models": [
      "qwen3-235b-a22b-instruct-2507"
    ],
    "env": "PULSE_UP_302AI",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "302.ai"
    ],
    "docs": "https://www.302.ai/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "belvedir",
    "label": "Belvedir",
    "group": "聚合路由",
    "description": "使用项目路由 auto 推理。该入口没有通用模型列表，请手动指定模型。",
    "base_url": "https://platform.belvedir.ai/api/v1/route",
    "models": [
      "auto"
    ],
    "env": "PULSE_UP_BELVEDIR",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "belvedir.ai",
      "belvedir-ai"
    ],
    "docs": "https://docs.belvedir.ai/quickstart",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "conifer",
    "label": "Conifer",
    "group": "聚合路由",
    "description": "按成本路由到本地或云端模型，使用 Conifer 项目密钥。",
    "base_url": "https://api.conifer.build/v1",
    "models": [],
    "env": "PULSE_UP_CONIFER",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "conifer-api"
    ],
    "docs": "https://www.conifer.build/docs/api/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "cortecs",
    "label": "Cortecs",
    "group": "聚合路由",
    "description": "通过 Cortecs 模型网关访问云端推理服务。",
    "base_url": "https://api.cortecs.ai/v1",
    "models": [
      "kimi-k2.5"
    ],
    "env": "PULSE_UP_CORTECS",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://cortecs.ai/",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "firmware",
    "label": "Firmware",
    "group": "聚合路由",
    "description": "使用 Firmware 的托管模型网关和项目密钥。",
    "base_url": "https://app.frogbot.ai/api/v1",
    "models": [
      "kimi-k2.5"
    ],
    "env": "PULSE_UP_FIRMWARE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/crates/jcode-provider-metadata/src/catalog.rs",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "yolo-auto",
    "label": "Yolo-Auto",
    "group": "聚合路由",
    "description": "通过 Yolo-Auto 自动选择模型，完整列表需密钥授权。",
    "base_url": "https://yolo-auto.com/v1",
    "models": [
      "yolo",
      "yolo-small"
    ],
    "env": "PULSE_UP_YOLO_AUTO",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://yolo-auto.com/docs",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "ollama",
    "label": "Ollama",
    "group": "本地与自托管",
    "description": "连接网关所在主机的 Ollama 服务，默认无需密钥。",
    "base_url": "http://localhost:11434/v1",
    "models": [],
    "env": "",
    "auth": "none",
    "protocol": "openai",
    "aliases": [],
    "docs": "https://docs.ollama.com/api/openai-compatibility",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "lmstudio",
    "label": "LM Studio",
    "group": "本地与自托管",
    "description": "连接网关所在主机的 LM Studio 本地推理服务，默认无需密钥。",
    "base_url": "http://localhost:1234/v1",
    "models": [],
    "env": "",
    "auth": "none",
    "protocol": "openai",
    "aliases": [
      "lm-studio"
    ],
    "docs": "https://lmstudio.ai/docs/app/api/endpoints/openai",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "openai-compatible",
    "label": "自定义 OpenAI 兼容服务",
    "group": "本地与自托管",
    "description": "自定义 OpenAI 兼容接口。请核对上游地址后再配置密钥。",
    "base_url": "https://api.openai.com/v1",
    "models": [],
    "env": "PULSE_UP_OPENAI_COMPATIBLE",
    "auth": "bearer",
    "protocol": "openai",
    "aliases": [
      "openai_compatible",
      "compat",
      "custom",
      "openai-compat"
    ],
    "docs": "https://platform.openai.com/docs/api-reference/chat",
    "default_path": "/chat/completions",
    "models_upstream": "/models"
  },
  {
    "id": "claude",
    "label": "Claude 订阅 · OAuth",
    "group": "外部桥接",
    "description": "Claude Pro 或 Max 订阅登录需外部桥接。按量密钥请选择 Anthropic API。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "anthropic",
      "claude-oauth",
      "anthropic-oauth"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#claude-claude-max"
  },
  {
    "id": "antigravity",
    "label": "Antigravity · ACP",
    "group": "外部桥接",
    "description": "官方 agy acp 进程管理登录和会话。接入网关需独立 ACP 桥接。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "antigravity-acp",
      "agy-acp"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#antigravity-official-agent-via-acp"
  },
  {
    "id": "gemini",
    "label": "Gemini Code Assist (Cloud)",
    "group": "外部桥接",
    "description": "Cloud Code Assist 企业账号的 OAuth 与项目授权需由桥接服务处理。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "gemini-code-assist"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#gemini-oauth"
  },
  {
    "id": "azure-entra",
    "label": "Azure OpenAI · Entra ID",
    "group": "外部桥接",
    "description": "需要桥接服务处理 Microsoft Entra ID 凭据链和令牌续期。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "azure-entra-id",
      "microsoft-entra"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#azure-openai"
  },
  {
    "id": "bedrock",
    "label": "AWS Bedrock",
    "group": "外部桥接",
    "description": "需外部适配 Bedrock 请求协议、区域和 AWS 凭据或 Bedrock API 密钥。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "aws-bedrock",
      "aws_bedrock"
    ],
    "docs": "https://docs.aws.amazon.com/bedrock/"
  },
  {
    "id": "copilot",
    "label": "GitHub Copilot",
    "group": "外部桥接",
    "description": "GitHub 设备登录和 Copilot 会话需由桥接服务管理。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "github-copilot"
    ],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#github-copilot"
  },
  {
    "id": "cursor",
    "label": "Cursor",
    "group": "外部桥接",
    "description": "Cursor 登录或 API 密钥交换及私有协议均由外部桥接处理。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/OAUTH.md#cursor"
  },
  {
    "id": "grok-build",
    "label": "Grok Build",
    "group": "外部桥接",
    "description": "Grok CLI 管理订阅和登录令牌。API 密钥接入请选择 xAI。",
    "base_url": "",
    "models": [],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [],
    "docs": "https://github.com/1jehuang/jcode/blob/8c262f13079dc917da3200840b76494e670abe79/crates/jcode-base/src/auth/grok_build.rs"
  },
  {
    "id": "muse-subscription",
    "label": "Muse 订阅 · 设备授权",
    "group": "外部桥接",
    "description": "Meta Muse 订阅需独立设备授权桥接。按量密钥请选择 Meta Model API。",
    "base_url": "",
    "models": [
      "muse-spark-1.3"
    ],
    "env": "",
    "auth": "bridge",
    "protocol": "bridge",
    "aliases": [
      "muse-sub"
    ],
    "docs": "https://dev.meta.ai/"
  }
];
