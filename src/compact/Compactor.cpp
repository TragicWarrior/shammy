#include "compact/Compactor.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <QtGlobal>

namespace
{

constexpr int kBodyClip = 4000;
constexpr int kReasoningClip = 800;
constexpr int kToolResultClip = 2000;
constexpr int kPriorSummaryClip = 8000;

QString clip(const QString &s, int maxChars)
{
    if (maxChars < 1 || s.size() <= maxChars)
    {
        return s;
    }
    const int head = maxChars * 2 / 3;
    const int tail = maxChars - head - 5;
    return s.left(head) + QStringLiteral("\n...\n") + s.right(qMax(0, tail));
}

QStringList toolNames(const QString &toolCallsJson)
{
    QStringList names;
    const QJsonDocument doc = QJsonDocument::fromJson(toolCallsJson.toUtf8());
    if (!doc.isArray())
    {
        return names;
    }
    for (const QJsonValue &v : doc.array())
    {
        const QJsonObject o = v.toObject();
        const QJsonObject fn = o.value(QStringLiteral("function")).toObject();
        QString name = fn.value(QStringLiteral("name")).toString();
        if (name.isEmpty())
        {
            name = o.value(QStringLiteral("name")).toString();
        }
        if (!name.isEmpty())
        {
            names.append(name);
        }
    }
    return names;
}

QString attachmentName(const ContentPart &p)
{
    if (!p.title.trimmed().isEmpty())
    {
        return p.title.trimmed();
    }
    if (!p.identifier.trimmed().isEmpty())
    {
        return p.identifier.trimmed();
    }
    return p.mime.trimmed();
}

// One turn. Tool results are a name plus a clipped result. Image bytes are
// left out; only the attachment's name is kept.
QString formatTurn(const ChatMessage &m)
{
    QStringList lines;
    if (m.role == QLatin1String("tool"))
    {
        QString name;
        QString result = m.content;
        const int end = result.startsWith(QLatin1Char('[')) ? result.indexOf(QLatin1Char(']')) : -1;
        const int nl = result.indexOf(QLatin1Char('\n'));
        if (end > 1 && nl == end + 1)
        {
            name = result.mid(1, end - 1);
            result = result.mid(nl + 1);
        }
        QString line = QStringLiteral("[tool] ");
        if (!name.isEmpty())
        {
            line += name + QStringLiteral(": ");
        }
        line += clip(result, kToolResultClip);
        lines.append(line);
    }
    else
    {
        if (!m.content.trimmed().isEmpty())
        {
            lines.append(clip(m.content, kBodyClip));
        }
        const QStringList names = toolNames(m.toolCallsJson);
        if (!names.isEmpty())
        {
            lines.append(QStringLiteral("[tool] ") + names.join(QStringLiteral(", ")));
        }
    }
    if (!m.reasoning.trimmed().isEmpty())
    {
        lines.append(QStringLiteral("[reasoning] ") + clip(m.reasoning, kReasoningClip));
    }
    for (const ContentPart &p : m.attachments)
    {
        const QString name = attachmentName(p);
        if (!name.isEmpty())
        {
            lines.append(QStringLiteral("[attachment] ") + name);
        }
    }
    if (lines.isEmpty())
    {
        return {};
    }
    return m.role + QStringLiteral(":\n") + lines.join(QLatin1Char('\n')) + QStringLiteral("\n\n");
}

} // namespace

int Compact::clampThreshold(int percent)
{
    return qBound(kMinThresholdPct, percent, kMaxThresholdPct);
}

Compact::Command Compact::parseCommand(const QString &text)
{
    const QString t = text.trimmed();
    Command cmd;
    if (t.startsWith(QLatin1String("//")))
    {
        cmd.passthrough = true;
        cmd.args = t.mid(1);
        return cmd;
    }
    if (!t.startsWith(QLatin1Char('/')) || t.size() < 2)
    {
        return cmd;
    }
    const int sp = t.indexOf(QLatin1Char(' '));
    if (sp < 0)
    {
        cmd.name = t.mid(1).toLower();
    }
    else
    {
        cmd.name = t.mid(1, sp - 1).toLower();
        cmd.args = t.mid(sp + 1).trimmed();
    }
    if (cmd.name.isEmpty())
    {
        Command empty;
        return empty;
    }
    return cmd;
}

QVector<Compact::SlashCommand> Compact::slashCommands()
{
    return {
        {QStringLiteral("compact"), QStringLiteral("[notes]"),
         QStringLiteral("Summarize older turns to free context")},
        {QStringLiteral("help"), {}, QStringLiteral("List slash commands")},
        {QStringLiteral("new"), {}, QStringLiteral("Start a new chat")},
        {QStringLiteral("quit"), {}, QStringLiteral("Quit Shammy")},
    };
}

