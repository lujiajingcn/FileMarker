/****************************************************************************
**
** 【文件列表】
**
** 用来显示文件列表，包括详情显示和缩略图显示
**
****************************************************************************/

#ifndef FORMPAGEFILES_H
#define FORMPAGEFILES_H

#include <QWidget>
#include <QTreeView>
#include <QListView>
#include <QFileSystemModel>
#include <QStack>
#include <QAction>
#include <QToolBar>
#include <QStandardItemModel>
#include <QEvent>
#include <QElapsedTimer>
#include <QSet>

#include "myqfilesystemmodel.h"
#include "sqliteoperation.h"

class EditableDelegate;
class ThumbnailIconProvider;
class PathBreadcrumb;
class QTimer;
class QMenu;
class QToolButton;
class TagChipDelegate;

namespace Ui {
class FormPageFiles;
}

enum FILEPAGE
{
    DETAIL,
    THUMBNAIL
};

class FormPageFiles : public QWidget
{
    Q_OBJECT

public:
    explicit FormPageFiles(QWidget *parent = nullptr);
    ~FormPageFiles();

    // 初始化详情显示的文件列表
    void initDetailFileList();

    // 初始化缩略图显示的文件列表
    void initThumbnailFileList();

    void curDirChanged(const QString &sCurDir);

    QStringList getSelFilePath();

    /** 取选中的目录；bFallbackToCurrent=true 时没有选中目录会回退到当前目录 */
    QStringList getSelDirs(bool bFallbackToCurrent = true);

    /**
     * 过滤掉目录。
     * 文件夹没有"标签"这个概念：写上去的 ADS 在界面上改不掉、搜索也扫不到，
     * 所以所有"打标签"的入口都要先过这一层。
     */
    static QStringList filesOnly(const QStringList &qLPaths);

    void updateToolButtons();

    void setAction(QAction *actionDeleteLabels);

    QString getCurDir();

    // 启动时恢复上次访问的目录（FormFileBrowser/MainWindow 在窗口显示后调用）
    void restoreLastDir();

signals:

    void sendLabels(const QString &sFilePath, const QString &sLabels);

    /**
     * 标签已由本页写盘后的"通知"信号（区别于 sendLabels 的"写盘请求"语义）。
     * 只让外层刷新搜索缓存 / 标签库面板；绝不能走 onRecvLabels 再写一次盘并触发
     * sendRefresh → clearTagCache()，那会把整个目录的标签缓存清空，
     * 缩略图里所有 chip 一起消失（直到鼠标移动触发重绘才回来）。
     */
    void sendLabelsSynced(const QString &sFilePath, const QString &sLabels);

    // 当前目录直接子文件里出现的标签集合（进入目录/刷新后立即发送，供【当前目录标签】面板显示）
    void sendDirLabels(const QString &sDir, const QSet<QString> &labels);

    // 需要显示在状态栏的提示（例如目录文件过多、只统计了前 N 个）
    void sendHintMessage(const QString &sMsg);

    // 标签写盘成功后通知外层让搜索缓存失效
    void sendTagsChanged(const QStringList &qLFilePaths);

    // 写标签之前广播一次，供外层记住"改之前的标签"用于撤销
    void sendBeforeTagsChanged(const QStringList &qLFilePaths);

    // 文件被重命名：外层要用它同步搜索缓存里的路径
    void sendFileRenamed(const QString &sOldPath, const QString &sNewPath);

public:
    /** 清除指定文件的全部标签（带确认，可撤销）。结果页的「清除标签」也走这里 */
    void clearTagsForPaths(const QStringList &qLFilePaths);

    /** 编辑指定文件的标签（弹增删式对话框）。结果页的「编辑标签…」也走这里 */
    void editTagsForPaths(const QStringList &qLFilePaths);

    // 刷新当前目录：既响应【刷新】按钮，也作为 FormFileBrowser::sendRefresh 信号的接收者
    void onBtnRefreshClicked();

    /** AI 打标过程中单文件标签写盘后就地刷新这一行（不清整目录缓存、不重扫标签面板） */
    void refreshAiTaggedFile(const QString &sFilePath);

    /**
     * 方案A：把"作用于文件列表"的命令放成本页面的命令条（地址栏上方）。
     * 传 nullptr 表示插入一个分隔符；这些 QAction 仍归主窗口所有（可同时挂在菜单里）。
     */
    void setCommandActions(const QList<QAction *> &actions);

