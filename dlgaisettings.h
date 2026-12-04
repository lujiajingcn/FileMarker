#ifndef DLGAISETTINGS_H
#define DLGAISETTINGS_H

#include <QDialog>

#include "aisettings.h"

class QComboBox;
class QLineEdit;
class QLabel;
class QPushButton;
class QRadioButton;
class QSpinBox;

/**
 * 【AI 打标设置】对话框：
 *   - 选择本地 Ollama 或云端 OpenAI 兼容 API；
 *   - 云端模式填写 Base URL / API Key / 文本模型 / 视觉模型；
 *   - 提供【测试连接】按钮（只发 1 个 token 的探测请求，费用可忽略）。
 */
class DlgAiSettings : public QDialog
{
    Q_OBJECT

public:
    explicit DlgAiSettings(QWidget *parent = nullptr);

    /** 确定后取回当前配置（点取消时调用方不要保存）。 */
    AiSettings settings() const;

private:
    void loadFrom(const AiSettings &a);
    void updateProviderUi();
    void applyApiTemplate(int index);
    void applyOllamaTemplate(int index);
    void testConnection();
    void warmupModels();
    /** 重启本机的 Ollama 服务，让服务端拿到新的 OLLAMA_LOAD_TIMEOUT / OLLAMA_KEEP_ALIVE。 */
    void restartOllamaService();
    bool validate(QString *psError) const;

    QRadioButton *m_rbOllama = nullptr;
    QRadioButton *m_rbApi = nullptr;

    // 本地 Ollama：选模型模板自动填两个模型；两个模型框仍可手动改。
    QComboBox *m_ollamaTemplate = nullptr;
    QComboBox *m_ollamaTextModel = nullptr;
    QComboBox *m_ollamaImageModel = nullptr;
    // 模型存放目录：留空 = 自动解析（便携包 ai/models → 已有模型的目录 → AppData）。
    QLineEdit *m_ollamaModelsDir = nullptr;

    // 三者都是可编辑下拉框：既有模板可快速选，也能手动填写任意 OpenAI 兼容地址/模型。
    QComboBox *m_apiBase = nullptr;
    QLineEdit  *m_apiKey = nullptr;
    QLineEdit  *m_apiProxy = nullptr;
    QComboBox *m_apiTextModel = nullptr;
    QComboBox *m_apiImageModel = nullptr;

    QSpinBox  *m_timeout = nullptr;
    QSpinBox  *m_loadTimeout = nullptr;
    QPushButton *m_btnWarmup = nullptr;
    QPushButton *m_btnRestartOllama = nullptr;
    QLabel    *m_testResult = nullptr;
    QLabel    *m_warmupResult = nullptr;
    QLabel    *m_restartResult = nullptr;

    AiSettings m_loaded;
};

#endif   // DLGAISETTINGS_H
