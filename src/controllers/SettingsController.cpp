#include "controllers/SettingsController.h"
#include "Util.h"
#include "artifacts/DocxExport.h"
#include "artifacts/PdfExtract.h"
#include "compact/Compactor.h"
#include "imagegen/ImageGen.h"
#include "openai/ModelCaps.h"
#include "shell/ShellCommand.h"
#include "skills/Skills.h"

#include <QDesktopServices>
#include <QDir>
#include <QSet>
#include <QUrl>
#include <QVariantMap>

static int clampStallSeconds(int seconds)
{
    return qBound(WebFetchOptions::kMinStallSeconds, seconds, WebFetchOptions::kMaxStallSeconds);
}

static int clampTimeoutSeconds(int seconds)
{
    return qBound(WebFetchOptions::kMinTotalSeconds, seconds, WebFetchOptions::kMaxTotalSeconds);
}

SettingsController::SettingsController(Store *store, OpenAiClient *client, QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_client(client)
{
    m_dark = m_qs.value(QStringLiteral("darkTheme"), true).toBool();
    m_showReasoning = m_qs.value(QStringLiteral("showReasoning"), true).toBool();
    m_showToolInsights = m_qs.value(QStringLiteral("showToolInsights"), false).toBool();
    m_showArtifactInsights = m_qs.value(QStringLiteral("showArtifactInsights"), false).toBool();
    m_rememberNav = m_qs.value(QStringLiteral("rememberNavigatorState"), false).toBool();
    m_navProjectsOpen = m_qs.value(QStringLiteral("navProjectsOpen"), false).toBool();
    m_navFavoritesOpen = m_qs.value(QStringLiteral("navFavoritesOpen"), false).toBool();
    m_navChatsOpen = m_qs.value(QStringLiteral("navChatsOpen"), false).toBool();
    m_enableArtifacts = m_qs.value(QStringLiteral("enableArtifacts"), true).toBool();
    m_includeLocalTime = m_qs.value(QStringLiteral("includeLocalTime"), true).toBool();
    m_shellEnabled = m_qs.value(QStringLiteral("shellEnabled"), false).toBool();
    m_suggestFreeBackend = m_qs.value(QStringLiteral("suggestFreeBackend"), true).toBool();
    m_officeBinaryPath = m_qs.value(QStringLiteral("officeBinaryPath")).toString().trimmed();
    m_pdftotextBinaryPath = m_qs.value(QStringLiteral("pdftotextBinaryPath")).toString().trimmed();
    m_compactionThreshold = Compact::clampThreshold(
        m_qs.value(QStringLiteral("compactionThreshold"), Compact::kDefaultThresholdPct).toInt());
    m_temperature = m_qs.value(QStringLiteral("temperature"), 0.7).toDouble();
    m_topP = m_qs.value(QStringLiteral("topP"), 1.0).toDouble();
    m_maxTokens = m_qs.value(QStringLiteral("maxTokens"), 0).toInt();
    m_model = m_qs.value(QStringLiteral("model")).toString();
    m_webSearchProvider = m_qs.value(QStringLiteral("webSearchProvider"), QStringLiteral("brave")).toString();
    if (m_webSearchProvider != QLatin1String("brave") && m_webSearchProvider != QLatin1String("tavily")
        && m_webSearchProvider != QLatin1String("exa"))
        m_webSearchProvider = QStringLiteral("brave");
    m_webSearchApiKey = m_qs.value(QStringLiteral("webSearchApiKey")).toString();
    if (m_qs.contains(QStringLiteral("webSearchEnabled")))
        m_webSearchEnabled = m_qs.value(QStringLiteral("webSearchEnabled")).toBool();
    else
        m_webSearchEnabled = !m_webSearchApiKey.trimmed().isEmpty();

    m_webFetchStallSeconds = clampStallSeconds(
        m_qs.value(QStringLiteral("webFetchStallSeconds"), WebFetchOptions::kDefaultStallSeconds).toInt());
    m_webFetchTimeoutSeconds = clampTimeoutSeconds(
        m_qs.value(QStringLiteral("webFetchTimeoutSeconds"), WebFetchOptions::kDefaultTotalSeconds).toInt());

    // Load image generation settings from QSettings.
    m_imageGenUrl = m_qs.value(QStringLiteral("imageGenUrl")).toString();
    m_imageGenToken = m_qs.value(QStringLiteral("imageGenToken")).toString();

    // Create the ImageGen client and relay its connectionTested signal.
    m_imageGen = new ImageGen(this);
    connect(m_imageGen, &ImageGen::connectionTested, this, [this](bool ok, const QString &message)
            {
                emit imageGenTestResult(ok, message);
            });

    reloadBackends();
    m_backendId = m_store->setting(QStringLiteral("current_backend"));
    if (m_backendId.isEmpty() && !m_store->backends().isEmpty())
        m_backendId = m_store->backends().first().id;

    connect(m_store, &Store::backendsChanged, this, &SettingsController::reloadBackends);
    connect(m_client, &OpenAiClient::modelsListed, this,
            [this](const QString &backendId, const QStringList &ids, const QString &err)
            {
                if (backendId.isEmpty())
                {
                    return;
                }
                m_backendModels.insert(backendId, ids);
                if (err.isEmpty())
                {
                    m_backendErrors.remove(backendId);
                }
                else
                {
                    m_backendErrors.insert(backendId, err);
                }
                m_pendingBackends.remove(backendId);
                const bool complete = m_pendingBackends.isEmpty();
                rebuildModelList(complete);
                if (complete)
                {
                    m_loadingModels = false;
                    emit loadingModelsChanged();
                    QStringList errs;
                    for (auto it = m_backendErrors.constBegin(); it != m_backendErrors.constEnd(); ++it)
                    {
                        const Backend b = m_store->backend(it.key());
                        errs << (b.name.isEmpty() ? it.key() : b.name) + QStringLiteral(": ")
                                    + it.value();
                    }
                    m_modelsError = errs.join(QLatin1Char('\n'));
                    emit modelsErrorChanged();
                }
                const Backend b = m_store->backend(backendId);
                if (!b.baseUrl.trimmed().isEmpty())
                {
                    m_client->probeTemplateEfforts(b.baseUrl, b.apiKey, backendId);
                }
            });
    connect(m_client, &OpenAiClient::templateEffortsProbed, this,
            [this](const QString &backendId, const QString &model, const QStringList &levels)
            {
                const QStringList ids = m_backendModels.value(backendId);
                for (const QString &id : ids)
                {
                    if (id.compare(model, Qt::CaseInsensitive) == 0)
                    {
                        applyServerEfforts(backendId, id, levels);
                        return;
                    }
                }
            });
    connect(m_client, &OpenAiClient::modelProbed, this, &SettingsController::onModelProbed);
    connect(m_client, &OpenAiClient::ollamaDetected, this, [this](const QString &backendId, bool isOllama)
    {
        if (isOllama)
            m_ollamaBackends.insert(backendId);
        else
            m_ollamaBackends.remove(backendId);
    });
    connect(m_client, &OpenAiClient::loadedContextProbed, this, &SettingsController::onLoadedContextProbed);
    connect(this, &SettingsController::contextSizeChanged, this, &SettingsController::contextWarningChanged);
    refreshModels();
}

void SettingsController::reloadBackends()
{
    m_backends.setItems(m_store->backends());
}

QString SettingsController::currentBackendName() const
{
    return currentBackend().name;
}

QString SettingsController::currentPickerLabel() const
{
    const int row = m_models.indexOf(m_backendId, m_model);
    if (row >= 0)
    {
        const QString label =
            m_models.data(m_models.index(row), ModelListModel::LabelRole).toString();
        if (!label.isEmpty())
        {
            return label;
        }
    }
    const QString host = QUrl(currentBaseUrl()).host();
    return modelPickerLabel(currentBackendName(), currentBaseUrl(), m_model,
                            hostnameFromHostsFile(host));
}

QString SettingsController::currentBaseUrl() const
{
    return currentBackend().baseUrl;
}

Backend SettingsController::currentBackend() const
{
    return m_store->backend(m_backendId);
}

void SettingsController::setCurrentBackendId(const QString &id)
{
    if (m_backendId == id)
        return;
    m_backendId = id;
    m_store->setSetting(QStringLiteral("current_backend"), id);
    emit currentBackendIdChanged();
    emit currentModelIndexChanged();
    emit defaultThinkingModeChanged();
    emit effortChoicesChanged();
    emit contextSizeChanged();
    emit modelCapsChanged();
    probeLoadedContext();
    // The model list already spans all enabled backends, so switching the
    // selected backend does not re-fetch models.
}

void SettingsController::setCurrentModel(const QString &m)
{
    if (m_model == m)
        return;
    m_model = m;
    m_qs.setValue(QStringLiteral("model"), m);
    emit currentModelChanged();
    emit currentModelIndexChanged();
    emit defaultThinkingModeChanged();
    emit effortChoicesChanged();
    emit contextSizeChanged();
    emit modelCapsChanged();
    probeCurrentModel();
}

void SettingsController::setCurrentBackendModel(const QString &backendId, const QString &model)
{
    const bool backendChanged = m_backendId != backendId;
    const bool modelChanged = m_model != model;
    if (!backendChanged && !modelChanged)
    {
        return;
    }
    m_backendId = backendId;
    m_model = model;
    m_store->setSetting(QStringLiteral("current_backend"), backendId);
    m_qs.setValue(QStringLiteral("model"), model);
    if (backendChanged)
    {
        emit currentBackendIdChanged();
    }
    if (modelChanged)
    {
        emit currentModelChanged();
    }
    emit currentModelIndexChanged();
    emit defaultThinkingModeChanged();
    emit effortChoicesChanged();
    emit contextSizeChanged();
    emit modelCapsChanged();
    probeCurrentModel();
}

int SettingsController::currentModelIndex() const
{
    return m_models.indexOf(m_backendId, m_model);
}

int SettingsController::currentPickerIndex() const
{
    const int row = m_models.indexOf(m_backendId, m_model);
    return row < 0 ? -1 : m_pickerModels.mapFromSource(m_models.index(row)).row();
}

void SettingsController::selectPickerIndex(int i)
{
    const QModelIndex src = m_pickerModels.mapToSource(m_pickerModels.index(i, 0));
    if (src.isValid())
    {
        selectModelIndex(src.row());
    }
}

bool SettingsController::modelHidden(const QString &backendId, const QString &model) const
{
    return m_qs.value(QStringLiteral("modelHidden/%1/%2").arg(backendId, model), false).toBool();
}

void SettingsController::setModelHidden(const QString &backendId, const QString &model, bool hidden)
{
    if (backendId.isEmpty() || model.isEmpty() || modelHidden(backendId, model) == hidden)
    {
        return;
    }
    const QString key = QStringLiteral("modelHidden/%1/%2").arg(backendId, model);
    if (hidden)
    {
        m_qs.setValue(key, true);
    }
    else
    {
        m_qs.remove(key);
    }
    m_models.updateHidden(m_models.indexOf(backendId, model), hidden);
    emit modelsChanged();
    emit currentModelIndexChanged();
    // Hiding the model in use moves to the first one still offered.
    if (hidden && backendId == m_backendId && model == m_model)
    {
        const int first = m_pickerModels.rowCount() > 0 ? m_pickerModels.mapToSource(m_pickerModels.index(0, 0)).row() : -1;
        if (first >= 0)
        {
            selectModelIndex(first);
        }
    }
}

bool SettingsController::anyModelThinking() const
{
    for (int i = 0; i < m_models.rowCount(); ++i)
    {
        if (m_models.at(i).thinking)
        {
            return true;
        }
    }
    return false;
}

void SettingsController::selectModelIndex(int i)
{
    const ModelListModel::Entry e = m_models.at(i);
    if (e.model.isEmpty())
    {
        return;
    }
    setCurrentBackendModel(e.backendId, e.model);
}

bool SettingsController::hasModel(const QString &name) const
{
    return !name.isEmpty() && m_models.ids().contains(name);
}

QString SettingsController::availableModel(const QString &preferred) const
{
    if (hasModel(preferred))
        return preferred;
    if (hasModel(m_model))
        return m_model;
    const QStringList ids = m_models.ids();
    return ids.isEmpty() ? QString() : ids.first();
}

void SettingsController::setTemperature(double v)
{
    m_temperature = v;
    m_qs.setValue(QStringLiteral("temperature"), v);
    emit samplingChanged();
}

void SettingsController::setTopP(double v)
{
    m_topP = v;
    m_qs.setValue(QStringLiteral("topP"), v);
    emit samplingChanged();
}

void SettingsController::setMaxTokens(int v)
{
    m_maxTokens = v;
    m_qs.setValue(QStringLiteral("maxTokens"), v);
    emit samplingChanged();
}

void SettingsController::setWebSearchEnabled(bool v)
{
    setBoolPref(&m_webSearchEnabled, QStringLiteral("webSearchEnabled"), v,
                &SettingsController::webSearchChanged);
}

void SettingsController::setWebSearchProvider(const QString &p)
{
    QString n = p.trimmed().toLower();
    if (n != QLatin1String("brave") && n != QLatin1String("tavily") && n != QLatin1String("exa"))
        n = QStringLiteral("brave");
    if (m_webSearchProvider == n)
        return;
    m_webSearchProvider = n;
    m_qs.setValue(QStringLiteral("webSearchProvider"), n);
    emit webSearchChanged();
}

void SettingsController::setWebSearchApiKey(const QString &k)
{
    if (m_webSearchApiKey == k)
        return;
    m_webSearchApiKey = k;
    m_qs.setValue(QStringLiteral("webSearchApiKey"), k);
    emit webSearchChanged();
}

bool SettingsController::webSearchReady() const
{
    return m_webSearchEnabled && !m_webSearchApiKey.trimmed().isEmpty();
}

// Update the image generation server URL and persist it.
void SettingsController::setImageGenUrl(const QString &url)
{
    if (m_imageGenUrl == url)
    {
        return;
    }
    m_imageGenUrl = url;
    m_qs.setValue(QStringLiteral("imageGenUrl"), url);
    emit imageGenSettingsChanged();
}

// Update the image generation token and persist it.
void SettingsController::setImageGenToken(const QString &token)
{
    if (m_imageGenToken == token)
    {
        return;
    }
    m_imageGenToken = token;
    m_qs.setValue(QStringLiteral("imageGenToken"), token);
    emit imageGenSettingsChanged();
}

// True when both URL and token are set (feature is enabled).
bool SettingsController::imageGenReady() const
{
    return !m_imageGenUrl.trimmed().isEmpty() && !m_imageGenToken.trimmed().isEmpty();
}

// Call GET /v1/health on the given server URL and emit the result.
void SettingsController::testImageConnection(const QString &url)
{
    QString trimmed = url.trimmed();
    if (trimmed.isEmpty())
    {
        emit imageGenTestResult(false, QStringLiteral("no server URL"));
        return;
    }
    m_imageGen->testConnection(QUrl(trimmed));
}

void SettingsController::setWebFetchStallSeconds(int seconds)
{
    const int v = clampStallSeconds(seconds);
    if (m_webFetchStallSeconds == v)
        return;
    m_webFetchStallSeconds = v;
    m_qs.setValue(QStringLiteral("webFetchStallSeconds"), v);
    emit webFetchChanged();
}

void SettingsController::setWebFetchTimeoutSeconds(int seconds)
{
    const int v = clampTimeoutSeconds(seconds);
    if (m_webFetchTimeoutSeconds == v)
        return;
    m_webFetchTimeoutSeconds = v;
    m_qs.setValue(QStringLiteral("webFetchTimeoutSeconds"), v);
    emit webFetchChanged();
}

WebFetchOptions SettingsController::webFetchOptions() const
{
    WebFetchOptions o;
    o.stallMs = m_webFetchStallSeconds * 1000;
    o.totalMs = qMax(m_webFetchTimeoutSeconds, m_webFetchStallSeconds) * 1000;
    return o;
}

QString SettingsController::reasoningKeyFor(const QString &backendId, const QString &model) const
{
    return QStringLiteral("modelReasoning/%1/%2").arg(backendId, model);
}

namespace
{

// Known levels, in menu order. Medium stays for models that still use it.
const QStringList kEffortLevels{QStringLiteral("low"), QStringLiteral("medium"),
                                QStringLiteral("high"), QStringLiteral("xhigh")};

// Until a model's row says otherwise.
const QStringList kDefaultEfforts{QStringLiteral("low"), QStringLiteral("medium"),
                                  QStringLiteral("high")};

QString normalizeThinkDefault(QString mode)
{
    mode = mode.trimmed().toLower();
    if (kEffortLevels.contains(mode))
    {
        return mode;
    }
    return {};
}

} // namespace

QString SettingsController::effortLabel(const QString &mode)
{
    const QString m = mode.trimmed().toLower();
    if (m == QLatin1String("low"))
    {
        return QStringLiteral("Low");
    }
    if (m == QLatin1String("medium"))
    {
        return QStringLiteral("Medium");
    }
    if (m == QLatin1String("high"))
    {
        return QStringLiteral("High");
    }
    if (m == QLatin1String("xhigh"))
    {
        return QStringLiteral("XHigh");
    }
    return QStringLiteral("Off");
}

QString SettingsController::thinkDefaultKeyFor(const QString &backendId,
                                               const QString &model) const
{
    return QStringLiteral("modelThinkDefault/%1/%2").arg(backendId, model);
}

QString SettingsController::effortKeyFor(const QString &backendId, const QString &model) const
{
    return QStringLiteral("modelEffort/%1/%2").arg(backendId, model);
}

QString SettingsController::effortServerKeyFor(const QString &backendId,
                                               const QString &model) const
{
    return QStringLiteral("modelEffortServer/%1/%2").arg(backendId, model);
}

QStringList SettingsController::acceptedEffortsFor(const QString &backendId,
                                                   const QString &model) const
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return {};
    }
    const QString key = effortKeyFor(backendId, model);
    if (!m_qs.contains(key))
    {
        return kDefaultEfforts;
    }
    const QStringList parts = m_qs.value(key).toString().split(QLatin1Char(','),
                                                               Qt::SkipEmptyParts);
    QStringList ordered;
    for (const QString &known : kEffortLevels)
    {
        if (parts.contains(known))
        {
            ordered.append(known);
        }
    }
    return ordered;
}

