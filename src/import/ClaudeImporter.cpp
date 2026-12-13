#include "import/ClaudeImporter.h"
#include "import/ClaudeChatMerge.h"
#include "import/ClaudeCookies.h"
#include "import/ClaudeDryRun.h"
#include "controllers/ProjectController.h"
#include "controllers/SettingsController.h"
#include "persist/Store.h"
#include "Util.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

static const char *kUserAgent =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/128.0.0.0 Safari/537.36";

// One page of the account-wide chat list at a time.
static const int kChatPage = 100;

ClaudeImporter::ClaudeImporter(ProjectController *projects, Store *store, SettingsController *settings,
                               QObject *parent)
    : QObject(parent)
    , m_projectsCtl(projects)
    , m_store(store)
    , m_settings(settings)
{
}

void ClaudeImporter::setBusy(bool v)
{
    if (m_busy == v)
        return;
    m_busy = v;
    emit busyChanged();
}

void ClaudeImporter::holdBusy()
{
    ++m_holdBusy;
    setBusy(true);
}

void ClaudeImporter::releaseBusy()
{
    if (m_holdBusy > 0)
        --m_holdBusy;
    // The reply that ends the operation has not been counted out yet when this
    // runs inside its callback; the last --m_pending in getJson then clears
    // busy. With nothing in flight, clear it here.
    if (m_holdBusy == 0 && m_pending <= 0)
        setBusy(false);
}

void ClaudeImporter::setError(const QString &s)
{
    if (m_error == s)
        return;
    m_error = s;
    emit errorChanged();
}

void ClaudeImporter::setStatus(const QString &s)
{
    if (m_status == s)
        return;
    m_status = s;
    emit statusChanged();
}

void ClaudeImporter::setImportingId(const QString &id)
{
    if (m_importingId == id)
        return;
    m_importingId = id;
    emit importingIdChanged();
}

void ClaudeImporter::setSummary(const QString &s)
{
    if (m_summary == s)
        return;
    m_summary = s;
    emit summaryChanged();
}

void ClaudeImporter::getJson(const QString &path, const std::function<void(QJsonDocument, QString)> &done)
{
    const QUrl url(QStringLiteral("https://claude.ai") + path);
    QNetworkRequest req(url);
    req.setRawHeader("Cookie", m_session.cookieHeader.toUtf8());
    // Send exactly these cookies, every time. Left to itself Qt keeps the cookies
    // a reply sets (Claude's first reply sets one) and from then on sends those
    // in place of this header, which drops the session and gets "Invalid
    // authorization" for every request after the first.
    req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    req.setRawHeader("User-Agent", kUserAgent);
    req.setRawHeader("Accept", "application/json");
    req.setRawHeader("Origin", "https://claude.ai");
    req.setRawHeader("Referer", "https://claude.ai/projects");
    QNetworkReply *reply = m_nam.get(req);
    ++m_pending;
    setBusy(true);
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, done]()
    {
        reply->deleteLater();
        const QByteArray body = reply->readAll();
        QString err;
        QJsonDocument doc;
        if (reply->error() != QNetworkReply::NoError)
        {
            const QJsonObject o = QJsonDocument::fromJson(body).object();
            const QString api = o.value(QStringLiteral("error")).toObject().value(QStringLiteral("message")).toString();
            err = api.isEmpty() ? reply->errorString() : api;
        }
        else
        {
            doc = QJsonDocument::fromJson(body);
            if (doc.isNull())
                err = QStringLiteral("Claude returned a non-JSON response.");
        }
        done(doc, err);
        --m_pending;
        // Busy stays while a multi-request operation holds it, even in the gap
        // before the next request starts.
        if (m_pending <= 0 && m_holdBusy == 0)
        {
            m_pending = 0;
            setBusy(false);
        }
    });
}

