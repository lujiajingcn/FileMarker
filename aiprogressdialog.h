/**
** 【AI 进度窗口】
**
** 一个窗口承载 AI 打标的整个流程，两个阶段共用：
**
**   1) 环境准备阶段（下载模型 / 安装依赖 / 预热）：
**      - 醒目的阶段标题（大字号）
**      - 进度条（解析 ollama pull 输出的百分比）
**      - 详细日志区（下载速度、已下载/总大小、耗时等原始输出）
**
**   2) AI 打标阶段（逐个文件调用模型生成标签）：
**      - 已处理文件数
**      - **当前文件的完整路径**（状态栏宽度不够时会被省略，这里完整显示、可选中复制）
**      - 每个文件的处理结果明细（成功标签 / 失败原因 / 跳过原因）
**
** 状态栏只有一行，长路径必然被省略号截断；本窗口把状态栏显示不全的内容
** 原样展开，让用户随时点状态栏的【查看 AI 进度】就能看到实际进度。
**
** 非模态、不置顶，不切换主界面文件列表，也不会盖住设置等模态对话框；
** 关掉窗口只是隐藏，不会中断任务，
** 要取消必须点【停止】按钮（文字随阶段变化：停止下载 / 停止预热 / 停止安装 / 停止打标）。
**/
#ifndef AIPROGRESSDIALOG_H
#define AIPROGRESSDIALOG_H

#include <QDialog>

class QLabel;
class QProgressBar;
class QPlainTextEdit;
class QPushButton;
class QShowEvent;
class QTimer;

class AiProgressDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AiProgressDialog(QWidget *parent = nullptr);

    /** 进入"环境准备"模式：清空日志、进度条归零、隐藏"当前文件"一行 */
    void beginPrepare();
    /** 准备阶段：当前阶段（如"下载模型 qwen2.5:7b…"）；会重置进度条 */
    void setStage(const QString &sStage);
    /** 准备阶段：追加一行 ollama/pip 原始输出；内部解析百分比更新进度条 */
    void appendLog(const QString &sLine);
    /** 准备阶段结束：停止按钮禁用，标题标记完成/失败 */
    void setPrepareFinished(bool bOk, const QString &sMessage);

    /**
    * 切换到"AI 打标"模式。
    * bNewRound = true：新一轮打标（准备阶段已结束或直接就打标），清空日志区，
    *                 避免和上一轮的结果混在一起；
    * bNewRound = false：紧接着准备阶段（同一轮），保留准备阶段的下载日志。
    */
    void beginTagging(bool bNewRound = false);
    /** 打标阶段：已处理文件数 */
    void setTaggingCount(int nDone);
    /** 打标阶段：当前正在处理的文件（完整路径，不做省略） */
    void setTaggingCurrent(const QString &sFilePath);
    /** 打标阶段：追加一条文件处理结果（成功/失败/跳过） */
    void appendTaggingLog(const QString &sLine);
    /** 打标阶段结束：写一句总结（例如"成功 12 个，失败 1 个"） */
    void setTaggingFinished(const QString &sSummary);

    /**
    * 任务结束后自动隐藏窗口（用户可能正在看结果，2 秒后就让位给文件列表）。
    * 用户手动重新打开时会取消这个定时器。
    */
    void scheduleAutoHide(int nDelayMs = 2000);

    /**
    * 打开窗口（供"查看 AI 进度"按钮调用）。
    * 除了 show/raise/activate，还必须取消"自动隐藏"定时器：
    * 窗口已经可见时再调 show() 不会触发 showEvent，定时器若不取消，
    * 用户正在看的内容会在 2 秒后凭空消失。
    */
    void showProgressWindow();

    /** 当前是否处于"AI 打标"阶段（决定【停止…】该停哪个线程） */
    bool isTaggingMode() const { return m_mode == Mode::Tagging; }

signals:
    /** 点【停止…】：请求中断当前 AI 任务（准备或打标，由调用方决定停哪个线程） */
    void sendStop();

protected:
    void showEvent(QShowEvent *event) override;

private:
    /** 点 X 只是隐藏窗口，任务继续（要取消请点停止按钮） */
    void reject() override;

    /** 当前处于哪个阶段：决定停止按钮文案、进度条形态、"当前文件"行是否可见 */
    enum class Mode { Idle, Prepare, Tagging };

    QLabel        *m_stageLabel = nullptr;
    QLabel        *m_currentCaption = nullptr;   // "当前文件："这一行的标题
    QPlainTextEdit *m_currentEdit = nullptr;     // 当前文件完整路径（只读、可选中复制）
    QProgressBar  *m_progressBar = nullptr;
    QPlainTextEdit *m_logEdit = nullptr;
    QPushButton   *m_stopButton = nullptr;
    QTimer        *m_autoHideTimer = nullptr;    // 任务结束后自动隐藏

    Mode    m_mode = Mode::Idle;
    QString m_sStage;
    int     m_nPercent = -1;   // -1 表示当前阶段没有可解析的百分比
    int     m_nTagDone = 0;
};

#endif // AIPROGRESSDIALOG_H
