#include "tst_adsoperation.h"

#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "adsoperation.h"
#include "common.h"

void TstAdsOperation::initTestCase()
{
    QVERIFY2(m_tempDir.isValid(), "无法创建临时目录");
}

void TstAdsOperation::cleanupTestCase()
{
    // QTemporaryDir 析构时自动删除
}

QString TstAdsOperation::makeTempFile(const QString &sName)
{
    const QString sPath = QDir(m_tempDir.path()).filePath(sName);
    QFile file(sPath);
    if (file.open(QIODevice::WriteOnly)) {
        file.write("test");
        file.close();
    }
    return sPath;
}

void TstAdsOperation::writeAndReadTagsKeepOrder()
{
    const QString sFile = makeTempFile("order.txt");
    const QStringList qLWrite = QStringList() << QStringLiteral("乙") << QStringLiteral("甲")
                                              << QStringLiteral("丙");
    QVERIFY(ADSOperation::replaceTags(sFile, qLWrite));

    // 写入顺序要能读回来（NTFS 枚举流是按流名排序的，顺序号存在流内容里）
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile), qLWrite);
}

void TstAdsOperation::appendTagsDedup()
{
    const QString sFile = makeTempFile("append.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList() << QStringLiteral("一")));
    QVERIFY(ADSOperation::appendTags(sFile, QStringList()
                                               << QStringLiteral("二") << QStringLiteral("一")));

    const QStringList qLExpect = QStringList() << QStringLiteral("一") << QStringLiteral("二");
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile), qLExpect);
}

void TstAdsOperation::renameTagKeepsOrder()
{
    const QString sFile = makeTempFile("rename.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()
                                               << QStringLiteral("旧名") << QStringLiteral("另一个")));
    QVERIFY(ADSOperation::renameTag(sFile, QStringLiteral("旧名"), QStringLiteral("新名")));

    const QStringList qLExpect = QStringList() << QStringLiteral("新名") << QStringLiteral("另一个");
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile), qLExpect);

    // 文件上没有这个标签时视为成功（标签库改名后同步到文件时可以放心调用）
    QVERIFY(ADSOperation::renameTag(sFile, QStringLiteral("不存在"), QStringLiteral("随便")));
}

void TstAdsOperation::removeTagKeepsOthers()
{
    const QString sFile = makeTempFile("remove.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()
                                               << QStringLiteral("保留A") << QStringLiteral("删掉")
                                               << QStringLiteral("保留B")));
    QVERIFY(ADSOperation::removeTag(sFile, QStringLiteral("删掉")));

    const QStringList qLExpect = QStringList() << QStringLiteral("保留A") << QStringLiteral("保留B");
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile), qLExpect);
}

void TstAdsOperation::removingLastTagRemovesManifest()
{
    const QString sFile = makeTempFile("lasttag.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList() << QStringLiteral("唯一")));
    QVERIFY(ADSOperation::removeTag(sFile, QStringLiteral("唯一")));

    QVERIFY(ADSOperation::listADSTagsInOrder(sFile).isEmpty());
    // 没有标签时归属清单也没有存在的意义，应一并删除
    QVERIFY(!QFile::exists(sFile + QStringLiteral(":") + QString::fromLatin1(FM_TAG_MARKER)));
}

void TstAdsOperation::thirdPartyStreamIsPreserved()
{
    const QString sFile = makeTempFile("thirdparty.txt");
    // 模拟 Windows 自己写的 Zone.Identifier 流
    QFile zone(sFile + QStringLiteral(":") + QString::fromLatin1(FILTER_TAG));
    QVERIFY(zone.open(QIODevice::WriteOnly));
    zone.write("[ZoneTransfer]\r\nZoneId=3\r\n");
    zone.close();

    QVERIFY(ADSOperation::replaceTags(sFile, QStringList() << QStringLiteral("标签一")));
    QVERIFY(ADSOperation::deleteADSFiles(sFile));

    QVERIFY(QFile::exists(sFile + QStringLiteral(":") + QString::fromLatin1(FILTER_TAG)));
    QVERIFY(ADSOperation::listADSTagsInOrder(sFile).isEmpty());
}

void TstAdsOperation::deleteAllOnlyRemovesOurTags()
{
    const QString sFile = makeTempFile("deleteall.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()
                                               << QStringLiteral("A") << QStringLiteral("B")));
    QVERIFY(ADSOperation::deleteADSFiles(sFile));
    QVERIFY(ADSOperation::listADSTagsInOrder(sFile).isEmpty());
}

