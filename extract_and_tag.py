import os
import re
import sys
import base64
import json
import subprocess
import time

# pypdf / python-docx / Pillow / pytesseract 改成"用到才导入"：
# 以前在文件开头就 import 全部，结果只要缺 Pillow，连纯 .txt 文件都跑不了。
import requests
from requests.exceptions import ConnectionError, Timeout, ProxyError, SSLError

TEXT_EXTS = (".txt", ".csv", ".json", ".xml", ".log", ".md")
PDF_EXTS = (".pdf",)
DOCX_EXTS = (".docx",)
IMAGE_EXTS = (".png", ".jpg", ".jpeg")

# 每个文件最多 5 个标签。
# 必须与 C++ 端 ADSOperation::MAX_TAGS_PER_FILE 一致 ——
# C++ 端在 appendTags/replaceTags 里是硬限制（超了拒绝写入并提示用户），
# Python 端先裁到同样的数量，模型多给标签时不会导致整个文件打标失败。
MAX_TAGS_PER_FILE = 5

# ---- 服务端配置（由 C++ 端通过环境变量传入）----
# FM_AI_PROVIDER = ollama（本机 Ollama，默认）| api（任意 OpenAI 兼容接口）
PROVIDER = (os.environ.get("FM_AI_PROVIDER") or "ollama").strip().lower()
if PROVIDER not in ("ollama", "api"):
    PROVIDER = "ollama"

# 模型名可用环境变量覆盖（换更小/更大的模型不用改脚本）
TEXT_MODEL = os.environ.get("FM_AI_TEXT_MODEL", "qwen2.5:7b")
IMAGE_MODEL = os.environ.get("FM_AI_IMAGE_MODEL", "qwen2.5vl:7b")

API_BASE = (os.environ.get("FM_AI_API_BASE") or "").strip().rstrip("/")
API_KEY = os.environ.get("FM_AI_API_KEY") or ""
API_PROXY = (os.environ.get("FM_AI_API_PROXY") or "").strip()

try:
    TIMEOUT = max(10, min(600, int(os.environ.get("FM_AI_TIMEOUT", "120"))))
except ValueError:
    TIMEOUT = 120

# 模型加载（冷启动）与文件推理是两个不同的耗时，必须分开预算：
#   - 加载：把几 GB 的模型读进内存，无独显的机器实测要 200 多秒；
#   - 推理：模型已在内存里，生成几个标签只要几秒。
# 单文件超时只应该管推理，所以这里给加载单独一个更宽松的上限，
# 否则用户把「单文件超时」调到 200 秒，冷加载必然超时。
try:
    LOAD_TIMEOUT = max(60, min(1800, int(os.environ.get("FM_AI_LOAD_TIMEOUT", "600"))))
except ValueError:
    LOAD_TIMEOUT = 600

# 模型在内存里待多久（Ollama 默认 5 分钟就卸载）。
# 打标是"一个文件一个进程"连续跑的，中间隔几分钟就会把模型卸掉，
# 下一个文件又要重新冷加载 200 多秒 —— 典型表现就是"第一次成功、第二次超时"。
# 这里默认保活 30 分钟，让整个批次共用一次加载。
KEEP_ALIVE = (os.environ.get("FM_AI_KEEP_ALIVE") or "30m").strip() or "30m"

OLLAMA_URL = "http://localhost:11434"

# 本机 Ollama 是本机服务，绝不能走系统代理。
# requests 默认会读 HTTP_PROXY / http_proxy 环境变量，而 NO_PROXY 不一定包含
# localhost —— 实测在「设了 HTTP_PROXY 且 NO_PROXY 不含 localhost」的机器上，
# requests.get("http://localhost:11434") 会把请求丢给代理并直接 ProxyError，
# 结果是「明明装了 Ollama 却连不上」。
# 空字符串表示「不使用代理」，对 requests 是显式禁用该协议的代理。
NO_PROXY_LOCAL = {"http": "", "https": ""}

# 某些网络会拦截 SNI=api.deepseek.com 的 TLS 握手（现象：连接被 reset 10054）。
# DeepSeek 官方域名 CNAME 到下面的 CloudFront 域名，其证书可正常校验；
# 直连失败时改连该域名、Host 头仍保持 api.deepseek.com，即可绕过 SNI 拦截。
DEEPSEEK_FALLBACK_HOST = "d3bbv8sr76az5s.cloudfront.net"

