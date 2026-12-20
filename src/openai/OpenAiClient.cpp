#include "openai/OpenAiClient.h"
#include "openai/ModelCaps.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QVector>

OpenAiClient::OpenAiClient(QObject *parent)
    : QObject(parent)
{
    m_idleTimer.setSingleShot(true);
    connect(&m_idleTimer, &QTimer::timeout, this, &OpenAiClient::onStreamIdle);
}

QString OpenAiClient::normalizeBaseUrl(QString url)
{
    url = url.trimmed();
    while (url.endsWith('/'))
        url.chop(1);
    if (url.endsWith(QLatin1String("/v1")))
        return url;
    return url + QStringLiteral("/v1");
}

QUrl OpenAiClient::chatCompletionsUrl(const QString &baseUrl)
{
    return QUrl(normalizeBaseUrl(baseUrl) + QStringLiteral("/chat/completions"));
}

QUrl OpenAiClient::modelsUrl(const QString &baseUrl)
{
    return QUrl(normalizeBaseUrl(baseUrl) + QStringLiteral("/models"));
}

QString OpenAiClient::defaultApiKey(const QString &key)
{
    const QString k = key.trimmed();
    return k.isEmpty() ? QStringLiteral("ollama") : k;
}

QJsonArray OpenAiClient::messagesToJson(const QVector<ChatMessage> &msgs)
{
    QJsonArray arr;
    for (const ChatMessage &m : msgs)
    {
        QJsonObject o;
        o.insert(QStringLiteral("role"), m.role);

        if (m.role == QLatin1String("tool"))
        {
            o.insert(QStringLiteral("content"), m.content);
            if (!m.toolCallId.isEmpty())
                o.insert(QStringLiteral("tool_call_id"), m.toolCallId);
            arr.append(o);
            continue;
        }

        if (!m.toolCallsJson.isEmpty())
        {
            const QJsonDocument doc = QJsonDocument::fromJson(m.toolCallsJson.toUtf8());
            if (doc.isArray())
                o.insert(QStringLiteral("tool_calls"), doc.array());
        }

        QJsonArray parts;
        if (!m.content.isEmpty() || m.attachments.isEmpty())
        {
            bool hasImage = false;
            for (const ContentPart &p : m.attachments)
            {
                if (p.type == QLatin1String("image") && !p.imageDataUrl.isEmpty())
                {
                    hasImage = true;
                    break;
                }
            }
            if (hasImage)
            {
                if (!m.content.isEmpty())
                {
                    parts.append(QJsonObject
                    {
                        {QStringLiteral("type"), QStringLiteral("text")},
                        {QStringLiteral("text"), m.content},
                    });
                }
                for (const ContentPart &p : m.attachments)
                {
                    if (p.type == QLatin1String("image") && !p.imageDataUrl.isEmpty())
                    {
                        parts.append(QJsonObject
                        {
                            {QStringLiteral("type"), QStringLiteral("image_url")},
                            {QStringLiteral("image_url"),
                             QJsonObject{{QStringLiteral("url"), p.imageDataUrl}}},
                        });
                    }
                }
                o.insert(QStringLiteral("content"), parts);
            }
            else
            {
                o.insert(QStringLiteral("content"), m.content);
            }
        }
        else
        {
            o.insert(QStringLiteral("content"), m.content);
        }
        arr.append(o);
    }
    return arr;
}

