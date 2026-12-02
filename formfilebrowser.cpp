#include "formfilebrowser.h"
#include "ui_formfilebrowser.h"

#include <QHBoxLayout>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QActionGroup>
#include <QMenu>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QDebug>
#include <QSettings>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>


#include "adsoperation.h"
#include "configoperation.h"
#include "tagexport.h"
#include "utility.h"

namespace {
// 左侧目录树收起后留下的窄条宽度（正好放下那个收起/展开按钮）

// 展开时目录树的最小宽度，避免被 splitter 压成一条缝
const int kNavExpandedMinWidth = 160;

/**
 * 目录树"收起/展开"按钮的图标：一个圆角矩形 + 左侧分栏线，
 * 与 DeepSeek Harness 左侧栏的折叠图标同款。
 * 直接画出来，不依赖外部图片资源；按 2 倍分辨率绘制，高分屏下也清晰。
 */
QIcon makePanelToggleIcon(const QColor &color, int nSize = 20)
{
    const int nScale = 2;
    QPixmap pixmap(nSize * nScale, nSize * nScale);
    pixmap.fill(Qt::transparent);
    pixmap.setDevicePixelRatio(nScale);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);
    // 注意：pixmap 已经设了 devicePixelRatio，QPainter 会自动按逻辑像素绘制，
    // 这里不能再 scale()，否则图形会被放大一倍后裁掉右下角。

    const qreal dMargin = 1.4;
    const QRectF rcPanel(dMargin + 0.7, dMargin + 1.2,
                         nSize - 2 * dMargin - 1.4, nSize - 2 * dMargin - 2.4);

    QPen pen(color);
    pen.setWidthF(1.5);
    pen.setJoinStyle(Qt::RoundJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(rcPanel, 2.4, 2.4);

    // 左侧分栏：比外框略粗一点，缩小后仍然能看出"侧边栏"的形状
    QPen penDivider(color);
    penDivider.setWidthF(2.0);
    painter.setPen(penDivider);
    const qreal xDivider = rcPanel.left() + rcPanel.width() * 0.34;
    painter.drawLine(QPointF(xDivider, rcPanel.top() + 0.5),
                     QPointF(xDivider, rcPanel.bottom() - 0.5));

    painter.end();
    return QIcon(pixmap);
}
}

