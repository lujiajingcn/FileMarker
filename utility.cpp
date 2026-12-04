#include <QCoreApplication>
#include "utility.h"

#include <QUuid>
#include <QDateTime>
#include <QIODevice>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QThread>
#include <QTcpSocket>

Utility::Utility()
{

}

QTextStream Utility::tsLogInfo;
QMutex Utility::mutex;

QString Utility::settingsFilePath()
{
    const QString sAppIni = g_sAppDir + QStringLiteral("/FileMarker.ini");

    // 先探测程序目录是否可写；Program Files 等只读目录回退到用户 AppData
    QFile testFile(g_sAppDir + QStringLiteral("/.fm_write_test"));
    if (testFile.open(QIODevice::WriteOnly)) {
        testFile.close();
        testFile.remove();
        return sAppIni;
    }

    const QString sDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    if (!sDir.isEmpty()) {
        QDir().mkpath(sDir);
        return sDir + QStringLiteral("/FileMarker.ini");
    }
    return sAppIni;
}

void Utility::shutdownLog()
{
    QMutexLocker locker(&mutex);
    tsLogInfo.flush();
    if (tsLogInfo.device() != nullptr)
        tsLogInfo.setDevice(nullptr);
}

void Utility::myMessageHandler(QtMsgType mType, const QMessageLogContext&, const QString& sMsg)
{
    // libpng 对第三方图片 ICC 描述的告警（如 "iCCP: known incorrect sRGB profile"）
    // 只影响颜色配置解读，不影响显示，写进日志只会淹没真正的问题，直接丢弃。
    if (sMsg.startsWith(QLatin1String("libpng warning:")))
        return;

    QMutexLocker locker(&mutex);

    // 程序退出收尾阶段日志设备可能已经断开/关闭，此时直接丢弃，
    // 否则会触发 "QIODevice::write (QObject): device not open"。
    QIODevice *paintDevice = tsLogInfo.device();
    if (paintDevice == nullptr || !paintDevice->isOpen())
        return;

    QString sFormatCurTime = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss");
    switch (mType) {
    case QtDebugMsg:
        tsLogInfo << QString("%1    Debug       %2").arg(sFormatCurTime).arg(sMsg) << '\n';
        tsLogInfo.flush();
        break;
    case QtInfoMsg:
        tsLogInfo << QString("%1    Info        %2").arg(sFormatCurTime).arg(sMsg) << '\n';
        tsLogInfo.flush();
        break;
    case QtWarningMsg:
        tsLogInfo << QString("%1    Warning     %2").arg(sFormatCurTime).arg(sMsg) << '\n';
        tsLogInfo.flush();
        break;
    case QtCriticalMsg:
        tsLogInfo << QString("%1    Critical    %2").arg(sFormatCurTime).arg(sMsg) << '\n';
        tsLogInfo.flush();
        break;
    case QtFatalMsg:
        tsLogInfo << QString("%1    Fatal       %2").arg(sFormatCurTime).arg(sMsg) << '\n';
        tsLogInfo.flush();
        abort();
    }
}

QString Utility::createUuid()
{
    return QUuid::createUuid().toString().remove("{").remove("}").remove("-");
}

QSet<QString> Utility::toSet(const QStringList &list)
{
    QSet<QString> result;
    for (const QString &sValue : list)
        result.insert(sValue);
    return result;
}

bool Utility::hasEqualElement(const QStringList &list1, const QStringList &list2)
{
    QSet<QString> set1 = toSet(list1);
    QSet<QString> set2 = toSet(list2);
    return !set1.intersect(set2).isEmpty();
}

bool Utility::isContains(const QStringList &list1, const QStringList &list2)
{
    QSet<QString> set1 = toSet(list1);
    QSet<QString> set2 = toSet(list2);
    return set1.contains(set2);
}

// 去掉 FindFirstStreamW 返回的流名后缀 ":$DATA"，得到真正的标签名。
// 例：FindFirstStreamW 返回 "::tag:$DATA"，调用方去掉前导冒号后为 "tag:$DATA"，
// 本函数返回 "tag"。缺少这一步会让标签在界面上显示成 "tag:$DATA"，
// 并且用 "tag" 查找文件时永远匹配不到。
QString Utility::adsNameWithoutType(QString sADSName)
{
    if (sADSName.endsWith(ADS_TAIL))
    {
        sADSName.chop(strlen(ADS_TAIL));
    }
    return sADSName;
}

