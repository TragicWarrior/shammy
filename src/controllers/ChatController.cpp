#include "controllers/ChatController.h"
#include "imagegen/ImageGen.h"
#include "openai/ModelCaps.h"
#include "Util.h"
#include "artifacts/ArtifactExtractor.h"
#include "artifacts/Attach.h"
#include "artifacts/DocxExport.h"
#include "artifacts/HtmlDocument.h"
#include "openai/ToolCallXml.h"

#include <QBuffer>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QStandardPaths>
#include <QThread>
#include <QImage>
#include <QTextDocument>
#include <QHash>
#include <QSet>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QVariantMap>
#include <QMimeData>
#include <QMimeDatabase>
#include <QDateTime>
#include <QLocale>
#include <QStringList>
#include <QTimeZone>
#include <QUrl>
#include <QVariant>
#include <QWindow>
#include <utility>

static const char *kSystem = R"(You are Shammy, a local desktop assistant talking to a model served over an OpenAI-compatible API (Ollama, llama.cpp, or similar).

If tools are provided, call them instead of describing what they would do. Do not invent tool results.
When web_fetch is listed, use it to read a URL the user shares (README, docs, article). Do not say you cannot browse.
When web_search is listed, use it for open-ended live questions without a specific URL.)";

static QString localTimePromptLine()
{
    const QDateTime now = QDateTime::currentDateTime();
    const QTimeZone tz = QTimeZone::systemTimeZone();
    const QString iana = QString::fromUtf8(tz.id());
    const int secs = tz.offsetFromUtc(now);
    const QChar sign = secs >= 0 ? QLatin1Char('+') : QLatin1Char('-');
    const int abs = qAbs(secs);
    const QString off = QStringLiteral("%1%2:%3")
                            .arg(sign)
                            .arg(abs / 3600, 2, 10, QLatin1Char('0'))
                            .arg((abs % 3600) / 60, 2, 10, QLatin1Char('0'));
    const QLocale en(QLocale::English, QLocale::UnitedStates);
    const QString stamp = en.toString(now, QStringLiteral("dddd, dd MMMM yyyy, HH:mm"));
    QString zone = iana;
    const QString abbr = tz.abbreviation(now);
    if (!abbr.isEmpty() && abbr != iana)
        zone += QStringLiteral(", %1").arg(abbr);
    zone += QStringLiteral(", UTC%1").arg(off);
    return QStringLiteral(
               "The user's local date and time is %1 (%2). Treat this as today unless they say otherwise.")
        .arg(stamp, zone);
}

static const char *kArtifactInstructions = R"(
When you produce a substantial standalone document, UI, diagram, or code file the user may want to keep or iterate on, wrap it in:
<artifact identifier="short-slug" type="MIME" title="Human title" language="optional">
...content...
</artifact>
Common types: text/html, image/svg+xml, text/markdown, text/plain, text/x-python, text/javascript, text/css.
An artifact is never a stand-in for a photo, picture or realistic image: call generate_image when it is listed, and when it is not, say that image generation is not available.

For interactive pages (dashboards, visualizations, tool results the user can click or filter), emit a complete HTML document as type text/html: <!DOCTYPE html>, utf-8, CSS and JS inside the artifact. CDN <script src> and <link> are fine — never web_fetch .js/.css libraries. Do not dump the page into the chat bubble; the desktop client renders the artifact in a side pane with JavaScript enabled.)";

static const char *kFinalWriteNudge = R"(
The tool results are already in the transcript. Tool calling is disabled for this turn.
Never emit <tool_call> or web_fetch. Load JS/CSS with <script src> or <link>.
Write the complete final answer now. If a page, chart, or report was requested, emit a full
<artifact type="text/html" ...> using the data already gathered. Do not describe what you will do next.)";

static QJsonObject toolFunction(const QJsonObject &call)
{
    return call.value(QStringLiteral("function")).toObject();
}

static QUrl webFetchUrl(const QJsonObject &call)
{
    const QJsonObject fn = toolFunction(call);
    if (fn.value(QStringLiteral("name")).toString() != QLatin1String("web_fetch"))
    {
        return {};
    }
    const QJsonObject args =
        QJsonDocument::fromJson(fn.value(QStringLiteral("arguments")).toString().toUtf8()).object();
    return QUrl(args.value(QStringLiteral("url")).toString().trimmed());
}

static bool isStaticAssetToolCall(const QJsonObject &call)
{
    return WebSearch::isStaticAssetUrl(webFetchUrl(call));
}

static QString toolFingerprint(const QJsonObject &call)
{
    const QJsonObject fn = toolFunction(call);
    return fn.value(QStringLiteral("name")).toString() + QLatin1Char('\n')
        + fn.value(QStringLiteral("arguments")).toString().trimmed();
}

static QJsonArray filterRunnableCalls(const QJsonArray &calls, const QSet<QString> &seen)
{
    QJsonArray runnable;
    for (const QJsonValue &v : calls)
    {
        const QJsonObject call = v.toObject();
        if (isStaticAssetToolCall(call) && seen.contains(toolFingerprint(call)))
        {
            continue;
        }
        runnable.append(call);
    }
    return runnable;
}

static bool looksLikeToolPreface(const QString &content)
{
    if (ToolCallXml::looksLike(content))
        return true;
    const QString t = content.trimmed();
    if (t.size() > 800)
        return false;
    if (t.contains(QLatin1String("<artifact"), Qt::CaseInsensitive)
        || t.contains(QLatin1String("<!doctype"), Qt::CaseInsensitive)
        || t.contains(QLatin1String("<html"), Qt::CaseInsensitive))
        return false;
    if (!ArtifactExtractor::extract(t).isEmpty())
        return false;
    const QString l = t.toLower();
    // Strip "let me know" before checking for "let me" so a caption like
    // "Let me know if you'd like another." does not trigger a re-prompt.
    QString l2 = l;
    l2.remove(QLatin1String("let me know"));
    return l2.contains(QLatin1String("let me"))
        || l.contains(QLatin1String("i'll "))
        || l.contains(QLatin1String("i will "))
        || l.contains(QLatin1String("now i have"))
        || l.endsWith(QLatin1Char(':'));
}

ChatController::ChatController(Store *store, OpenAiClient *client, McpController *mcp,
                               ProjectController *projects, SettingsController *settings,
                               QObject *parent)
    : QObject(parent)
    , m_store(store)
    , m_client(client)
    , m_mcp(mcp)
    , m_projects(projects)
    , m_settings(settings)
{
    connect(m_client, &OpenAiClient::chunk, this, &ChatController::onChunk);
    connect(m_client, &OpenAiClient::reasoning, this, &ChatController::onReasoning);
    connect(m_client, &OpenAiClient::toolCallDelta, this, &ChatController::onToolDelta);
    connect(m_client, &OpenAiClient::finished, this, &ChatController::onFinished);
    connect(m_client, &OpenAiClient::failed, this, &ChatController::onFailed);
    connect(m_client, &OpenAiClient::usage, this, &ChatController::onUsage);
    connect(m_client, &OpenAiClient::completed, this, &ChatController::onCompactCompleted);
    connect(m_client, &OpenAiClient::completeFailed, this, &ChatController::onCompactFailed);
    connect(m_client, &OpenAiClient::slotsProbed, this, &ChatController::onSlotsProbed);
    connect(m_settings, &SettingsController::contextSizeChanged, this, &ChatController::contextUsageChanged);
    connect(m_store, &Store::conversationsChanged, this, &ChatController::reloadHistory);
    connect(m_projects, &ProjectController::currentProjectIdChanged, this, [this]()
    {
        reloadHistory();
    });
    connect(m_settings, &SettingsController::enableArtifactsChanged, this, [this]()
    {
        if (!m_settings->enableArtifacts())
            setArtifactPaneOpen(false);
    });
    connect(m_settings, &SettingsController::modelCapsChanged, this, [this]()
    {
        if (!m_settings->modelThinking() && !m_thinkingMode.isEmpty())
        {
            setThinkingMode({});
        }
        emit webSearchAvailableChanged();
    });
    // The button follows the model in front of it. The stored mode stays put.
    connect(m_settings, &SettingsController::effortChoicesChanged, this, [this]()
    {
        emit thinkingModeChanged();
    });
    connect(m_settings, &SettingsController::currentModelChanged, this, [this]()
    {
        emit thinkingModeChanged();
    });
    connect(m_settings, &SettingsController::currentBackendIdChanged, this, [this]()
    {
        emit thinkingModeChanged();
    });
    connect(m_settings, &SettingsController::webSearchChanged, this, &ChatController::webSearchAvailableChanged);
    connect(this, &ChatController::currentArtifactVersionChanged, this,
            &ChatController::wordExportAvailableChanged);
    connect(m_settings, &SettingsController::officeBinaryPathChanged, this,
            &ChatController::wordExportAvailableChanged);
    m_searchTimer.setSingleShot(true);
    m_searchTimer.setInterval(kSearchDelayMs);
    connect(&m_searchTimer, &QTimer::timeout, this, &ChatController::reloadHistory);
    applyDefaultThinking();
    reloadHistory();
    refreshContextUsage();
    if (qApp)
    {
        qApp->installEventFilter(this);
    }
}

void ChatController::setComposerText(const QString &t)
{
    if (m_composer == t)
        return;
    m_composer = t;
    emit composerTextChanged();
}

void ChatController::replyToSelection(const QString &text)
{
    const QString t = text.trimmed();
    if (t.isEmpty() || m_replyQuote == t)
        return;
    m_replyQuote = t;
    emit replyQuoteChanged();
}

void ChatController::clearReplyQuote()
{
    if (m_replyQuote.isEmpty())
        return;
    m_replyQuote.clear();
    emit replyQuoteChanged();
}

void ChatController::copyText(const QString &text)
{
    if (text.isEmpty())
        return;
    QClipboard *cb = QGuiApplication::clipboard();
    if (cb)
        cb->setText(text);
}

// Look up the image files for a tool message and return the PNG path, URL and metadata.
// Returns an empty map if no image is found for the tool content.
QVariantMap ChatController::imageForMessage(const QString &toolContent) const
{
    const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    QString jobId;
    QString path;
    QJsonObject fields;
    if (!ImageGen::imageForToolResult(toolContent, dataDir, jobId, path, fields))
    {
        return {};
    }
    QVariantMap out;
    out.insert(QStringLiteral("path"), path);
    out.insert(QStringLiteral("url"), QUrl::fromLocalFile(path).toString());
    out.insert(QStringLiteral("prompt"), fields.value(QStringLiteral("prompt")).toString());
    out.insert(QStringLiteral("preset"), fields.value(QStringLiteral("preset")).toString());
    const qint64 seed = fields.value(QStringLiteral("seed")).toInteger(-1);
    out.insert(QStringLiteral("seed"), seed);
    out.insert(QStringLiteral("width"), fields.value(QStringLiteral("width")).toInt());
    out.insert(QStringLiteral("height"), fields.value(QStringLiteral("height")).toInt());
    out.insert(QStringLiteral("jobId"), jobId);
    // Coarse flag kept for older callers. Each button uses offerScale2 / 4.
    out.insert(QStringLiteral("upscaled"), !ImageGen::offersUpscale(fields));
    const QList<ImageGen::UpscaleImage> upscales =
        ImageGen::upscalesFor(dataDir, jobId, fields);
    QVariantList rows;
    for (const ImageGen::UpscaleImage &image : upscales)
    {
        // One row under the original, with its own file and caption.
        QVariantMap row;
        row.insert(QStringLiteral("path"), image.path);
        row.insert(QStringLiteral("url"), QUrl::fromLocalFile(image.path).toString());
        row.insert(QStringLiteral("prompt"), image.prompt);
        row.insert(QStringLiteral("width"), image.width);
        row.insert(QStringLiteral("height"), image.height);
        row.insert(QStringLiteral("jobId"), image.jobId);
        row.insert(QStringLiteral("scale"), image.scale);
        row.insert(QStringLiteral("label"),
                   ImageGen::upscaleLabel(image.scale, image.width, image.height));
        rows.append(row);
    }
    out.insert(QStringLiteral("upscales"), rows);
    out.insert(QStringLiteral("offerScale2"), ImageGen::offersScale(fields, upscales, 2));
    out.insert(QStringLiteral("offerScale4"), ImageGen::offersScale(fields, upscales, 4));
    return out;
}

// Copy the PNG file at `path` to `dest` (overwrite if it exists); false on failure.
QUrl ChatController::suggestedImageSaveUrl() const
{
    // The folder saved to last this run, while it still exists; else home.
    QString dir = m_lastImageSaveDir;
    if (dir.isEmpty() || !QDir(dir).exists())
    {
        dir = QDir::homePath();
    }
    return QUrl::fromLocalFile(dir + QLatin1Char('/')
                               + ImageGen::suggestedSaveName(QDateTime::currentDateTime()));
}

bool ChatController::saveImageAs(const QString &path, const QUrl &dest)
{
    const QString destPath = dest.toLocalFile();
    if (destPath.isEmpty() || !QFile::exists(path))
    {
        return false;
    }
    // QFile::copy refuses to overwrite; the save dialog has already confirmed it.
    if (QFile::exists(destPath) && !QFile::remove(destPath))
    {
        return false;
    }
    if (!QFile::copy(path, destPath))
    {
        return false;
    }
    // Remember the folder so the next Save as starts there.
    m_lastImageSaveDir = QFileInfo(destPath).absolutePath();
    return true;
}

// Load the PNG at `path` into the system clipboard as an image; false on failure.
bool ChatController::copyImageToClipboard(const QString &path)
{
    QImage img(path);
    if (img.isNull())
    {
        return false;
    }
    QClipboard *cb = QGuiApplication::clipboard();
    if (cb)
    {
        cb->setImage(img);
    }
    return true;
}

void ChatController::showImageActivity(const QString &jobId, const QString &text, bool running)
{
    // One signal covers the progress line, which bubble it belongs to, and
    // whether Stop should cancel the upscale.
    if (m_imageActivityJobId == jobId && m_imageActivity == text
        && m_imageUpscaleRunning == running)
    {
        return;
    }
    m_imageActivityJobId = jobId;
    m_imageActivity = text;
    m_imageUpscaleRunning = running;
    emit imageActivityChanged();
}

