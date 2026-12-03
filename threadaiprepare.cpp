#include "threadaiprepare.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QProcess>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QThread>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include <atomic>

#include "common.h"
#include "utility.h"

namespace {

const int kPythonInstallTimeoutMs = 20 * 60 * 1000;   // 静默安装 Python 最多等 20 分钟
const int kOllamaInstallTimeoutMs = 20 * 60 * 1000;   // 静默安装 Ollama 最多等 20 分钟
const int kPipTimeoutMs = 20 * 60 * 1000;             // pip 安装依赖库
const int kModelPullTimeoutMs = 0;                    // 模型下载不限时（用户可停止）

const char kPythonInstallerUrl[] =
    "https://www.python.org/ftp/python/3.12.7/python-3.12.7-amd64.exe";
const char kOllamaInstallerUrl[] = "https://ollama.com/download/OllamaSetup.exe";

/**
 * 清理一行命令输出：
 * - 去掉 ollama 进度条带的 ANSI 转义序列（ESC[?2026h、ESC[K、光标移动等），
 *   否则日志区里全是乱码；
 * - 去掉其它不可见控制字符，并把长度限制在合理范围内。
 */
QString clampLine(const QString &sLine)
{
    static const QRegularExpression ansi(QStringLiteral("\x1b\[[0-9;?]*[A-Za-z]"));
    static const QRegularExpression controlChars(QStringLiteral("[\x00-\x08\x0B\x0C\x0E-\x1F\x7F]"));

    QString s = sLine;
    s.remove(ansi);
    s.remove(controlChars);
    s = s.trimmed();
    if (s.size() > 300)
        s = s.left(300) + QStringLiteral("…");
    return s;
}

}   // namespace

ThreadAIPrepare::ThreadAIPrepare(QObject *parent)
    : QThread(parent)
{
    m_ai = AiSettings::load();
    m_sTextModel = m_ai.textModel();
    m_sImageModel = m_ai.imageModel();
}

void ThreadAIPrepare::setNeededModels(bool bText, bool bImage)
{
    m_bNeedTextModel = bText;
    m_bNeedImageModel = bImage;
}

void ThreadAIPrepare::requestStop()
{
    m_bStop = true;
}

void ThreadAIPrepare::log(const QString &sLine)
{
    const QString s = clampLine(sLine);
    if (s.isEmpty() || s == m_sLastLog)
        return;

    // ollama pull 的进度条会飞快刷新；节流成最多每 250ms 一条，
    // 否则日志区里全是同一行的百分比，用户根本看不清在干什么。
    static const QRegularExpression progressRe(QStringLiteral("^pulling .*%"));
    if (progressRe.match(s).hasMatch()) {
        if (m_logTimer.isValid() && m_logTimer.elapsed() < 250)
            return;
        m_logTimer.restart();
    }

    m_sLastLog = s;
    emit sendLog(s);
}

void ThreadAIPrepare::addToPath(const QString &sDir)
{
    if (sDir.isEmpty())
        return;
    const QString sPath = QString::fromLocal8Bit(qgetenv("PATH"));
    if (sPath.contains(sDir, Qt::CaseInsensitive))
        return;
    // 改当前进程的 PATH：后续 QProcess 启动的 python / ollama 就能直接找到，
    // 不用让用户重开程序。
    qputenv("PATH", QDir::toNativeSeparators(sDir + QLatin1Char(';') + sPath).toLocal8Bit());
    log(tr("已把 %1 加入本程序的 PATH").arg(QDir::toNativeSeparators(sDir)));
}

QString ThreadAIPrepare::runCapture(const QString &sProgram, const QStringList &args, int nTimeoutMs)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    p.start(sProgram, args);
    if (!p.waitForStarted(5000))
        return QString();
    if (!p.waitForFinished(nTimeoutMs > 0 ? nTimeoutMs : 15000)) {
        p.kill();
        p.waitForFinished(2000);
        return QString();
    }
    return QString::fromUtf8(p.readAllStandardOutput());
}