QVector<Compact::SlashCommand> Compact::matchingSlash(const QString &text)
{
    if (text.startsWith(QLatin1String("//")) || !text.startsWith(QLatin1Char('/')))
        return {};
    const int sp = text.indexOf(QLatin1Char(' '));
    if (sp >= 0)
        return {};
    const QString q = text.mid(1).toLower();
    QVector<SlashCommand> out;
    const auto all = slashCommands();
    for (const SlashCommand &c : all)
    {
        if (c.name.startsWith(q))
            out.append(c);
    }
    return out;
}

QString Compact::helpText()
{
    QStringList parts;
    const auto all = slashCommands();
    for (const SlashCommand &c : all)
    {
        QString s = QLatin1Char('/') + c.name;
        if (!c.args.isEmpty())
            s += QLatin1Char(' ') + c.args;
        parts.append(s);
    }
    return QStringLiteral("Commands: %1   (prefix // to send a slash as chat)")
        .arg(parts.join(QStringLiteral(" · ")));
}

QString Compact::unknownCommandText(const QString &name)
{
    return QStringLiteral("Unknown command /%1. Try /help.").arg(name);
}

bool Compact::isCompactMessage(const ChatMessage &m)
{
    return m.role == QLatin1String("system");
}

Compact::Plan Compact::plan(const QVector<ChatMessage> &msgs, int keepUserTurns)
{
    Plan p;
    if (keepUserTurns < 1)
    {
        keepUserTurns = 1;
    }
    int users = 0;
    int tailStart = -1;
    for (int i = msgs.size() - 1; i >= 0; --i)
    {
        if (msgs.at(i).role == QLatin1String("user"))
        {
            ++users;
            if (users == keepUserTurns)
            {
                tailStart = i;
                break;
            }
        }
    }
    if (tailStart <= 0)
    {
        return p;
    }
    for (int i = 0; i < tailStart; ++i)
    {
        p.summarized.append(msgs.at(i));
    }
    for (int i = tailStart; i < msgs.size(); ++i)
    {
        p.tail.append(msgs.at(i));
    }
    bool hasSubstance = false;
    for (const ChatMessage &m : p.summarized)
    {
        if (m.role == QLatin1String("user") || m.role == QLatin1String("assistant")
            || isCompactMessage(m))
        {
            if (!m.content.trimmed().isEmpty())
            {
                hasSubstance = true;
                break;
            }
        }
    }
    if (!hasSubstance)
    {
        p.summarized.clear();
        p.tail.clear();
    }
    return p;
}

QString Compact::transcript(const QVector<ChatMessage> &msgs, int maxChars)
{
    if (maxChars < 1)
    {
        maxChars = kTranscriptMaxChars;
    }
    QStringList priors;
    QVector<ChatMessage> turns;
    for (const ChatMessage &m : msgs)
    {
        if (isCompactMessage(m))
        {
            if (!m.content.trimmed().isEmpty())
            {
                priors.append(clip(m.content.trimmed(), kPriorSummaryClip));
            }
        }
        else
        {
            turns.append(m);
        }
    }

    // Newest blocks first, until the budget is gone. What does not fit is the
    // older end of the span, which is the part a second compact already covered.
    QStringList blocks;
    int used = 0;
    bool droppedOlder = false;
    for (int i = turns.size() - 1; i >= 0; --i)
    {
        const QString block = formatTurn(turns.at(i));
        if (block.isEmpty())
        {
            continue;
        }
        if (used + block.size() > maxChars)
        {
            if (used == 0)
            {
                QString cut = block.left(maxChars);
                cut += QStringLiteral("\n...");
                blocks.prepend(cut);
                used = cut.size();
            }
            droppedOlder = true;
            break;
        }
        blocks.prepend(block);
        used += block.size();
    }

    QString out;
    if (!priors.isEmpty())
    {
        out += QStringLiteral("Previous summary:\n");
        out += priors.join(QStringLiteral("\n\n"));
        out += QStringLiteral("\n\n");
    }
    if (droppedOlder)
    {
        out += QStringLiteral("...\n\n");
    }
    for (const QString &block : blocks)
    {
        out += block;
    }
    return out;
}

QVector<ChatMessage> Compact::summaryRequest(const QString &transcriptText, const QString &extra)
{
    ChatMessage sys;
    sys.role = QStringLiteral("system");
    sys.content = QStringLiteral(
        "You compact a chat transcript. Write a structured summary that preserves "
        "the user's goals, decisions, file paths, identifiers, constraints, "
        "unresolved tasks, and key facts. Do not continue the conversation, "
        "ask questions, or invent details. Output only the summary.");
    ChatMessage user;
    user.role = QStringLiteral("user");
    user.content = QStringLiteral("Summarize this earlier conversation:\n\n") + transcriptText;
    if (!extra.trimmed().isEmpty())
    {
        user.content += QStringLiteral("\n\nExtra instructions from the user:\n") + extra.trimmed();
    }
    return {sys, user};
}

QString Compact::storedSummaryBody(const QString &modelSummary)
{
    QString s = modelSummary.trimmed();
    if (s.isEmpty())
    {
        s = QStringLiteral("(empty summary)");
    }
    return s;
}
