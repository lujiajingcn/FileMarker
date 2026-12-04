#include "dlgaisettings.h"

#include "utility.h"

#include <QCoreApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QProcess>
#include <QProcessEnvironment>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QThread>
#include <QTimer>
#include <QNetworkProxy>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QVector>

#include <memory>
#include <utility>

namespace {

/** 把服务端返回体压缩成一行短的错误说明（不带任何请求头/Key）。 */
QString shortReply(const QByteArray &body)
{
    QString s = QString::fromUtf8(body).simplified();
    if (s.size() > 200)
        s = s.left(200) + QStringLiteral("…");
    return s;
}

/**
 * 云端服务商模板。模型列表只是常用建议，均可手动修改；
 * 列表之外的模型只要服务端兼容 OpenAI 协议也能用。
 */
struct ApiTemplate {
    QString     name;
    QString     base;
    QString     defaultText;
    QString     defaultImage;
    QStringList textModels;
    QStringList imageModels;
};

static const QVector<ApiTemplate> &apiTemplates()
{
    static const QVector<ApiTemplate> list = {
        { QStringLiteral("DeepSeek"), QStringLiteral("https://api.deepseek.com/v1"),
          QStringLiteral("deepseek-chat"), QStringLiteral("deepseek-flash"),
          { QStringLiteral("deepseek-chat"), QStringLiteral("deepseek-reasoner"),
            QStringLiteral("deepseek-flash") },
          { QStringLiteral("deepseek-flash") } },

        { QStringLiteral("阿里云百炼（通义千问）"),
          QStringLiteral("https://dashscope.aliyuncs.com/compatible-mode/v1"),
          QStringLiteral("qwen-plus"), QStringLiteral("qwen-vl-max"),
          { QStringLiteral("qwen-plus"), QStringLiteral("qwen-turbo"), QStringLiteral("qwen-max") },
          { QStringLiteral("qwen-vl-max"), QStringLiteral("qwen-vl-plus") } },

        { QStringLiteral("智谱 GLM"), QStringLiteral("https://open.bigmodel.cn/api/paas/v4"),
          QStringLiteral("glm-4-flash"), QStringLiteral("glm-4v-flash"),
          { QStringLiteral("glm-4-flash"), QStringLiteral("glm-4-plus") },
          { QStringLiteral("glm-4v-flash"), QStringLiteral("glm-4v-plus") } },

        { QStringLiteral("硅基流动 SiliconFlow"), QStringLiteral("https://api.siliconflow.cn/v1"),
          QStringLiteral("Qwen/Qwen2.5-7B-Instruct"),
          QStringLiteral("Qwen/Qwen2.5-VL-7B-Instruct"),
          { QStringLiteral("Qwen/Qwen2.5-7B-Instruct"), QStringLiteral("deepseek-ai/DeepSeek-V3") },
          { QStringLiteral("Qwen/Qwen2.5-VL-7B-Instruct") } },

        { QStringLiteral("OpenAI"), QStringLiteral("https://api.openai.com/v1"),
          QStringLiteral("gpt-4o-mini"), QStringLiteral("gpt-4o-mini"),
          { QStringLiteral("gpt-4o-mini"), QStringLiteral("gpt-4o") },
          { QStringLiteral("gpt-4o-mini"), QStringLiteral("gpt-4o") } },

        { QStringLiteral("本地 LM Studio"), QStringLiteral("http://localhost:1234/v1"),
          QString(), QString(),
          QStringList(), QStringList() },
    };
    return list;
}

/** 按 Base URL 反查模板；手动填写的地址找不到时返回 nullptr。 */
static const ApiTemplate *findApiTemplate(const QString &sBase)
{
    QString s = sBase.trimmed();
    while (s.endsWith(QLatin1Char('/')))
        s.chop(1);
    for (const ApiTemplate &t : apiTemplates()) {
        if (t.base.compare(s, Qt::CaseInsensitive) == 0)
            return &t;
    }
    return nullptr;
}

/**
 * 本地 Ollama 模型模板。选一个系列即自动填好文本/视觉模型候选；
 * 模型名均可手动修改（本地已 pull 的任意模型都能用）。
 */
struct OllamaTemplate {
    QString     name;
    QString     defaultText;
    QString     defaultImage;
    QStringList textModels;
    QStringList imageModels;
};

static const QVector<OllamaTemplate> &ollamaTemplates()
{
    static const QVector<OllamaTemplate> list = {
        { QStringLiteral("通义千问 Qwen2.5（推荐）"),
          QStringLiteral("qwen2.5:7b"), QStringLiteral("qwen2.5vl:7b"),
          { QStringLiteral("qwen2.5:7b"), QStringLiteral("qwen2.5:3b"),
            QStringLiteral("qwen2.5:14b"), QStringLiteral("qwen2.5:32b") },
          { QStringLiteral("qwen2.5vl:7b"), QStringLiteral("qwen2.5vl:3b"),
            QStringLiteral("qwen2.5vl:32b") } },

        { QStringLiteral("Qwen3 + Qwen2.5-VL"),
          QStringLiteral("qwen3:8b"), QStringLiteral("qwen2.5vl:7b"),
          { QStringLiteral("qwen3:8b"), QStringLiteral("qwen3:4b"),
            QStringLiteral("qwen3:14b"), QStringLiteral("qwen3:30b") },
          { QStringLiteral("qwen2.5vl:7b"), QStringLiteral("qwen2.5vl:3b"),
            QStringLiteral("qwen2.5vl:32b") } },

        { QStringLiteral("Llama 3.2"),
          QStringLiteral("llama3.2:3b"), QStringLiteral("llama3.2-vision:11b"),
          { QStringLiteral("llama3.2:3b"), QStringLiteral("llama3.2:1b") },
          { QStringLiteral("llama3.2-vision:11b"), QStringLiteral("llama3.2-vision:90b") } },

        { QStringLiteral("Gemma 3（文本与视觉同模型）"),
          QStringLiteral("gemma3:4b"), QStringLiteral("gemma3:4b"),
          { QStringLiteral("gemma3:1b"), QStringLiteral("gemma3:4b"),
            QStringLiteral("gemma3:12b"), QStringLiteral("gemma3:27b") },
          { QStringLiteral("gemma3:4b"), QStringLiteral("gemma3:12b"),
            QStringLiteral("gemma3:27b") } },

        { QStringLiteral("DeepSeek-R1 蒸馏 + Qwen2.5-VL"),
          QStringLiteral("deepseek-r1:7b"), QStringLiteral("qwen2.5vl:7b"),
          { QStringLiteral("deepseek-r1:7b"), QStringLiteral("deepseek-r1:8b"),
            QStringLiteral("deepseek-r1:14b"), QStringLiteral("deepseek-r1:32b") },
          { QStringLiteral("qwen2.5vl:7b"), QStringLiteral("qwen2.5vl:3b"),
            QStringLiteral("qwen2.5vl:32b") } },
    };
    return list;
}

/** 按已保存的模型名反查模板；自定义模型找不到时回退到第一个模板。 */
static int findOllamaTemplateIndex(const QString &sText, const QString &sImage)
{
    const QVector<OllamaTemplate> &list = ollamaTemplates();
    for (int i = 0; i < list.size(); ++i) {
        if (list.at(i).textModels.contains(sText, Qt::CaseInsensitive)
            || list.at(i).imageModels.contains(sImage, Qt::CaseInsensitive))
            return i;
    }
    return 0;
}

enum class ProbeState { Ok, Failed, Unavailable };

/**
 * 用 extract_and_tag.py 的 --probe 模式验证云端 API。
 * 这样【测试连接】与实际打标共用同一套 requests / 代理 / TLS 路径，
 * 避免以前「Qt 测试 200，但 Python 打标连不上」的假阳性。
 */
static ProbeState probeWithScript(const QString &sBase, const QString &sKey,
                                  const QString &sProxy, const QString &sModel,
                                  int nTimeout, QString *psDetail, QString *psError)
{
    const QString sScript = Utility::aiScriptPath();
    if (sScript.isEmpty()) {
        *psError = QCoreApplication::translate("DlgAiSettings", "找不到 extract_and_tag.py");
        return ProbeState::Unavailable;
    }

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove(QStringLiteral("PYTHONHOME"));
    env.remove(QStringLiteral("PYTHONPATH"));
    env.insert(QStringLiteral("FM_AI_PROVIDER"), QStringLiteral("api"));
    env.insert(QStringLiteral("FM_AI_API_BASE"), sBase);
    env.insert(QStringLiteral("FM_AI_API_KEY"), sKey);
    env.insert(QStringLiteral("FM_AI_TEXT_MODEL"), sModel);
    // 探测只发 1 个 token：把单次等待压到 5~30 秒，避免对话框长时间假死。
    env.insert(QStringLiteral("FM_AI_TIMEOUT"), QString::number(qBound(5, nTimeout, 30)));
    env.insert(QStringLiteral("FM_AI_PROBE"), QStringLiteral("1"));
    if (!sProxy.isEmpty())
        env.insert(QStringLiteral("FM_AI_API_PROXY"), sProxy);
    else
        env.remove(QStringLiteral("FM_AI_API_PROXY"));

    static const QStringList interpreters = { QStringLiteral("python"),
                                              QStringLiteral("python3"),
                                              QStringLiteral("py") };
    for (const QString &prog : interpreters) {
        QProcess proc;
        proc.setProcessEnvironment(env);
        proc.start(prog, QStringList() << sScript << QStringLiteral("--probe"));
        if (!proc.waitForStarted(3000)) {
            proc.close();
            continue;
        }

        QEventLoop loop;
        QTimer timer;
        timer.setSingleShot(true);
        QObject::connect(&proc, &QProcess::finished, &loop, &QEventLoop::quit);
        QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
        timer.start(45000);
        loop.exec();
        if (proc.state() != QProcess::NotRunning) {
            proc.kill();
            proc.waitForFinished(1000);
            *psError = QCoreApplication::translate("DlgAiSettings", "探测超时（45 秒）");
            return ProbeState::Failed;
        }

        const QByteArray out = proc.readAllStandardOutput();
        QJsonParseError perr;
        const QJsonDocument doc = QJsonDocument::fromJson(out, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            // 这个解释器可能缺 requests / 输出被别的库污染，换下一个解释器再试。
            continue;
        }
        const QJsonObject obj = doc.object();
        if (obj.value(QStringLiteral("ok")).toBool(false)) {
            *psDetail = QCoreApplication::translate("DlgAiSettings", "连接成功（HTTP 200，打标脚本实测 · %1）")
                            .arg(obj.value(QStringLiteral("host")).toString());
            return ProbeState::Ok;
        }
        const QString sMsg = obj.value(QStringLiteral("error")).toString();
        *psError = sMsg.isEmpty() ? QCoreApplication::translate("DlgAiSettings", "探测失败（脚本未返回原因）") : sMsg;
        return ProbeState::Failed;   // 脚本已明确报错，不要再换解释器掩盖问题
    }

    *psError = QCoreApplication::translate("DlgAiSettings", "未找到可用的 Python 解释器（python / python3 / py）");
    return ProbeState::Unavailable;
}

}   // namespace