// 拆分标签字符串：英文逗号、中文逗号、顿号、英文分号、中文分号都算，
// 方便中文输入法下直接敲"，"、"、"或"；"。这里逐字符扫描而不是用正则：
// 剪贴板等来源可能含未配对代理项（非法 UTF-16），QRegularExpression 遇到这种
// 主题会匹配失败，导致整串一个标签都拆不出来。
QStringList Utility::splitLabels(const QString &sLabels)
{
    QStringList labels;
    QString current;

    auto flushCurrent = [&]() {
        const QString sLabel = current.trimmed();
        if (!sLabel.isEmpty() && !labels.contains(sLabel))
            labels << sLabel;
        current.clear();
    };

    for (int i = 0; i < sLabels.size(); ++i) {
        const QChar c = sLabels.at(i);
        const bool isSeparator = (c == QLatin1Char(','))
                                 || (c == QLatin1Char(';'))
                                 || (c == QChar(0xFF0C))   // ，
                                 || (c == QChar(0xFF1B))   // ；
                                 || (c == QChar(0x3001));  // 、
        if (isSeparator)
            flushCurrent();
        else
            current += c;
    }
    flushCurrent();

    return labels;
}

QStringList Utility::splitLabelsPreservingExisting(const QString &sLabels,
                                                  const QStringList &existingTags)
{
    if (existingTags.isEmpty())
        return splitLabels(sLabels);

    // 完全相同（未修改）直接返回原列表，避免拆分历史标签
    if (sLabels == existingTags.join(QLatin1Char(',')))
        return existingTags;

    // 长的优先，避免 "a" 抢先匹配 "a，b" 的一部分
    QStringList ordered = existingTags;
    std::sort(ordered.begin(), ordered.end(), [](const QString &a, const QString &b) {
        if (a.size() != b.size())
            return a.size() > b.size();
        return a < b;
    });

    auto isSeparator = [](QChar c) {
        return c == QLatin1Char(',') || c == QLatin1Char(';')
               || c == QChar(0xFF0C) || c == QChar(0xFF1B) || c == QChar(0x3001);
    };

    QStringList labels;
    int i = 0;
    while (i < sLabels.size()) {
        while (i < sLabels.size() && (isSeparator(sLabels.at(i)) || sLabels.at(i).isSpace()))
            ++i;
        if (i >= sLabels.size())
            break;

        bool matched = false;
        for (const QString &sExisting : ordered) {
            if (sExisting.isEmpty() || sLabels.mid(i, sExisting.size()) != sExisting)
                continue;
            const int nAfter = i + sExisting.size();
            if (nAfter == sLabels.size()
                    || isSeparator(sLabels.at(nAfter))
                    || sLabels.at(nAfter).isSpace()) {
                if (!labels.contains(sExisting))
                    labels << sExisting;
                i = nAfter;
                matched = true;
                break;
            }
        }
        if (matched)
            continue;

        const int nStart = i;
        while (i < sLabels.size() && !isSeparator(sLabels.at(i)))
            ++i;
        const QString sToken = sLabels.mid(nStart, i - nStart).trimmed();
        if (!sToken.isEmpty() && !labels.contains(sToken))
            labels << sToken;
    }
    return labels;
}

// 参数改为按值传递。原签名是非 const 引用，函数内部调用 chop() 会修改调用者的字符串，
// 调用者可能不期望参数被修改。按值传递后函数内部可以自由修改副本。
/**
 * 找 AI 打标脚本 extract_and_tag.py。
 *
 * 打包发行时脚本就在 exe 同级；但开发构建（build-qt6/debug/FileMarker.exe）里
 * 脚本在源码目录，以前只认 exe 同级就会直接报"找不到脚本"。
 * 顺序：环境变量 FM_AI_SCRIPT → exe 同级 → 逐级向上（含各层的 FileMarker 子目录）。
 */
QString Utility::aiScriptPath()
{
    const QString sEnv = qEnvironmentVariable("FM_AI_SCRIPT");
    if (!sEnv.isEmpty() && QFileInfo::exists(sEnv))
        return QDir::cleanPath(sEnv);

    QDir dir(QCoreApplication::applicationDirPath());
    for (int nLevel = 0; nLevel < 6; ++nLevel) {
        const QString sSame = dir.filePath(QStringLiteral("extract_and_tag.py"));
        if (QFileInfo::exists(sSame))
            return QDir::cleanPath(sSame);

        const QString sChild = dir.filePath(QStringLiteral("FileMarker/extract_and_tag.py"));
        if (QFileInfo::exists(sChild))
            return QDir::cleanPath(sChild);

        if (!dir.cdUp())
            break;
    }
    return QString();
}

