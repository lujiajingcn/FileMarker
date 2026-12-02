#include "tagchipdelegate.h"

#include "utility.h"

#include <QApplication>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QTreeView>

namespace {

// chip 配色：浅绿底 + 深绿字，和"标签"这个词的语义对齐
const QColor COLOR_CHIP_BG(0xE8, 0xF5, 0xE9);
const QColor COLOR_CHIP_BORDER(0xA5, 0xD6, 0xA7);
const QColor COLOR_CHIP_TEXT(0x1B, 0x5E, 0x20);
const QColor COLOR_CLOSE(0x6B, 0x8E, 0x6E);

const int CHIP_MARGIN_LEFT = 6;   // 单元格左内边距
const int CHIP_MARGIN_RIGHT = 4;  // 右内边距
const int CHIP_GAP = 6;           // chip 之间
const int CHIP_ROW_GAP = 3;       // 多行标签的行间距
const int CHIP_MAX_ROWS = 2;      // 列表视图最多两行（与缩略图一致）
const int CHIP_PADDING_LEFT = 8;  // chip 内文字左内边距
const int CHIP_CLOSE_SIZE = 14;   // ✕ 的可点区域边长（12 在高 DPI 下太难点中）
const int CHIP_PADDING_RIGHT = 6;

}   // namespace

TagChipDelegate::TagChipDelegate(QObject *parent)
    : QStyledItemDelegate(parent)
{
}

void TagChipDelegate::setTagColumn(QTreeView *view, int column)
{
    m_tagView = view;
    m_tagColumn = column;
}


int TagChipDelegate::chipHeight(const QStyleOptionViewItem &option)
{
    const QFontMetrics fm(option.font);
    return fm.height() + 8;
}

QVector<TagChipDelegate::Chip> TagChipDelegate::layoutChips(const QStyleOptionViewItem &option,
                                                            const QStringList &qLTags,
                                                            int nMaxRows)
{
    QVector<Chip> qLChips;
    const int nChipHeight = chipHeight(option);
    if (nChipHeight <= 6 || nMaxRows <= 0)
        return qLChips;

    const QFontMetrics fm(option.font);
    const int nRightLimit = option.rect.right() - CHIP_MARGIN_RIGHT;
    const int nLeftBase = option.rect.left() + CHIP_MARGIN_LEFT;

    auto chipWidth = [&fm](const QString &sText) {
        return CHIP_PADDING_LEFT + fm.horizontalAdvance(sText) + 4
               + CHIP_CLOSE_SIZE + CHIP_PADDING_RIGHT;
    };

    // 列太窄，连一个完整 chip 都放不下：退化成"占满列宽的单个 chip"，
    // 文字尾部省略、多个标签用 "+N" 提示总数（完整标签仍可从 tooltip 看）。
    // 这样窄列下至少能看到一个可读的标签，而不是被裁掉的半截药丸。
    const int nAvail = nRightLimit - nLeftBase;
    if (nAvail >= 20 && !qLTags.isEmpty() && chipWidth(qLTags.first()) > nAvail) {
        Chip chip;
        chip.bCompact = true;
        chip.sTag = qLTags.first();
        if (qLTags.size() > 1)
            chip.sTag += QStringLiteral(" +%1").arg(qLTags.size() - 1);
        chip.rcChip = QRect(nLeftBase,
                            option.rect.top() + (option.rect.height() - nChipHeight) / 2,
                            nAvail, nChipHeight);
        qLChips.append(chip);
        return qLChips;
    }

    // 先排好每行放哪些 chip（含末尾的 "+N"），再统一计算 y。
    struct Entry { QString text; int width; bool more; int row; int x; };
    QVector<Entry> entries;
    int nLeft = nLeftBase;
    int nRow = 0;
    for (const QString &sTag : qLTags) {
        const int nWidth = chipWidth(sTag);
        if (nLeft + nWidth > nRightLimit) {
            if (++nRow >= nMaxRows)
                break;
            nLeft = nLeftBase;
        }
        entries.append({sTag, nWidth, false, nRow, nLeft});
        nLeft += nWidth + CHIP_GAP;
    }

    const int nShown = entries.size();
    if (nShown < qLTags.size()) {
        int nRemaining = qLTags.size() - nShown;
        // "+N" 没有 ✕，宽度小一些；放不下就替换本行最后一个 chip。
        QString sMore = QStringLiteral("+%1").arg(nRemaining);
        int nMoreWidth = CHIP_PADDING_LEFT + fm.horizontalAdvance(sMore)
                         + 4 + CHIP_PADDING_RIGHT;
        int nMoreRow = entries.isEmpty() ? 0 : entries.last().row;
        int nMoreX = nLeft;
        if (nMoreX + nMoreWidth > nRightLimit && !entries.isEmpty()) {
            const Entry replaced = entries.takeLast();
            ++nRemaining;
            sMore = QStringLiteral("+%1").arg(nRemaining);
            nMoreWidth = CHIP_PADDING_LEFT + fm.horizontalAdvance(sMore)
                         + 4 + CHIP_PADDING_RIGHT;
            nMoreRow = replaced.row;
            nMoreX = replaced.x;
        }
        entries.append({sMore, nMoreWidth, true, nMoreRow, nMoreX});
    }

    if (entries.isEmpty())
        return qLChips;

    const int nRows = entries.last().row + 1;
    const int nBlockHeight = nRows * nChipHeight + (nRows - 1) * CHIP_ROW_GAP;
    const int nTop = option.rect.top() + qMax(0, (option.rect.height() - nBlockHeight) / 2);

    for (const Entry &e : entries) {
        Chip chip;
        chip.sTag = e.text;
        chip.bMore = e.more;
        chip.rcChip = QRect(e.x, nTop + e.row * (nChipHeight + CHIP_ROW_GAP),
                            e.width, nChipHeight);
        if (!e.more) {
            chip.rcClose = QRect(chip.rcChip.right() - CHIP_PADDING_RIGHT - CHIP_CLOSE_SIZE,
                                 chip.rcChip.top() + (nChipHeight - CHIP_CLOSE_SIZE) / 2,
                                 CHIP_CLOSE_SIZE, CHIP_CLOSE_SIZE);
        }
        qLChips.append(chip);
    }
    return qLChips;
}

