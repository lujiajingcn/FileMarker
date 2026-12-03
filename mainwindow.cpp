#include "mainwindow.h"

#include "toolicons.h"
#include "ui_mainwindow.h"

#include "aisettings.h"
#include "dlgaisettings.h"
#include "dlgauthor.h"
#include "utility.h"
#include <QAction>
#include <QApplication>
#include <QDebug>
#include <QDialog>
#include <QPlainTextEdit>
#include <QVBoxLayout>
#include <QScreen>
#include <QSettings>
#include <QStatusBar>
#include <QTimer>
#include <QDirIterator>
#include <QProgressDialog>
#include <QMessageBox>
#include <QFileInfo>
#include <QProcess>
#include <QPushButton>
#include <QMenu>
#include <QShortcut>
#include <QMenuBar>
#include <QToolBar>
#include <QToolButton>
#include "adsoperation.h"

MainWindow::MainWindow(QWidget *parent) :
    QMainWindow(parent),
    m_geometryTimer(nullptr),
    ui(new Ui::MainWindow)
{
    g_sAppDir = QCoreApplication::applicationDirPath();

    // 日志要在 setupUi 之前装好：标签库（FormLabels）是在 setupUi 里构造的，
    // 它读 labels.xml 失败时的 qCritical 必须能落进日志，否则用户只看到"标签库空了"。
    initLogMessageHanlder();

    ui->setupUi(this);

    // 面板浅色轮廓：
    // 左侧导航 / 中间内容 / 右侧两个 dock 原来都是纯白，和窗口背景融成一片，
    // 看不出面板边界。这里给每个面板加 1px 浅灰边，分隔条用更浅的底色。
    setStyleSheet(QStringLiteral(
        // 窗口底色略灰，面板纯白 + 浅灰边，边界就清楚了
        "QMainWindow { background: #F2F4F7; }"
        "QDockWidget { border: 1px solid #D7DCE2; background: #FFFFFF; }"
        "QMainWindow::separator { background: #F2F4F7; width: 4px; height: 4px; }"
        "QWidget#wFileNavigation { border: 1px solid #D7DCE2; background: #FFFFFF; }"
        "QStackedWidget#stackedWidget { border: 1px solid #D7DCE2; background: #FFFFFF; }"
        "QWidget#dwcLabels, QWidget#dwcCurDirLabels { border: 1px solid #D7DCE2; background: #FFFFFF; }"
        // splitter 缝隙用窗口底色，视觉上就是两块面板之间的分隔线
        "QSplitter::handle { background: #F2F4F7; }"
        // 选中行要醒目：浅蓝底 + 深蓝字（窗口失焦时略浅，但依然一眼能看出选中）
        "QTreeView, QTableView, QListView {"
        "  selection-background-color: #BFD9FF; selection-color: #0B2E55; }"
        "QTreeView::item:selected, QTableView::item:selected, QListView::item:selected {"
        "  background-color: #BFD9FF; color: #0B2E55; }"
        "QTreeView::item:selected:!active, QTableView::item:selected:!active,"
        " QListView::item:selected:!active {"
        "  background-color: #D9E8FB; color: #0B2E55; }"
        "QTreeView::item:hover:!selected, QTableView::item:hover:!selected {"
        "  background-color: #EEF4FC; }"
    ));

    // 顶部栏：目录树显示/隐藏 + 文件/帮助菜单，合并成一行（像 DSH 的顶栏）
    if (QToolButton *btnNav = ui->wFileBrowser->navToggleButton()) {
        btnNav->setFixedSize(20, 20);
        btnNav->setIconSize(QSize(18, 18));

        auto *tbTopNav = new QToolBar(tr("顶部"), this);
        tbTopNav->setObjectName(QStringLiteral("tbTopNav"));
        tbTopNav->setMovable(false);
        tbTopNav->setFloatable(false);
        tbTopNav->setStyleSheet(QStringLiteral(
            "QToolBar{background:transparent;border:none;spacing:2px;padding:0px 4px;}"
            "QMenuBar{background:transparent;border:none;}"));
        tbTopNav->addWidget(btnNav);

        // 新建一个菜单栏塞进顶栏（原来的 ui->menuBar 隐藏不用）。
        // 用真正的 QMenuBar 而不是 QToolButton，Alt+F / Alt+H 这类键盘习惯才保留。
        auto *mbTop = new QMenuBar(tbTopNav);
        mbTop->setNativeMenuBar(false);
        ui->menuFileManage->setTitle(tr("文件(&F)"));
        ui->menuHelp->setTitle(tr("帮助(&H)"));
        mbTop->addMenu(ui->menuFileManage);
        mbTop->addMenu(ui->menuHelp);
        tbTopNav->addWidget(mbTop);

        // 撑开剩余宽度，让按钮和菜单都贴左边
        auto *spacer = new QWidget(tbTopNav);
        spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        tbTopNav->addWidget(spacer);

        addToolBar(Qt::TopToolBarArea, tbTopNav);

        // 旧菜单栏里的两个菜单已经被移走，直接隐藏
        ui->menuBar->hide();
    }

    // 命令条图标改成代码绘制（原来的 16x16 PNG 在高分屏上放大后全是锯齿）
    applyVectorIcons();

    // 窗口移动/缩放后防抖保存，避免崩溃或强杀时丢失窗口状态
    m_geometryTimer = new QTimer(this);
    m_geometryTimer->setSingleShot(true);
    m_geometryTimer->setInterval(500);
    connect(m_geometryTimer, &QTimer::timeout, this, &MainWindow::saveWindowGeometry);

    // 保证默认窗口下详情列表的“标签”列也能完整显示（列宽策略见 FormPageFiles）。
    setMinimumSize(1000, 650);
    // 默认开大一点：994x663 时名称列会被压得很窄；不超过屏幕可用区域。
    const QRect rcAvail = QApplication::primaryScreen()->availableGeometry();
    resize(qMin(1280, rcAvail.width() - 80), qMin(820, rcAvail.height() - 80));

    // 恢复上次的窗口大小/位置；恢复上次访问的目录（等窗口显示后执行，保证模型已就绪）
    {
        QSettings settings(Utility::settingsFilePath(), QSettings::IniFormat);
        const QByteArray geometry = settings.value(QStringLiteral("window/geometry")).toByteArray();
        if (!geometry.isEmpty())
            restoreGeometry(geometry);
    }
    QTimer::singleShot(0, this, [this]() {
        ui->wFileBrowser->restoreLastDir();
    });

    // 显式连接菜单动作（此前依赖 on_<对象名>_<信号名> 的自动连接）
    connect(ui->actionHelp, &QAction::triggered, this, &MainWindow::onActionHelpTriggered);
    connect(ui->actionAuthor, &QAction::triggered, this, &MainWindow::onActionAuthorTriggered);

    // 菜单栏只剩【文件】里的退出项（方案A：文件命令已下沉到文件浏览页的命令条）
    connect(ui->actionExit, &QAction::triggered, this, &QWidget::close);

    // 【文件】菜单：标签导出/导入。
    // 标签存在 NTFS 数据流里，文件拷到 U 盘(FAT32)/压缩包/网盘时会被丢掉，导出是唯一的兜底手段。
    QAction *actionExportTags = new QAction(tr("导出标签…"), this);
    ui->menuFileManage->insertAction(ui->actionExit, actionExportTags);
    connect(actionExportTags, &QAction::triggered, ui->wFileBrowser, &FormFileBrowser::exportTagsToFile);

    QAction *actionImportTags = new QAction(tr("导入标签…"), this);
    ui->menuFileManage->insertAction(ui->actionExit, actionImportTags);
    connect(actionImportTags, &QAction::triggered, ui->wFileBrowser, &FormFileBrowser::importTagsFromFile);

    // AI 打标服务端设置：本地 Ollama / 云端 API（OpenAI 兼容）
    QAction *actionAiSettings = new QAction(tr("AI 打标设置…"), this);
    ui->menuFileManage->insertAction(ui->actionExit, actionAiSettings);
    connect(actionAiSettings, &QAction::triggered, this, &MainWindow::onActionAiSettingsTriggered);

    ui->menuFileManage->insertSeparator(ui->actionExit);

    // 清理未使用标签：扫描选中目录（含子目录），把没有任何文件使用的库标签删掉
    QAction *actionCleanupLabels = new QAction(tr("清理未使用标签…"), this);
    ui->dwcLabels->addContextMenuAction(actionCleanupLabels);
    connect(actionCleanupLabels, &QAction::triggered, this, [this]() {
        const QStringList qLDirs = ui->wFileBrowser->getSelDirs();
        if (qLDirs.isEmpty())
            return;

        QSet<QString> setUsedLower;
        QProgressDialog progress(tr("正在扫描文件标签…"), tr("取消"), 0, 0, this);
        progress.setWindowModality(Qt::WindowModal);
        progress.setMinimumDuration(0);

        int nScanned = 0;
        bool bCanceled = false;
        for (const QString &sDir : qLDirs) {
            QDirIterator it(sDir, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString sFilePath = it.next();
                if ((++nScanned % 100) == 0) {
                    progress.setLabelText(tr("正在扫描文件标签…\n%1").arg(sFilePath));
                    QCoreApplication::processEvents();
                    if (progress.wasCanceled()) {
                        bCanceled = true;
                        break;
                    }
                }
                const QStringList qLTags = ADSOperation::listADSFileName(sFilePath);
                for (const QString &sTag : qLTags)
                    setUsedLower.insert(sTag.toLower());
            }
            if (bCanceled)
                break;
        }
        progress.close();

        if (bCanceled)
            return;

        QStringList qLUnused;
        const QStringList qLLibrary = ui->dwcLabels->allLabels();
        for (const QString &sLabel : qLLibrary) {
            if (!setUsedLower.contains(sLabel.toLower()) && !qLUnused.contains(sLabel))
                qLUnused << sLabel;
        }

        if (qLUnused.isEmpty()) {
            QMessageBox::information(this, tr("清理未使用标签"),
                                     tr("扫描了 %1 个文件，没有发现未使用的标签。").arg(nScanned));
            return;
        }

        QString sPreview = qLUnused.mid(0, 30).join("、");
        if (qLUnused.size() > 30)
            sPreview += tr("…等 %1 个").arg(qLUnused.size());

        QMessageBox box(this);
        box.setWindowTitle(tr("清理未使用标签"));
        box.setIcon(QMessageBox::Warning);
        box.setText(tr("扫描了 %1 个文件，以下 %2 个标签没有被任何文件使用：\n\n%3\n\n"
                       "从标签库删除后不可撤销，是否继续？")
                        .arg(nScanned).arg(qLUnused.size()).arg(sPreview));
        QPushButton *deleteButton = box.addButton(tr("删除"), QMessageBox::DestructiveRole);
        QPushButton *cancel = box.addButton(tr("取消"), QMessageBox::RejectRole);
        box.setDefaultButton(cancel);
        box.exec();
        if (box.clickedButton() == deleteButton)
            ui->dwcLabels->removeLabels(qLUnused);
    });

    // 撤销上一次标签操作：标签写盘不可撤销，至少要能给"刚才那一步"兜底
    QAction *actionUndoTag = ui->menuFileManage->addAction(tr("撤销上一次标签操作"));
    actionUndoTag->setShortcut(QKeySequence::Undo);
    actionUndoTag->setEnabled(false);
    connect(actionUndoTag, &QAction::triggered, ui->wFileBrowser, &FormFileBrowser::undoLastTagOperation);
    connect(ui->wFileBrowser, &FormFileBrowser::sendUndoStateChanged, actionUndoTag, &QAction::setEnabled);

    // AI 打标依赖外部 Python 脚本与依赖库，给个自检入口，免得只能看到运行失败
    QAction *actionCheckAI = ui->menuHelp->addAction(tr("检查 AI 打标环境…"));
    connect(actionCheckAI, &QAction::triggered, this, &MainWindow::checkAIEnvironment);

    // 把文件命令（AI/添加/清空/查找/遍历/查找条件）交给文件浏览页，由它在命令条上展示
    ui->wFileBrowser->setActions(ui->actionAddLabelbyAI,
                                 ui->actionAddLabels,
                                 ui->actionDelLabels,
                                 ui->actionSearchFilesbyLabels,
                                 ui->actionTraverseSelDirs);

    // 【标签库】中选中的标签，同步给文件浏览页（用于添加标签/查找）
    connect(ui->dwcLabels, &FormLabels::sendSelLabels, ui->wFileBrowser, &FormFileBrowser::onRecvSelLabels);
    // 反过来：把文件拖到标签库的某个标签上 = 给这些文件加这个标签
    connect(ui->dwcLabels, &FormLabels::filesDroppedOnLabel,
            ui->wFileBrowser, &FormFileBrowser::onFilesDroppedOnLabel);

    // search treats a selected parent label as "this label + all of its children".
    // Must be connected AFTER the line above (which resets groups to singletons).
    connect(ui->dwcLabels, &FormLabels::sendSelLabels, this, [this](QStringList) {
        ui->wFileBrowser->onRecvLabelGroups(ui->dwcLabels->getSelLabelGroups());
    });

    // give the label library the cache DB so rename/delete can report
    // how many files use the label and optionally sync the change to files.
    ui->dwcLabels->setSqlOperation(ui->wFileBrowser->sqlOperation());

    // 【当前目录中的标签】里选中的标签，同样同步给文件浏览页
    connect(ui->dwcCurDirLabels, &FormCurDirLabels::sendSelLabels, ui->wFileBrowser, &FormFileBrowser::onRecvSelLabels);

    // 遍历选中文件夹后，把"目录 → 标签集合"的结果交给【当前目录中的标签】面板
    connect(ui->wFileBrowser, &FormFileBrowser::sendDirAndLabels, ui->dwcCurDirLabels, &FormCurDirLabels::onRecvDirAndLabels);

    // 切换目录时先清空【当前目录标签】，再显示新目录的标签
    connect(ui->wFileBrowser, &FormFileBrowser::sendClearDirLabels, ui->dwcCurDirLabels, &FormCurDirLabels::clearLabels);

    // 搜索/遍历等耗时操作的文字反馈（状态栏）：临时提示，超时后恢复 AI 常驻进度
    connect(ui->wFileBrowser, &FormFileBrowser::sendStatusMessage, this,
            [this](const QString &sMsg) { showTempStatus(sMsg); });

    // AI 打标/准备进度常驻状态栏（不切页面），空串表示清除。
    // 关键：记住常驻文字，任何 5 秒临时提示（如"设置已保存"）超时后都要恢复它，
    // 否则用户打开设置再返回时会看到进度条文字莫名消失。
    connect(ui->wFileBrowser, &FormFileBrowser::sendAiStatusMessage, this, [this](const QString &sMsg) {
        m_sAiPersistentStatus = sMsg;
        if (m_restoreAiStatusTimer != nullptr)
            m_restoreAiStatusTimer->stop();
        if (sMsg.isEmpty()) {
            statusBar()->clearMessage();
            statusBar()->setToolTip(QString());
        } else {
            statusBar()->showMessage(sMsg);
            // 状态栏宽度不够时长路径会被省略号截断，
            // 鼠标悬停在这里可以看到完整内容（点【查看 AI 进度】能看全部）。
            statusBar()->setToolTip(sMsg);
        }
    });

    // AI 进度窗口入口：常驻状态栏右侧。之前只在环境准备阶段短暂出现，
    // 准备一结束（或环境本来就就绪直接打标）就隐藏，用户根本找不到；
    // 现在常驻显示，随时可点击重新弹出准备/预热/打标的浮动进度窗口。
    m_aiProgressButton = new QPushButton(tr("查看 AI 进度"), this);
    m_aiProgressButton->setToolTip(tr("查看 AI 进度：环境准备（下载模型/预热）与打标进度，\n"
                                      "这里显示完整路径和逐个文件的结果，不受状态栏宽度限制"));
    connect(m_aiProgressButton, &QPushButton::clicked, this, &MainWindow::onShowAiProgress);
    statusBar()->addPermanentWidget(m_aiProgressButton);

    // 打标结束后状态栏常驻一个入口：用户可以继续做别的事，随时回看刚才处理了哪些文件
    m_aiResultButton = new QPushButton(tr("查看本次打标结果"), this);
    m_aiResultButton->setVisible(false);
    m_aiResultButton->setToolTip(tr("最近一次 AI 打标的文件清单：成功 / 失败 / 跳过 / 未处理"));
    connect(m_aiResultButton, &QPushButton::clicked, this, &MainWindow::onShowAiResultDetail);
    statusBar()->addPermanentWidget(m_aiResultButton);
    connect(ui->wFileBrowser, &FormFileBrowser::sendAiResultDetail, this,
            [this](const QString &sDetail) {
                m_sAiResultDetail = sDetail;
                if (m_aiResultButton != nullptr)
                    m_aiResultButton->setVisible(!sDetail.isEmpty());
            });

    // 文件的标签被编辑后（对话框/内联编辑），把结果回传给【标签库】，触发"是否加入标签库"的询问
    // 标签串由英文逗号分隔，形如 照片,故宫,2025
    // todo 这里用信号一路传到标签库，路径偏长，后续可以改成直接调用或事件总线
    connect(ui->wFileBrowser, &FormFileBrowser::sendLabels, ui->dwcLabels, &FormLabels::onRecvLabels);

    // AI 根据文件信息自动生成的标签，交给【标签库】归到"AI自动生成标签"分组下
    connect(ui->wFileBrowser, &FormFileBrowser::sendLabelsGeneratedByAI, ui->dwcLabels, &FormLabels::onRecvLabelsGeneratedByAI);
}

