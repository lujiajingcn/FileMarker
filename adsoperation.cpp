#include "adsoperation.h"
#include <windows.h>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QDataStream>
#include <QCoreApplication>
#include <algorithm>
#include <string>
#include "common.h"
#include "utility.h"
#include "searchmatch.h"

ADSOperation::ADSOperation()
{
}

// FindFirstStreamW / DeleteFile 这些 Win32 API 不认长路径，超过 MAX_PATH 需要 \\?\ 前缀；
// Qt 的 QFile 写入会自动处理长路径，所以只有直接调用 Win32 的地方需要转换。
static std::wstring win32APIPath(const QString &filePath)
{
    QString sNative = QDir::toNativeSeparators(filePath);
    if (sNative.startsWith(QStringLiteral("\\\\?\\")))
        return sNative.toStdWString();

    // 保守阈值：接近 MAX_PATH(260) 时就加前缀，避免长标签导致删除/枚举失败
    if (sNative.size() >= 200) {
        if (sNative.startsWith(QStringLiteral("\\\\")))
            sNative = QStringLiteral("\\\\?\\UNC\\") + sNative.mid(2);
        else
            sNative = QStringLiteral("\\\\?\\") + sNative;
    }
    return sNative.toStdWString();
}

// 标签操作只应改变 ADS，不应改变文件的“修改日期”。
// Windows 在写入/删除流时会更新文件时间，这里在操作前保存、操作后恢复。
namespace {

class FileTimeGuard
{
public:
    explicit FileTimeGuard(const QString &filePath)
        : m_hFile(INVALID_HANDLE_VALUE)
        , m_timeSaved(false)
        , m_captured(false)
    {
        m_hFile = ::CreateFileW(win32APIPath(filePath).c_str(),
                                FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (m_hFile != INVALID_HANDLE_VALUE)
            m_timeSaved = ::GetFileTime(m_hFile, &m_ftCreation, &m_ftAccess, &m_ftWrite) != FALSE;
    }

    // 在所有写操作结束后调用：记录“本次操作造成的时间”。
    // 析构时如果发现时间又变了，说明期间有外部程序修改，不能盲目恢复，避免掩盖别人的改动。
    void captureCurrentTimes()
    {
        if (m_hFile == INVALID_HANDLE_VALUE)
            return;
        FILETIME ftCreation, ftAccess, ftWrite;
        if (::GetFileTime(m_hFile, &ftCreation, &ftAccess, &ftWrite)) {
            m_ftAfterCreation = ftCreation;
            m_ftAfterWrite = ftWrite;
            m_captured = true;
        }
    }

    ~FileTimeGuard()
    {
        if (m_hFile == INVALID_HANDLE_VALUE)
            return;

        bool bExternalChange = false;
        if (m_captured) {
            FILETIME ftCreation, ftAccess, ftWrite;
            if (::GetFileTime(m_hFile, &ftCreation, &ftAccess, &ftWrite)) {
                if (ftWrite.dwLowDateTime != m_ftAfterWrite.dwLowDateTime
                        || ftWrite.dwHighDateTime != m_ftAfterWrite.dwHighDateTime
                        || ftCreation.dwLowDateTime != m_ftAfterCreation.dwLowDateTime
                        || ftCreation.dwHighDateTime != m_ftAfterCreation.dwHighDateTime) {
                    bExternalChange = true;
                }
            }
        }

        // 有外部修改时不恢复，避免把对方的时间戳覆盖掉。
        // 访问时间不恢复：读标签不应掩盖真实的文件访问。
        if (m_timeSaved && !bExternalChange)
            ::SetFileTime(m_hFile, &m_ftCreation, nullptr, &m_ftWrite);
        ::CloseHandle(m_hFile);
    }

private:
    HANDLE m_hFile;
    FILETIME m_ftCreation;
    FILETIME m_ftAccess;
    FILETIME m_ftWrite;
    FILETIME m_ftAfterCreation;
    FILETIME m_ftAfterWrite;
    bool m_timeSaved;
    bool m_captured;
};
} // namespace

// 读取命名流开头的少量文本，用于判断它是不是本程序的标签流（内容为顺序号或旧版空内容）。
// 只读前 maxBytes+1 字节：第三方 ADS（SummaryInformation、缩略图缓存等）可能很大，
// 绝不能整块 readAll，更不能把它们当标签删除/重写。
static bool readStreamHeader(const QString &filePath, const QString &streamName,
                             QString &sContent, int nMaxBytes = 16)
{
    QFile f(filePath + ":" + streamName);
    if (!f.open(QIODevice::ReadOnly))
        return false;

    const QByteArray data = f.read(nMaxBytes + 1);
    f.close();
    if (data.size() > nMaxBytes)
        return false;

    sContent = QString::fromUtf8(data).trimmed();
    return true;
}

// 只把“内容为空（旧版标签）或纯数字（新版顺序号）”的命名流当作标签。
// 这只在没有归属清单的旧文件上使用；新文件以 FM_TAG_MARKER 为准。
static bool isFileMarkerTagStream(const QString &filePath, const QString &streamName)
{
    if (!Utility::isADSNameValid(streamName))
        return false;

    QString sContent;
    if (!readStreamHeader(filePath, streamName, sContent, 16))
        return false;

    if (sContent.isEmpty())
        return true;   // 兼容旧数据：顺序号功能之前写入的标签内容为空

    static const QRegularExpression reOrder(QStringLiteral("^\\d{1,9}$"));
    return reOrder.match(sContent).hasMatch();
}

// 读取标签归属清单（FM_TAG_MARKER）。
// bMarkerFound 仅在清单确实存在且成功解析时为 true；解析失败时回退旧版启发式。
static QStringList readOwnedTagNames(const QString &filePath, bool &bMarkerFound)
{
    bMarkerFound = false;
    QFile f(filePath + ":" + FM_TAG_MARKER);
    if (!f.exists() || !f.open(QIODevice::ReadOnly))
        return QStringList();

    const QByteArray data = f.readAll();
    f.close();

    QDataStream stream(data);
    QStringList names;
    stream >> names;
    if (stream.status() != QDataStream::Ok)
        return QStringList();

    bMarkerFound = true;
    QStringList cleaned;
    for (const QString &sName : names) {
        if (!Utility::isADSNameValid(sName))
            continue;
        if (QString::compare(sName, FM_TAG_MARKER, Qt::CaseInsensitive) == 0)
            continue;
        bool bDuplicate = false;
        for (const QString &sExisting : cleaned) {
            if (QString::compare(sExisting, sName, Qt::CaseInsensitive) == 0) {
                bDuplicate = true;
                break;
            }
        }
        if (!bDuplicate)
            cleaned << sName;
    }
    return cleaned;
}

// 写标签归属清单；列表为空时删除清单流。
static bool writeOwnedTagNames(const QString &filePath, const QStringList &names)
{
    const QString sMarkerPath = filePath + ":" + FM_TAG_MARKER;

    if (names.isEmpty()) {
        DeleteFileW(win32APIPath(sMarkerPath).c_str());
        return true;
    }

    QByteArray data;
    {
        QDataStream stream(&data, QIODevice::WriteOnly);
        stream << names;
    }

    QFile f(sMarkerPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        qWarning() << "写入标签归属清单失败:" << sMarkerPath << f.errorString();
        return false;
    }
    const qint64 nWritten = f.write(data);
    f.close();
    if (nWritten != data.size()) {
        qWarning() << "标签归属清单写入不完整:" << sMarkerPath;
        return false;
    }
    return true;
}

// 写入 ADS 的实际实现，返回是否成功，供 replaceTags 做失败回滚。
static bool writeADSFileInternal(const QString &filePath, const QString &streamName,
                                 const QString &text, bool bPreserveName = false)
{
    // 历史标签名可能合法包含 "，、；"；编辑时原样保留，不能再次净化
    const QString sStreamName = bPreserveName ? streamName
                                              : ADSOperation::sanitizeTagName(streamName);
    if (sStreamName.isEmpty())
        return false;

    QString sFullFileName = filePath + ":" + sStreamName;
    QFile f(sFullFileName);
    bool bOpened = false;
    for (int nAttempt = 0; nAttempt < 3 && !bOpened; ++nAttempt) {
        bOpened = f.open(QIODevice::WriteOnly | QIODevice::Truncate);
        if (!bOpened) {
            f.close();
            // GUI 线程里不要 Sleep：失败重试会拖慢整个界面，只在工作线程短暂退避
            if (QThread::currentThread() != qApp->thread())
                ::Sleep(10);
        }
    }
    if (!bOpened) {
        qWarning() << "写入 ADS 失败:" << sFullFileName << f.errorString();
        return false;
    }

    const QByteArray data = text.toUtf8();
    const qint64 nWritten = f.write(data);
    f.close();
    if (nWritten != data.size()) {
        qWarning() << "写入 ADS 不完整:" << sFullFileName;
        return false;
    }
    return true;
}

// NTFS 流名不允许包含 : / \ * ? " < > |，且不能为空。
// 标签作为流名使用时需做净化，否则 QFile::open 会静默失败导致标签“看似加上实则没写”。
QString ADSOperation::sanitizeTagName(const QString &name)
{
    QString s = name;

    // 先去掉未配对的代理项（无效 UTF-16）。
    // 必须在正则替换之前做：QRegularExpression 遇到含孤立代理项的字符串会匹配失败，
    // 导致后面的非法字符替换全部失效，写流时才失败。
    {
        QString cleaned;
        cleaned.reserve(s.size());
        for (int i = 0; i < s.size(); ++i) {
            const QChar c = s.at(i);
            if (c.isHighSurrogate()) {
                if (i + 1 < s.size() && s.at(i + 1).isLowSurrogate()) {
                    cleaned += c;
                    cleaned += s.at(i + 1);
                    ++i;
                }
                // 孤立的高代理项直接丢弃
            } else if (!c.isLowSurrogate()) {
                cleaned += c;
            }
            // 孤立的低代理项直接丢弃
        }
        s = cleaned;
    }

    // 同时禁止逗号、顿号和分号：标签以分隔符 join/split 在缓存入库、缓存查找、AI 上报、
    // 标签导入以及用户手工编辑中传递。五个分隔符（, ， 、 ; ；）都算边界，
    // 标签名里若含它们会被错误拆成多个幻影标签，故统一替换为下划线。
    static const QRegularExpression re("[/\\\\:*?\"<>|,，、;；]");
    s.replace(re, "_");

    // 换行、制表符等控制字符在单行显示时会撑乱布局，统一替换为下划线
    static const QRegularExpression reControl("[\\x00-\\x1F\\x7F]");
    s.replace(reControl, "_");

    s = s.trimmed();

    // Windows 会静默去掉流名末尾的点（"a." 实际会变成 "a"），导致界面上的标签
    // 和磁盘上的名字不一致；这里主动去掉，避免“看起来写成功、名字却变了”。
    while (s.endsWith(QLatin1Char('.')))
        s.chop(1);
    s = s.trimmed();

    // 空名字保持为空，由 writeADSFile 直接跳过。
    // 以前这里兜底成 "tag"，导致"把标签清空"反而凭空写入一个 tag 标签。
    if (s.isEmpty())
        return s;

    // Zone.Identifier 是 Windows 的 Mark-of-the-Web，不能当标签写：写了会被枚举过滤、
    // 看不到也删不掉，还会破坏下载来源标记。
    if (QString::compare(s, FILTER_TAG, Qt::CaseInsensitive) == 0) {
        qWarning() << "拒绝把系统流名当标签:" << name;
        return QString();
    }
    // 归属清单是内部保留流，不能作为标签名
    if (QString::compare(s, FM_TAG_MARKER, Qt::CaseInsensitive) == 0) {
        qWarning() << "拒绝把归属清单名当标签:" << name;
        return QString();
    }

    // 纯分隔符/非法字符（例如 "," "???"）净化后会变成 "_"，不应凭空造出一个 "_" 标签。
    {
        static const QRegularExpression reBad(QStringLiteral("[/\\\\:*?\"<>|,，、;；\\x00-\\x1F\\x7F]"));
        if (s.count(QLatin1Char('_')) == s.size() && reBad.match(name).hasMatch())
            return QString();
    }

    // NTFS 流名最长 255 个 UTF-16 字符，超长会导致写入失败，这里截断并提示
    if (s.size() > 255) {
        s.truncate(255);
        if (s.at(s.size() - 1).isHighSurrogate())
            s.chop(1);
        qWarning() << "标签过长，已截断为 255 个字符:" << name.left(32) << "...";
    }
    return s;
}

// 删除本程序写入的标签流（含归属清单），保留第三方 ADS / Zone.Identifier。
bool ADSOperation::deleteADSFiles(const QString &filePath)
{
    if (isFileReadOnly(filePath)) {
        // 只读文件无法打开可写 ADS 流；不改动用户文件属性，直接拒绝并让界面提示。
        qWarning() << "文件是只读的，无法写入标签（请先取消只读属性）:" << filePath;
        return false;
    }
    // 删除流会更新文件的“修改日期”，这里保存/恢复文件时间（对外只应表现为标签变化）。
    FileTimeGuard timeGuard(filePath);

    bool bOk = true;
    const QStringList adsFileNames = listADSFileName(filePath);
    for (const QString &adsName : adsFileNames) {
        const QString adsFilePath = filePath + ":" + adsName;
        if (!DeleteFileW(win32APIPath(adsFilePath).c_str())) {
            qWarning() << "删除 ADS 失败:" << adsFilePath << "GetLastError:" << GetLastError();
            bOk = false;
        }
    }

    // 清单最后删除；不存在时 DeleteFile 会报 ERROR_FILE_NOT_FOUND，忽略即可
    const QString sMarkerPath = filePath + ":" + FM_TAG_MARKER;
    if (!DeleteFileW(win32APIPath(sMarkerPath).c_str())) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND)
            qWarning() << "删除标签归属清单失败:" << sMarkerPath << "GetLastError:" << GetLastError();
    }

    timeGuard.captureCurrentTimes();
    return bOk;
}