DlgAiSettings::DlgAiSettings(QWidget *parent)
    : QDialog(parent)
{
    setWindowTitle(tr("AI 打标设置"));
    setMinimumWidth(620);

    auto *mainLayout = new QVBoxLayout(this);

    // ---------- 服务端选择 ----------
    auto *providerBox = new QGroupBox(tr("服务端"), this);
    auto *providerLayout = new QVBoxLayout(providerBox);
    m_rbOllama = new QRadioButton(tr("本地 Ollama（默认，需要下载模型）"), providerBox);
    m_rbApi = new QRadioButton(tr("云端 API（任意 OpenAI 兼容接口，不需要下载模型）"), providerBox);
    providerLayout->addWidget(m_rbOllama);
    providerLayout->addWidget(m_rbApi);
    mainLayout->addWidget(providerBox);

    // ---------- 本地 Ollama ----------
    auto *ollamaBox = new QGroupBox(tr("本地 Ollama"), this);
    auto *ollamaForm = new QFormLayout(ollamaBox);
    m_ollamaTemplate = new QComboBox(ollamaBox);
    for (const OllamaTemplate &t : ollamaTemplates()) {
        m_ollamaTemplate->addItem(t.name);
        m_ollamaTemplate->setItemData(m_ollamaTemplate->count() - 1,
                                      tr("文本：%1 / 视觉：%2").arg(t.defaultText, t.defaultImage),
                                      Qt::ToolTipRole);
    }
    connect(m_ollamaTemplate, QOverload<int>::of(&QComboBox::activated),
            this, &DlgAiSettings::applyOllamaTemplate);
    m_ollamaTextModel = new QComboBox(ollamaBox);
    m_ollamaTextModel->setEditable(true);
    m_ollamaTextModel->setInsertPolicy(QComboBox::NoInsert);
    m_ollamaImageModel = new QComboBox(ollamaBox);
    m_ollamaImageModel->setEditable(true);
    m_ollamaImageModel->setInsertPolicy(QComboBox::NoInsert);
    ollamaForm->addRow(tr("模型模板："), m_ollamaTemplate);
    ollamaForm->addRow(tr("文本模型："), m_ollamaTextModel);
    ollamaForm->addRow(tr("视觉模型："), m_ollamaImageModel);
    m_ollamaModelsDir = new QLineEdit(ollamaBox);
    m_ollamaModelsDir->setPlaceholderText(
        tr("留空 = 自动（便携包 ai/models → 已有模型的目录 → 用户目录）"));
    ollamaForm->addRow(tr("模型目录："), m_ollamaModelsDir);

    // 【预热模型】：把模型提前加载进 Ollama 内存。
    // 没有这一步的话，第一次打标要等模型冷加载（本机实测 220 秒），
    // 而"单文件超时"只该管推理阶段，两者混在一起必然超时。
    auto *warmupRow = new QWidget(ollamaBox);
    auto *warmupLayout = new QHBoxLayout(warmupRow);
    warmupLayout->setContentsMargins(0, 0, 0, 0);
    m_btnWarmup = new QPushButton(tr("预热模型"), warmupRow);
    m_btnWarmup->setToolTip(tr("把文本/视觉模型预先加载进内存，避免首次打标时等待冷加载"));
    m_warmupResult = new QLabel(warmupRow);
    m_warmupResult->setWordWrap(true);
    warmupLayout->addWidget(m_btnWarmup);
    warmupLayout->addWidget(m_warmupResult, 1);
    ollamaForm->addRow(QString(), warmupRow);
    connect(m_btnWarmup, &QPushButton::clicked, this, &DlgAiSettings::warmupModels);

    // 【重启 Ollama 服务】：让服务端拿到新的 OLLAMA_LOAD_TIMEOUT / OLLAMA_KEEP_ALIVE。
    //
    // 为什么需要这个按钮：服务端超时与保活是 **进程环境变量**，只能在启动
    // ollama serve 的那一刻生效。如果服务是用户自己（托盘/命令行）启动的，
    // 程序拿不到它的环境变量，改设置也不会影响正在跑的那个实例 ——
    // 结果就是「加载超时调到 600 秒也没用」，用户反复点 AI 都是同样结果。
    // 这个按钮把「重启服务」这个缺失的可执行动作补上。
    auto *restartRow = new QWidget(ollamaBox);
    auto *restartLayout = new QHBoxLayout(restartRow);
    restartLayout->setContentsMargins(0, 0, 0, 0);
    m_btnRestartOllama = new QPushButton(tr("重启 Ollama 服务"), restartRow);
    m_btnRestartOllama->setToolTip(
        tr("结束当前 Ollama 服务并用新的设置重新启动。\n"
           "「模型加载超时」和「模型保活」是服务端进程的环境变量，\n"
           "只有重启服务后才会生效。"));
    m_restartResult = new QLabel(restartRow);
    m_restartResult->setWordWrap(true);
    restartLayout->addWidget(m_btnRestartOllama);
    restartLayout->addWidget(m_restartResult, 1);
    ollamaForm->addRow(QString(), restartRow);
    connect(m_btnRestartOllama, &QPushButton::clicked, this, &DlgAiSettings::restartOllamaService);

    mainLayout->addWidget(ollamaBox);

    // ---------- 云端 API ----------
    auto *apiBox = new QGroupBox(tr("云端 API（OpenAI 兼容）"), this);
    auto *apiForm = new QFormLayout(apiBox);
    m_apiBase = new QComboBox(apiBox);
    m_apiBase->setEditable(true);
    m_apiBase->setInsertPolicy(QComboBox::NoInsert);
    for (const ApiTemplate &t : apiTemplates()) {
        m_apiBase->addItem(t.base);
        m_apiBase->setItemData(m_apiBase->count() - 1, t.name, Qt::ToolTipRole);
    }
    connect(m_apiBase, QOverload<int>::of(&QComboBox::activated),
            this, &DlgAiSettings::applyApiTemplate);
    m_apiKey = new QLineEdit(apiBox);
    m_apiKey->setEchoMode(QLineEdit::Password);
    m_apiKey->setPlaceholderText(tr("sk-…（本地 LM Studio 可留空）"));
    m_apiProxy = new QLineEdit(apiBox);
    m_apiProxy->setPlaceholderText(tr("可选：http://127.0.0.1:7890（网络访问不了 API 时填代理）"));
    auto *showKey = new QCheckBox(tr("显示"), apiBox);
    connect(showKey, &QCheckBox::toggled, this, [this](bool b) {
        m_apiKey->setEchoMode(b ? QLineEdit::Normal : QLineEdit::Password);
    });
    auto *keyRow = new QWidget(apiBox);
    auto *keyLayout = new QHBoxLayout(keyRow);
    keyLayout->setContentsMargins(0, 0, 0, 0);
    keyLayout->addWidget(m_apiKey, 1);
    keyLayout->addWidget(showKey);
    m_apiTextModel = new QComboBox(apiBox);
    m_apiTextModel->setEditable(true);
    m_apiTextModel->setInsertPolicy(QComboBox::NoInsert);
    m_apiImageModel = new QComboBox(apiBox);
    m_apiImageModel->setEditable(true);
    m_apiImageModel->setInsertPolicy(QComboBox::NoInsert);
    apiForm->addRow(tr("Base URL："), m_apiBase);
    apiForm->addRow(tr("API Key："), keyRow);
    apiForm->addRow(tr("代理："), m_apiProxy);
    apiForm->addRow(tr("文本模型："), m_apiTextModel);
    apiForm->addRow(tr("视觉模型："), m_apiImageModel);

    auto *testRow = new QWidget(apiBox);
    auto *testLayout = new QHBoxLayout(testRow);
    testLayout->setContentsMargins(0, 0, 0, 0);
    auto *btnTest = new QPushButton(tr("测试连接"), testRow);
    m_testResult = new QLabel(testRow);
    m_testResult->setWordWrap(true);
    testLayout->addWidget(btnTest);
    testLayout->addWidget(m_testResult, 1);
    apiForm->addRow(QString(), testRow);
    connect(btnTest, &QPushButton::clicked, this, &DlgAiSettings::testConnection);
    mainLayout->addWidget(apiBox);

    // ---------- 通用 ----------
    auto *commonForm = new QFormLayout;
    // 单文件超时：只管「模型已就绪之后的推理」耗时。
    // 模型冷启动是另一回事（无独显机器实测 220 秒），由「模型加载超时」单独管，
    // 否则用户把这个值调到 200 秒，冷启动必然超时。
    m_timeout = new QSpinBox(this);
    m_timeout->setRange(10, 600);
    m_timeout->setSuffix(tr(" 秒"));
    m_timeout->setToolTip(tr("单个文件推理的超时时间（从模型加载完成、开始生成标签时计时）"));
    commonForm->addRow(tr("单文件超时："), m_timeout);

    m_loadTimeout = new QSpinBox(this);
    m_loadTimeout->setRange(60, 1800);
    m_loadTimeout->setSuffix(tr(" 秒"));
    m_loadTimeout->setToolTip(tr("模型冷启动（把模型读进内存）的超时时间。\n"
                                 "无独显机器加载 7B 模型约需 220 秒，默认 600 秒足够"));
    commonForm->addRow(tr("模型加载超时："), m_loadTimeout);
    mainLayout->addLayout(commonForm);

    auto *hint = new QLabel(tr("提示：本地 Ollama 选「模型模板」、云端选「Base URL」模板，都会自动填充文本/视觉模型；"
                               "各模型框仍可手动修改（本地用已 pull 的模型名，云端用任意 OpenAI 兼容模型名）。\n"
                               "云端模式会上传【文本文件前 4000 个字符】和【图片（本地缩放到 1024 像素内后压缩）】；"
                               "视频、压缩包、电子书等不会被处理，也不会被上传。"),
                            this);
    hint->setWordWrap(true);
    hint->setStyleSheet(QStringLiteral("color:#666;"));
    mainLayout->addWidget(hint);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        QString sError;
        if (!validate(&sError)) {
            QMessageBox::warning(this, tr("AI 打标设置"), sError);
            return;
        }
        settings().save();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    mainLayout->addWidget(buttons);

    connect(m_rbOllama, &QRadioButton::toggled, this, &DlgAiSettings::updateProviderUi);
    connect(m_rbApi, &QRadioButton::toggled, this, &DlgAiSettings::updateProviderUi);

    loadFrom(AiSettings::load());
    updateProviderUi();
}