# 本地 Ollama 的模型目录由 C++ 端决定（通过 OLLAMA_MODELS 环境变量传入）。
# 不要再在这里写死任何盘符：便携分发时模型可能就在 exe 同级的 ai/models 下，
# 写死 E:\models 会让便携包找不到自己的模型。
# C++ 端未传入时保持环境原样（不设置该变量），让 Ollama 用它自己的默认目录。

# 便携包内置的 ollama.exe 路径（C++ 端探测后通过 FM_AI_OLLAMA_EXE 传入）。
# 脚本单独运行时，留空则回落到 PATH 里的 ollama。
OLLAMA_EXE = (os.environ.get("FM_AI_OLLAMA_EXE") or "").strip()


class DependencyError(RuntimeError):
    pass


class CloudApiError(RuntimeError):
    pass


def file_kind(file_path):
    ext = file_path.lower()
    if ext.endswith(TEXT_EXTS):
        return "text"
    if ext.endswith(PDF_EXTS):
        return "pdf"
    if ext.endswith(DOCX_EXTS):
        return "docx"
    if ext.endswith(IMAGE_EXTS):
        return "image"
    return "unsupported"


def clean_tags(tags):
    result = []
    for raw in tags:
        tag = (raw or "").strip().strip("。.,;")
        tag = re.sub(r"^标签[:：\s]*", "", tag).strip()
        if not tag or len(tag) > 12:
            continue
        if tag not in result:
            result.append(tag)
    # 每个文件最多 5 个标签 —— 与 C++ 端 ADSOperation::MAX_TAGS_PER_FILE 保持一致。
    # C++ 端在 appendTags/replaceTags 里是硬限制（超了直接拒绝写入），
    # 这里先裁到同样的数量，避免模型多给了标签导致整个文件打标失败。
    return result[:MAX_TAGS_PER_FILE]


def split_model_tags(full_resp):
    """模型可能用中文逗号/顿号/分号分隔，统一拆开再清洗。"""
    tags = [tag.strip() for tag in re.split(r"[,，、;；\n]", full_resp) if tag.strip()]
    return clean_tags(tags)


# ============================================================
# 本地 Ollama
# ============================================================
def start_ollama_llm(commond):
    """在后台启动 Ollama 服务。

    commond 是命令行参数列表，首项可以是 ollama 可执行文件的路径：
    便携包内置的 ollama.exe 不在 PATH 里，必须用绝对路径启动。
    """
    print("尝试启动 Ollama 服务...", file=sys.stderr)
    cmd = list(commond)
    if OLLAMA_EXE:
        cmd[0] = OLLAMA_EXE
    try:
        # 服务端环境变量（只有启动 ollama serve 的这一方才有效）：
        #   - OLLAMA_LOAD_TIMEOUT：默认 5 分钟，无独显机器加载 7B 模型要 200~320 秒，
        #     超过 5 分钟服务端会先放弃并返回
        #     "timed out waiting for llama runner to start"。
        #   - OLLAMA_KEEP_ALIVE：默认 5 分钟太短，打标批次中途卸载就得重新冷加载。
        # 注意：请求体里没有 load_timeout 字段（服务端静默忽略），只有环境变量管用。
        env = os.environ.copy()
        env["OLLAMA_LOAD_TIMEOUT"] = "%ds" % LOAD_TIMEOUT
        env["OLLAMA_KEEP_ALIVE"] = KEEP_ALIVE
        process = subprocess.Popen(
            cmd,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
            env=env,
        )
        print(f"Ollama 服务已尝试启动，进程 ID: {process.pid}", file=sys.stderr)
        time.sleep(3)
        if process.poll() is None:
            print("Ollama 服务似乎已成功启动。", file=sys.stderr)
            return process
        print(f"Ollama 启动失败，退出代码: {process.returncode}", file=sys.stderr)
        return None
    except FileNotFoundError:
        print("错误: 找不到 Ollama 可执行文件（%s）。" % cmd[0], file=sys.stderr)
        return None
    except Exception as e:
        print(f"启动 Ollama 时发生意外错误: {e}", file=sys.stderr)
        return None


def is_ollama_running(url=OLLAMA_URL):
    try:
        response = requests.get(f"{url}/api/tags", timeout=5, proxies=NO_PROXY_LOCAL)
        return response.status_code == 200
    except (ConnectionError, Timeout):
        return False
    except Exception:
        return False


