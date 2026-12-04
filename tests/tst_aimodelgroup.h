#ifndef TST_AIMODELGROUP_H
#define TST_AIMODELGROUP_H

#include <QtTest>

/**
 * AI 打标「按模型分组」的单元测试。
 *
 * 背景：本地 Ollama 的文本模型与视觉模型是两个不同模型，
 * 每个冷加载实测 200~300 秒，且本机 16GB 装不下两个 7B 模型同时驻留。
 * 所以打标必须「先用一个模型处理完它能处理的所有文件，再换下一个」。
 *
 * 这个测试盯住三件事：
 *   1) 分类正确（哪些文件归文本组、哪些归图片组）；
 *   2) 顺序正确（先文本组、后图片组）；
 *   3) 不支持的类型被单独分出来（不占模型、不启动 Python）。
 */
class TstAiModelGroup : public QObject
{
    Q_OBJECT

private slots:
    void classifyTextFiles();
    void classifyImageFiles();
    void classifyUnsupportedFiles();
    void groupsOrderIsTextFirstThenImage();
    void groupsSkipUnsupportedFiles();
    void groupsHandleEmptyAndSingleType();
    void groupsKeepRelativeOrderWithinGroup();

    // ---- 预热结果的正确判定（不能只看进程退出码）----
    void warmupResultParsesSuccess();
    void warmupResultDetectsFailure();
    void warmupResultIgnoresNonJsonLines();
    void warmupResultHandlesMissingOutput();
};

#endif // TST_AIMODELGROUP_H
