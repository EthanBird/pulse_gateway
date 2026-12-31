# Blood 网关核心微基准

从仓库根目录执行，依赖 Git、Python 3.12+、Blood 0.0.28 和 C++17 编译器。Linux 使用支持 GNU ld `--wrap` 的链接器，macOS 仅输出耗时。默认只测当前源码。指定 Git 标签或提交时需要本机已有对应历史。

```sh
python3 tests/corebench/run.py
python3 tests/corebench/run.py v0.1.0 8cdea84 worktree --rounds 6 --iterations 3000 --output core.json
```

脚本在临时目录中分别构建各版本的 Blood 静态库，固定 `BLOOD_CPU=generic` 和 `--release --opt 3`，默认对所有版本启用 `--lto full` 以隔离源码差异。可用 `--lto off` 和 `--lto thin` 单独对比编译选项。每轮轮换版本顺序。JSON 包含提交版本、Blood 源码摘要、编译器版本、每一轮样本和中位数。

每组使用真实 `pulse_load` 规范化配置，使用 `pulse_snapshot` 建立单线程快照。计时范围是重复调用导出的 `pulse_handle`，覆盖密钥识别、CIDR 分支、模型路由、会话头、请求改写、转发准备，以及可选的 usage 解析与统计标签。每组先验证无效 Bearer 令牌被拒绝，再预热 16 次。测试同时核验上游 URL、凭据、会话头、改写后的请求、统计值和调用次数。

- `entries` 取 1 或 16，表示上游数与客户端密钥数均为该值。目标上游和有效密钥位于列表末尾。
- 请求格式同 [HTTP 回环压测](../bench/README.md)，JSON 恰好 32 KiB。`scoped` 依照原生宿主处理固定长度上传的方式，正文由网络层流式透传，进入 Blood 的请求体为空。`alias` 传入完整正文，只改写顶层模型 `fast` 到 `pro`，支持连续缓冲与三段借用切片的转发接口。
- `cpu_us` 是进程 CPU 微秒/请求，取各轮平均单次耗时的中位数。宿主回调使用固定值或简单比较，不做实际密码摘要、CIDR 地址解析、网络传输、磁盘读取或统计锁竞争。对请求体逐字节的验证只在预热阶段执行。
- Linux 单独链接计数程序，预热后取 8 次请求的平均外部 `malloc`、`calloc`、`realloc` 调用数和申请字节。计时程序不装这些拦截器。值为零只代表没有观测到这些调用，Blood 线程内存池中的对象、栈、直接映射与动态库内部开销均未计入。

请用此结果定位 Blood 代码变化的开销。完整网关的吞吐、延迟和并发行为需要另外运行 HTTP 回环压测。

## 可选的 Linux PGO 构建

安装与 Blood 工具链匹配的 LLVM 分析工具和 Clang profiling runtime。脚本依次查找 `LLVM_PROFDATA` 环境变量、`llvm-profdata-19` 和 `llvm-profdata`。从仓库根目录执行以下命令，先完成常规构建，再训练并生成独立的 `build/opt/pgo/pulse`。

```sh
python3 build.py
python3 tests/corebench/train_linux.py
```

Blood 0.0.28 的静态库无法直接采集运行数据。脚本在临时目录内把上述 C++ 基准链接到插桩的 Blood 动态库，每种场景训练 500 次。再用合并的运行数据编译正式静态库，通过 `build.py --assets` 链接原生宿主。脚本复用原构建的 `flow.wasm` 和 CivetWeb 源码压缩包，构建时重新校验压缩包。仅保留优化后的程序，常规 `build/pulse` 保持不变。

训练输出的计时包含插桩开销。训练仅覆盖上述八种场景，其他路径可能变慢。可按 [HTTP 回环压测](../bench/README.md) 使用 `--baseline ./build/pulse --candidate ./build/opt/pgo/pulse` 对比，再结合实际负载评估。
