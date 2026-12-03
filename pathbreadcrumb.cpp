#include "pathbreadcrumb.h"

#include "common.h"
#include "formpagefilesutil.h"
#include "toolicons.h"

#include <QMouseEvent>
#include <QContextMenuEvent>
#include <QKeyEvent>
#include <QCompleter>
#include <QDir>
#include <QFileInfo>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QMenu>
#include <QResizeEvent>
#include <QStringListModel>
#include <QToolButton>
#include <QListView>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

// 单个路径段最宽多少像素，超过就省略中间部分
const int kMaxSegmentWidth = 190;

QString makeStyleSheet()
{
    // 整条地址栏自带白底 + 圆角描边，和灰色工具条背景区分开（资源管理器就是这样）；
    // 里面的按钮保持透明，悬停/按下时各自变灰。
    return QStringLiteral(
        "QWidget#pathBreadcrumb { background: #ffffff; border: 1px solid #d8d8d8;"
        "                        border-radius: 4px; }"
        "QToolButton { border: 1px solid transparent; background: transparent;"
        "              padding: 1px 4px; color: #1a1a1a; }"
        "QToolButton:hover { background: #ececec; border: 1px solid #dcdcdc;"
        "                   border-radius: 3px; }"
        "QToolButton:pressed { background: #dedede; border: 1px solid #c8c8c8;"
        "                     border-radius: 3px; }"
        "QToolButton#bcSeparator { color: #8a8a8a; padding: 2px 0px; min-width: 10px; }"
        "QToolButton#bcSeparator:hover { background: transparent; }"
        // 输入模式由外层白底负责边框，这里的输入框不要再画一层
        "QLineEdit { border: none; background: transparent; padding: 0px 4px; }"
        // 历史下拉：宽度与地址栏一致，item 高度接近资源管理器，选中行浅蓝高亮
        "QListView#bcRecentPopup { border: 1px solid #d8d8d8; background: #ffffff;"
        "  padding: 2px 0px; }"
        "QListView#bcRecentPopup::item { padding: 5px 6px; color: #1a1a1a; }"
        "QListView#bcRecentPopup::item:selected { background: #cce4ff; color: #1a1a1a; }");
}

}   // namespace

PathBreadcrumb::PathBreadcrumb(QWidget *parent)
    : QWidget(parent),
      m_layout(new QHBoxLayout(this)),
      m_edit(new QLineEdit(this)),
      m_completer(new QCompleter(this)),
      m_completerModel(new QStringListModel(this)),
      m_overflowButton(nullptr),
      m_editing(false),
      m_minHeightBackup(0)
{
    setObjectName(QStringLiteral("pathBreadcrumb"));
    m_layout->setContentsMargins(4, 2, 4, 2);
    m_layout->setSpacing(0);
    // 让面包屑能随窗口收缩：内容超宽时由 relayoutSegments() 折叠中段
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setMinimumWidth(200);

    m_edit->setVisible(false);
    m_edit->installEventFilter(this);
    connect(m_edit, &QLineEdit::returnPressed, this, [this]() { leaveEditMode(true); });

    // 历史目录下拉：绑定到输入框，输入即过滤；点选某项直接导航到该目录。
    // 用 QCompleter 而不是模态 QMenu，才能在"编辑路径的同时"看到历史列表（Windows 同款）。
    m_completer->setModel(m_completerModel);
    m_completer->setCaseSensitivity(Qt::CaseInsensitive);
    m_completer->setFilterMode(Qt::MatchContains);
    m_completer->setCompletionMode(QCompleter::UnfilteredPopupCompletion);
    m_edit->setCompleter(m_completer);
    if (auto *popup = qobject_cast<QListView *>(m_completer->popup())) {
        popup->setObjectName(QStringLiteral("bcRecentPopup"));
        // 下拉宽度与地址栏一致（资源管理器就是这么宽），不必贴着文字
        popup->setMinimumWidth(minimumWidth());
    }
    connect(m_completer,
            qOverload<const QString &>(&QCompleter::activated),
            this, [this](const QString &sPath) {
                // 从下拉选中：先收起输入框恢复面包屑，再让外层导航（避免双重提交）
                leaveEditMode(false);
                emit editCommitted(sPath);
            });

    setAttribute(Qt::WA_StyledBackground, true);   // 自定义 QWidget 要显式打开才会画样式表背景
    setStyleSheet(makeStyleSheet());
    setContextMenuPolicy(Qt::DefaultContextMenu);
    setCursor(Qt::ArrowCursor);
    setToolTip(tr("点击地址栏可直接输入路径并查看最近访问过的目录"));
}

