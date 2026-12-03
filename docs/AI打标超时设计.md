# AI 打标超时设计：加载与推理分开计时

## 问题现象

同一个文件第一次 AI 打标成功，**再次单独打标报超时**：

```
AI 自动生成标签未全部成功：成功 0 个文件，失败 1 个。
原因：处理失败：Ollama 响应超时（200 秒）：首次加载大模型可能较慢，
      建议先在 AI 打标设置里预热模型，或改用更小的视觉模型（如 qwen2.5vl:3b）
```

## 根因

「单文件超时」这一个预算，被**两段完全不同的耗时**共用：

| 阶段 | 耗时（本机实测） | 性质 |
|------|-----------------|------|
| 模型冷启动（把 6GB 权重读进内存） | **207 ~ 321 秒** | 机器相关，与文件无关 |
| 模型就绪后的推理（生成几个标签） | **0.09 ~ 10 秒** | 与文件相关 |

本机 16 GB 内存 / Intel UHD 750 核显 / 无独显，Ollama 0.13.0。

于是有两个叠加缺陷：

1. **超时预算被污染**
   用户把「单文件超时」调到 200 秒，本意是"给大文件多点推理时间"，
   但这 200 秒还要覆盖 207 秒的冷加载 → 必然超时。

2. **预热只做一次**
   `FormFileBrowser::m_aiEnvReady` 只在「环境准备」阶段做一次预热
   （`formfilebrowsertagops.cpp` → `startAiPrepare` → `ThreadAIPrepare::stepWarmup`）。
   第二次及以后打标走 `startAiTagging`，**不再预热**。
   而 Ollama 默认 `keep_alive` 只有 5 分钟，模型闲置就被卸载，
   于是下一个文件又要重新冷加载。

> 注：原报错文案让用户"在 AI 打标设置里预热模型"，
> 但**设置对话框里根本没有这个按钮** —— 一条失效的指引。

## 解决方案

### 1. 加载与推理彻底分离（`extract_and_tag.py`）

新增三个独立预算，通过环境变量传入：

| 环境变量 | 默认 | 含义 |
|---------|------|------|
| `FM_AI_LOAD_TIMEOUT` | 600 | 模型冷启动超时（60~1800） |
| `FM_AI_TIMEOUT` | 120 | 单文件推理超时（10~600） |
| `FM_AI_KEEP_ALIVE` | 30m | 模型在内存里的保活时长 |

核心是 `ensure_model_loaded()`：

```python
def ensure_model_loaded(model):
    if is_model_loaded(model):      # 查 /api/ps，已驻留就直接推理
        return False, 0.0
    # 冷加载：走 LOAD_TIMEOUT，宽松，不受单文件超时限制
    ...
```

推理请求的 `timeout=(10, TIMEOUT)` 现在**只在模型已就绪后开始计时**。

### 2. keep_alive 保活

所有 `/api/generate` 请求带 `"keep_alive": "30m"`。
实测每次请求都会重置过期时间（18:49:05 → 18:49:13），
所以整个批次只冷加载一次。

### 2.1 服务端环境变量（关键，客户端改不了）

**`/api/generate` 请求体里没有 `load_timeout` 字段** —— 服务端会静默忽略
（实测带与不带耗时差异 < 2%）。真正生效的只有服务端进程的环境变量：

| 环境变量 | 默认 | 作用 |
|---------|------|------|
| `OLLAMA_LOAD_TIMEOUT` | 5m | 服务端等待模型加载的上限 |
| `OLLAMA_KEEP_ALIVE` | 5m | 服务端卸载模型的空闲时长 |

因此在两处启动 Ollama 的地方都设置了它们：
- `threadaiprepare.cpp` 的 `ensureOllamaModelsDir()`（`qputenv`，
  随 `QProcess::startDetached` 继承给 `ollama serve`）
- `extract_and_tag.py` 的 `start_ollama_llm()`（`subprocess.Popen(env=...)`）

> **注意**：用户自己从托盘/命令行启动的 Ollama **拿不到**这些变量。
> 此时若冷加载失败，程序会在日志里提示「退出 Ollama 托盘程序后重新打标」。

### 3. 设置界面

- **单文件超时** —— tooltip 明确"从模型加载完成、开始生成标签时计时"
- **模型加载超时** —— 新增项，默认 600 秒
- **【预热模型】按钮** —— 新增，在「本地 Ollama」分组内，
  复用 `extract_and_tag.py --warmup`，串行预热每个模型（避免同时抢内存）

### 4. C++ 侧

- `AiSettings::loadTimeoutSec`（ini 键 `loadTimeout`）
- 打标线程传入 `FM_AI_LOAD_TIMEOUT` 与 `FM_AI_KEEP_ALIVE`
- Python 进程总超时上限改为 `loadTimeoutSec + timeoutSec + 30` 秒
  （以前只按单文件超时算，冷加载那段被算进去了）

## 实测验证

本机（16GB 内存、无独显、Ollama 0.13.0）：

```
预热（冷加载）：        321.3 秒  → 在 600 秒加载预算内成功
模型已驻留后的推理：   0.09 ~ 0.18 秒（纯文本）/ 10 秒（图片）
连续两次打标同一文件：  第1次 84 秒成功、第2次 10 秒成功，均无超时
连续三次打标同一文件：  11 / 10 / 10 秒，全部成功
模型被卸载后冷启动：    293 秒（加载）+ 推理成功
                       ↑ 总耗时超过 200 秒旧上限，但打标成功了
                         —— 因为加载与推理已分开计时
```

最后一条是关键证据：**旧逻辑下这次必然超时，新逻辑下成功**。

单元测试 **55 / 55 通过**（6 个测试类），无回归。

## 遗留问题

### 文本模型 `qwen2.5:7b` 在本机加载失败

```
HTTP 500: timed out waiting for llama runner to start - progress 0.00
```

连续等 302 秒仍未起来。注意服务端日志里 `OLLAMA_LOAD_TIMEOUT:5m0s`，
而按请求传 `load_timeout: 900` **未被服务端采纳**（仍按 5 分钟放弃）。

内存分析：本机 16 GB 总内存，视觉模型运行时占 7.89 GB，
文本模型还需约 5 GB，**两个 7B 模型无法同时驻留**；
加上系统与其它进程，可用内存只剩 2.8 GB，runner 起不来。

**结论**：这是内存容量问题，不是超时设置问题。
本机跑视觉模型时无法同时跑文本模型，PDF/文本类打标会失败。
可行的办法：
- 换更小的模型（`qwen2.5vl:3b` / `qwen2.5:3b`）
- 或让 FileMarker 启动 Ollama 时带上 `OLLAMA_LOAD_TIMEOUT` 环境变量
  （当前是用户手工启动的 Ollama 服务，FileMarker 无法控制其启动参数）

### 无独显是根本瓶颈

视觉模型冷加载 207~321 秒，根源是 Intel UHD 750 核显 + 无独立 GPU，
模型全部跑在 CPU 上。有独显的机器冷加载通常在 10 秒内。