MainWindow::~MainWindow()
{
    // 保存窗口几何信息，下次启动恢复
    saveWindowGeometry();

    // 先销毁界面（析构过程中产生的日志仍写入文件），再把日志落盘并断开设备。
    // 最后恢复默认 handler：否则窗口销毁后 Qt 收尾阶段的日志会写进已关闭的
    // 文件，出现 "QIODevice::write (QObject): device not open"。
    delete ui;

    // 在锁内 flush 并摘掉日志设备，避免与工作线程日志竞争
    Utility::shutdownLog();
    qInstallMessageHandler(nullptr);
}

void MainWindow::saveWindowGeometry()
{
    QSettings settings(Utility::settingsFilePath(), QSettings::IniFormat);
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
}

void MainWindow::moveEvent(QMoveEvent *event)
{
    QMainWindow::moveEvent(event);
    if (m_geometryTimer != nullptr)
        m_geometryTimer->start();
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    if (m_geometryTimer != nullptr)
        m_geometryTimer->start();
}

/** 把命令条上的按钮图标换成代码绘制的版本：按实际像素尺寸渲染，高分屏下也清晰。 */
void MainWindow::applyVectorIcons()
{
    ui->actionAddLabelbyAI->setIcon(ToolIcons::make(ToolIcons::Ai));
    ui->actionAddLabels->setIcon(ToolIcons::make(ToolIcons::AddTag));
    ui->actionDelLabels->setIcon(ToolIcons::make(ToolIcons::ClearTags));
    ui->actionSearchFilesbyLabels->setIcon(ToolIcons::make(ToolIcons::Search));
    ui->actionTraverseSelDirs->setIcon(ToolIcons::make(ToolIcons::Traverse));
}

