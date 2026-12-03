/**
** 【AI 环境准备进度窗口】
**
** 本地 Ollama 下载模型（或安装 Python/依赖）时弹出的非模态浮动窗口。
** 之前进度只写在状态栏，字小、信息简略，用户很容易忽略；这里用：
**   - 醒目的阶段标题（大字号）
**   - 进度条（解析 ollama pull 输出的百分比）
**   - 详细日志区（下载速度、已下载/总大小、耗时等原始输出）
**   - 窗口标题同步阶段/百分比，切到别的应用也能在任务栏看到进度
** 非模态、不置顶，不切换主界面文件列表，也不会盖住设置等模态对话框；
** 关掉窗口只是隐藏，不会中断任务，
** 要取消必须点【停止】按钮（文字随阶段变化：停止下载 / 停止预热 / 停止安装）。
**/
#ifndef AIPREPAREPROGRESSDIALOG_H
#define AIPREPAREPROGRESSDIALOG_H

#include <QDialog>

class QLabel;
class QProgressBar;
class QPlainTextEdit;
class QPushButton;
class QCloseEvent;

class AiPrepareProgressDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AiPrepareProgressDialog(QWidget *parent = nullptr);

    /** 当前阶段（如"下载模型 qwen2.5:7b…"）；会重置进度条 */
    void setStage(const QString &sStage);
    /** 追加一行 ollama/pip 原始输出；内部解析百分比更新进度条和窗口标题 */
    void appendLog(const QString &sLine);
    /** 准备结束：停止按钮禁用，标题标记完成/失败 */
    void setFinished(bool bOk, const QString &sMessage);

signals:
    /** 点【停止XX】：请求中断准备线程 */
    void sendStop();

protected:
    void showEvent(QShowEvent *event) override;

private:
    /** 点 X 只是隐藏窗口，任务继续（要取消请点停止按钮） */
    void reject() override;

    QLabel        *m_stageLabel = nullptr;
    QProgressBar  *m_progressBar = nullptr;
    QPlainTextEdit *m_logEdit = nullptr;
    QPushButton   *m_stopButton = nullptr;

    QString m_sStage;
    int     m_nPercent = -1;   // -1 表示当前阶段没有可解析的百分比
    bool    m_bMoved = false;
};

#endif // AIPREPAREPROGRESSDIALOG_H