// 列出该文件上属于 FileMarker 的标签流（不包含第三方 ADS、Zone.Identifier）。
// 有归属清单时只信任清单；没有清单的旧文件才按“内容为空/纯数字”启发式判断。
QStringList ADSOperation::listADSFileName(const QString &filePath)
{
    QStringList fileNames;

    bool bMarkerFound = false;
    const QStringList ownedNames = readOwnedTagNames(filePath, bMarkerFound);
    if (bMarkerFound) {
        for (const QString &sName : ownedNames) {
            if (!Utility::isADSNameValid(sName))
                continue;
            // 清单里的名字可能已被其它工具手动删除，确认流还在
            if (!QFile(filePath + ":" + sName).exists())
                continue;
            fileNames << sName;
        }
        return fileNames;
    }

    WIN32_FIND_STREAM_DATA findData;
    HANDLE hFind = FindFirstStreamW(win32APIPath(filePath).c_str(), FindStreamInfoStandard, &findData, 0);
    if (hFind == INVALID_HANDLE_VALUE)
        return fileNames;

    do {
        QString streamName = QString::fromWCharArray(findData.cStreamName);
        streamName = streamName.mid(1); // Remove the leading ":"
        // FindFirstStreamW 返回形如 "::tag:$DATA"，去掉前导冒号后是 "tag:$DATA"，
        // 必须再剥掉 ":$DATA" 才是标签名，否则标签列会显示成 "tag:$DATA"。
        if (!Utility::isADSNameValid(streamName))
            continue;

        const QString sTagName = Utility::adsNameWithoutType(streamName);
        // 只接受本程序写入的标签流；第三方命名流保持不变，也不显示成标签。
        if (!isFileMarkerTagStream(filePath, sTagName))
            continue;

        fileNames << sTagName;
    } while (FindNextStreamW(hFind, &findData));

    FindClose(hFind);
    return fileNames;
}