QByteArray OpenAiClient::buildChatBody(const ChatRequest &req)
{
    QJsonObject body;
    body.insert(QStringLiteral("model"), req.model);
    body.insert(QStringLiteral("messages"), messagesToJson(req.messages));
    body.insert(QStringLiteral("stream"), req.stream);
    body.insert(QStringLiteral("temperature"), req.temperature);
    if (req.topP > 0.0 && req.topP < 1.0)
        body.insert(QStringLiteral("top_p"), req.topP);
    if (req.maxTokens > 0)
        body.insert(QStringLiteral("max_tokens"), req.maxTokens);
    if (!req.tools.isEmpty())
        body.insert(QStringLiteral("tools"), req.tools);
    // Thinking models (Ollama qwen/deepseek etc.) default to thinking if this is
    // omitted. Always send an explicit value. `think` is Ollama's native flag.
    if (req.reasoningEffort.isEmpty() || req.reasoningEffort == QLatin1String("none"))
    {
        body.insert(QStringLiteral("reasoning_effort"), QStringLiteral("none"));
        body.insert(QStringLiteral("think"), false);
    }
    else
    {
        body.insert(QStringLiteral("reasoning_effort"), req.reasoningEffort);
        body.insert(QStringLiteral("think"), req.reasoningEffort);
    }
    if (req.contextSize > 0)
    {
        QJsonObject options;
        options.insert(QStringLiteral("num_ctx"), req.contextSize);
        body.insert(QStringLiteral("options"), options);
        body.insert(QStringLiteral("num_ctx"), req.contextSize);
    }
    if (req.stream)
    {
        QJsonObject streamOpts;
        streamOpts.insert(QStringLiteral("include_usage"), true);
        body.insert(QStringLiteral("stream_options"), streamOpts);
    }
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

void OpenAiClient::applyAuth(QNetworkRequest *req, const QString &apiKey, const QString &extraHeadersJson) const
{
    req->setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    req->setRawHeader("Authorization",
                      QByteArray("Bearer ") + defaultApiKey(apiKey).toUtf8());
    req->setRawHeader("Accept", "text/event-stream, application/json");
    if (!extraHeadersJson.isEmpty())
    {
        const QJsonDocument doc = QJsonDocument::fromJson(extraHeadersJson.toUtf8());
        if (doc.isObject())
        {
            const QJsonObject o = doc.object();
            for (auto it = o.begin(); it != o.end(); ++it)
                req->setRawHeader(it.key().toUtf8(), it.value().toString().toUtf8());
        }
    }
}

void OpenAiClient::listModels(const QString &baseUrl, const QString &apiKey, const QString &backendId)
{
    QNetworkRequest req(modelsUrl(baseUrl));
    applyAuth(&req, apiKey, {});
    QNetworkReply *reply = m_nam.get(req);
    connect(reply, &QNetworkReply::finished, this, [this, reply, backendId]()
    {
        reply->deleteLater();
        QString err;
        QStringList ids;
        if (reply->error() != QNetworkReply::NoError)
            err = reply->errorString();
        const QByteArray body = reply->readAll();
        const QJsonDocument doc = QJsonDocument::fromJson(body);
        if (doc.isObject())
        {
            const QJsonValue data = doc.object().value(QStringLiteral("data"));
            if (data.isArray())
            {
                for (const auto &v : data.toArray())
                {
                    const QString id = v.toObject().value(QStringLiteral("id")).toString();
                    if (!id.isEmpty())
                        ids.append(id);
                }
            }
        }
        else if (err.isEmpty() && !body.isEmpty())
        {
            err = QStringLiteral("unexpected models response");
        }
        emit modelsListed(backendId, ids, err);
    });
}

void OpenAiClient::probeModel(const QString &baseUrl, const QString &apiKey, const QString &model)
{
    if (model.trimmed().isEmpty() || baseUrl.trimmed().isEmpty())
    {
        return;
    }
    QNetworkRequest nreq(ollamaShowUrl(baseUrl));
    applyAuth(&nreq, apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    QJsonObject body;
    body.insert(QStringLiteral("model"), model);
    body.insert(QStringLiteral("name"), model);
    QNetworkReply *reply = m_nam.post(nreq, QJsonDocument(body).toJson(QJsonDocument::Compact));
    reply->setProperty("probeModel", model);
    connect(reply, &QNetworkReply::finished, this, [this, reply]()
    {
        reply->deleteLater();
        const QString modelId = reply->property("probeModel").toString();
        const QByteArray raw = reply->readAll();
        ModelCaps caps;
        if (reply->error() == QNetworkReply::NoError)
        {
            caps = capsFromOllamaShow(raw);
        }
        if (!caps.advertised)
        {
            caps = capsFromModelId(modelId);
        }
        emit modelProbed(modelId, caps.vision, caps.tools, caps.thinking, caps.audio, caps.advertised);
    });
}

void OpenAiClient::probeLoadedContext(const QString &baseUrl, const QString &apiKey, const QString &backendId,
                                      const QString &model)
{
    if (model.trimmed().isEmpty() || baseUrl.trimmed().isEmpty())
    {
        return;
    }
    QNetworkRequest nreq(ollamaPsUrl(baseUrl));
    applyAuth(&nreq, apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    nreq.setTransferTimeout(5000);
    QNetworkReply *reply = m_nam.get(nreq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, backendId, model]()
    {
        reply->deleteLater();
        const int context =
            reply->error() == QNetworkReply::NoError ? loadedContextFromOllamaPs(reply->readAll(), model) : 0;
        emit loadedContextProbed(backendId, model, context);
    });
}

void OpenAiClient::probeTemplateEfforts(const QString &baseUrl, const QString &apiKey,
                                       const QString &backendId)
{
    if (backendId.isEmpty() || baseUrl.trimmed().isEmpty())
    {
        return;
    }
    QNetworkRequest nreq(llamaPropsUrl(baseUrl));
    applyAuth(&nreq, apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    nreq.setTransferTimeout(5000);
    QNetworkReply *reply = m_nam.get(nreq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, backendId]()
    {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError)
        {
            return;
        }
        const TemplateEfforts got = templateEffortsFromLlamaProps(reply->readAll());
        if (got.model.isEmpty() || got.levels.isEmpty())
        {
            return;
        }
        emit templateEffortsProbed(backendId, got.model, got.levels);
    });
}

void OpenAiClient::detectOllama(const QString &baseUrl, const QString &apiKey, const QString &backendId)
{
    if (baseUrl.trimmed().isEmpty())
        return;
    QNetworkRequest nreq(OllamaNative::versionUrl(baseUrl));
    applyAuth(&nreq, apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    nreq.setTransferTimeout(5000);
    QNetworkReply *reply = m_nam.get(nreq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, backendId]()
    {
        reply->deleteLater();
        bool ollama = false;
        if (reply->error() == QNetworkReply::NoError)
        {
            const QJsonObject o = QJsonDocument::fromJson(reply->readAll()).object();
            ollama = o.value(QStringLiteral("version")).isString() && !o.contains(QStringLiteral("error"));
        }
        emit ollamaDetected(backendId, ollama);
    });
}

void OpenAiClient::probeSlots(const QString &backendId, const QString &baseUrl, const QString &apiKey)
{
    if (backendId.isEmpty() || baseUrl.trimmed().isEmpty())
    {
        emit slotsProbed(backendId, SlotUnknown);
        return;
    }
    QNetworkRequest nreq(llamaSlotsUrl(baseUrl));
    applyAuth(&nreq, apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    nreq.setTransferTimeout(5000);
    QNetworkReply *reply = m_nam.get(nreq);
    connect(reply, &QNetworkReply::finished, this, [this, reply, backendId]()
    {
        reply->deleteLater();
        SlotStatus status = SlotUnknown;
        if (reply->error() == QNetworkReply::NoError)
        {
            status = SlotFree;
        }
        else
        {
            // A refusal still carries its status: 503 is busy, 501 no slots.
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (code == 503)
            {
                status = SlotBusy;
            }
            else if (code == 501)
            {
                status = SlotDisabled;
            }
        }
        emit slotsProbed(backendId, status);
    });
}

void OpenAiClient::abort()
{
    abortInternal(true);
    abortComplete();
}

void OpenAiClient::abortComplete()
{
    if (!m_completeReply)
    {
        return;
    }
    m_completeReply->disconnect(this);
    m_completeReply->abort();
    m_completeReply->deleteLater();
    m_completeReply = nullptr;
}

void OpenAiClient::completeChat(const ChatRequest &req)
{
    abortComplete();
    ChatRequest oneShot = req;
    oneShot.stream = false;
    oneShot.tools = {};
    QNetworkRequest nreq(oneShot.ollamaNative ? OllamaNative::chatUrl(oneShot.baseUrl)
                                              : chatCompletionsUrl(oneShot.baseUrl));
    applyAuth(&nreq, oneShot.apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    m_completeReply = m_nam.post(nreq, oneShot.ollamaNative ? OllamaNative::buildChatBody(oneShot)
                                                            : buildChatBody(oneShot));
    connect(m_completeReply, &QNetworkReply::finished, this, &OpenAiClient::onCompleteFinished);
}

namespace
{

struct OneShotCompletion
{
    QString text;
    QString finishReason;
};

QString contentText(const QJsonValue &content)
{
    if (content.isString())
    {
        return content.toString();
    }
    if (!content.isArray())
    {
        return {};
    }
    QString joined;
    for (const auto &v : content.toArray())
    {
        const QJsonObject part = v.toObject();
        if (part.value(QStringLiteral("type")).toString() == QLatin1String("text")
            || part.contains(QStringLiteral("text")))
        {
            joined += part.value(QStringLiteral("text")).toString();
        }
    }
    return joined;
}

// OpenAI puts finish_reason on the choice. Ollama's one-shot body puts
// done_reason on the root object next to message.
OneShotCompletion extractOneShot(const QByteArray &body)
{
    OneShotCompletion out;
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject())
    {
        return out;
    }
    const QJsonObject root = doc.object();
    const QJsonArray choices = root.value(QStringLiteral("choices")).toArray();
    QJsonObject message;
    if (!choices.isEmpty())
    {
        const QJsonObject choice = choices.at(0).toObject();
        out.finishReason = choice.value(QStringLiteral("finish_reason")).toString();
        message = choice.value(QStringLiteral("message")).toObject();
        const QString legacy = choice.value(QStringLiteral("text")).toString();
        if (!legacy.isEmpty() && message.isEmpty())
        {
            out.text = legacy;
            return out;
        }
    }
    else
    {
        message = root.value(QStringLiteral("message")).toObject();
        out.finishReason = root.value(QStringLiteral("done_reason")).toString();
    }
    out.text = contentText(message.value(QStringLiteral("content")));
    return out;
}

} // namespace

void OpenAiClient::onCompleteFinished()
{
    if (!m_completeReply)
    {
        return;
    }
    QNetworkReply *reply = m_completeReply;
    m_completeReply = nullptr;
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->readAll();
    if (reply->error() == QNetworkReply::OperationCanceledError)
    {
        emit completeFailed(QStringLiteral("aborted"));
        return;
    }
    if (reply->error() != QNetworkReply::NoError)
    {
        emit completeFailed(httpErrorMessage(reply, body, status));
        return;
    }
    const OneShotCompletion got = extractOneShot(body);
    // A missing reason is a finished reply. "length" is reported as-is so the
    // caller can tell a summary that was cut off from one that finished.
    const QString reason = got.finishReason.trimmed().isEmpty() ? QStringLiteral("stop")
                                                                : got.finishReason.trimmed();
    emit completed(got.text, reason);
}

void OpenAiClient::abortInternal(bool notify)
{
    m_idleTimer.stop();
    if (!m_reply)
        return;
    m_aborted = true;
    m_reply->disconnect(this);
    m_reply->abort();
    m_reply->deleteLater();
    m_reply = nullptr;
    if (notify)
        emit finished(QStringLiteral("aborted"));
}

void OpenAiClient::clearReply()
{
    m_idleTimer.stop();
    if (!m_reply)
        return;
    m_reply->disconnect(this);
    m_reply->deleteLater();
    m_reply = nullptr;
}

static QString errorFromJson(const QByteArray &body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject())
        return {};
    const QJsonValue e = doc.object().value(QStringLiteral("error"));
    if (e.isObject())
        return e.toObject().value(QStringLiteral("message")).toString();
    if (e.isString())
        return e.toString();
    return {};
}

QString OpenAiClient::httpErrorMessage(QNetworkReply *reply, const QByteArray &body, int status)
{
    QString api = errorFromJson(body);
    if (api.isEmpty() && reply)
        api = reply->errorString();
    if (status)
        api += QStringLiteral(" (HTTP %1)").arg(status);
    return api;
}

void OpenAiClient::armIdleTimer()
{
    // Only after the first parsed token. SSE keep-alives do not count.
    m_idleTimer.start(60000);
}

void OpenAiClient::dispatchEvents(const QVector<SseParser::Event> &events)
{
    if (events.isEmpty())
    {
        return;
    }
    m_gotEvent = true;
    armIdleTimer();
    for (const SseParser::Event &ev : events)
    {
        if (!ev.error.isEmpty())
        {
            if (!m_failed)
            {
                m_failed = true;
                emit failed(ev.error);
            }
            return;
        }
        if (!ev.contentDelta.isEmpty())
        {
            emit chunk(ev.contentDelta);
        }
        if (!ev.reasoningDelta.isEmpty())
        {
            emit reasoning(ev.reasoningDelta);
        }
        for (const auto &tc : ev.toolCalls)
        {
            emit toolCallDelta(tc.index, tc.id, tc.name, tc.argumentsDelta);
        }
        if (!ev.finishReason.isEmpty())
        {
            m_finishReason = ev.finishReason;
        }
        if (ev.hasUsage)
        {
            emit usage(ev.promptTokens, ev.completionTokens, ev.totalTokens);
        }
        if (ev.done)
        {
            m_gotDone = true;
        }
    }
}

void OpenAiClient::finishStream(const QString &reason)
{
    clearReply();
    if (m_failed)
    {
        return;
    }
    emit finished(reason);
}

void OpenAiClient::streamChat(const ChatRequest &req)
{
    abortInternal(false);
    m_parser.reset();
    m_ndjson.reset();
    m_native = req.ollamaNative;
    m_gotDone = false;
    m_aborted = false;
    m_failed = false;
    m_gotEvent = false;
    m_finishReason.clear();

    QNetworkRequest nreq(m_native ? OllamaNative::chatUrl(req.baseUrl) : chatCompletionsUrl(req.baseUrl));
    applyAuth(&nreq, req.apiKey, {});
    nreq.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);

    m_reply = m_nam.post(nreq, m_native ? OllamaNative::buildChatBody(req) : buildChatBody(req));
    connect(m_reply, &QNetworkReply::readyRead, this, &OpenAiClient::onStreamReadyRead);
    connect(m_reply, &QNetworkReply::finished, this, &OpenAiClient::onStreamFinished);
}