AiSettings DlgAiSettings::settings() const
{
    AiSettings a = m_loaded;
    a.provider = m_rbApi->isChecked() ? QStringLiteral("api") : QStringLiteral("ollama");
    a.apiBase = m_apiBase->currentText().trimmed();
    while (a.apiBase.endsWith(QLatin1Char('/')))
        a.apiBase.chop(1);
    a.apiKey = m_apiKey->text();
    a.apiProxy = m_apiProxy->text().trimmed();
    a.timeoutSec = m_timeout->value();
    a.loadTimeoutSec = m_loadTimeout->value();
    a.ollamaTextModel = m_ollamaTextModel->currentText().trimmed();
    a.ollamaImageModel = m_ollamaImageModel->currentText().trimmed();
    a.ollamaModelsDir = m_ollamaModelsDir->text().trimmed();
    a.apiTextModel = m_apiTextModel->currentText().trimmed();
    a.apiImageModel = m_apiImageModel->currentText().trimmed();
    return a;
}

void DlgAiSettings::loadFrom(const AiSettings &a)
{
    m_loaded = a;
    (a.isApi() ? m_rbApi : m_rbOllama)->setChecked(true);
    m_apiBase->setCurrentText(a.apiBase);
    m_apiKey->setText(a.apiKey);
    m_apiProxy->setText(a.apiProxy);
    m_timeout->setValue(a.timeoutSec);
    m_loadTimeout->setValue(a.loadTimeoutSec);

    // 本地 Ollama：按已保存的模型反查模板并回填候选，但保留用户自定义值。
    const int nOllamaTpl = findOllamaTemplateIndex(a.ollamaTextModel, a.ollamaImageModel);
    const OllamaTemplate &ot = ollamaTemplates().at(nOllamaTpl);
    m_ollamaTemplate->setCurrentIndex(nOllamaTpl);
    m_ollamaTextModel->clear();
    m_ollamaTextModel->addItems(ot.textModels);
    m_ollamaImageModel->clear();
    m_ollamaImageModel->addItems(ot.imageModels);
    m_ollamaTextModel->setCurrentText(a.ollamaTextModel);
    m_ollamaImageModel->setCurrentText(a.ollamaImageModel);
    m_ollamaModelsDir->setText(a.ollamaModelsDir);

    // 回填模板里的模型候选，但保留用户上次保存的值（即使它不在候选里）。
    const ApiTemplate *t = findApiTemplate(a.apiBase);
    m_apiTextModel->clear();
    m_apiImageModel->clear();
    if (t != nullptr) {
        m_apiTextModel->addItems(t->textModels);
        m_apiImageModel->addItems(t->imageModels);
    }
    m_apiTextModel->setCurrentText(a.apiTextModel);
    m_apiImageModel->setCurrentText(a.apiImageModel);
}

