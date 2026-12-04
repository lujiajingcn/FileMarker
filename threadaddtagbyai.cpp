#include "threadaddtagbyai.h"

#include <QProcess>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QDebug>
#include <QDateTime>
#include <QUuid>

#include "common.h"
#include "traversedirectory.h"
#include "adsoperation.h"
#include "utility.h"

namespace {
// 把脚本 stderr / 进程错误压成一行，便于写进进度页与日志
QString oneLine(const QByteArray &data, int nMax = 300)
{
    QString s = QString::fromLocal8Bit(data).trimmed();
    if (s.isEmpty())
        return QString();
    s.replace(QLatin1Char('\r'), QLatin1Char(' '));
    s.replace(QLatin1Char('\n'), QLatin1Char(' '));
    s.replace(QLatin1Char('\t'), QLatin1Char(' '));
    s = s.simplified();
    if (s.size() > nMax)
        s = s.left(nMax) + QStringLiteral("…");
    return s;
}
}   // namespace

ThreadAddTagByAI::ThreadAddTagByAI(QObject *parent) : QThread(parent)
{
    // 与 ThreadSearch/ThreadTraverseDirs 保持一致，在构造函数内部连接
    // finished→deleteLater，避免未来调用者遗漏导致线程对象泄漏。
    connect(this, &ThreadAddTagByAI::finished, this, &QObject::deleteLater);
}

void ThreadAddTagByAI::setDirs(const QStringList &dirs)
{
    m_dirs = dirs;
}

void ThreadAddTagByAI::stopThread()
{
    TraverseDirectory::stop();
}

namespace {
/** Python 解释器候选：便携包内置的优先（离线包要能在一台没装 Python 的机器上直接跑），
 *  其次依次尝试常见解释器名，避免环境里只有 python3 / py 时静默跳过。 */
QStringList pythonInterpreterCandidates()
{
    QStringList interpreters;
    const QString sPortablePy = Utility::portablePythonExe();
    if (!sPortablePy.isEmpty())
        interpreters << sPortablePy;
    interpreters << QStringLiteral("python") << QStringLiteral("python3") << QStringLiteral("py");
    return interpreters;
}

/** 找出可用的 Python 解释器：便携包内置的优先，其次常见解释器名。 */
QString findPythonInterpreter()
{
    for (const QString &sCand : pythonInterpreterCandidates()) {
        QProcess proc;
        proc.start(sCand, QStringList() << QStringLiteral("-c")
                                       << QStringLiteral("print(1)"));
        if (proc.waitForStarted(3000)) {
            proc.waitForFinished(3000);
            if (proc.exitCode() == 0)
                return sCand;
        }
        proc.close();
    }
    return QString();
}

/**
 * 组装调用 extract_and_tag.py 用的环境变量。
 * 打标（addTag）、预热（warmupModel）、卸载（releaseOllamaModel）三处共用，
 * 避免各处漏传某个变量（比如 ollama.exe 路径）。
 */
QProcessEnvironment buildAiScriptEnv(const AiSettings &ai)
{
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove("PYTHONHOME");
    env.remove("PYTHONPATH");
    // 把服务端配置传给脚本（Key 只通过环境变量传，不会出现在命令行/日志里）
    env.insert(QStringLiteral("FM_AI_PROVIDER"), ai.isApi() ? QStringLiteral("api")
                                                           : QStringLiteral("ollama"));
    env.insert(QStringLiteral("FM_AI_TEXT_MODEL"), ai.textModel());
    env.insert(QStringLiteral("FM_AI_IMAGE_MODEL"), ai.imageModel());
    env.insert(QStringLiteral("FM_AI_TIMEOUT"), QString::number(ai.timeoutSec));
    // 模型加载（冷启动）用独立预算，不占用用户的单文件超时。
    // 无独显机器加载 7B 模型实测 220 秒，用单文件超时（默认 120/200）必然超时。
    env.insert(QStringLiteral("FM_AI_LOAD_TIMEOUT"), QString::number(ai.loadTimeoutSec));
    // 模型在内存里保活 30 分钟：打标是一个文件一个进程连续跑的，
    // 默认 5 分钟保活会在批次中途卸载模型，导致下一个文件又要冷加载。
    env.insert(QStringLiteral("FM_AI_KEEP_ALIVE"), QStringLiteral("30m"));
    if (ai.isApi()) {
        env.insert(QStringLiteral("FM_AI_API_BASE"), ai.apiBase);
        env.insert(QStringLiteral("FM_AI_API_KEY"), ai.apiKey);
        if (!ai.apiProxy.isEmpty())
            env.insert(QStringLiteral("FM_AI_API_PROXY"), ai.apiProxy);
    } else {
        // 本地模式：把 ollama.exe 的绝对路径和模型目录告诉脚本。
        // 便携包内置的 ollama.exe 不在 PATH 里，脚本要靠这个变量才能自己起服务。
        const QString sOllama = Utility::resolveOllamaExe();
        if (!sOllama.isEmpty())
            env.insert(QStringLiteral("FM_AI_OLLAMA_EXE"), sOllama);
        const QString sModels = Utility::resolveOllamaModelsDir(ai.ollamaModelsDir);
        if (!sModels.isEmpty())
            env.insert(QStringLiteral("OLLAMA_MODELS"), sModels);
    }
    return env;
}
}   // namespace