def is_model_available(model, url=OLLAMA_URL):
    """检查指定模型是否已通过 ollama 安装，避免缺失模型时静默跳过。

    匹配规则：用户填 "qwen2.5" 视为 "qwen2.5:7b"（Ollama 的默认 tag 规则），
    所以这里允许前缀匹配。
    """
    try:
        r = requests.get(f"{url}/api/tags", timeout=5, proxies=NO_PROXY_LOCAL)
        if r.status_code != 200:
            return False
        models = [m.get("name", "") for m in r.json().get("models", [])]
        return any(model == m or model.startswith(m + ":") or m.startswith(model + ":")
                   for m in models)
    except Exception:
        return False


def _ollama_generate(payload, timeout=None):
    """调用 Ollama /api/generate（流式多行 JSON），把 response 拼起来。

    超时分两层：
      - 加载：模型不在内存时要先把权重读进来，无独显机器实测 200 多秒，
        用 LOAD_TIMEOUT 单独兜底，不占用用户的「单文件超时」预算；
      - 推理：模型已在内存，用 TIMEOUT（即用户设置的单文件超时）。
    """
    nTimeout = TIMEOUT if timeout is None else timeout
    # keep_alive：让模型在内存里多待一会儿，别在批次中途被卸载。
    payload = dict(payload)
    payload.setdefault("keep_alive", KEEP_ALIVE)
    try:
        # 用 (连接, 读取) 双超时：分开设才能给出"模型加载慢"而不是笼统的超时。
        # proxies=NO_PROXY_LOCAL：本机服务不走系统代理。
        r = requests.post(f"{OLLAMA_URL}/api/generate", json=payload,
                          stream=True, timeout=(10, nTimeout), proxies=NO_PROXY_LOCAL)
    except Timeout:
        raise RuntimeError(
            "模型推理超时（%d 秒）：模型已加载，但生成标签太慢。\n"
            "可尝试：调大【AI 打标设置】里的「单文件超时」，"
            "或改用更小的模型（如 qwen2.5vl:3b）。" % nTimeout)
    full_resp = ""
    for line in r.iter_lines():
        if not line:
            continue
        try:
            obj = json.loads(line.decode("utf-8"))
        except Exception:
            continue
        if "error" in obj:
            raise RuntimeError(obj["error"])
        if "response" in obj:
            full_resp += obj["response"]
    return full_resp


def build_text_prompt(text):
    return (
        "请为下面的文件内容生成3个中文标签，标签要简短、概括核心内容，并用,分隔：\n"
        + (text or "")[:4000]
    )


IMAGE_PROMPT = "请为下面的图片生成3个中文标签，标签要简短、概括核心内容，并用,分隔："


def is_model_loaded(model, url=OLLAMA_URL):
    """检查模型当前是否已驻留在 Ollama 内存里。

    /api/ps 只列出「已加载」的模型。冷加载要 200 多秒，所以能复用就复用。

    匹配必须严格相等：这里判的是「内存里驻留的到底是谁」，
    而 is_model_available() 判的是「用户填的名字指向哪个模型」。
    两者语义不同，不能共用前缀匹配 —— 否则 model="qwen2.5" 会匹配上
    驻留的 "qwen2.5:7b"（其实是不同模型），误判成「已驻留」而跳过预热。
    """
    try:
        r = requests.get(f"{url}/api/ps", timeout=5, proxies=NO_PROXY_LOCAL)
        if r.status_code != 200:
            return False
        names = [m.get("name", "") for m in r.json().get("models", [])]
        return model in names
    except Exception:
        return False


def release_model(model, url=OLLAMA_URL):
    """把模型从 Ollama 内存里卸载掉，释放它占的内存。

    为什么需要：C++ 端按「先处理完文本模型的全部文件，再处理视觉模型」
    分组处理（本机 16GB 装不下两个 7B 模型同时驻留时尤其重要）。
    切换模型时如果上一个还占着内存，新模型可能因为内存不足加载失败 ——
    表现为服务端一句含糊的 "timed out waiting for llama runner to start"。

    Ollama 卸载模型的方式是给它 keep_alive=0 的生成请求：
    服务端会立刻把该模型从内存里踢掉（不真的做推理）。
    """
    if not model:
        return False
    try:
        r = requests.post(f"{url}/api/generate",
                          json={"model": model, "prompt": "", "stream": False,
                                "keep_alive": 0},
                          timeout=(5, 30), proxies=NO_PROXY_LOCAL)
        return r.status_code == 200
    except Exception:
        return False