void ChatController::upscaleImage(const QString &jobId, int scale)
{
    // The buttons only offer 2 and 4. Ignore anything else, and a second click.
    if (jobId.isEmpty() || (scale != 2 && scale != 4))
    {
        return;
    }
    if (m_imageUpscaleRunning)
    {
        return;
    }
    if (!m_settings->imageGenReady())
    {
        showImageActivity(jobId, QStringLiteral("Image server is not configured."), false);
        return;
    }
    // Drop the previous upscale's lambdas before wiring this one.
    disconnect(m_imageUpscaleProgressConn);
    disconnect(m_imageUpscaleFinishedConn);
    disconnect(m_imageUpscaleFailedConn);
    // Hide only this factor's button while the request runs.
    m_imageUpscaleScale = scale;
    showImageActivity(jobId, QStringLiteral("Starting image generation…"), true);
    m_imageUpscaleProgressConn = connect(
        &m_imageUpscale, &ImageGen::progress, this,
        [this, jobId](const QString &, const QString &text)
        {
            // Same progress strings generation shows in the conversation.
            showImageActivity(jobId, text, true);
        });
    m_imageUpscaleFinishedConn = connect(
        &m_imageUpscale, &ImageGen::finished, this,
        [this](const QString &, const QString &)
        {
            disconnect(m_imageUpscaleProgressConn);
            disconnect(m_imageUpscaleFinishedConn);
            disconnect(m_imageUpscaleFailedConn);
            // List the new file before the running flag drops, so the button
            // does not flash back on between the two updates.
            ++m_imageRevision;
            emit imageRevisionChanged();
            m_imageUpscaleScale = 0;
            showImageActivity({}, {}, false);
        });
    m_imageUpscaleFailedConn = connect(
        &m_imageUpscale, &ImageGen::failed, this,
        [this, jobId](const QString &, const QString &error)
        {
            disconnect(m_imageUpscaleProgressConn);
            disconnect(m_imageUpscaleFinishedConn);
            disconnect(m_imageUpscaleFailedConn);
            // The scale was not saved, so its button comes back.
            m_imageUpscaleScale = 0;
            // Stop clears the line. Any other failure stays on this image.
            if (error == QLatin1String("cancelled"))
            {
                showImageActivity({}, {}, false);
                return;
            }
            showImageActivity(jobId, error, false);
        });
    ImageGen::UpscaleJobSpec spec;
    spec.baseUrl = QUrl(m_settings->imageGenUrl());
    spec.token = m_settings->imageGenToken();
    spec.dataDirectory = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    spec.parentId = jobId;
    spec.scale = scale;
    m_imageUpscale.upscale(spec);
}

void ChatController::setArtifactPaneOpen(bool v)
{
    if (m_artifactPaneOpen == v)
        return;
    m_artifactPaneOpen = v;
    if (v)
        writePreviewFile();
    emit artifactPaneOpenChanged();
}

void ChatController::setSearchQuery(const QString &q)
{
    if (m_search == q)
        return;
    m_search = q;
    emit searchQueryChanged();
    // Clearing the box shows the full list at once; typing waits for a pause.
    if (q.trimmed().isEmpty())
    {
        m_searchTimer.stop();
        reloadHistory();
    }
    else
    {
        m_searchTimer.start();
    }
}

QString ChatController::emptyHint() const
{
    if (m_private)
    {
        return QStringLiteral("Private chat. This session is not saved to history.");
    }
    if (m_settings->models()->rowCount() == 0)
    {
        return QStringLiteral(
            "No models on this backend. Pull one with ollama pull, or check the URL in Settings.");
    }
    return QStringLiteral("Send a message to start chatting.");
}

QString ChatController::conversationProjectName() const
{
    if (m_private || m_convId.isEmpty())
    {
        return {};
    }
    const Conversation c = m_store->conversation(m_convId);
    if (c.projectId.isEmpty())
    {
        return {};
    }
    return m_store->project(c.projectId).name;
}

QString ChatController::conversationProjectId() const
{
    if (m_private || m_convId.isEmpty())
    {
        return {};
    }
    const Conversation c = m_store->conversation(m_convId);
    return c.projectId;
}

void ChatController::reloadHistory()
{
    // Sidebar history is always global — it is not scoped to the open project.
    QList<Conversation> all;
    if (!m_search.trimmed().isEmpty())
    {
        all = m_store->search(m_search);
    }
    else
    {
        all = m_store->conversations({});
    }
    QList<Conversation> fav;
    QList<Conversation> rest;
    for (const Conversation &c : all)
    {
        if (c.pinned)
        {
            fav.append(c);
        }
        else
        {
            rest.append(c);
        }
    }
    m_favorites.setItems(fav);
    m_conversations.setItems(rest);

    // The project workspace shows only the current project's chats.
    QList<Conversation> pfav;
    QList<Conversation> prest;
    const QString projectId = m_projects->currentProjectId();
    if (!projectId.isEmpty())
    {
        for (const Conversation &c : m_store->conversations(projectId))
        {
            if (c.pinned)
            {
                pfav.append(c);
            }
            else
            {
                prest.append(c);
            }
        }
    }
    m_projectFavorites.setItems(pfav);
    m_projectConversations.setItems(prest);

    // The sidebar lists the expanded project's chats under its name.
    QList<Conversation> expanded;
    if (!m_sidebarProjectId.isEmpty())
    {
        expanded = m_store->conversations(m_sidebarProjectId);
    }
    m_expandedProjectChats.setItems(expanded);
}

void ChatController::setExpandedProject(const QString &projectId)
{
    if (m_sidebarProjectId == projectId)
        return;
    m_sidebarProjectId = projectId;
    if (projectId.isEmpty())
    {
        // Collapsing needs no query; just empty the sublist.
        m_expandedProjectChats.setItems({});
        return;
    }
    reloadHistory();
}

void ChatController::setError(const QString &s)
{
    m_errorBanner = s;
    emit errorBannerChanged();
}

void ChatController::applyDefaultThinking()
{
    const QString next = m_settings->modelThinking() ? m_settings->defaultThinkingMode() : QString();
    if (m_thinkingMode == next)
        return;
    m_thinkingMode = next;
    emit thinkingModeChanged();
}

void ChatController::persistMessage(const Message &m)
{
    if (m_private)
    {
        return;
    }
    m_store->upsertMessage(m);
}

void ChatController::persistThinkingMode()
{
    if (m_private || m_convId.isEmpty())
        return;
    Conversation c = m_store->conversation(m_convId);
    if (c.id.isEmpty())
        return;
    c.reasoningEffort = m_thinkingMode;
    c.updatedAt = nowMs();
    m_store->upsertConversation(c);
}

void ChatController::setThinkingMode(const QString &mode)
{
    QString normalized = mode.trimmed().toLower();
    if (!m_settings->modelThinking())
    {
        normalized.clear();
    }
    if (normalized == QLatin1String("off") || normalized == QLatin1String("none"))
        normalized.clear();
    if (m_thinkingMode == normalized)
        return;
    m_thinkingMode = normalized;
    persistThinkingMode();
    emit thinkingModeChanged();
}

QString ChatController::activeThinkingMode() const
{
    if (!m_settings->modelThinking())
    {
        return {};
    }
    const QString mode = m_thinkingMode.trimmed().toLower();
    const QStringList accepted = m_settings->acceptedEffortsFor(m_settings->currentBackendId(),
                                                                m_settings->currentModel());
    if (accepted.contains(mode))
    {
        return mode;
    }
    return {};
}

QString ChatController::thinkingModeLabel() const
{
    return SettingsController::effortLabel(activeThinkingMode());
}

int ChatController::estimateTokens(const QString &text)
{
    if (text.isEmpty())
    {
        return 0;
    }
    return qMax(1, (text.size() + 3) / 4);
}

int ChatController::contextLimit() const
{
    return m_settings->contextSize();
}

// Token counts. The context meter and the "Compacted · A → B" line both
// print this; the percent coloring uses the raw numbers, not the label.
static QString formatUsageSize(int n)
{
    return QString::number(n) + QStringLiteral(" tokens");
}

QString ChatController::contextUsageLabel() const
{
    const int used = m_contextUsed;
    const int limit = contextLimit();
    QString label = formatUsageSize(used) + QStringLiteral(" / ") + formatUsageSize(limit);
    if (limit > 0)
    {
        const int pct = qRound(100.0 * double(used) / double(limit));
        label += QLatin1String(" (") + QString::number(pct) + QLatin1Char('%') + QLatin1Char(')');
    }
    return label;
}

QString formatTokensPerSecond(int outputTokens, qint64 elapsedMs)
{
    // The first tokens arrive in a burst. Wait a moment before showing a rate.
    if (outputTokens <= 0 || elapsedMs < 250)
    {
        return {};
    }
    const double rate = double(outputTokens) * 1000.0 / double(elapsedMs);
    if (rate < 10.0)
    {
        return QString::number(rate, 'f', 1) + QStringLiteral(" tps");
    }
    return QString::number(qRound(rate)) + QStringLiteral(" tps");
}

QString ChatController::tokensPerSecondLabel() const
{
    if (m_tpsConvId.isEmpty() || m_tpsConvId != m_convId)
    {
        return {};
    }
    const qint64 live = m_tpsTimer.isValid() ? m_tpsTimer.elapsed() : 0;
    const int leg = m_tpsServerLeg >= 0 ? m_tpsServerLeg : m_tpsEstLeg;
    return formatTokensPerSecond(m_tpsTokensBefore + leg, m_tpsFrozenMs + live);
}

void ChatController::noteGeneratedText(const QString &text)
{
    if (text.isEmpty() || m_tpsConvId.isEmpty())
    {
        return;
    }
    if (!m_tpsTimer.isValid())
    {
        m_tpsTimer.start();
    }
    // The server's count for this request replaces the character estimate.
    if (m_tpsServerLeg < 0)
    {
        m_tpsCharsLeg += text.size();
        m_tpsEstLeg = qMax(1, (m_tpsCharsLeg + 3) / 4);
    }
    publishTps();
}

void ChatController::rollTpsLeg()
{
    if (m_tpsTimer.isValid())
    {
        m_tpsFrozenMs += m_tpsTimer.elapsed();
        m_tpsTimer.invalidate();
    }
    const int leg = m_tpsServerLeg >= 0 ? m_tpsServerLeg : m_tpsEstLeg;
    m_tpsTokensBefore += leg;
    m_tpsCharsLeg = 0;
    m_tpsEstLeg = 0;
    m_tpsServerLeg = -1;
    publishTps();
}

void ChatController::resetTps()
{
    m_tpsTimer.invalidate();
    m_tpsFrozenMs = 0;
    m_tpsTokensBefore = 0;
    m_tpsCharsLeg = 0;
    m_tpsEstLeg = 0;
    m_tpsServerLeg = -1;
    m_tpsConvId = m_genConvId;
    publishTps();
}

void ChatController::publishTps()
{
    const QString next = tokensPerSecondLabel();
    if (next == m_tpsShown)
    {
        return;
    }
    m_tpsShown = next;
    emit tokensPerSecondChanged();
}

void ChatController::refreshContextUsage()
{
    int used = 0;
    for (const ChatMessage &m : m_messages.all())
    {
        used += estimateTokens(m.content);
        used += estimateTokens(m.reasoning);
    }
    if (used != m_contextUsed)
    {
        m_contextUsed = used;
        emit contextUsageChanged();
    }
}

void ChatController::onUsage(int promptTokens, int completionTokens, int totalTokens)
{
    const int used = totalTokens > 0 ? totalTokens : (promptTokens + completionTokens);
    if (used <= 0)
    {
        return;
    }
    if (!m_genAttached)
    {
        return;
    }
    m_promptTokensEst = promptTokens;
    // The server counted the prompt it actually saw, including the system
    // prompt and tool schemas. The character estimate does not.
    m_serverUsage = used;
    m_serverUsageConv = m_genConvId.isEmpty() ? m_convId : m_genConvId;
    if (completionTokens > 0 && !m_tpsConvId.isEmpty())
    {
        if (!m_tpsTimer.isValid())
        {
            m_tpsTimer.start();
        }
        m_tpsServerLeg = completionTokens;
        publishTps();
    }
    if (used != m_contextUsed)
    {
        m_contextUsed = used;
        emit contextUsageChanged();
    }
}

void ChatController::ensureConversation()
{
    if (!m_convId.isEmpty())
        return;
    m_convId = newId();
    if (m_private)
    {
        emit conversationChanged();
        return;
    }
    Conversation c;
    c.id = m_convId;
    c.projectId = m_projects->currentProjectId();
    c.title = QStringLiteral("New chat");
    c.backendId = m_settings->currentBackendId();
    c.model = m_settings->currentModel();
    c.reasoningEffort = m_thinkingMode;
    c.createdAt = c.updatedAt = nowMs();
    m_store->upsertConversation(c);
    emit conversationChanged();
}

void ChatController::newChat()
{
    beginSession(false);
}

void ChatController::newPrivateChat()
{
    beginSession(true);
}

void ChatController::startProjectChat(const QString &text)
{
    const QString t = text.trimmed();
    if (t.isEmpty() && m_pending.isEmpty())
    {
        beginSession(false);
        m_projects->showChat();
        return;
    }
    beginSession(false);
    m_composer = t;
    emit composerTextChanged();
    m_projects->showChat();
    send();
}

void ChatController::beginSession(bool priv)
{
    // Starting a fresh chat is an explicit reason to end any in-flight
    // generation (including one running in the background).
    if (m_compacting || !m_genConvId.isEmpty())
        stop();
    m_private = priv;
    m_convId.clear();
    m_messages.clear();
    m_artifacts.setItems({});
    setArtifactPaneOpen(false);
    m_accTools.clear();
    m_pendingToolQueue = {};
    m_toolRounds = 0;
    m_forceFinalWrite = false;
    m_finalWriteAttempts = 0;
    m_imageShown = false;
    m_sessionAllow.clear();
    m_permOnce = false;
    m_permOpen = false;
    // A private chat is a quick answer that is not kept, so it starts with
    // thinking off. A saved chat takes the model's default.
    if (priv)
    {
        if (!m_thinkingMode.isEmpty())
        {
            m_thinkingMode.clear();
            emit thinkingModeChanged();
        }
    }
    else
    {
        applyDefaultThinking();
    }
    emit conversationChanged();
    emit permissionChanged();
    emit emptyHintChanged();
    loadArtifacts();
    m_suppressAutoCompact = false;
    m_autoCompactPasses = 0;
    m_pendingSend = false;
    m_serverUsage = -1;
    m_serverUsageConv.clear();
    setCompactStatus({});
    clearReplyQuote();
    refreshContextUsage();
    publishTps();
}

