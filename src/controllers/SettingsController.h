#pragma once

#include "models/SimpleListModels.h"
#include "openai/OpenAiClient.h"
#include "persist/Store.h"
#include "websearch/WebSearch.h"

class ImageGen;

#include <QMap>
#include <QObject>
#include <QSet>
#include <QSettings>
#include <QStringList>
#include <QVariantList>

class SettingsController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(BackendListModel *backends READ backends CONSTANT)
    Q_PROPERTY(ModelListModel *models READ models CONSTANT)
    // The models the picker offers: `models` less the hidden ones.
    Q_PROPERTY(QAbstractItemModel *pickerModels READ pickerModels CONSTANT)
    Q_PROPERTY(int currentPickerIndex READ currentPickerIndex NOTIFY currentModelIndexChanged)
    Q_PROPERTY(QString currentBackendId READ currentBackendId WRITE setCurrentBackendId NOTIFY currentBackendIdChanged)
    Q_PROPERTY(QString currentModel READ currentModel WRITE setCurrentModel NOTIFY currentModelChanged)
    Q_PROPERTY(int currentModelIndex READ currentModelIndex NOTIFY currentModelIndexChanged)
    Q_PROPERTY(bool anyModelThinking READ anyModelThinking NOTIFY modelsChanged)
    Q_PROPERTY(QString currentBackendName READ currentBackendName NOTIFY currentBackendIdChanged)
    // The closed model picker. Same text as the row: server, then model.
    Q_PROPERTY(QString currentPickerLabel READ currentPickerLabel NOTIFY currentModelIndexChanged)
    Q_PROPERTY(QString currentBaseUrl READ currentBaseUrl NOTIFY currentBackendIdChanged)
    Q_PROPERTY(double temperature READ temperature WRITE setTemperature NOTIFY samplingChanged)
    Q_PROPERTY(double topP READ topP WRITE setTopP NOTIFY samplingChanged)
    Q_PROPERTY(int maxTokens READ maxTokens WRITE setMaxTokens NOTIFY samplingChanged)
    Q_PROPERTY(QString defaultThinkingMode READ defaultThinkingMode WRITE setDefaultThinkingMode NOTIFY defaultThinkingModeChanged)
    // Off plus the levels the current model accepts. The chat menu uses this.
    Q_PROPERTY(QVariantList thinkingChoices READ thinkingChoices NOTIFY effortChoicesChanged)
    // Every known level, in order: low, medium, high, xhigh.
    Q_PROPERTY(QVariantList effortCatalog READ effortCatalog CONSTANT)
    Q_PROPERTY(int contextSize READ contextSize WRITE setContextSize NOTIFY contextSizeChanged)
    Q_PROPERTY(QString contextSizeLabel READ contextSizeLabel NOTIFY contextSizeChanged)
    // The context size the server really loaded the current model with, when it
    // says (Ollama does, once the model is loaded) and it is smaller than the one
    // set here: the server then cuts prompts short without saying so. 0 and
    // empty when there is nothing to warn about.
    Q_PROPERTY(int serverContext READ serverContext NOTIFY contextWarningChanged)
    Q_PROPERTY(QString contextWarningLabel READ contextWarningLabel NOTIFY contextWarningChanged)
    Q_PROPERTY(QString contextWarning READ contextWarning NOTIFY contextWarningChanged)
    Q_PROPERTY(bool darkTheme READ darkTheme WRITE setDarkTheme NOTIFY darkThemeChanged)
    Q_PROPERTY(bool showReasoning READ showReasoning WRITE setShowReasoning NOTIFY showReasoningChanged)
    Q_PROPERTY(bool showToolInsights READ showToolInsights WRITE setShowToolInsights NOTIFY showToolInsightsChanged)
    Q_PROPERTY(bool showArtifactInsights READ showArtifactInsights WRITE setShowArtifactInsights NOTIFY showArtifactInsightsChanged)
    Q_PROPERTY(bool rememberNavigatorState READ rememberNavigatorState WRITE setRememberNavigatorState NOTIFY rememberNavigatorStateChanged)
    Q_PROPERTY(bool navProjectsOpen READ navProjectsOpen WRITE setNavProjectsOpen NOTIFY navigatorStateChanged)
    Q_PROPERTY(bool navFavoritesOpen READ navFavoritesOpen WRITE setNavFavoritesOpen NOTIFY navigatorStateChanged)
    Q_PROPERTY(bool navChatsOpen READ navChatsOpen WRITE setNavChatsOpen NOTIFY navigatorStateChanged)
    Q_PROPERTY(bool enableArtifacts READ enableArtifacts WRITE setEnableArtifacts NOTIFY enableArtifactsChanged)
    Q_PROPERTY(bool includeLocalTime READ includeLocalTime WRITE setIncludeLocalTime NOTIFY includeLocalTimeChanged)
    // Lets the model run commands (run_command), each one approved by the user. Off by default.
    Q_PROPERTY(bool shellEnabled READ shellEnabled WRITE setShellEnabled NOTIFY shellEnabledChanged)
    // On: before a send, a llama.cpp server is asked for a free slot, and when it
    // has none, other enabled servers listing the same model are offered.
    Q_PROPERTY(bool suggestFreeBackend READ suggestFreeBackend WRITE setSuggestFreeBackend NOTIFY suggestFreeBackendChanged)
    Q_PROPERTY(QString skillsFolder READ skillsFolder CONSTANT)
    Q_PROPERTY(QString skillsShellName READ skillsShellName CONSTANT)
    Q_PROPERTY(QString officeBinaryPath READ officeBinaryPath WRITE setOfficeBinaryPath NOTIFY officeBinaryPathChanged)
    Q_PROPERTY(QString officeDetectedPath READ officeDetectedPath CONSTANT)
    Q_PROPERTY(QString pdftotextBinaryPath READ pdftotextBinaryPath WRITE setPdftotextBinaryPath NOTIFY pdftotextBinaryPathChanged)
    Q_PROPERTY(QString pdftotextDetectedPath READ pdftotextDetectedPath CONSTANT)
    Q_PROPERTY(int compactionThreshold READ compactionThreshold WRITE setCompactionThreshold NOTIFY compactionThresholdChanged)
    Q_PROPERTY(bool hasWebEngine READ hasWebEngine CONSTANT)
    Q_PROPERTY(QString modelsError READ modelsError NOTIFY modelsErrorChanged)
    Q_PROPERTY(bool loadingModels READ loadingModels NOTIFY loadingModelsChanged)
    Q_PROPERTY(bool modelVision READ modelVision WRITE setModelVision NOTIFY modelCapsChanged)
    Q_PROPERTY(bool modelTools READ modelTools WRITE setModelTools NOTIFY modelCapsChanged)
    Q_PROPERTY(bool modelThinking READ modelThinking WRITE setModelThinking NOTIFY modelCapsChanged)
    Q_PROPERTY(bool modelAudio READ modelAudio WRITE setModelAudio NOTIFY modelCapsChanged)
    Q_PROPERTY(QString modelCapsSource READ modelCapsSource NOTIFY modelCapsChanged)
    Q_PROPERTY(bool modelCapsOverridden READ modelCapsOverridden NOTIFY modelCapsChanged)
    Q_PROPERTY(bool webSearchEnabled READ webSearchEnabled WRITE setWebSearchEnabled NOTIFY webSearchChanged)
    Q_PROPERTY(QString webSearchProvider READ webSearchProvider WRITE setWebSearchProvider NOTIFY webSearchChanged)
    Q_PROPERTY(QString webSearchApiKey READ webSearchApiKey WRITE setWebSearchApiKey NOTIFY webSearchChanged)
    Q_PROPERTY(bool webSearchReady READ webSearchReady NOTIFY webSearchChanged)
    // Page fetches: how long with no data before giving up (Advanced), and the
    // most time one fetch may take in total (Web search). Both in seconds.
    Q_PROPERTY(int webFetchStallSeconds READ webFetchStallSeconds WRITE setWebFetchStallSeconds NOTIFY webFetchChanged)
    Q_PROPERTY(int webFetchTimeoutSeconds READ webFetchTimeoutSeconds WRITE setWebFetchTimeoutSeconds NOTIFY webFetchChanged)
    Q_PROPERTY(int webFetchStallMin READ webFetchStallMin CONSTANT)
    Q_PROPERTY(int webFetchStallMax READ webFetchStallMax CONSTANT)
    Q_PROPERTY(int webFetchStallDefault READ webFetchStallDefault CONSTANT)
    Q_PROPERTY(int webFetchTimeoutMin READ webFetchTimeoutMin CONSTANT)
    Q_PROPERTY(int webFetchTimeoutMax READ webFetchTimeoutMax CONSTANT)
    Q_PROPERTY(int webFetchTimeoutDefault READ webFetchTimeoutDefault CONSTANT)