bool ThreadAddTagByAI::recordFailure(const QString &sFilePath, const QString &sReason,
                                     const QString &sDetail)
{
    ++m_failed;
    ++m_done;
    emit sendAIProgress(m_done);
    const QString sLine = QString("%1      失败：%2%3")
                              .arg(sFilePath, sReason,
                                   sDetail.isEmpty() ? QString() : QStringLiteral("（") + sDetail + QStringLiteral("）"));
    if (m_firstError.isEmpty())
        m_firstError = sReason + (sDetail.isEmpty() ? QString() : QStringLiteral("：") + sDetail);
    emit sendProcessInfo(sLine);
    qWarning().noquote() << "AI 打标失败:" << sLine;
    m_qLFailed << sLine;
    // 还没成功过就已连续失败 3 个（典型：Python 依赖缺失/解释器不可用），
    // 再挨个试剩下的文件没有意义 —— 让 traverseDirectory 停下来。
    return !(m_succeeded == 0 && m_failed >= 3);
}

void ThreadAddTagByAI::setFiles(const QStringList &qLFiles)
{
    m_files = qLFiles;
}

void ThreadAddTagByAI::run()
{
    m_succeeded = 0;
    m_failed = 0;
    m_skipped = 0;
    m_done = 0;
    m_unprocessed = 0;
    m_firstError.clear();
    m_qLSucceeded.clear();
    m_qLFailed.clear();
    m_qLSkipped.clear();
    m_qLUnprocessed.clear();

    // 每次任务开始读一次服务端配置（用户在设置里改了也能立刻生效）
    m_ai = AiSettings::load();
    if (m_ai.isApi()) {
        if (m_ai.apiBase.isEmpty()) {
            m_firstError = tr("云端 API 模式没有配置 Base URL，请在【文件 → AI 打标设置…】里填写");
            emit sendProcessInfo(m_firstError);
            emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError);
            return;
        }
        if (m_ai.textModel().isEmpty()) {
            m_firstError = tr("云端 API 模式没有配置文本模型，请在【文件 → AI 打标设置…】里填写");
            emit sendProcessInfo(m_firstError);
            emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError);
            return;
        }
    }

    auto func = [this](const QFileInfo& info) -> bool {
        return this->addTag(info);
    };

    // 先确认脚本存在：以前脚本缺失时每个文件都静默失败，界面毫无提示。
    const QString sScript = Utility::aiScriptPath();
    if (sScript.isEmpty()) {
        m_firstError = tr("找不到 AI 脚本 extract_and_tag.py（应放在程序目录或源码目录）");
        emit sendProcessInfo(m_firstError);
        emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError);
        return;
    }

    // 静态 m_isStop 标志被所有遍历线程共享。若用户此前停止过搜索/遍历操作，
    // 不在此处复位则 m_isStop 仍为 true，AI 线程会立即跳过所有目录并结束。
    TraverseDirectory::resetStop();

    // 用户明确选中了文件：只处理这些文件，不再顺手把整个文件夹扫一遍
    if (!m_files.isEmpty()) {
        // 本地 Ollama：按模型分组处理（先文本、再图片），见 processGroupedByModel()
        if (!m_ai.isApi()) {
            processGroupedByModel();
            if (m_unprocessed > 0) {
                emit sendProcessInfo(tr("已提前停止，剩余 %1 个文件未处理").arg(m_unprocessed));
            }
            reportFileResults();
            emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError, m_unprocessed);
            return;
        }
        // 云端 API：保持原始顺序（远程调用无需加载模型）
        auto markUnprocessed = [this](int nFrom) {
            m_unprocessed = m_files.size() - nFrom;
            for (int j = nFrom; j < m_files.size(); ++j)
                m_qLUnprocessed << QStringLiteral("[未处理] ") + m_files.at(j);
        };
        for (int i = 0; i < m_files.size(); ++i) {
            const QString &sFile = m_files.at(i);
            if (TraverseDirectory::isStopped()) {
                markUnprocessed(i);
                break;
            }
            emit sendProcessInfo(sFile);
            if (!addTag(QFileInfo(sFile))) {
                markUnprocessed(i + 1);
                break;
            }
            if (m_succeeded == 0 && m_failed >= 3) {
                markUnprocessed(i + 1);
                break;
            }
        }
        if (m_unprocessed > 0) {
            emit sendProcessInfo(tr("已提前停止，剩余 %1 个文件未处理").arg(m_unprocessed));
        }
        reportFileResults();
        emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError, m_unprocessed);
        return;
    }

    // 本地 Ollama：按模型分组处理（先文本、再图片）。
    // 文本模型和视觉模型是两个不同模型，每个冷加载要 200~300 秒；
    // 按文件清单顺序混着来会让模型在两组之间反复切换、反复冷加载。
    if (!m_ai.isApi()) {
        processGroupedByModel();
        reportFileResults();
        emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError);
        return;
    }

    // 云端 API：按原始顺序处理（远程调用不需要加载模型）
    for (QString selDir : m_dirs) {
        // 已请求停止时，不再继续遍历其余目录。
        if (TraverseDirectory::isStopped())
            break;
        TraverseDirectory::traverseDirectory(selDir, func, true);
        // 连续失败且一个都没成功（典型：Python 没装、依赖缺失、解释器不可用），
        // 就不要再把成百上千个文件挨个试一遍，直接结束并把错误交给界面。
        if (m_succeeded == 0 && m_failed >= 3)
            break;
    }

    reportFileResults();
    emit sendFinish(m_succeeded, m_failed, m_skipped, m_firstError);
}