bool ThreadAIPrepare::runTool(const QString &sProgram, const QStringList &args, int nTimeoutMs,
                              QString *psError, const QString &sStage,
                              const QProcessEnvironment *pEnv)
{
    if (m_bStop) {
        if (psError != nullptr)
            *psError = tr("已取消");
        return false;
    }
    if (!sStage.isEmpty())
        emit sendStage(sStage);
    log(QStringLiteral("> ") + QDir::toNativeSeparators(sProgram) + QLatin1Char(' ') + args.join(QLatin1Char(' ')));

    QProcess proc;
    proc.setProcessChannelMode(QProcess::MergedChannels);
    // 需要自定义环境时（如给预热脚本传 FM_AI_LOAD_TIMEOUT）才覆盖，
    // 否则沿用系统环境。
    if (pEnv != nullptr)
        proc.setProcessEnvironment(*pEnv);
    proc.start(sProgram, args);
    if (!proc.waitForStarted(15000)) {
        if (psError != nullptr)
            *psError = tr("无法启动：%1").arg(QDir::toNativeSeparators(sProgram));
        log(*psError);
        return false;
    }

    QElapsedTimer timer;
    timer.start();
    bool bReportedTick = false;
    while (proc.state() != QProcess::NotRunning) {
        if (m_bStop) {
            proc.kill();
            proc.waitForFinished(3000);
            if (psError != nullptr)
                *psError = tr("已取消");
            return false;
        }
        proc.waitForReadyRead(250);

        const QString sChunk = QString::fromUtf8(proc.readAllStandardOutput());
        if (!sChunk.isEmpty()) {
            const QStringList lines = sChunk.split(QRegularExpression(QStringLiteral("[\r\n]+")),
                                                   Qt::SkipEmptyParts);
            for (const QString &sLine : lines)
                log(sLine);
        }

        if (nTimeoutMs > 0 && timer.elapsed() > nTimeoutMs) {
            proc.kill();
            proc.waitForFinished(3000);
            if (psError != nullptr)
                *psError = tr("命令超时（超过 %1 分钟）").arg(nTimeoutMs / 60000);
            log(*psError);
            return false;
        }
        // 大文件下载时每 30 秒提示一次"还在跑"，避免界面看起来卡死
        if (!bReportedTick && timer.elapsed() > 30000) {
            bReportedTick = true;
            log(tr("……仍在进行，已等待 %1 秒").arg(timer.elapsed() / 1000));
        }
    }

    const QString sRest = QString::fromUtf8(proc.readAllStandardOutput());
    if (!sRest.isEmpty()) {
        const QStringList lines = sRest.split(QRegularExpression(QStringLiteral("[\r\n]+")),
                                              Qt::SkipEmptyParts);
        for (const QString &sLine : lines)
            log(sLine);
    }

    if (m_bStop) {
        if (psError != nullptr)
            *psError = tr("已取消");
        return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit) {
        if (psError != nullptr)
            *psError = tr("命令异常退出：%1").arg(QDir::toNativeSeparators(sProgram));
        log(*psError);
        return false;
    }
    if (proc.exitCode() != 0) {
        if (psError != nullptr)
            *psError = tr("命令返回错误码 %1").arg(proc.exitCode());
        log(*psError);
        return false;
    }
    return true;
}