void OpenAiClient::onStreamReadyRead()
{
    if (!m_reply || m_aborted)
    {
        return;
    }
    const QByteArray data = m_reply->readAll();
    dispatchEvents(m_native ? m_ndjson.feed(data) : m_parser.feed(data));
}

void OpenAiClient::onStreamIdle()
{
    if (!m_reply || m_aborted || m_failed || !m_gotEvent)
    {
        return;
    }
    dispatchEvents(m_native ? m_ndjson.flush() : m_parser.flush());
    if (m_failed)
    {
        clearReply();
        return;
    }
    const QString reason = m_finishReason.isEmpty() ? QStringLiteral("stop") : m_finishReason;
    abortInternal(false);
    emit finished(reason);
}

void OpenAiClient::onStreamFinished()
{
    if (!m_reply || m_aborted)
    {
        return;
    }
    const QByteArray rest = m_reply->readAll();
    if (!rest.isEmpty())
    {
        dispatchEvents(m_native ? m_ndjson.feed(rest + '\n') : m_parser.feed(rest + '\n'));
    }
    else
    {
        dispatchEvents(m_native ? m_ndjson.flush() : m_parser.flush());
    }

    QNetworkReply::NetworkError nerr = m_reply->error();
    const int status = m_reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray errBody = rest;
    const QString httpErr = httpErrorMessage(m_reply, errBody, status);

    if (m_failed)
    {
        clearReply();
        return;
    }
    if (nerr == QNetworkReply::OperationCanceledError)
    {
        finishStream(QStringLiteral("aborted"));
        return;
    }
    // A stall/timeout after we already have tokens is a truncated reply, not a
    // hard failure — keep the partial assistant message.
    if (nerr != QNetworkReply::NoError && !m_gotDone && !m_gotEvent)
    {
        m_failed = true;
        clearReply();
        emit failed(httpErr);
        return;
    }
    finishStream(m_finishReason.isEmpty() ? QStringLiteral("stop") : m_finishReason);
}