public:
    SettingsController(Store *store, OpenAiClient *client, QObject *parent = nullptr);

    BackendListModel *backends() { return &m_backends; }
    ModelListModel *models() { return &m_models; }
    QAbstractItemModel *pickerModels() { return &m_pickerModels; }
    int currentPickerIndex() const;
    Q_INVOKABLE void selectPickerIndex(int i);
    // A hidden model is not offered for selection outside Settings, and is not
    // switched to when a chat that used it is opened.
    Q_INVOKABLE void setModelHidden(const QString &backendId, const QString &model, bool hidden);
    bool modelHidden(const QString &backendId, const QString &model) const;

    QString currentBackendId() const { return m_backendId; }
    void setCurrentBackendId(const QString &id);
    QString currentModel() const { return m_model; }
    void setCurrentModel(const QString &m);
    int currentModelIndex() const;
    bool anyModelThinking() const;
    void setCurrentBackendModel(const QString &backendId, const QString &model);
    Q_INVOKABLE void selectModelIndex(int i);
    bool hasModel(const QString &name) const;
    QString availableModel(const QString &preferred = {}) const;
    QString currentBackendName() const;
    QString currentPickerLabel() const;
    QString currentBaseUrl() const;
    Backend currentBackend() const;
    // True once the backend has answered Ollama's /api/version: chats then go
    // to Ollama's own API, which honors the context size.
    bool backendIsOllama(const QString &backendId) const { return m_ollamaBackends.contains(backendId); }

    double temperature() const { return m_temperature; }
    void setTemperature(double v);
    double topP() const { return m_topP; }
    void setTopP(double v);
    int maxTokens() const { return m_maxTokens; }
    void setMaxTokens(int v);
    QString defaultThinkingMode() const;
    void setDefaultThinkingMode(const QString &mode);
    QVariantList thinkingChoices() const;
    QVariantList effortCatalog() const;
    // "Off", "Low", "Medium", "High", or "XHigh".
    static QString effortLabel(const QString &mode);
    // Levels this model accepts. Unset means low, medium, and high.
    QStringList acceptedEffortsFor(const QString &backendId, const QString &model) const;
    // Levels the server named. Empty when it has not said, and then any known
    // level can be turned on.
    QStringList serverEffortsFor(const QString &backendId, const QString &model) const;
    Q_INVOKABLE void setEffortAccepted(const QString &backendId, const QString &model,
                                       const QString &level, bool on);
    // Replace the accepted set. Unknown names are dropped. An empty list is ignored.
    void setAcceptedEfforts(const QString &backendId, const QString &model,
                            const QStringList &levels);
    // Levels the server reported for this model. With nothing saved, this list
    // is stored. A saved list only loses levels the server left out.
    void applyServerEfforts(const QString &backendId, const QString &model,
                            const QStringList &levels);
    // The default for new chats, or empty when the stored one is not accepted.
    Q_INVOKABLE QString defaultThinkingFor(const QString &backendId, const QString &model) const;
    Q_INVOKABLE void setDefaultThinkingFor(const QString &backendId, const QString &model,
                                           const QString &mode);
    QString reasoningEffort() const;
    int contextSize() const;
    // The context window configured for a specific backend and model, in tokens.
    int contextSizeFor(const QString &backendId, const QString &model) const;
    void setContextSize(int n);
    QString contextSizeLabel() const;
    int serverContext() const;
    QString contextWarningLabel() const;
    QString contextWarning() const;
    // Asks the server again; called once a reply has finished, when the model
    // is sure to be loaded.
    void probeLoadedContext();
    Q_INVOKABLE void setContextSizeFromText(const QString &text);
    Q_INVOKABLE void setModelContextFromText(const QString &backendId, const QString &model,
                                             const QString &text);
    static int parseContextSize(const QString &text);
    static QString formatContextSize(int n);
    bool darkTheme() const { return m_dark; }
    void setDarkTheme(bool v);
    bool showReasoning() const { return m_showReasoning; }
    void setShowReasoning(bool v);
    bool showToolInsights() const { return m_showToolInsights; }
    void setShowToolInsights(bool v);
    bool showArtifactInsights() const { return m_showArtifactInsights; }
    void setShowArtifactInsights(bool v);
    bool rememberNavigatorState() const { return m_rememberNav; }
    void setRememberNavigatorState(bool v);
    bool navProjectsOpen() const { return m_navProjectsOpen; }
    void setNavProjectsOpen(bool v);
    bool navFavoritesOpen() const { return m_navFavoritesOpen; }
    void setNavFavoritesOpen(bool v);
    bool navChatsOpen() const { return m_navChatsOpen; }
    void setNavChatsOpen(bool v);
    bool enableArtifacts() const { return m_enableArtifacts; }
    void setEnableArtifacts(bool v);
    bool includeLocalTime() const { return m_includeLocalTime; }
    void setIncludeLocalTime(bool v);
    bool shellEnabled() const { return m_shellEnabled; }
    void setShellEnabled(bool v);
    bool suggestFreeBackend() const { return m_suggestFreeBackend; }
    void setSuggestFreeBackend(bool v);
    // The enabled backends that list `model`, each as {backendId, label}, with
    // `label` naming the server the way the model picker does. `excludeId` and
    // Ollama servers are left out; Ollama has no slots to check.
    QVariantList backendsListing(const QString &model, const QString &excludeId) const;
    // How `backendId` and `model` are named together in the model picker.
    QString backendPickerLabel(const QString &backendId, const QString &model) const;
    QString skillsFolder() const;
    QString skillsShellName() const;
    // The installed skills, read afresh: [{name, description, folder}].
    Q_INVOKABLE QVariantList skillsSnapshot() const;
    // Opens the skills folder in the file manager, creating it first.
    Q_INVOKABLE void openSkillsFolder();
    QString officeBinaryPath() const { return m_officeBinaryPath; }
    void setOfficeBinaryPath(const QString &p);
    QString officeDetectedPath() const;
    Q_INVOKABLE QString resolveOfficeBinary(const QString &overridePath) const;
    // pdftotext, which reads PDFs: PDFs are supported only while one is found.
    QString pdftotextBinaryPath() const { return m_pdftotextBinaryPath; }
    void setPdftotextBinaryPath(const QString &p);
    QString pdftotextDetectedPath() const;
    Q_INVOKABLE QString resolvePdftotext(const QString &overridePath) const;
    int compactionThreshold() const { return m_compactionThreshold; }
    void setCompactionThreshold(int percent);
    bool hasWebEngine() const;
    QString modelsError() const { return m_modelsError; }
    bool loadingModels() const { return m_loadingModels; }
    bool modelVision() const;
    void setModelVision(bool v);
    bool modelTools() const;
    void setModelTools(bool v);
    bool modelThinking() const;
    void setModelThinking(bool v);
    bool modelAudio() const;
    void setModelAudio(bool v);
    bool hintVision() const;
    bool hintTools() const;
    bool hintThinking() const;
    bool hintAudio() const;
    QString modelCapsSource() const;
    bool modelCapsOverridden() const;
    Q_INVOKABLE void resetModelCaps();
    // Per-(backend, model) capability configuration for the model matrix.
    Q_INVOKABLE void setModelCap(const QString &backendId, const QString &model, const QString &feat,
                                 bool value);
    Q_INVOKABLE void resetModelCapsFor(const QString &backendId, const QString &model);
    bool webSearchEnabled() const { return m_webSearchEnabled; }
    void setWebSearchEnabled(bool v);
    QString webSearchProvider() const { return m_webSearchProvider; }
    void setWebSearchProvider(const QString &p);
    QString webSearchApiKey() const { return m_webSearchApiKey; }
    void setWebSearchApiKey(const QString &k);
    bool webSearchReady() const;

    Q_PROPERTY(QString imageGenUrl READ imageGenUrl WRITE setImageGenUrl NOTIFY imageGenSettingsChanged)
    Q_PROPERTY(QString imageGenToken READ imageGenToken WRITE setImageGenToken NOTIFY imageGenSettingsChanged)
    Q_PROPERTY(bool imageGenReady READ imageGenReady NOTIFY imageGenSettingsChanged)
    QString imageGenUrl() const { return m_imageGenUrl; }
    void setImageGenUrl(const QString &url);
    QString imageGenToken() const { return m_imageGenToken; }
    void setImageGenToken(const QString &token);
    bool imageGenReady() const;
    Q_INVOKABLE void testImageConnection(const QString &url);

    int webFetchStallSeconds() const { return m_webFetchStallSeconds; }
    void setWebFetchStallSeconds(int seconds);
    int webFetchTimeoutSeconds() const { return m_webFetchTimeoutSeconds; }
    void setWebFetchTimeoutSeconds(int seconds);
    int webFetchStallMin() const { return WebFetchOptions::kMinStallSeconds; }
    int webFetchStallMax() const { return WebFetchOptions::kMaxStallSeconds; }
    int webFetchStallDefault() const { return WebFetchOptions::kDefaultStallSeconds; }
    int webFetchTimeoutMin() const { return WebFetchOptions::kMinTotalSeconds; }
    int webFetchTimeoutMax() const { return WebFetchOptions::kMaxTotalSeconds; }
    int webFetchTimeoutDefault() const { return WebFetchOptions::kDefaultTotalSeconds; }
    // The two limits as WebSearch::fetch wants them. The total is never shorter
    // than the stall time, whatever was typed into either field.
    WebFetchOptions webFetchOptions() const;

    Q_INVOKABLE void refreshModels();
    Q_INVOKABLE void saveBackend(const QString &id, const QString &name, const QString &url,
                                 const QString &apiKey);
    Q_INVOKABLE void addBackend();
    Q_INVOKABLE void removeBackend(const QString &id);
    Q_INVOKABLE QString makeId() const;
    Q_INVOKABLE QVariantList backendSnapshot() const;
    Q_INVOKABLE void applyBackendSnapshot(const QVariantList &rows);