void ChatController::openConversation(const QString &id)
{
    // Already viewing the conversation that is generating: nothing to do.
    if (m_genAttached && id == m_genConvId)
    {
        return;
    }
    if (m_compacting)
        stop();

    // Switching back to a chat that is generating in the background re-attaches
    // its live buffer; switching away from the attached generation detaches it so
    // the stream keeps running instead of being aborted.
    const bool reattach = !m_genConvId.isEmpty() && !m_genAttached && id == m_genConvId;
    if (m_genAttached && id != m_genConvId)
    {
        // A private generation isn't in history and can never be re-attached, so
        // don't leave it running in the background — end it on switch.
        if (m_genPrivate)
        {
            stop();
        }
        else
        {
            detachGeneration();
        }
    }

    m_private = false;
    m_convId = id;
    if (reattach)
    {
        m_messages.setMessages(m_genMessages);
        m_genMessages.clear();
        m_genAttached = true;
        // Show the tool row again if this chat's tool round is still running.
        publishToolActivityMessageId();
    }
    else
    {
        QVector<ChatMessage> msgs;
        for (const Message &m : m_store->messages(id))
        {
            ChatMessage cm;
            cm.id = m.id;
            cm.conversationId = m.conversationId;
            cm.role = m.role;
            cm.content = m.content;
            cm.reasoning = m.reasoning;
            cm.toolCallsJson = m.toolCallsJson;
            cm.toolCallId = m.toolCallId;
            cm.createdAt = m.createdAt;
            msgs.append(cm);
        }
        m_messages.setMessages(msgs);
        // Leave the tool-loop counters alone when a generation is still running
        // in the background — they belong to that generation, not this view.
        if (m_genConvId.isEmpty())
        {
            m_toolRounds = 0;
            m_forceFinalWrite = false;
            m_finalWriteAttempts = 0;
            m_imageShown = false;
        }
    }
    const Conversation c = m_store->conversation(id);
    // Restore this chat's exact backend+model pairing.
    const QString convBackend = c.backendId.isEmpty() ? m_settings->currentBackendId() : c.backendId;
    const QString convModel = c.model.isEmpty() ? m_settings->currentModel() : c.model;
    // Unless that model has since been hidden: then the chat carries on with the one selected.
    if (!m_settings->modelHidden(convBackend, convModel))
        m_settings->setCurrentBackendModel(convBackend, convModel);
    m_thinkingMode = c.reasoningEffort;
    emit thinkingModeChanged();
    emit conversationChanged();
    loadArtifacts();
    m_suppressAutoCompact = false;
    m_autoCompactPasses = 0;
    m_pendingSend = false;
    m_serverUsage = -1;
    m_serverUsageConv.clear();
    setCompactStatus({});
    clearReplyQuote();
    // Switching into a chat starts with the preview pane closed rather than
    // carrying the previous chat's open pane over.
    setArtifactPaneOpen(false);
    refreshContextUsage();
    publishTps();
    if (reattach && !m_streaming)
    {
        m_streaming = true;
        emit streamingChanged();
    }
}

QStringList ChatController::pendingAttachments() const
{
    QStringList out;
    out.reserve(m_pending.size());
    for (const PendingAttach &a : m_pending)
    {
        out.append((a.converting ? a.label + QStringLiteral(" (converting…)") : a.label) + QStringLiteral(" — ")
                   + a.rest);
    }
    return out;
}

bool ChatController::attachmentsBusy() const
{
    for (const PendingAttach &a : m_pending)
    {
        if (a.converting)
            return true;
    }
    return false;
}

FileImport::Tools ChatController::fileTools() const
{
    return {m_settings->officeBinaryPath(), m_settings->pdftotextBinaryPath()};
}

void ChatController::finishAttachConversion(quint64 id, const FileImport::Result &result)
{
    for (int i = 0; i < m_pending.size(); ++i)
    {
        if (m_pending.at(i).id != id)
            continue;
        if (!result.error.isEmpty() || result.items.isEmpty())
        {
            const QString name = m_pending.at(i).label;
            m_pending.removeAt(i);
            emit pendingAttachmentsChanged();
            setError(QStringLiteral("Can't attach `%1`: %2")
                         .arg(name, result.error.isEmpty() ? QStringLiteral("it could not be converted.") : result.error));
            return;
        }
        m_pending[i].converted = result.items;
        m_pending[i].converting = false;
        emit pendingAttachmentsChanged();
        return;
    }
    // Removed (or the composer was cleared) while it was converting: nothing to do.
}

void ChatController::clearPending()
{
    if (m_pending.isEmpty())
    {
        return;
    }
    m_pending.clear();
    emit pendingAttachmentsChanged();
}

void ChatController::setFileDropHover(bool v)
{
    if (m_fileDropHover == v)
    {
        return;
    }
    m_fileDropHover = v;
    emit fileDropHoverChanged();
}

void ChatController::enqueuePaste(const QString &text)
{
    PendingAttach a;
    a.type = PendingAttach::Paste;
    a.label = Attach::pastedChipLabel(text.size());
    a.rest = QStringLiteral("pasted-text");
    a.paste = text;
    m_pending.append(a);
    emit pendingAttachmentsChanged();
    setError({});
}

bool ChatController::tryAttachPath(const QString &path, QString *error)
{
    const QFileInfo fi(path);
    const auto fail = [&](const QString &msg) -> bool
    {
        if (error)
        {
            *error = msg;
        }
        return false;
    };
    if (!fi.exists())
    {
        return fail(QStringLiteral("Can't attach `%1`: file not found.").arg(fi.fileName().isEmpty()
                                                                                ? path
                                                                                : fi.fileName()));
    }
    if (fi.isDir())
    {
        return fail(QStringLiteral("Can't attach `%1`: that's a folder.").arg(fi.fileName()));
    }
    if (!fi.isFile())
    {
        return fail(QStringLiteral("Can't attach `%1`: not a regular file.").arg(fi.fileName()));
    }

    const Attach::Kind kind = Attach::kindForPath(path);
    if (kind == Attach::Kind::Image)
    {
        if (!m_settings->modelVision())
        {
            return fail(QStringLiteral(
                            "Can't attach `%1`: this model is not configured for vision. "
                            "Enable Vision in Settings → Models.")
                            .arg(fi.fileName()));
        }
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly))
        {
            return fail(QStringLiteral("Can't attach `%1`: could not read the file.")
                            .arg(fi.fileName()));
        }
        const QString mime = QMimeDatabase().mimeTypeForFile(fi).name();
        PendingAttach a;
        a.type = PendingAttach::Image;
        a.label = fi.fileName();
        a.rest = path;
        a.path = path;
        a.image.type = QStringLiteral("image");
        a.image.imageDataUrl = QStringLiteral("data:%1;base64,%2")
                                   .arg(mime, QString::fromLatin1(f.readAll().toBase64()));
        a.image.title = fi.fileName();
        m_pending.append(a);
        emit pendingAttachmentsChanged();
        return true;
    }
    // Everything else goes in as text: as it is, converted by a tool that is
    // installed (the same rules as project files), or not at all.
    const FileImport::Classification c = FileImport::classify(path, fileTools());
    if (c.plan == FileImport::Plan::Refuse)
    {
        return fail(QStringLiteral("Can't attach `%1`: %2").arg(fi.fileName(), c.reason));
    }

    PendingAttach a;
    a.type = PendingAttach::File;
    a.id = ++m_attachSeq;
    a.kind = c.kind;
    a.label = fi.fileName();
    a.rest = path;
    a.path = path;
    if (c.plan == FileImport::Plan::Convert)
    {
        // Convert it now, in the background, so that sending never waits on
        // LibreOffice or pdftotext, and a file that can't be read is reported
        // before the message goes out rather than inside it.
        a.converting = true;
        const quint64 id = a.id;
        FileImport::convertInBackground(path, fileTools(), this,
                                        [this, id](const FileImport::Result &result)
                                        {
                                            finishAttachConversion(id, result);
                                        });
    }
    m_pending.append(a);
    emit pendingAttachmentsChanged();
    return true;
}

void ChatController::attachFile(const QString &urlOrPath)
{
    QString path = urlOrPath;
    const QUrl u(urlOrPath);
    if (u.isLocalFile())
    {
        path = u.toLocalFile();
    }
    else if (urlOrPath.startsWith(QLatin1String("file:")))
    {
        path = QUrl(urlOrPath).toLocalFile();
    }
    QString err;
    if (tryAttachPath(path, &err))
    {
        setError({});
        return;
    }
    if (!err.isEmpty())
    {
        setError(err);
    }
}

bool ChatController::enqueueImageBytes(const QByteArray &bytes, const QString &mime, const QString &title)
{
    if (bytes.isEmpty())
    {
        return false;
    }
    if (!m_settings->modelVision())
    {
        setError(QStringLiteral(
            "This model is not configured for vision. Enable Vision in Settings → Models."));
        return false;
    }
    PendingAttach a;
    a.type = PendingAttach::Image;
    a.label = title;
    a.rest = QStringLiteral("clipboard");
    a.image.type = QStringLiteral("image");
    a.image.imageDataUrl = QStringLiteral("data:%1;base64,%2")
                               .arg(mime, QString::fromLatin1(bytes.toBase64()));
    a.image.title = title;
    m_pending.append(a);
    emit pendingAttachmentsChanged();
    setError({});
    return true;
}

bool ChatController::pasteClipboardImage()
{
    const QClipboard *clip = QGuiApplication::clipboard();
    if (!clip)
    {
        return false;
    }
    const QMimeData *md = clip->mimeData(QClipboard::Clipboard);
    if (!md)
    {
        return false;
    }

    auto tryBytes = [this](const QByteArray &bytes, QString mime) -> bool
    {
        if (bytes.isEmpty())
        {
            return false;
        }
        if (mime == QLatin1String("image/jpg"))
        {
            mime = QStringLiteral("image/jpeg");
        }
        if (!mime.startsWith(QLatin1String("image/")) || mime.contains(QLatin1String("svg")))
        {
            return false;
        }
        const QString ext = mime.section(QLatin1Char('/'), 1);
        return enqueueImageBytes(bytes, mime, QStringLiteral("pasted.%1").arg(ext));
    };
    auto tryImage = [this](const QImage &img) -> bool
    {
        if (img.isNull())
        {
            return false;
        }
        QByteArray bytes;
        QBuffer buf(&bytes);
        buf.open(QIODevice::WriteOnly);
        if (!img.save(&buf, "PNG"))
        {
            return false;
        }
        return enqueueImageBytes(bytes, QStringLiteral("image/png"), QStringLiteral("pasted.png"));
    };

    if (md->hasImage() || md->hasFormat(QStringLiteral("application/x-qt-image")))
    {
        QImage img = qvariant_cast<QImage>(md->imageData());
        if (img.isNull())
        {
            img = clip->image(QClipboard::Clipboard);
        }
        if (tryImage(img))
        {
            return true;
        }
    }

    const QStringList fmts = md->formats();
    for (const QString &fmt : fmts)
    {
        if (!fmt.startsWith(QLatin1String("image/")) || fmt.contains(QLatin1String("svg")))
        {
            continue;
        }
        if (tryBytes(md->data(fmt), fmt))
        {
            return true;
        }
    }

    if (tryImage(clip->image(QClipboard::Clipboard)))
    {
        return true;
    }

    const QList<QUrl> urls = clipboardLocalUrls(md);
    if (!urls.isEmpty())
    {
        const int before = m_pending.size();
        for (const QUrl &u : urls)
        {
            const QString path = u.toLocalFile();
            const QString mime = QMimeDatabase().mimeTypeForFile(path).name();
            if (!mime.startsWith(QLatin1String("image/")))
            {
                continue;
            }
            attachFile(path);
        }
        if (m_pending.size() > before)
        {
            return true;
        }
    }
    return false;
}