/**
 * 便携包（离线 AI 包）里的 Ollama 目录布局：
 *   <程序目录>/ai/ollama/ollama.exe      便携版可执行文件
 *   <程序目录>/ai/models/                便携版模型目录
 *   <程序目录>/ai/python/python.exe      便携版 Python
 */
static QString portableAiDir(const char *pszSub)
{
    return QDir(QCoreApplication::applicationDirPath())
            .filePath(QStringLiteral("ai/") + QString::fromLatin1(pszSub));
}

QString Utility::resolveOllamaExe(bool *pbPortable)
{
    if (pbPortable != nullptr)
        *pbPortable = false;

    // 1) 便携包内置：优先用它，保证「解压即用」不依赖用户是否装过 Ollama
    const QString sPortable = QDir(portableAiDir("ollama")).filePath(QStringLiteral("ollama.exe"));
    if (QFileInfo::exists(sPortable)) {
        if (pbPortable != nullptr)
            *pbPortable = true;
        return QDir::cleanPath(sPortable);
    }

    // 2) PATH 里
    const QString sInPath = QStandardPaths::findExecutable(QStringLiteral("ollama"));
    if (!sInPath.isEmpty())
        return QDir::cleanPath(sInPath);

    // 3) 三个标准安装位置
    const QStringList qLCandidates = {
        QDir::fromNativeSeparators(qEnvironmentVariable("LOCALAPPDATA")) + QStringLiteral("/Programs/Ollama/ollama.exe"),
        QDir::fromNativeSeparators(qEnvironmentVariable("ProgramFiles")) + QStringLiteral("/Ollama/ollama.exe"),
        QDir::fromNativeSeparators(qEnvironmentVariable("ProgramFiles(x86)")) + QStringLiteral("/Ollama/ollama.exe"),
    };
    for (const QString &sPath : qLCandidates) {
        if (QFileInfo::exists(sPath))
            return QDir::cleanPath(sPath);
    }
    return QString();
}

/** 该目录里是否已经有 Ollama 模型（manifests 下有模型清单才算数）。 */
static bool hasOllamaModels(const QString &sDir)
{
    if (sDir.isEmpty())
        return false;
    const QString sManifest = QDir(sDir).filePath(QStringLiteral("manifests"));
    QDir dir(sManifest);
    if (!dir.exists())
        return false;
    // manifests/registry.ollama.ai/library/<模型>/<版本>，只要有子目录就算有模型
    const QStringList qLSub = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &sSub : qLSub) {
        if (QDir(dir.filePath(sSub)).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty())
            continue;
        return true;
    }
    return false;
}

QString Utility::resolveOllamaModelsDir(const QString &sExplicit, bool *pbPortable)
{
    if (pbPortable != nullptr)
        *pbPortable = false;

    // 1) 用户手动指定（AI 打标设置里的「模型目录」）
    if (!sExplicit.trimmed().isEmpty()) {
        const QString sDir = QDir::cleanPath(QDir::fromNativeSeparators(sExplicit.trimmed()));
        QDir().mkpath(sDir);
        return sDir;
    }

    const QString sPortableDir = QDir::cleanPath(portableAiDir("models"));

    // 2) 已经有模型的目录优先 —— 别让用户为了换目录重新下载几十 GB
    //    便携包自带模型最优先；否则沿用历史版本的 E:\models（兼容老用户）。
    if (hasOllamaModels(sPortableDir)) {
        if (pbPortable != nullptr)
            *pbPortable = true;
        return sPortableDir;
    }
    const QString sLegacy = QDir::cleanPath(QStringLiteral("E:/models"));
    if (hasOllamaModels(sLegacy))
        return sLegacy;

    // 3) 还没有任何模型：落到第一个可写的目录
    //    便携包优先（放包旁边，整体搬家不丢模型），否则 E:\models，最后用户 AppData。
    const QString sAppData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
                             + QStringLiteral("/models");
    const QStringList qLOrder = { sPortableDir, sLegacy, sAppData };
    for (const QString &sDir : qLOrder) {
        if (QDir().mkpath(sDir)) {
            if (pbPortable != nullptr)
                *pbPortable = (sDir == sPortableDir);
            return QDir::cleanPath(sDir);
        }
    }
    // 3.1) 一个都建不了（磁盘只读等）：退回用户 AppData 的上级，至少让 Ollama 用默认值
    return QDir::cleanPath(sAppData);
}