/**
 * 按「用哪个模型」把文件分组，逐组处理（本地 Ollama 模式）。
 *
 * 背景：本地 Ollama 的文本模型与视觉模型是两个不同的模型，
 * 每个冷加载实测 200~300 秒；本机 16GB 也装不下两个 7B 模型同时驻留。
 * 若按文件清单顺序混着处理（文本→图片→文本→图片），模型会在两组之间
 * 反复切换 —— 每次切换都可能触发一次冷加载，整批打标时间成倍增加。
 *
 * 分组后：先把文本模型能处理的文件一次处理完（模型只加载一次），
 * 再处理图片（视觉模型只加载一次）。
 *
 * 实现要点：
 *  - 遍历一遍收集两组（而不是遍历三遍），内存占用 = 文件路径总量；
 *  - 不支持 AI 打标的类型在收集阶段就跳过并计数，只算一次；
 *  - 切换模型前卸载上一个模型，释放内存给下一个（本机内存吃紧时必需）。
 */
void ThreadAddTagByAI::processGroupedByModel()
{
    // ---- 阶段一：收集待处理文件 ----
    QStringList qLAll;
    if (!m_files.isEmpty()) {
        // 用户明确选中了文件：只处理这些文件
        qLAll = m_files;
    } else {
        for (const QString &selDir : m_dirs) {
            if (TraverseDirectory::isStopped())
                break;
            TraverseDirectory::traverseDirectory(
                selDir, [&qLAll](const QFileInfo &info) {
                    if (!info.isDir())
                        qLAll << info.filePath();
                    return true;
                }, true);
        }
    }

    // ---- 阶段二：按模型分组（先文本、后图片）----
    const QString sTextModel = m_ai.textModel();
    const QString sImageModel = m_ai.imageModel();
    QStringList qLSkipped;
    const QList<AiModelGroup> groups = buildAiModelGroups(qLAll, sTextModel, sImageModel,
                                                          &qLSkipped);

    // 不支持的类型（mp4/mobi/epub/zip…）不启动 Python：
    // 以前每个都白跑一次进程，脚本对非图片返回空标签还被算成"成功"，成功率虚高。
    for (const QString &sFile : qLSkipped) {
        ++m_skipped;
        ++m_done;
        emit sendProcessInfo(QString("%1      跳过：不支持 AI 打标的文件类型").arg(sFile));
        m_qLSkipped << sFile;
        emit sendAIProgress(m_done);
    }

    if (groups.isEmpty())
        return;   // 没有可打标的文件（可能全是不支持的类型）

    // ---- 阶段三：逐组处理 ----
    for (int gi = 0; gi < groups.size(); ++gi) {
        const AiModelGroup &g = groups.at(gi);
        // 每组开始前预热该组的模型 —— 这才是「一个模型用到底再换下一个」：
        // 文本模型加载一次，把所有文本文件处理完；然后换成视觉模型，
        // 不再来回切模型、不用反复冷加载。
        if (!m_ai.isApi() && !g.sModel.isEmpty()) {
            QString sWarmError;
            if (!warmupModel(g.sModel, &sWarmError)) {
                if (TraverseDirectory::isStopped()) {
                    for (const QString &sFile : g.qLFiles)
                        m_qLUnprocessed << QStringLiteral("[未处理] ") + sFile;
                    m_unprocessed += g.qLFiles.size();
                    for (int gj = gi + 1; gj < groups.size(); ++gj) {
                        for (const QString &sFile : groups.at(gj).qLFiles)
                            m_qLUnprocessed << QStringLiteral("[未处理] ") + sFile;
                        m_unprocessed += groups.at(gj).qLFiles.size();
                    }
                    return;
                }
                // 预热失败不阻断：Ollama 仍会在首次请求时自行加载模型，
                // 只是慢一点。把原因说清楚，别让用户以为是磁盘/权限问题。
                emit sendProcessInfo(tr("模型 %1 预热失败（%2）；该组仍会尝试处理，"
                                        "首次推理可能较慢").arg(g.sModel, sWarmError));
                if (sWarmError.contains(QStringLiteral("timed out waiting"))
                    || sWarmError.contains(QStringLiteral("HTTP 500"))) {
                    emit sendProcessInfo(tr("提示：这通常是 Ollama 服务的加载超时不够"
                                            "（默认 5 分钟）。请打开【文件 → AI 打标设置…】"
                                            "点【重启 Ollama 服务】后再打标。"));
                }
            } else {
                emit sendProcessInfo(tr("模型 %1 已就绪").arg(g.sModel));
            }
        }

        // 每组开始时说明在用哪个模型 —— 文件顺序与清单不同时，
        // 用户需要知道这是有意分组，不是出错了。
        emit sendProcessInfo(tr("正在处理%1（%2 个，使用模型 %3）…")
                                 .arg(g.sLabel).arg(g.qLFiles.size()).arg(g.sModel));

        if (!processFileList(g.qLFiles, g.sLabel)) {
            // 本组剩余的已由 processFileList 记入「未处理」；
            // 后面的组一个都没处理，全部记为未处理。
            for (int gj = gi + 1; gj < groups.size(); ++gj) {
                for (const QString &sFile : groups.at(gj).qLFiles)
                    m_qLUnprocessed << QStringLiteral("[未处理] ") + sFile;
                m_unprocessed += groups.at(gj).qLFiles.size();
            }
            return;
        }

        // 本组处理完，卸载它的模型，把内存让给下一个模型。
        // 本机 16GB 装不下两个 7B 模型同时驻留（实测视觉模型驻留时
        // 文本模型加载会卡到服务端超时），所以切换前必须卸载。
        const bool bHasNext = (gi + 1 < groups.size());
        if (bHasNext && !g.sModel.isEmpty()
            && g.sModel != groups.at(gi + 1).sModel) {
            releaseOllamaModel(g.sModel);
        }
    }
}

