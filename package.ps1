<#
.SYNOPSIS
    一键打包 FileMarker 绿色版（windeployqt + 附带 DLL + 压缩包）。

.DESCRIPTION
    把编译好的 exe 放进一个独立目录，用 windeployqt 补齐 Qt 运行库，
    再拷上本工程自己的 sqlite3.dll 和 AI 打标脚本，最后压成 zip。

    产物：
      dist\FileMarker-portable\        可直接运行的目录
      dist\FileMarker-<yyyymmdd-HHmmss>.zip

.PARAMETER BuildDir
    构建目录（含 debug 或 release 子目录），相对本脚本所在目录，默认 ..\build-qt6。

.PARAMETER Config
    Debug 或 Release，默认 Release（打包一般用 release）。

.PARAMETER OutDir
    输出目录，默认 dist。

.PARAMETER QtDir
    Qt 的 mingw 套件目录（形如 ...\6.9.3\mingw_64）。
    不传时依次尝试：环境变量 QTDIR → .pro.user 里 qmake 记录的路径 → PATH 中的 qmake → 常见安装位置。

.PARAMETER WithAI
    额外打一个"离线 AI 包"（FileMarker-AI-portable）。
    包含：便携版 Ollama（CPU-only，约 40 MB）+ 可选的模型 + 可选的 Python。
    不带这个开关时，主包仍是原来的 34 MB 纯软件包。

.PARAMETER WithModels
    配合 -WithAI：把本机已下载的 Ollama 模型一并打包（很大，qwen2.5:7b + qwen2.5vl:7b 约 10 GB）。
    需要配合 -ModelsDir 指定来源目录；不指定时自动找本机常见的模型目录。

.PARAMETER ModelsDir
    模型来源目录（含 manifests/ 与 blobs/ 的那层）。
    不指定时依次尝试：环境变量 OLLAMA_MODELS → E:\models → %LOCALAPPDATA%\Programs\Ollama\models。

.PARAMETER WithPython
    配合 -WithAI：把 Python 解释器 + 依赖库也打进去（用 python.org 的 embeddable 包，
    约 30 MB + 依赖）。不打的话，用户的机器上必须自己装 Python 并 pip install 依赖。

.PARAMETER OllamaDir
    便携版 Ollama 的来源目录（装了 Ollama 的那台机器上）。
    不指定时自动找：%LOCALAPPDATA%\Programs\Ollama → %ProgramFiles%\Ollama。

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File package.ps1
    powershell -ExecutionPolicy Bypass -File package.ps1 -Config Debug -BuildDir ..\build-qt6
    powershell -ExecutionPolicy Bypass -File package.ps1 -QtDir "D:\Qt\6.9.3\mingw_64"
    powershell -ExecutionPolicy Bypass -File package.ps1 -WithAI
    powershell -ExecutionPolicy Bypass -File package.ps1 -WithAI -WithModels -ModelsDir "E:\models"
#>
param(
    [string] $BuildDir = "..\build-qt6",
    [ValidateSet("Debug", "Release")]
    [string] $Config = "Release",
    [string] $OutDir = "dist",
    [string] $QtDir = "",
    [switch] $WithAI,
    [switch] $WithModels,
    [string] $ModelsDir = "",
    [switch] $WithPython,
    [string] $OllamaDir = ""
)

$ErrorActionPreference = "Stop"

# ---- 路径 ----
$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