QString ThreadAIPrepare::findPython()
{
    // 便携包内置的 Python 优先：离线包要能在一台没装 Python 的机器上直接跑。
    const QString sPortable = Utility::portablePythonExe();
    if (!sPortable.isEmpty()) {
        log(tr("使用便携包内置的 Python：%1")
                .arg(QDir::toNativeSeparators(sPortable)));
        addToPath(QFileInfo(sPortable).absolutePath());
        return sPortable;
    }

    const QStringList candidates = {QStringLiteral("python"), QStringLiteral("python3"), QStringLiteral("py")};
    for (const QString &sName : candidates) {
        QProcess p;
        p.start(sName, QStringList() << QStringLiteral("-c")
                                     << QStringLiteral("import sys;print(sys.executable)"));
        if (!p.waitForFinished(8000) || p.exitCode() != 0)
            continue;
        const QString sPath = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
        if (!sPath.isEmpty() && QFileInfo::exists(sPath))
            return QDir::fromNativeSeparators(sPath);
    }

    // PATH 里没有时，看看 python.org 安装包默认的按用户安装目录
    const QString sPythonRoot = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
                                + QStringLiteral("/Programs/Python");
    QDir dir(sPythonRoot);
    const QStringList qLDirs = dir.entryList(QStringList() << QStringLiteral("Python3*"),
                                             QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::Reversed);
    for (const QString &sSub : qLDirs) {
        const QString sExe = dir.filePath(sSub + QStringLiteral("/python.exe"));
        if (QFileInfo::exists(sExe))
            return QDir::cleanPath(sExe);
    }
    return QString();
}

QString ThreadAIPrepare::findOllama()
{
    // 便携包内置的 Ollama 排在最前面，保证离线包「解压即用」：
    // 用户机器上装没装过 Ollama、在哪装的，都不影响。
    bool bPortable = false;
    const QString sResolved = Utility::resolveOllamaExe(&bPortable);
    if (!sResolved.isEmpty()) {
        if (bPortable)
            log(tr("使用便携包内置的 Ollama：%1")
                    .arg(QDir::toNativeSeparators(sResolved)));
        return sResolved;
    }
    return QString();
}

bool ThreadAIPrepare::moduleAvailable(const QString &sPython, const QString &sModule)
{
    QProcess p;
    p.start(sPython, QStringList() << QStringLiteral("-c")
                                   << QStringLiteral("import %1").arg(sModule));
    return p.waitForFinished(20000) && p.exitCode() == 0;
}

bool ThreadAIPrepare::pipAvailable(const QString &sPython)
{
    QProcess p;
    p.start(sPython, QStringList() << QStringLiteral("-m") << QStringLiteral("pip")
                                   << QStringLiteral("--version"));
    return p.waitForFinished(20000) && p.exitCode() == 0;
}

bool ThreadAIPrepare::serverUp()
{
    QTcpSocket socket;
    socket.connectToHost(QStringLiteral("127.0.0.1"), 11434);
    return socket.waitForConnected(1200);
}

bool ThreadAIPrepare::stepPython(QString *psPython, QString *psError)
{
    emit sendStage(tr("检查 Python…"));
    QString sPython = findPython();
    if (!sPython.isEmpty()) {
        log(tr("已找到 Python：%1").arg(sPython));
        addToPath(QFileInfo(sPython).absolutePath());
        *psPython = sPython;
        return true;
    }

    log(tr("没有找到 Python，开始自动下载官方安装包（约 25MB）…"));
    const QString sInstaller = QDir::temp().filePath(QStringLiteral("FileMarker_python_setup.exe"));
    if (!runTool(QStringLiteral("curl"),
                 QStringList() << QStringLiteral("-L") << QStringLiteral("--fail")
                               << QStringLiteral("--retry") << QStringLiteral("2")
                               << QStringLiteral("-o") << sInstaller
                               << QString::fromLatin1(kPythonInstallerUrl),
                 kPythonInstallTimeoutMs, psError,
                 tr("下载 Python 安装包…"))) {
        return false;
    }
    if (!QFileInfo::exists(sInstaller)) {
        *psError = tr("Python 安装包没有下载成功");
        return false;
    }

    // python.org 安装包：按当前用户安装、不弹界面、自动加 PATH 和 pip
    if (!runTool(sInstaller,
                 QStringList() << QStringLiteral("/quiet")
                               << QStringLiteral("InstallAllUsers=0")
                               << QStringLiteral("PrependPath=1")
                               << QStringLiteral("Include_pip=1")
                               << QStringLiteral("Include_launcher=1"),
                 kPythonInstallTimeoutMs, psError,
                 tr("正在静默安装 Python（约 1~2 分钟）…"))) {
        return false;
    }

    sPython = findPython();
    if (sPython.isEmpty()) {
        *psError = tr("Python 安装完成但仍找不到 python 命令，请手动安装后重试"
                      "（https://www.python.org/downloads/）");
        return false;
    }
    addToPath(QFileInfo(sPython).absolutePath());
    log(tr("Python 安装完成：%1").arg(sPython));
    *psPython = sPython;
    return true;
}