void MainWindow::initLogMessageHanlder()
{
    m_logFile.setFileName(g_sAppDir + "/" + LOG_FILE);
    if (!m_logFile.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        // 例如程序装在 C:\Program Files 这类只读目录时打开会失败；
        // 此时不绑定日志设备，所有日志静默丢弃（不崩溃），仅给出警告。
        qWarning() << "无法打开日志文件，日志将不写入文件" << m_logFile.fileName();
        return;
    }
    Utility::tsLogInfo.setDevice(&m_logFile);
    qInstallMessageHandler(Utility::myMessageHandler);
}

// 参考了 Qt Creator 的 UI Tour 功能，原始代码为 https://github.com/qt-creator/qt-creator/blob/qds/4.5/src/plugins/welcome/introductionwidget.cpp
void MainWindow::showHintMessage(const QString &sMessage)
{
    showTempStatus(sMessage);
}

/** 临时提示显示 5 秒；若 AI 进度正在常驻显示，超时后自动把它恢复回来。 */
void MainWindow::showTempStatus(const QString &sMessage)
{
    statusBar()->showMessage(sMessage, 5000);

    if (m_sAiPersistentStatus.isEmpty())
        return;
    if (m_restoreAiStatusTimer == nullptr) {
        m_restoreAiStatusTimer = new QTimer(this);
        m_restoreAiStatusTimer->setSingleShot(true);
        connect(m_restoreAiStatusTimer, &QTimer::timeout, this, [this]() {
            if (!m_sAiPersistentStatus.isEmpty())
                statusBar()->showMessage(m_sAiPersistentStatus);
        });
    }
    // 比临时提示的 5 秒略晚，确保覆盖它的那条消息先消失
    m_restoreAiStatusTimer->start(5100);
}