    /** 给"搜索"命令指定一个下拉菜单：命令条上会把它做成"主点击搜索 + 小箭头出菜单"的分裂按钮 */
    void setSearchButtonMenu(QAction *searchAction, QMenu *contextMenu);

    /** 弹出搜索按钮右侧的条件菜单（F3 / Ctrl+Shift+F） */
    void popupSearchMenu();

protected:
    // 双击文件夹则进入该文件夹，双击文件则打开该文件。
    void onDoubleClicked(const QModelIndex &index);

    // 每次当前目录变化时，详情显示的窗口和列表显示的窗口都要重新设置跟索引
    void bothSetRootIndex(const QModelIndex &index);

    void onCustomContextMenuRequested(const QPoint &pos);

    // 视图事件拦截：缩略图悬停高亮清除；两个视图都接收"从标签库拖过来的标签"
    bool eventFilter(QObject *watched, QEvent *event) override;

public slots:

    void recvGotoFile(const QString &sFilePath);

    /** 由 FormLabels 转发：用户把文件拖到了某个标签上 */
    void onFilesDroppedOnLabel(const QStringList &qLFiles, const QStringList &qLLabels);

    void onTvNavigationClicked(const QModelIndex &index);

private:
    // 以下处理函数全部在构造函数中显式 connect，
    // 不再使用 on_<对象名>_<信号名> 的自动连接（connectSlotsByName）。
    void onTvFilesCustomContextMenuRequested(const QPoint &pos);

    // 右键菜单里的两个子菜单：构建菜单项的动作在 formpagefilesmenu.cpp
    void addFileActions(QMenu *menu, const QString &targetFile, const QString &firstFile,
                        const QModelIndex &clickedIndex, bool bTargetIsDir);
    void fillViewMenu(QMenu *menu);
    void fillSortMenu(QMenu *menu);

    void onBackButtonClicked();
    // 后退/前进按钮的历史下拉
    void rebuildHistoryMenu(QMenu *menu, bool back);
    void jumpInHistory(bool back, int targetIndex);

    void onForwardButtonClicked();

    void onToParentButtonClicked();

    void onDeleteLabels();

    void onTbDetailClicked();

    void onTbThumbnailClicked();

    void onTvFilesDoubleClicked(const QModelIndex &index);

    void onListViewCustomContextMenuRequested(const QPoint &pos);

    void onRecvLabels(const QString &sFilePath, const QString &sLabels);

    void recvDblClick(const QModelIndex &index);

    // 双击标签区域 / 双击标签列时弹出"增删式"标签对话框。
    void onEditTag(const QModelIndex &index);

    // 点了标签 chip 上的 ✕：把该标签从文件上移除（可撤销）
    void onRemoveTagFromRow(const QModelIndex &index, const QString &sTag);

    // 重命名入口：两个视图都不再就地改名，统一走右键【重命名…】或 F2。
    void renameFile(const QModelIndex &index);

    // 切换缩略图尺寸档位（小/中/大）
    void setThumbnailSize(int iconSize);

    // 地址栏（lookInCombo）输入路径后回车/选择历史项时导航
    void onLookInComboReturnPressed();

    // 统一的路径导航入口：校验目录存在后刷新两个视图并记录历史
    void navigateToDir(const QString &sPath);

    // 把地址栏文本恢复成当前目录（输入非法或导航失败时使用）
    void refreshAddressBar();

    // 记录到地址栏下拉历史（最近 10 个，去重，持久化到 settings）
    void rememberPath(const QString &sPath);

    // 地址栏下拉历史：从 settings 读取 / 写回（最多 10 条）
    void loadRecentDirs();
    void saveRecentDirs() const;

    // 扫描指定目录的直接子文件，读出它们的标签并发送给【当前目录标签】面板。
    // 分片执行（每片约 15ms），避免一次性枚举上千个文件的 ADS 卡住界面。
    void scanDirLabels(const QString &sDir, bool bForce = false);
    void continueDirLabelScan();

    // 导航到新目录后清空并重新扫描【当前目录标签】面板（后退/前进/上移复用）
    void updateDirLabelsPanel(const QString &sDir);
    /** 统一导航按钮外观（紧凑、无边框、悬停高亮） */
    void applyNavButtonStyle();

    // 缩略图列表的悬停项变化
    void onThumbnailHoverChanged(const QModelIndex &index);