bool ThreadAIPrepare::stepPipModules(const QString &sPython, QString *psError)
{
    emit sendStage(tr("检查 Python 依赖库…"));
    const QList<QPair<QString, QString>> modules = {
        {QStringLiteral("requests"), QStringLiteral("requests")},
        {QStringLiteral("pypdf"), QStringLiteral("pypdf")},
        {QStringLiteral("docx"), QStringLiteral("python-docx")},
    };

    QStringList qLMissingPip;
    for (const auto &pair : modules) {
        if (moduleAvailable(sPython, pair.first)) {
            log(tr("依赖库已安装：%1").arg(pair.second));
        } else {
            log(tr("依赖库缺失：%1").arg(pair.second));
            qLMissingPip << pair.second;
        }
    }
    if (qLMissingPip.isEmpty())
        return true;

    if (!pipAvailable(sPython)) {
        log(tr("pip 不可用，先执行 python -m ensurepip…"));
        if (!runTool(sPython, QStringList() << QStringLiteral("-m") << QStringLiteral("ensurepip")
                                            << QStringLiteral("--upgrade"),
                     10 * 60 * 1000, psError, tr("安装 pip…"))) {
            return false;
        }
    }

    QStringList qLArgs = QStringList() << QStringLiteral("-m") << QStringLiteral("pip")
                                       << QStringLiteral("install") << QStringLiteral("--user")
                                       << QStringLiteral("--upgrade");
    qLArgs << qLMissingPip;
    if (!runTool(sPython, qLArgs, kPipTimeoutMs, psError,
                 tr("安装 Python 依赖库：%1…").arg(qLMissingPip.join(QStringLiteral(", "))))) {
        return false;
    }

    for (const QString &sPipName : qLMissingPip) {
        const QString sModule = (sPipName == QStringLiteral("python-docx")) ? QStringLiteral("docx")
                                                                            : sPipName;
        if (!moduleAvailable(sPython, sModule)) {
            *psError = tr("依赖库 %1 安装后仍无法导入，请手动执行：python -m pip install %2")
                           .arg(sPipName, sPipName);
            return false;
        }
    }
    log(tr("Python 依赖库安装完成"));
    return true;
}

bool ThreadAIPrepare::stepOllama(QString *psOllama, QString *psError)
{
    emit sendStage(tr("检查 Ollama…"));
    QString sOllama = findOllama();
    if (!sOllama.isEmpty()) {
        log(tr("已找到 Ollama：%1").arg(sOllama));
        addToPath(QFileInfo(sOllama).absolutePath());
        *psOllama = sOllama;
        return true;
    }

    log(tr("没有找到 Ollama，开始自动下载安装包（约 1GB，走 GitHub 下载）…"));
    const QString sInstaller = QDir::temp().filePath(QStringLiteral("FileMarker_OllamaSetup.exe"));
    if (!runTool(QStringLiteral("curl"),
                 QStringList() << QStringLiteral("-L") << QStringLiteral("--fail")
                               << QStringLiteral("--retry") << QStringLiteral("2")
                               << QStringLiteral("-o") << sInstaller
                               << QString::fromLatin1(kOllamaInstallerUrl),
                 kOllamaInstallTimeoutMs, psError,
                 tr("下载 Ollama 安装包…"))) {
        return false;
    }
    if (!QFileInfo::exists(sInstaller)) {
        *psError = tr("Ollama 安装包没有下载成功（可从 https://ollama.com/download 手动安装）");
        return false;
    }

    // Ollama 的 Windows 安装包是 Inno Setup：静默安装参数
    if (!runTool(sInstaller,
                 QStringList() << QStringLiteral("/VERYSILENT") << QStringLiteral("/NORESTART")
                               << QStringLiteral("/SUPPRESSMSGBOXES"),
                 kOllamaInstallTimeoutMs, psError,
                 tr("正在静默安装 Ollama…"))) {
        return false;
    }

    sOllama = findOllama();
    if (sOllama.isEmpty()) {
        *psError = tr("Ollama 安装完成但仍找不到 ollama 命令，请手动安装后重试"
                      "（https://ollama.com/download）");
        return false;
    }
    addToPath(QFileInfo(sOllama).absolutePath());
    log(tr("Ollama 安装完成：%1").arg(sOllama));
    *psOllama = sOllama;
    return true;
}

