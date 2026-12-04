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

// ============ 预热结果的正确判定 ============
// 脚本 --warmup 失败时依然输出 JSON 并以 0 退出，
// 只看进程退出码会把「预热失败」当成「预热成功」。

void TstAiModelGroup::warmupResultParsesSuccess()
{
    QString sErr;
    // 实测脚本成功时的真实输出
    QVERIFY(parseAiWarmupResult(
        QStringLiteral("{\"ok\": true, \"model\": \"qwen2.5vl:7b\", \"seconds\": 215.6}"),
        &sErr));
    QVERIFY(sErr.isEmpty());
}

void TstAiModelGroup::warmupResultDetectsFailure()
{
    QString sErr;
    // 实测脚本失败时的真实输出（服务端加载超时）
    // ⚠️ 这个用例是「预热失败被误报成已就绪」那个 bug 的回归测试
    QVERIFY(!parseAiWarmupResult(
        QStringLiteral("{\"ok\": false, \"model\": \"qwen2.5:7b\", "
                       "\"error\": \"Ollama \\u8fd4\\u56de HTTP 500: timed out waiting\"}"),
        &sErr));
    QVERIFY(!sErr.isEmpty());
    QVERIFY(sErr.contains(QStringLiteral("timed out waiting")));

    // 有 error 字段但没有 ok 字段 -> 也算失败（别默认当成成功）
    sErr.clear();
    QVERIFY(!parseAiWarmupResult(QStringLiteral("{\"error\": \"boom\"}"), &sErr));
    QVERIFY(!sErr.isEmpty());
}

void TstAiModelGroup::warmupResultIgnoresNonJsonLines()
{
    QString sErr;
    // stdout 里混着别的行（日志、进度），要能找到那行 JSON
    const QString sMixed = QStringLiteral(
        "模型 qwen2.5:7b 未驻留，正在加载（最多 600 秒）…\n"
        "some other noise\n"
        "{\"ok\": true, \"model\": \"qwen2.5:7b\", \"seconds\": 12.3}\n"
        "trailing line\n");
    QVERIFY(parseAiWarmupResult(sMixed, &sErr));

    // 混着别的行、且 JSON 表示失败
    const QString sMixedFail = QStringLiteral(
        "loading...\n"
        "{\"ok\": false, \"model\": \"x\", \"error\": \"内存不足\"}\n");
    sErr.clear();
    QVERIFY(!parseAiWarmupResult(sMixedFail, &sErr));
    QVERIFY(sErr.contains(QStringLiteral("内存不足")));
}

void TstAiModelGroup::warmupResultHandlesMissingOutput()
{
    QString sErr;
    // 没有任何 JSON -> 失败，且错误信息要说清楚（不能当成成功）
    QVERIFY(!parseAiWarmupResult(QStringLiteral(""), &sErr));
    QVERIFY(!sErr.isEmpty());
    QVERIFY(!parseAiWarmupResult(QStringLiteral("进程被杀了\n"), &sErr));
    QVERIFY(!sErr.isEmpty());
}