def _avail_mem_gb():
    """返回本机可用物理内存（GB）；取不到返回 None。

    Windows 上用 ctypes 调 GlobalMemoryStatusEx，不额外依赖 psutil。
    """
    try:
        import ctypes

        class _MS(ctypes.Structure):
            _fields_ = [
                ("dwLength", ctypes.c_ulong),
                ("dwMemoryLoad", ctypes.c_ulong),
                ("ullTotalPhys", ctypes.c_ulonglong),
                ("ullAvailPhys", ctypes.c_ulonglong),
                ("ullTotalPageFile", ctypes.c_ulonglong),
                ("ullAvailPageFile", ctypes.c_ulonglong),
                ("ullTotalVirtual", ctypes.c_ulonglong),
                ("ullAvailVirtual", ctypes.c_ulonglong),
                ("ullAvailExtendedVirtual", ctypes.c_ulonglong),
            ]

        st = _MS()
        st.dwLength = ctypes.sizeof(st)
        if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(st)):
            return None
        return st.ullAvailPhys / (1024.0 ** 3)
    except Exception:
        return None


def _mem_diagnose(model):
    """加载失败时给出「内存够不够」的真实原因。

    背景（2026-12-03 实测）：Ollama 冷加载失败时报的是
    "timed out waiting for llama runner to start"，看起来像超时，
    但真正原因常常是**内存不足**——加载器分配不到内存，进程进度为 0，
    一直卡到服务端自己的超时才放弃。
    受控 A/B：同一台机器上换个干净的服务实例，同样的模型 50 秒就加载成功。
    所以失败时先看内存，比让用户去调超时更有效。
    """
    avail = _avail_mem_gb()
    if avail is None:
        return ""
    # 粗略估算：7B Q4 量化模型运行时约需 6GB（文件 4.7GB + KV cache + 计算缓冲）
    need = 6.0
    if avail < need:
        return ("\n检测到本机可用内存仅 %.1f GB，而加载 %s 大约需要 %d GB —— "
                "这才是失败的主因（服务端的报错文案是「加载超时」，容易误判）。\n"
                "可尝试：关闭占内存的程序（浏览器/IDE）、改用更小的模型"
                "（如 qwen2.5:3b）、或重启 Ollama 服务（长期运行的实例可能已累积异常状态）。"
                % (avail, model, int(need)))
    return ("\n本机可用内存 %.1f GB，理论上够用 —— 若反复失败，"
            "很可能是 Ollama 服务实例自身状态异常，请重启 Ollama 后重试。" % avail)


def warmup_model(model):
    """把模型预先加载进 Ollama 内存：冷加载 6GB 视觉模型实测约 260 秒，
    远超过单文件超时；预热后每张图推理只要 2~3 秒。

    这里用 LOAD_TIMEOUT（加载专用上限），不占用用户的「单文件超时」预算。
    """
    t0 = time.time()
    payload = {
        "model": model,
        "prompt": "hi",
        "stream": False,
        "options": {"temperature": 0.3, "num_predict": 1},
        "keep_alive": KEEP_ALIVE,
        # 注意：这里**不能**传 "load_timeout"。Ollama 的 GenerateRequest
        # 没有这个字段，服务端会静默忽略（实测带与不带耗时差异 <2%）。
        # 真正能放宽的是服务端进程的环境变量 OLLAMA_LOAD_TIMEOUT（默认 5m），
        # 那只能由启动 ollama serve 的一方设置 —— 见 threadaiprepare.cpp。
    }
    try:
        r = requests.post(f"{OLLAMA_URL}/api/generate", json=payload,
                          timeout=(10, LOAD_TIMEOUT), proxies=NO_PROXY_LOCAL)
        if r.status_code != 200:
            # 服务端 500 多半是加载失败。取它的原始错误（"timed out waiting for
            # llama runner to start" / "not enough memory" 等）比只报 HTTP 500 有用得多。
            detail = ""
            try:
                detail = (r.json().get("error") or "").strip()
            except Exception:
                detail = (r.text or "")[:200].strip()
            msg = "Ollama 返回 HTTP %d" % r.status_code
            if detail:
                msg += "：%s" % detail
            # 只有「加载类」失败才附内存诊断：
            # 404 = 模型没装、400 = 请求有问题，这些跟内存无关，
            # 硬塞内存提示只会把真正的原因淹掉。
            bLoadFailure = (r.status_code == 500) or ("timed out waiting" in detail) \
                or ("not enough memory" in detail) or ("out of memory" in detail)
            return {"ok": False, "model": model,
                    "error": msg + (_mem_diagnose(model) if bLoadFailure else "")}
        return {"ok": True, "model": model,
                "seconds": round(time.time() - t0, 1)}
    except Timeout:
        return {"ok": False, "model": model,
                "error": ("预热超时（%d 秒）—— 注意：Ollama 冷加载期间不返回任何数据，"
                           "真正的超时判定在服务端（其 OLLAMA_LOAD_TIMEOUT，默认 5 分钟）。"
                           % LOAD_TIMEOUT) + _mem_diagnose(model)}
    except Exception as e:
        return {"ok": False, "model": model,
                "error": "%s: %s" % (type(e).__name__, e)}