void DlgAiSettings::applyApiTemplate(int index)
{
    const QVector<ApiTemplate> &list = apiTemplates();
    if (index < 0 || index >= list.size())
        return;
    const ApiTemplate &t = list.at(index);

    // 只响应下拉选择（activated），程序化回填不触发；这里仍加信号阻塞防止递归。
    const QSignalBlocker b1(m_apiBase), b2(m_apiTextModel), b3(m_apiImageModel);
    m_apiBase->setCurrentText(t.base);
    m_apiTextModel->clear();
    m_apiTextModel->addItems(t.textModels);
    m_apiTextModel->setCurrentText(t.defaultText);
    m_apiImageModel->clear();
    m_apiImageModel->addItems(t.imageModels);
    m_apiImageModel->setCurrentText(t.defaultImage);

    m_testResult->setText(tr("已选模板：%1（模型仍可手动修改）").arg(t.name));
    m_testResult->setStyleSheet(QStringLiteral("color:#666;"));
}

void DlgAiSettings::applyOllamaTemplate(int index)
{
    const QVector<OllamaTemplate> &list = ollamaTemplates();
    if (index < 0 || index >= list.size())
        return;
    const OllamaTemplate &t = list.at(index);

    const QSignalBlocker b1(m_ollamaTextModel), b2(m_ollamaImageModel);
    m_ollamaTextModel->clear();
    m_ollamaTextModel->addItems(t.textModels);
    m_ollamaTextModel->setCurrentText(t.defaultText);
    m_ollamaImageModel->clear();
    m_ollamaImageModel->addItems(t.imageModels);
    m_ollamaImageModel->setCurrentText(t.defaultImage);
}