FormFileBrowser::FormFileBrowser(QWidget *parent) :
    QWidget(parent),
    ui(new Ui::FormFileBrowser)
{
    ui->setupUi(this);

    setWindowStyleSheet();

    // 左侧【文件导航】面板：顶部加一个"收起/展开"按钮，可以像侧边栏一样隐藏起来
    initNavPanelToggle();

    m_sqlOperation = new SqliteOperation;
    m_threadSearch = nullptr;
    m_threadTraverseDirs = nullptr;
    m_threadAddLabelByAI = nullptr;
    m_thread = -1;  // 初始化为非法值，防止 onRecvStopSearch 提前触发时 switch 走入意外分支

    // 点击左侧【文件导航】中节点，将该节点下的文件夹及文件显示在右侧【文件列表】
    connect(ui->wFileNavigation, &FormFileNavigation::sendNavigationClicked, this, &FormFileBrowser::onTvNavigationClicked);

    // 点击左侧【文件导航】中节点时，无论右侧显示的是【查询结果】界面还是正在【查询过程】界面（触发停止查询操作），都统一跳转到【文件列表】界面
    connect(this, &FormFileBrowser::sendNavigationClicked, ui->pageFiles, &FormPageFiles::onTvNavigationClicked);

    connect(ui->pageFilteredFiles, &FormPageFilterdFiles::sendGotoFile, this, &FormFileBrowser::onGotoFilePath);
    // 查询结果页的“返回目录”按钮：切回文件列表页面
    connect(ui->pageFilteredFiles, &FormPageFilterdFiles::sendBackRequested, this, [this]() {
        showFilesWidget();
    });
    // 结果页的【重新扫描】：不用缓存，直接走磁盘
    connect(ui->pageFilteredFiles, &FormPageFilterdFiles::sendRescanRequested,
            this, &FormFileBrowser::onRescanFromDiskRequested);

    // 结果页里直接编辑/清除标签：转给文件页对应的实现（同一套确认与撤销）
    connect(ui->pageFilteredFiles, &FormPageFilterdFiles::sendEditTagsRequested,
            ui->pageFiles, &FormPageFiles::editTagsForPaths);
    connect(ui->pageFilteredFiles, &FormPageFilterdFiles::sendClearTagsRequested,
            ui->pageFiles, &FormPageFiles::clearTagsForPaths);
    // 结果页里重命名成功 → 同步缓存路径
    connect(ui->pageFilteredFiles, &FormPageFilterdFiles::sendRenameRequested,
            this, [this](const QString &sOldPath, const QString &sNewName) {
                const QString sNewPath = QFileInfo(sOldPath).absolutePath()
                                         + QLatin1Char('/') + sNewName;
                onFileRenamedInCache(sOldPath, sNewPath);
                emit sendStatusMessage(tr("已重命名：%1 → %2；缓存已同步").arg(sOldPath, sNewPath));
            });
    // 文件页里重命名成功 → 同步缓存路径
    connect(ui->pageFiles, &FormPageFiles::sendFileRenamed,
            this, &FormFileBrowser::onFileRenamedInCache);
    connect(this, &FormFileBrowser::sendGotoFile, ui->pageFiles, &FormPageFiles::recvGotoFile);

    connect(this, &FormFileBrowser::sendShowFilteredFiles, ui->pageFilteredFiles, &FormPageFilterdFiles::onShowFilteredFiles);
    connect(this, &FormFileBrowser::sendRefresh, ui->pageFiles, &FormPageFiles::onBtnRefreshClicked);
    connect(ui->pageProgressInfo, &FormPageProgressInfo::sendStop, this, &FormFileBrowser::onRecvStopSearch);
    // AI 打标不切到进度页，进度文字转发给主窗口状态栏常驻显示。
    connect(ui->pageProgressInfo, &FormPageProgressInfo::sendAiStatusMessage,
            this, &FormFileBrowser::sendAiStatusMessage);
    // 遍历被中断后停在进度页显示总结，点【← 返回目录】才回文件列表
    connect(ui->pageProgressInfo, &FormPageProgressInfo::sendBackRequested, this, [this]() {
        showFilesWidget();
        ui->pageProgressInfo->clear();
    });

    // 目录进度树里"停止/跳过"某一行的动作：只连一次。
    // 以前是在每次搜索/遍历开始时连，连着跑几轮就会挂上好几份同样的处理器。
    connect(ui->pageProgressInfo, &FormPageProgressInfo::sendStopDir, this,
            [](const QString &sPath) { TraverseDirectory::requestStopPath(sPath); });
    connect(ui->pageProgressInfo, &FormPageProgressInfo::sendSkipDir, this,
            [](const QString &sPath) { TraverseDirectory::requestSkipPath(sPath); });

    connect(ui->pageFiles, &FormPageFiles::sendLabels, this, &FormFileBrowser::onRecvLabels);
    // 已经写盘后的通知：只同步搜索缓存和标签库，不能再触发 onRecvLabels 的写盘/清缓存链路
    connect(ui->pageFiles, &FormPageFiles::sendLabelsSynced,
            this, &FormFileBrowser::onLabelsSynced);

    // 标签一变，结果页的芯片和"是否还匹配条件"就地刷新（不必等重新搜索）
    connect(ui->pageFiles, &FormPageFiles::sendTagsChanged,
            ui->pageFilteredFiles, &FormPageFilterdFiles::onFileTagsChanged);

    // 进入目录后立即把该目录的标签送到【当前目录标签】面板（不再依赖先执行“遍历文件”）。
    connect(ui->pageFiles, &FormPageFiles::sendDirLabels, this,
            [this](const QString &sDir, const QSet<QString> &setLabels) {
                emit sendClearDirLabels();
                if (sDir.isEmpty())
                    return;
                QMap<QString, QSet<QString>> mapDirAndLabels;
                mapDirAndLabels.insert(sDir, setLabels);
                emit sendDirAndLabels(mapDirAndLabels);
            });
    // 页面内的提示（如目录文件过多只统计了前 N 个）转发到主窗口状态栏
    connect(ui->pageFiles, &FormPageFiles::sendHintMessage, this, &FormFileBrowser::sendStatusMessage);
    // 标签写盘后让相关目录的搜索缓存失效，避免按旧标签命中/漏掉新标签
    connect(ui->pageFiles, &FormPageFiles::sendTagsChanged, this,
            [this](const QStringList &qLFilePaths) {
                if (m_sqlOperation == nullptr)
                    return;
                // 缓存按"遍历根"存，文件可能在根的子孙目录里，
                // 必须按文件反查所有包含它的根目录，不能只删 absolutePath()。
                for (const QString &sFilePath : qLFilePaths)
                    m_sqlOperation->refreshCachedFile(sFilePath);
            });

    // 页面里要改标签之前先广播，这里记住改动前的标签用于撤销
    connect(ui->pageFiles, &FormPageFiles::sendBeforeTagsChanged,
            this, &FormFileBrowser::onBeforeTagsChanged);
}