QStringList SettingsController::serverEffortsFor(const QString &backendId,
                                                 const QString &model) const
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return {};
    }
    const QString key = effortServerKeyFor(backendId, model);
    if (!m_qs.contains(key))
    {
        return {};
    }
    const QStringList parts = m_qs.value(key).toString().split(QLatin1Char(','),
                                                               Qt::SkipEmptyParts);
    QStringList ordered;
    for (const QString &known : kEffortLevels)
    {
        if (parts.contains(known))
        {
            ordered.append(known);
        }
    }
    return ordered;
}

void SettingsController::setEffortAccepted(const QString &backendId, const QString &model,
                                           const QString &level, bool on)
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return;
    }
    const QString token = normalizeThinkDefault(level);
    if (token.isEmpty())
    {
        return;
    }
    QStringList cur = acceptedEffortsFor(backendId, model);
    if (cur.contains(token) == on)
    {
        return;
    }
    if (on)
    {
        // A level the server left out stays off. No server list means any level.
        const QStringList permitted = serverEffortsFor(backendId, model);
        if (!permitted.isEmpty() && !permitted.contains(token))
        {
            return;
        }
        cur.append(token);
    }
    else
    {
        cur.removeAll(token);
    }
    QStringList ordered;
    for (const QString &known : kEffortLevels)
    {
        if (cur.contains(known))
        {
            ordered.append(known);
        }
    }
    m_qs.setValue(effortKeyFor(backendId, model), ordered.join(QLatin1Char(',')));
    refreshEffortRow(backendId, model);
    if (backendId == m_backendId && model == m_model)
    {
        emit effortChoicesChanged();
        emit defaultThinkingModeChanged();
    }
}