void DlgAiSettings::updateProviderUi()
{
    const bool bApi = m_rbApi->isChecked();
    for (QWidget *w : {static_cast<QWidget *>(m_apiBase), static_cast<QWidget *>(m_apiKey),
                       static_cast<QWidget *>(m_apiTextModel), static_cast<QWidget *>(m_apiImageModel)}) {
        if (w != nullptr)
            w->setEnabled(bApi);
    }
    for (QWidget *w : {static_cast<QWidget *>(m_ollamaTemplate),
                       static_cast<QWidget *>(m_ollamaTextModel),
                       static_cast<QWidget *>(m_ollamaImageModel)}) {
        if (w != nullptr)
            w->setEnabled(!bApi);
    }
}

bool DlgAiSettings::validate(QString *psError) const
{
    if (m_rbApi->isChecked()) {
        if (m_apiBase->currentText().trimmed().isEmpty()) {
            *psError = tr("云端模式请填写 Base URL（例如 https://api.deepseek.com/v1）。");
            return false;
        }
        if (m_apiTextModel->currentText().trimmed().isEmpty()) {
            *psError = tr("云端模式请填写文本模型名（例如 deepseek-chat）。");
            return false;
        }
    } else {
        if (m_ollamaTextModel->currentText().trimmed().isEmpty()) {
            *psError = tr("本地模式请填写文本模型名（默认 qwen2.5:7b）。");
            return false;
        }
    }
    return true;
}