// 按用户录入的顺序列出标签。
// NTFS 枚举流时按流名排序（FindFirstStreamW 返回的就是流名字母序），无法反映录入顺序，
// 所以 replaceTags()/appendTags() 把顺序号写进每个标签流的内容里，这里读出来还原。
// 没有顺序号的历史标签（旧数据内容为空）排在末尾，彼此之间保持流名顺序。
QStringList ADSOperation::listADSTagsInOrder(const QString &filePath)
{
    const QStringList names = listADSFileName(filePath);
    if (names.size() < 2)
        return names;

    QVector<QPair<int, QString>> orderedTags;
    QStringList tagsWithoutOrder;
    for (const QString &sName : names) {
        int nOrder = -1;
        QString sContent;
        // 只读顺序号需要的前 16 字节，避免读到第三方大流
        if (readStreamHeader(filePath, sName, sContent, 16) && !sContent.isEmpty()) {
            bool bOk = false;
            const int nValue = sContent.toInt(&bOk);
            if (bOk && nValue >= 0)
                nOrder = nValue;
        }

        if (nOrder >= 0)
            orderedTags.append(qMakePair(nOrder, sName));
        else
            tagsWithoutOrder << sName;
    }

    std::stable_sort(orderedTags.begin(), orderedTags.end(),
                     [](const QPair<int, QString> &a, const QPair<int, QString> &b) {
                         if (a.first != b.first)
                             return a.first < b.first;
                         return a.second < b.second;
                     });

    QStringList result;
    for (const QPair<int, QString> &item : orderedTags)
        result << item.second;
    result << tagsWithoutOrder;
    return result;
}