bool ThreadAIPrepare::ensureOllamaModelsDir()
{
    // ollama pull 只是客户端请求；真正把模型写到磁盘的是 ollama serve 进程，
    // 它启动时读环境变量 OLLAMA_MODELS 决定落盘目录（默认 C:\Users\<用户>\.ollama\models）。
    //
    // 目录来源由 Utility::resolveOllamaModelsDir() 决定（便携包 → 已有模型的目录 → AppData），
    // 这里做三件事：
    //   1) 进程级 qputenv —— 本次由本程序启动的 ollama serve / python 子进程立刻继承；
    //   2) 用户级持久变量 —— 以后用户手动/托盘启动 Ollama 也不会再落回 C 盘；
    //   3) 广播 WM_SETTINGCHANGE —— 让已运行的资源管理器等进程刷新环境。
    bool bPortable = false;
    const QString sDir = Utility::resolveOllamaModelsDir(m_ai.ollamaModelsDir, &bPortable);
    if (sDir.isEmpty()) {
        log(tr("无法确定 Ollama 模型目录"));
        return false;
    }
    const QString sNative = QDir::toNativeSeparators(sDir);

    qputenv("OLLAMA_MODELS", sDir.toLocal8Bit());

    bool bConfigChanged = false;
#ifdef Q_OS_WIN
    // 便携包的模型目录就在包内（相对 exe 的路径），写进注册表反而有害：
    // 用户把整个文件夹挪走/删掉后，注册表里就剩一条指向空路径的死配置。
    // 这种情况只设进程级变量，靠 ollama serve 继承即可。
    if (!bPortable) {
        QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Environment"), QSettings::NativeFormat);
        const QString sOld = reg.value(QStringLiteral("OLLAMA_MODELS"), QString()).toString();
        if (sOld.compare(sNative, Qt::CaseInsensitive) != 0) {
            reg.setValue(QStringLiteral("OLLAMA_MODELS"), sNative);
            reg.sync();
            bConfigChanged = true;
            SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                                reinterpret_cast<LPARAM>(L"Environment"),
                                SMTO_ABORTIFHUNG, 2000, nullptr);
            log(tr("已把 OLLAMA_MODELS 设为用户环境变量：%1").arg(sNative));
        }
    }
#else
    Q_UNUSED(bPortable);
#endif
    log(tr("Ollama 模型保存目录：%1").arg(sNative));
    m_bModelsDirChanged = bConfigChanged;
    m_sModelsDir = sDir;

    // 另外设置两个服务端环境变量（与 OLLAMA_MODELS 同理）：
    //   - OLLAMA_LOAD_TIMEOUT：模型冷启动的服务端超时，默认 5 分钟。
    //     无独显机器加载 7B 模型实测 207~321 秒，会超过默认 5 分钟，
    //     服务端先放弃并返回 "timed out waiting for llama runner to start"。
    //     注意：**请求体里没有 load_timeout 字段**（服务端会静默忽略），
    //     真正生效的只有这个进程环境变量。
    //   - OLLAMA_KEEP_ALIVE：模型在内存里的保活时长，默认 5 分钟太短 ——
    //     打标是"一个文件一个进程"连续跑的，中途卸载就得重新冷加载。
    const int nLoadTimeoutSec = qBound(60, m_ai.loadTimeoutSec, 1800);
    qputenv("OLLAMA_LOAD_TIMEOUT", QByteArray::number(nLoadTimeoutSec) + "s");
    qputenv("OLLAMA_KEEP_ALIVE", QByteArray("30m"));
    log(tr("Ollama 加载超时：%1 秒；模型保活：30 分钟").arg(nLoadTimeoutSec));
    return true;
}