# 找 Qt 套件目录：参数 > QTDIR 环境变量 > .pro.user 里记录的路径 > PATH 中的 qmake > 常见安装位置
function Resolve-QtDir {
    param([string] $Explicit, [string] $ProjectRoot)

    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Explicit) { $candidates.Add($Explicit) }
    if ($env:QTDIR) { $candidates.Add($env:QTDIR) }

    # Qt Creator 会把套件路径记在 .pro.user 里，有就直接用
    $proUser = Join-Path $ProjectRoot "FileMarker.pro.user"
    if (Test-Path $proUser) {
        $match = Select-String -Path $proUser -Pattern 'mingw_64' -List
        if ($match) {
            $found = [regex]::Match($match.Line, '[A-Za-z]:[\\/][^"'';]*mingw_64')
            if ($found.Success) { $candidates.Add($found.Value) }
        }
    }

    $qmake = Get-Command qmake.exe -ErrorAction SilentlyContinue
    if ($qmake) { $candidates.Add((Split-Path -Parent $qmake.Source | Split-Path -Parent) + "\bin") }

    # 常见安装位置：<root>\<版本>\mingw_64（如 E:\V_C\Qt\6.9.3\mingw_64）
    foreach ($root in @("E:\V_C\Qt", "C:\Qt", "D:\Qt")) {
        if (-not (Test-Path $root)) { continue }
        Get-ChildItem $root -Directory -ErrorAction SilentlyContinue | ForEach-Object {
            $kit = Join-Path $_.FullName "mingw_64"
            if (Test-Path $kit) { $candidates.Add($kit) }
            Get-ChildItem $_.FullName -Directory -ErrorAction SilentlyContinue | ForEach-Object {
                $inner = Join-Path $_.FullName "mingw_64"
                if (Test-Path $inner) { $candidates.Add($inner) }
            }
        }
    }

    foreach ($c in $candidates) {
        if (-not $c) { continue }
        if (Test-Path (Join-Path $c "bin\windeployqt.exe")) { return $c }
    }
    return ""
}

if (-not $QtDir) { $QtDir = Resolve-QtDir -Explicit "" -ProjectRoot $ProjectRoot }
if (-not $QtDir -or -not (Test-Path (Join-Path $QtDir "bin\windeployqt.exe"))) {
    throw ("找不到 Qt 套件目录。请用 -QtDir 指定，例如：" + [Environment]::NewLine +
           '  powershell -File package.ps1 -QtDir "D:\Qt\6.9.3\mingw_64"' + [Environment]::NewLine +
           "也可以设置环境变量 QTDIR 指向该目录。")
}

$QtBin = Join-Path $QtDir "bin"
$WindepLoy = Join-Path $QtBin "windeployqt.exe"
Write-Host "==> 使用 Qt：$QtDir" -ForegroundColor Cyan

# 找配套的 MinGW 工具链 bin（windeployqt --compiler-runtime 要用它拷 libgcc/libstdc++ 等运行时 DLL）。
# Qt 装在 <root>\Tools\mingw<版本>_64\bin，版本号随 Qt 变，所以按目录通配找而不是写死版本。
$MinGwBin = ""
$qtRoot = Split-Path -Parent (Split-Path -Parent $QtDir)   # <root>
$toolsDir = Join-Path $qtRoot "Tools"
if (Test-Path $toolsDir) {
    $mingwBin = Get-ChildItem $toolsDir -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -like "mingw*_64" } |
        ForEach-Object { Join-Path $_.FullName "bin" } |
        Where-Object { Test-Path (Join-Path $_ "g++.exe") } |
        Select-Object -First 1
    if ($mingwBin) { $MinGwBin = $mingwBin }
}
if (-not $MinGwBin) {
    # 退而求其次：用 PATH 里已有的 g++ 所在目录
    $gpp = Get-Command g++.exe -ErrorAction SilentlyContinue
    if ($gpp) { $MinGwBin = Split-Path -Parent $gpp.Source }
}
if ($MinGwBin) {
    Write-Host "==> 使用 MinGW：$MinGwBin" -ForegroundColor Cyan
} else {
    Write-Host "    ! 找不到 MinGW 工具链，打包出的 exe 可能缺少 libgcc/libstdc++ 运行库。" -ForegroundColor Yellow
}

$subDir = if ($Config -eq "Debug") { "debug" } else { "release" }
$exePath = Join-Path (Join-Path $ProjectRoot $BuildDir) (Join-Path $subDir "FileMarker.exe")
if (-not (Test-Path $exePath)) {
    throw "找不到可执行文件：$exePath（请先构建 $Config 版本）"
}