QList<QUrl> ChatController::clipboardLocalUrls(const QMimeData *md) const
{
    QList<QUrl> urls;
    if (!md)
    {
        return urls;
    }
    urls = md->urls();
    if (urls.isEmpty() && md->hasFormat(QStringLiteral("text/uri-list")))
    {
        const QString list = QString::fromUtf8(md->data(QStringLiteral("text/uri-list")));
        for (const QString &line : list.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        {
            const QString trimmed = line.trimmed();
            if (trimmed.startsWith(QLatin1Char('#')))
            {
                continue;
            }
            urls.append(QUrl(trimmed));
        }
    }
    QList<QUrl> local;
    for (const QUrl &u : urls)
    {
        if (u.isLocalFile())
        {
            local.append(u);
        }
    }
    return local;
}

bool ChatController::pasteClipboard()
{
    const QClipboard *clip = QGuiApplication::clipboard();
    if (!clip)
    {
        return false;
    }
    const QMimeData *md = clip->mimeData(QClipboard::Clipboard);
    if (!md)
    {
        return false;
    }

    const QList<QUrl> urls = clipboardLocalUrls(md);
    if (!urls.isEmpty())
    {
        QStringList errors;
        for (const QUrl &u : urls)
        {
            QString err;
            if (!tryAttachPath(u.toLocalFile(), &err) && !err.isEmpty())
            {
                errors.append(err);
            }
        }
        if (!errors.isEmpty())
        {
            setError(errors.join(QLatin1Char('\n')));
        }
        else
        {
            setError({});
        }
        return true;
    }

    if (pasteClipboardImage())
    {
        return true;
    }

    if (!md->hasText())
    {
        return false;
    }
    const QString t = md->text();
    if (t.size() < Attach::kPasteChipMin)
    {
        return false;
    }
    enqueuePaste(t);
    return true;
}

static bool isQmlDropArea(QObject *watched)
{
    return QByteArray(watched->metaObject()->className()).contains("DropArea");
}

static bool isTextInputItem(QObject *watched)
{
    const QByteArray cn = watched->metaObject()->className();
    return cn.contains("TextEdit") || cn.contains("TextInput") || cn.contains("TextArea");
}

bool ChatController::eventFilter(QObject *watched, QEvent *event)
{
    if (!m_projects || m_projects->pane() != QLatin1String("chat"))
    {
        return QObject::eventFilter(watched, event);
    }
    const QEvent::Type type = event->type();
    if (type == QEvent::DragLeave)
    {
        if (qobject_cast<QWindow *>(watched) || isTextInputItem(watched))
        {
            setFileDropHover(false);
        }
        return false;
    }
    if (type != QEvent::DragEnter && type != QEvent::DragMove && type != QEvent::Drop)
    {
        return false;
    }
    auto *de = static_cast<QDropEvent *>(event);
    if (!de->mimeData() || !de->mimeData()->hasUrls())
    {
        return false;
    }
    bool anyLocal = false;
    for (const QUrl &u : de->mimeData()->urls())
    {
        if (u.isLocalFile())
        {
            anyLocal = true;
            break;
        }
    }
    if (!anyLocal)
    {
        return false;
    }
    // Let QML DropArea own drops on the chat pane; only intercept the composer
    // so TextArea does not insert file:// paths.
    if (isQmlDropArea(watched))
    {
        if (type == QEvent::DragEnter || type == QEvent::DragMove)
        {
            setFileDropHover(true);
        }
        else if (type == QEvent::Drop)
        {
            setFileDropHover(false);
        }
        return false;
    }
    if (type == QEvent::DragEnter || type == QEvent::DragMove)
    {
        setFileDropHover(true);
        if (isTextInputItem(watched))
        {
            de->acceptProposedAction();
            return true;
        }
        return false;
    }
    setFileDropHover(false);
    if (!isTextInputItem(watched))
    {
        return false;
    }
    QStringList errors;
    for (const QUrl &u : de->mimeData()->urls())
    {
        if (!u.isLocalFile())
        {
            continue;
        }
        QString err;
        if (!tryAttachPath(u.toLocalFile(), &err) && !err.isEmpty())
        {
            errors.append(err);
        }
    }
    if (!errors.isEmpty())
    {
        setError(errors.join(QLatin1Char('\n')));
    }
    else
    {
        setError({});
    }
    de->acceptProposedAction();
    return true;
}

void ChatController::removeAttachment(int index)
{
    if (index < 0 || index >= m_pending.size())
    {
        return;
    }
    m_pending.removeAt(index);
    emit pendingAttachmentsChanged();
}

bool ChatController::send()
{
    if (m_streaming || m_compacting)
        return false;
    if (m_sendGatePending || m_slotPromptOpen)
    {
        // A send is already waiting on the free-slot check, or its offer is
        // open; nothing new goes out until that settles.
        return false;
    }
    QString text = m_composer.trimmed();
    const Compact::Command cmd = Compact::parseCommand(text);
    if (cmd.passthrough)
    {
        text = cmd.args;
    }
    else if (!cmd.name.isEmpty())
    {
        m_composer.clear();
        clearPending();
        emit composerTextChanged();
        if (cmd.name == QLatin1String("compact"))
        {
            startCompact(cmd.args, false);
        }
        else if (cmd.name == QLatin1String("help"))
        {
            setCompactStatus(Compact::helpText());
        }
        else if (cmd.name == QLatin1String("new"))
        {
            newChat();
            m_projects->showChat();
        }
        else if (cmd.name == QLatin1String("quit"))
        {
            QGuiApplication::quit();
        }
        else
        {
            setCompactStatus(Compact::unknownCommandText(cmd.name));
        }
        return true;
    }
    if (attachmentsBusy())
    {
        return false;
    }
    m_suppressAutoCompact = false;
    m_autoCompactPasses = 0;
    QVector<ContentPart> images;
    const QString extra = attachmentsText(&images);
    if (text.isEmpty() && extra.isEmpty() && images.isEmpty())
    {
        return false;
    }

    // Actively sending a message here supersedes a generation still running in
    // the background elsewhere (single network client); its partial reply is
    // already persisted by stop().
    if (!m_genConvId.isEmpty())
    {
        stop();
    }

    ensureConversation();
    if (!m_private)
    {
        Conversation c = m_store->conversation(m_convId);
        if (c.title == QLatin1String("New chat") && !text.isEmpty())
        {
            c.title = truncateOneLine(text);
            c.updatedAt = nowMs();
            m_store->upsertConversation(c);
        }
    }

    ChatMessage user;
    user.id = newId();
    user.conversationId = m_convId;
    user.role = QStringLiteral("user");
    user.content = formatReplyPrompt(m_replyQuote, text) + extra;
    user.attachments = images;
    user.createdAt = nowMs();
    // Pin before the row exists, so the list follows this message and the reply.
    emit userMessageSent();
    m_messages.append(user);

    Message stored;
    stored.id = user.id;
    stored.conversationId = m_convId;
    stored.role = user.role;
    stored.content = user.content;
    stored.createdAt = user.createdAt;
    persistMessage(stored);

    m_composer.clear();
    clearPending();
    emit composerTextChanged();
    clearReplyQuote();
    setError({});
    m_toolRounds = 0;
    m_forceFinalWrite = false;
    m_finalWriteAttempts = 0;
    m_imageShown = false;

    if (gateOnFreeBackend())
    {
        return true;
    }
    sendTail();
    return true;
}

// The tail of send(): the pre-send compaction check, then the reply. Called
// directly when no free-slot check is pending, and once the check (and its
// offer, if any) has settled.
void ChatController::sendTail()
{
    m_sendGatePending = false;
    // A chat that is already over the model's window — an imported one, most
    // often — compacts before the prompt goes out, not after a failed reply.
    // The user message was stored above and the plan keeps the newest user
    // turns, so it survives the summary; the reply is sent once the summary is
    // applied. When compaction does not actually start (no model, nothing to
    // summarize), the prompt goes out as before. Imported chats have no server
    // token total, so the character estimate — refreshed to count the message
    // just stored — is the meter that decides.
    refreshContextUsage();
    if (!m_autoCompact && contextOverCompactThreshold())
    {
        const auto plan = Compact::plan(m_messages.all());
        if (plan.canCompact())
        {
            startCompact({}, true);
        }
        if (compacting())
        {
            m_pendingSend = true;
            return;
        }
    }
    startGeneration();
}

// Asks the chat's server whether it has a free slot before the request goes
// out. Ollama has no slots to check and is left alone. Returns true when the
// send must wait for onSlotsProbed() (and its offer) before sendTail().
bool ChatController::gateOnFreeBackend()
{
    if (!m_settings->suggestFreeBackend())
    {
        return false;
    }
    const Backend b = m_store->backend(m_settings->currentBackendId());
    if (b.id.isEmpty() || b.baseUrl.trimmed().isEmpty() || m_settings->backendIsOllama(b.id))
    {
        return false;
    }
    m_sendGatePending = true;
    m_slotConvId = m_convId;
    m_slotGateBackendId = b.id;
    m_slotModel = m_settings->currentModel();
    m_slotBusyLabel = m_settings->backendPickerLabel(b.id, m_slotModel);
    m_client->probeSlots(b.id, b.baseUrl, b.apiKey);
    return true;
}

// One probe answer. While m_slotAsked is 0 the answer is the chat's own
// server; a free (or uncheckable) one lets the send go out at once. A busy
// one fans out to the other enabled servers listing the same model, and the
// offer opens once every one of them has answered.
void ChatController::onSlotsProbed(const QString &backendId, OpenAiClient::SlotStatus status)
{
    if (!m_sendGatePending)
    {
        return;
    }
    if (m_convId != m_slotConvId)
    {
        // The chat moved on while the check ran; the held send is dropped.
        closeBackendSuggestion();
        return;
    }
    if (m_slotAsked == 0)
    {
        if (status != OpenAiClient::SlotBusy)
        {
            // Free, or the server cannot say: send as today.
            sendTail();
            return;
        }
        m_slotCandidates = m_settings->backendsListing(m_slotModel, m_slotGateBackendId);
        if (m_slotCandidates.isEmpty())
        {
            // Nothing to offer: the busy server queues the request.
            sendTail();
            return;
        }
        m_slotAsked = m_slotCandidates.size();
        m_slotFree.clear();
        for (const QVariant &v : std::as_const(m_slotCandidates))
        {
            const QVariantMap opt = v.toMap();
            const QString id = opt.value(QStringLiteral("backendId")).toString();
            const Backend b = m_store->backend(id);
            m_client->probeSlots(id, b.baseUrl, b.apiKey);
        }
        return;
    }
    if (status == OpenAiClient::SlotFree)
    {
        m_slotFree.insert(backendId);
    }
    if (--m_slotAsked == 0)
    {
        offerOrSend();
    }
}

// After every offered server has answered: the offer when one has a free
// slot, otherwise the send goes out on the busy server and queues.
void ChatController::offerOrSend()
{
    m_sendGatePending = false;
    QVariantList free;
    for (const QVariant &v : std::as_const(m_slotCandidates))
    {
        const QVariantMap opt = v.toMap();
        if (m_slotFree.contains(opt.value(QStringLiteral("backendId")).toString()))
        {
            free.append(v);
        }
    }
    if (free.isEmpty())
    {
        sendTail();
        return;
    }
    m_slotOptions = free;
    m_slotPromptOpen = true;
    emit backendSuggestChanged();
}

// The offer's buttons. The check reserved nothing: if the chosen server is
// busy when the request starts, the server's own answer stands and the offer
// does not open again.
void ChatController::chooseBackendSuggestion(const QString &backendId)
{
    if (!m_slotPromptOpen)
    {
        return;
    }
    m_slotPromptOpen = false;
    emit backendSuggestChanged();
    m_settings->setCurrentBackendModel(backendId, m_slotModel);
    sendTail();
}

void ChatController::dismissBackendSuggestion()
{
    if (!m_slotPromptOpen)
    {
        return;
    }
    m_slotPromptOpen = false;
    emit backendSuggestChanged();
    sendTail();
}

void ChatController::closeBackendSuggestion()
{
    m_sendGatePending = false;
    m_slotPromptOpen = false;
    m_slotConvId.clear();
    m_slotGateBackendId.clear();
    m_slotModel.clear();
    m_slotBusyLabel.clear();
    m_slotCandidates.clear();
    m_slotFree.clear();
    m_slotAsked = 0;
    m_slotOptions.clear();
    emit backendSuggestChanged();
}

// The pending attachments as text for the message, sized to the context window
// of the model that will answer: together they get the same share of it as
// project files do (FileImport::budgetBytes), one file at most half of that.
// What is cut short or left out is marked, so the model (and the user, who sees
// the message) knows. Images are collected separately.
QString ChatController::attachmentsText(QVector<ContentPart> *images) const
{
    const int contextTokens =
        m_settings->contextSizeFor(m_settings->currentBackendId(), m_settings->currentModel());
    const qint64 budget = FileImport::budgetBytes(contextTokens);
    const qint64 perFile = FileImport::perFileLimitBytes(budget);
    qint64 remaining = budget;
    QString out;
    const auto add = [&](const QString &header, QByteArray data, const QString &fence)
    {
        if (remaining <= 0)
        {
            out += QStringLiteral("\n\n%1 was left out: there is no room left for it in the model's context window.")
                       .arg(header);
            return;
        }
        const bool cut = FileImport::cutToFit(data, qMin(perFile, remaining));
        remaining -= data.size();
        out += QStringLiteral("\n\n%1:\n```%2\n%3\n```").arg(header, fence, QString::fromUtf8(data));
        if (cut)
            out += QStringLiteral("\n(Cut to fit the model's context window.)");
    };
    for (const PendingAttach &a : m_pending)
    {
        if (a.type == PendingAttach::Image)
        {
            images->append(a.image);
            continue;
        }
        if (a.type == PendingAttach::Paste)
        {
            add(a.label, a.paste.toUtf8(), {});
            continue;
        }
        if (!a.converted.isEmpty())
        {
            for (const FileImport::Item &item : a.converted)
            {
                if (a.kind == Attach::Kind::Spreadsheet)
                    add(QStringLiteral("Attached spreadsheet `%1` sheet `%2`").arg(a.label, item.title), item.data,
                        QStringLiteral("csv"));
                else if (a.kind == Attach::Kind::Pdf)
                    add(QStringLiteral("Attached PDF `%1`").arg(a.label), item.data, {});
                else
                    add(QStringLiteral("Attached document `%1`").arg(a.label), item.data, {});
            }
            continue;
        }
        // A text file: read now, and only as much of it as can be used.
        const QString header = QStringLiteral("Attached file `%1`").arg(a.label);
        if (remaining <= 0)
        {
            add(header, {}, {});
            continue;
        }
        QFile f(a.path);
        if (!f.open(QIODevice::ReadOnly))
        {
            out += QStringLiteral("\n\n%1 could not be read: %2").arg(header, f.errorString());
            continue;
        }
        add(header, f.read(qMin(perFile, remaining) + 1), {});
    }
    return out;
}

void ChatController::beginAssistant()
{
    ChatMessage a;
    a.id = newId();
    a.conversationId = m_genConvId;
    a.role = QStringLiteral("assistant");
    a.streaming = true;
    a.createdAt = nowMs();
    genAppend(a);
    m_accTools.clear();
}

void ChatController::genAppend(const ChatMessage &m)
{
    if (m_genAttached)
    {
        m_messages.append(m);
    }
    else
    {
        m_genMessages.append(m);
    }
}

void ChatController::genAppendAssistantDelta(const QString &text)
{
    if (m_genAttached)
    {
        m_messages.appendAssistantDelta(text);
    }
    else if (!m_genMessages.isEmpty())
    {
        m_genMessages.last().content += text;
        m_genMessages.last().partsReady = false;
        m_genMessages.last().cachedParts.clear();
    }
}

void ChatController::genAppendReasoningDelta(const QString &text)
{
    if (m_genAttached)
    {
        m_messages.appendReasoningDelta(text);
    }
    else if (!m_genMessages.isEmpty())
    {
        m_genMessages.last().reasoning += text;
    }
}

void ChatController::genFinishLast()
{
    if (m_genAttached)
    {
        m_messages.finishLast();
    }
    else if (!m_genMessages.isEmpty())
    {
        m_genMessages.last().streaming = false;
    }
}

void ChatController::genSetLastToolCalls(const QString &json)
{
    if (m_genAttached)
    {
        m_messages.setLastToolCalls(json);
    }
    else if (!m_genMessages.isEmpty())
    {
        m_genMessages.last().toolCallsJson = json;
    }
}

void ChatController::genSetLastContent(const QString &text)
{
    if (m_genAttached)
    {
        m_messages.setLastContent(text);
    }
    else if (!m_genMessages.isEmpty())
    {
        m_genMessages.last().content = text;
        m_genMessages.last().partsReady = false;
        m_genMessages.last().cachedParts.clear();
    }
}

void ChatController::genRemoveLast()
{
    if (m_genAttached)
    {
        m_messages.removeLast();
    }
    else if (!m_genMessages.isEmpty())
    {
        m_genMessages.removeLast();
    }
}

ChatMessage ChatController::genLast() const
{
    if (m_genAttached)
    {
        return m_messages.last();
    }
    return m_genMessages.isEmpty() ? ChatMessage() : m_genMessages.last();
}

QVector<ChatMessage> ChatController::genAllMessages() const
{
    return m_genAttached ? m_messages.all() : m_genMessages;
}

void ChatController::detachGeneration()
{
    // Snapshot the in-progress conversation (including the streaming assistant
    // message) so the stream keeps writing to it while the user views another chat.
    m_genMessages = m_messages.all();
    m_genAttached = false;
    if (m_streaming)
    {
        m_streaming = false;
        emit streamingChanged();
    }
    // Drop any transient tool-activity label so it doesn't linger on the chat
    // the user is switching to.
    setToolActivity({});
    // The conversation on screen is not the one running this tool.
    publishToolActivityMessageId();
}

void ChatController::endGeneration()
{
    const bool wasAttached = m_genAttached;
    m_genConvId.clear();
    m_genMessages.clear();
    m_genAttached = false;
    m_genPrivate = false;
    m_genModel.clear();
    m_genBackendId.clear();
    m_genThinking.clear();
    m_accTools.clear();
    m_toolFingerprints.clear();
    m_pendingToolQueue = {};
    m_pendingToolI = 0;
    ++m_toolEpoch;
    // Stop web requests still running for this generation instead of letting them
    // download for nobody. (Their callbacks fire, but the epoch above drops them.)
    m_web.cancelAll();
    m_shell.cancelAll();
    // Cancel an in-flight image generation job so it does not keep the server busy.
    m_imageGen.cancel();
    m_toolRounds = 0;
    m_forceFinalWrite = false;
    m_finalWriteAttempts = 0;
    m_imageShown = false;
    setToolActivity({});
    // Stop, failure, and cancel end the tool row with the generation.
    setGenToolMessageId({});
    // A permission prompt belongs to this generation; don't strand it open.
    if (m_permOpen)
    {
        m_permOpen = false;
        emit permissionChanged();
    }
    if (wasAttached && m_streaming)
    {
        m_streaming = false;
        emit streamingChanged();
    }
    emit generatingConversationChanged();
}

QString ChatController::systemPrompt() const
{
    QString s = QString::fromUtf8(kSystem);
    if (m_settings->includeLocalTime())
        s += QLatin1Char('\n') + localTimePromptLine();
    if (m_settings->enableArtifacts())
        s += QString::fromUtf8(kArtifactInstructions);
    if (m_forceFinalWrite)
        s += QString::fromUtf8(kFinalWriteNudge);
    // Skills are only of use to a model that can call load_skill.
    if (m_settings->modelTools())
        s += Skills::promptSection(m_skills, m_settings->shellEnabled());
    QString projectId = m_projects->currentProjectId();
    const QString genConv = m_genConvId.isEmpty() ? m_convId : m_genConvId;
    const bool genPriv = m_genConvId.isEmpty() ? m_private : m_genPrivate;
    if (!genConv.isEmpty() && !genPriv)
    {
        const Conversation c = m_store->conversation(genConv);
        if (!c.projectId.isEmpty())
        {
            projectId = c.projectId;
        }
    }
    const QString instr = m_projects->instructionsFor(projectId);
    if (!instr.isEmpty())
        s += QStringLiteral("\n\n# Project instructions\n") + instr;
    // Size the project files to the window of the model that will read them, so
    // that the prompt cannot overflow it (the server would cut it from the front).
    const bool generating = !m_genConvId.isEmpty();
    const int contextTokens = m_settings->contextSizeFor(
        generating ? m_genBackendId : m_settings->currentBackendId(),
        generating ? m_genModel : m_settings->currentModel());
    int inc = 0, trunc = 0, omitted = 0;
    const QString files = m_projects->projectContextFor(projectId, contextTokens, &inc, &trunc, &omitted);
    if (!files.isEmpty())
    {
        s += QStringLiteral("\n\n# Project files (%1 included").arg(inc);
        if (trunc)
            s += QStringLiteral(", %1 truncated").arg(trunc);
        if (omitted)
            s += QStringLiteral(", %1 left out to fit the context window").arg(omitted);
        s += QStringLiteral(")\n") + files;
    }
    return s;
}

QVector<ChatMessage> ChatController::apiHistory() const
{
    QVector<ChatMessage> out;
    ChatMessage sys;
    sys.role = QStringLiteral("system");
    sys.content = systemPrompt();
    out.append(sys);
    for (const ChatMessage &m : genAllMessages())
    {
        if (Compact::isCompactMessage(m))
        {
            sys.content += QStringLiteral("\n\n# Compacted earlier conversation\n") + m.content;
            out[0].content = sys.content;
            continue;
        }
        if (m.streaming && m.content.isEmpty() && m.toolCallsJson.isEmpty())
            continue;
        // An assistant turn with no text and no tool calls says nothing to the
        // model (a reply that was only reasoning, or a blank one saved by an
        // older version); some backends reject it.
        if (m.role == QLatin1String("assistant") && m.content.trimmed().isEmpty() && m.toolCallsJson.isEmpty())
            continue;
        if (m.role == QLatin1String("tool"))
        {
            ChatMessage clipped = m;
            clipped.content = WebSearch::clipForModel(m.content);
            out.append(clipped);
            continue;
        }
        out.append(m);
    }
    for (int i = 0; i < out.size(); ++i)
    {
        if (out[i].role != QLatin1String("assistant") || out[i].toolCallsJson.isEmpty())
            continue;
        QSet<QString> ids;
        const QJsonDocument doc = QJsonDocument::fromJson(out[i].toolCallsJson.toUtf8());
        for (const auto &v : doc.array())
        {
            const QString id = v.toObject().value(QStringLiteral("id")).toString();
            if (!id.isEmpty())
                ids.insert(id);
        }
        for (int j = i + 1; j < out.size() && out[j].role == QLatin1String("tool"); ++j)
            ids.remove(out[j].toolCallId);
        if (!ids.isEmpty())
            out[i].toolCallsJson.clear();
    }
    if (m_forceFinalWrite)
    {
        ChatMessage nudge;
        nudge.role = QStringLiteral("user");
        nudge.content = QStringLiteral(
            "Write the final answer now using the tool results already in this conversation. "
            "If a page or report was requested, emit it in an <artifact> block. "
            "Do not call tools and do not emit <tool_call> XML.");
        out.append(nudge);
    }
    return out;
}

void ChatController::startGeneration()
{
    const bool fresh = m_genConvId.isEmpty();
    if (fresh)
    {
        if (m_settings->currentModel().isEmpty())
        {
            setError(QStringLiteral("Select a model first. If the list is empty, pull one or fix the backend URL."));
            emit emptyHintChanged();
            return;
        }
        m_genConvId = m_convId;
        m_genAttached = true;
        m_genPrivate = m_private;
        m_genModel = m_settings->currentModel();
        m_genBackendId = m_settings->currentBackendId();
        m_genThinking = activeThinkingMode();
        m_effortRetried = false;
        resetTps();
        emit generatingConversationChanged();
    }
    m_streaming = m_genAttached;
    emit streamingChanged();
    beginAssistant();

    ChatRequest req;
    const Backend b = m_genBackendId.isEmpty() ? m_settings->currentBackend()
                                               : m_store->backend(m_genBackendId);
    req.baseUrl = b.baseUrl;
    req.apiKey = b.apiKey;
    req.ollamaNative = m_settings->backendIsOllama(b.id);
    req.model = m_genModel;
    m_skills = Skills::discover(Skills::roots());
    req.messages = apiHistory();
    if (m_forceFinalWrite)
        req.tools = {};
    else
    {
        req.tools = m_settings->modelTools() ? m_mcp->host()->openaiTools() : QJsonArray{};
        if (m_settings->modelTools())
            req.tools.append(WebSearch::fetchToolDefinition());
        if (m_settings->modelTools() && m_settings->shellEnabled())
            req.tools.append(ShellCommand::toolDefinition());
        if (m_settings->modelTools() && !m_skills.isEmpty())
            req.tools.append(Skills::toolDefinition());
        if (webSearchActive())
            req.tools.append(WebSearch::toolDefinition());
        // Offer generate_image when an image server is configured and Tools is on.
        if (m_settings->imageGenReady() && m_settings->modelTools())
        {
            req.tools.append(ImageGen::toolDefinition());
        }
    }
    req.temperature = m_settings->temperature();
    req.topP = m_settings->topP();
    req.maxTokens = m_settings->maxTokens();
    req.contextSize = m_settings->contextSize();
    req.reasoningEffort = m_genThinking;
    m_client->streamChat(req);
}

void ChatController::onChunk(const QString &text)
{
    genAppendAssistantDelta(text);
    noteGeneratedText(text);
    if (!m_genAttached)
    {
        return;
    }
    const int used = m_contextUsed + estimateTokens(text);
    if (used != m_contextUsed)
    {
        m_contextUsed = used;
        emit contextUsageChanged();
    }
}

void ChatController::onReasoning(const QString &text)
{
    genAppendReasoningDelta(text);
    noteGeneratedText(text);
    if (!m_genAttached)
    {
        return;
    }
    const int used = m_contextUsed + estimateTokens(text);
    if (used != m_contextUsed)
    {
        m_contextUsed = used;
        emit contextUsageChanged();
    }
}

void ChatController::onToolDelta(int index, const QString &id, const QString &name, const QString &args)
{
    noteGeneratedText(args);
    AccTool &t = m_accTools[index];
    if (!id.isEmpty())
        t.id = id;
    if (!name.isEmpty())
        t.name = name;
    t.arguments += args;
}

QJsonArray ChatController::assembledToolCalls() const
{
    QJsonArray arr;
    for (auto it = m_accTools.begin(); it != m_accTools.end(); ++it)
    {
        const AccTool &t = it.value();
        if (t.name.isEmpty())
            continue;
        arr.append(QJsonObject
        {
            {QStringLiteral("id"), t.id.isEmpty() ? QStringLiteral("call_%1").arg(it.key()) : t.id},
            {QStringLiteral("type"), QStringLiteral("function")},
            {QStringLiteral("function"),
             QJsonObject{{QStringLiteral("name"), t.name},
                         {QStringLiteral("arguments"), t.arguments}}},
        });
    }
    return arr;
}

void ChatController::persistLastAssistant()
{
    if (m_genPrivate || m_genConvId.isEmpty())
        return;
    Conversation c = m_store->conversation(m_genConvId);
    if (c.id.isEmpty())
    {
        // Chat was deleted while generating. Do not insert a NULL-id row.
        return;
    }
    Message stored = genLast();
    if (stored.id.isEmpty())
        return;
    stored.conversationId = m_genConvId;
    if (!stored.createdAt)
        stored.createdAt = nowMs();
    m_store->upsertMessage(stored);
    c.updatedAt = nowMs();
    if (!m_genModel.isEmpty())
    {
        c.model = m_genModel;
    }
    if (!m_genBackendId.isEmpty())
    {
        c.backendId = m_genBackendId;
    }
    // The request may send Off when this model does not accept the saved
    // level. Leave that saved level on the conversation.
    m_store->upsertConversation(c);
}

void ChatController::extractArtifactsFrom(const ChatMessage &m)
{
    if (!m_settings->enableArtifacts())
        return;
    const auto drafts = ArtifactExtractor::extract(m.content);
    if (drafts.isEmpty())
        return;

    // Bind to the generating conversation, which may not be the visible one.
    const QString convId = m_genConvId.isEmpty() ? m_convId : m_genConvId;
    const bool priv = m_genConvId.isEmpty() ? m_private : m_genPrivate;
    // Only drive the artifact pane / in-memory list when the generating chat is
    // on screen; a detached generation just persists and shows up on re-attach.
    const bool visible = m_genConvId.isEmpty() ? true : m_genAttached;

    if (!priv && !convId.isEmpty())
    {
        for (const ArtifactDraft &d : drafts)
        {
            Artifact a;
            a.id = newId();
            a.conversationId = convId;
            a.messageId = m.id;
            a.identifier = d.identifier;
            a.title = d.title;
            a.type = d.type;
            a.language = d.language;
            a.content = d.content;
            a.version = m_store->nextArtifactVersion(convId, d.identifier);
            a.createdAt = nowMs();
            m_store->insertArtifact(a);
        }
        if (visible)
        {
            loadArtifacts();
        }
    }
    else if (!visible)
    {
        // Detached private generation: nothing persisted and nothing to show.
        return;
    }
    else
    {
        QMap<QString, Artifact> latest;
        for (int i = 0; i < m_artifacts.rowCount(); ++i)
        {
            const Artifact a = m_artifacts.at(i);
            latest.insert(a.identifier, a);
        }
        for (const ArtifactDraft &d : drafts)
        {
            Artifact a;
            a.id = newId();
            a.messageId = m.id;
            a.identifier = d.identifier;
            a.title = d.title;
            a.type = d.type;
            a.language = d.language;
            a.content = d.content;
            a.version = latest.contains(d.identifier) ? latest.value(d.identifier).version + 1 : 1;
            a.createdAt = nowMs();
            latest.insert(d.identifier, a);
        }
        applyArtifactItems(latest.values());
    }
    if (visible)
    {
        setArtifactPaneOpen(true);
        openArtifact(drafts.last().identifier);
    }
}

void ChatController::applyArtifactItems(const QList<Artifact> &items)
{
    m_artifacts.setItems(items);
    m_artifactsByMessage.clear();
    for (const Artifact &a : items)
    {
        if (a.messageId.isEmpty())
            continue;
        QVariantMap row;
        row.insert(QStringLiteral("identifier"), a.identifier);
        row.insert(QStringLiteral("title"), a.title);
        row.insert(QStringLiteral("text"), a.content);
        m_artifactsByMessage[a.messageId].append(row);
    }
    syncCurrentArtifact();
    ++m_artifactsRevision;
    emit artifactsRevisionChanged();
}

void ChatController::loadArtifacts()
{
    if (m_private)
    {
        m_artifactsByMessage.clear();
        m_currentArtifact = {};
        writePreviewFile();
        ++m_artifactsRevision;
        emit artifactsRevisionChanged();
        return;
    }
    if (m_convId.isEmpty())
    {
        applyArtifactItems({});
        return;
    }
    const auto all = m_store->artifactsForConversation(m_convId);
    QMap<QString, Artifact> latest;
    for (const Artifact &a : all)
        latest.insert(a.identifier, a);
    applyArtifactItems(latest.values());
}

QVariantList ChatController::artifactsForMessage(const QString &messageId) const
{
    return m_artifactsByMessage.value(messageId);
}

Artifact ChatController::currentArtifact() const
{
    return m_currentArtifact;
}

void ChatController::syncCurrentArtifact()
{
    Artifact next;
    const Artifact latest = m_artifacts.at(m_artIndex);
    if (!latest.identifier.isEmpty())
    {
        const auto vers = m_store->artifactsForIdentifier(m_convId, latest.identifier);
        next = latest;
        for (const Artifact &a : vers)
        {
            if (a.version == m_artVersion)
            {
                next = a;
                break;
            }
        }
        if (vers.isEmpty())
            next = latest;
        else if (next.version != m_artVersion)
            next = vers.last();
    }
    m_currentArtifact = next;
    writePreviewFile();
}

QString ChatController::currentArtifactContent() const
{
    return currentArtifact().content;
}

QString ChatController::currentArtifactPreviewHtml() const
{
    const Artifact a = currentArtifact();
    if (HtmlDocument::isMarkdownType(a.type))
    {
        QTextDocument doc;
        doc.setMarkdown(a.content);
        return HtmlDocument::complete(doc.toHtml(), QStringLiteral("text/html"), a.title);
    }
    if (!currentArtifactHtml())
        return {};
    return HtmlDocument::complete(a.content, a.type, a.title);
}

QString ChatController::currentArtifactTitle() const
{
    return currentArtifact().title;
}

QString ChatController::currentArtifactType() const
{
    return currentArtifact().type;
}

bool ChatController::currentArtifactHtml() const
{
    const Artifact a = currentArtifact();
    return HtmlDocument::isHtmlType(a.type) || HtmlDocument::isSvgType(a.type)
        || HtmlDocument::looksLikeSvg(a.content);
}

bool ChatController::currentArtifactCanPreview() const
{
    return currentArtifactHtml() || HtmlDocument::isMarkdownType(currentArtifact().type);
}

bool ChatController::wordExportAvailable() const
{
    return currentArtifactCanPreview() && DocxExport::available(m_settings->officeBinaryPath());
}

QUrl ChatController::suggestedWordExportUrl() const
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (dir.isEmpty() || !QDir(dir).exists())
        dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (dir.isEmpty() || !QDir(dir).exists())
        dir = QDir::homePath();
    return QUrl::fromLocalFile(dir + QLatin1Char('/') + DocxExport::fileNameFromTitle(currentArtifactTitle()));
}

