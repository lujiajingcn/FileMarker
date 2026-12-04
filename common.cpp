#include "common.h"

#include <QFileInfo>
#include <QObject>

QString g_sAppDir;

// ============================================================
// AI 打标：按「用哪个模型」分组
// ============================================================
AiFileGroup classifyAiFile(const QString &sFilePath)
{
    // 与脚本 extract_and_tag.py 的 file_kind() / TEXT_EXTS / IMAGE_EXTS 保持一致。
    // 两边不一致会出现「C++ 认为该用视觉模型、脚本却用文本模型」，
    // 分组就分错了，模型会被换来换去。
    static const QStringList sTextExts = {
        QStringLiteral("txt"), QStringLiteral("csv"), QStringLiteral("json"),
        QStringLiteral("xml"), QStringLiteral("log"), QStringLiteral("md"),
        QStringLiteral("pdf"), QStringLiteral("docx"),
    };
    static const QStringList sImageExts = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
    };
    const QString sSuffix = QFileInfo(sFilePath).suffix().toLower();
    if (sImageExts.contains(sSuffix))
        return AiGroupImage;
    if (sTextExts.contains(sSuffix))
        return AiGroupText;
    return AiGroupUnsupported;
}

QList<AiModelGroup> buildAiModelGroups(const QStringList &qLFiles,
                                        const QString &sTextModel,
                                        const QString &sImageModel,
                                        QStringList *qLSkipped)
{
    QList<AiModelGroup> groups;
    AiModelGroup gText;
    gText.sLabel = QObject::tr("文本类文件");
    gText.sModel = sTextModel;
    AiModelGroup gImage;
    gImage.sLabel = QObject::tr("图片文件");
    gImage.sModel = sImageModel;

    for (const QString &sFile : qLFiles) {
        switch (classifyAiFile(sFile)) {
        case AiGroupText:
            gText.qLFiles << sFile;
            break;
        case AiGroupImage:
            gImage.qLFiles << sFile;
            break;
        case AiGroupUnsupported:
            if (qLSkipped != nullptr)
                *qLSkipped << sFile;
            break;
        }
    }

    // 顺序固定：先文本、后图片。
    // 文本模型和视觉模型是不同的模型，每个冷加载 200~300 秒；
    // 先把一个模型能处理的文件一次处理完，再切换到下一个。
    if (!gText.qLFiles.isEmpty())
        groups << gText;
    if (!gImage.qLFiles.isEmpty())
        groups << gImage;
    return groups;
}