$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$stageName = "FileMarker-portable"
$distRoot = Join-Path $ProjectRoot $OutDir
$stageDir = Join-Path $distRoot $stageName
$zipPath = Join-Path $distRoot ("FileMarker-{0}.zip" -f $stamp)

Write-Host "==> 清理旧的打包目录" -ForegroundColor Cyan
if (Test-Path $stageDir) { Remove-Item $stageDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stageDir | Out-Null

Write-Host "==> 拷贝可执行文件" -ForegroundColor Cyan
Copy-Item $exePath $stageDir

Write-Host "==> windeployqt 补齐 Qt 运行库" -ForegroundColor Cyan
$env:PATH = "$QtBin;$MinGwBin;$env:PATH"
$deployArgs = @(
    "--no-system-d3d-compiler",
    "--no-opengl-sw",
    "--compiler-runtime",
    "`"$($stageDir)\FileMarker.exe`""
)
# 注意：Qt 6 的 mingw 套件只带 release 版插件（plugins/platforms/qwindows.dll），
# 没有 qwindowsd.dll 这类调试版插件。带 --debug 时 windeployqt 会去找调试版平台插件，
# 找不到就报 "Unable to find the platform plugin." 并以退出码 1 失败。
# 所以这里对 Debug 也按 release 模式部署 —— 运行库（Qt6*.dll）与插件两边通用，
# Debug 版 exe 链接的正是同一套 Qt6 DLL。
# windeployqt 会把一些无害的警告（例如找不到 dxcompiler.dll）写到 stderr，
# 而 $ErrorActionPreference="Stop" 会把 stderr 输出当成致命错误直接中断脚本。
# 这里临时放宽：真正的失败用退出码判断。
$prevPref = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$out = & $WindepLoy @deployArgs 2>&1
$deployExit = $LASTEXITCODE
$ErrorActionPreference = $prevPref
if ($deployExit -ne 0) {
    Write-Host $out
    throw "windeployqt 失败（exit=$deployExit）"
}

Write-Host "==> 拷贝工程自带的运行时文件" -ForegroundColor Cyan
# sqlite3.dll 是本工程自己链接的，windeployqt 不认识
$libDir = Join-Path $ProjectRoot "lib"
if (Test-Path $libDir) {
    Get-ChildItem $libDir -Filter *.dll | ForEach-Object {
        Copy-Item $_.FullName $stageDir
        Write-Host ("    + {0}" -f $_.Name)
    }
}
# Qt 自带控件的中文翻译（文件对话框、消息框的按钮等）。
# windeployqt 会把所有语言的 .qm 都拷过来（几十种、多出 5 MB），这里只留中文。
# Qt6 的控件文案在 qtbase_*.qm 里，qt_*.qm 是 Qt5 时代的旧文件名，两种都带上以防万一。
$keepQm = @("qtbase_zh_CN.qm", "qtbase_zh_TW.qm", "qt_zh_CN.qm", "qt_zh_TW.qm")
$translationsDir = Join-Path $stageDir "translations"
if (Test-Path $translationsDir) {
    Get-ChildItem $translationsDir -Filter "*.qm" |
        Where-Object { $_.Name -notin $keepQm } |
        ForEach-Object { Remove-Item $_.FullName -Force }
}
$qtTranslationsSrc = Join-Path (Split-Path -Parent $QtBin) "translations"
foreach ($qm in $keepQm) {
    $src = Join-Path $qtTranslationsSrc $qm
    if (Test-Path $src) {
        New-Item -ItemType Directory -Force -Path $translationsDir | Out-Null
        Copy-Item $src $translationsDir -Force
        Write-Host ("    + translations/{0}" -f $qm)
    }
}

# AI 打标脚本：程序和脚本在同一目录才能找到
$pyScript = Join-Path $ProjectRoot "extract_and_tag.py"
if (Test-Path $pyScript) {
    Copy-Item $pyScript $stageDir
    Write-Host "    + extract_and_tag.py"
}
# 首次运行需要的说明
$readme = Join-Path $stageDir "使用说明.txt"
@"
FileMarker 绿色版（打包于 $(Get-Date -Format "yyyy-MM-dd HH:mm:ss")）

1. 直接双击 FileMarker.exe 运行，不需要安装。
2. 标签保存在文件的 NTFS 数据流里：文件拷到 U 盘(FAT32)、压缩包、网盘时会丢失，
   建议先在程序里【文件 → 导出标签…】备份。
3. AI 自动打标需要本机有 python，并安装 extract_and_tag.py 依赖的库；
   脚本就在本目录，可在【帮助 → 检查 AI 打标环境…】里自检。
$(if ($WithAI) { @"
   —— 本包已附带离线 AI 组件（ai 子目录），不需要另外安装：
      · ai\ollama\   便携版 Ollama（纯 CPU，无需显卡）
      · ai\models\   模型文件$(if ($WithModels) { "（已包含）" } else { "（未包含，需自行下载或用 ollama pull）" })
      · ai\python\   便携版 Python$(if ($WithPython) { "（已包含）" } else { "（未包含，需要本机有 Python）" })
      程序会自动优先使用这些便携组件。
"@ } else { "" })
4. 标签库存在同目录的 labels.xml，偏好设置在同目录的 FileMarker.ini。
"@ | Set-Content -Path $readme -Encoding UTF8

# ============================================================
# 离线 AI 包（可选，-WithAI）
# ============================================================
# 单独打一个包，不塞进主包：主包保持 34 MB，AI 组件近 40 MB 起（还可能带几 GB 模型）。
# 目录布局（程序按这个约定探测）：
#   ai\ollama\ollama.exe + lib\ollama\*.dll   便携版 Ollama
#   ai\models\manifests\ + blobs\            模型
#   ai\python\python.exe                     便携版 Python
$aiStageDir = $null
$aiZipPath = $null

function Resolve-OllamaDir {
    param([string] $Explicit)
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Explicit) { $candidates.Add($Explicit) }
    $candidates.Add((Join-Path $env:LOCALAPPDATA "Programs\Ollama"))
    $candidates.Add((Join-Path $env:ProgramFiles "Ollama"))
    $candidates.Add((Join-Path ${env:ProgramFiles(x86)} "Ollama"))
    foreach ($c in $candidates) {
        if ($c -and (Test-Path (Join-Path $c "ollama.exe"))) { return $c }
    }
    return ""
}

function Resolve-ModelsDir {
    param([string] $Explicit)
    $candidates = New-Object System.Collections.Generic.List[string]
    if ($Explicit) { $candidates.Add($Explicit) }
    if ($env:OLLAMA_MODELS) { $candidates.Add($env:OLLAMA_MODELS) }
    $candidates.Add("E:\models")
    $candidates.Add((Join-Path $env:LOCALAPPDATA "Programs\Ollama\models"))
    foreach ($c in $candidates) {
        # 必须有 manifests 且非空，才算是一个真正的模型目录
        if ($c -and (Test-Path (Join-Path $c "manifests"))) {
            $n = (Get-ChildItem (Join-Path $c "manifests") -Recurse -File -ErrorAction SilentlyContinue |
                  Measure-Object).Count
            if ($n -gt 0) { return $c }
        }
    }
    return ""
}

if ($WithAI) {
    Write-Host ""
    Write-Host "==> 打包离线 AI 组件" -ForegroundColor Cyan

    $aiStageDir = Join-Path $distRoot "FileMarker-AI-portable"
    $aiZipPath  = Join-Path $distRoot ("FileMarker-AI-{0}.zip" -f $stamp)

    if (Test-Path $aiStageDir) { Remove-Item $aiStageDir -Recurse -Force }
    New-Item -ItemType Directory -Force -Path $aiStageDir | Out-Null

    # ---------- 便携版 Ollama ----------
    $srcOllama = Resolve-OllamaDir -Explicit $OllamaDir
    if (-not $srcOllama) {
        Write-Host "    ! 找不到本机 Ollama 安装目录，跳过便携版 Ollama。" -ForegroundColor Yellow
        Write-Host "      可用 -OllamaDir 指定，或先用 -WithAI 之外的方式装好 Ollama。" -ForegroundColor Yellow
    } else {
        $dstOllama = Join-Path $aiStageDir "ai\ollama"
        New-Item -ItemType Directory -Force -Path $dstOllama | Out-Null
        Copy-Item (Join-Path $srcOllama "ollama.exe") $dstOllama
        Write-Host "    + ai\ollama\ollama.exe"

        # 只拷 CPU 推理必需的 ggml-*.dll（约 8 MB）。
        # 完整安装里的 cuda_v12/cuda_v13/rocm/vulkan 有 4.8 GB，
        # 对"没独显也能跑"的便携包毫无意义，需要 GPU 加速的用户自己装官方版。
        $srcLib = Join-Path $srcOllama "lib\ollama"
        if (Test-Path $srcLib) {
            $dstLib = Join-Path $dstOllama "lib\ollama"
            New-Item -ItemType Directory -Force -Path $dstLib | Out-Null
            Get-ChildItem $srcLib -Filter "ggml-*.dll" | ForEach-Object {
                Copy-Item $_.FullName $dstLib
                Write-Host ("    + ai\ollama\lib\ollama\{0}" -f $_.Name)
            }
        } else {
            Write-Host "    ! 找不到 $srcLib，拷不到 ggml 运行库，便携版可能起不来。" -ForegroundColor Yellow
        }
    }

    # ---------- 模型 ----------
    if ($WithModels) {
        $srcModels = Resolve-ModelsDir -Explicit $ModelsDir
        if (-not $srcModels) {
            Write-Host "    ! 找不到模型目录，跳过模型打包（可用 -ModelsDir 指定）。" -ForegroundColor Yellow
        } else {
            Write-Host ("    复制模型（来自 {0}，可能耗时较久）…" -f $srcModels) -ForegroundColor Cyan
            $dstModels = Join-Path $aiStageDir "ai\models"
            New-Item -ItemType Directory -Force -Path $dstModels | Out-Null
            # manifests 很小，blobs 是几十 GB 的权重文件
            if (Test-Path (Join-Path $srcModels "manifests")) {
                Copy-Item (Join-Path $srcModels "manifests") $dstModels -Recurse
                Write-Host "    + ai\models\manifests"
            }
            if (Test-Path (Join-Path $srcModels "blobs")) {
                Write-Host "    + ai\models\blobs（权重文件，体积大，耐心等待）"
                Copy-Item (Join-Path $srcModels "blobs") $dstModels -Recurse
            }
        }
    } else {
        # 目录占位 + 说明，方便用户自己把模型放进来
        $dstModels = Join-Path $aiStageDir "ai\models"
        New-Item -ItemType Directory -Force -Path $dstModels | Out-Null
        @"
模型文件放在本目录（ai\models）下。

方式一（推荐）：让 FileMarker 自己下载。
    打开 FileMarker → 【文件 → AI 打标设置…】→ 选好模型 → 触发一次 AI 打标，
    程序会自动 ollama pull。

方式二：手动放已有的 Ollama 模型目录。
    把别的机器上的 <模型目录> 整个拷到本目录，
    要求里面有 manifests\ 和 blobs\ 两个子目录。

方式三：从 GGUF 权重导入（需要本包里有 ollama.exe）。
    把 .gguf 权重和 Modelfile 放本目录，Modelfile 内容形如：
        FROM ./Qwen2.5-7B-Instruct-Q4_K_M.gguf
    然后在命令行执行：
        .\ai\ollama\ollama.exe create mymodel -f .\Modelfile
"@ | Set-Content -Path (Join-Path $dstModels "放模型说明.txt") -Encoding UTF8
    }

    # ---------- 便携版 Python ----------
    if ($WithPython) {
        # 用 python.org 的 embeddable 包：一个 zip，解压即用，自带 python.exe。
        # 这里不自动下载（打包机可能没网），而是检测本机是否有可复用的 embeddable 目录。
        $pyEmbed = $env:FM_PYTHON_EMBED
        if ($pyEmbed -and (Test-Path (Join-Path $pyEmbed "python.exe"))) {
            $dstPy = Join-Path $aiStageDir "ai\python"
            New-Item -ItemType Directory -Force -Path $dstPy | Out-Null
            Copy-Item (Join-Path $pyEmbed "*") $dstPy -Recurse
            Write-Host "    + ai\python\（来自 $pyEmbed）"
        } else {
            Write-Host "    ! 未找到 embeddable Python，跳过。" -ForegroundColor Yellow
            Write-Host "      下载 https://www.python.org/ftp/python/3.12.7/python-3.12.7-embed-amd64.zip" -ForegroundColor Yellow
            Write-Host "      解压后设置环境变量 FM_PYTHON_EMBED 指向该目录再打包。" -ForegroundColor Yellow
        }
    }

    @"
FileMarker 离线 AI 组件（打包于 $(Get-Date -Format "yyyy-MM-dd HH:mm:ss")）

本目录不是独立程序，要和 FileMarker 绿色版放在一起使用：
    FileMarker-portable\FileMarker.exe
    FileMarker-AI-portable\ai\...        ← 本目录的内容
把 ai 子目录整个拷到 FileMarker.exe 所在的目录即可。

1. ai\ollama\   便携版 Ollama（纯 CPU，约 40 MB）。
                 没有显卡也能跑，只是速度比 GPU 慢。
                 需要 GPU 加速的话，装官方版 Ollama 即可，程序会优先用便携版。
2. ai\models\   模型文件。$(if ($WithModels) { "本包已包含模型。" } else { "本包未包含模型，详见目录里的说明文件。" })
3. ai\python\   便携版 Python。$(if ($WithPython) { "本包已包含。" } else { "本包未包含，用户的机器需要自己装 Python。" })

许可说明：
    Ollama 采用 MIT 许可；随包分发的模型各自遵循其模型卡上的许可
    （qwen2.5 / qwen2.5vl 为 Apache-2.0）。
"@ | Set-Content -Path (Join-Path $aiStageDir "使用说明.txt") -Encoding UTF8
}

Write-Host "==> 压缩" -ForegroundColor Cyan
if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
Compress-Archive -Path $stageDir -DestinationPath $zipPath -CompressionLevel Optimal

$dirSizeMb = [math]::Round(((Get-ChildItem $stageDir -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1)
$zipSizeMb = [math]::Round(((Get-Item $zipPath).Length / 1MB), 1)

Write-Host ""
Write-Host "打包完成：" -ForegroundColor Green
Write-Host ("  目录：{0}  ({1} MB)" -f $stageDir, $dirSizeMb)
Write-Host ("  压缩：{0}  ({1} MB)" -f $zipPath, $zipSizeMb)

if ($WithAI -and $aiStageDir -and (Test-Path $aiStageDir)) {
    Write-Host ""
    Write-Host "打包离线 AI 组件：" -ForegroundColor Green
    if (Test-Path $aiZipPath) { Remove-Item $aiZipPath -Force }
    Compress-Archive -Path $aiStageDir -DestinationPath $aiZipPath -CompressionLevel Optimal

    $aiDirSizeMb = [math]::Round(((Get-ChildItem $aiStageDir -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1)
    $aiZipSizeMb = [math]::Round(((Get-Item $aiZipPath).Length / 1MB), 1)
    Write-Host ("  目录：{0}  ({1} MB)" -f $aiStageDir, $aiDirSizeMb)
    Write-Host ("  压缩：{0}  ({1} MB)" -f $aiZipPath, $aiZipSizeMb)
    Write-Host ""
    Write-Host "用法：把 ai 子目录拷到 FileMarker.exe 所在目录，程序会自动优先使用。" -ForegroundColor Cyan
}
