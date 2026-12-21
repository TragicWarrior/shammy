#include "openai/ModelCaps.h"

#include "openai/OpenAiClient.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

static bool hasToken(const QString &n, const QString &tok)
{
    return n.contains(tok);
}

ModelCaps capsFromModelId(const QString &id)
{
    ModelCaps c;
    const QString n = id.trimmed().toLower();
    if (n.isEmpty())
    {
        return c;
    }

    c.vision = hasToken(n, QStringLiteral("llava")) || hasToken(n, QStringLiteral("bakllava"))
        || hasToken(n, QStringLiteral("moondream")) || hasToken(n, QStringLiteral("vision"))
        || hasToken(n, QStringLiteral("minicpm-v")) || hasToken(n, QStringLiteral("qwen2-vl"))
        || hasToken(n, QStringLiteral("qwen2.5-vl")) || hasToken(n, QStringLiteral("qwen2.5vl"))
        || hasToken(n, QStringLiteral("pixtral")) || n.contains(QStringLiteral("-vl"))
        || n.contains(QStringLiteral("vl-")) || n.contains(QStringLiteral(":vl"));

    c.audio = hasToken(n, QStringLiteral("whisper")) || hasToken(n, QStringLiteral("qwen2-audio"))
        || hasToken(n, QStringLiteral("qwen-audio")) || hasToken(n, QStringLiteral("-audio"));

    c.thinking = hasToken(n, QStringLiteral("deepseek-r1")) || hasToken(n, QStringLiteral("qwq"))
        || hasToken(n, QStringLiteral("thinking")) || hasToken(n, QStringLiteral("reasoner"))
        || hasToken(n, QStringLiteral("reasoning")) || n.contains(QStringLiteral("r1-"))
        || n.contains(QStringLiteral("-r1")) || hasToken(n, QStringLiteral("cogito"));

    c.tools = hasToken(n, QStringLiteral("llama3.1")) || hasToken(n, QStringLiteral("llama3.2"))
        || hasToken(n, QStringLiteral("llama3.3")) || hasToken(n, QStringLiteral("llama4"))
        || hasToken(n, QStringLiteral("qwen2.5")) || hasToken(n, QStringLiteral("qwen3"))
        || hasToken(n, QStringLiteral("mistral")) || hasToken(n, QStringLiteral("mixtral"))
        || hasToken(n, QStringLiteral("command-r")) || hasToken(n, QStringLiteral("firefunction"))
        || hasToken(n, QStringLiteral("hermes")) || hasToken(n, QStringLiteral("gpt-oss"))
        || hasToken(n, QStringLiteral("kimi"));

    c.advertised = false;
    return c;
}

ModelCaps capsFromOllamaShow(const QByteArray &json)
{
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject())
    {
        return {};
    }
    const QJsonObject root = doc.object();
    if (root.contains(QStringLiteral("error")))
    {
        return {};
    }

    ModelCaps c;
    if (root.contains(QStringLiteral("capabilities")))
    {
        c.advertised = true;
        const QJsonArray arr = root.value(QStringLiteral("capabilities")).toArray();
        for (const auto &v : arr)
        {
            const QString s = v.toString().trimmed().toLower();
            if (s == QLatin1String("vision"))
            {
                c.vision = true;
            }
            else if (s == QLatin1String("tools") || s == QLatin1String("tool"))
            {
                c.tools = true;
            }
            else if (s == QLatin1String("thinking") || s == QLatin1String("think"))
            {
                c.thinking = true;
            }
            else if (s == QLatin1String("audio"))
            {
                c.audio = true;
            }
        }
    }

    if (!root.value(QStringLiteral("projector_info")).toObject().isEmpty()
        || root.contains(QStringLiteral("projector")))
    {
        c.vision = true;
        c.advertised = true;
    }

    return c;
}

QUrl ollamaShowUrl(const QString &baseUrl)
{
    QString u = OpenAiClient::normalizeBaseUrl(baseUrl);
    if (u.endsWith(QLatin1String("/v1")))
    {
        u.chop(3);
    }
    return QUrl(u + QStringLiteral("/api/show"));
}

QUrl ollamaPsUrl(const QString &baseUrl)
{
    QString u = OpenAiClient::normalizeBaseUrl(baseUrl);
    if (u.endsWith(QLatin1String("/v1")))
    {
        u.chop(3);
    }
    return QUrl(u + QStringLiteral("/api/ps"));
}

QUrl llamaPropsUrl(const QString &baseUrl)
{
    QString u = OpenAiClient::normalizeBaseUrl(baseUrl);
    if (u.endsWith(QLatin1String("/v1")))
    {
        u.chop(3);
    }
    return QUrl(u + QStringLiteral("/props"));
}

QUrl llamaSlotsUrl(const QString &baseUrl)
{
    QString u = OpenAiClient::normalizeBaseUrl(baseUrl);
    if (u.endsWith(QLatin1String("/v1")))
    {
        u.chop(3);
    }
    return QUrl(u + QStringLiteral("/slots?fail_on_no_slot=1"));
}