void ClaudeImporter::refresh()
{
    setError({});
    setStatus(QStringLiteral("Reading Claude Desktop session…"));
    ClaudeSessionCookies cookies;
    QString err;
    if (!loadClaudeSessionCookies(&cookies, &err))
    {
        setStatus({});
        setError(err);
        m_projects.clear();
        emit projectsChanged();
        return;
    }
    m_session.orgId = cookies.orgId;
    m_session.cookieHeader = cookies.header;
    const QString path = QStringLiteral("/api/organizations/%1/projects?limit=100&include_harmony_projects=true")
                             .arg(m_session.orgId);
    getJson(path, [this](const QJsonDocument &doc, const QString &err)
    {
        if (!err.isEmpty())
        {
            setStatus({});
            setError(err.contains(QStringLiteral("authorization"), Qt::CaseInsensitive)
                         ? QStringLiteral("Claude rejected the session. Open Claude Desktop, sign in, and try again.")
                         : err);
            return;
        }
        QJsonArray arr = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
        QVariantList rows;
        for (const QJsonValue &v : arr)
        {
            const QJsonObject o = v.toObject();
            if (o.value(QStringLiteral("archived_at")).isString() && !o.value(QStringLiteral("archived_at")).toString().isEmpty())
                continue;
            QVariantMap row;
            row.insert(QStringLiteral("uuid"), o.value(QStringLiteral("uuid")).toString());
            row.insert(QStringLiteral("name"), o.value(QStringLiteral("name")).toString());
            row.insert(QStringLiteral("description"), o.value(QStringLiteral("description")).toString());
            rows.append(row);
        }
        m_projects = rows;
        emit projectsChanged();
        setStatus(rows.isEmpty() ? QStringLiteral("No Claude projects found.")
                                 : QStringLiteral("%1 project(s) in Claude.").arg(rows.size()));
        setError({});
    });
}

bool ClaudeImporter::ensureSession(QString *error)
{
    if (!m_session.orgId.isEmpty() && !m_session.cookieHeader.isEmpty())
        return true;
    ClaudeSessionCookies cookies;
    if (!loadClaudeSessionCookies(&cookies, error))
        return false;
    m_session.orgId = cookies.orgId;
    m_session.cookieHeader = cookies.header;
    return true;
}

void ClaudeImporter::finishImport()
{
    QString msg;
    if (m_importLoose)
    {
        const auto chats = [](int n)
        {
            return QStringLiteral("%1 chat%2").arg(n).arg(n == 1 ? QString() : QStringLiteral("s"));
        };
        if (m_importChats == 0)
            msg = QStringLiteral("No chats without a project were imported.");
        else if (m_importLooseUpdated == 0)
            msg = QStringLiteral("Imported %1 without a project.").arg(chats(m_importChats));
        else if (m_importLooseCreated == 0)
            msg = QStringLiteral("Updated %1 without a project.").arg(chats(m_importLooseUpdated));
        else
            msg = QStringLiteral("Imported %1 and updated %2 without a project.")
                      .arg(chats(m_importLooseCreated), chats(m_importLooseUpdated));
    }
    else
    {
        msg = QStringLiteral("%1 “%2” (%3 file%4, %5 chat%6).")
                  .arg(m_importUpdated ? QStringLiteral("Updated") : QStringLiteral("Imported"),
                       m_importName)
                  .arg(m_importFiles)
                  .arg(m_importFiles == 1 ? QString() : QStringLiteral("s"))
                  .arg(m_importChats)
                  .arg(m_importChats == 1 ? QString() : QStringLiteral("s"));
        if (m_importOverCap)
        {
            msg += QStringLiteral(" Over the preload budget for the selected model (%1 KB) — everything is stored, but not all "
                                  "of it is sent to the model.")
                       .arg(m_projectsCtl ? m_projectsCtl->preloadBudgetBytes() / 1024 : 0);
        }
    }
    if (!m_importNote.isEmpty())
        msg += m_importNote;
    m_resultLines << msg;
    emit resultLinesChanged();
    setError({});
    m_chatQueue.clear();
    m_importLocalId.clear();
    m_importLoose = false;
    m_importNote.clear();
    // The next checked row, or the end of the run.
    importNextRow();
}

