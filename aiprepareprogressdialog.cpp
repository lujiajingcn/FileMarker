#include "aiprepareprogressdialog.h"

#include <QDir>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRect>
#include <QRegularExpression>
#include <QShowEvent>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QtGlobal>

AiPrepareProgressDialog::AiPrepareProgressDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("AI 环境准备"));
    // 非模态工具窗：不置顶、不抢占焦点，用户仍可正常打开设置界面/操作文件列表。
    // 放在屏幕右上区域并在开始时 raise，足够显眼，又不会盖住模态对话框。
    setWindowFlags(Qt::Tool | Qt::WindowCloseButtonHint | Qt::WindowMinimizeButtonHint);
    setAttribute(Qt::WA_DeleteOnClose, false);   // 由 FormFileBrowser 持有、复用
    resize(560, 340);
    setMinimumSize(420, 240);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    m_stageLabel = new QLabel(tr("检查环境…"), this);
    QFont font = m_stageLabel->font();
    font.setPointSizeF(font.pointSizeF() + 3);
    font.setBold(true);
    m_stageLabel->setFont(font);
    m_stageLabel->setWordWrap(true);
    layout->addWidget(m_stageLabel);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setTextVisible(true);
    m_progressBar->setFormat(tr("准备中…"));   // 没有百分比时不显示假的 0%
    layout->addWidget(m_progressBar);

    m_logEdit = new QPlainTextEdit(this);
    m_logEdit->setReadOnly(true);
    m_logEdit->setMaximumBlockCount(400);      // 防止长时间下载把内存撑爆
    m_logEdit->setPlaceholderText(tr("详细信息将显示在这里（下载速度、文件大小、耗时…）"));
    QFont logFont = m_logEdit->font();
    logFont.setPointSizeF(logFont.pointSizeF() - 1);
    m_logEdit->setFont(logFont);
    layout->addWidget(m_logEdit, 1);

    auto *btnLayout = new QHBoxLayout();
    btnLayout->addStretch(1);
    m_stopButton = new QPushButton(tr("停止准备"), this);
    connect(m_stopButton, &QPushButton::clicked, this, [this]() {
        m_stopButton->setEnabled(false);
        emit sendStop();
    });
    btnLayout->addWidget(m_stopButton);
    auto *btnClose = new QPushButton(tr("隐藏窗口"), this);
    connect(btnClose, &QPushButton::clicked, this, &QDialog::hide);
    btnLayout->addWidget(btnClose);
    layout->addLayout(btnLayout);
}

void AiPrepareProgressDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);

    // 居中到应用主窗口（而不是屏幕右上角）：点 AI 打标弹出的窗口出现在窗口中央，
    // 一眼就能看到，也不会跑到别的显示器或被主窗口边缘挡住。
    // 每次显示都重新居中：从状态栏【查看 AI 进度】重新打开时也回到中央。
    QWidget *pHost = parentWidget() != nullptr ? parentWidget()->window() : nullptr;
    if (pHost == nullptr || pHost == this)
        return;

    const QRect frame = pHost->frameGeometry();   // 含标题栏边框，才是用户看到的整块区域
    int nX = frame.center().x() - width() / 2;
    int nY = frame.center().y() - height() / 2;
    // 主窗口很小时别让对话框整个跑到屏幕外
    nX = qBound(frame.left(), nX, frame.right() - width());
    nY = qBound(frame.top(), nY, frame.bottom() - height());
    move(nX, nY);
}

void AiPrepareProgressDialog::reject()
{
    // 点 X / Esc 只隐藏窗口，下载继续（真正取消要点停止按钮）
    hide();
}

void AiPrepareProgressDialog::setStage(const QString &sStage)
{
    m_sStage = sStage;
    m_stageLabel->setText(sStage);
    // 按钮文字跟随当前阶段：预热/安装/下载时的动作都是"停止"，
    // 但写成"停止下载"会让用户以为当前不在下载就不能点。
    QString sStopText = tr("停止准备");
    if (sStage.contains(QStringLiteral("下载")))
        sStopText = tr("停止下载");
    else if (sStage.contains(QStringLiteral("预热")))
        sStopText = tr("停止预热");
    else if (sStage.contains(QStringLiteral("安装")))
        sStopText = tr("停止安装");
    m_stopButton->setText(sStopText);
    m_nPercent = -1;
    m_progressBar->setValue(0);
    m_progressBar->setFormat(tr("准备中…"));
    setWindowTitle(tr("AI 环境准备 - %1").arg(sStage));
}

void AiPrepareProgressDialog::appendLog(const QString &sLine)
{
    if (sLine.isEmpty())
        return;
    m_logEdit->appendPlainText(sLine);

    // ollama pull 进度行形如： "pulling 4e2e...:  45% ▕████░░░▏ 500MB/1.1GB 12MB/s"
    // 取行内最后一个百分比（新版 Ollama 可能一行带多个数字）。
    static const QRegularExpression rePercent(QStringLiteral("(\\d{1,3})\\s*%"));
    QRegularExpressionMatchIterator it = rePercent.globalMatch(sLine);
    int nLast = -1;
    while (it.hasNext())
        nLast = it.next().captured(1).toInt();
    if (nLast < 0 || nLast > 100)
        return;

    m_nPercent = nLast;
    m_progressBar->setValue(nLast);
    m_progressBar->setFormat(QStringLiteral("%p%"));
    setWindowTitle(tr("AI 环境准备 - %1 %2%").arg(m_sStage).arg(nLast));
}

void AiPrepareProgressDialog::setFinished(bool bOk, const QString &sMessage)
{
    m_stopButton->setEnabled(false);
    m_stageLabel->setText(sMessage);
    if (bOk) {
        m_progressBar->setValue(100);
        m_progressBar->setFormat(tr("完成"));
        setWindowTitle(tr("AI 环境准备完成"));
    } else {
        m_progressBar->setFormat(tr("已停止"));
        setWindowTitle(tr("AI 环境准备已停止"));
    }
}
