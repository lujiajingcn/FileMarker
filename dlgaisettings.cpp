#include "dlgaisettings.h"

#include "utility.h"

#include <QCoreApplication>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QEventLoop>
#include <QFormLayout>
#include <QGroupBox>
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
#include <QTimer>
#include <QNetworkProxy>
#include <QVBoxLayout>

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
    m_ollamaTextModel = new QLineEdit(ollamaBox);
    m_ollamaTextModel->setPlaceholderText(QStringLiteral("qwen2.5:7b"));
    m_ollamaImageModel = new QLineEdit(ollamaBox);
    m_ollamaImageModel->setPlaceholderText(QStringLiteral("qwen2.5vl:7b"));
    ollamaForm->addRow(tr("文本模型："), m_ollamaTextModel);
    ollamaForm->addRow(tr("视觉模型："), m_ollamaImageModel);
    mainLayout->addWidget(ollamaBox);

    // ---------- 云端 API ----------
    auto *apiBox = new QGroupBox(tr("云端 API（OpenAI 兼容）"), this);
    auto *apiForm = new QFormLayout(apiBox);
    m_apiBase = new QLineEdit(apiBox);
    m_apiBase->setPlaceholderText(QStringLiteral("https://api.deepseek.com/v1"));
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
    m_apiTextModel = new QLineEdit(apiBox);
    m_apiTextModel->setPlaceholderText(QStringLiteral("deepseek-chat / qwen-plus / glm-4-flash …"));
    m_apiImageModel = new QLineEdit(apiBox);
    m_apiImageModel->setPlaceholderText(tr("视觉模型（可留空；图片打标需要）：qwen-vl-max / glm-4v …"));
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
    m_timeout = new QSpinBox(this);
    m_timeout->setRange(10, 600);
    m_timeout->setSuffix(tr(" 秒"));
    m_timeout->setToolTip(tr("单次 API / 模型请求的超时时间"));
    commonForm->addRow(tr("单文件超时："), m_timeout);
    mainLayout->addLayout(commonForm);

    auto *hint = new QLabel(tr("提示：云端模式会上传【文本文件前 4000 个字符】和【图片（本地缩放到 1024 像素内后压缩）】；"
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
    a.apiBase = m_apiBase->text().trimmed();
    while (a.apiBase.endsWith(QLatin1Char('/')))
        a.apiBase.chop(1);
    a.apiKey = m_apiKey->text();
    a.apiProxy = m_apiProxy->text().trimmed();
    a.timeoutSec = m_timeout->value();
    a.ollamaTextModel = m_ollamaTextModel->text().trimmed();
    a.ollamaImageModel = m_ollamaImageModel->text().trimmed();
    a.apiTextModel = m_apiTextModel->text().trimmed();
    a.apiImageModel = m_apiImageModel->text().trimmed();
    return a;
}

void DlgAiSettings::loadFrom(const AiSettings &a)
{
    m_loaded = a;
    (a.isApi() ? m_rbApi : m_rbOllama)->setChecked(true);
    m_apiBase->setText(a.apiBase);
    m_apiKey->setText(a.apiKey);
    m_apiProxy->setText(a.apiProxy);
    m_timeout->setValue(a.timeoutSec);
    m_ollamaTextModel->setText(a.ollamaTextModel);
    m_ollamaImageModel->setText(a.ollamaImageModel);
    m_apiTextModel->setText(a.apiTextModel);
    m_apiImageModel->setText(a.apiImageModel);
}

void DlgAiSettings::updateProviderUi()
{
    const bool bApi = m_rbApi->isChecked();
    for (QWidget *w : {static_cast<QWidget *>(m_apiBase), static_cast<QWidget *>(m_apiKey),
                       static_cast<QWidget *>(m_apiTextModel), static_cast<QWidget *>(m_apiImageModel)}) {
        if (w != nullptr)
            w->setEnabled(bApi);
    }
    for (QWidget *w : {static_cast<QWidget *>(m_ollamaTextModel),
                       static_cast<QWidget *>(m_ollamaImageModel)}) {
        if (w != nullptr)
            w->setEnabled(!bApi);
    }
}

bool DlgAiSettings::validate(QString *psError) const
{
    if (m_rbApi->isChecked()) {
        if (m_apiBase->text().trimmed().isEmpty()) {
            *psError = tr("云端模式请填写 Base URL（例如 https://api.deepseek.com/v1）。");
            return false;
        }
        if (m_apiTextModel->text().trimmed().isEmpty()) {
            *psError = tr("云端模式请填写文本模型名（例如 deepseek-chat）。");
            return false;
        }
    } else {
        if (m_ollamaTextModel->text().trimmed().isEmpty()) {
            *psError = tr("本地模式请填写文本模型名（默认 qwen2.5:7b）。");
            return false;
        }
    }
    return true;
}

void DlgAiSettings::testConnection()
{
    const QString sBase = m_apiBase->text().trimmed();
    const QString sModel = m_apiTextModel->text().trimmed();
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
