/**
** 【标签列代理】把一行的标签串画成一个个带 ✕ 的小标签
**
** 详情视图第 5 列原来只是一行逗号分隔的文本，标签多了分不清边界，
** 也不方便单独删一个。这里改成"chip（药丸）"样式：
**   [电子书 ✕] [户外 ✕]
** 点某个 chip 上的 ✕ 就删除这个标签（发出信号，由页面负责写盘）。
**/

#ifndef TAGCHIPDELEGATE_H
#define TAGCHIPDELEGATE_H

#include <QModelIndex>
#include <QRect>
#include <QStringList>
#include <QStyledItemDelegate>
#include <QVector>

class QTreeView;

class TagChipDelegate : public QStyledItemDelegate
{
    Q_OBJECT

public:
    explicit TagChipDelegate(QObject *parent = nullptr);

    /** 告诉代理标签列所在的视图和列号：QTreeView 计算行高时传给 sizeHint 的宽度是 -1，
     *  必须由此处拿到真实列宽才能算出正确的行数。 */
    void setTagColumn(QTreeView *view, int column);

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    /** 列表视图按标签行数返回行高，避免两个以上标签被截断。 */
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override;

    bool editorEvent(QEvent *event, QAbstractItemModel *model,
                     const QStyleOptionViewItem &option, const QModelIndex &index) override;

    /** 标签列不做就地编辑（双击走"增删式"标签对话框），这里拒绝创建编辑器 */
    QWidget *createEditor(QWidget *, const QStyleOptionViewItem &, const QModelIndex &) const override
    {
        return nullptr;
    }


signals:
    /** 用户点了某个标签上的 ✕ */
    void removeTagRequested(const QModelIndex &index, const QString &sTag);

private:
    struct Chip
    {
        QString sTag;
        QRect rcChip;    // 整个药丸
        QRect rcClose;   // 右侧 ✕ 的点击区域
        bool  bMore = false;    // "+N" 提示，没有 ✕
        bool  bCompact = false; // 列太窄：单个 chip 占满列宽，文字省略
    };

    /** 按列宽把标签排成最多 nMaxRows 行；仍放不下的用 "+N" 汇总。 */
    static QVector<Chip> layoutChips(const QStyleOptionViewItem &option,
                                     const QStringList &qLTags, int nMaxRows);

    /** 标签本身需要的高度（不含行内上下留白）。 */
    static int chipHeight(const QStyleOptionViewItem &option);

    QTreeView *m_tagView = nullptr;  // 用于查询标签列真实宽度
    int        m_tagColumn = -1;
};

#endif // TAGCHIPDELEGATE_H