// 还能再添加多少个标签：已有 n 个时返回 MAX_TAGS_PER_FILE - n，最小为 0。
// 给界面用 —— 达到上限时提前禁用「添加标签」并给出提示，
// 免得用户填完一通才被底层拒绝。
int ADSOperation::remainingTagCount(const QString &filePath)
{
    const int nExisting = listADSTagsInOrder(filePath).count();
    return qMax(0, MAX_TAGS_PER_FILE - nExisting);
}

// 判断「给这个文件加这批标签」是否会超出数量上限。
// 给界面用：提前给出「已达上限，最多 5 个」的具体提示，
// 而不是让用户填完才被底层拒绝、只看到笼统的「保存失败」。
bool ADSOperation::wouldExceedLimit(const QString &filePath, int nAddCount)
{
    if (nAddCount <= 0)
        return false;
    const int nExisting = listADSTagsInOrder(filePath).count();
    // 与 appendTags 的判定保持一致：上限按 max(上限, 已有数量) ——
    // 老文件（老版本允许 8 个）已超上限时，追加是「增长」要拦，
    // 但整体替换不增加数量就得放行。
    const int nLimit = qMax(MAX_TAGS_PER_FILE, nExisting);
    return nExisting + nAddCount > nLimit;
}

// 用给定顺序重写文件的全部标签：先清空，再按顺序写入。
// 顺序号写进流内容（标签本身不需要内容），供 listADSTagsInOrder() 还原顺序。
// 写入失败时尽量把操作前的标签恢复回去，并通过返回值让界面提示用户。
bool ADSOperation::replaceTags(const QString &filePath, const QStringList &tags)
{
    if (isFileReadOnly(filePath)) {
        // 只读文件无法打开可写 ADS 流；不改动用户文件属性，直接拒绝并让界面提示。
        qWarning() << "文件是只读的，无法写入标签（请先取消只读属性）:" << filePath;
        return false;
    }
    // 最外层保护：内部 deleteADSFiles 也会保护一次，但写流同样会改时间，
    // 这里在整个“先删后写”结束后统一恢复到操作前的时间。
    FileTimeGuard timeGuard(filePath);

    // 先取旧标签：历史标签名可能含 "，、；"，编辑时要原样保留，不能重新净化
    const QStringList oldTags = listADSTagsInOrder(filePath);

    // 统一净化、去空、大小写不敏感去重（Windows 流名不区分大小写）。
    // 不同输入净化后撞成同一个流名（"a:b" 与 "a_b"）时报错，避免静默覆盖。
    QStringList newTags;
    QMap<QString, QString> mapSanitizedToRaw;
    bool bCollision = false;
    for (const QString &sTag : tags) {
        const bool bExistingTag = oldTags.contains(sTag);
        const QString sActual = bExistingTag ? sTag : sanitizeTagName(sTag);
        if (sActual.isEmpty())
            continue;
        const QString sLower = sActual.toLower();
        if (mapSanitizedToRaw.contains(sLower)) {
            if (mapSanitizedToRaw.value(sLower).trimmed() != sTag.trimmed()) {
                qWarning() << "标签净化后重名，拒绝写入:" << mapSanitizedToRaw.value(sLower) << sTag;
                bCollision = true;
            }
            continue;
        }
        mapSanitizedToRaw.insert(sLower, sTag);
        newTags << sActual;
    }
    if (bCollision)
        return false;

    // 数量上限：每个文件最多 MAX_TAGS_PER_FILE 个标签。
    // 放在净化去重之后 —— 重复的标签不占额度。
    //
    // 注意「限制增长、而非限制存量」：老版本允许 8 个标签，
    // 用户的老文件上可能已经有 6~8 个。这类文件如果被硬性拒绝写入，
    // 用户连「删掉一个多余的」都做不到（编辑对话框是整体替换）。
    // 所以上限按 max(上限, 原有数量) 判定 —— 只要不比原来更多就放行，
    // 逼着用户逐步把存量降到上限以内。
    const int nLimit = qMax(MAX_TAGS_PER_FILE, oldTags.count());
    if (newTags.count() > nLimit) {
        qWarning() << "标签数量超过上限" << nLimit << "个，拒绝写入:" << filePath
                   << newTags;
        return false;
    }

    // 备份旧标签及其顺序内容，写入失败时回滚
    QMap<QString, QString> mapOldContents;
    for (const QString &sOld : oldTags) {
        QString sContent;
        if (!readStreamHeader(filePath, sOld, sContent, 16))
            sContent.clear();
        mapOldContents.insert(sOld, sContent);
    }

    // 只删除标签流；文件上的第三方 ADS 会保留
    deleteADSFiles(filePath);

    bool bOk = true;
    for (int i = 0; i < newTags.count(); ++i) {
        const bool bExistingTag = oldTags.contains(newTags.at(i));
        if (!writeADSFileInternal(filePath, newTags.at(i), QString::number(i), bExistingTag)) {
            bOk = false;
            break;
        }
    }

    if (!bOk) {
        qWarning() << "标签写入失败，正在回滚:" << filePath;
        deleteADSFiles(filePath);   // 清掉写了一半的新标签（仍保留第三方 ADS）
        for (auto it = mapOldContents.constBegin(); it != mapOldContents.constEnd(); ++it)
            writeADSFileInternal(filePath, it.key(), it.value(), true);
        writeOwnedTagNames(filePath, oldTags);
        timeGuard.captureCurrentTimes();
        qWarning() << "已尝试恢复操作前的标签:" << filePath;
        return false;
    }

    const bool bMarkerOk = writeOwnedTagNames(filePath, newTags);
    timeGuard.captureCurrentTimes();
    return bMarkerOk;
}