void SettingsController::setAcceptedEfforts(const QString &backendId, const QString &model,
                                            const QStringList &levels)
{
    if (backendId.isEmpty() || model.isEmpty() || levels.isEmpty())
    {
        return;
    }
    QStringList ordered;
    for (const QString &known : kEffortLevels)
    {
        if (levels.contains(known, Qt::CaseInsensitive))
        {
            ordered.append(known);
        }
    }
    if (ordered.isEmpty() || acceptedEffortsFor(backendId, model) == ordered)
    {
        return;
    }
    m_qs.setValue(effortKeyFor(backendId, model), ordered.join(QLatin1Char(',')));
    refreshEffortRow(backendId, model);
    if (backendId == m_backendId && model == m_model)
    {
        emit effortChoicesChanged();
        emit defaultThinkingModeChanged();
    }
}

void SettingsController::applyServerEfforts(const QString &backendId, const QString &model,
                                            const QStringList &levels)
{
    if (backendId.isEmpty() || model.isEmpty() || levels.isEmpty())
    {
        return;
    }
    QStringList reported;
    for (const QString &known : kEffortLevels)
    {
        if (levels.contains(known, Qt::CaseInsensitive))
        {
            reported.append(known);
        }
    }
    if (reported.isEmpty())
    {
        return;
    }
    m_qs.setValue(effortServerKeyFor(backendId, model), reported.join(QLatin1Char(',')));
    const QString key = effortKeyFor(backendId, model);
    if (!m_qs.contains(key))
    {
        setAcceptedEfforts(backendId, model, reported);
        return;
    }
    // Keep a level the user turned off. Drop one the server does not list.
    const QStringList cur = acceptedEffortsFor(backendId, model);
    QStringList kept;
    for (const QString &level : cur)
    {
        if (reported.contains(level))
        {
            kept.append(level);
        }
    }
    if (kept.isEmpty())
    {
        setAcceptedEfforts(backendId, model, reported);
        return;
    }
    if (kept != cur)
    {
        setAcceptedEfforts(backendId, model, kept);
    }
    refreshEffortRow(backendId, model);
}