bool ThreadAIPrepare::restartOllamaServer(const QString &sOllama, QString *psError)
{
    log(tr("Ollama 服务已在运行，正在重启以应用新的模型目录…"));

    // 只结束「我们即将重启的那个 ollama.exe」（按可执行文件完整路径精确匹配），
    // 不能按镜像名 taskkill /IM ollama.exe —— 那会把用户自己装的系统版 Ollama
    // 以及托盘程序 ollama app.exe 一起干掉。
    // 用 PowerShell 读进程的可执行文件路径，逐个比对后只杀匹配的那个。
#ifdef Q_OS_WIN
    {
        const QString sTarget = QDir::toNativeSeparators(QFileInfo(sOllama).absoluteFilePath());
        // PowerShell 单引号字符串里，内部的单引号要写成两个，否则路径里的引号会截断脚本
        QString sTargetEsc = sTarget;
        sTargetEsc.replace(QLatin1Char('\''), QLatin1String("''"));
        const QString sCmd = QStringLiteral(
            "Get-CimInstance Win32_Process -Filter \"Name='ollama.exe'\" | "
            "ForEach-Object { if ($_.ExecutablePath -and "
            "$_.ExecutablePath -eq '%1') { Stop-Process -Id $_.ProcessId -Force } }")
                .arg(sTargetEsc);
        QProcess killer;
        killer.setProcessChannelMode(QProcess::MergedChannels);
        killer.start(QStringLiteral("powershell.exe"),
                     QStringList() << QStringLiteral("-NoProfile") << QStringLiteral("-NonInteractive")
                                   << QStringLiteral("-Command") << sCmd);
        if (!killer.waitForStarted(15000)) {
            if (psError != nullptr)
                *psError = tr("无法结束旧的 Ollama 服务（启动 PowerShell 失败）");
            return false;
        }
        killer.waitForFinished(30000);
    }
#else
    {
        QProcess killer;
        killer.start(QStringLiteral("pkill"), QStringList() << QStringLiteral("-f")
                                                            << QStringLiteral("ollama serve"));
        killer.waitForFinished(15000);
    }
#endif

    // 等端口释放
    for (int i = 0; i < 20 && serverUp(); ++i)
        QThread::msleep(200);
    if (serverUp()) {
        if (psError)
            *psError = tr("无法停止旧的 Ollama 服务，请在托盘退出 Ollama 后重试");
        return false;
    }

    log(tr("正在后台启动 ollama serve（模型目录：%1）…")
            .arg(QDir::toNativeSeparators(m_sModelsDir)));
    QProcess::startDetached(sOllama, QStringList() << QStringLiteral("serve"));

    for (int nWait = 0; nWait < 90; ++nWait) {
        if (m_bStop) {
            if (psError)
                *psError = tr("已取消");
            return false;
        }
        QThread::msleep(1000);
        if (serverUp()) {
            log(tr("Ollama 服务已就绪"));
            return true;
        }
        if (nWait > 0 && nWait % 10 == 0)
            log(tr("……仍在等待 Ollama 服务启动（%1 秒）").arg(nWait));
    }
    if (psError)
        *psError = tr("Ollama 服务启动超时，请手动运行 ollama serve 后重试");
    return false;
}