FormFileBrowser::~FormFileBrowser()
{
    // 退出前先停掉并等待后台线程：QThread 运行中被销毁会触发 Qt 警告/崩溃，
    // 线程还可能继续回调已销毁的 UI 或写 ADS。
    // 先对所有线程发停止信号，让它们并行退出，再逐个等待，避免串行等待累计超时。
    QThread *search = m_threadSearch;
    QThread *traverse = m_threadTraverseDirs;
    QThread *aI = m_threadAddLabelByAI;
    QThread *aiPrepare = m_threadAiPrepare;

    if (m_threadSearch != nullptr)
        m_threadSearch->stopThread();
    if (m_threadTraverseDirs != nullptr)
        m_threadTraverseDirs->stopThread();
    if (m_threadAddLabelByAI != nullptr)
        m_threadAddLabelByAI->stopThread();
    if (m_threadAiPrepare != nullptr)
        m_threadAiPrepare->requestStop();

    auto waitThread = [](QThread *thread, const QString &sName) {
        if (thread == nullptr)
            return;
        if (!thread->wait(2000)) {
            qWarning() << sName << "未能在 2 秒内退出，退出时将其分离";
            thread->setParent(nullptr);
        }
    };
    waitThread(search, QStringLiteral("搜索线程"));
    waitThread(traverse, QStringLiteral("遍历线程"));
    waitThread(aI, QStringLiteral("AI 线程"));
    waitThread(aiPrepare, QStringLiteral("AI 依赖安装线程"));

    // m_sqlOperation 在构造函数中 new 在堆上，从未释放，导致内存泄漏。
    delete m_sqlOperation;
    delete ui;
}

/**
 * 左侧【文件导航】面板的收起/展开按钮。
 *
 * 做法：把原本直接放在 QSplitter 里的 wFileNavigation 包进一个容器 m_navPanel，
 * 容器顶部放一个"◀/▶"按钮；收起时隐藏目录树、把容器限宽成 kNavRailWidth 的窄条，
 * 按钮仍留在窄条上，点一下即可展开（和 DeepSeek Harness 左侧栏的折叠按钮一个意思）。
 */