QString SettingsController::storedThinkingDefault(const QString &backendId,
                                                  const QString &model) const
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return {};
    }
    const QString key = thinkDefaultKeyFor(backendId, model);
    if (m_qs.contains(key))
    {
        return normalizeThinkDefault(m_qs.value(key).toString());
    }
    // Older builds stored a boolean. It meant Medium, and only while this
    // model still accepts Medium.
    if (m_qs.value(reasoningKeyFor(backendId, model), false).toBool()
        && acceptedEffortsFor(backendId, model).contains(QStringLiteral("medium")))
    {
        return QStringLiteral("medium");
    }
    return {};
}

QString SettingsController::defaultThinkingFor(const QString &backendId,
                                               const QString &model) const
{
    const QString stored = storedThinkingDefault(backendId, model);
    if (stored.isEmpty() || !acceptedEffortsFor(backendId, model).contains(stored))
    {
        return {};
    }
    return stored;
}

QString SettingsController::defaultThinkingMode() const
{
    return defaultThinkingFor(m_backendId, m_model);
}

void SettingsController::setDefaultThinkingFor(const QString &backendId, const QString &model,
                                               const QString &mode)
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return;
    }
    const QString next = normalizeThinkDefault(mode);
    if (!next.isEmpty() && !acceptedEffortsFor(backendId, model).contains(next))
    {
        return;
    }
    // Same effective value: leave the stored word alone. Medium stays stored
    // when this model does not offer it.
    if (defaultThinkingFor(backendId, model) == next)
    {
        return;
    }
    m_qs.setValue(thinkDefaultKeyFor(backendId, model), next);
    refreshEffortRow(backendId, model);
    if (backendId == m_backendId && model == m_model)
    {
        emit defaultThinkingModeChanged();
    }
}

void SettingsController::setDefaultThinkingMode(const QString &mode)
{
    setDefaultThinkingFor(m_backendId, m_model, mode);
}

QVariantList SettingsController::effortCatalog() const
{
    QVariantList out;
    for (const QString &level : kEffortLevels)
    {
        QVariantMap row;
        row.insert(QStringLiteral("value"), level);
        row.insert(QStringLiteral("label"), effortLabel(level));
        out.append(row);
    }
    return out;
}

QVariantList SettingsController::thinkingChoices() const
{
    QVariantList out;
    QVariantMap off;
    off.insert(QStringLiteral("value"), QString());
    off.insert(QStringLiteral("label"), effortLabel({}));
    out.append(off);
    const QStringList levels = acceptedEffortsFor(m_backendId, m_model);
    for (const QString &level : levels)
    {
        QVariantMap row;
        row.insert(QStringLiteral("value"), level);
        row.insert(QStringLiteral("label"), effortLabel(level));
        out.append(row);
    }
    return out;
}

void SettingsController::refreshEffortRow(const QString &backendId, const QString &model)
{
    const int row = m_models.indexOf(backendId, model);
    if (row < 0)
    {
        return;
    }
    const QString levels = acceptedEffortsFor(backendId, model).join(QLatin1Char(','));
    const QString permitted = serverEffortsFor(backendId, model).join(QLatin1Char(','));
    m_models.updateEffort(row, levels, defaultThinkingFor(backendId, model), permitted);
}

QString SettingsController::reasoningEffort() const
{
    return defaultThinkingMode();
}

QString SettingsController::contextKey() const
{
    if (m_backendId.isEmpty() || m_model.isEmpty())
    {
        return QStringLiteral("modelContext/_default");
    }
    return contextKeyFor(m_backendId, m_model);
}

QString SettingsController::contextKeyFor(const QString &backendId, const QString &model) const
{
    return QStringLiteral("modelContext/%1/%2").arg(backendId, model);
}

int SettingsController::contextSizeFor(const QString &backendId, const QString &model) const
{
    const int n = m_qs.value(contextKeyFor(backendId, model), 16384).toInt();
    return n > 0 ? n : 16384;
}