def ensure_model_loaded(model):
    """确保模型已驻留内存，返回 (是否冷加载, 加载耗时秒)。

    这是「加载」与「推理」的分界点：
      - 冷加载走 LOAD_TIMEOUT，宽松，不受用户的单文件超时限制；
      - 加载完成后，真正的推理才用单文件超时计时。
    """
    if is_model_loaded(model):
        return False, 0.0

    print("模型 %s 未驻留，正在加载（最多 %d 秒）…" % (model, LOAD_TIMEOUT), file=sys.stderr)
    r = warmup_model(model)
    if not r.get("ok"):
        # warmup_model 的错误里已带内存诊断（_mem_diagnose），这里不再重复罗列
        # 可能的原因，避免把「内存不足」淹没在一堆猜测里。
        raise RuntimeError(
            "模型加载失败：%s\n"
            "（加载用时预算 %d 秒，与单文件超时分开计算）"
            % (r.get("error", "未知错误"), LOAD_TIMEOUT))
    return True, r.get("seconds", 0.0)


def tag_text_ollama(text):
    ensure_model_loaded(TEXT_MODEL)
    payload = {
        "model": TEXT_MODEL,
        "prompt": build_text_prompt(text),
        "options": {"temperature": 0.3, "num_predict": 64},
    }
    return split_model_tags(_ollama_generate(payload))


def tag_image_ollama(file_path):
    try:
        with open(file_path, "rb") as f:
            b64 = base64.b64encode(f.read()).decode("utf-8")
    except Exception as e:
        raise RuntimeError(f"读取图片失败：{e}")
    ensure_model_loaded(IMAGE_MODEL)
    payload = {
        "model": IMAGE_MODEL,
        "prompt": IMAGE_PROMPT,
        "images": [b64],
        "options": {"temperature": 0.3, "num_predict": 64},
    }
    return split_model_tags(_ollama_generate(payload))


# ============================================================
# 云端 API（OpenAI 兼容：/chat/completions）
# ============================================================
def cloud_headers():
    headers = {"Content-Type": "application/json"}
    if API_KEY:
        # 注意：Key 只放在请求头里，绝不能写进日志/输出
        headers["Authorization"] = "Bearer " + API_KEY
    return headers


def _cloud_host():
    try:
        from urllib.parse import urlparse
        return urlparse(API_BASE).hostname or API_BASE
    except Exception:
        return API_BASE


def _cloud_proxies():
    # 设置里填了代理就用它；没填则沿用环境变量 HTTPS_PROXY / HTTP_PROXY
    if API_PROXY:
        return {"http": API_PROXY, "https": API_PROXY}
    return None


def _short_net_msg(e):
    """只保留异常的关键一行，去掉 urllib3 冗长的堆栈前缀（不含请求头/Key）。"""
    s = " ".join(str(e).split())
    if len(s) > 220:
        s = s[:220] + "…"
    return s


def _net_error_detail(e):
    """把 requests 异常归类成可定位的中文说明，避免所有错误都报成「连接被重置」。"""
    if isinstance(e, Timeout):
        return ("请求超时（%s 秒）：%s。\n"
                "可尝试：在【AI 打标设置】里增大单文件超时，或检查网络。" % (TIMEOUT, _cloud_host()))
    if isinstance(e, ProxyError):
        return ("代理连接失败：%s。\n"
                "代理地址：%s。\n"
                "可尝试：核对【AI 打标设置】里的代理是否可用；不需要代理时可留空。"
                % (_short_net_msg(e), API_PROXY or "(未填写，使用环境变量)"))
    if isinstance(e, SSLError):
        return ("TLS/证书错误：%s。\n"
                "常见原因：代理劫持 HTTPS、系统证书异常或网络拦截。\n"
                "可尝试：换网络；或在【AI 打标设置】里填写正确的代理后重试。"
                % _short_net_msg(e))
    if isinstance(e, ConnectionError):
        return ("连接不上服务器 %s：%s。\n"
                "常见原因：网络或防火墙拦截、需要代理、或 DNS 被劫持。\n"
                "可尝试：换一个网络（如手机热点）；或在【AI 打标设置】里填写代理后重试。"
                % (_cloud_host(), _short_net_msg(e)))
    return "%s：%s" % (type(e).__name__, _short_net_msg(e))