void DlgAiSettings::testConnection()
{
    const QString sBase = m_apiBase->currentText().trimmed();
    const QString sModel = m_apiTextModel->currentText().trimmed();
    if (sBase.isEmpty() || sModel.isEmpty()) {
        m_testResult->setText(tr("请先填写 Base URL 和文本模型"));
        return;
    }

    m_testResult->setText(tr("正在测试…"));
    m_testResult->setStyleSheet(QStringLiteral("color:#666;"));

    // 先用打标脚本自身探测：与实际打标完全同一条路径（requests / 代理 / TLS）。
    // 只有在脚本不可用时才回退到 Qt 原生探测，避免「Qt 测通但打标失败」的假阳性。
    QString sDetail, sProbeError;
    switch (probeWithScript(sBase, m_apiKey->text(), m_apiProxy->text().trimmed(),
                            sModel, m_timeout->value(), &sDetail, &sProbeError)) {
    case ProbeState::Ok:
        m_testResult->setText(sDetail);
        m_testResult->setStyleSheet(QStringLiteral("color:#1a7f37;"));
        return;
    case ProbeState::Failed:
        m_testResult->setText(sProbeError);
        m_testResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        return;
    case ProbeState::Unavailable:
        break;
    }

    QNetworkAccessManager nam;
    const QString sProxy = m_apiProxy->text().trimmed();
    if (!sProxy.isEmpty()) {
        const QUrl proxyUrl(sProxy);
        if (proxyUrl.isValid() && !proxyUrl.host().isEmpty()) {
            QNetworkProxy proxy(QNetworkProxy::HttpProxy, proxyUrl.host(),
                                quint16(proxyUrl.port(8080)));
            if (!proxyUrl.userName().isEmpty())
                proxy.setUser(proxyUrl.userName());
            if (!proxyUrl.password().isEmpty())
                proxy.setPassword(proxyUrl.password());
            nam.setProxy(proxy);
        }
    }
    QNetworkRequest req(QUrl(sBase + QStringLiteral("/chat/completions")));
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QString sKey = m_apiKey->text();
    if (!sKey.isEmpty())
        req.setRawHeader("Authorization", ("Bearer " + sKey).toUtf8());

    QJsonObject body;
    body.insert(QStringLiteral("model"), sModel);
    body.insert(QStringLiteral("max_tokens"), 1);
    body.insert(QStringLiteral("temperature"), 0);
    QJsonArray messages;
    QJsonObject userMsg;
    userMsg.insert(QStringLiteral("role"), QStringLiteral("user"));
    userMsg.insert(QStringLiteral("content"), QStringLiteral("ping"));
    messages.append(userMsg);
    body.insert(QStringLiteral("messages"), messages);

    QNetworkReply *reply = nam.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(20000);
    loop.exec();

    const bool bTimedOut = !reply->isFinished();
    if (bTimedOut)
        reply->abort();

    const int nCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray bodyBytes = reply->readAll();
    const QString sError = reply->errorString();
    reply->deleteLater();

    if (!bTimedOut && reply->error() == QNetworkReply::NoError && nCode >= 200 && nCode < 300) {
        m_testResult->setText(tr("连接成功（HTTP %1）").arg(nCode));
        m_testResult->setStyleSheet(QStringLiteral("color:#1a7f37;"));
        return;
    }

    QString sMsg;
    if (bTimedOut)
        sMsg = tr("连接超时（20 秒）");
    else if (reply->error() == QNetworkReply::ConnectionRefusedError
             || reply->error() == QNetworkReply::RemoteHostClosedError
             || reply->error() == QNetworkReply::NetworkSessionFailedError)
        sMsg = tr("连接不上 %1（连接被拒绝/重置，常见原因：网络或防火墙拦截；可尝试换网络或填代理）")
                   .arg(QUrl(sBase).host());
    else if (nCode == 401 || nCode == 403)
        sMsg = tr("认证失败（HTTP %1）：API Key 无效或没有权限").arg(nCode);
    else if (nCode == 429)
        sMsg = tr("被限流（HTTP 429），请稍后再试");
    else if (nCode > 0)
        sMsg = tr("HTTP %1：%2").arg(nCode).arg(shortReply(bodyBytes));
    else
        sMsg = tr("连接失败：%1").arg(sError);

    m_testResult->setText(sMsg);
    m_testResult->setStyleSheet(QStringLiteral("color:#b42318;"));
}