void SettingsController::setModelContextFromText(const QString &backendId, const QString &model,
                                                 const QString &text)
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return;
    }
    int n = parseContextSize(text);
    if (n < 512)
    {
        n = 512;
    }
    if (n > 1048576)
    {
        n = 1048576;
    }
    m_qs.setValue(contextKeyFor(backendId, model), n);
    const int row = m_models.indexOf(backendId, model);
    if (row >= 0)
    {
        m_models.updateContext(row, n, formatContextSize(n));
    }
    if (backendId == m_backendId && model == m_model)
    {
        emit contextSizeChanged();
    }
}

int SettingsController::parseContextSize(const QString &text)
{
    QString s = text.trimmed();
    s.remove(QLatin1Char(','));
    s.remove(QLatin1Char(' '));
    if (s.isEmpty())
    {
        return 16384;
    }
    int mul = 1;
    if (s.endsWith(QLatin1Char('k')) || s.endsWith(QLatin1Char('K')))
    {
        mul = 1024;
        s.chop(1);
    }
    else if (s.endsWith(QLatin1Char('m')) || s.endsWith(QLatin1Char('M')))
    {
        mul = 1024 * 1024;
        s.chop(1);
    }
    bool ok = false;
    const double v = s.toDouble(&ok);
    if (!ok || v <= 0)
    {
        return 16384;
    }
    int n = int(v * mul + 0.5);
    if (n < 512)
    {
        n = 512;
    }
    if (n > 1048576)
    {
        n = 1048576;
    }
    return n;
}

QString SettingsController::formatContextSize(int n)
{
    if (n >= 1024 * 1024 && n % (1024 * 1024) == 0)
    {
        return QString::number(n / (1024 * 1024)) + QLatin1Char('M');
    }
    if (n >= 1024 && n % 1024 == 0)
    {
        return QString::number(n / 1024) + QLatin1Char('K');
    }
    return QString::number(n);
}

int SettingsController::contextSize() const
{
    const int n = m_qs.value(contextKey(), 16384).toInt();
    return n > 0 ? n : 16384;
}

void SettingsController::setContextSize(int n)
{
    if (n < 512)
    {
        n = 512;
    }
    if (n > 1048576)
    {
        n = 1048576;
    }
    if (contextSize() == n)
    {
        return;
    }
    m_qs.setValue(contextKey(), n);
    emit contextSizeChanged();
}

QString SettingsController::contextSizeLabel() const
{
    return formatContextSize(contextSize());
}

void SettingsController::setContextSizeFromText(const QString &text)
{
    setContextSize(parseContextSize(text));
}

void SettingsController::setBoolPref(bool *field, const QString &key, bool v,
                                    void (SettingsController::*sig)())
{
    if (*field == v)
        return;
    *field = v;
    m_qs.setValue(key, v);
    emit (this->*sig)();
}

void SettingsController::setDarkTheme(bool v)
{
    setBoolPref(&m_dark, QStringLiteral("darkTheme"), v, &SettingsController::darkThemeChanged);
}

void SettingsController::setShowReasoning(bool v)
{
    setBoolPref(&m_showReasoning, QStringLiteral("showReasoning"), v,
                &SettingsController::showReasoningChanged);
}

void SettingsController::setShowToolInsights(bool v)
{
    setBoolPref(&m_showToolInsights, QStringLiteral("showToolInsights"), v,
                &SettingsController::showToolInsightsChanged);
}

void SettingsController::setShowArtifactInsights(bool v)
{
    setBoolPref(&m_showArtifactInsights, QStringLiteral("showArtifactInsights"), v,
                &SettingsController::showArtifactInsightsChanged);
}

void SettingsController::setRememberNavigatorState(bool v)
{
    setBoolPref(&m_rememberNav, QStringLiteral("rememberNavigatorState"), v,
                &SettingsController::rememberNavigatorStateChanged);
}

void SettingsController::setNavProjectsOpen(bool v)
{
    setBoolPref(&m_navProjectsOpen, QStringLiteral("navProjectsOpen"), v,
                &SettingsController::navigatorStateChanged);
}

void SettingsController::setNavFavoritesOpen(bool v)
{
    setBoolPref(&m_navFavoritesOpen, QStringLiteral("navFavoritesOpen"), v,
                &SettingsController::navigatorStateChanged);
}

void SettingsController::setNavChatsOpen(bool v)
{
    setBoolPref(&m_navChatsOpen, QStringLiteral("navChatsOpen"), v,
                &SettingsController::navigatorStateChanged);
}

void SettingsController::setEnableArtifacts(bool v)
{
    setBoolPref(&m_enableArtifacts, QStringLiteral("enableArtifacts"), v,
                &SettingsController::enableArtifactsChanged);
}

void SettingsController::setIncludeLocalTime(bool v)
{
    setBoolPref(&m_includeLocalTime, QStringLiteral("includeLocalTime"), v,
                &SettingsController::includeLocalTimeChanged);
}

void SettingsController::setShellEnabled(bool v)
{
    setBoolPref(&m_shellEnabled, QStringLiteral("shellEnabled"), v, &SettingsController::shellEnabledChanged);
}

void SettingsController::setSuggestFreeBackend(bool v)
{
    setBoolPref(&m_suggestFreeBackend, QStringLiteral("suggestFreeBackend"), v,
                &SettingsController::suggestFreeBackendChanged);
}

QVariantList SettingsController::backendsListing(const QString &model, const QString &excludeId) const
{
    QVariantList out;
    for (const Backend &b : m_store->backends())
    {
        if (!b.enabled || b.id == excludeId || m_ollamaBackends.contains(b.id))
        {
            continue;
        }
        if (!m_backendModels.value(b.id).contains(model))
        {
            continue;
        }
        out.append(QVariantMap{{QStringLiteral("backendId"), b.id},
                               {QStringLiteral("label"), backendPickerLabel(b.id, model)}});
    }
    return out;
}

QString SettingsController::backendPickerLabel(const QString &backendId, const QString &model) const
{
    const Backend b = m_store->backend(backendId);
    if (b.id.isEmpty())
    {
        return model;
    }
    return modelPickerLabel(b.name, b.baseUrl, model, hostnameFromHostsFile(QUrl(b.baseUrl).host()));
}

QString SettingsController::skillsFolder() const
{
    return Skills::defaultRoot();
}

QString SettingsController::skillsShellName() const
{
    return ShellCommand::shellName();
}

QVariantList SettingsController::skillsSnapshot() const
{
    QVariantList out;
    for (const Skills::Skill &s : Skills::discover(Skills::roots()))
    {
        out << QVariantMap{{QStringLiteral("name"), s.name},
                           {QStringLiteral("description"), s.description},
                           {QStringLiteral("folder"), s.dir}};
    }
    return out;
}