/**
 * 处理一组文件。
 * 返回 false 表示应提前停止（用户停止、或连续失败且一个都没成功）；
 * 此时本组剩余的文件已经记进「未处理」清单。
 */
bool ThreadAddTagByAI::processFileList(const QStringList &qLFiles, const QString &sGroupLabel)
{
    Q_UNUSED(sGroupLabel);
    for (int i = 0; i < qLFiles.size(); ++i) {
        if (TraverseDirectory::isStopped()) {
            // 用户停止：本组剩下的全部记为未处理
            for (int j = i; j < qLFiles.size(); ++j)
                m_qLUnprocessed << QStringLiteral("[未处理] ") + qLFiles.at(j);
            m_unprocessed += qLFiles.size() - i;
            return false;
        }
        emit sendProcessInfo(qLFiles.at(i));
        if (!addTag(QFileInfo(qLFiles.at(i)))) {
            // addTag 返回 false = 解释器都没了，后面不用试了
            m_qLUnprocessed << QStringLiteral("[未处理] ") + qLFiles.at(i);
            for (int j = i + 1; j < qLFiles.size(); ++j)
                m_qLUnprocessed << QStringLiteral("[未处理] ") + qLFiles.at(j);
            m_unprocessed += qLFiles.size() - i;
            return false;
        }
        if (m_succeeded == 0 && m_failed >= 3) {
            // 连续失败且一个都没成功（典型：Python 没装、依赖缺失），
            // 再挨个试剩下的文件没有意义
            m_qLUnprocessed << QStringLiteral("[未处理] ") + qLFiles.at(i);
            for (int j = i + 1; j < qLFiles.size(); ++j)
                m_qLUnprocessed << QStringLiteral("[未处理] ") + qLFiles.at(j);
            m_unprocessed += qLFiles.size() - i;
            return false;
        }
    }
    return true;
}