/**
 * 【预热模型】：把文本/视觉模型预先加载进 Ollama 内存。
 *
 * 为什么需要它：模型冷启动（把 6GB 权重读进内存）在无独显机器上要 220 秒左右，
 * 而「单文件超时」只该管推理阶段。第一次打标若没预热，就会被误判成推理超时。
 *
 * 冷加载要几分钟，所以必须异步跑，不能卡住对话框。
 */
void DlgAiSettings::warmupModels()
{
    if (m_rbApi->isChecked()) {
        m_warmupResult->setText(tr("云端 API 模式无需预热"));
        m_warmupResult->setStyleSheet(QStringLiteral("color:#666;"));
        return;
    }

    const QString sText = m_ollamaTextModel->currentText().trimmed();
    const QString sImage = m_ollamaImageModel->currentText().trimmed();
    if (sText.isEmpty() && sImage.isEmpty()) {
        m_warmupResult->setText(tr("请先填写模型名"));
        m_warmupResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        return;
    }

    const QString sScript = Utility::aiScriptPath();
    if (sScript.isEmpty()) {
        m_warmupResult->setText(tr("找不到 AI 脚本 extract_and_tag.py"));
        m_warmupResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        return;
    }

    // 收集要预热的模型（去重）：文本/视觉模型只预热实际填了的那些。
    QStringList qLModels;
    for (const QString &sModel : {sText, sImage}) {
        if (!sModel.isEmpty() && !qLModels.contains(sModel))
            qLModels << sModel;
    }

    m_btnWarmup->setEnabled(false);
    m_warmupResult->setText(tr("正在预热 %1 个模型（首次可能需要几分钟）…").arg(qLModels.size()));
    m_warmupResult->setStyleSheet(QStringLiteral("color:#666;"));

    // 加载预算是独立的一份（不占用用户的单文件超时），这里直接用设置里的值。
    const int nLoadTimeout = m_loadTimeout->value();

    // 依次预热每个模型：一次只跑一个进程，避免多个模型同时抢内存
    // （本机 16GB 内存，同时加载两个 7B 模型会直接失败）。
    auto *pProc = new QProcess(this);
    pProc->setProcessChannelMode(QProcess::MergedChannels);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove("PYTHONHOME");
    env.remove("PYTHONPATH");
    env.insert(QStringLiteral("FM_AI_PROVIDER"), QStringLiteral("ollama"));
    env.insert(QStringLiteral("FM_AI_LOAD_TIMEOUT"), QString::number(nLoadTimeout));
    pProc->setProcessEnvironment(env);

    // 找解释器：便携包内置的 Python 优先。
    QStringList qLInterpreters;
    const QString sPortablePy = Utility::portablePythonExe();
    if (!sPortablePy.isEmpty())
        qLInterpreters << sPortablePy;
    qLInterpreters << QStringLiteral("python") << QStringLiteral("python3") << QStringLiteral("py");

    QString sProg;
    for (const QString &sCand : qLInterpreters) {
        pProc->start(sCand, QStringList() << sScript << QStringLiteral("--warmup")
                                         << qLModels.first());
        if (pProc->waitForStarted(3000)) {
            sProg = sCand;
            break;
        }
        pProc->close();
    }
    if (sProg.isEmpty()) {
        delete pProc;
        m_btnWarmup->setEnabled(true);
        m_warmupResult->setText(tr("未找到可用的 Python 解释器（python/python3/py）"));
        m_warmupResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        return;
    }

    // 串行预热：用下标推进，一个模型跑完再跑下一个。
    auto pIdx = std::make_shared<int>(0);
    auto pModels = std::make_shared<QStringList>(qLModels);
    auto pProgName = std::make_shared<QString>(sProg);
    auto pFailed = std::make_shared<bool>(false);

    connect(pProc, &QProcess::finished, this, [this, pProc, pIdx, pModels, pProgName, pFailed]() {
        const QByteArray out = pProc->readAllStandardOutput();
        QJsonParseError perr;
        const QJsonDocument doc = QJsonDocument::fromJson(out, &perr);
        QString sResult;
        bool bThisOk = false;
        if (perr.error == QJsonParseError::NoError && doc.isObject()) {
            const QJsonObject obj = doc.object();
            bThisOk = obj.value(QStringLiteral("ok")).toBool(false);
            if (bThisOk) {
                sResult = tr("%1 已就绪（%2 秒）")
                              .arg(obj.value(QStringLiteral("model")).toString(),
                                   obj.value(QStringLiteral("seconds")).toString());
            } else {
                sResult = tr("%1 预热失败：%2")
                              .arg(obj.value(QStringLiteral("model")).toString(),
                                   obj.value(QStringLiteral("error")).toString());
            }
        } else {
            sResult = tr("预热失败：%1").arg(QString::fromUtf8(out).simplified().left(200));
        }
        if (!bThisOk)
            *pFailed = true;

        // 还有模型没预热就接着预热下一个
        if (*pIdx < pModels->size()) {
            const QString sNext = pModels->at((*pIdx)++);
            m_warmupResult->setText(tr("%1；正在预热 %2…").arg(sResult, sNext));
            m_warmupResult->setStyleSheet(QStringLiteral("color:#666;"));
            pProc->start(*pProgName, QStringList() << QStringLiteral("--warmup") << sNext);
            return;
        }

        m_warmupResult->setText(sResult);
        m_warmupResult->setStyleSheet(*pFailed ? QStringLiteral("color:#b42318;")
                                               : QStringLiteral("color:#1a7f37;"));
        m_btnWarmup->setEnabled(true);
        pProc->deleteLater();
    });

    connect(pProc, &QProcess::errorOccurred, this, [this, pProc](QProcess::ProcessError) {
        m_warmupResult->setText(tr("预热失败：%1").arg(pProc->errorString()));
        m_warmupResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        m_btnWarmup->setEnabled(true);
        pProc->deleteLater();
    });

    // 启动第一个模型的预热
    (*pIdx)++;
    pProc->start(sProg, QStringList() << sScript << QStringLiteral("--warmup")
                                      << qLModels.first());
}