void MainWindow::onShowAiProgress()
{
    // 弹出 AI 进度窗口：
    //  - 环境准备中 → 显示下载/预热百分比和命令输出
    //  - 打标中     → 显示已处理数、当前文件完整路径、逐个文件的结果
    // 两者都没在跑时才提示"没有进行中的 AI 任务"。
    if (!ui->wFileBrowser->showAiProgressDialog()) {
        QMessageBox::information(this, tr("AI 进度"),
                                 tr("当前没有进行中的 AI 任务。\n\n"
                                    "环境准备（下载/预热模型）和 AI 打标期间，点这里可以随时查看实际进度，\n"
                                    "包括状态栏里显示不全的完整文件路径和每个文件的处理结果。"));
    }
}

void MainWindow::onShowAiResultDetail()
{
    if (m_sAiResultDetail.isEmpty())
        return;

    QDialog dlg(this);
    dlg.setWindowTitle(tr("本次 AI 打标结果"));
    dlg.resize(820, 520);
    auto *layout = new QVBoxLayout(&dlg);
    auto *edit = new QPlainTextEdit(&dlg);
    edit->setReadOnly(true);
    edit->setPlainText(m_sAiResultDetail);   // 清单可选中复制
    layout->addWidget(edit, 1);
    auto *btnClose = new QPushButton(tr("关闭"), &dlg);
    connect(btnClose, &QPushButton::clicked, &dlg, &QDialog::accept);
    layout->addWidget(btnClose, 0, Qt::AlignRight);
    dlg.exec();
}