QSize TagChipDelegate::sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const
{
    const QSize defaultSize = QStyledItemDelegate::sizeHint(option, index);
    const QString sLabels = index.data(Qt::DisplayRole).toString();
    const QStringList qLTags = Utility::splitLabels(sLabels);
    if (qLTags.isEmpty() || sLabels.trimmed() == QStringLiteral("—"))
        return defaultSize;

    // 关键：QTreeView 计算行高时会把 option.rect 的宽度设成 -1（Qt 源码里的性能 hack），
    // 直接用它排版会永远算成"放不下"。这里从视图拿标签列的真实宽度。
    int nWidth = option.rect.width();
    if (m_tagView != nullptr && m_tagColumn >= 0)
        nWidth = m_tagView->columnWidth(m_tagColumn);
    if (nWidth <= 0)
        return defaultSize;

    // 用真实列宽 + 足够高的临时 rect 排版，才能算出实际占用的行数。
    QStyleOptionViewItem opt = option;
    opt.rect = QRect(0, 0, nWidth, CHIP_MAX_ROWS * (chipHeight(opt) + CHIP_ROW_GAP) + 8);
    const QVector<Chip> chips = layoutChips(opt, qLTags, CHIP_MAX_ROWS);
    if (chips.isEmpty())
        return defaultSize;

    const int nRows = (chips.last().rcChip.top() > chips.first().rcChip.top()) ? 2 : 1;
    const int nNeed = nRows * chipHeight(opt) + (nRows - 1) * CHIP_ROW_GAP + 6;
    return QSize(defaultSize.width(), qMax(defaultSize.height(), nNeed));
}

void TagChipDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                            const QModelIndex &index) const
{
    QStyleOptionViewItem opt = option;
    initStyleOption(&opt, index);

    const QString sLabels = opt.text;
    opt.text.clear();

    // 背景（交替行颜色、选中高亮、焦点框）仍交给样式画
    QStyle *chipStyle = opt.widget != nullptr ? opt.widget->style() : QApplication::style();
    chipStyle->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

    const QStringList qLTags = Utility::splitLabels(sLabels);
    // 目录那一行模型给的是占位符"—"，不能当成一个标签画成 chip
    const bool bHasTags = !qLTags.isEmpty() && sLabels.trimmed() != QStringLiteral("—");
    if (!bHasTags) {
        // 目录是 "—"、空标签是空白：按普通文本画
        if (!sLabels.isEmpty()) {
            painter->save();
            const bool bSelected = (opt.state & QStyle::State_Selected) != 0;
            painter->setPen(opt.palette.color(bSelected ? QPalette::HighlightedText : QPalette::Text));
            painter->drawText(opt.rect.adjusted(CHIP_MARGIN_LEFT, 0, -CHIP_MARGIN_RIGHT, 0),
                              Qt::AlignVCenter | Qt::AlignLeft, sLabels);
            painter->restore();
        }
        return;
    }

    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);

    for (const Chip &chip : layoutChips(opt, qLTags, CHIP_MAX_ROWS)) {
        const qreal dRadius = chip.rcChip.height() / 2.0;

        // 药丸底 + 描边
        painter->setPen(QPen(COLOR_CHIP_BORDER, 1.0));
        painter->setBrush(COLOR_CHIP_BG);
        painter->drawRoundedRect(QRectF(chip.rcChip).adjusted(0.5, 0.5, -0.5, -0.5),
                                 dRadius, dRadius);

        // 标签文字：紧凑模式下列宽有限，用省略号裁到可见宽度。
        const int nTextWidth = chip.rcChip.width() - CHIP_PADDING_LEFT - CHIP_PADDING_RIGHT
                               - (!chip.bMore && !chip.bCompact ? CHIP_CLOSE_SIZE : 0);
        const QRect rcText(chip.rcChip.left() + CHIP_PADDING_LEFT, chip.rcChip.top(),
                           nTextWidth, chip.rcChip.height());
        const QString sText = chip.bCompact
                              ? painter->fontMetrics().elidedText(chip.sTag, Qt::ElideRight,
                                                                  nTextWidth)
                              : chip.sTag;
        painter->setPen(COLOR_CHIP_TEXT);
        painter->drawText(rcText, Qt::AlignVCenter | Qt::AlignLeft, sText);

        // "+N" / 窄列紧凑 chip 都不画 ✕（列太窄点不中）；普通标签才画删除叉。
        if (!chip.bMore && !chip.bCompact) {
            painter->setPen(QPen(COLOR_CLOSE, 1.4));
            const QRectF rcClose = QRectF(chip.rcClose).adjusted(3.0, 3.0, -3.0, -3.0);
            painter->drawLine(rcClose.topLeft(), rcClose.bottomRight());
            painter->drawLine(rcClose.bottomLeft(), rcClose.topRight());
        }
    }

    painter->restore();
}

bool TagChipDelegate::editorEvent(QEvent *event, QAbstractItemModel *model,
                                  const QStyleOptionViewItem &option, const QModelIndex &index)
{
    if (event->type() == QEvent::MouseButtonRelease) {
        auto *mouseEvent = static_cast<QMouseEvent *>(event);
        if (mouseEvent->button() == Qt::LeftButton) {
            const QStringList qLTags = Utility::splitLabels(index.data(Qt::DisplayRole).toString());
            for (const Chip &chip : layoutChips(option, qLTags, CHIP_MAX_ROWS)) {
                if (!chip.bMore && chip.rcClose.contains(mouseEvent->pos())) {
                    emit removeTagRequested(index, chip.sTag);
                    return true;   // 吃掉这次点击，避免顺带触发选中/双击
                }
            }
        }
    }

    return QStyledItemDelegate::editorEvent(event, model, option, index);
}