// 在已有标签之后追加：保留已有标签的顺序，新标签按传入顺序追加，重复的跳过。
// 追加只写缺失的流，不删除/重写已有标签，也不会碰第三方 ADS；
// 因此中途失败最多是少加几个新标签，不会丢失旧标签。
bool ADSOperation::appendTags(const QString &filePath, const QStringList &tags)
{
    if (isFileReadOnly(filePath)) {
        // 只读文件无法打开可写 ADS 流；不改动用户文件属性，直接拒绝并让界面提示。
        qWarning() << "文件是只读的，无法写入标签（请先取消只读属性）:" << filePath;
        return false;
    }
    FileTimeGuard timeGuard(filePath);

    const QStringList existing = listADSTagsInOrder(filePath);
    QSet<QString> setExistingLower;
    for (const QString &sName : existing)setExistingLower.insert(sName.toLower());

    QStringList toAdd;
    QMap<QString, QString> mapSanitizedToRaw;
    bool bCollision = false;
    for (const QString &sTag : tags) {
        const QString sTrimmed = sTag.trimmed();
        if (sTrimmed.isEmpty())
            continue;
        // 旧数据里的标签名可能合法包含 "，、；"；如果库里还是原名，先按原名判断是否已存在，
        // 避免净化成下划线后又给同一个文件追加一个“新”标签。
        if (setExistingLower.contains(sTrimmed.toLower()))
            continue;

        const QString sSanitized = sanitizeTagName(sTag);
        if (sSanitized.isEmpty())
            continue;
        const QString sLower = sSanitized.toLower();
        if (setExistingLower.contains(sLower))
            continue;

        if (mapSanitizedToRaw.contains(sLower)
                && mapSanitizedToRaw.value(sLower).trimmed() != sTrimmed) {
            qWarning() << "标签净化后重名，拒绝追加:" << mapSanitizedToRaw.value(sLower) << sTrimmed;
            bCollision = true;
        }
        if (mapSanitizedToRaw.contains(sLower))
            continue;

        mapSanitizedToRaw.insert(sLower, sTag);
        setExistingLower.insert(sLower);
        toAdd << sSanitized;
    }
    if (bCollision)
        return false;

    // 数量上限：已有标签 + 本次新增不能超过 MAX_TAGS_PER_FILE。
    // 这里查的是「实际会写入的新标签数」（toAdd 已去重、已排除已存在的），
    // 所以重复添加同一个标签不会触发上限。
    //
    // 与 replaceTags 同一语义「限制增长、不限制存量」：
    // 老版本允许 8 个标签，老文件上可能已有 6~8 个。
    // 这类文件追加新标签是「增长」，要拦；但 replaceTags 的整体替换
    // 只要数量不增加就得放行（否则用户连改个字都做不到）。
    // 所以这里的判定是「新增后是否超过 max(上限, 已有数量)」。
    const int nLimit = qMax(MAX_TAGS_PER_FILE, existing.count());
    if (existing.count() + toAdd.count() > nLimit) {
        qWarning() << "标签数量超过上限" << nLimit << "个，拒绝追加:" << filePath
                   << "已有" << existing.count() << "个，本次新增" << toAdd.count() << "个";
        return false;
    }

    // 兼容旧标签：它们的内容为空，会排在所有带顺序号的标签之后。
    // 如果直接给新标签写 existing.size()，新标签会排到旧标签前面（看起来不是“追加”）。
    // 这里先给旧标签补上顺序号（只改内容，不删除任何流），再把新标签接在最后。
    QStringList legacyTags;
    int nMaxOrder = -1;
    for (const QString &sName : existing) {
        QString sContent;
        int nOrder = -1;
        if (readStreamHeader(filePath, sName, sContent, 16) && !sContent.isEmpty()) {
            bool bOk = false;
            const int nValue = sContent.toInt(&bOk);
            if (bOk && nValue >= 0)
                nOrder = nValue;
        }
        if (nOrder >= 0)
            nMaxOrder = qMax(nMaxOrder, nOrder);
        else
            legacyTags << sName;
    }
    bool bOk = true;
    for (const QString &sLegacy : legacyTags) {
        // 写入失败则不要占用这个序号（旧标签本身仍在，只是继续排在末尾）
        if (!writeADSFileInternal(filePath, sLegacy, QString::number(++nMaxOrder), true)) {
            --nMaxOrder;
            bOk = false;
        }
    }

    QStringList finalNames = existing;
    int nOrder = nMaxOrder + 1;
    for (const QString &sTag : toAdd) {
        if (!writeADSFileInternal(filePath, sTag, QString::number(nOrder))) {
            qWarning() << "追加标签失败（已有标签未受影响）:" << filePath << sTag;
            bOk = false;
            continue;
        }
        finalNames << sTag;
        ++nOrder;
    }

    // 无论是否完全成功，都把当前实际存在的标签写入归属清单：
    // 这样下次操作就不会再碰第三方空流。
    if (!writeOwnedTagNames(filePath, finalNames))
        bOk = false;

    timeGuard.captureCurrentTimes();
    return bOk;
}