void MainWindow::onActionAiSettingsTriggered()
{
    DlgAiSettings dlg(this);
    if (dlg.exec() == QDialog::Accepted) {
        // 配置变了：下次点【AI自动生成标签】时重新准备环境（云端模式不再检查 Ollama）
        ui->wFileBrowser->invalidateAiEnvironment();
        showTempStatus(tr("AI 打标设置已保存"));
    }
}

void MainWindow::onActionHelpTriggered()
{
    // 介绍页盖在主窗口上（父对象是本窗口），点【跳过】或走完 7 页后自动关闭。
    auto *wIntroduction = new IntroductionWidget(this);
    wIntroduction->show();
}

void MainWindow::onActionAuthorTriggered()
{
    DlgAuthor dlgAuthor(this);
    dlgAuthor.exec();
}

/** AI 打标环境自检：脚本 / Python / 依赖库 三项，逐项给结果。 */
void MainWindow::checkAIEnvironment()
{
    const QString sScript = Utility::aiScriptPath();
    QStringList qLLines;

    qLLines << (!sScript.isEmpty()
                    ? tr("① 脚本：已找到\n   %1").arg(sScript)
                    : tr("① 脚本：未找到\n   请把 extract_and_tag.py 放到程序目录（或源码目录）。"));

    QString sPython;
    QProcess proc;
    proc.start(QStringLiteral("python"),
               QStringList() << QStringLiteral("-c")
                             << QStringLiteral("import sys;print(sys.version.split()[0])"));
    if (proc.waitForFinished(5000) && proc.exitCode() == 0)
        sPython = QString::fromLocal8Bit(proc.readAllStandardOutput()).trimmed();

    if (sPython.isEmpty()) {
        proc.start(QStringLiteral("python3"),
                   QStringList() << QStringLiteral("-c") << QStringLiteral("import sys;print(sys.version.split()[0])"));
        if (proc.waitForFinished(5000) && proc.exitCode() == 0)
            sPython = QString::fromLocal8Bit(proc.readAllStandardOutput()).trimmed();
    }

    if (sPython.isEmpty()) {
        qLLines << tr("② Python：未找到可用的解释器（需要 python 或 python3 在 PATH 里）");
        qLLines << tr("③ 依赖库：无法检查（没有 Python）");
    } else {
        qLLines << tr("② Python：%1").arg(sPython);

        // 只检查脚本真正用到的库：requests 必需，pypdf 用于 PDF，python-docx 用于 Word；
        // 纯文本不需要任何库，图片走视觉模型也不需要 OCR 库。
        auto probeModule = [](const QString &sModule) -> bool {
            QProcess p;
            p.start(QStringLiteral("python"), QStringList() << QStringLiteral("-c")
                                                           << QStringLiteral("import %1").arg(sModule));
            return p.waitForFinished(20000) && p.exitCode() == 0;
        };
        const bool bRequests = probeModule(QStringLiteral("requests"));
        const bool bPypdf = probeModule(QStringLiteral("pypdf"));
        const bool bDocx = probeModule(QStringLiteral("docx"));
        qLLines << tr("③ 依赖库：%1\n   纯文本 / Markdown 不需要任何库；PDF 需要 pypdf，Word 需要 python-docx。"
                      "\n   安装命令：pip install requests pypdf python-docx")
                       .arg(tr("requests %1 · pypdf %2 · python-docx %3")
                                .arg(bRequests ? tr("已安装") : tr("缺失"))
                                .arg(bPypdf ? tr("已安装") : tr("缺失"))
                                .arg(bDocx ? tr("已安装") : tr("缺失")));
        const AiSettings ai = AiSettings::load();
        if (ai.isApi()) {
            const QString sMaskedKey = ai.apiKey.isEmpty() ? tr("未配置（本地 LM Studio 等可留空）")
                                                           : tr("已配置");
            qLLines << tr("④ 云端 API：%1\n   文本模型：%2\n   视觉模型：%3\n   API Key：%4\n   代理：%5")
                           .arg(ai.apiBase.isEmpty() ? tr("（未配置 Base URL）") : ai.apiBase,
                                ai.apiTextModel.isEmpty() ? tr("（未配置）") : ai.apiTextModel,
                                ai.apiImageModel.isEmpty() ? tr("（未配置，图片会跳过）") : ai.apiImageModel,
                                sMaskedKey,
                                ai.apiProxy.isEmpty() ? tr("（未设置，直连）") : ai.apiProxy);
            qLLines << tr("提示：云端模式不会安装 Ollama / 本地模型；文本只上传前 4000 字，"
                          "图片会先缩放到 1024 像素内再压缩上传。");
        } else {
            // Ollama 服务与模型：这是运行时真正依赖，缺了会在每个文件上反复失败
            QProcess ollama;
            ollama.start(QStringLiteral("ollama"), QStringList() << QStringLiteral("list"));
            const bool bOllamaOk = ollama.waitForFinished(6000) && ollama.exitCode() == 0;
            const QString sOllamaOut = QString::fromLocal8Bit(ollama.readAllStandardOutput());
            if (!bOllamaOk) {
                qLLines << tr("④ Ollama：未运行或未安装\n   首次执行 AI 打标会自动尝试运行 ollama serve；"
                              "需要先安装 Ollama，并执行：\n   ollama pull %1\n   ollama pull %2")
                               .arg(ai.ollamaTextModel, ai.ollamaImageModel);
            } else {
                const bool bTextModel = sOllamaOut.contains(ai.ollamaTextModel);
                const bool bImageModel = sOllamaOut.contains(ai.ollamaImageModel);
                qLLines << tr("④ Ollama：服务可用；文本模型 %1 %2，视觉模型 %3 %4")
                               .arg(ai.ollamaTextModel,
                                    bTextModel ? tr("已安装") : tr("未安装"),
                                    ai.ollamaImageModel,
                                    bImageModel ? tr("已安装") : tr("未安装"));
            }
            qLLines << tr("提示：点【AI自动生成标签】时，缺少的依赖 / Ollama / 模型会自动下载安装"
                          "（进度显示在底部状态栏，按 Esc 可随时停止）；标签会在当前文件列表中逐个更新；"
                          "不支持的扩展名（视频/压缩包等）会直接跳过。");
        }
    }

    QMessageBox::information(this, tr("AI 打标环境"), qLLines.join(QStringLiteral("\n\n")));
}