signals:
    void currentBackendIdChanged();
    void currentModelChanged();
    void currentModelIndexChanged();
    void modelsChanged();
    void samplingChanged();
    void defaultThinkingModeChanged();
    void effortChoicesChanged();
    void contextSizeChanged();
    void contextWarningChanged();
    void darkThemeChanged();
    void showReasoningChanged();
    void showToolInsightsChanged();
    void showArtifactInsightsChanged();
    void rememberNavigatorStateChanged();
    void navigatorStateChanged();
    void enableArtifactsChanged();
    void includeLocalTimeChanged();
    void shellEnabledChanged();
    void suggestFreeBackendChanged();
    void officeBinaryPathChanged();
    void pdftotextBinaryPathChanged();
    void compactionThresholdChanged();
    void modelsErrorChanged();
    void loadingModelsChanged();
    void modelCapsChanged();
    void webSearchChanged();
    void imageGenSettingsChanged();
    void webFetchChanged();
    void imageGenTestResult(bool ok, const QString &message);

private:
    void reloadBackends();
    void rebuildModelList(bool complete);
    QString reasoningKeyFor(const QString &backendId, const QString &model) const;
    QString thinkDefaultKeyFor(const QString &backendId, const QString &model) const;
    QString effortKeyFor(const QString &backendId, const QString &model) const;
    QString effortServerKeyFor(const QString &backendId, const QString &model) const;
    QString storedThinkingDefault(const QString &backendId, const QString &model) const;
    void refreshEffortRow(const QString &backendId, const QString &model);
    QString contextKey() const;
    QString contextKeyFor(const QString &backendId, const QString &model) const;
    QString capUserKey(const QString &feat) const;
    QString capUserKeyFor(const QString &backendId, const QString &model, const QString &feat) const;
    QString capHintKey(const QString &backendId, const QString &model, const QString &feat) const;
    bool capEffective(const QString &feat) const;
    bool capEffectiveFor(const QString &backendId, const QString &model, const QString &feat) const;
    bool advertisedFor(const QString &backendId, const QString &model) const;
    bool overriddenFor(const QString &backendId, const QString &model) const;
    void refreshModelCaps(const QString &backendId, const QString &model);
    bool capHint(const QString &feat) const;
    void setCapUser(const QString &feat, bool v);
    void probeCurrentModel();
    void setBoolPref(bool *field, const QString &key, bool v, void (SettingsController::*sig)());
    void onModelProbed(const QString &model, bool vision, bool tools, bool thinking, bool audio,
                       bool advertised);
    void onLoadedContextProbed(const QString &backendId, const QString &model, int context);
    Store *m_store = nullptr;
    OpenAiClient *m_client = nullptr;
    BackendListModel m_backends;
    ModelListModel m_models;
    PickerModelsProxy m_pickerModels{&m_models};
    QMap<QString, QStringList> m_backendModels;
    QMap<QString, QString> m_backendErrors;
    QSet<QString> m_pendingBackends;
    QSet<QString> m_ollamaBackends;
    QString m_backendId;
    QString m_model;
    double m_temperature = 0.7;
    double m_topP = 1.0;
    int m_maxTokens = 0;
    bool m_dark = true;
    bool m_showReasoning = true;
    bool m_showToolInsights = false;
    bool m_showArtifactInsights = false;
    bool m_rememberNav = false;
    bool m_navProjectsOpen = false;
    bool m_navFavoritesOpen = false;
    bool m_navChatsOpen = false;
    bool m_enableArtifacts = true;
    bool m_includeLocalTime = true;
    bool m_shellEnabled = false;
    bool m_suggestFreeBackend = true;
    QString m_officeBinaryPath;
    QString m_pdftotextBinaryPath;
    int m_compactionThreshold = 80;
    QString m_modelsError;
    bool m_loadingModels = false;
    QString m_probeBackend;
    QString m_probeModel;
    // What the server reported, and for which model: stale once either changes.
    int m_loadedContext = 0;
    QString m_loadedContextBackend;
    QString m_loadedContextModel;
    QSettings m_qs;
    bool m_webSearchEnabled = false;
    QString m_webSearchProvider = QStringLiteral("brave");
    QString m_webSearchApiKey;
    int m_webFetchStallSeconds = WebFetchOptions::kDefaultStallSeconds;
    int m_webFetchTimeoutSeconds = WebFetchOptions::kDefaultTotalSeconds;
    QString m_imageGenUrl;
    QString m_imageGenToken;
    ImageGen *m_imageGen = nullptr;
};