/**
 * 卸载本地模型，释放它占的内存。
 * 切换到下一个模型前调用 —— 本机装不下两个 7B 模型时，
 * 上一个不卸掉，新模型会因为内存不足加载失败
 * （服务端报的是含糊的 "timed out waiting for llama runner to start"）。
 */
void ThreadAddTagByAI::releaseOllamaModel(const QString &sModel)
{
    if (sModel.isEmpty())
        return;
    const QString sScript = Utility::aiScriptPath();
    if (sScript.isEmpty())
        return;
    const QString sPython = findPythonInterpreter();
    if (sPython.isEmpty())
        return;

    emit sendProcessInfo(tr("正在卸载模型 %1，释放内存给下一个模型…").arg(sModel));

    QProcessEnvironment env = buildAiScriptEnv(m_ai);

    QProcess proc;
    proc.setProcessEnvironment(env);
    proc.start(sPython, QStringList() << sScript << QStringLiteral("--release") << sModel);
    if (!proc.waitForStarted(5000))
        return;
    // 卸载很快（就是让服务端把模型踢出内存），给 30 秒足够
    if (!proc.waitForFinished(30000))
        proc.kill();
}

/**
 * 预热一个本地模型，让它驻留在 Ollama 内存里。
 *
 * 关键：**不能只看进程退出码**。
 * 脚本 --warmup 失败时（比如服务端加载超时）依然会输出
 * {"ok": false, "model": ..., "error": ...} 并以 0 退出 ——
 * 只看退出码会把「预热失败」当成「预热成功」，
 * 界面上就会出现「{"ok": false...}」后面紧跟着「模型已就绪」的矛盾输出。
 * 所以这里解析 stdout 里的 JSON，看 ok 字段。
 *
 * 预热用独立的加载预算（不占用用户的单文件超时）：
 * 冷加载 7B 模型实测 220 秒，用单文件超时（默认 120/200）必然超时。
 */