/**
 ** 把文件上的某个标签改名（保留它在标签序列中的位置）。
 ** 用于【标签库】重命名后"同时改文件上的标签"这个选项。
 ** 文件上本来就没有这个标签时返回 true（视为无需处理）。
 **/
bool ADSOperation::renameTag(const QString &filePath, const QString &sOldTag, const QString &sNewTag)
{
    if (filePath.isEmpty() || sOldTag.trimmed().isEmpty())
        return false;
    const QString sNew = sanitizeTagName(sNewTag);
    if (sNew.isEmpty())
        return false;

    const QStringList existing = listADSTagsInOrder(filePath);
    QStringList qLNew;
    bool bFound = false;
    for (const QString &sTag : existing) {
        if (sTag.compare(sOldTag, Qt::CaseInsensitive) == 0) {
            bFound = true;
            if (!qLNew.contains(sNew))
                qLNew << sNew;
            continue;
        }
        qLNew << sTag;
    }
    if (!bFound)
        return true;
    return replaceTags(filePath, qLNew);
}

/**
 ** 从文件上移除某个标签（保留其余标签的顺序）。
 ** 用于【标签库】删除标签时"同时从文件移除"这个选项。
 ** 文件上本来就没有这个标签时返回 true。
 **/
bool ADSOperation::removeTag(const QString &filePath, const QString &sTag)
{
    if (isFileReadOnly(filePath)) {
        // 只读文件无法打开可写 ADS 流；不改动用户文件属性，直接拒绝并让界面提示。
        qWarning() << "文件是只读的，无法写入标签（请先取消只读属性）:" << filePath;
        return false;
    }
    if (filePath.isEmpty() || sTag.trimmed().isEmpty())
        return false;

    const QStringList existing = listADSTagsInOrder(filePath);
    QStringList qLNew;
    bool bFound = false;
    for (const QString &sTagOfFile : existing) {
        if (sTagOfFile.compare(sTag, Qt::CaseInsensitive) == 0) {
            bFound = true;
            continue;
        }
        qLNew << sTagOfFile;
    }
    if (!bFound)
        return true;
    return replaceTags(filePath, qLNew);
}

