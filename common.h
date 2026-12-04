#ifndef COMMON_H
#define COMMON_H

#include <QString>
#include <QStringList>
#include <QList>

#define ADS_TAIL ":$DATA"

enum labelLogic{
    AND,
    OR
};

// 浏览器下载文件时 Windows 自己写的流，不是标签：既不显示也不删除。
#define FILTER_TAG "Zone.Identifier"

// FileMarker 自己的“标签归属清单”流：列出本程序写入的标签名。
// 有它时只信任清单里的名字，0 字节第三方 ADS 不会被误删/误判。
#define FM_TAG_MARKER "FileMarker.Owned"

#define NEW_LABEL_NAME "新标签"

// 从【标签库】把标签拖到文件列表时用的 MIME 类型（内容是若干行标签名）
#define MIME_FILEMARKER_LABEL "application/x-filemarker-label"
#define MIME_FILEMARKER_FILES "application/x-filemarker-files"   // 拖拽中的文件列表（\n 分隔）

extern QString g_sAppDir;

#define SEARCH_CONFIG_FILE "config.ini"
#define LABEL_FILE "labels.xml"
#define LOG_FILE "FileMarker.log"

#define LABEL_NAME_AI "AI自动生成的标签"

// 本地 Ollama 模型目录不再写死（原来固定 E:/models，对便携分发很不友好）。
// 现在由 Utility::resolveOllamaModelsDir() 按以下优先级解析：
//   用户设置里指定 → 便携包 ai/models（已有模型时）→ E:/models（已有模型时，兼容老用户）
//   → 便携包 ai/models（新建）→ E:/models（新建）→ %LOCALAPPDATA%/FileMarker/models
// 对应的环境变量名仍是 OLLAMA_MODELS。

// 「当前目录标签」面板一次最多统计多少个文件：超过这个数只统计前 N 个，
// 并在状态栏提示用户。扫描是分片跑的（每片 15ms），所以这个值只影响
// "面板数据多久齐全/多完整"，不影响界面响应 —— 可以放心调大。
#define LABEL_SCAN_MAX_FILES 20000

// 缩略图模式的尺寸档位（图标边长，逻辑像素）
#define ICON_SIZE_SMALL 96
#define ICON_SIZE_MEDIUM 128
#define ICON_SIZE_LARGE 192

// 格子的横向余量只留一点点：文件名和标签都在图标下方排版，横向不需要留太多，
// 否则一格比图标宽出一大截，右侧会空出一条大尾巴（资源管理器的格子就贴着图标）。
#define THUMB_GRID_HMARGIN 36
// 纵向要留出文件名（最多两行）+ 标签 chip（最多两行）的高度
#define THUMB_GRID_VMARGIN 88

#define ICON_SIZE ICON_SIZE_MEDIUM  // 以缩略图方式显示文件时的默认图标大小
#define GRID_SIZE (ICON_SIZE + THUMB_GRID_HMARGIN)  // 缩略图模式的默认格子宽度（高度见 THUMB_GRID_VMARGIN）

typedef QMap<QString, QStringList> FILE_TAGS;   // 文件和该文件的标签

// ============================================================
// AI 打标：按「用哪个模型」分组
// ============================================================
/** 一个模型分组：本地 Ollama 的文本模型与视觉模型是两个不同模型，
 *  每个冷加载实测 200~300 秒，且本机 16GB 装不下两个 7B 模型同时驻留。
 *  按文件清单顺序混着处理会让模型在两组之间反复切换、反复冷加载。 */
struct AiModelGroup
{
    QString     sLabel;      // 显示用分组名（"文本类文件" / "图片文件"）
    QString     sModel;      // 该组用的模型名
    QStringList qLFiles;     // 该组的文件（保持原始相对顺序）
};

/** AI 打标支持的文件类型分类 */
enum AiFileGroup {
    AiGroupUnsupported = 0,  // 不支持 AI 打标（mp4/mobi/epub/zip…）
    AiGroupText = 1,         // 文本类：txt/csv/json/xml/log/md/pdf/docx
    AiGroupImage = 2         // 图片类：png/jpg/jpeg
};

/** 判断文件属于哪一组（与脚本 file_kind() 的分类保持一致）。 */
AiFileGroup classifyAiFile(const QString &sFilePath);

/**
 * 把文件按「用哪个模型」分组，返回按处理顺序排列的分组列表。
 *
 * 顺序固定为：先文本组、后图片组 —— 每个模型只冷加载一次，
 * 把该模型能处理的文件一次处理完，再切换到下一个模型。
 *
 * @param qLFiles    待处理的文件清单
 * @param sTextModel 文本模型名（写入第一组的 sModel）
 * @param sImageModel视觉模型名（写入第二组的 sModel）
 * @param qLSkipped  出参：不支持 AI 打标的文件（调用方负责计数与提示）
 */
QList<AiModelGroup> buildAiModelGroups(const QStringList &qLFiles,
                                        const QString &sTextModel,
                                        const QString &sImageModel,
                                        QStringList *qLSkipped);

/**
 * 解析脚本 --warmup 的输出，判断预热是否真的成功。
 *
 * 为什么需要单独一个函数：**不能只看进程退出码**。
 * 脚本预热失败时（比如服务端加载超时）依然输出
 * {"ok": false, "model": ..., "error": ...} 并以 0 退出 ——
 * 只看退出码会把「预热失败」当成「预热成功」，
 * 界面上就会出现「{"ok": false...}」后面紧跟「模型已就绪」的矛盾输出。
 *
 * @param sOutput  脚本 stdout+stderr 的合并内容（可能混着别的行）
 * @param psError  非空时，失败原因写进去（脚本给的原始错误信息）
 * @return true = 预热成功
 */
bool parseAiWarmupResult(const QString &sOutput, QString *psError);

#endif // COMMON_H