void ClaudeImporter::importNextChat()
{
    // A loose chat import has no local project id: the chats stay out of a project.
    if (m_chatQueue.isEmpty() || !m_store || (!m_importLoose && m_importLocalId.isEmpty()))
    {
        finishImport();
        return;
    }
    const QJsonObject meta = m_chatQueue.takeFirst();
    const QString uuid = meta.value(QStringLiteral("uuid")).toString();
    setStatus(QStringLiteral("Importing chats %1/%2…")
                  .arg(m_importChats + 1)
                  .arg(m_importChatTotal));
    // render_all_tools: without it Claude replaces each tool call with "This block
    // is not supported on your current device yet."
    const QString path = QStringLiteral("/api/organizations/%1/chat_conversations/%2?rendering_mode=messages&render_all_tools=true")
                             .arg(m_session.orgId, uuid);
    getJson(path, [this, meta](const QJsonDocument &doc, const QString &err)
    {
        if (err.isEmpty() && doc.isObject() && m_store)
        {
            // Safe to repeat: updates what came from Claude, keeps what was added here.
            // The project id is empty for loose chats, which keeps them out of a project.
            const ClaudeChatMerge::Outcome out =
                ClaudeChatMerge::merge(m_store, m_importLocalId, m_settings ? m_settings->currentModel() : QString(),
                                       doc.object(), meta);
            ++m_importChats;
            if (m_importLoose)
            {
                if (out.created)
                    ++m_importLooseCreated;
                else
                    ++m_importLooseUpdated;
            }
        }
        importNextChat();
    });
}

void ClaudeImporter::importProject(const QString &uuid)
{
    // One row of a confirmed run; the driver keeps the session and busy state.
    if (uuid.isEmpty() || !m_projectsCtl)
    {
        importNextRow();
        return;
    }
    const QString detail = QStringLiteral("/api/organizations/%1/projects/%2").arg(m_session.orgId, uuid);
    getJson(detail, [this, uuid](const QJsonDocument &doc, const QString &err)
    {
        if (!err.isEmpty() || !doc.isObject())
        {
            failRun(err.isEmpty() ? QStringLiteral("Could not load that Claude project.") : err);
            return;
        }
        const QJsonObject o = doc.object();
        const QString name = o.value(QStringLiteral("name")).toString();
        const QString description = o.value(QStringLiteral("description")).toString();
        const QString prompt = o.value(QStringLiteral("prompt_template")).toString();
        const QString docsPath = QStringLiteral("/api/organizations/%1/projects/%2/docs").arg(m_session.orgId, uuid);
        getJson(docsPath, [this, uuid, name, description, prompt](const QJsonDocument &doc, const QString &err)
        {
            if (!err.isEmpty())
            {
                failRun(err);
                return;
            }
            QJsonArray files = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
            const bool existed = !m_store->projectBySourceId(uuid).id.isEmpty()
                || !m_store->projectByName(name).id.isEmpty();
            m_importLocalId = m_projectsCtl->ensureImportedProject(uuid, name, description);
            m_importUpdated = existed;
            m_importName = name;
            m_importFiles = 0;
            m_importChats = 0;
            m_importOverCap = false;
            m_chatQueue.clear();
            if (!prompt.trimmed().isEmpty())
                m_projectsCtl->setInstructions(prompt);
            qint64 bytes = prompt.toUtf8().size();
            for (const QJsonValue &v : files)
            {
                const QJsonObject f = v.toObject();
                const QString filename = f.value(QStringLiteral("file_name")).toString();
                const QString content = f.value(QStringLiteral("content")).toString();
                if (filename.isEmpty())
                    continue;
                m_projectsCtl->addFileFromContent(filename, content.toUtf8());
                bytes += content.toUtf8().size();
                ++m_importFiles;
            }
            m_importOverCap = bytes > m_projectsCtl->preloadBudgetBytes();
            const QString convPath = QStringLiteral("/api/organizations/%1/projects/%2/conversations")
                                         .arg(m_session.orgId, uuid);
            getJson(convPath, [this](const QJsonDocument &doc, const QString &err)
            {
                if (!err.isEmpty())
                {
                    // Say so in the finished message, but only when no chat
                    // was imported; the run carries on with the next row.
                    if (m_importChats == 0)
                        m_importNote = QStringLiteral(" Chats could not be loaded: %1").arg(err);
                    finishImport();
                    return;
                }
                QJsonArray arr = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
                for (const QJsonValue &v : arr)
                {
                    const QJsonObject c = v.toObject();
                    if (c.value(QStringLiteral("is_temporary")).toBool())
                        continue;
                    if (c.value(QStringLiteral("uuid")).toString().isEmpty())
                        continue;
                    m_chatQueue.append(c);
                }
                m_importChatTotal = m_chatQueue.size();
                if (m_chatQueue.isEmpty())
                {
                    finishImport();
                    return;
                }
                importNextChat();
            });
        });
    });
}