bool ThreadAddTagByAI::warmupModel(const QString &sModel, QString *psError)
{
    if (sModel.isEmpty()) {
        if (psError != nullptr)
            *psError = tr("没有要预热的模型");
        return false;
    }
    const QString sScript = Utility::aiScriptPath();
    if (sScript.isEmpty()) {
        if (psError != nullptr)
            *psError = tr("找不到 AI 脚本 extract_and_tag.py");
        return false;
    }
    const QString sPython = findPythonInterpreter();
    if (sPython.isEmpty()) {
        if (psError != nullptr)
            *psError = tr("未找到可用的 Python 解释器（python/python3/py）");
        return false;
    }

    emit sendProcessInfo(tr("正在预热模型 %1（首次加载大模型可能需要几分钟）…").arg(sModel));

    QProcess proc;
    proc.setProcessEnvironment(buildAiScriptEnv(m_ai));
    proc.start(sPython, QStringList() << sScript << QStringLiteral("--warmup") << sModel);
    if (!proc.waitForStarted(15000)) {
        if (psError != nullptr)
            *psError = tr("无法启动 Python：%1").arg(QDir::toNativeSeparators(sPython));
        return false;
    }

    // 轮询等待，让【停止】按钮能及时生效；同时累积 stdout 以便解析结果。
    //
    // ⚠️ stdout 与 stderr 要分开收集：
    //   - stdout 是 JSON，脚本用 ensure_ascii=True 输出纯 ASCII，fromUtf8 没问题；
    //   - stderr 是中文日志，中文 Windows 下 Python 按 ACP(936) 编码输出 GBK 字节，
    //     用 fromUtf8 解会变成乱码，还会把 JSON 行粘在一起导致解析失败。
    const int nTimeoutMs = (m_ai.loadTimeoutSec + 60) * 1000;
    QElapsedTimer timer;
    timer.start();
    QString sStdout;
    int nNextTickMs = 30000;
    bool bStopped = false;
    while (proc.state() != QProcess::NotRunning) {
        if (TraverseDirectory::isStopped()) {
            proc.kill();
            proc.waitForFinished(3000);
            bStopped = true;
            break;
        }
        proc.waitForReadyRead(250);
        sStdout += QString::fromUtf8(proc.readAllStandardOutput());
        proc.readAllStandardError();   // stderr 是 GBK 字节，只排空不解析
        if (timer.elapsed() > nTimeoutMs) {
            proc.kill();
            proc.waitForFinished(3000);
            if (psError != nullptr)
                *psError = tr("预热超时（超过 %1 分钟）").arg(nTimeoutMs / 60000);
            return false;
        }
        // 每 30 秒报一次「已等待 N 秒」，秒数持续递增（否则用户以为卡死）
        if (timer.elapsed() >= nNextTickMs) {
            nNextTickMs += 30000;
            emit sendProcessInfo(tr("……仍在进行，已等待 %1 秒").arg(timer.elapsed() / 1000));
        }
    }
    if (bStopped) {
        if (psError != nullptr)
            *psError = tr("已取消");
        return false;
    }
    sStdout += QString::fromUtf8(proc.readAllStandardOutput());
    proc.readAllStandardError();

    // 解析脚本输出：{"ok": true/false, "model": ..., "error": ...}
    // 成功判定看 ok 字段，不看进程退出码 ——
    // 脚本预热失败时也会以 0 退出，只看退出码会把失败当成成功。
    QString sResultError;
    if (!parseAiWarmupResult(sStdout, &sResultError)) {
        if (psError != nullptr)
            *psError = sResultError;
        return false;
    }
    return true;
}

void ThreadAddTagByAI::reportFileResults()
{
    QStringList lines;
    lines << tr("本次 AI 打标文件清单（%1，%2）")
                 .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd hh:mm:ss")),
                      m_ai.isApi() ? tr("云端 API") : tr("本地 Ollama"));
    lines << tr("成功 %1 个：").arg(m_succeeded);
    lines << m_qLSucceeded;
    lines << tr("失败 %1 个：").arg(m_failed);
    lines << m_qLFailed;
    lines << tr("跳过 %1 个：").arg(m_skipped);
    lines << m_qLSkipped;
    if (m_unprocessed > 0) {
        lines << tr("未处理 %1 个：").arg(m_unprocessed);
        lines << m_qLUnprocessed;
    }
    const QString sDetail = lines.join(QLatin1Char('\n'));
    emit sendFileResults(sDetail);
    qInfo().noquote() << sDetail;
}

