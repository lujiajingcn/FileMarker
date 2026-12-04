#include "tst_aimodelgroup.h"

#include "common.h"

void TstAiModelGroup::classifyTextFiles()
{
    // 与脚本 extract_and_tag.py 的 TEXT_EXTS 一致
    const QStringList lstText = {
        QStringLiteral("a.txt"), QStringLiteral("a.csv"),
        QStringLiteral("a.json"), QStringLiteral("a.xml"),
        QStringLiteral("a.log"), QStringLiteral("a.md"),
        QStringLiteral("a.pdf"), QStringLiteral("a.docx")};
    for (const QString &s : lstText)
        QCOMPARE(classifyAiFile(s), AiGroupText);

    // 大写扩展名也要认
    QCOMPARE(classifyAiFile(QStringLiteral("A.TXT")), AiGroupText);
    QCOMPARE(classifyAiFile(QStringLiteral("A.PDF")), AiGroupText);
}

void TstAiModelGroup::classifyImageFiles()
{
    const QStringList lstImage = {
        QStringLiteral("a.png"), QStringLiteral("a.jpg"), QStringLiteral("a.jpeg")};
    for (const QString &s : lstImage)
        QCOMPARE(classifyAiFile(s), AiGroupImage);

    QCOMPARE(classifyAiFile(QStringLiteral("A.JPG")), AiGroupImage);
}

void TstAiModelGroup::classifyUnsupportedFiles()
{
    const QStringList lstBad = {
        QStringLiteral("a.mp4"), QStringLiteral("a.mobi"),
        QStringLiteral("a.epub"), QStringLiteral("a.zip"),
        QStringLiteral("a.exe"), QStringLiteral("noext")};
    for (const QString &s : lstBad)
        QCOMPARE(classifyAiFile(s), AiGroupUnsupported);
}

void TstAiModelGroup::groupsOrderIsTextFirstThenImage()
{
    // 故意把图片放在最前面 —— 分组后必须文本组在前、图片组在后
    QStringList files;
    files << QStringLiteral("1.png") << QStringLiteral("2.txt")
          << QStringLiteral("3.jpg") << QStringLiteral("4.pdf");

    QStringList skipped;
    const QList<AiModelGroup> groups = buildAiModelGroups(files, QStringLiteral("qwen2.5:7b"),
                                                          QStringLiteral("qwen2.5vl:7b"),
                                                          &skipped);

    QCOMPARE(groups.size(), 2);
    // 顺序：文本组在前
    QCOMPARE(groups.at(0).sModel, QStringLiteral("qwen2.5:7b"));
    QCOMPARE(groups.at(0).qLFiles.size(), 2);
    QCOMPARE(groups.at(0).qLFiles.at(0), QStringLiteral("2.txt"));
    QCOMPARE(groups.at(0).qLFiles.at(1), QStringLiteral("4.pdf"));
    // 图片组在后
    QCOMPARE(groups.at(1).sModel, QStringLiteral("qwen2.5vl:7b"));
    QCOMPARE(groups.at(1).qLFiles.size(), 2);
    QCOMPARE(groups.at(1).qLFiles.at(0), QStringLiteral("1.png"));
    QCOMPARE(groups.at(1).qLFiles.at(1), QStringLiteral("3.jpg"));
    QVERIFY(skipped.isEmpty());
}

void TstAiModelGroup::groupsSkipUnsupportedFiles()
{
    QStringList files;
    files << QStringLiteral("a.txt") << QStringLiteral("b.mp4")
          << QStringLiteral("c.png") << QStringLiteral("d.epub");

    QStringList skipped;
    const QList<AiModelGroup> groups = buildAiModelGroups(files, QStringLiteral("t"),
                                                          QStringLiteral("v"), &skipped);

    // 不支持的类型单独分出来，不进任何模型组
    QCOMPARE(groups.size(), 2);
    QCOMPARE(groups.at(0).qLFiles.size(), 1);
    QCOMPARE(groups.at(1).qLFiles.size(), 1);
    QCOMPARE(skipped.size(), 2);
    QVERIFY(skipped.contains(QStringLiteral("b.mp4")));
    QVERIFY(skipped.contains(QStringLiteral("d.epub")));
}

void TstAiModelGroup::groupsHandleEmptyAndSingleType()
{
    QStringList skipped;
    // 空清单 -> 没有分组
    QVERIFY(buildAiModelGroups(QStringList(), QStringLiteral("t"), QStringLiteral("v"),
                               &skipped).isEmpty());
    QVERIFY(skipped.isEmpty());

    // 只有文本 -> 只有一组
    QStringList onlyText;
    onlyText << QStringLiteral("a.txt") << QStringLiteral("b.pdf");
    const QList<AiModelGroup> g1 = buildAiModelGroups(onlyText, QStringLiteral("t"),
                                                      QStringLiteral("v"), &skipped);
    QCOMPARE(g1.size(), 1);
    QCOMPARE(g1.at(0).sModel, QStringLiteral("t"));

    // 只有图片 -> 只有一组，且是图片组
    QStringList onlyImage;
    onlyImage << QStringLiteral("a.png");
    const QList<AiModelGroup> g2 = buildAiModelGroups(onlyImage, QStringLiteral("t"),
                                                      QStringLiteral("v"), &skipped);
    QCOMPARE(g2.size(), 1);
    QCOMPARE(g2.at(0).sModel, QStringLiteral("v"));

    // 全是不支持的类型 -> 没有分组，但都进了 skipped
    QStringList allBad;
    allBad << QStringLiteral("a.mp4");
    const QList<AiModelGroup> g3 = buildAiModelGroups(allBad, QStringLiteral("t"),
                                                      QStringLiteral("v"), &skipped);
    QVERIFY(g3.isEmpty());
    QCOMPARE(skipped.size(), 1);
}

void TstAiModelGroup::groupsKeepRelativeOrderWithinGroup()
{
    // 组内要保持用户清单里的相对顺序
    QStringList files;
    for (int i = 0; i < 10; ++i) {
        files << QStringLiteral("t%1.txt").arg(i);
        files << QStringLiteral("i%1.png").arg(i);
    }

    QStringList skipped;
    const QList<AiModelGroup> groups = buildAiModelGroups(files, QStringLiteral("t"),
                                                          QStringLiteral("v"), &skipped);
    QCOMPARE(groups.size(), 2);
    QCOMPARE(groups.at(0).qLFiles.size(), 10);
    QCOMPARE(groups.at(1).qLFiles.size(), 10);
    for (int i = 0; i < 10; ++i) {
        QCOMPARE(groups.at(0).qLFiles.at(i), QStringLiteral("t%1.txt").arg(i));
        QCOMPARE(groups.at(1).qLFiles.at(i), QStringLiteral("i%1.png").arg(i));
    }
}
