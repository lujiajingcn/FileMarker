#include "aiprogressdialog.h"

#include <QDir>
#include <QFont>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRect>
#include <QRegularExpression>
#include <QShowEvent>
#include <QTextCursor>
#include <QTimer>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QtGlobal>

AiProgressDialog::AiProgressDialog(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("AI 进度"));
    // 非模态工具窗：不置顶、不抢占焦点，用户仍可正常打开设置界面/操作文件列表。
    setWindowFlags(Qt::Tool | Qt::WindowCloseButtonHint | Qt::WindowMinimizeButtonHint);
    setAttribute(Qt::WA_DeleteOnClose, false);   // 由 FormFileBrowser 持有、复用
    resize(640, 420);
    setMinimumSize(460, 260);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    layout->setSpacing(8);

    m_stageLabel = new QLabel(tr("等待 AI 任务…"), this);
    m_stageLabel->setObjectName(QStringLiteral("aiStageLabel"));
    // 标题要明显大一圈，用来做"当前在干什么"的第一眼提示。
    //
    // 关键：应用字体是用 setPixelSize() 设的（见 main.cpp 的 applySystemUiFont），
    // 所以 font.pointSizeF() 返回的是 **-1**（没有磅值，只有像素值）。
    // 直接写 pointSizeF() + 3 会得到 2pt —— 标题被压成两像素高的一团糊，
    // 应用日志里的 "QFont::setPointSizeF: Point size <= 0" 就是这么来的。
    // 因此两种单位都要兼容：有 pixelSize 就按像素放大，否则才退回按磅值算。
    QFont font = m_stageLabel->font();
    if (font.pixelSize() > 0) {
        font.setPixelSize(qMax(14, qRound(font.pixelSize() * 1.45)));
    } else {
        const qreal basePointSize = font.pointSizeF() > 0 ? font.pointSizeF() : 12.0;
        font.setPointSizeF(qMax<qreal>(14.0, basePointSize + 3));
    }
    font.setBold(true);
    m_stageLabel->setFont(font);
    m_stageLabel->setWordWrap(true);
    layout->addWidget(m_stageLabel);

    m_progressBar = new QProgressBar(this);
    m_progressBar->setObjectName(QStringLiteral("aiProgressBar"));
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setTextVisible(true);
    // 默认不显示任何文字：标题已经把当前阶段说清楚了（"预热模型 xxx…"），
    // 再挂一个"准备中"纯属重复；等真解析出百分比时再切成 "%p%"。
    m_progressBar->setFormat(QString());
    layout->addWidget(m_progressBar);

    // 「当前文件」这一行：打标阶段显示完整路径（状态栏放不下，会被省略号截断）。
    // 用只读文本框而不是 QLabel：路径再长也不撑破窗口，还能选中复制。
    auto *currentLayout = new QHBoxLayout();
    currentLayout->setSpacing(6);
    m_currentCaption = new QLabel(tr("当前文件："), this);
    m_currentCaption->setObjectName(QStringLiteral("aiCurrentCaption"));
    m_currentCaption->setAlignment(Qt::AlignRight | Qt::AlignTop);
    m_currentCaption->setMinimumWidth(70);
    currentLayout->addWidget(m_currentCaption, 0);

    m_currentEdit = new QPlainTextEdit(this);
    m_currentEdit->setObjectName(QStringLiteral("aiCurrentEdit"));
    m_currentEdit->setReadOnly(true);
    m_currentEdit->setMaximumHeight(46);
    m_currentEdit->setPlaceholderText(tr("（暂无）"));
    // 同上：应用字体按像素设定，pointSizeF() 是 -1，不能直接减 1。
    QFont curFont = m_currentEdit->font();
    if (curFont.pixelSize() > 0) {
        curFont.setPixelSize(qMax(11, curFont.pixelSize() - 1));
    } else {
        curFont.setPointSizeF(curFont.pointSizeF() > 0 ? curFont.pointSizeF() - 1 : 8.0);
    }
    m_currentEdit->setFont(curFont);
    currentLayout->addWidget(m_currentEdit, 1);
    layout->addLayout(currentLayout);

    m_logEdit = new QPlainTextEdit(this);
    m_logEdit->setObjectName(QStringLiteral("aiLogEdit"));
    m_logEdit->setReadOnly(true);
    m_logEdit->setMaximumBlockCount(400);      // 防止长时间下载把内存撑爆
    m_logEdit->setPlaceholderText(tr("详细信息将显示在这里（下载速度、文件大小、耗时…）"));
    // 同上：应用字体按像素设定（pointSizeF() == -1），减 1 会得到负值。
    QFont logFont = m_logEdit->font();
    if (logFont.pixelSize() > 0) {
        logFont.setPixelSize(qMax(10, logFont.pixelSize() - 1));
    } else {
        logFont.setPointSizeF(logFont.pointSizeF() > 0 ? logFont.pointSizeF() - 1 : 8.0);
    }
    m_logEdit->setFont(logFont);
    layout->addWidget(m_logEdit, 1);

    auto *btnLayout = new QHBoxLayout();
    btnLayout->addStretch(1);
    m_stopButton = new QPushButton(tr("停止"), this);
    m_stopButton->setObjectName(QStringLiteral("aiStopButton"));
    connect(m_stopButton, &QPushButton::clicked, this, [this]() {
        m_stopButton->setEnabled(false);
        emit sendStop();
    });
    btnLayout->addWidget(m_stopButton);
    auto *btnClose = new QPushButton(tr("隐藏窗口"), this);
    connect(btnClose, &QPushButton::clicked, this, &QDialog::hide);
    btnLayout->addWidget(btnClose);
    layout->addLayout(btnLayout);

    // 任务结束后自动隐藏：用户可能正盯着看结果，2 秒后窗口就自动让位。
    // 手动重新打开时（showEvent）会取消它。
    m_autoHideTimer = new QTimer(this);
    m_autoHideTimer->setObjectName(QStringLiteral("aiAutoHideTimer"));
    m_autoHideTimer->setSingleShot(true);
    connect(m_autoHideTimer, &QTimer::timeout, this, &QDialog::hide);

    // 默认（空闲）：不显示进度条、不显示当前文件
    m_progressBar->hide();
    m_currentCaption->hide();
    m_currentEdit->hide();
    m_stopButton->setEnabled(false);
}