TemplateEfforts templateEffortsFromLlamaProps(const QByteArray &json)
{
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonObject caps = root.value(QStringLiteral("chat_template_caps")).toObject();
    const QJsonArray levels = caps.value(QStringLiteral("reasoning_effort_levels")).toArray();
    if (levels.isEmpty())
    {
        return {};
    }
    static const QStringList known{QStringLiteral("low"), QStringLiteral("medium"),
                                   QStringLiteral("high"), QStringLiteral("xhigh")};
    TemplateEfforts out;
    out.model = root.value(QStringLiteral("model_alias")).toString().trimmed();
    QStringList words;
    words.reserve(levels.size());
    for (const QJsonValue &v : levels)
    {
        words.append(v.toString().trimmed().toLower());
    }
    for (const QString &level : known)
    {
        if (words.contains(level))
        {
            out.levels.append(level);
        }
    }
    if (out.model.isEmpty() || out.levels.isEmpty())
    {
        return {};
    }
    return out;
}

int loadedContextFromOllamaPs(const QByteArray &json, const QString &model)
{
    // "qwen3" and "qwen3:latest" are the same model to Ollama.
    auto canonical = [](QString id)
    {
        id = id.trimmed().toLower();
        if (!id.isEmpty() && !id.section(QLatin1Char('/'), -1).contains(QLatin1Char(':')))
        {
            id += QStringLiteral(":latest");
        }
        return id;
    };
    const QString want = canonical(model);
    if (want.isEmpty())
    {
        return 0;
    }
    const QJsonArray models = QJsonDocument::fromJson(json).object().value(QStringLiteral("models")).toArray();
    for (const auto &v : models)
    {
        const QJsonObject m = v.toObject();
        if (canonical(m.value(QStringLiteral("name")).toString()) != want
            && canonical(m.value(QStringLiteral("model")).toString()) != want)
        {
            continue;
        }
        const int n = m.value(QStringLiteral("context_length")).toInt();
        return n > 0 ? n : 0;
    }
    return 0;
}

EffortRejection effortRejectionFromError(const QString &error)
{
    static const QRegularExpression re(
        QStringLiteral("reasoning_effort\\s+\"([^\"]+)\"\\s+is not supported\\b")
        + QStringLiteral(".*\\bsupported levels\\s*:?\\s*")
        + QStringLiteral("([^(\\n]+)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(error);
    if (!m.hasMatch())
    {
        return {};
    }
    static const QStringList known{QStringLiteral("low"), QStringLiteral("medium"),
                                   QStringLiteral("high"), QStringLiteral("xhigh")};
    const QRegularExpression word(QStringLiteral("[^a-z]+"));
    const QStringList words = m.captured(2).toLower().split(word, Qt::SkipEmptyParts);
    EffortRejection out;
    out.rejected = m.captured(1).trimmed().toLower();
    for (const QString &level : known)
    {
        if (words.contains(level))
        {
            out.supported.append(level);
        }
    }
    if (out.supported.isEmpty())
    {
        return {};
    }
    return out;
}

QString explainServerError(const QString &error, const QString &backendName, const QString &model)
{
    const EffortRejection effort = effortRejectionFromError(error);
    if (!effort.supported.isEmpty())
    {
        const QString server = backendName.trimmed().isEmpty() ? QStringLiteral("The server")
                                                               : backendName.trimmed();
        const QString name = model.trimmed().isEmpty() ? QStringLiteral("this model")
                                                       : model.trimmed();
        const QString rejected = effort.rejected.isEmpty() ? QStringLiteral("that level")
                                                           : effort.rejected;
        const QString levels = effort.supported.join(QStringLiteral(", "));
        return QStringLiteral("%1 does not accept \"%2\" for %3. It accepts %4. "
                              "The next message will not send \"%2\".\n(%1 said: %5)")
            .arg(server, rejected, name, levels, error.trimmed());
    }
    static const QRegularExpression re(QStringLiteral("does not support (tools|thinking)\\b"),
                                       QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(error);
    if (!m.hasMatch())
    {
        return error;
    }
    const QString server = backendName.trimmed().isEmpty() ? QStringLiteral("The server") : backendName.trimmed();
    const QString name = model.trimmed().isEmpty() ? QStringLiteral("this model") : model.trimmed();
    QString why;
    if (m.captured(1).toLower() == QLatin1String("tools"))
    {
        why = QStringLiteral(
                  "%1 turned the request down because the chat template it uses for %2 has no tool support, so "
                  "it will not pass tools to it, even if the model itself can call them. Tools is on for this "
                  "model in Settings → Models: switch it off to chat without tools, or serve the model with a "
                  "template that has them (llama.cpp with --jinja uses the one inside the GGUF).")
                  .arg(server, name);
    }
    else
    {
        why = QStringLiteral(
                  "%1 turned the request down because it does not support thinking for %2. Set thinking to Off "
                  "for this message, or switch Thinking off for this model in Settings → Models.")
                  .arg(server, name);
    }
    return why + QStringLiteral("\n(%1 said: %2)").arg(server, error.trimmed());
}