void SettingsController::openSkillsFolder()
{
    const QString dir = Skills::defaultRoot();
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void SettingsController::setOfficeBinaryPath(const QString &p)
{
    QString v = p.trimmed();
    if (v.startsWith(QLatin1String("file:")))
        v = QUrl(v).toLocalFile();
    if (v.startsWith(QLatin1Char('~'))
        && (v.size() == 1 || v.at(1) == QLatin1Char('/') || v.at(1) == QLatin1Char('\\')))
        v = QDir::homePath() + v.mid(1);
    if (m_officeBinaryPath == v)
        return;
    m_officeBinaryPath = v;
    m_qs.setValue(QStringLiteral("officeBinaryPath"), v);
    emit officeBinaryPathChanged();
}

void SettingsController::setPdftotextBinaryPath(const QString &p)
{
    QString v = p.trimmed();
    if (v.startsWith(QLatin1String("file:")))
        v = QUrl(v).toLocalFile();
    if (v.startsWith(QLatin1Char('~'))
        && (v.size() == 1 || v.at(1) == QLatin1Char('/') || v.at(1) == QLatin1Char('\\')))
        v = QDir::homePath() + v.mid(1);
    if (m_pdftotextBinaryPath == v)
        return;
    m_pdftotextBinaryPath = v;
    m_qs.setValue(QStringLiteral("pdftotextBinaryPath"), v);
    emit pdftotextBinaryPathChanged();
}

QString SettingsController::pdftotextDetectedPath() const
{
    return PdfExtract::pdftotextPath({});
}

QString SettingsController::resolvePdftotext(const QString &overridePath) const
{
    return PdfExtract::pdftotextPath(overridePath);
}

QString SettingsController::officeDetectedPath() const
{
    return DocxExport::sofficePath({});
}

QString SettingsController::resolveOfficeBinary(const QString &overridePath) const
{
    return DocxExport::sofficePath(overridePath);
}

QString SettingsController::capUserKey(const QString &feat) const
{
    return capUserKeyFor(m_backendId, m_model, feat);
}

QString SettingsController::capUserKeyFor(const QString &backendId, const QString &model,
                                          const QString &feat) const
{
    return QStringLiteral("modelCapsUser/%1/%2/%3").arg(backendId, model, feat);
}

QString SettingsController::capHintKey(const QString &backendId, const QString &model,
                                       const QString &feat) const
{
    return QStringLiteral("modelCapsHint/%1/%2/%3").arg(backendId, model, feat);
}

bool SettingsController::capHint(const QString &feat) const
{
    if (m_backendId.isEmpty() || m_model.isEmpty())
    {
        return false;
    }
    return m_qs.value(capHintKey(m_backendId, m_model, feat), false).toBool();
}

bool SettingsController::capEffective(const QString &feat) const
{
    return capEffectiveFor(m_backendId, m_model, feat);
}

bool SettingsController::capEffectiveFor(const QString &backendId, const QString &model,
                                         const QString &feat) const
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return false;
    }
    const QString uk = capUserKeyFor(backendId, model, feat);
    if (m_qs.contains(uk))
    {
        return m_qs.value(uk).toBool();
    }
    const QString hk = capHintKey(backendId, model, feat);
    if (m_qs.contains(hk))
    {
        return m_qs.value(hk).toBool();
    }
    // No probe or stored hint yet: fall back to the name-based guess so the
    // matrix shows a sensible default the user can accept or override.
    const ModelCaps g = capsFromModelId(model);
    if (feat == QLatin1String("vision"))
    {
        return g.vision;
    }
    if (feat == QLatin1String("tools"))
    {
        return g.tools;
    }
    if (feat == QLatin1String("thinking"))
    {
        return g.thinking;
    }
    if (feat == QLatin1String("audio"))
    {
        return g.audio;
    }
    return false;
}

bool SettingsController::advertisedFor(const QString &backendId, const QString &model) const
{
    return m_qs.value(QStringLiteral("modelCapsHintSource/%1/%2").arg(backendId, model)).toString()
        == QLatin1String("ollama");
}

bool SettingsController::overriddenFor(const QString &backendId, const QString &model) const
{
    return m_qs.contains(capUserKeyFor(backendId, model, QStringLiteral("vision")))
        || m_qs.contains(capUserKeyFor(backendId, model, QStringLiteral("tools")))
        || m_qs.contains(capUserKeyFor(backendId, model, QStringLiteral("thinking")))
        || m_qs.contains(capUserKeyFor(backendId, model, QStringLiteral("audio")));
}

void SettingsController::refreshModelCaps(const QString &backendId, const QString &model)
{
    const int row = m_models.indexOf(backendId, model);
    if (row < 0)
    {
        return;
    }
    m_models.updateCaps(row, capEffectiveFor(backendId, model, QStringLiteral("vision")),
                        capEffectiveFor(backendId, model, QStringLiteral("tools")),
                        capEffectiveFor(backendId, model, QStringLiteral("thinking")),
                        capEffectiveFor(backendId, model, QStringLiteral("audio")),
                        advertisedFor(backendId, model), overriddenFor(backendId, model));
}

void SettingsController::setModelCap(const QString &backendId, const QString &model,
                                     const QString &feat, bool value)
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return;
    }
    m_qs.setValue(capUserKeyFor(backendId, model, feat), value);
    refreshModelCaps(backendId, model);
    emit modelsChanged();
    if (backendId == m_backendId && model == m_model)
    {
        emit modelCapsChanged();
    }
}

void SettingsController::resetModelCapsFor(const QString &backendId, const QString &model)
{
    if (backendId.isEmpty() || model.isEmpty())
    {
        return;
    }
    for (const QString &feat : {QStringLiteral("vision"), QStringLiteral("tools"),
                                QStringLiteral("thinking"), QStringLiteral("audio")})
    {
        m_qs.remove(capUserKeyFor(backendId, model, feat));
    }
    refreshModelCaps(backendId, model);
    emit modelsChanged();
    if (backendId == m_backendId && model == m_model)
    {
        emit modelCapsChanged();
    }
}

void SettingsController::setCapUser(const QString &feat, bool v)
{
    if (m_backendId.isEmpty() || m_model.isEmpty())
    {
        return;
    }
    if (capEffective(feat) == v)
    {
        return;
    }
    m_qs.setValue(capUserKey(feat), v);
    emit modelCapsChanged();
}

bool SettingsController::modelVision() const
{
    return capEffective(QStringLiteral("vision"));
}