void AiProgressDialog::showEvent(QShowEvent *event)
{
    QDialog::showEvent(event);

    // 用户主动打开时取消"自动隐藏"，否则窗口刚弹出就被藏起来。
    if (m_autoHideTimer != nullptr)
        m_autoHideTimer->stop();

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

void AiProgressDialog::reject()
{
    // 点 X / Esc 只隐藏窗口，下载继续（真正取消要点停止按钮）
    hide();
}

// ---------------------------------------------------------------- 环境准备阶段

void AiProgressDialog::beginPrepare()
{
    m_mode = Mode::Prepare;
    m_nPercent = -1;
    m_nTagDone = 0;

    m_progressBar->show();
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(0);
    m_progressBar->setFormat(QString());   // 无百分比时不显示文字（不显示假的 0%）
    m_currentCaption->hide();
    m_currentEdit->hide();
    m_stopButton->setEnabled(true);
    m_stopButton->setText(tr("停止准备"));
    m_logEdit->clear();
    setWindowTitle(tr("AI 环境准备"));
}

void AiProgressDialog::setStage(const QString &sStage)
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
    m_progressBar->setFormat(QString());   // 无百分比时不显示文字
    setWindowTitle(tr("AI 环境准备 - %1").arg(sStage));
}

void AiProgressDialog::appendLog(const QString &sLine)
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

void AiProgressDialog::setPrepareFinished(bool bOk, const QString &sMessage)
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

// ---------------------------------------------------------------- AI 打标阶段

void AiProgressDialog::beginTagging(bool bNewRound)
{
    m_mode = Mode::Tagging;
    m_nTagDone = 0;

    // 打标阶段没有百分比（总文件数事先未知，且可能中途提前停止），
    // 用不确定态进度条表示"正在跑"，真正的计数显示在标题上。
    m_progressBar->show();
    m_progressBar->setRange(0, 0);      // 0,0 = 忙碌动画
    m_progressBar->setFormat(tr("正在打标…"));
    m_currentCaption->show();
    m_currentEdit->show();
    m_currentEdit->clear();
    m_stopButton->setEnabled(true);
    m_stopButton->setText(tr("停止打标"));
    setWindowTitle(tr("AI 打标进度"));
    m_stageLabel->setText(tr("AI 打标：已处理 0 个文件"));

    // 新一轮打标要清空日志区：否则上一轮的逐文件结果会和这一轮混在一起，
    // 看着像"同一个文件既成功又失败"。紧接着准备阶段（同一轮）则保留下载日志。
    if (bNewRound)
        m_logEdit->clear();
}

void AiProgressDialog::setTaggingCount(int nDone)
{
    m_nTagDone = nDone;
    m_stageLabel->setText(tr("AI 打标：已处理 %1 个文件").arg(nDone));
    setWindowTitle(tr("AI 打标进度 - 已处理 %1 个文件").arg(nDone));
}

void AiProgressDialog::setTaggingCurrent(const QString &sFilePath)
{
    if (sFilePath.isEmpty())
        return;
    m_currentEdit->setPlainText(sFilePath);
    // 光标回到开头，方便用户从最前面开始看/复制
    m_currentEdit->moveCursor(QTextCursor::Start);
}

void AiProgressDialog::appendTaggingLog(const QString &sLine)
{
    if (sLine.isEmpty())
        return;
    m_logEdit->appendPlainText(sLine);
}

void AiProgressDialog::setTaggingFinished(const QString &sSummary)
{
    m_stopButton->setEnabled(false);
    m_progressBar->setRange(0, 100);
    m_progressBar->setValue(100);
    m_progressBar->setFormat(tr("已完成"));
    if (!sSummary.isEmpty())
        m_stageLabel->setText(sSummary);
    setWindowTitle(tr("AI 打标完成"));
}

void AiProgressDialog::scheduleAutoHide(int nDelayMs)
{
    if (m_autoHideTimer == nullptr)
        return;
    m_autoHideTimer->start(nDelayMs);
}

void AiProgressDialog::showProgressWindow()
{
    // 窗口已经可见时 show() 不会触发 showEvent，所以这里必须显式取消自动隐藏，
    // 否则用户点开窗口正看着，自动隐藏定时器又把窗口收走。
    if (m_autoHideTimer != nullptr)
        m_autoHideTimer->stop();
    show();
    raise();
    activateWindow();
}