QString PathBreadcrumb::elided(const QString &text, int maxWidth, const QFont &font)
{
    const QFontMetrics metrics(font);
    if (metrics.horizontalAdvance(text) <= maxWidth)
        return text;
    return metrics.elidedText(text, Qt::ElideMiddle, maxWidth);
}

QString PathBreadcrumb::driveDisplayName(const QString &rootPath)
{
    // 盘符显示成"卷标 (E:)"，没有卷标就叫"本地磁盘 (E:)"，和资源管理器一致
    const QString sRoot = QDir::toNativeSeparators(rootPath).left(2);   // 只显示 "E:"，不带反斜杠
#ifdef Q_OS_WIN
    const std::wstring wRoot = QDir::toNativeSeparators(rootPath).toStdWString();
    wchar_t volumeName[MAX_PATH + 1] = {0};
    if (::GetVolumeInformationW(wRoot.c_str(), volumeName, MAX_PATH, nullptr, nullptr,
                                nullptr, nullptr, 0)) {
        const QString sVolume = QString::fromWCharArray(volumeName).trimmed();
        if (!sVolume.isEmpty())
            return QStringLiteral("%1 (%2)").arg(sVolume, sRoot);
    }
#else
    Q_UNUSED(sRoot);
#endif
    return QStringLiteral("%1 (%2)").arg(tr("本地磁盘"), sRoot);
}

void PathBreadcrumb::setPath(const QString &path)
{
    const QString sClean = path.isEmpty() ? QString() : QDir::cleanPath(path);
    if (sClean == m_path && !m_segmentButtons.isEmpty())
        return;
    m_path = sClean;
    if (m_editing)
        m_edit->setText(m_path);
    rebuild();
}

void PathBreadcrumb::rebuild()
{
    // 清空整个布局：段、分隔符、以及 addStretch() 插入的弹簧都要拿走。
    // 只 deleteLater 按钮是不够的 —— 弹簧会一直累积，第二次 rebuild 之后
    // 弹簧就夹在段与段之间了，路径会被推到中间去。
    while (QLayoutItem *item = m_layout->takeAt(0)) {
        if (QWidget *widget = item->widget())
            widget->deleteLater();
        delete item;
    }
    m_segmentButtons.clear();
    m_separators.clear();
    m_overflowButton = nullptr;

    // 组装新的段：我的电脑 › 盘符 › 目录1 › 目录2 ...
    struct Segment
    {
        QString title;
        QString path;
    };
    QList<Segment> segments;

    const bool bMyComputer = m_path.isEmpty()
                             || m_path.compare(FmPageUtil::myComputerName(), Qt::CaseInsensitive) == 0;
    segments.append({tr("我的电脑"), QString()});

    if (!bMyComputer) {
        // 盘符/根路径作为第二段
        QFileInfo info(m_path);
        const QString sRootPath = QDir::toNativeSeparators(info.absolutePath()).left(2) + QLatin1Char('/');
        QString sRootTitle;
        if (m_path.size() >= 2 && m_path.at(1) == QLatin1Char(':')) {
            sRootTitle = driveDisplayName(m_path.left(2) + QLatin1Char('\\'));
            segments.append({sRootTitle, m_path.left(2) + QLatin1Char('/')});
        } else {
            segments.append({QStringLiteral("/"), QStringLiteral("/")});
        }

        // 逐级追加：只追加到当前路径为止
        const QString sNative = QDir::toNativeSeparators(m_path);
        const int nSkip = segments.last().path.size();            // 已包含的根路径长度
        const QStringList qLParts = sNative.mid(nSkip).split(QLatin1Char('\\'), Qt::SkipEmptyParts);
        QString sAccum = segments.last().path;
        for (const QString &sPart : qLParts) {
            if (!sAccum.endsWith(QLatin1Char('/')))
                sAccum += QLatin1Char('/');
            sAccum += sPart;
            segments.append({sPart, sAccum});
        }
    }

    int index = 0;
    for (const Segment &segment : segments) {
        if (index > 0) {
            auto *separator = new QToolButton(this);
            separator->setObjectName(QStringLiteral("bcSeparator"));
            separator->setText(QStringLiteral("›"));
            separator->setEnabled(false);   // 只当分隔符，不响应点击
            separator->setFocusPolicy(Qt::NoFocus);
            separator->setAutoRaise(true);
            m_layout->addWidget(separator);
            m_separators.append(separator);
        }

        auto *button = new QToolButton(this);
        button->setAutoRaise(true);
        button->setFocusPolicy(Qt::NoFocus);   // 键盘焦点留给文件列表
        button->setToolTip(segment.path.isEmpty() ? tr("我的电脑") : segment.path);
        button->setText(elided(segment.title, kMaxSegmentWidth, font()));
        const QString sTarget = segment.path;
        if (index == 0) {
            // 第一段是"我的电脑"，前面加一个显示器图标（和资源管理器一致）
            button->setIcon(ToolIcons::make(ToolIcons::Computer));
            button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            button->setIconSize(QSize(16, 16));
        }
        connect(button, &QToolButton::clicked, this, [this, sTarget]() {
            if (m_editing)
                return;
            emit pathActivated(sTarget);
        });
        m_layout->addWidget(button);
        m_segmentButtons.append(button);
        ++index;
    }

    // 后面留白：点这里进入输入模式（资源管理器就是点地址栏空白处变可编辑）。
    // 不再放 ▾ 按钮——Windows 11 地址栏没有下拉图标，点进编辑态时自动展开历史下拉。
    m_layout->addStretch(1);

    relayoutSegments();
    if (m_editing) {
        m_edit->setVisible(true);
        m_edit->setText(m_path);
    }
}

