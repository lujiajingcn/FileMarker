#include "common.h"

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QObject>
#include <QRegularExpression>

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

bool parseAiWarmupResult(const QString &sOutput, QString *psError)
{
    // 脚本输出里可能混着别的行（stderr 的日志等），
    // 找到第一个能解析成 JSON 对象的那行。
    QJsonObject oResult;
    const QStringList lstLines = sOutput.split(QRegularExpression(QStringLiteral("[\r\n]+")),
                                              Qt::SkipEmptyParts);
    for (const QString &sLine : lstLines) {
        const QString sTrim = sLine.trimmed();
        if (!sTrim.startsWith(QLatin1Char('{')))
            continue;
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(sTrim.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && doc.isObject()) {
            oResult = doc.object();
            break;
        }
    }

    if (oResult.isEmpty()) {
        if (psError != nullptr)
            *psError = QObject::tr("预热没有返回结果（脚本输出：%1）")
                           .arg(sOutput.trimmed().left(200));
        return false;
    }
    if (!oResult.value(QStringLiteral("ok")).toBool()) {
        if (psError != nullptr) {
            const QString sErr = oResult.value(QStringLiteral("error")).toString();
            *psError = sErr.isEmpty() ? QObject::tr("预热失败（脚本未说明原因）") : sErr;
        }
        return false;
    }
    return true;
}