def _fallback_post(url, payload):
    """DeepSeek 专用备用线路：换 SNI 到官方 CNAME，Host 头仍是 api.deepseek.com。"""
    try:
        from urllib.parse import urlparse, urlunparse
        u = urlparse(url)
        host = u.hostname or ""
        if host != "api.deepseek.com":
            return None
        fb_host = (os.environ.get("FM_AI_FALLBACK_HOST") or DEEPSEEK_FALLBACK_HOST).strip()
        if not fb_host or fb_host == host:
            return None
        fb_url = urlunparse(u._replace(netloc=u.netloc.replace(host, fb_host, 1)))
        headers = cloud_headers()
        headers["Host"] = host   # 让 CDN 仍路由到 DeepSeek API
        print("云端 API 直连失败，改用备用线路 %s（Host: %s）" % (fb_host, host), file=sys.stderr)
        return requests.post(fb_url, json=payload, headers=headers,
                             timeout=TIMEOUT, proxies=_cloud_proxies())
    except Exception:
        return None


def _post_with_retry(url, payload):
    """连接被重置这类瞬时错误重试一次；DeepSeek 再走备用线路；仍失败报真实原因。"""
    last = None
    # 探测请求只发一次，避免「测试连接」等 2 个超时周期（界面会卡住）。
    nAttempts = 1 if os.environ.get("FM_AI_PROBE") == "1" else 2
    for attempt in range(nAttempts):
        try:
            return requests.post(url, json=payload, headers=cloud_headers(),
                                 timeout=TIMEOUT, proxies=_cloud_proxies())
        except (Timeout, ConnectionError) as e:
            last = e
        if attempt + 1 < nAttempts:
            time.sleep(1.0)

    r = _fallback_post(url, payload)
    if r is not None:
        return r

    msg = _net_error_detail(last)
    if _cloud_host() == "api.deepseek.com":
        msg += "\n备用线路（CloudFront CNAME）也未连通。"
    raise CloudApiError(msg)


def _cloud_request(payload, _empty_retried=False):
    if not API_BASE:
        raise CloudApiError("云端模式未配置 Base URL（请在【AI 打标设置】里填写）")

    url = API_BASE + "/chat/completions"
    r = _post_with_retry(url, payload)

    if r.status_code == 401 or r.status_code == 403:
        raise CloudApiError(f"API Key 无效或没有权限（HTTP {r.status_code}）")
    if r.status_code == 402:
        raise CloudApiError("账户余额不足（HTTP 402）")
    if r.status_code == 429:
        raise CloudApiError("被服务端限流（HTTP 429），请稍后重试")
    if r.status_code >= 400:
        detail = ""
        try:
            data = r.json()
            detail = (data.get("error") or {}).get("message") or data.get("message") or ""
        except Exception:
            detail = r.text[:200]
        raise CloudApiError(f"HTTP {r.status_code}：{detail or '请求失败'}")

    try:
        data = r.json()
        choice = data["choices"][0]
        msg = choice.get("message") or {}
        content = (msg.get("content") or "").strip()

        # 推理模型（如 deepseek-flash）会把 token 全花在 reasoning_content 上，
        # 导致 content 为空且 finish_reason=length，最后被误判为「模型未给出标签」。
        # 检测到这种情况时提高 max_tokens 自动重试一次；普通模型不会触发。
        if not content and not _empty_retried:
            if msg.get("reasoning_content") or choice.get("finish_reason") == "length":
                payload2 = dict(payload)
                cur = int(payload2.get("max_tokens") or 64)
                payload2["max_tokens"] = 1024 if cur < 256 else min(max(cur * 8, 1024), 4096)
                print("模型输出为空（推理耗尽 token），以 max_tokens=%s 重试" % payload2["max_tokens"],
                      file=sys.stderr)
                return _cloud_request(payload2, True)

        if not content:
            raise CloudApiError(
                "模型没有给出可见标签（finish_reason=%s）。\n"
                "若是推理模型耗尽了 token，可换用非推理模型（如 deepseek-chat）"
                "或支持视觉的模型。" % choice.get("finish_reason"))
        return content
    except CloudApiError:
        raise
    except Exception:
        raise CloudApiError("服务端返回格式无法识别（不是 OpenAI 兼容格式）")