void PathBreadcrumb::relayoutSegments()
{
    // 宽度不够时，把中间几段折进"…"按钮里（和资源管理器一致：首尾始终可见）
    if (m_segmentButtons.isEmpty())
        return;

    const int nAvailable = width() - 20;
    int nTotal = 0;
    for (QToolButton *button : m_segmentButtons)
        nTotal += button->sizeHint().width();
    for (QToolButton *separator : m_separators)
        nTotal += separator->sizeHint().width();

    const bool bNeedOverflow = nTotal > nAvailable && m_segmentButtons.size() > 2;

    if (m_overflowButton != nullptr) {
        m_overflowButton->deleteLater();
        m_overflowButton = nullptr;
    }

    // 先把所有段恢复显示
    for (QToolButton *button : m_segmentButtons)
        button->setVisible(!m_editing);
    for (QToolButton *separator : m_separators) {
        separator->setVisible(!m_editing);
    }

    if (!bNeedOverflow)
        return;

    // 从中间开始折叠：保留第一段和最后一段
    int nUsed = m_segmentButtons.first()->sizeHint().width()
                + m_segmentButtons.last()->sizeHint().width();
    int nFirstHide = 1;
    int nLastHide = m_segmentButtons.size() - 2;
    int nHiddenCount = 0;
    for (int i = 1; i < m_segmentButtons.size() - 1; ++i) {
        const int nWidth = m_segmentButtons.at(i)->sizeHint().width();
        if (nUsed + nWidth > nAvailable)
            break;
        nUsed += nWidth;
        ++nFirstHide;
        --nHiddenCount;
    }
    Q_UNUSED(nLastHide);

    // 隐藏中段（索引 1 ~ m_segmentButtons.size()-2）
    for (int i = 1; i <= m_segmentButtons.size() - 2; ++i) {
        if (i >= nFirstHide) {
            m_segmentButtons.at(i)->setVisible(false);
            ++nHiddenCount;
            if (i - 1 < m_separators.size())
                m_separators.at(i - 1)->setVisible(false);
        }
    }
    if (nHiddenCount <= 0)
        return;

    // 插一个"…"按钮，菜单里列出被折叠的段
    m_overflowButton = new QToolButton(this);
    m_overflowButton->setText(QStringLiteral("…"));
    m_overflowButton->setAutoRaise(true);
    m_overflowButton->setFocusPolicy(Qt::NoFocus);
    auto *menu = new QMenu(m_overflowButton);
    for (int i = 1; i <= m_segmentButtons.size() - 2; ++i) {
        if (!m_segmentButtons.at(i)->isVisible()) {
            QAction *action = menu->addAction(m_segmentButtons.at(i)->text());
            const QString sTarget = m_segmentButtons.at(i)->toolTip();
            connect(action, &QAction::triggered, this, [this, sTarget]() {
                emit pathActivated(sTarget);
            });
        }
    }
    m_overflowButton->setMenu(menu);
    m_overflowButton->setPopupMode(QToolButton::InstantPopup);
    m_layout->insertWidget(2, m_overflowButton);   // 放在"我的电脑"之后
}