void TstAdsOperation::emptyFileHasNoTags()
{
    const QString sFile = makeTempFile("empty.txt");
    QVERIFY(ADSOperation::listADSTagsInOrder(sFile).isEmpty());
}

// 撤销"打标签"就是拿空列表覆盖回去，必须真的把标签和清单都删掉
void TstAdsOperation::replaceTagsWithEmptyListClearsAll()
{
    const QString sFile = makeTempFile("clearviaempty.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()
                                               << QStringLiteral("X") << QStringLiteral("Y")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).size(), 2);

    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()));
    QVERIFY(ADSOperation::listADSTagsInOrder(sFile).isEmpty());
    QVERIFY(!QFile::exists(sFile + QStringLiteral(":") + QString::fromLatin1(FM_TAG_MARKER)));
}

// ============ 标签数量上限（每个文件最多 MAX_TAGS_PER_FILE 个）============

// 一次性写入超过上限的标签必须被拒绝，且不能留下半截数据
void TstAdsOperation::replaceTagsRejectsOverLimit()
{
    const QString sFile = makeTempFile("overlimit.txt");
    QStringList qLTooMany;
    for (int i = 0; i < ADSOperation::MAX_TAGS_PER_FILE + 1; ++i)
        qLTooMany << QStringLiteral("标签%1").arg(i);

    QVERIFY(!ADSOperation::replaceTags(sFile, qLTooMany));
    // 拒绝时不应该写入任何标签（不能是「写了 5 个」）
    QVERIFY(ADSOperation::listADSTagsInOrder(sFile).isEmpty());

    // 正好等于上限要能写成功
    const QStringList qLJustRight = qLTooMany.mid(0, ADSOperation::MAX_TAGS_PER_FILE);
    QVERIFY(ADSOperation::replaceTags(sFile, qLJustRight));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).size(), ADSOperation::MAX_TAGS_PER_FILE);
}

// 追加时要把「已有标签 + 新增标签」一起算进上限
void TstAdsOperation::appendTagsRejectsOverLimit()
{
    const QString sFile = makeTempFile("appendlimit.txt");
    QStringList qLFirst;
    for (int i = 0; i < ADSOperation::MAX_TAGS_PER_FILE; ++i)
        qLFirst << QStringLiteral("已有%1").arg(i);
    QVERIFY(ADSOperation::replaceTags(sFile, qLFirst));

    // 已经到上限，再加一个要被拒绝，且原有标签不能丢
    QVERIFY(!ADSOperation::appendTags(sFile, QStringList() << QStringLiteral("再多一个")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile), qLFirst);

    // 追加重复的已有标签不算「新增」，不应触发上限
    QVERIFY(ADSOperation::appendTags(sFile, QStringList() << qLFirst.first()));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile), qLFirst);
}

// 上限不能妨碍「减少」标签：删标签、改名都应照常工作
void TstAdsOperation::limitDoesNotBlockShrinkAndDedup()
{
    const QString sFile = makeTempFile("shrink.txt");
    QStringList qLFull;
    for (int i = 0; i < ADSOperation::MAX_TAGS_PER_FILE; ++i)
        qLFull << QStringLiteral("标签%1").arg(i);
    QVERIFY(ADSOperation::replaceTags(sFile, qLFull));

    // 改名是等量替换，必须允许
    QVERIFY(ADSOperation::renameTag(sFile, qLFull.first(), QStringLiteral("改名了")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), ADSOperation::MAX_TAGS_PER_FILE);

    // 删掉一个后空了额度，可以再补一个
    QVERIFY(ADSOperation::removeTag(sFile, QStringLiteral("改名了")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), ADSOperation::MAX_TAGS_PER_FILE - 1);
    QVERIFY(ADSOperation::appendTags(sFile, QStringList() << QStringLiteral("补一个")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), ADSOperation::MAX_TAGS_PER_FILE);
}