/**
 * 【重启 Ollama 服务】：让服务端拿到新的 OLLAMA_LOAD_TIMEOUT / OLLAMA_KEEP_ALIVE。
 *
 * 为什么必须有这个动作（2026-12-03 实测）：
 *  - 这两个是 **服务端进程的环境变量**，只在启动 ollama serve 那一刻生效；
 *  - 已经跑着的服务（本机最常见的就是托盘版启动的）拿不到新值，
 *    改设置对它完全无效；
 *  - QProcess::startDetached 没有 QProcessEnvironment 重载（Qt 6.9.3），
 *    只能靠 qputenv 让新实例继承 —— 所以必须走「结束旧的 → 起新的」这条路。
 *
 * 另外，长期运行的实例可能自身状态异常（实测：同机同模型，干净实例 50 秒
 * 加载成功，跑了很久的旧实例 300 秒失败；重启即恢复），重启也能一并解决。
 */
void DlgAiSettings::restartOllamaService()
{
    const QString sOllama = Utility::resolveOllamaExe();
    if (sOllama.isEmpty()) {
        m_restartResult->setText(tr("找不到 Ollama 可执行文件"));
        m_restartResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        return;
    }

    // 服务端环境变量：先写进本进程环境，新起的实例才会继承。
    // OLLAMA_LOAD_TIMEOUT 用的是「秒」为单位的整数字符串（Ollama 接受这种写法）。
    const int nLoadTimeout = qBound(60, m_loadTimeout->value(), 1800);
    qputenv("OLLAMA_LOAD_TIMEOUT", QByteArray::number(nLoadTimeout) + "s");
    qputenv("OLLAMA_KEEP_ALIVE", QByteArray("30m"));

    // 模型目录也要一并带上：便携包的模型在 ai/models 下，
    // 新实例若不知道目录就找不到模型（/api/tags 会是空的）。
    bool bPortable = false;
    const QString sModels = Utility::resolveOllamaModelsDir(
                m_ollamaModelsDir->text().trimmed(), &bPortable);
    if (!sModels.isEmpty())
        qputenv("OLLAMA_MODELS", sModels.toLocal8Bit());

    m_btnRestartOllama->setEnabled(false);
    m_restartResult->setText(tr("正在重启 Ollama 服务…"));
    m_restartResult->setStyleSheet(QStringLiteral("color:#666;"));

    // 重启要杀进程、等端口释放、等新实例就绪，放到后台线程做，别卡住对话框。
    auto *pWork = new QThread(this);
    connect(pWork, &QThread::finished, pWork, &QObject::deleteLater);
    auto *pResult = new QString();
    auto *pOk = new bool(false);

    QThread *pThread = pWork;
    connect(pThread, &QThread::started, pThread, [pThread, sOllama, pResult, pOk]() {
        QString sErr;
        const bool bOk = Utility::restartOllamaServer(sOllama, &sErr, true);
        *pOk = bOk;
        *pResult = sErr;
    });

    connect(pThread, &QThread::finished, this, [this, pWork, pResult, pOk]() {
        m_btnRestartOllama->setEnabled(true);
        if (*pOk) {
            m_restartResult->setText(tr("Ollama 服务已重启，新的加载超时与保活设置已生效"));
            m_restartResult->setStyleSheet(QStringLiteral("color:#1a7f37;"));
        } else {
            m_restartResult->setText(tr("重启失败：%1").arg(
                                         pResult->isEmpty() ? tr("未知原因") : *pResult));
            m_restartResult->setStyleSheet(QStringLiteral("color:#b42318;"));
        }
        delete pResult;
        delete pOk;
        pWork->deleteLater();
    });

    pWork->start();
}