void PathBreadcrumb::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    if (m_editing)
        m_edit->setGeometry(rect().adjusted(0, 1, 0, -1));
    relayoutSegments();
}

void PathBreadcrumb::startEditing()
{
    enterEditMode();
}

void PathBreadcrumb::enterEditMode()
{
    if (m_editing)
        return;

    // 进入输入模式时所有段按钮都会隐藏，控件的 sizeHint 高度会跟着变小，
    // 整行就"塌"下去一截。这里先把当前高度记成最小高度，退出时再还原。
    m_minHeightBackup = minimumHeight();
    setMinimumHeight(qMax(height(), sizeHint().height()));

    m_editing = true;
    for (QToolButton *button : m_segmentButtons)
        button->setVisible(false);
    for (QToolButton *separator : m_separators)
        separator->setVisible(false);
    if (m_overflowButton != nullptr)
        m_overflowButton->setVisible(false);

    m_edit->setText(m_path);
    m_edit->setGeometry(rect().adjusted(0, 1, 0, -1));   // 铺满整个地址栏
    m_edit->setVisible(true);
    m_edit->raise();
    m_edit->setFocus(Qt::OtherFocusReason);
    m_edit->selectAll();

    // 关键：进入编辑态就展开历史下拉（和资源管理器一致，不必再点 ▾）。
    // UnfilteredPopupCompletion 保证即使当前文本是全选的旧路径，仍显示全部历史项；
    // 用户一输入，QCompleter 的 inline completion 还是会给建议。
    m_completer->setCompletionPrefix(QString());
    m_completer->popup()->setMinimumWidth(m_edit->width());
    m_completer->complete();
}

void PathBreadcrumb::leaveEditMode(bool commit)
{
    if (!m_editing)
        return;
    m_editing = false;
    const QString sText = m_edit->text().trimmed();
    m_completer->popup()->hide();
    m_edit->setVisible(false);
    rebuild();
    setMinimumHeight(m_minHeightBackup);
    if (commit && !sText.isEmpty())
        emit editCommitted(sText);
}

void PathBreadcrumb::mousePressEvent(QMouseEvent *event)
{
    // 点在段按钮上时，事件被子控件吃掉，走不到这里；能到这里的都是空白处
    if (!m_editing && event->button() == Qt::LeftButton)
        enterEditMode();
    QWidget::mousePressEvent(event);
}

void PathBreadcrumb::mouseDoubleClickEvent(QMouseEvent *event)
{
    Q_UNUSED(event);
    enterEditMode();
}

void PathBreadcrumb::contextMenuEvent(QContextMenuEvent *event)
{
    // 右键地址栏：和左键点空白处一样进编辑态、展开历史下拉（不再有单独的 ▾ 菜单）
    enterEditMode();
    event->accept();
}

void PathBreadcrumb::setRecentDirs(const QStringList &dirs)
{
    m_completerModel->setStringList(dirs);
}

bool PathBreadcrumb::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_edit) {
        if (event->type() == QEvent::KeyPress) {
            auto *keyEvent = static_cast<QKeyEvent *>(event);
            if (keyEvent->key() == Qt::Key_Escape) {
                leaveEditMode(false);
                return true;
            }
        } else if (event->type() == QEvent::FocusOut) {
            leaveEditMode(false);
        }
    }
    return QWidget::eventFilter(watched, event);
}