// 根据标签和标签的逻辑关系，判断给定的文件是否是目标文件
bool ADSOperation::isHostFile(const QString &sFilePath, const QList<QSet<QString>> &qLLabelGroups, labelLogic logic)
{
    // 匹配规则统一在 SearchMatch 里实现（缓存查询用的是同一份），这里只负责把标签拿出来。
    // listADSFileName 已经过滤掉第三方 ADS，只保留 FileMarker 自己的标签。
    const QStringList adsNames = listADSFileName(sFilePath);
    if (adsNames.isEmpty())
        return false;

    QSet<QString> setAdsNames;
    for (const QString &sName : adsNames)
        setAdsNames.insert(sName);

    return SearchMatch::matchesFileLabels(setAdsNames, qLLabelGroups, logic);
}

bool ADSOperation::isFileReadOnly(const QString &filePath)
{
    if (filePath.isEmpty())
        return false;
    const DWORD nAttrs = ::GetFileAttributesW(win32APIPath(filePath).c_str());
    return nAttrs != INVALID_FILE_ATTRIBUTES && (nAttrs & FILE_ATTRIBUTE_READONLY) != 0;
}

QString ADSOperation::writeFailureReason(const QString &filePath)
{
    if (!QFileInfo::exists(filePath))
        return QCoreApplication::translate("ADSOperation", "文件不存在");
    if (isFileReadOnly(filePath))
        return QCoreApplication::translate("ADSOperation", "文件是只读的（请先取消「只读」属性）");
    return QCoreApplication::translate("ADSOperation", "文件被占用或权限不足");
}
