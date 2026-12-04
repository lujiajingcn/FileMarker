#ifndef UTILITY_H
#define UTILITY_H

#include <QString>
#include <QStringList>
#include <QSet>
#include <QTextStream>
#include <QMutex>

#include "common.h"

class Utility
{
public:
    Utility();

    static QTextStream tsLogInfo;
    static QMutex mutex;

    static void myMessageHandler(QtMsgType mType, const QMessageLogContext&, const QString& sMsg);

    /** 退出前在锁内 flush 并摘掉日志设备，避免与工作线程日志竞争 */
    static void shutdownLog();

    /** 设置文件路径：程序目录可写就用程序目录，否则回退到用户 AppData */
    static QString settingsFilePath();

    /** 查找 AI 打标脚本 extract_and_tag.py：程序目录 → 上级目录 → 源码目录 → 环境变量。 */
    static QString aiScriptPath();

    /**
     ** 解析 Ollama 可执行文件（ollama.exe）路径。
     ** 查找顺序：便携包内置（<程序目录>/ai/ollama/ollama.exe）→ PATH → 三个标准安装位置。
     ** 找不到时返回空串。pbPortable 返回 true 表示命中的是便携包内置的那份。
     **/
    static QString resolveOllamaExe(bool *pbPortable = nullptr);

    /**
     ** 解析 Ollama 模型目录（对应环境变量 OLLAMA_MODELS）。
     **
     ** 规则（按优先级）：
     **   1. sExplicit 非空 → 直接用它（用户在设置里手动指定的）；
     **   2. 【已经有模型】的目录优先：便携包 ai/models → models → 历史版本写死的 E:\\models
     **      （用户那里可能已经攒了几十 GB 模型，不能因为改版就逼他重新下载）；
     **   3. 都没有 → 落到第一个可写的便携目录（包内），再退 E:\\models，最后退用户 AppData。
     **
     ** pbPortable 返回 true 表示这是便携包内的目录 —— 这种路径不该写进注册表，
     ** 因为整个文件夹换个位置它就失效了（写死了反而会坑到用户）。
     **/
    static QString resolveOllamaModelsDir(const QString &sExplicit = QString(),
                                           bool *pbPortable = nullptr);

    /** 便携包内置的 Python：<程序目录>/ai/python/python.exe；没有则返回空串。 */
    static QString portablePythonExe();

    static QString createUuid();

    /** 判断两个QStringList是否有相同的元素 */
    static bool hasEqualElement(const QStringList &list1, const QStringList &list2);

    /** Qt6 已移除 QList::toSet()，统一用这个辅助函数 */
    static QSet<QString> toSet(const QStringList &list);

    /** 判断一个QStringList是否包含另一个QStringList的全部元素，不考虑元素顺序 */
    static bool isContains(const QStringList &list1, const QStringList &list2);

    /**
     ** 判断一个流名是否属于"本程序的标签流"。
     ** 注意语义：不是语法校验（非法字符由 ADSOperation::sanitizeTagName 负责），
     ** 这里只排除空名、浏览器写的 Zone.Identifier 和本程序自己的归属清单。
     ** 入参按值传递：内部会去掉 :$DATA 后缀，不能改到调用者的字符串。
     **/
    static bool isADSNameValid(QString sADSName);

    /** 去掉 NTFS 流名末尾的 ":$DATA"（FindFirstStreamW 返回的形式），得到真正的标签名 */
    static QString adsNameWithoutType(QString sADSName);

    /**
     ** 拆分标签字符串，兼容英文逗号(,)、中文逗号(，)、顿号(、)、英文分号(;)、中文分号(；)
     ** 结果已去除首尾空白、空项和重复项，保持原有先后顺序。
     **/
    static QStringList splitLabels(const QString &sLabels);

    /**
     ** 拆分标签，但保留 existingTags 中已有的标签名不被拆开。
     ** 用于编辑历史标签（旧版本允许标签名里含 "，、；"），避免一编辑就被拆成多个。
     **/
    static QStringList splitLabelsPreservingExisting(const QString &sLabels,
                                                     const QStringList &existingTags);

    /**
     ** Ollama 服务是否在监听 11434 端口。
     ** 用 TCP 连接探测而不是发 HTTP 请求 —— 服务正忙于加载模型时，
     ** /api/tags 要等 2 秒以上，而端口探测是瞬时的。
     **/
    static bool isOllamaServerUp();

    /**
     ** 结束「指定路径的那个」Ollama 服务进程。
     **
     ** 必须按可执行文件完整路径精确匹配，不能按镜像名 taskkill /IM ollama.exe：
     ** 那会把用户自己装的系统版 Ollama 以及托盘程序 ollama app.exe 一起干掉。
     ** 返回 true 表示已成功结束（或本来就没有匹配的进程）。
     **/
    static bool killOllamaByPath(const QString &sOllamaExe, QString *psError = nullptr);

    /**
     ** 重启本机 Ollama 服务：先结束旧实例，再用当前进程的环境变量启动新的。
     **
     ** 为什么必须重启：「模型加载超时」(OLLAMA_LOAD_TIMEOUT) 与「模型保活」
     ** (OLLAMA_KEEP_ALIVE) 都是 **服务端进程的环境变量**，只在启动那一刻生效。
     ** 已经跑着的实例拿不到新值 —— 改设置对它是无效的。
     ** QProcess::startDetached 没有 QProcessEnvironment 重载，
     ** 所以只能靠 qputenv 让子进程继承（调用方需先设好这两个变量）。
     **
     ** psError 非空时失败原因写进去；bWaitReady 为 true 时会等端口就绪。
     **/
    static bool restartOllamaServer(const QString &sOllamaExe, QString *psError = nullptr,
                                    bool bWaitReady = true);
};

#endif // UTILITY_H
