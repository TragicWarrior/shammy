#pragma once

#include "controllers/McpController.h"
#include "controllers/ProjectController.h"
#include "controllers/SettingsController.h"
#include "models/ConversationListModel.h"
#include "models/MessageListModel.h"
#include "models/SimpleListModels.h"
#include "openai/ChatTypes.h"
#include "openai/OpenAiClient.h"
#include "persist/Store.h"
#include "artifacts/FileImport.h"
#include "compact/Compactor.h"
#include "imagegen/ImageGen.h"
#include "shell/ShellCommand.h"
#include "skills/Skills.h"
#include "websearch/WebSearch.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariant>
#include <QVector>

class QEvent;
class QMimeData;

// Output tokens over the time the model spent writing them. Empty until a
// fraction of a second has passed, so the first token does not flash a spike.
QString formatTokensPerSecond(int outputTokens, qint64 elapsedMs);

class ChatController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(MessageListModel *messages READ messages CONSTANT)
    Q_PROPERTY(ConversationListModel *conversations READ conversations CONSTANT)
    Q_PROPERTY(ConversationListModel *favorites READ favorites CONSTANT)
    Q_PROPERTY(ConversationListModel *projectConversations READ projectConversations CONSTANT)
    Q_PROPERTY(ConversationListModel *projectFavorites READ projectFavorites CONSTANT)
    // The chats of the project the sidebar has expanded, listed under its name.
    Q_PROPERTY(ConversationListModel *expandedProjectChats READ expandedProjectChats CONSTANT)
    Q_PROPERTY(bool privateSession READ privateSession NOTIFY conversationChanged)
    Q_PROPERTY(ArtifactListModel *artifacts READ artifacts CONSTANT)
    Q_PROPERTY(bool streaming READ streaming NOTIFY streamingChanged)
    Q_PROPERTY(QString conversationId READ conversationId NOTIFY conversationChanged)
    Q_PROPERTY(QString conversationProjectName READ conversationProjectName NOTIFY conversationChanged)
    // The project the current chat belongs to; empty for a plain or private chat.
    Q_PROPERTY(QString conversationProjectId READ conversationProjectId NOTIFY conversationChanged)
    Q_PROPERTY(QString generatingConversationId READ generatingConversationId NOTIFY generatingConversationChanged)
    Q_PROPERTY(QString errorBanner READ errorBanner NOTIFY errorBannerChanged)
    Q_PROPERTY(QString composerText READ composerText WRITE setComposerText NOTIFY composerTextChanged)
    Q_PROPERTY(QString replyQuote READ replyQuote NOTIFY replyQuoteChanged)
    Q_PROPERTY(QStringList pendingAttachments READ pendingAttachments NOTIFY pendingAttachmentsChanged)
    // True while an attached Word, spreadsheet or PDF file is still being turned
    // into text; the message can be sent once it is done.
    Q_PROPERTY(bool attachmentsBusy READ attachmentsBusy NOTIFY pendingAttachmentsChanged)
    Q_PROPERTY(bool fileDropHover READ fileDropHover NOTIFY fileDropHoverChanged)
    Q_PROPERTY(bool artifactPaneOpen READ artifactPaneOpen WRITE setArtifactPaneOpen NOTIFY artifactPaneOpenChanged)
    Q_PROPERTY(int currentArtifactIndex READ currentArtifactIndex WRITE setCurrentArtifactIndex NOTIFY currentArtifactIndexChanged)
    Q_PROPERTY(int currentArtifactVersion READ currentArtifactVersion WRITE setCurrentArtifactVersion NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(QString currentArtifactContent READ currentArtifactContent NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(QString currentArtifactPreviewHtml READ currentArtifactPreviewHtml NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(QUrl currentArtifactPreviewUrl READ currentArtifactPreviewUrl NOTIFY currentArtifactPreviewUrlChanged)
    Q_PROPERTY(QString currentArtifactTitle READ currentArtifactTitle NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(QString currentArtifactType READ currentArtifactType NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(bool currentArtifactHtml READ currentArtifactHtml NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(bool currentArtifactCanPreview READ currentArtifactCanPreview NOTIFY currentArtifactVersionChanged)
    Q_PROPERTY(bool wordExportAvailable READ wordExportAvailable NOTIFY wordExportAvailableChanged)
    Q_PROPERTY(bool wordExportBusy READ wordExportBusy NOTIFY wordExportBusyChanged)
    Q_PROPERTY(bool permissionOpen READ permissionOpen NOTIFY permissionChanged)
    Q_PROPERTY(QString permissionTool READ permissionTool NOTIFY permissionChanged)
    Q_PROPERTY(QString permissionServer READ permissionServer NOTIFY permissionChanged)
    Q_PROPERTY(QString permissionArgs READ permissionArgs NOTIFY permissionChanged)
    // "mcp", or "shell" for a command line (permissionArgs is then the command).
    Q_PROPERTY(QString permissionKind READ permissionKind NOTIFY permissionChanged)
    // Send-time offer when the chat's llama.cpp server has no free slot: the
    // other enabled servers that list the same model and answered with a free
    // slot. Dismissing sends on the busy server, which queues the request.
    Q_PROPERTY(bool backendSuggestOpen READ backendSuggestOpen NOTIFY backendSuggestChanged)
    Q_PROPERTY(QString backendSuggestBusy READ backendSuggestBusy NOTIFY backendSuggestChanged)
    Q_PROPERTY(QVariantList backendSuggestOptions READ backendSuggestOptions NOTIFY backendSuggestChanged)
    Q_PROPERTY(QString searchQuery READ searchQuery WRITE setSearchQuery NOTIFY searchQueryChanged)
    Q_PROPERTY(QString emptyHint READ emptyHint NOTIFY emptyHintChanged)
    Q_PROPERTY(QString thinkingMode READ thinkingMode WRITE setThinkingMode NOTIFY thinkingModeChanged)
    // The stored mode when this model accepts it, otherwise Off. The stored
    // word is left as it is, so another model can still use it.
    Q_PROPERTY(QString activeThinkingMode READ activeThinkingMode NOTIFY thinkingModeChanged)
    Q_PROPERTY(QString thinkingModeLabel READ thinkingModeLabel NOTIFY thinkingModeChanged)
    Q_PROPERTY(int contextUsed READ contextUsed NOTIFY contextUsageChanged)
    Q_PROPERTY(int contextLimit READ contextLimit NOTIFY contextUsageChanged)
    Q_PROPERTY(QString contextUsageLabel READ contextUsageLabel NOTIFY contextUsageChanged)
    // Decode rate of the reply on screen. Empty when this chat has no rate yet.
    Q_PROPERTY(QString tokensPerSecondLabel READ tokensPerSecondLabel NOTIFY tokensPerSecondChanged)
    Q_PROPERTY(bool compacting READ compacting NOTIFY compactingChanged)
    Q_PROPERTY(QString compactStatus READ compactStatus NOTIFY compactStatusChanged)
    Q_PROPERTY(bool webSearch READ webSearch WRITE setWebSearch NOTIFY webSearchChanged)
    Q_PROPERTY(bool webSearchAvailable READ webSearchAvailable NOTIFY webSearchAvailableChanged)
    Q_PROPERTY(QString toolActivity READ toolActivity NOTIFY toolActivityChanged)
    // Assistant message that owns the in-flight tool row. Empty when no tool
    // is running, and while another conversation is on screen.
    Q_PROPERTY(QString toolActivityMessageId READ toolActivityMessageId
               NOTIFY toolActivityMessageIdChanged)
    Q_PROPERTY(QString imageActivity READ imageActivity NOTIFY imageActivityChanged)
    Q_PROPERTY(QString imageActivityJobId READ imageActivityJobId NOTIFY imageActivityChanged)
    Q_PROPERTY(bool imageUpscaleRunning READ imageUpscaleRunning NOTIFY imageActivityChanged)
    Q_PROPERTY(int imageUpscaleScale READ imageUpscaleScale NOTIFY imageActivityChanged)
    Q_PROPERTY(int imageRevision READ imageRevision NOTIFY imageRevisionChanged)
    Q_PROPERTY(int artifactsRevision READ artifactsRevision NOTIFY artifactsRevisionChanged)
public:
    ChatController(Store *store, OpenAiClient *client, McpController *mcp,
                   ProjectController *projects, SettingsController *settings,
                   QObject *parent = nullptr);

    MessageListModel *messages() { return &m_messages; }
    // The page fetcher behind the web tools; exposed so tests can point it at a local server.
    WebSearch *webSearch() { return &m_web; }
    ConversationListModel *conversations() { return &m_conversations; }
    ConversationListModel *favorites() { return &m_favorites; }
    ConversationListModel *projectConversations() { return &m_projectConversations; }
    ConversationListModel *projectFavorites() { return &m_projectFavorites; }
    ConversationListModel *expandedProjectChats() { return &m_expandedProjectChats; }
    bool privateSession() const { return m_private; }
    ArtifactListModel *artifacts() { return &m_artifacts; }
    int artifactsRevision() const { return m_artifactsRevision; }

    bool streaming() const { return m_streaming; }
    QString conversationId() const { return m_convId; }
    QString conversationProjectName() const;
    QString conversationProjectId() const;
    QString generatingConversationId() const { return m_genConvId; }
    QString errorBanner() const { return m_errorBanner; }
    QString composerText() const { return m_composer; }
    void setComposerText(const QString &t);
    QString replyQuote() const { return m_replyQuote; }
    QStringList pendingAttachments() const;
    bool attachmentsBusy() const;
    bool fileDropHover() const { return m_fileDropHover; }
    bool artifactPaneOpen() const { return m_artifactPaneOpen; }
    void setArtifactPaneOpen(bool v);
    int currentArtifactIndex() const { return m_artIndex; }
    void setCurrentArtifactIndex(int i);
    int currentArtifactVersion() const { return m_artVersion; }
    void setCurrentArtifactVersion(int v);
    QString currentArtifactContent() const;
    QString currentArtifactPreviewHtml() const;
    QUrl currentArtifactPreviewUrl() const { return m_previewUrl; }
    QString currentArtifactTitle() const;
    QString currentArtifactType() const;
    bool currentArtifactHtml() const;
    bool currentArtifactCanPreview() const;
    bool wordExportAvailable() const;
    bool wordExportBusy() const { return m_wordExportBusy; }
    bool permissionOpen() const { return m_permOpen; }
    QString permissionTool() const { return m_permTool; }
    QString permissionServer() const { return m_permServer; }
    QString permissionArgs() const { return m_permArgs; }
    QString permissionKind() const { return m_permKind; }
    bool backendSuggestOpen() const { return m_slotPromptOpen; }
    QString backendSuggestBusy() const { return m_slotBusyLabel; }
    QVariantList backendSuggestOptions() const { return m_slotOptions; }
    // True while a send waits on the free-slot check or its offer is open.
    bool sendGatePending() const { return m_sendGatePending || m_slotPromptOpen; }
    QString searchQuery() const { return m_search; }
    void setSearchQuery(const QString &q);
    QString emptyHint() const;
    QString thinkingMode() const { return m_thinkingMode; }
    void setThinkingMode(const QString &mode);
    QString activeThinkingMode() const;
    QString thinkingModeLabel() const;
    int contextUsed() const { return m_contextUsed; }
    int contextLimit() const;
    QString contextUsageLabel() const;
    QString tokensPerSecondLabel() const;
    bool compacting() const { return m_compacting; }
    QString compactStatus() const { return m_compactStatus; }
    bool webSearch() const { return m_webSearch; }
    void setWebSearch(bool v);
    bool webSearchAvailable() const;
    QString toolActivity() const { return m_toolActivity; }
    QString toolActivityMessageId() const { return m_toolActivityMessageId; }
    QString imageActivity() const { return m_imageActivity; }
    QString imageActivityJobId() const { return m_imageActivityJobId; }
    bool imageUpscaleRunning() const { return m_imageUpscaleRunning; }
    int imageUpscaleScale() const { return m_imageUpscaleScale; }
    int imageRevision() const { return m_imageRevision; }

    Q_INVOKABLE void newChat();
    Q_INVOKABLE void newPrivateChat();
    Q_INVOKABLE void startProjectChat(const QString &text);
    Q_INVOKABLE void openConversation(const QString &id);
    // Sends the composer text and attachments. Returns false when nothing was
    // sent (a reply is still streaming, attachments are still converting, or
    // there is nothing to send), so the composer keeps what was typed.
    Q_INVOKABLE bool send();
    Q_INVOKABLE void stop();
    Q_INVOKABLE void regenerate();
    Q_INVOKABLE void editAndResend(const QString &messageId, const QString &newText);
    Q_INVOKABLE void replyToSelection(const QString &text);
    Q_INVOKABLE void clearReplyQuote();
    Q_INVOKABLE void copyText(const QString &text);
    Q_INVOKABLE void attachFile(const QString &urlOrPath);
    Q_INVOKABLE bool pasteClipboard();
    Q_INVOKABLE bool pasteClipboardImage();
    Q_INVOKABLE void removeAttachment(int index);
    Q_INVOKABLE void renameConversation(const QString &id, const QString &title);
    Q_INVOKABLE void deleteConversation(const QString &id);
    Q_INVOKABLE void togglePin(const QString &id);
    Q_INVOKABLE void moveToProject(const QString &id, const QString &projectId);
    // The project whose chats expandedProjectChats() lists; empty when the
    // sidebar has none expanded. The sidebar calls this when its expanded
    // project changes; reloadHistory() keeps the list current.
    Q_INVOKABLE void setExpandedProject(const QString &projectId);
    Q_INVOKABLE void resolvePermission(const QString &decision);
    // The offer's buttons: send this turn on the chosen server (the chat keeps
    // it), or send on the busy one, which queues the request.
    Q_INVOKABLE void chooseBackendSuggestion(const QString &backendId);
    Q_INVOKABLE void dismissBackendSuggestion();
    Q_INVOKABLE void openArtifact(const QString &identifier);
    Q_INVOKABLE QVariantList artifactsForMessage(const QString &messageId) const;
    Q_INVOKABLE void openCurrentArtifactInBrowser();
    Q_INVOKABLE void saveCurrentArtifact(const QString &destPath);
    Q_INVOKABLE void exportCurrentArtifactToWord(const QString &destPath);
    Q_INVOKABLE QUrl suggestedWordExportUrl() const;
    // Look up the image files for a tool message and return the PNG path, URL and metadata.
    Q_INVOKABLE QVariantMap imageForMessage(const QString &toolContent) const;
    // Copy the PNG file at `path` to `dest` (overwrite if it exists); false on failure.
    // Where the image Save as dialog starts: a dated .png in the folder last
    // saved to this run, else the home folder.
    Q_INVOKABLE QUrl suggestedImageSaveUrl() const;
    Q_INVOKABLE bool saveImageAs(const QString &path, const QUrl &dest);
    // Load the PNG at `path` into the system clipboard as an image; false on failure.
    Q_INVOKABLE bool copyImageToClipboard(const QString &path);
    // Ask the image server to upscale a finished image by 2 or by 4.
    Q_INVOKABLE void upscaleImage(const QString &jobId, int scale);
    Q_INVOKABLE void reloadHistory();
    // How long typing in the search box must pause before the search runs.
    static constexpr int kSearchDelayMs = 180;
    Q_INVOKABLE void compact(const QString &extra = {});
    Q_INVOKABLE QVariantList matchingSlashCommands(const QString &text) const;

signals:
    void streamingChanged();
    void conversationChanged();
    // The user committed a composer message. The chat list pins to it.
    void userMessageSent();
    void generatingConversationChanged();
    void errorBannerChanged();
    void composerTextChanged();
    void replyQuoteChanged();
    void pendingAttachmentsChanged();
    void fileDropHoverChanged();
    void artifactPaneOpenChanged();
    void currentArtifactIndexChanged();
    void currentArtifactVersionChanged();
    void currentArtifactPreviewUrlChanged();
    void permissionChanged();
    void backendSuggestChanged();
    void searchQueryChanged();
    void emptyHintChanged();
    void thinkingModeChanged();
    void contextUsageChanged();
    void tokensPerSecondChanged();
    void compactingChanged();
    void compactStatusChanged();
    void webSearchChanged();
    void webSearchAvailableChanged();
    void toolActivityChanged();
    void toolActivityMessageIdChanged();
    void imageActivityChanged();
    void imageRevisionChanged();
    void artifactsRevisionChanged();
    void wordExportAvailableChanged();
    void wordExportBusyChanged();

private:
    struct AccTool
    {
        QString id;
        QString name;
        QString arguments;
    };

    void ensureConversation();
    void startGeneration();
    void onChunk(const QString &text);
    void onReasoning(const QString &text);
    void onToolDelta(int index, const QString &id, const QString &name, const QString &args);
    void onFinished(const QString &reason);
    void onFailed(const QString &err);
    void persistLastAssistant();
    void finishInterruptedReply();
    void extractArtifactsFrom(const ChatMessage &m);
    void loadArtifacts();
    void applyArtifactItems(const QList<Artifact> &items);
    bool shouldForceFinalWrite(const QJsonArray &leftoverCalls) const;
    QVector<ChatMessage> apiHistory() const;
    QString systemPrompt() const;
    void beginAssistant();
    // Generation runs against a single "generating conversation" that may differ
    // from the visible one. While attached (generating == visible) these helpers
    // drive the live model; while detached they drive m_genMessages so the stream
    // keeps running in the background without touching what the user is viewing.
    void detachGeneration();
    void endGeneration();
    void genAppend(const ChatMessage &m);
    void genAppendAssistantDelta(const QString &text);
    void genAppendReasoningDelta(const QString &text);
    void genFinishLast();
    void genSetLastToolCalls(const QString &json);
    void genSetLastContent(const QString &text);
    void genRemoveLast();
    ChatMessage genLast() const;
    QVector<ChatMessage> genAllMessages() const;
    void runPendingTools();
    void executeOneTool();
    void dropMessagesFrom(int from);
    void finishToolMessage(const QString &toolCallId, const QString &name, const QString &content);
    bool webSearchActive() const;
    void setToolActivity(const QString &s);
    // Remember which assistant message owns the current tool round.
    void setGenToolMessageId(const QString &id);
    // Publish that id only while its chat is the one on screen.
    void publishToolActivityMessageId();
    QJsonArray assembledToolCalls() const;
    Artifact currentArtifact() const;
    void syncCurrentArtifact();
    void writePreviewFile();
    void setError(const QString &s);
    void applyDefaultThinking();
    bool enqueueImageBytes(const QByteArray &bytes, const QString &mime, const QString &title);
    void persistThinkingMode();
    void persistMessage(const Message &m);
    void onWordExportDone(const QString &err);
    void beginSession(bool priv);
    void refreshContextUsage();
    void onUsage(int promptTokens, int completionTokens, int totalTokens);
    // Count text the model just wrote, and fold a finished request into the rate.
    void noteGeneratedText(const QString &text);
    void rollTpsLeg();
    void resetTps();
    void publishTps();
    static int estimateTokens(const QString &text);
    void maybeAutoCompact();
    bool contextOverCompactThreshold() const;
    QString summarizedArtifactNote(const QVector<ChatMessage> &msgs) const;
    void retargetCompactArtifacts(const QStringList &fromIds, const QString &toId);
    // keepTurns 0 uses the default: two user turns when automatic, one when manual.
    void startCompact(const QString &extra, bool automatic, int keepTurns = 0);
    void onCompactCompleted(const QString &text, const QString &finishReason);
    void onCompactFailed(const QString &err);
    void finishCompacting();
    // Sends the prompt that send() held back while the pre-send compaction ran.
    void resumePendingSend();
    // The tail of send(): the pre-send compaction check, then the reply. Runs
    // once the free-slot check has settled (or was skipped).
    void sendTail();
    // Asks the chat's server for a free slot before the request goes out. True
    // when the send must wait for slotsProbed() (or its offer) before sendTail.
    bool gateOnFreeBackend();
    void onSlotsProbed(const QString &backendId, OpenAiClient::SlotStatus status);
    // After every offered server has answered: the dialog when one has a free
    // slot, otherwise the send goes out on the busy server and queues.
    void offerOrSend();
    void closeBackendSuggestion();
    void setCompactStatus(const QString &s);
    bool eventFilter(QObject *watched, QEvent *event) override;
    void setFileDropHover(bool v);
    bool tryAttachPath(const QString &path, QString *error);
    void enqueuePaste(const QString &text);
    void clearPending();
    QList<QUrl> clipboardLocalUrls(const QMimeData *md) const;

    struct PendingAttach
    {
        enum Type
        {
            File,
            Image,
            Paste
        } type = File;
        quint64 id = 0;
        QString label;
        QString rest;
        QString path;
        ContentPart image;
        QString paste;
        // Word, spreadsheet and PDF files are converted as soon as they are
        // attached, off the UI thread; sending waits until `converting` clears.
        Attach::Kind kind = Attach::Kind::Text;
        bool converting = false;
        QList<FileImport::Item> converted;
    };
    FileImport::Tools fileTools() const;
    void finishAttachConversion(quint64 id, const FileImport::Result &result);
    QString attachmentsText(QVector<ContentPart> *images) const;

    Store *m_store = nullptr;
    OpenAiClient *m_client = nullptr;
    McpController *m_mcp = nullptr;
    ProjectController *m_projects = nullptr;
    SettingsController *m_settings = nullptr;
    WebSearch m_web;
    ImageGen m_imageGen;
    // Separate from generation so an upscale does not cancel a picture being drawn.
    ImageGen m_imageUpscale;
    ShellCommand m_shell;
    // Read again for every reply, so that a skill added or edited is seen at once.
    QList<Skills::Skill> m_skills;
    MessageListModel m_messages;
    ConversationListModel m_conversations;
    ConversationListModel m_favorites;
    ConversationListModel m_projectConversations;
    ConversationListModel m_projectFavorites;
    ConversationListModel m_expandedProjectChats;
    // The project the sidebar has expanded in its Projects section.
    QString m_sidebarProjectId;
    ArtifactListModel m_artifacts;
    QHash<QString, QVariantList> m_artifactsByMessage;
    Artifact m_currentArtifact;
    int m_artifactsRevision = 0;
    QString m_convId;
    QString m_composer;
    QString m_replyQuote;
    QVector<PendingAttach> m_pending;
    quint64 m_attachSeq = 0;
    bool m_fileDropHover = false;
    QString m_errorBanner;
    bool m_streaming = false;
    bool m_private = false;
    // Background generation context. m_genConvId is non-empty whenever a
    // generation is in flight (attached or not); m_genAttached is true when the
    // live model currently reflects it. m_genMessages holds the working message
    // list while detached; the model/backend/thinking are captured at start so a
    // detached tool loop keeps using the generating chat's settings.
    QString m_genConvId;
    bool m_genAttached = false;
    bool m_genPrivate = false;
    QString m_genModel;
    QString m_genBackendId;
    QString m_genThinking;
    // The template named its levels after this turn was sent. One resend, then stop.
    bool m_effortRetried = false;
    QVector<ChatMessage> m_genMessages;
    bool m_webSearch = true;
    // Connections to the current image generation job so later jobs
    // cannot reach an old lambda.
    QMetaObject::Connection m_imageGenProgressConn;
    QMetaObject::Connection m_imageGenFinishedConn;
    QMetaObject::Connection m_imageGenFailedConn;
    QMetaObject::Connection m_imageUpscaleProgressConn;
    QMetaObject::Connection m_imageUpscaleFinishedConn;
    QMetaObject::Connection m_imageUpscaleFailedConn;
    QString m_toolActivity;
    // Shown to QML. Empty when this view is not the generating chat.
    QString m_toolActivityMessageId;
    // Kept across a chat switch so coming back can show the same bubble.
    QString m_genToolMessageId;
    QString m_imageActivity;
    QString m_imageActivityJobId;
    bool m_imageUpscaleRunning = false;
    // 2 or 4 while that upscale runs, otherwise 0. Hides only that button.
    int m_imageUpscaleScale = 0;
    // Bumped when an upscale is saved, so the bubble lists it under the original.
    int m_imageRevision = 0;
    void showImageActivity(const QString &jobId, const QString &text, bool running);
    bool m_artifactPaneOpen = false;
    bool m_wordExportBusy = false;
    int m_artIndex = 0;
    int m_artVersion = 1;
    QUrl m_previewUrl;
    QString m_previewHtml;
    int m_previewSeq = 0;
    QString m_search;
    // Searching waits for a pause in typing, so each keystroke is not a query.
    QTimer m_searchTimer;
    int m_toolRounds = 0;
    bool m_forceFinalWrite = false;
    int m_finalWriteAttempts = 0;
    // Set when an image has been shown in this generation to prevent
    // the final-write re-prompt from confusing the model after a caption.
    bool m_imageShown = false;
    // Folder of the last image saved with Save as, for this run only (not stored).
    QString m_lastImageSaveDir;

    QMap<int, AccTool> m_accTools;
    QSet<QString> m_toolFingerprints;
    QJsonArray m_pendingToolQueue;
    int m_pendingToolI = 0;
    // Bumped whenever a generation ends. Tool results arrive asynchronously and
    // carry the value they were dispatched under; a stale one is dropped.
    quint64 m_toolEpoch = 0;
    bool m_permOpen = false;
    QString m_permTool;
    QString m_permServer;
    QString m_permArgs;
    QString m_permKind;
    // Free-slot check gating a send, and its offer. The gated send belongs to
    // m_slotConvId; a probe that answers after the chat moved on is dropped.
    bool m_sendGatePending = false;
    QString m_slotConvId;
    QString m_slotGateBackendId;
    QString m_slotModel;
    QString m_slotBusyLabel;
    QVariantList m_slotOptions;
    // Offered servers, in picker order, and the ones that answered with a free
    // slot. m_slotAsked counts the answers still owed.
    QVariantList m_slotCandidates;
    QSet<QString> m_slotFree;
    int m_slotAsked = 0;
    bool m_slotPromptOpen = false;
    // Approved with "Once": lets the call that is retried right after through.
    bool m_permOnce = false;
    QString m_permToolId;
    QSet<QString> m_sessionAllow;
    QString m_thinkingMode;
    int m_contextUsed = 0;
    int m_promptTokensEst = 0;
    // Last total the server reported for m_serverUsageConv. -1 means the
    // character estimate is all we have (a chat just opened, or just compacted).
    int m_serverUsage = -1;
    QString m_serverUsageConv;
    // Decode rate for m_tpsConvId. The clock runs only while a request is
    // writing; tool time between requests is not included. A leg is one
    // model request. The server's completion count replaces the estimate.
    QElapsedTimer m_tpsTimer;
    qint64 m_tpsFrozenMs = 0;
    int m_tpsTokensBefore = 0;
    int m_tpsCharsLeg = 0;
    int m_tpsEstLeg = 0;
    int m_tpsServerLeg = -1;
    QString m_tpsConvId;
    QString m_tpsShown;
    bool m_compacting = false;
    // Set by send() when the chat is already over the window before the prompt
    // goes out: the user message is stored, compaction runs first, and the
    // generation starts once the summary is applied. Cleared by resume, stop
    // and a failed compact, or when the chat moves on.
    bool m_pendingSend = false;
    bool m_autoCompact = false;
    bool m_suppressAutoCompact = false;
    // Automatic compacts since the last user send. The first keeps two user
    // turns. One follow-up keeps one. A third pass does not run.
    int m_autoCompactPasses = 0;
    QString m_compactStatus;
    QString m_compactConvId;
    Compact::Plan m_pendingPlan;
    int m_usedBeforeCompact = 0;
};