void ClaudeImporter::startLooseImport()
{
    // The loose phase of a confirmed run; the driver keeps the session and the
    // busy state.
    m_importLoose = true;
    m_importLocalId.clear();
    m_importChats = 0;
    m_importChatTotal = 0;
    m_importLooseCreated = 0;
    m_importLooseUpdated = 0;
    m_importNote.clear();
    m_listOffset = 0;
    m_chatQueue.clear();
    loadLooseChatPage();
}

void ClaudeImporter::loadLooseChatPage()
{
    // The same private claude.ai API the project importer uses, but for the whole
    // account, so the chats that are not in a project can be listed too. A page at
    // a time: a long history is many requests, and the session is rate-limited if
    // they are burst.
    const QString path = QStringLiteral("/api/organizations/%1/chat_conversations?limit=%2&offset=%3")
                             .arg(m_session.orgId)
                             .arg(kChatPage)
                             .arg(m_listOffset);
    getJson(path, [this](const QJsonDocument &doc, const QString &err)
    {
        if (!err.isEmpty())
        {
            if (m_chatQueue.isEmpty())
            {
                failRun(err);
            }
            else
            {
                // Import what was listed before the failure, and say so afterwards.
                m_importNote = QStringLiteral(" Some chats could not be listed: %1").arg(err);
                m_importChatTotal = m_chatQueue.size();
                importNextChat();
            }
            return;
        }
        QJsonArray arr = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
        for (const QJsonValue &v : arr)
        {
            const QJsonObject c = v.toObject();
            if (c.value(QStringLiteral("is_temporary")).toBool())
                continue;
            // Only the chats that are not in a project; the rest have their own import.
            if (!c.value(QStringLiteral("project_uuid")).toString().isEmpty())
                continue;
            if (c.value(QStringLiteral("uuid")).toString().isEmpty())
                continue;
            m_chatQueue.append(c);
        }
        m_listOffset += arr.size();
        if (arr.size() < kChatPage)
        {
            m_importChatTotal = m_chatQueue.size();
            if (m_chatQueue.isEmpty())
            {
                finishImport();
                return;
            }
            importNextChat();
            return;
        }
        setStatus(QStringLiteral("Listing chats without a project… %1 found so far.").arg(m_chatQueue.size()));
        loadLooseChatPage();
    });
}