    /** 把从标签库拖过来的标签写到目标文件上（dropIndex 无效时作用于选中的文件） */
    void applyDroppedLabels(const QStringList &qLLabels, const QModelIndex &dropIndex);
    void applyLabelsToFiles(const QStringList &qLLabels, const QStringList &qLFiles);
    /** 自己起 QDrag 把选中的文件拖出去（拖到标签上 = 打标签）。
     *  不用视图内建拖拽：多选时 QTreeView 会把选择收窄成按下那一行，只能拖走一个文件。 */
    void startFilesDrag();
    void restoreFileSelection(const QStringList &qLFiles);
    QStringList  m_pendingDragFiles;     // 按下时记住的文件选择
    QPoint       m_ptDragStart;
    bool         m_mayStartDrag = false;

    /**
     * 标签写盘之后刷新界面。只让这几个文件的标签缓存失效，
     * 不再像以前那样把整个模型的缓存清空（大目录里每打一个标签就全量重读 ADS）。
     */
    void refreshAfterTagChange(const QStringList &qLFilePaths);

    // 应用排序（列：0 名称 / 1 大小 / 2 类型 / 3 修改日期）
    void applySort(int column, Qt::SortOrder order);

    // 当前可见视图中的当前项（缩略图模式取 listView，否则取 tvFiles）
    QModelIndex currentIndexInActiveView() const;

private:

    QTreeView               *m_filesTree;             // 详情显示文件列表，由于QListView不能显示表头，故用QTreeView实现列表功能。
    QListView               *m_filesList;            // 缩略图显示文件列表
    MyQFileSystemModel      *m_modelFiles;
    EditableDelegate        *m_delegate;            // 缩略图模式的自绘代理
    ThumbnailIconProvider   *m_iconProvider;        // 缩略图生成器
    QTimer                 *m_thumbRepaintTimer = nullptr;   // 缩略图陆续就绪时合并重绘
    QAction                 *m_actionDeleteLabels;
    QStack<QString>         m_skBackward;           // 访问过的路径，用于后退功能
    QStack<QString>         m_skForward;            // 访问过的路径，用于前进功能
    QString                 m_curDir;             // 当前正在访问的路径
    PathBreadcrumb         *m_breadcrumb;        // 资源管理器风格的路径面包屑
    QStringList             m_recentDirs;        // 地址栏下拉历史（最多 10 条，最近的在前）
    int                     m_iconSize;            // 当前缩略图边长（逻辑像素）
    int                     m_sortColumn;          // 当前排序列
    Qt::SortOrder           m_sortOrder;            // 当前排序方向
    bool                    m_headerRestored = false;  // 是否已恢复过上次的列宽（恢复后不再套用默认列宽）

    // 【当前目录标签】分片扫描状态
    QTimer                 *m_scanTimer;
    QString                 m_scanDir;
    QModelIndex             m_scanRootIndex;
    int                     m_scanRow;
    int                     m_scanTotal;
    QElapsedTimer           m_scanElapsed;   // 扫描耗时（只用于日志）
    QSet<QString>           m_setScanLabels;
    QString                 m_scanCompletedDir;    // 已完整扫描过的目录（避免 directoryLoaded 重复扫）

    // 方案A：页面顶部的命令条（承载 AI/添加/清空/查找/遍历/查找条件）
    QToolBar               *m_commandBar = nullptr;
    QWidget                *m_commandRow = nullptr;   // 命令条 + 右侧视图切换按钮所在的行
    TagChipDelegate        *m_tagChipDelegate = nullptr;  // 标签列的 chip 代理（带 ✕ 删除）
    QAction                *m_actionRename = nullptr;    // F2 重命名（作用于当前视图的选中项）
    QAction                *m_actionSelectAll = nullptr; // Ctrl+A 全选当前目录的文件
    QAction                *m_actionOpen = nullptr;      // Enter 打开/进入选中项
    QAction                *m_actionClearTags = nullptr; // Delete 清空选中文件的标签
    QAction                *m_actionSearchMenu = nullptr; // F3 / Ctrl+Shift+F 弹出查找条件菜单
    QAction                *m_searchAction = nullptr;  // 命令条上要做成分裂按钮的"搜索"动作
    QMenu                  *m_searchMenu = nullptr;    // 它的下拉菜单（由 FormFileBrowser 提供）
    QToolButton            *m_searchButton = nullptr;  // 命令条上那个分裂按钮本身（用于定位菜单）

private:
    Ui::FormPageFiles *ui;
};

#endif // FORMPAGEFILES_H