QString Utility::portablePythonExe()
{
    const QString sExe = QDir(portableAiDir("python")).filePath(QStringLiteral("python.exe"));
    if (QFileInfo::exists(sExe))
        return QDir::cleanPath(sExe);
    return QString();
}

bool Utility::isADSNameValid(QString sADSName)
{
    sADSName = adsNameWithoutType(sADSName);
    if (sADSName.isEmpty())
    {
        return false;
    }
    // Windows 流名大小写不敏感，系统标记可能是 zone.identifier 等变体，必须忽略大小写。
    if (QString::compare(sADSName, FILTER_TAG, Qt::CaseInsensitive) == 0)
    {
        return false;
    }
    // 归属清单本身不是标签
    if (QString::compare(sADSName, FM_TAG_MARKER, Qt::CaseInsensitive) == 0)
    {
        return false;
    }
    return true;
}

// ============================================================
// Ollama 服务控制
// ============================================================
bool Utility::isOllamaServerUp()
{
    // 判断 Ollama 服务是否在监听 11434。
    //
    // 为什么不用 HTTP（/api/tags）：服务正忙于加载模型时该接口要等 2 秒以上
    // （实测），而端口探测是瞬时的，不受模型加载影响。
    //
    // 用 QTcpSocket 而不是 QAbstractSocket：后者是抽象类，不能直接实例化。
    // （单元测试工程已同步加上 QT += network，见 tests/tests.pro）
    QTcpSocket sock;
    sock.connectToHost(QStringLiteral("127.0.0.1"), 11434);
    const bool bUp = sock.waitForConnected(1200);
    sock.abort();
    return bUp;
}

bool Utility::killOllamaByPath(const QString &sOllamaExe, QString *psError)
{
    if (sOllamaExe.isEmpty())
    {
        if (psError)
            *psError = QCoreApplication::translate("Utility", "找不到 Ollama 可执行文件");
        return false;
    }

#ifdef Q_OS_WIN
    // 只结束「我们即将重启的那个 ollama.exe」（按可执行文件完整路径精确匹配），
    // 不能按镜像名 taskkill /IM ollama.exe —— 那会把用户自己装的系统版 Ollama
    // 以及托盘程序 ollama app.exe 一起干掉。
    // 用 PowerShell 读进程的可执行文件路径，逐个比对后只杀匹配的那个。
    const QString sTarget = QDir::toNativeSeparators(QFileInfo(sOllamaExe).absoluteFilePath());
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
    if (!killer.waitForStarted(15000))
    {
        if (psError)
            *psError = QCoreApplication::translate("Utility", "无法结束旧的 Ollama 服务（启动 PowerShell 失败）");
        return false;
    }
    killer.waitForFinished(30000);
#else
    QProcess killer;
    killer.start(QStringLiteral("pkill"), QStringList() << QStringLiteral("-f")
                                                        << QStringLiteral("ollama serve"));
    killer.waitForFinished(15000);
#endif

    // 等端口释放
    for (int i = 0; i < 25 && isOllamaServerUp(); ++i)
        QThread::msleep(200);
    if (isOllamaServerUp())
    {
        if (psError)
            *psError = QCoreApplication::translate(
                "Utility", "无法停止旧的 Ollama 服务，请在托盘退出 Ollama 后重试");
        return false;
    }
    return true;
}

bool Utility::restartOllamaServer(const QString &sOllamaExe, QString *psError, bool bWaitReady)
{
    if (!killOllamaByPath(sOllamaExe, psError))
        return false;

    // QProcess::startDetached 没有 QProcessEnvironment 重载（Qt 6.9.3 只有
    // startDetached(program, arguments, workingDirectory, pid)），
    // 所以新实例的环境只能靠父进程的 qputenv 继承 —— 调用方需先设好
    // OLLAMA_LOAD_TIMEOUT / OLLAMA_KEEP_ALIVE / OLLAMA_MODELS。
    if (!QProcess::startDetached(sOllamaExe, QStringList() << QStringLiteral("serve")))
    {
        if (psError)
            *psError = QCoreApplication::translate("Utility", "无法启动 Ollama 服务");
        return false;
    }

    if (!bWaitReady)
        return true;

    for (int nWait = 0; nWait < 90; ++nWait)
    {
        if (isOllamaServerUp())
            return true;
        QThread::msleep(1000);
    }
    if (psError)
        *psError = QCoreApplication::translate(
            "Utility", "Ollama 服务启动超时，请手动运行 ollama serve 后重试");
    return false;
}