bool ThreadAIPrepare::stepOllamaServe(const QString &sOllama, QString *psError)
{
    emit sendStage(tr("检查 Ollama 服务…"));

    // 本地 Ollama 模式：先把模型目录固定到 E:\models（进程级 + 用户级持久）。
    if (!ensureOllamaModelsDir()) {
        if (psError)
            *psError = tr("无法设置 Ollama 模型目录，请检查 E 盘是否可写");
        return false;
    }

    if (serverUp()) {
        // 已在运行的服务可能仍带着旧的 OLLAMA_MODELS（指向 C 盘）。
        // 只有当我们刚改过配置时才需要重启，避免每次打标都打断服务。
        if (m_bModelsDirChanged) {
            return restartOllamaServer(sOllama, psError);
        }
        // 服务端 OLLAMA_LOAD_TIMEOUT 默认 5 分钟：已经在跑的服务是用户自己
        // 启动的（托盘/命令行），拿不到我们刚设的进程级环境变量。
        // 冷加载超过 5 分钟时服务端会先放弃，所以这里提前提醒用户重启。
        const int nNeed = qBound(60, m_ai.loadTimeoutSec, 1800);
        if (nNeed > 300) {
            log(tr("提示：当前 Ollama 服务不是本程序启动的，"
                   "其加载超时仍是默认的 5 分钟。"));
            log(tr("若模型加载失败（提示 timed out waiting for llama runner to start），"
                   "请退出 Ollama 托盘程序后重新打标，让本程序用 %1 秒的加载超时启动它。")
                    .arg(nNeed));
        }
        log(tr("Ollama 服务已在运行"));
        return true;
    }

    log(tr("Ollama 服务没有运行，正在后台启动 ollama serve（模型目录：%1）…")
            .arg(QDir::toNativeSeparators(m_sModelsDir)));
    QProcess::startDetached(sOllama, QStringList() << QStringLiteral("serve"));

    for (int nWait = 0; nWait < 90; ++nWait) {
        if (m_bStop) {
            *psError = tr("已取消");
            return false;
        }
        QThread::msleep(1000);
        if (serverUp()) {
            log(tr("Ollama 服务已就绪"));
            return true;
        }
        if (nWait > 0 && nWait % 10 == 0)
            log(tr("……仍在等待 Ollama 服务启动（%1 秒）").arg(nWait));
    }
    *psError = tr("Ollama 服务启动超时，请手动运行 ollama serve 后重试");
    return false;
}

bool ThreadAIPrepare::modelInstalled(const QString &sOllama, const QString &sModel)
{
    const QString sList = runCapture(sOllama, QStringList() << QStringLiteral("list"), 20000);
    if (sList.isEmpty())
        return false;
    const QStringList qLLines = sList.split(QRegularExpression(QStringLiteral("[\r\n]+")),
                                            Qt::SkipEmptyParts);
    for (const QString &sLine : qLLines) {
        if (sLine.trimmed().startsWith(sModel))   // 行首是 NAME 列
            return true;
    }
    return false;
}

bool ThreadAIPrepare::stepModels(const QString &sOllama, QString *psError)
{
    emit sendStage(tr("检查模型…"));
    QStringList qLNeeded;
    if (m_bNeedTextModel)
        qLNeeded << m_sTextModel;
    if (m_bNeedImageModel && !qLNeeded.contains(m_sImageModel))
        qLNeeded << m_sImageModel;

    for (const QString &sModel : qLNeeded) {
        if (modelInstalled(sOllama, sModel)) {
            log(tr("模型已安装：%1").arg(sModel));
            continue;
        }
        log(tr("模型未安装：%1，开始下载（可随时点【停止全部】取消）").arg(sModel));
        if (!runTool(sOllama, QStringList() << QStringLiteral("pull") << sModel,
                     kModelPullTimeoutMs, psError,
                     tr("下载模型 %1…").arg(sModel))) {
            return false;
        }
        if (!modelInstalled(sOllama, sModel)) {
            *psError = tr("模型 %1 下载后仍不可用，请手动执行：ollama pull %2").arg(sModel, sModel);
            return false;
        }
        log(tr("模型下载完成：%1").arg(sModel));
    }
    return true;
}