void SettingsController::setModelVision(bool v)
{
    setCapUser(QStringLiteral("vision"), v);
}

bool SettingsController::modelTools() const
{
    return capEffective(QStringLiteral("tools"));
}

void SettingsController::setModelTools(bool v)
{
    setCapUser(QStringLiteral("tools"), v);
}

bool SettingsController::modelThinking() const
{
    return capEffective(QStringLiteral("thinking"));
}

void SettingsController::setModelThinking(bool v)
{
    setCapUser(QStringLiteral("thinking"), v);
}

bool SettingsController::modelAudio() const
{
    return capEffective(QStringLiteral("audio"));
}

void SettingsController::setModelAudio(bool v)
{
    setCapUser(QStringLiteral("audio"), v);
}

bool SettingsController::hintVision() const
{
    return capHint(QStringLiteral("vision"));
}

bool SettingsController::hintTools() const
{
    return capHint(QStringLiteral("tools"));
}

bool SettingsController::hintThinking() const
{
    return capHint(QStringLiteral("thinking"));
}

bool SettingsController::hintAudio() const
{
    return capHint(QStringLiteral("audio"));
}

bool SettingsController::modelCapsOverridden() const
{
    if (m_backendId.isEmpty() || m_model.isEmpty())
    {
        return false;
    }
    return m_qs.contains(capUserKey(QStringLiteral("vision")))
        || m_qs.contains(capUserKey(QStringLiteral("tools")))
        || m_qs.contains(capUserKey(QStringLiteral("thinking")))
        || m_qs.contains(capUserKey(QStringLiteral("audio")));
}

QString SettingsController::modelCapsSource() const
{
    if (m_backendId.isEmpty() || m_model.isEmpty())
    {
        return QStringLiteral("Select a model to set capabilities.");
    }
    if (modelCapsOverridden())
    {
        return QStringLiteral("Custom — overrides the detected hint for this model.");
    }
    const QString src =
        m_qs.value(QStringLiteral("modelCapsHintSource/%1/%2").arg(m_backendId, m_model)).toString();
    if (src == QLatin1String("ollama"))
    {
        return QStringLiteral("From Ollama /api/show. Toggle to override.");
    }
    if (src == QLatin1String("name"))
    {
        return QStringLiteral("Guessed from the model name. Toggle to override.");
    }
    return QStringLiteral("No advertisement yet — defaults off. Toggle to set, or wait for a probe.");
}

void SettingsController::resetModelCaps()
{
    if (m_backendId.isEmpty() || m_model.isEmpty())
    {
        return;
    }
    m_qs.remove(capUserKey(QStringLiteral("vision")));
    m_qs.remove(capUserKey(QStringLiteral("tools")));
    m_qs.remove(capUserKey(QStringLiteral("thinking")));
    m_qs.remove(capUserKey(QStringLiteral("audio")));
    emit modelCapsChanged();
}

void SettingsController::probeCurrentModel()
{
    const Backend b = currentBackend();
    if (b.baseUrl.isEmpty() || m_model.isEmpty())
    {
        return;
    }
    m_probeBackend = b.id;
    m_probeModel = m_model;
    const QString visionHint = capHintKey(b.id, m_model, QStringLiteral("vision"));
    if (!m_qs.contains(visionHint))
    {
        const ModelCaps guess = capsFromModelId(m_model);
        m_qs.setValue(visionHint, guess.vision);
        m_qs.setValue(capHintKey(b.id, m_model, QStringLiteral("tools")), guess.tools);
        m_qs.setValue(capHintKey(b.id, m_model, QStringLiteral("thinking")), guess.thinking);
        m_qs.setValue(capHintKey(b.id, m_model, QStringLiteral("audio")), guess.audio);
        m_qs.setValue(QStringLiteral("modelCapsHintSource/%1/%2").arg(b.id, m_model),
                      QStringLiteral("name"));
        emit modelCapsChanged();
    }
    m_client->probeModel(b.baseUrl, b.apiKey, m_model);
    probeLoadedContext();
}

void SettingsController::probeLoadedContext()
{
    const Backend b = currentBackend();
    if (b.baseUrl.isEmpty() || m_model.isEmpty())
    {
        return;
    }
    m_client->probeLoadedContext(b.baseUrl, b.apiKey, b.id, m_model);
}

void SettingsController::onLoadedContextProbed(const QString &backendId, const QString &model, int context)
{
    if (backendId != m_backendId || model != m_model)
    {
        return; // an answer about a model that is no longer selected
    }
    if (context == m_loadedContext && backendId == m_loadedContextBackend && model == m_loadedContextModel)
    {
        return;
    }
    m_loadedContext = context;
    m_loadedContextBackend = backendId;
    m_loadedContextModel = model;
    emit contextWarningChanged();
}

int SettingsController::serverContext() const
{
    if (m_loadedContextBackend != m_backendId || m_loadedContextModel != m_model)
    {
        return 0;
    }
    return m_loadedContext > 0 && m_loadedContext < contextSize() ? m_loadedContext : 0;
}

QString SettingsController::contextWarningLabel() const
{
    const int n = serverContext();
    return n > 0 ? QStringLiteral("server context %1").arg(formatContextSize(n)) : QString();
}

QString SettingsController::contextWarning() const
{
    const int n = serverContext();
    if (n <= 0)
    {
        return {};
    }
    return QStringLiteral(
               "%1 loaded %2 with a context of %3, not the %4 set here, and cuts off whatever does not fit: "
               "usually the instructions and tool definitions at the start. The model may not take more than "
               "%3, or the server may keep a lower limit of its own: lower the size here to match, or raise "
               "the limit on the server.")
        .arg(currentBackendName(), m_model, formatContextSize(n), formatContextSize(contextSize()));
}

void SettingsController::onModelProbed(const QString &model, bool vision, bool tools, bool thinking,
                                       bool audio, bool advertised)
{
    if (model != m_probeModel)
    {
        return;
    }
    const QString backendId = m_probeBackend.isEmpty() ? m_backendId : m_probeBackend;
    if (backendId.isEmpty())
    {
        return;
    }
    m_qs.setValue(capHintKey(backendId, model, QStringLiteral("vision")), vision);
    m_qs.setValue(capHintKey(backendId, model, QStringLiteral("tools")), tools);
    m_qs.setValue(capHintKey(backendId, model, QStringLiteral("thinking")), thinking);
    m_qs.setValue(capHintKey(backendId, model, QStringLiteral("audio")), audio);
    m_qs.setValue(QStringLiteral("modelCapsHintSource/%1/%2").arg(backendId, model),
                  advertised ? QStringLiteral("ollama") : QStringLiteral("name"));
    refreshModelCaps(backendId, model);
    emit modelsChanged();
    if (backendId == m_backendId && model == m_model)
    {
        emit modelCapsChanged();
    }
}