void ChatController::exportCurrentArtifactToWord(const QString &destPath)
{
    if (m_wordExportBusy)
        return;
    const QString html = currentArtifactPreviewHtml();
    if (html.isEmpty())
    {
        setError(QStringLiteral("This artifact has no HTML to export to Word."));
        return;
    }
    const QString override = m_settings->officeBinaryPath();
    if (!DocxExport::available(override))
    {
        if (override.trimmed().isEmpty())
            setError(QStringLiteral("LibreOffice or OpenOffice was not found. Install it, or set the soffice path in Settings → Advanced."));
        else
            setError(QStringLiteral("No usable LibreOffice or OpenOffice binary at %1.").arg(override.trimmed()));
        return;
    }
    QString dest = destPath;
    if (QUrl(dest).isLocalFile())
        dest = QUrl(dest).toLocalFile();
    m_wordExportBusy = true;
    emit wordExportBusyChanged();
    auto *thread = QThread::create([this, html, dest, override]()
    {
        const QString err = DocxExport::convertHtmlToDocx(html, dest, override);
        QMetaObject::invokeMethod(
            this,
            [this, err]()
            {
                onWordExportDone(err);
            },
            Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ChatController::onWordExportDone(const QString &err)
{
    m_wordExportBusy = false;
    emit wordExportBusyChanged();
    if (!err.isEmpty())
        setError(err);
}

void ChatController::writePreviewFile()
{
    const QString html = currentArtifactPreviewHtml();
    // Same content already previewed: keep the current file and URL so the view
    // doesn't needlessly reload (e.g. when the pane is reopened on the same
    // artifact). m_previewUrl already reflects this html.
    if (html == m_previewHtml)
    {
        return;
    }
    m_previewHtml = html;
    QUrl next;
    if (!html.isEmpty())
    {
        const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
            + QStringLiteral("/preview");
        QDir().mkpath(dir);
        const QString path = dir + QStringLiteral("/artifact.html");
        QFile f(path);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        {
            f.write(html.toUtf8());
            f.close();
            next = QUrl::fromLocalFile(path);
            // A stable file URL reads as already-loaded, so the WebEngine view
            // would never refresh when the selection changes. Bump a cache-
            // busting query each time the content changes to force a reload.
            // The file is reused and overwritten — nothing is deleted.
            next.setQuery(QStringLiteral("v=%1").arg(++m_previewSeq));
        }
    }
    if (m_previewUrl == next)
        return;
    m_previewUrl = next;
    emit currentArtifactPreviewUrlChanged();
}

void ChatController::setCurrentArtifactIndex(int i)
{
    if (i < 0)
        i = 0;
    if (i >= m_artifacts.rowCount())
        i = qMax(0, m_artifacts.rowCount() - 1);
    m_artIndex = i;
    const Artifact a = m_artifacts.at(m_artIndex);
    const auto vers = m_store->artifactsForIdentifier(m_convId, a.identifier);
    m_artVersion = vers.isEmpty() ? 1 : vers.last().version;
    m_currentArtifact = vers.isEmpty() ? a : vers.last();
    emit currentArtifactIndexChanged();
    emit currentArtifactVersionChanged();
    writePreviewFile();
}

void ChatController::setCurrentArtifactVersion(int v)
{
    m_artVersion = v;
    emit currentArtifactVersionChanged();
    syncCurrentArtifact();
}

void ChatController::openArtifact(const QString &identifier)
{
    const int n = m_artifacts.rowCount();
    if (n <= 0)
        return;
    int found = -1;
    if (!identifier.isEmpty())
    {
        for (int i = 0; i < n; ++i)
        {
            const Artifact a = m_artifacts.at(i);
            if (a.identifier == identifier || a.title == identifier)
            {
                found = i;
                break;
            }
        }
    }
    if (found < 0)
        found = (m_artIndex >= 0 && m_artIndex < n) ? m_artIndex : 0;
    setCurrentArtifactIndex(found);
    setArtifactPaneOpen(true);
}

void ChatController::openCurrentArtifactInBrowser()
{
    const QString html = currentArtifactPreviewHtml();
    if (html.isEmpty())
    {
        setError(QStringLiteral("Nothing to open in a browser for this artifact."));
        return;
    }
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (dir.isEmpty() || !QDir(dir).exists())
        dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (dir.isEmpty() || !QDir(dir).exists())
        dir = QDir::homePath();
    QDir().mkpath(dir);
    const QString path = dir + QStringLiteral("/shammy-preview.html");
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        setError(f.errorString());
        return;
    }
    f.write(html.toUtf8());
    f.close();
    const QUrl url = QUrl::fromLocalFile(path);
    if (!QDesktopServices::openUrl(url))
        setError(QStringLiteral("Could not open a browser."));
}

void ChatController::saveCurrentArtifact(const QString &destPath)
{
    QString path = destPath;
    const QUrl u(destPath);
    if (u.isLocalFile())
        path = u.toLocalFile();
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        setError(f.errorString());
        return;
    }
    const QByteArray bytes = currentArtifactHtml()
        ? currentArtifactPreviewHtml().toUtf8()
        : currentArtifactContent().toUtf8();
    f.write(bytes);
}

// A reply with nothing in it at all: stopped, or failed, before the first token.
static bool isEmptyReply(const ChatMessage &m)
{
    return m.role == QLatin1String("assistant") && m.content.trimmed().isEmpty() && m.reasoning.trimmed().isEmpty()
        && m.toolCallsJson.isEmpty();
}

// Ends a reply that was cut short. What there is of it is kept; a reply that
// never produced anything is dropped rather than saved as a blank message.
void ChatController::finishInterruptedReply()
{
    genFinishLast();
    if (isEmptyReply(genLast()))
        genRemoveLast();
    else
        persistLastAssistant();
}

void ChatController::onFinished(const QString &reason)
{
    // Stop the decode clock before tools run, so their time is not in the rate.
    rollTpsLeg();
    // The model is loaded now, so the server can say what context it really has.
    m_settings->probeLoadedContext();
    if (reason == QLatin1String("aborted"))
    {
        finishInterruptedReply();
        endGeneration();
        return;
    }
    genFinishLast();
    QJsonArray calls = assembledToolCalls();
    if (calls.isEmpty())
    {
        calls = ToolCallXml::parse(genLast().content);
    }
    const QJsonArray runnable = filterRunnableCalls(calls, m_toolFingerprints);

    if (ToolCallXml::looksLike(genLast().content))
    {
        genSetLastContent(ToolCallXml::strip(genLast().content));
    }

    const bool allowTools = !m_forceFinalWrite && m_toolRounds < 8;
    if (!runnable.isEmpty() && allowTools)
    {
        genSetLastToolCalls(QString::fromUtf8(QJsonDocument(runnable).toJson(QJsonDocument::Compact)));
        persistLastAssistant();
        m_pendingToolQueue = runnable;
        m_pendingToolI = 0;
        ++m_toolRounds;
        // The live tool row belongs to this assistant message until the round ends.
        setGenToolMessageId(genLast().id);
        runPendingTools();
        return;
    }
    // This reply is not running a tool, so no bubble shows the live row.
    setGenToolMessageId({});

    const bool blank = genLast().content.trimmed().isEmpty()
        && genLast().toolCallsJson.isEmpty();
    if (blank)
    {
        genRemoveLast();
    }
    else
    {
        persistLastAssistant();
    }
    m_forceFinalWrite = false;
    if (shouldForceFinalWrite(runnable.isEmpty() ? calls : runnable))
    {
        m_forceFinalWrite = true;
        ++m_finalWriteAttempts;
        startGeneration();
        return;
    }
    if (!blank)
    {
        extractArtifactsFrom(genLast());
    }
    const bool wasAttached = m_genAttached;
    endGeneration();
    emit emptyHintChanged();
    if (wasAttached)
    {
        // A server total stands until the message set changes. Replacing it
        // here with the character estimate made auto-compact fire late.
        if (!(m_serverUsage >= 0 && m_serverUsageConv == m_convId))
        {
            refreshContextUsage();
        }
        maybeAutoCompact();
    }
}

bool ChatController::shouldForceFinalWrite(const QJsonArray &leftoverCalls) const
{
    if (m_toolRounds <= 0 || m_finalWriteAttempts >= 2)
        return false;
    if (!leftoverCalls.isEmpty())
        return true;
    // After an image the reply is a caption, and the artifact nudge only
    // confuses the model into apologising for missing artifacts.
    if (m_imageShown)
    {
        return false;
    }
    return looksLikeToolPreface(genLast().content);
}

void ChatController::onFailed(const QString &err)
{
    finishInterruptedReply();
    // The template named the levels it accepts. Remember them for this model
    // so the saved word (often Medium) is not sent again.
    const EffortRejection rejected = effortRejectionFromError(err);
    if (!rejected.supported.isEmpty())
    {
        m_settings->setAcceptedEfforts(m_genBackendId, m_genModel, rejected.supported);
    }
    // This turn already went out with the rejected level. Send it once more
    // with the level this model accepts (often none). The timer waits until
    // the client has dropped the reply that just failed.
    const QString next = activeThinkingMode();
    if (!rejected.supported.isEmpty() && m_genThinking != next && !m_effortRetried)
    {
        m_effortRetried = true;
        m_genThinking = next;
        QTimer::singleShot(0, this, [this]()
        {
            if (m_genConvId.isEmpty())
            {
                return;
            }
            startGeneration();
        });
        return;
    }
    if (m_genAttached)
    {
        setError(explainServerError(err, m_store->backend(m_genBackendId).name, m_genModel));
    }
    endGeneration();
}

void ChatController::stop()
{
    if (m_sendGatePending || m_slotPromptOpen)
    {
        // Stopped while a send waited on the free-slot check, or while its
        // offer was open: the check is dropped and nothing goes out.
        closeBackendSuggestion();
        return;
    }
    // An upscale is not part of a chat reply, so cancel it even when nothing
    // is streaming. The failed handler clears the progress line.
    if (m_imageUpscaleRunning)
    {
        m_imageUpscale.cancel();
    }
    if (m_compacting)
    {
        // A prompt held back for a pre-send compaction is dropped too: the
        // user stopped, not paused.
        m_pendingSend = false;
        m_client->abortComplete();
        finishCompacting();
        setCompactStatus(QStringLiteral("Compaction cancelled."));
        return;
    }
    if (m_genConvId.isEmpty())
        return;
    if (m_client->busy())
    {
        // Aborting the live stream re-enters onFinished("aborted"), which
        // finalizes the generation through endGeneration().
        m_client->abort();
        return;
    }
    // Between tool rounds there is no live reply to abort; finalize directly.
    finishInterruptedReply();
    endGeneration();
}

void ChatController::setWebSearch(bool v)
{
    if (m_webSearch == v)
        return;
    m_webSearch = v;
    emit webSearchChanged();
}

bool ChatController::webSearchAvailable() const
{
    return m_settings && m_settings->webSearchReady() && m_settings->modelTools();
}

bool ChatController::webSearchActive() const
{
    return m_webSearch && webSearchAvailable();
}

void ChatController::setToolActivity(const QString &s)
{
    // Tool activity belongs to the visible conversation; a detached background
    // generation must not paint its "Searching…" label onto the viewed chat.
    const QString v = (m_genAttached || m_genConvId.isEmpty()) ? s : QString();
    if (m_toolActivity == v)
        return;
    m_toolActivity = v;
    emit toolActivityChanged();
}

void ChatController::setGenToolMessageId(const QString &id)
{
    // Remember the assistant message for this tool round, including while the
    // user is looking at another chat.
    m_genToolMessageId = id;
    publishToolActivityMessageId();
}

void ChatController::publishToolActivityMessageId()
{
    // Only the chat that is generating shows the live tool row.
    const QString shown = m_genAttached ? m_genToolMessageId : QString();
    if (m_toolActivityMessageId == shown)
    {
        return;
    }
    m_toolActivityMessageId = shown;
    emit toolActivityMessageIdChanged();
}

void ChatController::finishToolMessage(const QString &toolCallId, const QString &name, const QString &content)
{
    // A tool call can resolve after its generation was stopped or superseded
    // (async MCP/web callback). Drop the late result instead of resurrecting it.
    if (m_genConvId.isEmpty())
    {
        return;
    }
    ChatMessage tm;
    tm.id = newId();
    tm.conversationId = m_genConvId;
    tm.role = QStringLiteral("tool");
    tm.toolCallId = toolCallId;
    tm.content = name.isEmpty() ? content : QStringLiteral("[%1]\n%2").arg(name, content);
    tm.createdAt = nowMs();
    genAppend(tm);
    if (!m_genPrivate && !m_genConvId.isEmpty())
    {
        m_store->upsertMessage(tm);
    }
    setToolActivity({});
    ++m_pendingToolI;
    runPendingTools();
}

void ChatController::runPendingTools()
{
    if (m_pendingToolI >= m_pendingToolQueue.size())
    {
        // The round is over. The follow-up reply is the model's, not a tool row.
        setGenToolMessageId({});
        startGeneration();
        return;
    }
    executeOneTool();
}

void ChatController::executeOneTool()
{
    const QJsonObject call = m_pendingToolQueue.at(m_pendingToolI).toObject();
    const QJsonObject fn = toolFunction(call);
    const QString name = fn.value(QStringLiteral("name")).toString();
    const QString argsStr = fn.value(QStringLiteral("arguments")).toString();
    const QString id = call.value(QStringLiteral("id")).toString();
    const QString fp = toolFingerprint(call);
    // Web and MCP results come back asynchronously and cannot be cancelled. If
    // the generation has ended in the meantime (Stop, new chat, a new message),
    // the result belongs to nobody: delivering it would add a stray tool message
    // to the next reply and restart the stream under it.
    const quint64 epoch = m_toolEpoch;
    const auto deliver = [this, epoch, id](const QString &toolName, const QString &content)
    {
        if (epoch != m_toolEpoch)
            return;
        finishToolMessage(id, toolName, content);
    };
    if (m_toolFingerprints.contains(fp))
    {
        const QUrl asset = webFetchUrl(call);
        finishToolMessage(id, name,
                          WebSearch::isStaticAssetUrl(asset)
                              ? WebSearch::staticAssetHint(asset)
                              : QStringLiteral("Already executed this call. Use the earlier result."));
        return;
    }
    if (name == QLatin1String("web_search"))
    {
        m_toolFingerprints.insert(fp);
        QJsonParseError perr;
        const QJsonDocument adoc = QJsonDocument::fromJson(argsStr.toUtf8(), &perr);
        const QJsonObject args = adoc.isObject() ? adoc.object() : QJsonObject{};
        const QString query = args.value(QStringLiteral("query")).toString().trimmed();
        QString activity = QStringLiteral("Searching the web…");
        if (!query.isEmpty())
        {
            QString q = query;
            if (q.size() > 72)
            {
                q.truncate(71);
                q += QChar(0x2026);
            }
            activity = QStringLiteral("Searching the web for “%1”…").arg(q);
        }
        setToolActivity(activity);
        m_web.search(m_settings->webSearchProvider(), m_settings->webSearchApiKey(), query,
                     [deliver](const QString &text, const QString &error)
                     {
                         deliver(QStringLiteral("web_search"), error.isEmpty() ? text : error);
                     });
        return;
    }
    if (name == QLatin1String("web_fetch"))
    {
        m_toolFingerprints.insert(fp);
        QJsonParseError perr;
        const QJsonDocument adoc = QJsonDocument::fromJson(argsStr.toUtf8(), &perr);
        const QJsonObject args = adoc.isObject() ? adoc.object() : QJsonObject{};
        const QString url = args.value(QStringLiteral("url")).toString().trimmed();
        if (WebSearch::isStaticAssetUrl(QUrl(url)))
        {
            // One CDN hint is enough; the next model turn must write HTML.
            m_forceFinalWrite = true;
        }
        QString activity = QStringLiteral("Fetching page…");
        const QString host = QUrl(url).host();
        if (!host.isEmpty())
            activity = QStringLiteral("Fetching %1…").arg(host);
        setToolActivity(activity);
        m_web.fetch(url,
                    [deliver](const QString &text, const QString &error)
                    {
                        deliver(QStringLiteral("web_fetch"), error.isEmpty() ? text : error);
                    },
                    m_settings->webFetchOptions());
        return;
    }
    if (name == QLatin1String("load_skill"))
    {
        m_toolFingerprints.insert(fp);
        const QJsonObject args = QJsonDocument::fromJson(argsStr.toUtf8()).object();
        const QString skill = args.value(QStringLiteral("name")).toString();
        setToolActivity(QStringLiteral("Loading the %1 skill…").arg(skill.trimmed()));
        // A skill is read into the context like an attached file, and sized the same way.
        const qint64 room = FileImport::perFileLimitBytes(FileImport::budgetBytes(
            m_settings->contextSizeFor(m_genBackendId, m_genModel)));
        QString error;
        const QString text = Skills::load(m_skills, skill, args.value(QStringLiteral("file")).toString(), room, &error);
        finishToolMessage(id, name, error.isEmpty() ? text : error);
        return;
    }
    if (name == QLatin1String("run_command"))
    {
        if (!m_settings->shellEnabled())
        {
            finishToolMessage(id, name,
                              QStringLiteral("Running commands is turned off. The user can turn it on in Settings → Skills."));
            return;
        }
        const QJsonObject args = QJsonDocument::fromJson(argsStr.toUtf8()).object();
        const QString command = args.value(QStringLiteral("command")).toString();
        const QString cwd = args.value(QStringLiteral("cwd")).toString();
        if (command.trimmed().isEmpty())
        {
            finishToolMessage(id, name, QStringLiteral("No command given."));
            return;
        }
        // Every command is shown to the user first, unless they allowed commands for this chat.
        const QString key = QStringLiteral("shell/run_command");
        const QString shown = cwd.trimmed().isEmpty() ? command : QStringLiteral("cd %1\n%2").arg(cwd.trimmed(), command);
        if (!m_sessionAllow.contains(key) && !m_permOnce)
        {
            m_permOpen = true;
            m_permKind = QStringLiteral("shell");
            m_permTool = name;
            m_permServer = ShellCommand::shellName();
            m_permArgs = shown;
            m_permToolId = id;
            emit permissionChanged();
            return;
        }
        m_permOnce = false;
        m_toolFingerprints.insert(fp);
        QString line = command.simplified();
        if (line.size() > 72)
        {
            line.truncate(71);
            line += QChar(0x2026);
        }
        setToolActivity(QStringLiteral("Running %1…").arg(line));
        ShellCommand::Options opts;
        opts.workingDirectory = cwd;
        opts.maxOutputBytes = qMin<qint64>(ShellCommand::kDefaultMaxOutputBytes,
                                           FileImport::perFileLimitBytes(FileImport::budgetBytes(
                                               m_settings->contextSizeFor(m_genBackendId, m_genModel))));
        m_shell.run(command, opts, [deliver, name](const QString &text, const QString &error)
        {
            deliver(name, error.isEmpty() ? text : error);
        });
        return;
    }
    if (name == QLatin1String("generate_image"))
    {
        // Parse the tool arguments and start an async image generation job.
        m_toolFingerprints.insert(fp);
        QJsonParseError perr;
        const QJsonDocument adoc = QJsonDocument::fromJson(argsStr.toUtf8(), &perr);
        const QJsonObject args = adoc.isObject() ? adoc.object() : QJsonObject{};
        const QString prompt = args.value(QStringLiteral("prompt")).toString().trimmed();
        const QString subject = args.value(QStringLiteral("subject")).toString().trimmed();
        const QString aspect = args.value(QStringLiteral("aspect")).toString().trimmed();
        const QString quality = args.value(QStringLiteral("quality")).toString().trimmed();
        const qint64 seed = args.value(QStringLiteral("seed")).toInteger(-1);
        if (prompt.isEmpty())
        {
            deliver(QStringLiteral("generate_image"), QStringLiteral("The prompt must not be empty."));
            return;
        }
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        ImageGen::ImageJobSpec spec;
        spec.baseUrl = QUrl(m_settings->imageGenUrl());
        spec.token = m_settings->imageGenToken();
        spec.preset = ImageGen::presetFor(subject, quality);
        spec.prompt = prompt;
        spec.aspect = ImageGen::aspectFromSize(aspect);
        spec.seed = seed;
        spec.dataDirectory = dataDir;
        // Disconnect any previous image-gen connections before wiring new ones.
        disconnect(m_imageGenProgressConn);
        disconnect(m_imageGenFinishedConn);
        disconnect(m_imageGenFailedConn);
        setToolActivity(QStringLiteral("Starting image generation…"));
        // Connect progress to the tool-activity label shown in the conversation.
        m_imageGenProgressConn = connect(&m_imageGen, &ImageGen::progress, this, [this](const QString &, const QString &text)
        {
            setToolActivity(text);
        });
        // On success: look up width/height/seed from the JSON file and deliver the result.
        m_imageGenFinishedConn = connect(&m_imageGen, &ImageGen::finished, this, [this, deliver, id, dataDir](const QString &jobId, const QString &path)
        {
            disconnect(m_imageGenProgressConn);
            disconnect(m_imageGenFinishedConn);
            disconnect(m_imageGenFailedConn);
            QString foundJobId;
            QString foundPath;
            QJsonObject fields;
            if (ImageGen::imageForToolResult(
                    ImageGen::formatToolResult(jobId, {}, 0, 0, -1), dataDir, foundJobId, foundPath, fields))
            {
                const QString preset = fields.value(QStringLiteral("preset")).toString();
                const int width = fields.value(QStringLiteral("width")).toInt();
                const int height = fields.value(QStringLiteral("height")).toInt();
                const qint64 seedVal = fields.value(QStringLiteral("seed")).toInteger(-1);
                // Mark that an image has been shown so shouldForceFinalWrite
                // does not re-prompt the model with an artifact nudge.
                m_imageShown = true;
                deliver(QStringLiteral("generate_image"), ImageGen::formatToolResult(jobId, preset, width, height, seedVal));
            }
            else
            {
                deliver(QStringLiteral("generate_image"), QStringLiteral("Image saved but metadata could not be read."));
            }
        });
        // On failure: map the error and deliver it.
        m_imageGenFailedConn = connect(&m_imageGen, &ImageGen::failed, this, [this, deliver, id](const QString &jobId, const QString &error)
        {
            disconnect(m_imageGenProgressConn);
            disconnect(m_imageGenFinishedConn);
            disconnect(m_imageGenFailedConn);
            deliver(QStringLiteral("generate_image"), error);
        });
        m_imageGen.start(spec);
        return;
    }
    const McpTool tool = m_mcp->host()->findTool(name);
    const QString key = tool.server + QLatin1Char('/') + tool.name;
    const bool allowed = m_sessionAllow.contains(key) || m_store->isAlwaysAllowed(tool.server, tool.name)
        || tool.name.isEmpty() || m_permOnce;
    if (!allowed && !tool.name.isEmpty())
    {
        m_permOpen = true;
        m_permKind = QStringLiteral("mcp");
        m_permTool = name;
        m_permServer = tool.server;
        m_permArgs = argsStr;
        m_permToolId = id;
        emit permissionChanged();
        return;
    }
    m_permOnce = false;
    if (tool.name.isEmpty())
    {
        finishToolMessage(id, {}, QStringLiteral("unknown tool"));
        return;
    }
    // Record the call only once it is actually dispatched. The permission
    // dialog re-enters this function; inserting earlier made approval look
    // like a duplicate and skipped the tool.
    m_toolFingerprints.insert(fp);
    QJsonParseError perr;
    const QJsonDocument adoc = QJsonDocument::fromJson(argsStr.toUtf8(), &perr);
    const QJsonObject args = adoc.isObject() ? adoc.object() : QJsonObject{};
    m_mcp->host()->callTool(name, args, [deliver, name](const QJsonValue &result, const QString &error)
    {
        QString content;
        if (!error.isEmpty())
            content = error;
        else if (result.isObject())
        {
            const QJsonArray arr = result.toObject().value(QStringLiteral("content")).toArray();
            QStringList bits;
            for (const auto &v : arr)
            {
                const QJsonObject o = v.toObject();
                bits << o.value(QStringLiteral("text")).toString();
            }
            content = bits.join(QLatin1Char('\n'));
            if (content.isEmpty())
                content = QString::fromUtf8(QJsonDocument(result.toObject()).toJson(QJsonDocument::Compact));
        }
        else
        {
            content = result.toString();
        }
        deliver(name, content);
    });
}

void ChatController::resolvePermission(const QString &decision)
{
    if (!m_permOpen)
        return;
    const bool shell = m_permKind == QLatin1String("shell");
    const McpTool tool = shell ? McpTool{} : m_mcp->host()->findTool(m_permTool);
    const QString key = shell ? QStringLiteral("shell/run_command") : tool.server + QLatin1Char('/') + tool.name;
    m_permOpen = false;
    emit permissionChanged();
    if (decision == QLatin1String("deny"))
    {
        finishToolMessage(m_permToolId, {}, QStringLiteral("User denied tool call"));
        return;
    }
    // "Once" lets this one call through; it used to allow the tool for the rest of the chat.
    m_permOnce = decision == QLatin1String("once");
    if (decision == QLatin1String("chat"))
        m_sessionAllow.insert(key);
    // A command line is never allowed for good: each new chat asks again.
    if (decision == QLatin1String("always"))
    {
        m_sessionAllow.insert(key);
        if (!shell)
            m_store->allowAlways(tool.server, tool.name);
    }
    executeOneTool();
}

// Drops the open conversation's messages from row `from` onwards. Compaction
// summaries are kept: they stand in for older history that no longer exists
// anywhere else. A private chat lives only in the model, so it is cut in place;
// reloading it from the store would find nothing (and end the private session).
// Saved chats are deleted by id, not by timestamp, so only these rows go.
void ChatController::dropMessagesFrom(int from)
{
    const QVector<ChatMessage> all = m_messages.all();
    if (from < 0 || from >= all.size())
        return;
    QVector<ChatMessage> kept = all.mid(0, from);
    QStringList doomed;
    for (int i = from; i < all.size(); ++i)
    {
        if (Compact::isCompactMessage(all.at(i)))
            kept.append(all.at(i));
        else
            doomed.append(all.at(i).id);
    }
    // The artifacts those messages produced go with them; otherwise they stay
    // listed, and the next reply's artifact is numbered as a later version.
    if (m_private)
    {
        m_messages.setMessages(kept);
        QList<Artifact> left;
        for (int i = 0; i < m_artifacts.rowCount(); ++i)
        {
            const Artifact a = m_artifacts.at(i);
            if (!doomed.contains(a.messageId))
                left.append(a);
        }
        if (left.size() != m_artifacts.rowCount())
        {
            applyArtifactItems(left);
            if (left.isEmpty())
                setArtifactPaneOpen(false);
        }
        m_toolRounds = 0;
        m_forceFinalWrite = false;
        m_finalWriteAttempts = 0;
        m_imageShown = false;
        refreshContextUsage();
        return;
    }
    m_store->deleteArtifactsForMessages(doomed);
    m_store->deleteMessages(doomed);
    openConversation(m_convId);
}

void ChatController::regenerate()
{
    if (m_streaming || m_compacting || m_convId.isEmpty())
        return;
    if (!m_genConvId.isEmpty())
    {
        stop();
    }
    const QVector<ChatMessage> all = m_messages.all();
    int lastUser = -1;
    for (int i = all.size() - 1; i >= 0; --i)
    {
        if (all[i].role == QLatin1String("user"))
        {
            lastUser = i;
            break;
        }
    }
    // Keep the user message, drop everything after it.
    if (lastUser < 0 || lastUser + 1 >= all.size())
        return;
    dropMessagesFrom(lastUser + 1);
    m_toolRounds = 0;
    startGeneration();
}

void ChatController::editAndResend(const QString &messageId, const QString &newText)
{
    if (m_streaming || m_compacting)
        return;
    if (!m_genConvId.isEmpty())
    {
        stop();
    }
    const QVector<ChatMessage> all = m_messages.all();
    int idx = -1;
    for (int i = 0; i < all.size(); ++i)
    {
        if (all[i].id == messageId)
        {
            idx = i;
            break;
        }
    }
    if (idx < 0)
        return;
    dropMessagesFrom(idx);
    m_composer = newText;
    emit composerTextChanged();
    send();
}

void ChatController::renameConversation(const QString &id, const QString &title)
{
    Conversation c = m_store->conversation(id);
    if (c.id.isEmpty())
        return;
    const QString next = title.trimmed();
    if (next.isEmpty() || next == c.title)
        return;
    c.title = next;
    c.updatedAt = nowMs();
    m_store->upsertConversation(c);
}

void ChatController::deleteConversation(const QString &id)
{
    if (id == m_genConvId)
    {
        stop();
    }
    m_store->deleteConversation(id);
    if (m_convId == id)
        newChat();
}

void ChatController::togglePin(const QString &id)
{
    Conversation c = m_store->conversation(id);
    if (c.id.isEmpty())
        return;
    c.pinned = !c.pinned;
    m_store->upsertConversation(c);
}

void ChatController::moveToProject(const QString &id, const QString &projectId)
{
    Conversation c = m_store->conversation(id);
    if (c.id.isEmpty())
    {
        return;
    }
    c.projectId = projectId;
    c.updatedAt = nowMs();
    m_store->upsertConversation(c);
    if (id == m_convId)
    {
        emit conversationChanged();
    }
}

void ChatController::setCompactStatus(const QString &s)
{
    if (m_compactStatus == s)
    {
        return;
    }
    m_compactStatus = s;
    emit compactStatusChanged();
}

void ChatController::finishCompacting()
{
    m_compacting = false;
    m_autoCompact = false;
    m_pendingPlan = {};
    m_compactConvId.clear();
    emit compactingChanged();
}

QVariantList ChatController::matchingSlashCommands(const QString &text) const
{
    QVariantList out;
    const auto cmds = Compact::matchingSlash(text);
    for (const Compact::SlashCommand &c : cmds)
    {
        QVariantMap m;
        m.insert(QStringLiteral("name"), c.name);
        m.insert(QStringLiteral("args"), c.args);
        m.insert(QStringLiteral("help"), c.help);
        out.append(m);
    }
    return out;
}

void ChatController::compact(const QString &extra)
{
    startCompact(extra, false);
}

QString ChatController::summarizedArtifactNote(const QVector<ChatMessage> &msgs) const
{
    QSet<QString> ids;
    for (const ChatMessage &m : msgs)
    {
        if (!m.id.isEmpty())
        {
            ids.insert(m.id);
        }
    }
    if (ids.isEmpty())
    {
        return {};
    }
    QList<Artifact> arts;
    if (m_private)
    {
        for (int i = 0; i < m_artifacts.rowCount(); ++i)
        {
            arts.append(m_artifacts.at(i));
        }
    }
    else if (m_store && !m_convId.isEmpty())
    {
        arts = m_store->artifactsForConversation(m_convId);
    }
    QStringList lines;
    for (const Artifact &a : arts)
    {
        if (!ids.contains(a.messageId))
        {
            continue;
        }
        QString title = a.title.trimmed();
        if (title.isEmpty())
        {
            title = a.identifier.trimmed();
        }
        const QString ident = a.identifier.trimmed();
        if (title.isEmpty())
        {
            continue;
        }
        if (ident.isEmpty() || ident == title)
        {
            lines.append(QStringLiteral("- %1").arg(title));
        }
        else
        {
            lines.append(QStringLiteral("- %1 (%2)").arg(title, ident));
        }
    }
    if (lines.isEmpty())
    {
        return {};
    }
    return QStringLiteral("\nArtifacts from the summarized turns:\n")
           + lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void ChatController::retargetCompactArtifacts(const QStringList &fromIds, const QString &toId)
{
    if (fromIds.isEmpty() || toId.isEmpty())
    {
        return;
    }
    if (!m_private)
    {
        if (m_store)
        {
            m_store->retargetArtifacts(fromIds, toId);
        }
        loadArtifacts();
        return;
    }
    const QSet<QString> from(fromIds.cbegin(), fromIds.cend());
    QList<Artifact> items;
    bool changed = false;
    for (int i = 0; i < m_artifacts.rowCount(); ++i)
    {
        Artifact a = m_artifacts.at(i);
        if (from.contains(a.messageId))
        {
            a.messageId = toId;
            changed = true;
        }
        items.append(a);
    }
    if (changed)
    {
        applyArtifactItems(items);
    }
}

bool ChatController::contextOverCompactThreshold() const
{
    const qint64 lim = contextLimit();
    if (lim <= 0)
    {
        return false;
    }
    qint64 used = m_contextUsed;
    if (m_serverUsage >= 0 && m_serverUsageConv == m_convId)
    {
        used = m_serverUsage;
    }
    // 64-bit: a large window times the percent overflows a 32-bit int.
    const qint64 mark = lim * m_settings->compactionThreshold();
    return used * 100 >= mark;
}

void ChatController::maybeAutoCompact()
{
    if (m_suppressAutoCompact || m_compacting || m_streaming || !m_genConvId.isEmpty())
    {
        return;
    }
    // A fresh reply starts the count over. The follow-up calls startCompact
    // itself, so it does not come through here.
    m_autoCompactPasses = 0;
    if (!contextOverCompactThreshold())
    {
        return;
    }
    startCompact({}, true);
}

void ChatController::startCompact(const QString &extra, bool automatic, int keepTurns)
{
    if (m_streaming || m_compacting || !m_genConvId.isEmpty())
    {
        setCompactStatus(QStringLiteral("Wait for the current reply to finish."));
        return;
    }
    if (m_settings->currentModel().isEmpty())
    {
        setError(QStringLiteral("Select a model first."));
        return;
    }
    if (keepTurns < 1)
    {
        keepTurns = automatic ? Compact::kKeepUserTurns : 1;
    }
    m_pendingPlan = Compact::plan(m_messages.all(), keepTurns);
    if (!m_pendingPlan.canCompact())
    {
        int userTurns = 0;
        for (const ChatMessage &m : m_messages.all())
        {
            if (m.role == QLatin1String("user"))
            {
                ++userTurns;
            }
        }
        if (userTurns < 2)
        {
            setCompactStatus(QStringLiteral(
                "Nothing to compact yet. Need at least two user turns so one can be summarized and the latest kept."));
        }
        else
        {
            setCompactStatus(QStringLiteral(
                "Nothing to compact — the latest exchange is already the whole chat."));
        }
        return;
    }
    ensureConversation();
    m_compactConvId = m_convId;
    m_usedBeforeCompact = m_contextUsed;
    if (m_serverUsage >= 0 && m_serverUsageConv == m_convId)
    {
        m_usedBeforeCompact = m_serverUsage;
    }
    m_autoCompact = automatic;
    m_compacting = true;
    emit compactingChanged();
    setCompactStatus(automatic ? QStringLiteral("Context threshold reached · compacting…")
                               : QStringLiteral("Compacting conversation…"));

    ChatRequest req;
    const Backend b = m_settings->currentBackend();
    req.baseUrl = b.baseUrl;
    req.apiKey = b.apiKey;
    req.ollamaNative = m_settings->backendIsOllama(b.id);
    req.model = m_settings->currentModel();
    QString transcript = Compact::transcript(m_pendingPlan.summarized);
    transcript += summarizedArtifactNote(m_pendingPlan.summarized);
    req.messages = Compact::summaryRequest(transcript, extra);
    req.temperature = 0.2;
    req.maxTokens = 2048;
    req.contextSize = m_settings->contextSize();
    req.stream = false;
    m_client->completeChat(req);
}

void ChatController::onCompactCompleted(const QString &text, const QString &finishReason)
{
    if (!m_compacting)
    {
        return;
    }
    if (m_convId != m_compactConvId)
    {
        m_pendingSend = false;
        finishCompacting();
        return;
    }
    const QString reason = finishReason.trimmed().isEmpty() ? QStringLiteral("stop")
                                                            : finishReason.trimmed();
    // A summary cut off by the token cap, or an empty one, is not applied.
    // Deleting the source turns would throw away history the summary missed.
    // Do not ask again immediately: the same span would be cut off again.
    if (text.trimmed().isEmpty() || reason == QLatin1String("length"))
    {
        const bool automatic = m_autoCompact;
        finishCompacting();
        setCompactStatus(QStringLiteral("Summary was cut short. Earlier turns were kept."));
        // A prompt held back for this compaction still goes out: dropping the
        // user's message would be worse than an over-full context.
        if (automatic)
        {
            resumePendingSend();
        }
        return;
    }
    QStringList summarizedIds;
    for (const ChatMessage &m : m_pendingPlan.summarized)
    {
        if (!m.id.isEmpty())
        {
            summarizedIds.append(m.id);
        }
    }
    if (!m_private)
    {
        m_store->deleteMessages(summarizedIds);
    }
    ChatMessage sum;
    sum.id = newId();
    sum.conversationId = m_convId;
    sum.role = QStringLiteral("system");
    sum.content = Compact::storedSummaryBody(text);
    // The store orders by created_at, so the summary must sort ahead of the turns
    // kept after it: give it the place the history it replaces started at.
    qint64 at = m_pendingPlan.summarized.isEmpty() ? 0 : m_pendingPlan.summarized.first().createdAt;
    if (at <= 0 && !m_pendingPlan.tail.isEmpty())
        at = m_pendingPlan.tail.first().createdAt - 1;
    sum.createdAt = at > 0 ? at : nowMs();
    persistMessage(sum);
    // The files stay. They hang off the summary, which is the turn that now
    // stands for the messages that produced them.
    retargetCompactArtifacts(summarizedIds, sum.id);

    QVector<ChatMessage> next;
    next.append(sum);
    next += m_pendingPlan.tail;
    m_messages.setMessages(next);

    const int before = m_usedBeforeCompact;
    const int lim = contextLimit();
    // The message set changed, so the server total is for a prompt we no
    // longer send. The meter falls back to the character estimate.
    m_serverUsage = -1;
    m_serverUsageConv.clear();
    m_contextUsed = -1;
    refreshContextUsage();
    const int after = m_contextUsed;
    const int pctBefore = (lim > 0) ? qRound(100.0 * double(before) / double(lim)) : 0;
    const int pctAfter = (lim > 0) ? qRound(100.0 * double(after) / double(lim)) : 0;
    // Captured before finishCompacting() clears it.
    const bool automaticWas = m_autoCompact;
    finishCompacting();
    setCompactStatus(QStringLiteral("Compacted · %1 → %2 (%3% → %4%)")
                         .arg(formatUsageSize(before), formatUsageSize(after))
                         .arg(pctBefore)
                         .arg(pctAfter));
    if (!automaticWas)
    {
        return;
    }
    ++m_autoCompactPasses;
    // One follow-up, keeping a single user turn, when the summary finished
    // but the chat is still over the line. A third pass does not run.
    if (m_autoCompactPasses < 2 && contextOverCompactThreshold())
    {
        startCompact({}, true, 1);
        // A prompt held back for this compaction waits for the follow-up too.
        if (compacting())
        {
            return;
        }
    }
    m_suppressAutoCompact = true;
    resumePendingSend();
}

void ChatController::onCompactFailed(const QString &err)
{
    if (!m_compacting)
    {
        return;
    }
    finishCompacting();
    if (err == QLatin1String("aborted"))
    {
        // The user stopped it; send() already dropped the held prompt.
        setCompactStatus(QStringLiteral("Compaction cancelled."));
        return;
    }
    setError(QStringLiteral("Compaction failed: ") + err);
    setCompactStatus({});
    // A prompt held back for a compaction that failed still goes out.
    resumePendingSend();
}

// Sends the prompt that send() held back while the pre-send compaction ran.
// Called once the compaction is settled — applied, skipped, cut short or
// failed — so the reply is generated against the summarized history.
void ChatController::resumePendingSend()
{
    if (!m_pendingSend)
    {
        return;
    }
    m_pendingSend = false;
    if (m_compacting || m_streaming)
    {
        return;
    }
    startGeneration();
}