bool ThreadAIPrepare::stepWarmup(const QString &sPython, QString *psError)
{
    QStringList qLModels;
    if (m_bNeedTextModel && !m_sTextModel.isEmpty() && !qLModels.contains(m_sTextModel))
        qLModels << m_sTextModel;
    if (m_bNeedImageModel && !m_sImageModel.isEmpty() && !qLModels.contains(m_sImageModel))
        qLModels << m_sImageModel;
    if (qLModels.isEmpty())
        return true;

    const QString sScript = Utility::aiScriptPath();
    if (sScript.isEmpty()) {
        log(tr("找不到 AI 脚本，跳过模型预热；首次打标可能较慢"));
        return true;
    }

    for (const QString &sModel : qLModels) {
        if (m_bStop) {
            if (psError != nullptr)
                *psError = tr("已取消");
            return false;
        }
        emit sendStage(tr("预热模型 %1…").arg(sModel));
        log(tr("正在预热模型 %1（首次加载大模型可能需要几分钟，可点【停止预热】取消）")
                .arg(sModel));

        // 预热用独立的加载预算（不占用用户的单文件超时）：
        // 冷加载 7B 模型实测 220 秒，用单文件超时（默认 120 秒）必然超时。
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.remove("PYTHONHOME");
        env.remove("PYTHONPATH");
        env.insert(QStringLiteral("FM_AI_PROVIDER"), QStringLiteral("ollama"));
        env.insert(QStringLiteral("FM_AI_LOAD_TIMEOUT"), QString::number(m_ai.loadTimeoutSec));
        env.insert(QStringLiteral("FM_AI_KEEP_ALIVE"), QStringLiteral("30m"));

        QString sWarmError;
        if (runTool(sPython, QStringList() << sScript << QStringLiteral("--warmup") << sModel,
                    (m_ai.loadTimeoutSec + 60) * 1000, &sWarmError, tr("预热模型 %1…").arg(sModel),
                    &env)) {
            log(tr("模型 %1 已就绪，后续推理会快很多").arg(sModel));
        } else {
            if (m_bStop) {
                if (psError != nullptr)
                    *psError = tr("已取消");
                return false;
            }
            // 预热失败不阻断打标：模型仍会在首次请求时由 Ollama 自行加载
            log(tr("模型 %1 预热失败（%2）；首次打标可能较慢").arg(sModel, sWarmError));
        }
    }
    return true;
}

void ThreadAIPrepare::run()
{
    QString sError;
    QString sPython;

    if (!stepPython(&sPython, &sError)) {
        emit sendFinished(false, sError);
        return;
    }
    if (!stepPipModules(sPython, &sError)) {
        emit sendFinished(false, sError);
        return;
    }

    // ---------------- 云端 API：不需要 Ollama / 本地模型 ----------------
    if (m_ai.isApi()) {
        emit sendStage(tr("检查云端 API 配置…"));
        if (m_ai.apiBase.isEmpty()) {
            emit sendFinished(false,
                              tr("云端 API 模式没有配置 Base URL。\n"
                                 "请打开【文件 → AI 打标设置…】填写 Base URL / API Key / 模型名。"));
            return;
        }
        if (m_ai.textModel().isEmpty()) {
            emit sendFinished(false,
                              tr("云端 API 模式没有配置文本模型。\n"
                                 "请打开【文件 → AI 打标设置…】填写模型名（如 deepseek-chat）。"));
            return;
        }
        log(tr("云端 API 模式：%1").arg(m_ai.apiBase));
        log(tr("文本模型：%1；视觉模型：%2")
                .arg(m_ai.textModel(),
                     m_ai.imageModel().isEmpty() ? tr("（未配置）") : m_ai.imageModel()));
        log(tr("已跳过本地 Ollama / 模型下载，文件内容将发送到上面的服务端"));
        emit sendFinished(true, QString());
        return;
    }

    QString sOllama;
    if (!stepOllama(&sOllama, &sError)) {
        emit sendFinished(false, sError);
        return;
    }
    if (!stepOllamaServe(sOllama, &sError)) {
        emit sendFinished(false, sError);
        return;
    }
    if (!stepModels(sOllama, &sError)) {
        emit sendFinished(false, sError);
        return;
    }
    if (!stepWarmup(sPython, &sError)) {
        emit sendFinished(false, sError);
        return;
    }

    emit sendFinished(true, QString());
}