namespace
{
QString counted(int n, const QString &one, const QString &many)
{
    return QStringLiteral("%1 %2").arg(n).arg(n == 1 ? one : many);
}

// One card in the dry-run report. `idle` is a row that would change nothing.
QVariantMap previewRow(const QString &title, const QString &badge, bool idle,
                       const QStringList &details)
{
    QVariantMap row;
    row.insert(QStringLiteral("title"), title);
    row.insert(QStringLiteral("badge"), badge);
    row.insert(QStringLiteral("idle"), idle);
    row.insert(QStringLiteral("details"), details);
    return row;
}

QVariantMap projectPreviewRow(const QString &name, const ClaudeDryRun::ProjectCounts &c)
{
    const QString label = name.isEmpty() ? QStringLiteral("Untitled project") : name;
    if (c.nothingToDo())
        return previewRow(label, QStringLiteral("Nothing to do"), true, {});
    QStringList details;
    if (c.filesAdded > 0)
        details << counted(c.filesAdded, QStringLiteral("file added"),
                           QStringLiteral("files added"));
    if (c.filesReplaced > 0)
        details << counted(c.filesReplaced, QStringLiteral("file replaced"),
                           QStringLiteral("files replaced"));
    if (c.chatsCreated > 0)
        details << counted(c.chatsCreated, QStringLiteral("new chat"),
                           QStringLiteral("new chats"));
    if (c.chatsUpdated > 0)
        details << counted(c.chatsUpdated, QStringLiteral("chat updated"),
                           QStringLiteral("chats updated"));
    const QString badge = c.update ? QStringLiteral("Update") : QStringLiteral("New");
    return previewRow(label, badge, false, details);
}

QVariantMap loosePreviewRow(int created, int updated)
{
    const QString title = QStringLiteral("Chats not in a project");
    if (created + updated == 0)
        return previewRow(title, QStringLiteral("Nothing to do"), true, {});
    QStringList details;
    if (created > 0)
        details << counted(created, QStringLiteral("new chat"),
                           QStringLiteral("new chats"));
    if (updated > 0)
        details << counted(updated, QStringLiteral("chat updated"),
                           QStringLiteral("chats updated"));
    return previewRow(title, QStringLiteral("Import"), false, details);
}
} // namespace

void ClaudeImporter::preview(const QVariantList &projectUuids, bool includeLoose)
{
    if (m_busy)
        return;
    m_selUuids.clear();
    for (const QVariant &v : projectUuids)
    {
        const QString uuid = v.toString();
        if (!uuid.isEmpty() && !m_selUuids.contains(uuid))
            m_selUuids << uuid;
    }
    m_selLoose = includeLoose;
    if (m_selUuids.isEmpty() && !m_selLoose)
        return;
    QString err;
    if (!ensureSession(&err))
    {
        setError(err);
        return;
    }
    setError({});
    m_summaryRows.clear();
    m_previewRows.clear();
    setSummary({});
    m_previewQueue.clear();
    for (const QString &uuid : m_selUuids)
        m_previewQueue.append(uuid);
    m_previewLoose = includeLoose;
    m_probeOffset = 0;
    m_probeCreated = 0;
    m_probeUpdated = 0;
    holdBusy();
    setImportingId(workingImportId());
    setStatus(QStringLiteral("Checking what would be imported…"));
    probeNext();
}

void ClaudeImporter::probeNext()
{
    if (!m_previewQueue.isEmpty())
    {
        probeProject(m_previewQueue.takeFirst().toString());
        return;
    }
    if (m_previewLoose)
    {
        m_previewLoose = false;
        probeLoosePage();
        return;
    }
    finishPreview();
}

void ClaudeImporter::probeProject(const QString &uuid)
{
    // Reads the same three listings the import itself uses, then compares them
    // with what is stored here. Nothing is merged or written.
    const QString detail = QStringLiteral("/api/organizations/%1/projects/%2").arg(m_session.orgId, uuid);
    getJson(detail, [this, uuid](const QJsonDocument &doc, const QString &err)
    {
        if (!err.isEmpty() || !doc.isObject())
        {
            failProbe(err.isEmpty() ? QStringLiteral("Could not load that Claude project.") : err);
            return;
        }
        const QString name = doc.object().value(QStringLiteral("name")).toString();
        setStatus(QStringLiteral("Checking “%1”…").arg(name.isEmpty() ? QStringLiteral("Untitled project") : name));
        const QString docsPath = QStringLiteral("/api/organizations/%1/projects/%2/docs").arg(m_session.orgId, uuid);
        getJson(docsPath, [this, uuid, name](const QJsonDocument &doc, const QString &err)
        {
            if (!err.isEmpty())
            {
                failProbe(err);
                return;
            }
            const QJsonArray docs = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
            const QString convPath = QStringLiteral("/api/organizations/%1/projects/%2/conversations")
                                         .arg(m_session.orgId, uuid);
            getJson(convPath, [this, uuid, name, docs](const QJsonDocument &doc, const QString &err)
            {
                if (!err.isEmpty())
                {
                    failProbe(err);
                    return;
                }
                const QJsonArray convs = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
                const ClaudeDryRun::ProjectCounts c = ClaudeDryRun::project(m_store, uuid, name, docs, convs);
                m_previewRows << projectPreviewRow(name, c);
                probeNext();
            });
        });
    });
}