void FormFileBrowser::initNavPanelToggle()
{
    m_navPanel = new QWidget(this);
    m_navPanel->setObjectName(QStringLiteral("navPanel"));
    auto *layout = new QVBoxLayout(m_navPanel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // 按钮不再放在面板顶部：主窗口会把它搬到菜单栏左侧（贴在最上面），
    // 这里只创建按钮和连接，父对象先给 this，随后被 setCornerWidget 重新挂到菜单栏。
    m_btnToggleNav = new QToolButton(this);
    m_btnToggleNav->setObjectName(QStringLiteral("btnToggleNav"));
    m_btnToggleNav->setAutoRaise(true);
    m_btnToggleNav->setFixedSize(30, 30);
    m_btnToggleNav->setIconSize(QSize(20, 20));
    m_btnToggleNav->setIcon(makePanelToggleIcon(QColor(0x33, 0x33, 0x33)));
    m_btnToggleNav->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_btnToggleNav->setCursor(Qt::PointingHandCursor);
    m_btnToggleNav->setFocusPolicy(Qt::NoFocus);
    m_btnToggleNav->setStyleSheet(QStringLiteral(
        "QToolButton{border:1px solid transparent;border-radius:4px;padding:0;}"
        "QToolButton:hover{background:#e3e3e3;border-color:#d0d0d0;}"));

    // 先占住 splitter 的第 0 个位置，再把原来的目录树搬进容器
    ui->splitter->insertWidget(0, m_navPanel);
    m_navPanel->setMinimumWidth(kNavExpandedMinWidth);
    layout->addWidget(ui->wFileNavigation, 1);

    // 记住目录树原本的宽度，收起/展开时按它恢复
    m_navExpandedWidth = qBound(kNavExpandedMinWidth, ui->wFileNavigation->sizeHint().width(), 320);

    connect(m_btnToggleNav, &QToolButton::clicked, this, [this]() {
        setNavPanelVisible(!m_navPanelVisible);
    });

    // 首帧布局完成后再设置一次宽度：此时 splitter 才有真实宽度，否则会被压缩成一条缝
    QTimer::singleShot(0, this, [this]() {
        if (!m_navPanelVisible || m_navPanel == nullptr)
            return;
        const int nTotal = ui->splitter->width();
        if (nTotal < 300)
            return;
        const int nNav = qBound(kNavExpandedMinWidth, m_navExpandedWidth, qMax(kNavExpandedMinWidth, nTotal / 2));
        ui->splitter->setSizes(QList<int>() << nNav << (nTotal - nNav));
    });

    // 恢复上次的状态（默认展开）
    QSettings settings(Utility::settingsFilePath(), QSettings::IniFormat);
    const bool bVisible = settings.value(QStringLiteral("view/navPanelVisible"), true).toBool();
    setNavPanelVisible(bVisible, false);
}

void FormFileBrowser::setNavPanelVisible(bool bVisible, bool bSave)
{
    if (m_navPanel == nullptr || m_btnToggleNav == nullptr)
        return;

    // 收起前记住当前宽度，展开时按它恢复
    if (!bVisible && m_navPanelVisible && m_navPanel->width() > 60)
        m_navExpandedWidth = m_navPanel->width();

    m_navPanelVisible = bVisible;
    ui->wFileNavigation->setVisible(bVisible);

    if (bVisible) {
        m_navPanel->setVisible(true);
        m_navPanel->setMinimumWidth(kNavExpandedMinWidth);
        m_navPanel->setMaximumWidth(QWIDGETSIZE_MAX);
        m_btnToggleNav->setToolTip(tr("隐藏目录树"));

        // 用户手动展开时才按记忆宽度恢复；启动时保持 splitter 原有的比例
        if (bSave) {
            const int nTotal = ui->splitter->width();
            if (nTotal > 200) {
                const int nNav = qBound(kNavExpandedMinWidth, m_navExpandedWidth,
                                        qMax(kNavExpandedMinWidth, nTotal / 2));
                ui->splitter->setSizes(QList<int>() << nNav << (nTotal - nNav));
            }
        }
    } else {
        // 按钮已经移到菜单栏，这里直接把整块导航隐藏（不再留空窄条）
        m_navPanel->setVisible(false);
        m_btnToggleNav->setToolTip(tr("显示目录树"));
    }

    if (bSave)
        saveNavPanelVisible(bVisible);
}

void FormFileBrowser::saveNavPanelVisible(bool bVisible) const
{
    QSettings settings(Utility::settingsFilePath(), QSettings::IniFormat);
    settings.setValue(QStringLiteral("view/navPanelVisible"), bVisible);
}

void FormFileBrowser::setWindowStyleSheet()
{
    QList<int> sizes;
    // 在保持比例的情况下，绝对值要尽量大
    sizes << 10000 << 40000;
    ui->splitter->setSizes(sizes);

    // 设置初始窗口大小
    resize(1500,800);

    // 初始显示文件列表
    ui->stackedWidget->setCurrentWidget(ui->pageFiles);
}

void FormFileBrowser::setActions(QAction *aAddLabelByAI, QAction *aAddLabel, QAction *aDelLabel, QAction *aSearch, QAction *aTraverse)
{
    m_aiTagAction = aAddLabelByAI;
    m_addLabelAction = aAddLabel;
    m_clearTagsAction = aDelLabel;
    m_searchAction = aSearch;
    m_traverseAction = aTraverse;

    connect(m_aiTagAction, &QAction::triggered, this, &FormFileBrowser::onActionAddLabelByAITriggered);
    connect(m_addLabelAction, &QAction::triggered, this, &FormFileBrowser::onActionAddLabelsTriggered);
    connect(m_searchAction, &QAction::triggered, this, &FormFileBrowser::onActionSearchFilesbyLabelsTriggered);
    connect(m_traverseAction, &QAction::triggered, this, &FormFileBrowser::onActionTraverseSelDirsTriggered);

    ui->pageFiles->setAction(aDelLabel);

    // 搜索按钮右侧的小箭头菜单（先建好再交给页面，页面建命令条时用它做分裂按钮）
    initSearchButtonMenu();
    ui->pageFiles->setSearchButtonMenu(aSearch, m_searchMenu);

    // 方案A：把"作用于文件列表"的命令做成页面顶部的命令条（主窗口不再有全局工具栏）。
    // nullptr 表示分隔符。
    ui->pageFiles->setCommandActions(QList<QAction *>()
                                     << aAddLabelByAI << nullptr
                                     << aAddLabel << aDelLabel << nullptr
                                     << aSearch << aTraverse);
}

QStringList FormFileBrowser::getSelFilePath()
{
    return ui->pageFiles->getSelFilePath();
}

QStringList FormFileBrowser::getSelDirs(bool bFallbackToCurrent)
{
    return ui->pageFiles->getSelDirs(bFallbackToCurrent);
}

void FormFileBrowser::restoreLastDir()
{
    ui->pageFiles->restoreLastDir();
}


void FormFileBrowser::showProcessPage(RUNNINGTHREAD rt)
{
    ui->stackedWidget->setCurrentWidget(ui->pageProgressInfo);
    m_thread = rt;
}

void FormFileBrowser::showFilesWidget()
{
    ui->stackedWidget->setCurrentWidget(ui->pageFiles);
}

void FormFileBrowser::showFilteredFile(QStringList qLFilteredFiles, bool bCompleted)
{
    // 将命中缓存的部分与磁盘查找得到的部分合并，避免部分目录命中缓存时被整体丢弃。
    if (!m_cachedFilePaths.isEmpty())
    {
        qLFilteredFiles = m_cachedFilePaths + qLFilteredFiles;
        m_cachedFilePaths.clear();
    }
    setActionState(SEARCH_FINISH);
    ui->stackedWidget->setCurrentWidget(ui->pageFilteredFiles);
    ui->pageFilteredFiles->setSearchInterrupted(!bCompleted); // 被停止过 → 结果页要写明"不完整"
    ui->pageFilteredFiles->setSearchSource(m_searchSource);   // 结果来源
    emit sendShowFilteredFiles(qLFilteredFiles);
    ui->pageProgressInfo->clear();

    // 查找结束：把"正在查找…"那条清掉（结果页顶部已经有"搜索结果 N 项（来源…）"，
    // 不再往状态栏写一遍条数，避免和结果页重复）。
    emit sendStatusMessage(QString());
    qInfo() << "搜索完成: results=" << qLFilteredFiles.size() << "completed=" << bCompleted;
}

void FormFileBrowser::onFileRenamedInCache(const QString &sOldPath, const QString &sNewPath)
{
    if (m_sqlOperation == nullptr || sOldPath.isEmpty() || sNewPath.isEmpty())
        return;
    m_sqlOperation->renameCachedFile(sOldPath, sNewPath);
}

void FormFileBrowser::onGotoFilePath(const QString &sFilePath)
{
    ui->stackedWidget->setCurrentWidget(ui->pageFiles);
    emit sendGotoFile(sFilePath);
}

void FormFileBrowser::onTvNavigationClicked(const QModelIndex &index)
{
    if (ui->stackedWidget->currentWidget() == ui->pageProgressInfo)
    {
        emit sendStop();
        return;
    }

    emit sendNavigationClicked(index);

    ui->stackedWidget->setCurrentWidget(ui->pageFiles);
}


/**
 * 使用标签名作为ads文件名，创建一系列文件，形如
 * filepath1:label1
 * filepath1:label2
 * filepath2:label3
 * 说明：标签流里目前只存顺序号；以后想给标签加简介之类的元数据，可以写在这里。
*/

/**
 * 根据给定的标签查找具有这些标签的文件。
 * 根据配置信息，选择从缓存数据库中查找还是直接从磁盘查找。
 * 从缓存数据库中查找速度会很快，适用于上次标记完文件后，文件夹中文件未发生变动的情况。
 * 如果上次标记完以后移动或删除文件，则可能查找不准确。
 * 选中多个文件夹时，有可能有些文件夹在缓存数据库中没有信息，这些文件夹直接从磁盘查找
*/