// remainingTagCount 要反映文件上已有的标签数
void TstAdsOperation::remainingTagCountReflectsExisting()
{
    const QString sFile = makeTempFile("remaining.txt");
    QCOMPARE(ADSOperation::remainingTagCount(sFile), ADSOperation::MAX_TAGS_PER_FILE);

    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()
                                               << QStringLiteral("一") << QStringLiteral("二")));
    QCOMPARE(ADSOperation::remainingTagCount(sFile), ADSOperation::MAX_TAGS_PER_FILE - 2);
}

// 老版本允许 8 个标签，老文件上可能已经有 6 个。
// 上限要「限制增长」而不是「限制存量」——否则用户连删减都做不到。
void TstAdsOperation::limitBlocksGrowthNotStock()
{
    const QString sFile = makeTempFile("legacy.txt");

    // 造出「历史数据」：绕过 replaceTags 的上限，直接写 6 个 ADS 流。
    // （老版本允许 8 个，用户的老文件上就是这种状态。）
    const int nLegacy = ADSOperation::MAX_TAGS_PER_FILE + 1;
    for (int i = 0; i < nLegacy; ++i) {
        QFile f(sFile + QStringLiteral(":") + QStringLiteral("旧标签%1").arg(i));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QString::number(i).toUtf8());   // 顺序号
        f.close();
    }
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), nLegacy);

    // 老文件超上限时：不能「再增加」，但必须能「不增加地」整体替换
    // ——否则用户在编辑框里改个字都保存不了（编辑是整体替换）。
    QStringList qLSame = ADSOperation::listADSTagsInOrder(sFile);
    QVERIFY(ADSOperation::replaceTags(sFile, qLSame));      // 数量不变，放行
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), nLegacy);

    // 比原来更多则拒绝
    qLSame << QStringLiteral("又多一个");
    QVERIFY(!ADSOperation::replaceTags(sFile, qLSame));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), nLegacy);

    // 追加也算增长 —— 拒绝，且原有标签一个不少
    QVERIFY(!ADSOperation::appendTags(sFile, QStringList() << QStringLiteral("再追加")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), nLegacy);

    // 删一个（减少）必须放行 —— 用户要靠这个把存量降到上限内
    const QString sFirst = ADSOperation::listADSTagsInOrder(sFile).first();
    QVERIFY(ADSOperation::removeTag(sFile, sFirst));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), nLegacy - 1);

    // 现在有 5 个（正好等于上限），再追加 1 个仍是「增长」-> 拒绝
    QVERIFY(!ADSOperation::appendTags(sFile, QStringList() << QStringLiteral("补一个")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), nLegacy - 1);

    // 再删一个降到 4 个，就能补回来了（补回后仍是 5 个 = 上限）
    const QString sSecond = ADSOperation::listADSTagsInOrder(sFile).first();
    QVERIFY(ADSOperation::removeTag(sFile, sSecond));
    QVERIFY(ADSOperation::appendTags(sFile, QStringList() << QStringLiteral("补一个")));
    QCOMPARE(ADSOperation::listADSTagsInOrder(sFile).count(), ADSOperation::MAX_TAGS_PER_FILE);
}

// wouldExceedLimit 用于界面提前拦截，语义要与底层一致
void TstAdsOperation::wouldExceedLimitDetects()
{
    const QString sFile = makeTempFile("wouldexceed.txt");
    QVERIFY(ADSOperation::replaceTags(sFile, QStringList()
                                               << QStringLiteral("一") << QStringLiteral("二")));

    // 已有 2 个，上限 5：加 3 个刚好可以
    QVERIFY(!ADSOperation::wouldExceedLimit(sFile, ADSOperation::MAX_TAGS_PER_FILE - 2));
    // 加 4 个就超了
    QVERIFY(ADSOperation::wouldExceedLimit(sFile, ADSOperation::MAX_TAGS_PER_FILE - 1));
    // 加 0 个不算超
    QVERIFY(!ADSOperation::wouldExceedLimit(sFile, 0));
}