def tag_text_cloud(text):
    payload = {
        "model": TEXT_MODEL,
        "temperature": 0.2,
        "max_tokens": 64,
        "messages": [{"role": "user", "content": build_text_prompt(text)}],
    }
    return split_model_tags(_cloud_request(payload))


def tag_image_cloud(file_path):
    ext = file_path.lower()
    mime = "image/png" if ext.endswith(".png") else "image/jpeg"
    try:
        with open(file_path, "rb") as f:
            b64 = base64.b64encode(f.read()).decode("utf-8")
    except Exception as e:
        raise RuntimeError(f"读取图片失败：{e}")

    payload = {
        "model": IMAGE_MODEL,
        "temperature": 0.2,
        "max_tokens": 64,
        "messages": [{
            "role": "user",
            "content": [
                {"type": "text", "text": IMAGE_PROMPT},
                {"type": "image_url", "image_url": {"url": f"data:{mime};base64,{b64}"}},
            ],
        }],
    }
    return split_model_tags(_cloud_request(payload))


# ============================================================
# 文本提取
# ============================================================
# 打标只需要前几千字（build_text_prompt 会截断）。
# 提取时就限量，避免为一个 500 页 PDF 把几十万字全读进内存再丢掉。
MAX_EXTRACT_CHARS = 20000