void SettingsController::setCompactionThreshold(int percent)
{
    percent = Compact::clampThreshold(percent);
    if (m_compactionThreshold == percent)
    {
        return;
    }
    m_compactionThreshold = percent;
    m_qs.setValue(QStringLiteral("compactionThreshold"), percent);
    emit compactionThresholdChanged();
}

bool SettingsController::hasWebEngine() const
{
#ifdef SHAMMY_WEBENGINE
    return true;
#else
    return false;
#endif
}

void SettingsController::refreshModels()
{
    m_backendModels.clear();
    m_backendErrors.clear();
    m_pendingBackends.clear();

    const QList<Backend> all = m_store->backends();
    QList<Backend> enabled;
    for (const Backend &b : all)
    {
        if (b.enabled && !b.baseUrl.trimmed().isEmpty())
        {
            enabled.append(b);
        }
    }
    if (enabled.isEmpty())
    {
        rebuildModelList(true);
        m_modelsError = all.isEmpty() ? QStringLiteral("No backends configured")
                                      : QStringLiteral("No enabled backend has a URL");
        emit modelsErrorChanged();
        m_loadingModels = false;
        emit loadingModelsChanged();
        return;
    }
    m_modelsError.clear();
    emit modelsErrorChanged();
    m_loadingModels = true;
    emit loadingModelsChanged();
    for (const Backend &b : enabled)
    {
        m_pendingBackends.insert(b.id);
        m_client->listModels(b.baseUrl, b.apiKey, b.id);
        m_client->detectOllama(b.baseUrl, b.apiKey, b.id);
    }
}

void SettingsController::rebuildModelList(bool complete)
{
    QList<ModelListModel::Entry> entries;
    for (const Backend &b : m_store->backends())
    {
        if (!b.enabled)
        {
            continue;
        }
        for (const QString &m : m_backendModels.value(b.id))
        {
            ModelListModel::Entry e;
            e.backendId = b.id;
            e.backendName = b.name;
            e.baseUrl = b.baseUrl;
            e.displayHost = hostnameFromHostsFile(QUrl(b.baseUrl).host());
            e.model = m;
            e.vision = capEffectiveFor(b.id, m, QStringLiteral("vision"));
            e.tools = capEffectiveFor(b.id, m, QStringLiteral("tools"));
            e.thinking = capEffectiveFor(b.id, m, QStringLiteral("thinking"));
            e.audio = capEffectiveFor(b.id, m, QStringLiteral("audio"));
            e.advertised = advertisedFor(b.id, m);
            e.overridden = overriddenFor(b.id, m);
            e.context = contextSizeFor(b.id, m);
            e.contextLabel = formatContextSize(e.context);
            e.effortLevels = acceptedEffortsFor(b.id, m).join(QLatin1Char(','));
            e.effortDefault = defaultThinkingFor(b.id, m);
            e.effortPermitted = serverEffortsFor(b.id, m).join(QLatin1Char(','));
            e.hidden = modelHidden(b.id, m);
            entries.append(e);
        }
    }
    m_models.setEntries(entries);
    emit currentModelIndexChanged();
    emit modelsChanged();
    if (!complete)
    {
        return;
    }
    // All enabled backends have reported: settle the selection, on a model the
    // picker offers.
    const int row = m_models.indexOf(m_backendId, m_model);
    if ((row < 0 || m_models.at(row).hidden) && m_pickerModels.rowCount() > 0)
    {
        selectModelIndex(m_pickerModels.mapToSource(m_pickerModels.index(0, 0)).row());
    }
    else
    {
        probeCurrentModel();
    }
}

void SettingsController::saveBackend(const QString &id, const QString &name, const QString &url,
                                     const QString &apiKey)
{
    Backend b = m_store->backend(id);
    if (b.id.isEmpty())
    {
        b.id = id.isEmpty() ? newId() : id;
        b.createdAt = nowMs();
    }
    b.name = name;
    b.baseUrl = url;
    b.apiKey = apiKey;
    m_store->upsertBackend(b);
    refreshModels();
}

void SettingsController::addBackend()
{
    Backend b;
    b.id = newId();
    b.name = QStringLiteral("Custom");
    b.baseUrl = QStringLiteral("http://127.0.0.1:11434/v1");
    b.createdAt = nowMs();
    m_store->upsertBackend(b);
    refreshModels();
}

void SettingsController::removeBackend(const QString &id)
{
    m_store->deleteBackend(id);
    // The aggregate model list is rebuilt across the remaining enabled backends;
    // if the current selection lived on the removed backend it is re-pointed.
    refreshModels();
}

QString SettingsController::makeId() const
{
    return newId();
}

QVariantList SettingsController::backendSnapshot() const
{
    QVariantList out;
    for (const Backend &b : m_store->backends())
    {
        QVariantMap row;
        row.insert(QStringLiteral("backendId"), b.id);
        row.insert(QStringLiteral("name"), b.name);
        row.insert(QStringLiteral("baseUrl"), b.baseUrl);
        row.insert(QStringLiteral("apiKey"), b.apiKey);
        row.insert(QStringLiteral("enabled"), b.enabled);
        out.append(row);
    }
    return out;
}

void SettingsController::applyBackendSnapshot(const QVariantList &rows)
{
    QSet<QString> keep;
    for (const QVariant &v : rows)
    {
        const QVariantMap m = v.toMap();
        Backend b = m_store->backend(m.value(QStringLiteral("backendId")).toString());
        if (b.id.isEmpty())
        {
            b.id = m.value(QStringLiteral("backendId")).toString();
            if (b.id.isEmpty())
            {
                b.id = newId();
            }
            b.createdAt = nowMs();
        }
        b.name = m.value(QStringLiteral("name")).toString();
        b.baseUrl = m.value(QStringLiteral("baseUrl")).toString();
        b.apiKey = m.value(QStringLiteral("apiKey")).toString();
        b.enabled = m.value(QStringLiteral("enabled"), true).toBool();
        keep.insert(b.id);
        m_store->upsertBackend(b);
    }
    const QList<Backend> existing = m_store->backends();
    for (const Backend &b : existing)
    {
        if (!keep.contains(b.id))
        {
            m_store->deleteBackend(b.id);
        }
    }
    reloadBackends();
    // Re-fan-out across the new set of enabled backends; rebuildModelList settles
    // the current selection (auto-picks if it no longer exists).
    refreshModels();
}
