#ifndef THREADADDLABELBYAI_H
#define THREADADDLABELBYAI_H

#include <QThread>
#include <QFileInfo>
#include <QStringList>

#include "aisettings.h"

class ThreadAddTagByAI : public QThread
{
    Q_OBJECT

public:
    ThreadAddTagByAI(QObject *parent = nullptr);

    void setDirs(const QStringList &dirs);

    /**
     * 直接处理指定的文件（用户在文件列表里选了若干文件时用）。
     * 为空时仍按 setDirs() 的目录遍历处理。
     */
    void setFiles(const QStringList &qLFiles);

    void stopThread();

signals:
    // 结束信号带上统计与首个错误，UI 才能提示"AI 根本没跑起来"，
    // 而不是像以前那样静默回到文件列表。
    void sendFinish(int nSucceeded, int nFailed, int nSkipped, const QString &sFirstError,
                    int nUnprocessed = 0);
    /** 每处理完一个文件发一次，进度页据此显示"已处理 N 个文件" */
    void sendAIProgress(int nDone);
    /** 当前正在处理的文件（完整路径）：状态栏放不下时，进度窗口用它显示全路径 */
    void sendCurrentFile(const QString &sFilePath);
    void sendProcessInfo(const QString &sProcessedFilePath);
    void sendTags(const QString &tags);
    void sendSummary(const QString &summary);
    /** 某个文件的标签已写入磁盘，主线程据此让搜索缓存失效 */
    void sendTagChanged(const QString &sFilePath);
    /** 本次打标的完整文件清单（成功/失败/跳过/未处理），结束后供用户回看 */
    void sendFileResults(const QString &sDetail);

protected:
    void run();

    bool addTag(const QFileInfo& info);

    /**
     ** 按「用哪个模型」把文件分组，本地 Ollama 模式下逐组处理。
     **
     ** 为什么分组：本地 Ollama 的文本模型和视觉模型是两个不同的模型，
     ** 每个冷加载要 200~300 秒；本机 16GB 也装不下两个 7B 模型同时驻留。
     ** 若按文件清单顺序混着来（文本→图片→文本→图片），
     ** 模型会在两组之间反复切换，每次都要重新冷加载。
     ** 分组后每个模型只加载一次，把该模型能处理的文件一次处理完。
     **
     ** 云端 API 模式不分组 —— 那是远程调用，不需要加载模型，
     ** 保持用户预期的原始顺序即可。
     **/
    void processGroupedByModel();

    /** 处理一组文件；返回 false 表示应提前停止（剩余文件已记入「未处理」）。 */
    bool processFileList(const QStringList &qLFiles, const QString &sGroupLabel);

    /**
     ** 预热一个本地模型，让它驻留在 Ollama 内存里。
     ** 每一组开始处理前调用 —— 这才是「一个模型用到底再换下一个」。
     **
     ** ⚠️ 成功判定必须看脚本输出的 JSON 的 ok 字段，不能只看进程退出码：
     ** 脚本 --warmup 失败时依然输出 {"ok": false, ...} 并以 0 退出，
     ** 只看退出码会把失败当成成功（界面出现「{"ok": false}」后面
     ** 紧跟「模型已就绪」的矛盾输出）。
     **/
    bool warmupModel(const QString &sModel, QString *psError);

    /** 卸载某个本地模型，释放它占的内存（切换到下一个模型前调用）。 */
    void releaseOllamaModel(const QString &sModel);

    /** 把图片缩放/压缩成临时 jpg（云端 API 与本地 Ollama 共用），失败返回空。 */
    QString makeModelImageCopy(const QString &sFilePath, QString *psError);

    /** 汇总本次处理清单：发信号 + 写入 FileMarker.log，便于事后核对。 */
    void reportFileResults();

private:
    // 记录一次失败：计数 + 只保留第一条错误 + 输出到进度页
    bool recordFailure(const QString &sFilePath, const QString &sReason, const QString &sDetail = QString());

    AiSettings      m_ai;      // 本次打标使用的服务端配置（Ollama / 云端 API）
    QStringList     m_dirs;
    QStringList     m_files;
    int             m_succeeded = 0;
    int             m_failed = 0;
    int             m_skipped = 0;
    int             m_done = 0;
    int             m_unprocessed = 0;   // 提前停止时尚未处理的文件数
    QString         m_firstError;
    QStringList     m_qLSucceeded;       // "路径  标签：xx,yy"
    QStringList     m_qLFailed;          // "路径  失败：原因"
    QStringList     m_qLSkipped;         // 不支持的文件类型
    QStringList     m_qLUnprocessed;     // 提前停止时没来得及处理的文件
};

#endif // THREADADDLABELBYAI_H