def _read_text_file(file_path):
    """读纯文本文件，自动探测编码。

    以前固定用 encoding="utf8", errors="ignore"：
    中文 Windows 上的 .txt/.csv 常是 GBK，按 utf8 解码得到的是乱码
    （实测 '这是一段中文说明文字'.encode('gbk') 按 utf8+ignore 解码只剩 'һ˵'），
    而且 errors="ignore" 会静默丢弃字节，不报任何错 ——
    结果就是「标签生成成功但内容全是乱码」，很难排查。

    策略：先试 utf-8（含 BOM），失败再试 gbk（中文 Windows 常用），
    都失败才退回 utf-8+replace（保证不抛异常）。
    """
    try:
        with open(file_path, "rb") as f:
            raw = f.read(MAX_EXTRACT_CHARS * 4)
    except OSError:
        raise

    if raw.startswith(b"\xef\xbb\xbf"):        # UTF-8 BOM
        return raw[3:].decode("utf-8", errors="replace")

    for enc in ("utf-8", "gbk"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    # 两种都失败（可能是其它编码或二进制内容）：用 replace 保证不抛
    return raw.decode("utf-8", errors="replace")


def extract_text(file_path):
    ext = file_path.lower()

    # 纯文本：不需要第三方库
    if ext.endswith(TEXT_EXTS):
        return _read_text_file(file_path)[:MAX_EXTRACT_CHARS]

    if ext.endswith(PDF_EXTS):
        try:
            from pypdf import PdfReader
        except ImportError as e:
            raise DependencyError(f"pypdf 未安装（pip install pypdf）：{e}")
        reader = PdfReader(file_path)
        # 逐页提取，攒够上限就停 —— 不再把整份 PDF 的文字全读进内存。
        parts = []
        total = 0
        for page in reader.pages:
            try:
                txt = page.extract_text() or ""
            except Exception:
                txt = ""
            parts.append(txt)
            total += len(txt)
            if total >= MAX_EXTRACT_CHARS:
                break
        return "\n".join(parts)[:MAX_EXTRACT_CHARS]

    if ext.endswith(DOCX_EXTS):
        try:
            from docx import Document
        except ImportError as e:
            raise DependencyError(f"python-docx 未安装（pip install python-docx）：{e}")
        doc = Document(file_path)
        parts = []
        total = 0
        for p in doc.paragraphs:
            parts.append(p.text)
            total += len(p.text)
            if total >= MAX_EXTRACT_CHARS:
                break
        return "\n".join(parts)[:MAX_EXTRACT_CHARS]

    # 图片交给视觉模型；其它类型由 main() 判为不支持
    return None


def print_result(fp, tags=None, error=None):
    data = {"file": fp, "tags": tags or []}
    if error:
        data["error"] = error
    print(json.dumps(data))


def probe_cloud():
    """【测试连接】专用：走与实际打标完全相同的云端请求路径，只发 1 个 token。"""
    if PROVIDER != "api":
        return {"ok": False, "error": "当前不是云端 API 模式"}
    if not API_BASE:
        return {"ok": False, "error": "未配置 Base URL"}
    if not TEXT_MODEL:
        return {"ok": False, "error": "未配置文本模型"}
    payload = {
        "model": TEXT_MODEL,
        "temperature": 0,
        "max_tokens": 1,
        "messages": [{"role": "user", "content": "ping"}],
    }
    try:
        _cloud_request(payload)
        return {"ok": True, "host": _cloud_host()}
    except CloudApiError as e:
        return {"ok": False, "error": str(e)}
    except Exception as e:
        return {"ok": False, "error": "探测失败：%s：%s" % (type(e).__name__, _short_net_msg(e))}


def main():
    ollama_proc = None
    try:
        if len(sys.argv) >= 2 and sys.argv[1] == "--probe":
            # ensure_ascii=True（默认）：输出纯 ASCII（中文转成 \uXXXX）。
            # 必须这样 —— C++ 端用 QJsonDocument::fromJson() 解析，只认 UTF-8；
            # 而中文 Windows（ACP=936）下 Python 的 stdout 默认是 GBK，
            # 用 ensure_ascii=False 会写出 GBK 字节 -> C++ 解析失败、界面只显乱码。
            print(json.dumps(probe_cloud()))
            return

        if len(sys.argv) >= 2 and sys.argv[1] == "--warmup":
            model = sys.argv[2] if len(sys.argv) >= 3 else ""
            if not model:
                print(json.dumps({"ok": False, "error": "缺少要预热 Ollama 的模型名"}))
                return
            print(json.dumps(warmup_model(model)))
            return

        if len(sys.argv) >= 2 and sys.argv[1] == "--release":
            # 卸载模型，释放它占的内存。
            # C++ 端按模型分组处理时，在切换到下一个模型前调用它 ——
            # 本机 16GB 装不下两个 7B 模型时，上一个不卸掉，
            # 新模型会因内存不足加载失败（报错文案是含糊的「加载超时」）。
            model = sys.argv[2] if len(sys.argv) >= 3 else ""
            if not model:
                print(json.dumps({"ok": False, "error": "缺少要卸载的 Ollama 模型名"}))
                return
            bReleased = release_model(model)
            print(json.dumps({"ok": bReleased, "model": model,
                              "released": bReleased}))
            return

        if len(sys.argv) < 2:
            print(json.dumps({"error": "缺少文件路径参数"}))
            return

        fp = sys.argv[1]
        kind = file_kind(fp)
        if kind == "unsupported":
            print_result(fp, error="不支持的文件类型：%s" % (os.path.splitext(fp)[1] or "无扩展名"))
            return

        # ---------------- 云端 API ----------------
        if PROVIDER == "api":
            model = IMAGE_MODEL if kind == "image" else TEXT_MODEL
            if not model:
                print_result(fp, error="云端模式没有配置%s模型（请在【AI 打标设置】里填写）"
                                       % ("视觉" if kind == "image" else "文本"))
                return
            try:
                if kind == "image":
                    tags = tag_image_cloud(fp)
                else:
                    text = extract_text(fp)
                    if not text or not text.strip():
                        print_result(fp, error="没有从文件里提取到可分析的文字")
                        return
                    tags = tag_text_cloud(text)
            except DependencyError as e:
                print_result(fp, error="缺少依赖：%s" % e)
                return
            except (CloudApiError, RuntimeError) as e:
                print_result(fp, error="处理失败：%s" % e)
                return
            except Exception as e:
                print_result(fp, error="处理失败：%s" % e)
                return
            print_result(fp, tags=tags)
            return

        # ---------------- 本地 Ollama ----------------
        if not is_ollama_running():
            ollama_proc = start_ollama_llm(["ollama", "serve"])

        model = IMAGE_MODEL if kind == "image" else TEXT_MODEL
        if not is_model_available(model):
            print_result(fp, error="模型 %s 未安装，请先执行 `ollama pull %s`" % (model, model))
            return

        try:
            if kind == "image":
                tags = tag_image_ollama(fp)
            else:
                text = extract_text(fp)
                if not text or not text.strip():
                    print_result(fp, error="没有从文件里提取到可分析的文字")
                    return
                tags = tag_text_ollama(text)
        except DependencyError as e:
            print_result(fp, error="缺少依赖：%s" % e)
            return
        except RuntimeError as e:
            print_result(fp, error="处理失败：%s" % e)
            return
        except Exception as e:
            print_result(fp, error="处理失败：%s" % e)
            return

        print_result(fp, tags=tags)

    finally:
        if ollama_proc is not None:
            try:
                ollama_proc.terminate()
                ollama_proc.wait(timeout=5)
            except Exception:
                try:
                    ollama_proc.kill()
                except Exception:
                    pass


if __name__ == "__main__":
    main()