QString ThreadAddTagByAI::makeModelImageCopy(const QString &sFilePath, QString *psError)
{
    QImage image(sFilePath);
    if (image.isNull()) {
        if (psError != nullptr)
            *psError = tr("图片无法读取（格式不支持或文件损坏）");
        return QString();
    }

    // 视觉模型不需要原分辨率：最长边 1024 足够识别内容，体积能降一两个数量级。
    // 本地 Ollama 同样受益：4032×3024 的 5MB 原图 base64 后推理极慢。
    const int nMaxSide = 1024;
    if (image.width() > nMaxSide || image.height() > nMaxSide) {
        image = image.scaled(nMaxSide, nMaxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    if (image.format() != QImage::Format_RGB888)
        image = image.convertToFormat(QImage::Format_RGB888);

    const QString sTemp = QDir::tempPath() + QStringLiteral("/fm_ai_")
                          + QUuid::createUuid().toString(QUuid::WithoutBraces)
                          + QStringLiteral(".jpg");
    if (!image.save(sTemp, "JPG", 80)) {
        if (psError != nullptr)
            *psError = tr("图片压缩失败");
        return QString();
    }
    if (QFileInfo(sTemp).size() > 2 * 1024 * 1024) {
        QFile::remove(sTemp);
        if (psError != nullptr)
            *psError = tr("图片压缩后仍超过 2MB，已跳过（请先手动缩小图片）");
        return QString();
    }
    return sTemp;
}

bool ThreadAddTagByAI::addTag(const QFileInfo& info)
{
    if (info.isDir())
        return true;

    const QString filePath = info.filePath();
    // 上报"当前正在处理的文件"：状态栏那行放不下完整路径，
    // 进度窗口用它显示全路径（可复制）。
    emit sendCurrentFile(filePath);
    if (classifyAiFile(filePath) == AiGroupUnsupported) {
        // 不支持的类型（mp4/mobi/epub/zip…）不启动 Python：以前每个都白跑一次进程，
        // 脚本对非图片返回空标签还被算成"成功"，成功率虚高。
        ++m_skipped;
        ++m_done;
            emit sendProcessInfo(QString("%1      跳过：不支持 AI 打标的文件类型").arg(filePath));
            m_qLSkipped << filePath;
            emit sendAIProgress(m_done);
        return true;
    }

    // 只读文件写不了 ADS：跳过并给出明确原因（不改文件属性）
    if (ADSOperation::isFileReadOnly(filePath)) {
        return recordFailure(filePath,
                             tr("文件是只读的（请先取消「只读」属性）"));
    }

    // 图片先在本机缩放到 1024 像素内、压成 jpg：云端可省 token 和上传流量；
    // 本地 Ollama 则可大幅减少视觉 token，避免大图推理超过单文件超时。
    QString sUploadPath = filePath;
    QString sTempImage;
    struct TempImageGuard {
        QString path;
        ~TempImageGuard() {
            if (!path.isEmpty())
                QFile::remove(path);
        }
    } tempGuard;
    const QString sSuffix = info.suffix().toLower();
    const bool bImage = (sSuffix == QLatin1String("png") || sSuffix == QLatin1String("jpg")
                         || sSuffix == QLatin1String("jpeg"));
    if (bImage) {
        QString sImgErr;
        sTempImage = makeModelImageCopy(filePath, &sImgErr);
        if (sTempImage.isEmpty())
            return recordFailure(filePath, sImgErr);
        sUploadPath = sTempImage;
        tempGuard.path = sTempImage;
    }

    const QString script = Utility::aiScriptPath();
    QStringList args;
    args << script << sUploadPath;

    QProcessEnvironment env = buildAiScriptEnv(m_ai);

    // 解释器候选：便携包内置的 Python 优先（离线包要能在一台没装 Python 的机器上直接跑），
    // 其次依次尝试常见解释器名，避免环境里只有 python3 / py 时静默跳过。
    const QStringList interpreters = pythonInterpreterCandidates();
    QProcess proc;
    proc.setProcessEnvironment(env);

    QString prog;
    for (const QString& cand : interpreters) {
        proc.start(cand, args);
        if (proc.waitForStarted(3000)) {
            prog = cand;
            break;
        }
        proc.close();
    }
    if (prog.isEmpty()) {
        recordFailure(filePath, tr("未找到可用的 Python 解释器（python/python3/py）"));
        return false;   // 解释器都没有，继续试其它文件没有意义
    }

    // 轮询等待，使“停止”按钮能及时生效。
    // 总上限 = 模型加载预算 + 推理预算 + 30 秒余量（Python 启动/JSON 解析）。
    // 以前只按单文件超时算，模型冷加载那一段就被算进去了，
    // 结果是"模型还在加载"被判成"文件处理超时"。
    bool finished = false;
    int waited = 0;
    const int pollMs = 500;
    const int maxMs = (m_ai.loadTimeoutSec + m_ai.timeoutSec + 30) * 1000;
    while (!finished) {
        if (TraverseDirectory::isStopped()) {
            proc.kill();
            proc.waitForFinished(3000);     // 回收子进程，避免 QProcess 析构告警
            emit sendProcessInfo(QString("%1      已停止").arg(filePath));
            return false;
        }
        if (proc.waitForFinished(pollMs)) {
            finished = true;
        } else if ((waited += pollMs) >= maxMs) {
            proc.kill();
            proc.waitForFinished(3000);
            return recordFailure(filePath, tr("处理超时（>%1 秒），已跳过；可在 AI 打标设置里增大单文件超时")
                                              .arg(maxMs / 1000));
        }
    }

    if (proc.exitStatus() != QProcess::NormalExit) {
        return recordFailure(filePath, tr("脚本异常退出"), oneLine(proc.readAllStandardError()));
    }

    QByteArray out = proc.readAllStandardOutput();
    QByteArray err = proc.readAllStandardError();
    const QString sErr = oneLine(err);
    if (!sErr.isEmpty())
        qWarning() << "extract_and_tag.py stderr:" << err;

    // 以前只要退出码是 NormalExit 就当成成功，于是"缺依赖的 traceback（退出码 1）"
    // 被完全吞掉。现在把非 0 退出码、空输出、JSON error 字段都当成失败上报。
    if (proc.exitCode() != 0) {
        return recordFailure(filePath, tr("脚本返回错误（退出码 %1）").arg(proc.exitCode()), sErr);
    }
    if (out.isEmpty()) {
        return recordFailure(filePath, tr("脚本没有输出任何结果"), sErr);
    }

    // Parse JSON
    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(out, &perr);
    if (perr.error != QJsonParseError::NoError) {
        QString s = QString::fromUtf8(out).trimmed();
        int idx = s.indexOf('{');
        if (idx >= 0)
            s = s.mid(idx);
        doc = QJsonDocument::fromJson(s.toUtf8(), &perr);
    }
    if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
        return recordFailure(filePath, tr("脚本输出无法解析为 JSON"), oneLine(out));
    }

    QJsonObject obj = doc.object();
    // 脚本自己报告的失败（如模型未安装）以前被直接丢弃，现在原样上报。
    const QString sScriptError = obj.value("error").toString();
    if (!sScriptError.isEmpty()) {
        return recordFailure(filePath, sScriptError);
    }

    QStringList listTags;
    QString tags;
    if (obj.contains("tags") && obj.value("tags").isArray()) {
        QJsonArray arr = obj.value("tags").toArray();
        for (auto v : arr) {
            // 模型可能把多个标签写在一个数组元素里（中文 comma/分号等），
            // 按统一规则再拆一次，避免把 "a，b" 整体写成一个标签。
            const QStringList tagsInItem = Utility::splitLabels(v.toString());
            for (const QString &sTag : tagsInItem) {
                // 按磁盘流名规则先净化，避免库/磁盘出现 "C++:语言" vs "C++_语言"
                const QString sSanitized = ADSOperation::sanitizeTagName(sTag);
                if (!sSanitized.isEmpty() && !listTags.contains(sSanitized))
                    listTags.append(sSanitized);
            }
        }
        // 追加到已有标签之后，保留文件原有标签顺序（AI 生成的标签按模型给出的顺序排在其后）
        const bool bOk = ADSOperation::appendTags(filePath, listTags);
        emit sendTagChanged(filePath);
        if (!bOk) {
            // 区分「标签数量超上限」和「写入失败」——
            // 前者是设计上的限制（每个文件最多 5 个），不是磁盘/权限问题，
            // 给错提示会让用户以为文件坏了。
            if (ADSOperation::wouldExceedLimit(filePath, listTags.count())) {
                return recordFailure(filePath,
                                     tr("标签数量已达上限（每个文件最多 %1 个），"
                                        "本次 AI 生成的标签未能添加")
                                         .arg(ADSOperation::MAX_TAGS_PER_FILE));
            }            return recordFailure(filePath, tr("标签写入不完整（已有标签未丢失，请检查占用/权限）"));
        }
        tags = listTags.join(",");
        if (!tags.isEmpty())
            emit sendTags(tags);
    }

    ++m_succeeded;
    ++m_done;
    emit sendAIProgress(m_done);
    // 之前解析出 summary 却直接丢弃，这里通过信号上报，不再浪费模型输出。
    if (obj.contains("summary")) {
        QString sSummary = obj.value("summary").toString();
        if (!sSummary.isEmpty())
            emit sendSummary(sSummary);
    }

    QString sProcessInfo = QString("%1      %2")
                               .arg(filePath, tags.isEmpty() ? tr("（模型未给出标签）") : tags);
    m_qLSucceeded << QStringLiteral("[成功] %1  %2")
                         .arg(filePath, tags.isEmpty() ? tr("（模型未给出标签）") : tags);
    emit sendProcessInfo(sProcessInfo);

    return true;
}