void ClaudeImporter::probeLoosePage()
{
    // The same paging the loose import uses, one request at a time; the chat
    // bodies are not fetched until the import is confirmed.
    setStatus(QStringLiteral("Checking chats without a project…"));
    const QString path = QStringLiteral("/api/organizations/%1/chat_conversations?limit=%2&offset=%3")
                             .arg(m_session.orgId)
                             .arg(kChatPage)
                             .arg(m_probeOffset);
    getJson(path, [this](const QJsonDocument &doc, const QString &err)
    {
        if (!err.isEmpty())
        {
            failProbe(err);
            return;
        }
        const QJsonArray arr = doc.isArray() ? doc.array() : doc.object().value(QStringLiteral("data")).toArray();
        const ClaudeDryRun::ChatCounts c = ClaudeDryRun::chats(m_store, arr, true);
        m_probeCreated += c.created;
        m_probeUpdated += c.updated;
        m_probeOffset += arr.size();
        if (arr.size() < kChatPage)
        {
            m_previewRows << loosePreviewRow(m_probeCreated, m_probeUpdated);
            probeNext();
            return;
        }
        setStatus(QStringLiteral("Checking chats without a project… %1 found so far.").arg(m_probeCreated + m_probeUpdated));
        probeLoosePage();
    });
}

void ClaudeImporter::finishPreview()
{
    m_summaryRows = m_previewRows;
    setSummary(m_previewRows.isEmpty() ? QString() : QStringLiteral("ready"));
    setStatus({});
    setImportingId({});
    releaseBusy();
}

void ClaudeImporter::failProbe(const QString &err)
{
    m_previewQueue.clear();
    m_previewLoose = false;
    setStatus({});
    setImportingId({});
    setError(err);
    releaseBusy();
}

void ClaudeImporter::confirmImport()
{
    if (m_busy || (m_selUuids.isEmpty() && !m_selLoose))
        return;
    QString err;
    if (!ensureSession(&err))
    {
        setError(err);
        return;
    }
    setError({});
    setSummary({});
    m_resultLines.clear();
    emit resultLinesChanged();
    m_importQueue.clear();
    for (const QString &uuid : m_selUuids)
        m_importQueue.append(uuid);
    m_importLoosePending = m_selLoose;
    holdBusy();
    setImportingId(workingImportId());
    setStatus(QStringLiteral("Importing…"));
    importNextRow();
}

void ClaudeImporter::importNextRow()
{
    if (!m_importQueue.isEmpty())
    {
        importProject(m_importQueue.takeFirst().toString());
        return;
    }
    if (m_importLoosePending)
    {
        m_importLoosePending = false;
        startLooseImport();
        return;
    }
    finishRun();
}

void ClaudeImporter::finishRun()
{
    if (m_resultLines.isEmpty())
    {
        m_resultLines << QStringLiteral("Nothing new was imported.");
        emit resultLinesChanged();
    }
    setStatus({});
    setImportingId({});
    releaseBusy();
}

void ClaudeImporter::failRun(const QString &err)
{
    m_importQueue.clear();
    m_importLoosePending = false;
    m_chatQueue.clear();
    m_importLoose = false;
    setStatus({});
    setImportingId({});
    setError(err);
    releaseBusy();
}
