#include "FakeTools.h"
#include "Util.h"
#include "artifacts/PdfExtract.h"
#include "controllers/ChatController.h"
#include "imagegen/ImageGen.h"
#include "controllers/McpController.h"
#include "controllers/ProjectController.h"
#include "controllers/SettingsController.h"
#include "mcp/McpHost.h"
#include "openai/OpenAiClient.h"
#include "persist/Store.h"

#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrl>
#include <QTemporaryDir>
#include <QtTest>

#ifdef Q_OS_UNIX
#include <signal.h>
#endif
#include <functional>
#include <memory>

// End-to-end checks of ChatController against a fake OpenAI-compatible server:
// regenerate/edit (private and saved chats), compaction, and tool results that
// arrive after their generation has ended.

namespace
{

class FakeOpenAi : public QObject
{
public:
    enum Kind
    {
        Text,
        ToolCall,
        Hold,
        Fail,    // HTTP 500 before any token
        Partial, // some text (or reasoning, if `tool` is "reasoning"), then silence
    };
    struct Reply
    {
        Kind kind = Text;
        QString text;
        QString tool;
        QString args = QStringLiteral("{}");
        // When either is set, the stream's last event carries a usage object.
        int usagePrompt = 0;
        int usageCompletion = 0;
        // Empty means "stop" on a one-shot reply.
        QString finishReason;
    };
    using Handler = std::function<Reply(int index, const QJsonObject &body)>;
    // What GET /models lists.
    QStringList modelIds{QStringLiteral("test-model")};
    // What Ollama's /api/ps says is loaded; empty for a server without one (404).
    QByteArray psReply;
    int psRequests = 0;
    // What GET /slots?fail_on_no_slot=1 answers: 200 a slot is free, 503 all
    // busy, 501 no slot support, anything else an odd server.
    int slotStatus = 200;
    int slotRequests = 0;

    static Reply text(const QString &t) { return {Text, t, {}, {}}; }
    static Reply toolCall(const QString &name, const QString &args = QStringLiteral("{}"))
    {
        return {ToolCall, {}, name, args};
    }
    static Reply hold() { return {Hold, {}, {}, {}}; }
    static Reply fail() { return {Fail, {}, {}, {}}; }
    static Reply partial(const QString &t) { return {Partial, t, {}, {}}; }
    static Reply partialReasoning(const QString &t) { return {Partial, t, QStringLiteral("reasoning"), {}}; }

    explicit FakeOpenAi(Handler h)
        : m_handler(std::move(h))
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]() { accept(); });
    }

    bool listen() { return m_server.listen(QHostAddress::LocalHost, 0); }
    QString baseUrl() const
    {
        return QStringLiteral("http://127.0.0.1:%1/v1").arg(m_server.serverPort());
    }

    // Bodies of every chat/completions request, in arrival order.
    QList<QJsonObject> requests;
    // Answer as Ollama: /api/version, and chats on /api/chat in its own stream format.
    bool ollama = false;
    QStringList paths; // the path of each chat request, in order

    void releaseHeld(const QString &t)
    {
        const auto held = m_held;
        m_held.clear();
        for (const Held &h : held)
        {
            if (h.sock)
                respond(h.sock, h.stream, text(t));
        }
    }

private:
    struct Held
    {
        QPointer<QTcpSocket> sock;
        bool stream = true;
    };

    void accept()
    {
        while (QTcpSocket *s = m_server.nextPendingConnection())
        {
            s->setParent(this);
            connect(s, &QTcpSocket::readyRead, this, [this, s]() { onData(s); });
            connect(s, &QTcpSocket::disconnected, this, [this, s]()
            {
                m_buf.remove(s);
                for (int i = m_held.size() - 1; i >= 0; --i)
                {
                    if (m_held.at(i).sock == s)
                        m_held.removeAt(i);
                }
                s->deleteLater();
            });
        }
    }

    void onData(QTcpSocket *s)
    {
        QByteArray &buf = m_buf[s];
        buf += s->readAll();
        const int headEnd = buf.indexOf("\r\n\r\n");
        if (headEnd < 0)
            return;
        const QByteArray head = buf.left(headEnd);
        int len = 0;
        const auto m = QRegularExpression(QStringLiteral("content-length:\\s*(\\d+)"),
                                          QRegularExpression::CaseInsensitiveOption)
                           .match(QString::fromLatin1(head));
        if (m.hasMatch())
            len = m.captured(1).toInt();
        if (buf.size() < headEnd + 4 + len)
            return;
        const QByteArray body = buf.mid(headEnd + 4, len);
        const QByteArray requestLine = head.left(head.indexOf("\r\n"));
        buf.clear();
        handle(s, requestLine, body);
    }

    void handle(QTcpSocket *s, const QByteArray &requestLine, const QByteArray &body)
    {
        if (requestLine.startsWith("GET") && requestLine.contains("/models"))
        {
            QJsonArray data;
            for (const QString &id : modelIds)
                data.append(QJsonObject{{QStringLiteral("id"), id}});
            send(s, QStringLiteral("application/json"),
                 QJsonDocument(QJsonObject{{QStringLiteral("object"), QStringLiteral("list")}, {QStringLiteral("data"), data}})
                     .toJson(QJsonDocument::Compact));
            return;
        }
        if (ollama && requestLine.startsWith("GET") && requestLine.contains("/api/version"))
        {
            send(s, QStringLiteral("application/json"), "{\"version\":\"0.40.4\"}");
            return;
        }
        if (ollama && requestLine.startsWith("POST") && requestLine.contains("/api/chat"))
        {
            const QJsonObject o = QJsonDocument::fromJson(body).object();
            const int index = requests.size();
            requests.append(o);
            paths << QStringLiteral("/api/chat");
            respondNative(s, o.value(QStringLiteral("stream")).toBool(true), m_handler(index, o));
            return;
        }
        if (requestLine.startsWith("GET") && requestLine.contains("/api/ps") && !psReply.isEmpty())
        {
            ++psRequests;
            send(s, QStringLiteral("application/json"), psReply);
            return;
        }
        if (requestLine.startsWith("GET") && requestLine.contains("/slots"))
        {
            ++slotRequests;
            const QByteArray statusLine = slotStatus == 200   ? QByteArray("HTTP/1.1 200 OK")
                                          : slotStatus == 503 ? QByteArray("HTTP/1.1 503 Service Unavailable")
                                          : slotStatus == 501 ? QByteArray("HTTP/1.1 501 Not Implemented")
                                                              : QByteArray("HTTP/1.1 404 Not Found");
            s->write(statusLine + "\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}");
            s->flush();
            s->disconnectFromHost();
            return;
        }
        if (!requestLine.contains("/chat/completions"))
        {
            s->write("HTTP/1.1 404 Not Found\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}");
            s->disconnectFromHost();
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(body).object();
        const int index = requests.size();
        requests.append(o);
        paths << QStringLiteral("/v1/chat/completions");
        const Reply r = m_handler(index, o);
        const bool stream = o.value(QStringLiteral("stream")).toBool(true);
        if (r.kind == Hold)
        {
            m_held.append({s, stream});
            return;
        }
        if (r.kind == Fail)
        {
            // r.text, when set, is the message of a 400 as Ollama words its refusals.
            const QString message = r.text.isEmpty() ? QStringLiteral("model exploded") : r.text;
            const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("error"), QJsonObject{{QStringLiteral("message"), message}}}})
                                        .toJson(QJsonDocument::Compact);
            const QByteArray statusLine = r.text.isEmpty() ? "HTTP/1.1 500 Internal Server Error" : "HTTP/1.1 400 Bad Request";
            s->write(statusLine + "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                     + QByteArray::number(body.size()) + "\r\n\r\n" + body);
            s->flush();
            s->disconnectFromHost();
            return;
        }
        if (r.kind == Partial)
        {
            const QString field = r.tool == QLatin1String("reasoning") ? QStringLiteral("reasoning_content") : QStringLiteral("content");
            s->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                     + sse({{QStringLiteral("choices"),
                             QJsonArray{QJsonObject{{QStringLiteral("delta"), QJsonObject{{field, r.text}}}}}}}));
            s->flush();
            m_held.append({s, stream});
            return;
        }
        respond(s, stream, r);
    }

    static QByteArray sse(const QJsonObject &o)
    {
        return "data: " + QJsonDocument(o).toJson(QJsonDocument::Compact) + "\n\n";
    }

    void respond(QTcpSocket *s, bool stream, const Reply &r)
    {
        if (!stream)
        {
            const QJsonObject msg{{QStringLiteral("role"), QStringLiteral("assistant")},
                                  {QStringLiteral("content"), r.text}};
            const QString reason = r.finishReason.isEmpty() ? QStringLiteral("stop") : r.finishReason;
            const QJsonObject o{
                {QStringLiteral("choices"),
                 QJsonArray{QJsonObject{{QStringLiteral("message"), msg},
                                        {QStringLiteral("finish_reason"), reason}}}}};
            send(s, QStringLiteral("application/json"), QJsonDocument(o).toJson(QJsonDocument::Compact));
            return;
        }
        QByteArray out;
        QString finish = QStringLiteral("stop");
        if (r.kind == ToolCall)
        {
            const QJsonObject fn{{QStringLiteral("name"), r.tool}, {QStringLiteral("arguments"), r.args}};
            const QJsonObject tc{{QStringLiteral("index"), 0},
                                 {QStringLiteral("id"), QStringLiteral("call_1")},
                                 {QStringLiteral("type"), QStringLiteral("function")},
                                 {QStringLiteral("function"), fn}};
            out += sse({{QStringLiteral("choices"),
                         QJsonArray{QJsonObject{{QStringLiteral("delta"),
                                                 QJsonObject{{QStringLiteral("tool_calls"), QJsonArray{tc}}}}}}}});
            finish = QStringLiteral("tool_calls");
        }
        else
        {
            out += sse({{QStringLiteral("choices"),
                         QJsonArray{QJsonObject{{QStringLiteral("delta"),
                                                 QJsonObject{{QStringLiteral("content"), r.text}}}}}}});
        }
        QJsonObject tail{{QStringLiteral("choices"),
                          QJsonArray{QJsonObject{{QStringLiteral("delta"), QJsonObject{}},
                                                 {QStringLiteral("finish_reason"), finish}}}}};
        if (r.usagePrompt > 0 || r.usageCompletion > 0)
        {
            tail.insert(QStringLiteral("usage"),
                        QJsonObject{{QStringLiteral("prompt_tokens"), r.usagePrompt},
                                    {QStringLiteral("completion_tokens"), r.usageCompletion},
                                    {QStringLiteral("total_tokens"), r.usagePrompt + r.usageCompletion}});
        }
        out += sse(tail);
        out += "data: [DONE]\n\n";
        send(s, QStringLiteral("text/event-stream"), out, false);
    }

    // Ollama's own stream: one JSON object per line, tool calls whole, counts at the end.
    void respondNative(QTcpSocket *s, bool stream, const Reply &r)
    {
        if (r.kind == Fail)
        {
            const QByteArray body = QJsonDocument(QJsonObject{{QStringLiteral("error"),
                                                               r.text.isEmpty() ? QStringLiteral("model exploded") : r.text}})
                                        .toJson(QJsonDocument::Compact);
            s->write("HTTP/1.1 400 Bad Request\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: "
                     + QByteArray::number(body.size()) + "\r\n\r\n" + body);
            s->flush();
            s->disconnectFromHost();
            return;
        }
        QJsonObject msg{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), QString()}};
        if (r.kind == ToolCall)
        {
            const QJsonObject fn{{QStringLiteral("index"), 0},
                                 {QStringLiteral("name"), r.tool},
                                 {QStringLiteral("arguments"), QJsonDocument::fromJson(r.args.toUtf8()).object()}};
            msg.insert(QStringLiteral("tool_calls"),
                       QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("call_n1")}, {QStringLiteral("function"), fn}}});
        }
        const QJsonObject last{{QStringLiteral("message"), QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                                         {QStringLiteral("content"), QString()}}},
                               {QStringLiteral("done"), true},
                               {QStringLiteral("done_reason"), QStringLiteral("stop")},
                               {QStringLiteral("prompt_eval_count"), 120},
                               {QStringLiteral("eval_count"), 7}};
        if (!stream)
        {
            QJsonObject whole = last;
            const QString reason = r.finishReason.isEmpty() ? QStringLiteral("stop") : r.finishReason;
            whole.insert(QStringLiteral("done_reason"), reason);
            whole.insert(QStringLiteral("message"), QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")},
                                                                {QStringLiteral("content"), r.text}});
            send(s, QStringLiteral("application/json"), QJsonDocument(whole).toJson(QJsonDocument::Compact));
            return;
        }
        QByteArray out;
        if (r.kind == ToolCall)
        {
            out += QJsonDocument(QJsonObject{{QStringLiteral("message"), msg}, {QStringLiteral("done"), false}}).toJson(QJsonDocument::Compact) + "\n";
        }
        else
        {
            // The text in two pieces, as a real stream would send it.
            const int half = r.text.size() / 2;
            for (const QString &piece : {r.text.left(half), r.text.mid(half)})
            {
                QJsonObject m = msg;
                m.insert(QStringLiteral("content"), piece);
                out += QJsonDocument(QJsonObject{{QStringLiteral("message"), m}, {QStringLiteral("done"), false}}).toJson(QJsonDocument::Compact) + "\n";
            }
        }
        out += QJsonDocument(last).toJson(QJsonDocument::Compact) + "\n";
        send(s, QStringLiteral("application/x-ndjson"), out, false);
    }

    void send(QTcpSocket *s, const QString &type, const QByteArray &body, bool withLength = true)
    {
        QByteArray head = "HTTP/1.1 200 OK\r\nContent-Type: " + type.toUtf8() + "\r\nConnection: close\r\n";
        if (withLength)
            head += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        s->write(head + "\r\n" + body);
        s->flush();
        s->disconnectFromHost();
    }

    QTcpServer m_server;
    Handler m_handler;
    QHash<QTcpSocket *, QByteArray> m_buf;
    QList<Held> m_held;
};

// Accepts connections and never answers, so a fetch against it stays in flight.
class HoldServer : public QObject
{
public:
    HoldServer()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this]()
        {
            while (QTcpSocket *s = m_server.nextPendingConnection())
            {
                s->setParent(this);
                ++connections;
                connect(s, &QTcpSocket::disconnected, this, [this, s]()
                {
                    ++disconnections;
                    s->deleteLater();
                });
            }
        });
    }
    bool listen() { return m_server.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server.serverPort(); }
    int connections = 0;
    int disconnections = 0;

private:
    QTcpServer m_server;
};



template <class Pred>
bool waitFor(Pred pred, int ms = 8000)
{
    QElapsedTimer t;
    t.start();
    while (!pred())
    {
        if (t.elapsed() > ms)
            return false;
        QTest::qWait(10);
    }
    return true;
}

// Everything a ChatController needs, wired to a fake backend and (optionally) a
// fake MCP server that exposes one tool, "slow". `mcpTail` is the shell run once
// that tool is called; $GO is a file path the test can create to signal it.
struct Fixture
{
    QTemporaryDir dir;
    FakeOpenAi ai;
    // A second fake server, when the test hands the fixture a handler for it:
    // backend[1] is enabled and points at it, so it can be offered as a
    // server with a free slot.
    std::unique_ptr<FakeOpenAi> ai2;
    Store store;
    OpenAiClient client;
    McpHost host;
    std::unique_ptr<McpController> mcp;
    std::unique_ptr<SettingsController> settings;
    std::unique_ptr<ProjectController> projects;
    std::unique_ptr<ChatController> chat;
    QString goFile;
    bool ok = false;

    explicit Fixture(FakeOpenAi::Handler handler, const QString &mcpTail = {},
                     FakeOpenAi::Handler handler2 = {})
        : ai(std::move(handler))
    {
        if (!dir.isValid() || !ai.listen() || !store.open(dir.filePath(QStringLiteral("t.db"))))
            return;
        goFile = dir.filePath(QStringLiteral("go"));

        QList<Backend> backends = store.backends();
        if (backends.size() < 2)
            return;
        backends[0].name = QStringLiteral("Fake");
        backends[0].baseUrl = ai.baseUrl();
        if (handler2)
        {
            ai2 = std::make_unique<FakeOpenAi>(std::move(handler2));
            if (!ai2->listen())
                return;
            backends[1].enabled = true;
            backends[1].name = QStringLiteral("Second");
            backends[1].baseUrl = ai2->baseUrl();
        }
        else
        {
            backends[1].enabled = false;
        }
        store.upsertBackend(backends[0]);
        store.upsertBackend(backends[1]);
        store.setSetting(QStringLiteral("current_backend"), backends[0].id);

        host.setConfigPath(dir.filePath(QStringLiteral("mcp.json")));
        if (!mcpTail.isEmpty())
        {
            static const QString head = QStringLiteral(
                "read init; printf '%s\\n' '{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}'; "
                "read note; read list; "
                "printf '%s\\n' '{\"jsonrpc\":\"2.0\",\"id\":2,\"result\":{\"tools\":[{\"name\":\"slow\"}]}}'; "
                "read call; ");
            McpServerConfig c;
            c.name = QStringLiteral("fake");
            c.command = QStringLiteral("/bin/sh");
            c.args = {QStringLiteral("-c"), head + mcpTail};
            c.env.insert(QStringLiteral("GO"), goFile);
            host.replaceConfigs({c});
            if (!waitFor([this]() { return host.connectedCount() == 1; }))
                return;
            store.allowAlways(QStringLiteral("fake"), QStringLiteral("slow"));
        }

        mcp = std::make_unique<McpController>(&host, &store);
        settings = std::make_unique<SettingsController>(&store, &client);
        // The free-slot check makes a send wait for a probe before the request
        // goes out; tests that are not about it keep the old, synchronous
        // timing. The tests that are turn the preference on themselves.
        settings->setSuggestFreeBackend(false);
        if (!waitFor([this]() { return !settings->loadingModels() && !settings->currentModel().isEmpty(); }))
            return;
        projects = std::make_unique<ProjectController>(&store);
        chat = std::make_unique<ChatController>(&store, &client, mcp.get(), projects.get(), settings.get());
        ok = true;
    }

    ~Fixture()
    {
        chat.reset();
        host.stopAll();
    }

    bool say(const QString &text)
    {
        chat->setComposerText(text);
        chat->send();
        // A send may first wait on the free-slot check, or its offer; the
        // reply is only done once that has settled and any stream has ended.
        return waitFor([this]()
                       { return !chat->streaming() && !chat->sendGatePending() && !chat->backendSuggestOpen(); });
    }

    QStringList roles() const
    {
        QStringList out;
        for (const ChatMessage &m : chat->messages()->all())
            out << m.role;
        return out;
    }
};

QStringList userTexts(const QJsonObject &request)
{
    QStringList out;
    for (const QJsonValue &v : request.value(QStringLiteral("messages")).toArray())
    {
        const QJsonObject m = v.toObject();
        if (m.value(QStringLiteral("role")).toString() == QLatin1String("user"))
            out << m.value(QStringLiteral("content")).toString();
    }
    return out;
}

QString systemText(const QJsonObject &request)
{
    const QJsonArray msgs = request.value(QStringLiteral("messages")).toArray();
    return msgs.isEmpty() ? QString() : msgs.at(0).toObject().value(QStringLiteral("content")).toString();
}

// A stored, import-shaped chat: turns on disk, no server token total, and the
// character estimate puts the history over a 512-token window. Returns the
// conversation id; the chat is left opened on it.
QString seedOverWindowChat(Fixture &f)
{
    Conversation c;
    c.id = newId();
    c.title = QStringLiteral("imported");
    c.createdAt = c.updatedAt = nowMs();
    f.store.upsertConversation(c);
    const QString old = QStringLiteral("IMPORTED-OLD") + QString(2000, QLatin1Char('x'));
    const struct
    {
        const char *role;
        QString content;
        qint64 at;
    }
        rows[] = {
            {"user", old, 1},
            {"assistant", QStringLiteral("IMPORTED-ANSWER"), 2},
            {"user", QStringLiteral("second question"), 3},
            {"assistant", QStringLiteral("second answer"), 4},
        };
    for (const auto &r : rows)
    {
        Message m;
        m.id = newId();
        m.conversationId = c.id;
        m.role = QString::fromLatin1(r.role);
        m.content = r.content;
        m.createdAt = r.at;
        f.store.upsertMessage(m);
    }
    f.chat->openConversation(c.id);
    return c.id;
}

// For the command and skill tests.
struct ToolsOn
{
    SettingsController &s;
    bool shell;
    ToolsOn(SettingsController &settings, bool shellOn) : s(settings), shell(shellOn)
    {
        s.setModelTools(true);
        s.setShellEnabled(shellOn);
    }
    ~ToolsOn()
    {
        s.setShellEnabled(false);
        s.resetModelCapsFor(s.currentBackendId(), s.currentModel());
    }
};

QStringList toolNames(const QJsonObject &request)
{
    QStringList out;
    for (const QJsonValue &v : request.value(QStringLiteral("tools")).toArray())
        out << v.toObject().value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString();
    return out;
}
QString lastToolText(Fixture &f)
{
    QString t;
    for (const ChatMessage &m : f.chat->messages()->all())
    {
        if (m.role == QLatin1String("tool"))
            t = m.content;
    }
    return t;
}
QString commandArgs(const QString &cmd)
{
    return QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("command"), cmd}}).toJson(QJsonDocument::Compact));
}

const auto numbered = [](int i, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("reply %1").arg(i + 1)); };

// Fake soffice and pdftotext in a scratch folder, and files to feed them.
struct ToolRig
{
    QTemporaryDir dir;
    QString pdftotext;
    QString soffice;
    ToolRig()
    {
        pdftotext = dir.filePath(QStringLiteral("pdftotext"));
        soffice = dir.filePath(QStringLiteral("soffice"));
        FakeTools::install(pdftotext, FakeTools::pdftotext);
        FakeTools::install(soffice, FakeTools::soffice);
    }
    QString file(const QString &name, const QByteArray &data = "%PDF-1.4\n")
    {
        const QString path = dir.filePath(name);
        QFile f(path);
        if (f.open(QIODevice::WriteOnly))
            f.write(data);
        return path;
    }
};
// These settings live in the QSettings file every test here shares.
struct ToolReset
{
    SettingsController &s;
    ~ToolReset()
    {
        s.setPdftotextBinaryPath({});
        s.setOfficeBinaryPath({});
        s.setModelContextFromText(s.currentBackendId(), QStringLiteral("test-model"), QStringLiteral("16k"));
    }
};

// Minimal fake zimage-gw HTTP server for image generation tests.
class FakeImageServer : public QObject
{
public:
    struct Route
    {
        int status = 200;
        QByteArray body;
        QByteArray contentType = "application/json";
    };

    FakeImageServer() { connect(&m_server, &QTcpServer::newConnection, this, [this]() { accept(); }); }

    bool listen() { return m_server.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return m_server.serverPort(); }
    QString url(const QString &path) const
    {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(port()).arg(path);
    }

    QHash<QString, Route> routes;
    QHash<QString, int> hits;
    QHash<QString, QList<QByteArray>> pollResponses;
    QByteArray imageBytes;
    int deleteHits = 0;

    // Captured POST body for the submit endpoint.
    QByteArray lastSubmitBody;
    // When set, each POST /v1/images/generations consumes the next body (202).
    QList<QByteArray> submitResponses;

private:
    void accept()
    {
        while (QTcpSocket *s = m_server.nextPendingConnection())
        {
            s->setParent(this);
            connect(s, &QTcpSocket::readyRead, this, [this, s]() { onData(s); });
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
        }
    }

    void onData(QTcpSocket *s)
    {
        QByteArray &buf = m_buf[s];
        buf += s->readAll();
        const int end = buf.indexOf("\r\n\r\n");
        if (end < 0)
            return;
        const QList<QByteArray> parts = buf.left(buf.indexOf("\r\n")).split(' ');
        // Capture the POST body for the submit endpoint before consuming.
        if (parts.size() >= 2 && parts[0] == "POST" &&
            parts[1] == "/v1/images/generations")
        {
            lastSubmitBody = buf.mid(end + 4);
        }
        m_buf.remove(s);
        if (parts.size() >= 2)
            serve(s, QString::fromLatin1(parts.at(0)), QString::fromLatin1(parts.at(1)));
    }

    void serve(QTcpSocket *s, const QString &method, const QString &path)
    {
        if (method == "DELETE")
        {
            // Only count DELETE to /v1/jobs/<job_id> with a valid id.
            if (path.startsWith(QStringLiteral("/v1/jobs/")))
            {
                ++deleteHits;
                const QByteArray body =
                    "{\"id\":\"\",\"status\":\"cancelled\",\"object\":\"zimage.job\"}";
                const QByteArray head =
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: application/json\r\n"
                    "Content-Length: " +
                    QByteArray::number(body.size()) + "\r\n"
                                                       "\r\n";
                s->write(head);
                s->write(body);
                s->disconnectFromHost();
                return;
            }
        }
        ++hits[path];
        Route r;
        // One server can hand a different job id to each submit.
        if (method == QLatin1String("POST") && path == QLatin1String("/v1/images/generations")
            && !submitResponses.isEmpty())
        {
            r.status = 202;
            r.body = submitResponses.takeFirst();
        }
        else if (routes.contains(path))
            r = routes.value(path);

        if (path.endsWith("/image") && !imageBytes.isEmpty() && r.body.isEmpty())
        {
            const QByteArray head = "HTTP/1.1 200 OK\r\n"
                                    "Content-Type: image/png\r\n"
                                    "Content-Length: " +
                                    QByteArray::number(imageBytes.size()) + "\r\n"
                                    "Connection: close\r\n\r\n";
            s->write(head);
            s->write(imageBytes);
            s->disconnectFromHost();
            return;
        }

        if (pollResponses.contains(path) && r.body.isEmpty())
        {
            int idx = hits[path] - 1;
            if (idx >= 0 && idx < pollResponses[path].size())
                r.body = pollResponses[path][idx];
        }

        const bool small = !r.body.isEmpty();
        QByteArray head = "HTTP/1.1 " + QByteArray::number(r.status) + " OK\r\n"
                          "Connection: close\r\n";
        if (!r.contentType.isEmpty())
            head += "Content-Type: " + r.contentType + "\r\n";
        if (small)
            head += "Content-Length: " + QByteArray::number(r.body.size()) + "\r\n";
        head += "\r\n";
        s->write(head);
        if (small)
            s->write(r.body);
        s->flush();
        s->disconnectFromHost();
    }

    QTcpServer m_server;
    QHash<QTcpSocket *, QByteArray> m_buf;
};

// Simple 1x1 red PNG (89 bytes).
QByteArray makeOnePixelPng()
{
    static const uchar data[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE, 0x00, 0x00, 0x00,
        0x0C, 0x49, 0x44, 0x41, 0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00,
        0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x18, 0xDD, 0x8D, 0x4B, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
    };
    return QByteArray(reinterpret_cast<const char *>(data), sizeof(data));
}

// Helper: build generate_image tool call JSON string.
QString genImageArgs(const QString &prompt, const QString &subject = QStringLiteral("scene"),
                     const QString &aspect = QStringLiteral("square"),
                     const QString &quality = QStringLiteral("normal"),
                     qint64 seed = -1)
{
    QJsonObject a;
    a.insert(QStringLiteral("prompt"), prompt);
    a.insert(QStringLiteral("subject"), subject);
    a.insert(QStringLiteral("aspect"), aspect);
    a.insert(QStringLiteral("quality"), quality);
    if (seed >= 0)
        a.insert(QStringLiteral("seed"), seed);
    return QJsonDocument(a).toJson(QJsonDocument::Compact);
}

// 202 body for one async image job.
QByteArray imageSubmitBody(const QString &jobId)
{
    const QJsonObject submitResp{
        {QStringLiteral("id"), jobId},
        {QStringLiteral("object"), QStringLiteral("zimage.job")},
        {QStringLiteral("status"), QStringLiteral("queued")},
        {QStringLiteral("model"), QStringLiteral("zimage-scene")},
        {QStringLiteral("queue_position"), 0},
        {QStringLiteral("estimate_s"), 0},
    };
    return QJsonDocument(submitResp).toJson(QJsonDocument::Compact);
}

// One poll body. A succeeded poll includes the result the client stores.
QByteArray imagePollBody(const QString &status, int estimateS, double percent, const QString &stage)
{
    QJsonObject o{
        {QStringLiteral("status"), status},
        {QStringLiteral("queue_position"), 0},
        {QStringLiteral("estimate_s"), estimateS},
    };
    if (status == QLatin1String("succeeded"))
    {
        o.insert(QStringLiteral("result"),
                 QJsonObject{{QStringLiteral("width"), 1024},
                             {QStringLiteral("height"), 1024},
                             {QStringLiteral("seed"), 42},
                             {QStringLiteral("preset"), QStringLiteral("zimage-scene")}});
    }
    else if (!stage.isEmpty())
    {
        o.insert(QStringLiteral("progress"),
                 QJsonObject{{QStringLiteral("stage"), stage},
                             {QStringLiteral("percent"), percent}});
    }
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

// Point image generation at a local fake server and turn tools on.
struct ImageGenReset
{
    SettingsController &s;
    ~ImageGenReset()
    {
        s.setImageGenUrl({});
        s.setImageGenToken({});
        s.setModelTools(false);
    }
};

void armImageGen(SettingsController &s, const FakeImageServer &srv)
{
    s.setImageGenUrl(srv.url(QStringLiteral("/")));
    s.setImageGenToken(QStringLiteral("test-token"));
    s.setModelTools(true);
}

// Last assistant whose stored tool calls contain `needle`.
ChatMessage lastAssistantWithTool(const QVector<ChatMessage> &msgs, const QString &needle)
{
    ChatMessage found;
    for (const ChatMessage &m : msgs)
    {
        if (m.role == QLatin1String("assistant") && m.toolCallsJson.contains(needle))
        {
            found = m;
        }
    }
    return found;
}
} // namespace

class TestChatController : public QObject
{
    Q_OBJECT
    QTemporaryDir m_settingsDir;

private slots:
    void initTestCase()
    {
        if (!QFile::exists(QStringLiteral("/bin/sh")))
            QSKIP("needs /bin/sh to fake an MCP server");
        {
            // Some build sandboxes have no loopback interface.
            QTcpServer probe;
            if (!probe.listen(QHostAddress::LocalHost, 0))
                QSKIP("needs loopback networking to fake an OpenAI server");
        }
        // Keep QSettings and app data away from the real profile.
        QVERIFY(m_settingsDir.isValid());
        QSettings::setPath(QSettings::NativeFormat, QSettings::UserScope, m_settingsDir.path());
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("shammy-test"));
        QCoreApplication::setApplicationName(QStringLiteral("shammy-test"));
    }

    // -- PDFs: read with pdftotext, and only while it is found -------------------

    void anAttachedPdfIsReadAndSentWithTheMessage()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setPdftotextBinaryPath(rig.pdftotext);
        f.settings->setModelContextFromText(f.settings->currentBackendId(), QStringLiteral("test-model"), QStringLiteral("256k"));
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("paper.pdf")));
        QVERIFY2(f.chat->errorBanner().isEmpty(), qPrintable(f.chat->errorBanner()));
        QCOMPARE(f.chat->pendingAttachments().size(), 1);
        QVERIFY(waitFor([&]() { return !f.chat->attachmentsBusy(); }));
        QCOMPARE(f.chat->pendingAttachments().size(), 1);
        QVERIFY(f.say(QStringLiteral("summarize this")));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QVERIFY2(sent.contains(QLatin1String("summarize this")), qPrintable(sent));
        QVERIFY2(sent.contains(QLatin1String("Attached PDF `paper.pdf`")), qPrintable(sent));
        QVERIFY(sent.contains(QLatin1String("Quarterly Report")));
        QVERIFY(sent.contains(QLatin1String("North   120 135")));
        QVERIFY(!sent.contains(QLatin1String("Cut to fit")));
        QCOMPARE(f.chat->pendingAttachments().size(), 0);
    }

    void aPdfIsNotAttachedWhenPdftotextIsNotFound()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        const QString bad = rig.dir.filePath(QStringLiteral("no-such-pdftotext"));
        f.settings->setPdftotextBinaryPath(bad);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("paper.pdf")));
        // Refused up front, with the reason, like a Word file without LibreOffice.
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("Can't attach `paper.pdf`")), qPrintable(f.chat->errorBanner()));
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("No usable pdftotext")), qPrintable(f.chat->errorBanner()));
        QVERIFY(f.chat->errorBanner().contains(bad));
        QCOMPARE(f.chat->pendingAttachments().size(), 0);
        QVERIFY(!f.chat->attachmentsBusy());
        // Everything else still attaches.
        f.chat->attachFile(rig.file(QStringLiteral("notes.txt"), "plain notes"));
        QCOMPARE(f.chat->pendingAttachments().size(), 1);
        QVERIFY(f.chat->errorBanner().isEmpty());
        QVERIFY(!f.chat->attachmentsBusy()); // a text file needs no conversion
    }

    void aWordFileIsNotAttachedWhenLibreOfficeIsNotFound()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        const QString bad = rig.dir.filePath(QStringLiteral("no-such-soffice"));
        f.settings->setOfficeBinaryPath(bad);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("report.docx")));
        f.chat->attachFile(rig.file(QStringLiteral("sales.xlsx")));
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("Can't attach `sales.xlsx`")), qPrintable(f.chat->errorBanner()));
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("no usable LibreOffice or OpenOffice")), qPrintable(f.chat->errorBanner()));
        QCOMPARE(f.chat->pendingAttachments().size(), 0);
        QVERIFY(!f.chat->attachmentsBusy());
    }

    void aPdfWithNoTextIsDroppedBeforeSending()
    {
        // It used to be sent anyway, with "could not be read" inside the message.
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setPdftotextBinaryPath(rig.pdftotext);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("scanned.pdf")));
        QVERIFY(waitFor([&]() { return !f.chat->attachmentsBusy(); }));
        QCOMPARE(f.chat->pendingAttachments().size(), 0);
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("Can't attach `scanned.pdf`")), qPrintable(f.chat->errorBanner()));
        QVERIFY(f.chat->errorBanner().contains(QLatin1String("OCR")));
        QCOMPARE(f.ai.requests.size(), 0);
    }

    // -- Attachments convert in the background; sending waits for them ----------

    void aWordAttachmentConvertsInTheBackgroundAndSendingWaits()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setOfficeBinaryPath(rig.soffice);
        f.chat->newChat();

        // The fake takes a second: attaching must not wait for it.
        QElapsedTimer t;
        t.start();
        f.chat->attachFile(rig.file(QStringLiteral("slow-report.docx")));
        QVERIFY2(t.elapsed() < 400, qPrintable(QString::number(t.elapsed())));
        QVERIFY(f.chat->attachmentsBusy());
        QCOMPARE(f.chat->pendingAttachments().size(), 1);
        QVERIFY2(f.chat->pendingAttachments().first().startsWith(QLatin1String("slow-report.docx (converting")),
                 qPrintable(f.chat->pendingAttachments().first()));

        // Sending now does nothing, and says so, so the composer keeps the draft.
        f.chat->setComposerText(QStringLiteral("what does it say?"));
        QVERIFY(!f.chat->send());
        QCOMPARE(f.chat->composerText(), QStringLiteral("what does it say?"));
        QCOMPARE(f.chat->pendingAttachments().size(), 1);
        QCOMPARE(f.ai.requests.size(), 0);
        QVERIFY(!f.chat->streaming());

        QVERIFY(waitFor([&]() { return !f.chat->attachmentsBusy(); }));
        QCOMPARE(f.chat->pendingAttachments().first().section(QStringLiteral(" — "), 0, 0), QStringLiteral("slow-report.docx"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QVERIFY2(sent.contains(QLatin1String("what does it say?")), qPrintable(sent));
        QVERIFY2(sent.contains(QLatin1String("Attached document `slow-report.docx`")), qPrintable(sent));
        QVERIFY(sent.contains(QLatin1String("Hello from the document")));
        QVERIFY(f.chat->composerText().isEmpty());
    }

    void aSpreadsheetAttachmentKeepsItsSheetNames()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setOfficeBinaryPath(rig.soffice);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("sales.xlsx")));
        QVERIFY(waitFor([&]() { return !f.chat->attachmentsBusy(); }));
        QVERIFY2(f.chat->errorBanner().isEmpty(), qPrintable(f.chat->errorBanner()));
        QVERIFY(f.say(QStringLiteral("total it")));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QCOMPARE(sent.count(QLatin1String("Attached spreadsheet `sales.xlsx` sheet `Data`:\n```csv\n")), 2);
        QVERIFY2(sent.contains(QLatin1String("name,qty\napple,3")), qPrintable(sent));
    }

    void aFailedConversionDropsTheAttachmentAndSaysWhy()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setOfficeBinaryPath(rig.soffice);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("notes.txt"), "kept"));
        f.chat->attachFile(rig.file(QStringLiteral("broken.docx")));
        QCOMPARE(f.chat->pendingAttachments().size(), 2);
        QVERIFY(waitFor([&]() { return !f.chat->attachmentsBusy(); }));
        QCOMPARE(f.chat->pendingAttachments().size(), 1); // the text file stays
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("Can't attach `broken.docx`: conversion exploded")),
                 qPrintable(f.chat->errorBanner()));
    }

    void removingAnAttachmentWhileItConvertsIsSafe()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setOfficeBinaryPath(rig.soffice);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("slow.docx")));
        f.chat->attachFile(rig.file(QStringLiteral("notes.txt"), "kept"));
        QVERIFY(f.chat->attachmentsBusy());
        f.chat->removeAttachment(0);
        QVERIFY(!f.chat->attachmentsBusy());
        QTest::qWait(1600); // the conversion finishes with nobody waiting for it
        QCOMPARE(f.chat->pendingAttachments().size(), 1);
        QVERIFY(f.chat->pendingAttachments().first().startsWith(QLatin1String("notes.txt")));
        QVERIFY2(f.chat->errorBanner().isEmpty(), qPrintable(f.chat->errorBanner()));
        QVERIFY(f.say(QStringLiteral("go")));
        QVERIFY(!userTexts(f.ai.requests.last()).last().contains(QLatin1String("Hello from the document")));
    }

    // -- Attachments are sized to the model's context window --------------------

    void attachmentsAreCutToFitASmallContext()
    {
        // 16K tokens: 26,214 bytes for all attachments in one message.
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setModelContextFromText(f.settings->currentBackendId(), QStringLiteral("test-model"), QStringLiteral("16k"));
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("one.txt"), QByteArray(20000, 'J')));
        f.chat->attachFile(rig.file(QStringLiteral("two.txt"), QByteArray(20000, 'K')));
        f.chat->attachFile(rig.file(QStringLiteral("three.txt"), QByteArray(20000, 'Z')));
        QVERIFY(f.say(QStringLiteral("read these")));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QCOMPARE(sent.count(QLatin1Char('J')), 20000);        // whole
        QCOMPARE(sent.count(QLatin1Char('K')), 26214 - 20000); // what was left
        QCOMPARE(sent.count(QLatin1Char('Z')), 0);            // no room at all
        QCOMPARE(sent.count(QLatin1String("(Cut to fit the model's context window.)")), 1);
        QVERIFY2(sent.contains(QLatin1String("Attached file `three.txt` was left out")), qPrintable(sent.right(300)));
        QVERIFY(sent.toUtf8().size() < 27500);
    }

    // -- the server's real context size ------------------------------------------

    static QByteArray loaded(int context)
    {
        return QStringLiteral("{\"models\":[{\"name\":\"test-model:latest\",\"model\":\"test-model:latest\","
                              "\"context_length\":%1}]}").arg(context).toUtf8();
    }

    void aServerContextSmallerThanTheSettingIsFlagged()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        const QString backend = s.currentBackendId();
        s.setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("48k"));
        QCOMPARE(s.serverContext(), 0); // nothing known yet
        QCOMPARE(s.contextWarning(), QString());

        // Asked once the reply is in, which is when the model is sure to be loaded.
        f.ai.psReply = loaded(4096);
        const int before = f.ai.psRequests;
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        QVERIFY(waitFor([&]() { return s.serverContext() == 4096; }));
        QVERIFY(f.ai.psRequests > before);
        QCOMPARE(s.contextWarningLabel(), QStringLiteral("server context 4K"));
        QVERIFY2(s.contextWarning().contains(QLatin1String("Fake loaded test-model with a context of 4K, not the 48K set here")),
                 qPrintable(s.contextWarning()));

        // Matching the setting to the server clears it, with a signal for the window.
        QSignalSpy spy(&s, &SettingsController::contextWarningChanged);
        s.setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("4k"));
        QVERIFY(spy.count() > 0);
        QCOMPARE(s.serverContext(), 0);
        QCOMPARE(s.contextWarningLabel(), QString());
        QCOMPARE(s.contextWarning(), QString());

        // A server with more room than the setting is not a problem.
        s.setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("48k"));
        QCOMPARE(s.serverContext(), 4096);
        f.ai.psReply = loaded(131072);
        s.probeLoadedContext();
        QVERIFY(waitFor([&]() { return s.serverContext() == 0; }));
        QCOMPARE(s.contextWarning(), QString());
        s.setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("256k"));
    }

    void aServerThatDoesNotSayItsContextIsNotFlagged()
    {
        // llama.cpp and the like have no /api/ps: a 404, and another model's entry, mean "unknown".
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        s.setModelContextFromText(s.currentBackendId(), QStringLiteral("test-model"), QStringLiteral("48k"));
        QSignalSpy spy(&s, &SettingsController::contextWarningChanged);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        QTest::qWait(200);
        QCOMPARE(s.serverContext(), 0);

        f.ai.psReply = "{\"models\":[{\"name\":\"other:latest\",\"context_length\":4096}]}";
        const int before = f.ai.psRequests;
        s.probeLoadedContext();
        QVERIFY(waitFor([&]() { return f.ai.psRequests > before; }));
        QTest::qWait(100);
        QCOMPARE(s.serverContext(), 0);
        QCOMPARE(s.contextWarning(), QString());
        s.setModelContextFromText(s.currentBackendId(), QStringLiteral("test-model"), QStringLiteral("256k"));
    }

    void aLargeContextTakesMoreThanTheOldFixedCap()
    {
        // The old limit was 32 KB a file whatever the model.
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setModelContextFromText(f.settings->currentBackendId(), QStringLiteral("test-model"), QStringLiteral("256k"));
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("big.log"), QByteArray(100000, 'J')));
        f.chat->attachFile(rig.file(QStringLiteral("huge.log"), QByteArray(200000, 'K')));
        QVERIFY(f.say(QStringLiteral("read these")));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QCOMPARE(sent.count(QLatin1Char('J')), 100000);
        QCOMPARE(sent.count(QLatin1Char('K')), 128 * 1024); // one file: at most half the 256 KB budget
        QCOMPARE(sent.count(QLatin1String("(Cut to fit the model's context window.)")), 1);
        QVERIFY(!sent.contains(QLatin1String("left out")));
    }

    void anAttachmentIsNeverCutInsideACharacter()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.chat->newChat();
        QByteArray emoji;
        for (int i = 0; i < 20000; ++i)
            emoji += "\xF0\x9F\x98\x80";
        f.chat->attachFile(rig.file(QStringLiteral("emoji.txt"), emoji));
        QVERIFY(f.say(QStringLiteral("look")));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QVERIFY(sent.contains(QChar::fromUcs4(0x1F600)));
        QVERIFY(!sent.contains(QChar(0xFFFD)));
        QVERIFY(sent.contains(QLatin1String("Cut to fit")));
    }

    void aConvertedAttachmentIsCutToo()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.settings->setPdftotextBinaryPath(rig.pdftotext);
        f.chat->newChat();
        f.chat->attachFile(rig.file(QStringLiteral("huge.pdf"))); // megabytes of text
        QVERIFY(waitFor([&]() { return !f.chat->attachmentsBusy(); }, 30000));
        QVERIFY(f.say(QStringLiteral("summarize")));
        const QString sent = userTexts(f.ai.requests.last()).last();
        QVERIFY(sent.contains(QLatin1String("Attached PDF `huge.pdf`")));
        QVERIFY(sent.contains(QLatin1String("Cut to fit")));
        QVERIFY2(sent.toUtf8().size() < 27000, qPrintable(QString::number(sent.toUtf8().size())));
    }

    void anAttachmentDeletedBeforeSendingIsReported()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        f.chat->newChat();
        const QString path = rig.file(QStringLiteral("gone.txt"), "soon gone");
        f.chat->attachFile(path);
        QVERIFY(QFile::remove(path));
        QVERIFY(f.say(QStringLiteral("read it")));
        QVERIFY(userTexts(f.ai.requests.last()).last().contains(QLatin1String("Attached file `gone.txt` could not be read")));
    }

    // -- display: "~" figures in a reply are not struck through -------------------

    void replyTextIsPreparedForMarkdownButTheUsersIsNot()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("about ~50 V to ~57 V\n```\nls ~\n```")); });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("is it ~50 or ~57?")));
        MessageListModel *m = f.chat->messages();
        const auto parts = [&](int row) { return m->data(m->index(row), MessageListModel::PartsRole).toList(); };
        // The user's message is shown as typed.
        QCOMPARE(parts(0).first().toMap().value(QStringLiteral("text")).toString(), QStringLiteral("is it ~50 or ~57?"));
        // The reply's text goes to the Markdown renderer with its tildes protected; its code does not.
        const QVariantList reply = parts(1);
        QCOMPARE(reply.size(), 2);
        QCOMPARE(reply.at(0).toMap().value(QStringLiteral("text")).toString().trimmed(), QStringLiteral("about \\~50 V to \\~57 V"));
        QCOMPARE(reply.at(1).toMap().value(QStringLiteral("type")).toString(), QStringLiteral("code"));
        QCOMPARE(reply.at(1).toMap().value(QStringLiteral("text")).toString(), QStringLiteral("ls ~"));
        // What is stored, copied and sent back to the model is unchanged.
        QCOMPARE(m->data(m->index(1), MessageListModel::ContentRole).toString(), QStringLiteral("about ~50 V to ~57 V\n```\nls ~\n```"));
        QCOMPARE(f.store.messages(f.chat->conversationId()).last().content, QStringLiteral("about ~50 V to ~57 V\n```\nls ~\n```"));
    }

    // -- B10: a reply that produced nothing is not kept --------------------------

    void aReplyStoppedBeforeAnyTokenLeavesNoBlankMessage()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::hold(); });
        QVERIFY(f.ok);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("hello"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.ai.requests.size() == 1; }));
        f.chat->stop();
        QVERIFY(!f.chat->streaming());
        QCOMPARE(f.roles(), QStringList{QStringLiteral("user")});
        const auto stored = f.store.messages(f.chat->conversationId());
        QCOMPARE(stored.size(), 1);
        QCOMPARE(stored.first().role, QStringLiteral("user"));
    }

    void aReplyThatFailsBeforeAnyTokenLeavesNoBlankMessage()
    {
        Fixture f([](int i, const QJsonObject &) { return i == 0 ? FakeOpenAi::fail() : FakeOpenAi::text(QStringLiteral("better")); });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("model exploded")), qPrintable(f.chat->errorBanner()));
        QCOMPARE(f.roles(), QStringList{QStringLiteral("user")});
        QCOMPARE(f.store.messages(f.chat->conversationId()).size(), 1);
        // The chat carries on, and the failed turn is not sent back as an empty one.
        QVERIFY(f.say(QStringLiteral("again")));
        QCOMPARE(f.roles(), (QStringList{"user", "user", "assistant"}));
        for (const QJsonValue &v : f.ai.requests.last().value(QStringLiteral("messages")).toArray())
            QVERIFY(!(v.toObject().value(QStringLiteral("role")).toString() == QLatin1String("assistant")
                      && v.toObject().value(QStringLiteral("content")).toString().isEmpty()));
    }

    void aReplyStoppedPartWayKeepsWhatItHad()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::partial(QStringLiteral("The answer starts")); });
        QVERIFY(f.ok);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("hello"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.chat->messages()->all().size() == 2 && !f.chat->messages()->all().last().content.isEmpty(); }));
        f.chat->stop();
        const auto stored = f.store.messages(f.chat->conversationId());
        QCOMPARE(stored.size(), 2);
        QCOMPARE(stored.last().content, QStringLiteral("The answer starts"));
    }

    void aReplyStoppedWhileThinkingKeepsItsReasoningButIsNotSentBack()
    {
        Fixture f([](int i, const QJsonObject &)
                  { return i == 0 ? FakeOpenAi::partialReasoning(QStringLiteral("let me think")) : FakeOpenAi::text(QStringLiteral("done")); });
        QVERIFY(f.ok);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("hello"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.chat->messages()->all().size() == 2 && !f.chat->messages()->all().last().reasoning.isEmpty(); }));
        f.chat->stop();
        auto stored = f.store.messages(f.chat->conversationId());
        QCOMPARE(stored.size(), 2); // the thinking is worth keeping to look at
        QCOMPARE(stored.last().reasoning, QStringLiteral("let me think"));
        QVERIFY(stored.last().content.isEmpty());

        QVERIFY(f.say(QStringLiteral("go on")));
        QStringList roles;
        for (const QJsonValue &v : f.ai.requests.last().value(QStringLiteral("messages")).toArray())
            roles << v.toObject().value(QStringLiteral("role")).toString();
        QCOMPARE(roles, (QStringList{"system", "user", "user"})); // no empty assistant turn
    }

    void blankRepliesSavedByOlderVersionsAreNotSentToTheModel()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        Conversation c;
        c.id = newId();
        c.title = QStringLiteral("old");
        c.createdAt = c.updatedAt = nowMs();
        f.store.upsertConversation(c);
        const auto add = [&](const QString &role, const QString &content, const QString &reasoning, qint64 at)
        {
            Message m;
            m.id = newId();
            m.conversationId = c.id;
            m.role = role;
            m.content = content;
            m.reasoning = reasoning;
            m.createdAt = at;
            f.store.upsertMessage(m);
        };
        add(QStringLiteral("user"), QStringLiteral("q1"), {}, 1);
        add(QStringLiteral("assistant"), QString(), QStringLiteral("only thought"), 2); // e.g. imported from Claude
        add(QStringLiteral("user"), QStringLiteral("q2"), {}, 3);
        add(QStringLiteral("assistant"), QStringLiteral("a2"), {}, 4);
        f.chat->openConversation(c.id);
        QCOMPARE(f.roles().size(), 4); // still shown
        QVERIFY(f.say(QStringLiteral("q3")));
        QStringList sent;
        for (const QJsonValue &v : f.ai.requests.last().value(QStringLiteral("messages")).toArray())
            sent << v.toObject().value(QStringLiteral("role")).toString() + QLatin1Char(':') + v.toObject().value(QStringLiteral("content")).toString().left(2);
        sent.removeFirst(); // system
        QCOMPARE(sent, (QStringList{"user:q1", "user:q2", "assistant:a2", "user:q3"}));
    }

    // -- B11: artifacts go with the messages that made them ----------------------

    static QString artifactReply(const QString &body)
    {
        return QStringLiteral("Here it is.\n<artifact identifier=\"page\" type=\"text/html\" title=\"Page\">\n<!DOCTYPE html><html><body>%1</body></html>\n</artifact>").arg(body);
    }

    void regenerateReplacesTheArtifactInsteadOfStackingVersions()
    {
        Fixture f([](int i, const QJsonObject &) { return FakeOpenAi::text(artifactReply(QStringLiteral("draft %1").arg(i + 1))); });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("make a page")));
        const QString conv = f.chat->conversationId();
        QCOMPARE(f.store.artifactsForConversation(conv).size(), 1);

        f.chat->regenerate();
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 2; }));
        const auto arts = f.store.artifactsForConversation(conv);
        QCOMPARE(arts.size(), 1); // the first draft's artifact went with its message
        QCOMPARE(arts.first().version, 1);
        QVERIFY(arts.first().content.contains(QLatin1String("draft 2")));
        QCOMPARE(arts.first().messageId, f.chat->messages()->all().last().id);
        QCOMPARE(f.chat->artifacts()->rowCount(), 1);
    }

    void editingAnEarlierMessageRemovesLaterArtifactsOnly()
    {
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::text(QStringLiteral("Kept.\n<artifact identifier=\"first\" type=\"text/html\" title=\"First\">\n<!DOCTYPE html><html><body>one</body></html>\n</artifact>"));
                      return FakeOpenAi::text(artifactReply(QStringLiteral("turn %1").arg(i + 1)));
                  });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("first")));
        QVERIFY(f.say(QStringLiteral("second")));
        const QString conv = f.chat->conversationId();
        QCOMPARE(f.store.artifactsForConversation(conv).size(), 2);

        const QString secondUser = f.chat->messages()->all().at(2).id;
        f.chat->editAndResend(secondUser, QStringLiteral("second, edited"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 3; }));
        QStringList got;
        for (const Artifact &a : f.store.artifactsForConversation(conv))
            got << QStringLiteral("%1 v%2").arg(a.identifier).arg(a.version);
        QCOMPARE(got, (QStringList{"first v1", "page v1"}));
    }

    void privateRegenerateDropsTheOldArtifactToo()
    {
        // The second reply names its artifact differently, so a stale one would stay listed.
        Fixture f([](int i, const QJsonObject &)
                  {
                      return FakeOpenAi::text(QStringLiteral("Here.\n<artifact identifier=\"%1\" type=\"text/html\" title=\"T\">\n<!DOCTYPE html><html><body>draft %2</body></html>\n</artifact>")
                                                  .arg(i == 0 ? QStringLiteral("page") : QStringLiteral("other"))
                                                  .arg(i + 1));
                  });
        QVERIFY(f.ok);
        f.chat->newPrivateChat();
        QVERIFY(f.say(QStringLiteral("make a page")));
        QCOMPARE(f.chat->artifacts()->rowCount(), 1);
        const QString firstReply = f.chat->messages()->all().last().id;
        QCOMPARE(f.chat->artifactsForMessage(firstReply).size(), 1);

        f.chat->regenerate();
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 2; }));
        QCOMPARE(f.chat->artifacts()->rowCount(), 1);
        QCOMPARE(f.chat->artifacts()->at(0).identifier, QStringLiteral("other"));
        QCOMPARE(f.chat->artifacts()->at(0).version, 1);
        QVERIFY(f.chat->artifactsForMessage(firstReply).isEmpty());
        const QVariantList now = f.chat->artifactsForMessage(f.chat->messages()->all().last().id);
        QCOMPARE(now.size(), 1);
        QVERIFY(now.first().toMap().value(QStringLiteral("text")).toString().contains(QLatin1String("draft 2")));
        QVERIFY(f.chat->privateSession());
        QVERIFY(f.store.artifactsForConversation(f.chat->conversationId()).isEmpty()); // still private
    }

    // -- the search box waits for a pause in typing ------------------------------

    void searchRunsOnceAfterTypingPausesAndClearsAtOnce()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        for (const char *title : {"alpha notes", "beta notes", "gamma"})
        {
            Conversation c;
            c.id = newId();
            c.title = QString::fromLatin1(title);
            c.createdAt = c.updatedAt = nowMs();
            f.store.upsertConversation(c);
        }
        ConversationListModel *list = f.chat->conversations();
        QCOMPARE(list->rowCount(), 3);

        QSignalSpy reloads(list, &QAbstractItemModel::modelReset);
        QSignalSpy typed(f.chat.get(), &ChatController::searchQueryChanged);
        for (const char *soFar : {"a", "al", "alp", "alph"})
            f.chat->setSearchQuery(QString::fromLatin1(soFar));
        // The text is taken at once (the box shows it), the search is not run yet.
        QCOMPARE(typed.count(), 4);
        QCOMPARE(f.chat->searchQuery(), QStringLiteral("alph"));
        QCOMPARE(reloads.count(), 0);
        QCOMPARE(list->rowCount(), 3);

        QVERIFY(waitFor([&]() { return reloads.count() > 0; }, 2000));
        QTest::qWait(ChatController::kSearchDelayMs * 2);
        QCOMPARE(reloads.count(), 1); // one search for four keystrokes
        QCOMPARE(list->rowCount(), 1);

        // Emptying the box brings the whole list back without a wait.
        f.chat->setSearchQuery(QStringLiteral("be"));
        f.chat->setSearchQuery(QString());
        QCOMPARE(reloads.count(), 2);
        QCOMPARE(list->rowCount(), 3);
        QTest::qWait(ChatController::kSearchDelayMs * 2);
        QCOMPARE(reloads.count(), 2); // the search for "be" was dropped
    }

    // -- send() says whether it sent, so the composer can keep a draft ----------

    void sendReportsWhetherAnythingWasSent()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::hold(); });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(!f.chat->send()); // nothing typed, nothing attached
        f.chat->setComposerText(QStringLiteral("/help"));
        QVERIFY(f.chat->send()); // a command was run
        f.chat->setComposerText(QStringLiteral("first"));
        QVERIFY(f.chat->send());
        QVERIFY(f.chat->streaming());
        // A follow-up typed while the reply is still streaming is not swallowed.
        f.chat->setComposerText(QStringLiteral("follow-up"));
        QVERIFY(!f.chat->send());
        QCOMPARE(f.chat->composerText(), QStringLiteral("follow-up"));
        f.chat->stop();
    }

    void thePdftotextSettingIsNormalizedPersistedAndResolved()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        ToolRig rig;
        ToolReset reset{*f.settings};
        QCOMPARE(f.settings->pdftotextBinaryPath(), QString());

        f.settings->setPdftotextBinaryPath(QStringLiteral("  ") + QUrl::fromLocalFile(rig.pdftotext).toString() + QStringLiteral("  "));
        QCOMPARE(f.settings->pdftotextBinaryPath(), rig.pdftotext); // file: URL and padding removed
        QCOMPARE(f.settings->resolvePdftotext(rig.pdftotext), rig.pdftotext);
        QCOMPARE(f.settings->resolvePdftotext(rig.dir.path()), rig.pdftotext); // a folder holding it
        QVERIFY(f.settings->resolvePdftotext(rig.dir.filePath(QStringLiteral("nope"))).isEmpty());
        QCOMPARE(f.settings->pdftotextDetectedPath(), PdfExtract::pdftotextPath());

        QSignalSpy spy(f.settings.get(), &SettingsController::pdftotextBinaryPathChanged);
        f.settings->setPdftotextBinaryPath(rig.pdftotext); // same value: no signal
        QCOMPARE(spy.count(), 0);
        f.settings->setPdftotextBinaryPath({});
        QCOMPARE(spy.count(), 1);
        f.settings->setPdftotextBinaryPath(rig.pdftotext);
        SettingsController again(&f.store, &f.client);
        QCOMPARE(again.pdftotextBinaryPath(), rig.pdftotext); // read back from the stored settings
    }

    // -- Web fetch limits (Settings) ---------------------------------------------

    void webFetchLimitsAreClampedPersistedAndFeedTheFetchOptions()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        // The QSettings file is shared by every test here, so put the defaults back.
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setWebFetchStallSeconds(WebFetchOptions::kDefaultStallSeconds);
                s.setWebFetchTimeoutSeconds(WebFetchOptions::kDefaultTotalSeconds);
            }
        } reset{s};

        QCOMPARE(s.webFetchStallSeconds(), 30);
        QCOMPARE(s.webFetchTimeoutSeconds(), 300);
        QCOMPARE(s.webFetchStallDefault(), 30);
        QCOMPARE(s.webFetchTimeoutDefault(), 300);

        s.setWebFetchStallSeconds(1);
        QCOMPARE(s.webFetchStallSeconds(), s.webFetchStallMin());
        s.setWebFetchStallSeconds(999999);
        QCOMPARE(s.webFetchStallSeconds(), s.webFetchStallMax());
        s.setWebFetchTimeoutSeconds(1);
        QCOMPARE(s.webFetchTimeoutSeconds(), s.webFetchTimeoutMin());
        s.setWebFetchTimeoutSeconds(999999);
        QCOMPARE(s.webFetchTimeoutSeconds(), s.webFetchTimeoutMax());

        s.setWebFetchStallSeconds(45);
        s.setWebFetchTimeoutSeconds(600);
        WebFetchOptions o = s.webFetchOptions();
        QCOMPARE(o.stallMs, 45000);
        QCOMPARE(o.totalMs, 600000);
        QCOMPARE(o.maxBytes, WebFetchOptions::kDefaultMaxBytes);

        // Whatever is typed into either field, the total is never shorter than the stall time.
        s.setWebFetchStallSeconds(300);
        s.setWebFetchTimeoutSeconds(30);
        o = s.webFetchOptions();
        QCOMPARE(o.stallMs, 300000);
        QCOMPARE(o.totalMs, 300000);

        // Changes are announced once, and only when the value really changes.
        s.setWebFetchStallSeconds(45);
        QSignalSpy spy(&s, &SettingsController::webFetchChanged);
        s.setWebFetchStallSeconds(45);
        QCOMPARE(spy.count(), 0);
        s.setWebFetchStallSeconds(60);
        QCOMPARE(spy.count(), 1);
        s.setWebFetchTimeoutSeconds(90);
        QCOMPARE(spy.count(), 2);

        // A fresh controller reads them back from the stored settings.
        SettingsController again(&f.store, &f.client);
        QCOMPARE(again.webFetchStallSeconds(), 60);
        QCOMPARE(again.webFetchTimeoutSeconds(), 90);
    }

    void webFetchLimitsIgnoreGarbageInTheStoredSettings()
    {
        {
            QSettings raw;
            raw.setValue(QStringLiteral("webFetchStallSeconds"), -5);
            raw.setValue(QStringLiteral("webFetchTimeoutSeconds"), QStringLiteral("soon"));
            raw.sync();
        }
        Fixture f(numbered);
        QVERIFY(f.ok);
        QCOMPARE(f.settings->webFetchStallSeconds(), f.settings->webFetchStallMin());
        QCOMPARE(f.settings->webFetchTimeoutSeconds(), f.settings->webFetchTimeoutMin());
        f.settings->setWebFetchStallSeconds(WebFetchOptions::kDefaultStallSeconds);
        f.settings->setWebFetchTimeoutSeconds(WebFetchOptions::kDefaultTotalSeconds);
    }

    // -- B1: Regenerate / Edit in a private chat -------------------------------

    void privateRegenerateKeepsTheConversation()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        f.chat->newPrivateChat();
        QVERIFY(f.say(QStringLiteral("hello there")));
        QCOMPARE(f.roles(), (QStringList{"user", "assistant"}));

        f.chat->regenerate();
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 2; }));

        // The new request still carries the user's message.
        QCOMPARE(userTexts(f.ai.requests.at(1)), QStringList{QStringLiteral("hello there")});
        QCOMPARE(f.roles(), (QStringList{"user", "assistant"}));
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("reply 2"));
        // ... and the chat is still private: nothing was written to history.
        QVERIFY(f.chat->privateSession());
        QVERIFY(f.store.conversations().isEmpty());
        QVERIFY(f.store.messages(f.chat->conversationId()).isEmpty());
    }

    void privateEditKeepsEarlierTurns()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        f.chat->newPrivateChat();
        QVERIFY(f.say(QStringLiteral("first question")));
        QVERIFY(f.say(QStringLiteral("second question")));
        QCOMPARE(f.roles(), (QStringList{"user", "assistant", "user", "assistant"}));

        const QString secondId = f.chat->messages()->all().at(2).id;
        f.chat->editAndResend(secondId, QStringLiteral("edited question"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 3; }));

        const QJsonObject req = f.ai.requests.at(2);
        QCOMPARE(userTexts(req), (QStringList{"first question", "edited question"}));
        QCOMPARE(f.roles(), (QStringList{"user", "assistant", "user", "assistant"}));
        QCOMPARE(f.chat->messages()->all().at(2).content, QStringLiteral("edited question"));
        QCOMPARE(f.chat->messages()->all().at(3).content, QStringLiteral("reply 3"));
        QVERIFY(f.chat->privateSession());
        QVERIFY(f.store.conversations().isEmpty());
    }

    void privateEditOfFirstMessageStartsOver()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        f.chat->newPrivateChat();
        QVERIFY(f.say(QStringLiteral("typo")));
        f.chat->editAndResend(f.chat->messages()->all().at(0).id, QStringLiteral("fixed"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 2; }));
        QCOMPARE(userTexts(f.ai.requests.at(1)), QStringList{QStringLiteral("fixed")});
        QCOMPARE(f.roles(), (QStringList{"user", "assistant"}));
        QVERIFY(f.chat->privateSession());
    }

    void privateChatStartsWithThinkingOff()
    {
        const QString model = QStringLiteral("test-model");
        struct Clear
        {
            QString backend;
            QString model;
            ~Clear()
            {
                QSettings qs;
                const QString tail = backend + QLatin1Char('/') + model;
                qs.remove(QStringLiteral("modelThinkDefault/") + tail);
                qs.remove(QStringLiteral("modelCapsUser/") + tail + QStringLiteral("/thinking"));
                qs.sync();
            }
        } clear{QString(), model};

        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        clear.backend = s.currentBackendId();
        s.setModelThinking(true);
        s.setDefaultThinkingFor(clear.backend, model, QStringLiteral("high"));

        f.chat->newChat();
        QCOMPARE(f.chat->thinkingMode(), QStringLiteral("high"));

        f.chat->newPrivateChat();
        QVERIFY(f.chat->privateSession());
        QCOMPARE(f.chat->thinkingMode(), QString());
        QCOMPARE(f.chat->activeThinkingMode(), QString());
        QVERIFY(f.say(QStringLiteral("quick")));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("none"));

        // Still switchable for this session. Nothing is written, because a
        // private chat is not stored.
        f.chat->setThinkingMode(QStringLiteral("high"));
        QCOMPARE(f.chat->activeThinkingMode(), QStringLiteral("high"));
        QVERIFY(f.say(QStringLiteral("with thinking")));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("high"));
        QVERIFY(f.store.conversations().isEmpty());

        f.chat->newChat();
        QVERIFY(!f.chat->privateSession());
        QCOMPARE(f.chat->thinkingMode(), QStringLiteral("high"));
    }

    // -- Saved chats: same operations, deleted by id ----------------------------

    void savedRegenerateAndEdit()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("first question")));
        QVERIFY(f.say(QStringLiteral("second question")));
        const QString convId = f.chat->conversationId();
        QCOMPARE(f.store.messages(convId).size(), 4);

        f.chat->regenerate();
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 3; }));
        QCOMPARE(userTexts(f.ai.requests.at(2)), (QStringList{"first question", "second question"}));
        auto stored = f.store.messages(convId);
        QCOMPARE(stored.size(), 4);
        QCOMPARE(stored.last().content, QStringLiteral("reply 3"));

        const QString secondId = stored.at(2).id;
        f.chat->editAndResend(secondId, QStringLiteral("edited"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 4; }));
        QCOMPARE(userTexts(f.ai.requests.at(3)), (QStringList{"first question", "edited"}));
        stored = f.store.messages(convId);
        QCOMPARE(stored.size(), 4);
        QCOMPARE(stored.at(2).content, QStringLiteral("edited"));
        QCOMPARE(stored.at(3).content, QStringLiteral("reply 4"));
    }

    // -- B2: a compaction summary must survive Regenerate / Edit ----------------

    void compactionSummarySortsBeforeTheKeptTurns()
    {
        Fixture f([](int i, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::text(QStringLiteral("SUMMARY-OF-EARLIER"));
                      return FakeOpenAi::text(QStringLiteral("reply %1").arg(i + 1));
                  });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("first question")));
        QVERIFY(f.say(QStringLiteral("second question")));
        const QString convId = f.chat->conversationId();

        f.chat->compact();
        QVERIFY(waitFor([&]() { return f.chat->compactStatus().startsWith(QLatin1String("Compacted")); }));

        const auto stored = f.store.messages(convId);
        QCOMPARE(stored.size(), 3);
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QVERIFY(stored.at(0).content.contains(QLatin1String("SUMMARY-OF-EARLIER")));
        QCOMPARE(stored.at(1).role, QStringLiteral("user"));
        QVERIFY(stored.at(0).createdAt < stored.at(1).createdAt);
    }

    void compactionSummarySurvivesRegenerateAndEdit()
    {
        Fixture f([](int i, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::text(QStringLiteral("SUMMARY-OF-EARLIER"));
                      return FakeOpenAi::text(QStringLiteral("reply %1").arg(i + 1));
                  });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("first question")));
        QVERIFY(f.say(QStringLiteral("second question")));
        const QString convId = f.chat->conversationId();
        f.chat->compact();
        QVERIFY(waitFor([&]() { return f.chat->compactStatus().startsWith(QLatin1String("Compacted")); }));
        QCOMPARE(f.ai.requests.size(), 3); // two turns + the summary request

        f.chat->regenerate();
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 4; }));
        QVERIFY(systemText(f.ai.requests.at(3)).contains(QLatin1String("SUMMARY-OF-EARLIER")));
        QCOMPARE(userTexts(f.ai.requests.at(3)), QStringList{QStringLiteral("second question")});
        auto stored = f.store.messages(convId);
        QCOMPARE(stored.size(), 3);
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QCOMPARE(stored.at(2).content, QStringLiteral("reply 4"));

        f.chat->editAndResend(stored.at(1).id, QStringLiteral("edited question"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming() && f.ai.requests.size() == 5; }));
        QVERIFY(systemText(f.ai.requests.at(4)).contains(QLatin1String("SUMMARY-OF-EARLIER")));
        QCOMPARE(userTexts(f.ai.requests.at(4)), QStringList{QStringLiteral("edited question")});
        stored = f.store.messages(convId);
        QCOMPARE(stored.size(), 3);
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QCOMPARE(stored.at(1).content, QStringLiteral("edited question"));
    }

    void autoCompactUsesTheServersTokenCount()
    {
        // The transcript is a few words. The server's usage is what crosses
        // the threshold; the character estimate would not.
        Fixture f([](int, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::text(QStringLiteral("SUMMARY-OF-EARLIER"));
                      FakeOpenAi::Reply r = FakeOpenAi::text(QStringLiteral("ok"));
                      r.usagePrompt = 400;
                      r.usageCompletion = 100;
                      return r;
                  });
        QVERIFY(f.ok);
        f.settings->setContextSize(512);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("one")));
        QVERIFY(f.say(QStringLiteral("two")));
        QVERIFY(f.say(QStringLiteral("three")));
        QVERIFY(waitFor([&]() { return f.chat->compactStatus().startsWith(QLatin1String("Compacted")); }));
        const auto stored = f.store.messages(f.chat->conversationId());
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QVERIFY(stored.at(0).content.contains(QLatin1String("SUMMARY-OF-EARLIER")));
    }

    void lengthFinishKeepsTheTurns()
    {
        Fixture f([](int, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                      {
                          FakeOpenAi::Reply r = FakeOpenAi::text(QStringLiteral("PARTIAL-SUMMARY"));
                          r.finishReason = QStringLiteral("length");
                          return r;
                      }
                      return FakeOpenAi::text(QStringLiteral("ok"));
                  });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("one")));
        QVERIFY(f.say(QStringLiteral("two")));
        const QString conv = f.chat->conversationId();
        f.chat->compact();
        QVERIFY(waitFor([&]() { return f.chat->compactStatus().contains(QLatin1String("cut short")); }));
        const auto stored = f.store.messages(conv);
        QCOMPARE(stored.size(), 4);
        QCOMPARE(stored.at(0).role, QStringLiteral("user"));
        QCOMPARE(stored.at(0).content, QStringLiteral("one"));
        QVERIFY(!f.chat->compacting());
    }

    void emptySummaryKeepsTheTurns()
    {
        Fixture f([](int, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::text(QString());
                      return FakeOpenAi::text(QStringLiteral("ok"));
                  });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("one")));
        QVERIFY(f.say(QStringLiteral("two")));
        const QString conv = f.chat->conversationId();
        f.chat->compact();
        QVERIFY(waitFor([&]() { return f.chat->compactStatus().contains(QLatin1String("cut short")); }));
        QCOMPARE(f.store.messages(conv).size(), 4);
        QCOMPARE(f.store.messages(conv).at(0).role, QStringLiteral("user"));
    }

    void autoCompactFollowsUpOnceWhenStillOver()
    {
        const QString longA = QStringLiteral("TURN-A") + QString(2200, QLatin1Char('a'));
        const QString longB = QStringLiteral("TURN-B") + QString(2200, QLatin1Char('b'));
        Fixture f([](int, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                      {
                          const QString blob = QJsonDocument(body).toJson(QJsonDocument::Compact);
                          if (blob.contains(QLatin1String("SUMMARY-ONE")))
                              return FakeOpenAi::text(QStringLiteral("SUMMARY-TWO"));
                          return FakeOpenAi::text(QStringLiteral("SUMMARY-ONE"));
                      }
                      FakeOpenAi::Reply r = FakeOpenAi::text(QStringLiteral("ok"));
                      r.usagePrompt = 400;
                      r.usageCompletion = 100;
                      return r;
                  });
        QVERIFY(f.ok);
        f.settings->setContextSize(512);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("one")));
        QVERIFY(f.say(longA));
        QVERIFY(f.say(longB));
        QVERIFY(waitFor([&]()
                        {
                            int n = 0;
                            for (const QJsonObject &req : f.ai.requests)
                            {
                                if (!req.value(QStringLiteral("stream")).toBool(true))
                                    ++n;
                            }
                            return n >= 2 && !f.chat->compacting()
                                   && f.chat->compactStatus().startsWith(QLatin1String("Compacted"));
                        }));
        QTest::qWait(100);
        QStringList compactUsers;
        for (const QJsonObject &req : f.ai.requests)
        {
            if (!req.value(QStringLiteral("stream")).toBool(true))
                compactUsers << userTexts(req).join(QLatin1Char('\n'));
        }
        QCOMPARE(compactUsers.size(), 2);
        QVERIFY(compactUsers.at(1).contains(QLatin1String("SUMMARY-ONE")));
        QVERIFY(compactUsers.at(1).contains(QLatin1String("TURN-A")));
        const auto stored = f.store.messages(f.chat->conversationId());
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QVERIFY(stored.at(0).content.contains(QLatin1String("SUMMARY-TWO")));
        QCOMPARE(stored.at(1).content, longB);
        bool sawA = false;
        for (const ChatMessage &m : stored)
        {
            if (m.content.contains(QLatin1String("TURN-A")))
                sawA = true;
        }
        QVERIFY(!sawA);
    }

    // -- Pre-send compaction: an over-window chat summarizes before the prompt goes out

    void preSendCompactHoldsThePromptUntilTheSummaryIsStored()
    {
        // The summary request is held so the test can prove the completion for
        // the new prompt does not leave before the summary is applied.
        Fixture f([](int, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::hold();
                      return FakeOpenAi::text(QStringLiteral("the reply"));
                  });
        QVERIFY(f.ok);
        f.settings->setContextSize(512);
        const QString conv = seedOverWindowChat(f);

        f.chat->setComposerText(QStringLiteral("the new prompt"));
        QVERIFY(f.chat->send());
        QVERIFY(f.chat->compacting());

        // The summary is the only request: it summarizes the older turns, so
        // the new prompt is not in it, and no completion has gone out.
        QVERIFY(waitFor([&]() { return f.ai.requests.size() == 1; }));
        QVERIFY(!f.ai.requests.at(0).value(QStringLiteral("stream")).toBool(true));
        QVERIFY(userTexts(f.ai.requests.at(0)).join(QLatin1Char('\n'))
                    .contains(QLatin1String("IMPORTED-OLD")));
        QTest::qWait(100);
        QCOMPARE(f.ai.requests.size(), 1);
        QVERIFY(!f.chat->streaming());

        f.ai.releaseHeld(QStringLiteral("SUMMARY-OF-EARLIER"));
        QVERIFY(waitFor([&]() { return f.ai.requests.size() == 2 && !f.chat->streaming(); }));

        // The completion for the prompt went out only after the summary was
        // stored: the summary leads the system prompt, the kept turns and the
        // new prompt are in the request.
        const QJsonObject &completion = f.ai.requests.at(1);
        QVERIFY(completion.value(QStringLiteral("stream")).toBool(true));
        QVERIFY(systemText(completion).contains(QLatin1String("SUMMARY-OF-EARLIER")));
        QCOMPARE(userTexts(completion),
                 (QStringList{QStringLiteral("second question"), QStringLiteral("the new prompt")}));

        const auto stored = f.store.messages(conv);
        QCOMPARE(stored.size(), 5);
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QVERIFY(stored.at(0).content.contains(QLatin1String("SUMMARY-OF-EARLIER")));
        bool sawPrompt = false;
        for (const Message &m : stored)
        {
            if (m.content == QLatin1String("the new prompt"))
                sawPrompt = true;
            QVERIFY(!m.content.contains(QLatin1String("IMPORTED-OLD")));
        }
        QVERIFY(sawPrompt);
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("the reply"));
    }

    void preSendCompactCutShortStillSendsThePrompt()
    {
        // The pre-send summary comes back cut short (finish_reason "length").
        // The reply for the prompt still goes out against the full history;
        // the automatic compaction that follows the reply then succeeds.
        Fixture f([](int i, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                      {
                          if (i > 0)
                              return FakeOpenAi::text(QStringLiteral("SUMMARY-OF-EARLIER"));
                          FakeOpenAi::Reply r = FakeOpenAi::text(QStringLiteral("PARTIAL-SUMMARY"));
                          r.finishReason = QStringLiteral("length");
                          return r;
                      }
                      return FakeOpenAi::text(QStringLiteral("the reply"));
                  });
        QVERIFY(f.ok);
        f.settings->setContextSize(512);
        const QString conv = seedOverWindowChat(f);

        f.chat->setComposerText(QStringLiteral("the new prompt"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.chat->compactStatus().contains(QLatin1String("cut short")); }));
        // The summary was not applied, but the prompt is not dropped either:
        // the completion goes out with every stored turn plus the new prompt.
        QVERIFY(waitFor([&]() { return f.ai.requests.size() >= 2; }));
        QVERIFY(f.ai.requests.at(1).value(QStringLiteral("stream")).toBool(true));
        const auto user = userTexts(f.ai.requests.at(1));
        QCOMPARE(user.size(), 3);
        QVERIFY(user.at(0).contains(QLatin1String("IMPORTED-OLD")));
        QCOMPARE(user.at(2), QStringLiteral("the new prompt"));

        // Once everything settles, the post-reply compaction has been applied.
        QVERIFY(waitFor([&]()
                        {
                            return f.ai.requests.size() == 3 && !f.chat->compacting()
                                   && !f.chat->streaming()
                                   && f.chat->compactStatus().startsWith(QLatin1String("Compacted"));
                        }));
        const auto stored = f.store.messages(conv);
        QCOMPARE(stored.size(), 5);
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        QVERIFY(stored.at(0).content.contains(QLatin1String("SUMMARY-OF-EARLIER")));
        bool sawPrompt = false;
        for (const Message &m : stored)
        {
            if (m.content == QLatin1String("the new prompt"))
                sawPrompt = true;
        }
        QVERIFY(sawPrompt);
    }

    void stoppingPreSendCompactDropsThePrompt()
    {
        Fixture f([](int, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::hold();
                      return FakeOpenAi::text(QStringLiteral("the reply"));
                  });
        QVERIFY(f.ok);
        f.settings->setContextSize(512);
        const QString conv = seedOverWindowChat(f);

        f.chat->setComposerText(QStringLiteral("the new prompt"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.ai.requests.size() == 1; }));
        f.chat->stop();
        QVERIFY(!f.chat->compacting());
        QCOMPARE(f.chat->compactStatus(), QStringLiteral("Compaction cancelled."));
        // Stopping ends the whole exchange: no completion goes out, and the
        // stored prompt stays without a reply.
        QTest::qWait(100);
        QCOMPARE(f.ai.requests.size(), 1);
        QVERIFY(!f.chat->streaming());
        QVERIFY(f.store.messages(conv).last().content == QLatin1String("the new prompt"));
    }

    void compactKeepsTheArtifactOnTheSummary()
    {
        Fixture f([](int i, const QJsonObject &body)
                  {
                      if (!body.value(QStringLiteral("stream")).toBool(true))
                          return FakeOpenAi::text(QStringLiteral("SUMMARY-OF-EARLIER"));
                      if (i == 0)
                          return FakeOpenAi::text(artifactReply(QStringLiteral("hello")));
                      return FakeOpenAi::text(QStringLiteral("later"));
                  });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("make a page")));
        QVERIFY(f.say(QStringLiteral("next")));
        const QString conv = f.chat->conversationId();
        QCOMPARE(f.store.artifactsForConversation(conv).size(), 1);
        f.chat->compact();
        QVERIFY(waitFor([&]()
                        {
                            return f.chat->compactStatus().startsWith(QLatin1String("Compacted"));
                        }));
        const auto stored = f.store.messages(conv);
        QCOMPARE(stored.at(0).role, QStringLiteral("system"));
        const auto arts = f.store.artifactsForConversation(conv);
        QCOMPARE(arts.size(), 1);
        QCOMPARE(arts.at(0).messageId, stored.at(0).id);
        QCOMPARE(arts.at(0).identifier, QStringLiteral("page"));
        QCOMPARE(arts.at(0).title, QStringLiteral("Page"));
        QCOMPARE(f.chat->artifacts()->rowCount(), 1);
        QCOMPARE(f.chat->artifactsForMessage(stored.at(0).id).size(), 1);
        bool named = false;
        for (const QJsonObject &req : f.ai.requests)
        {
            if (req.value(QStringLiteral("stream")).toBool(true))
                continue;
            const QString user = userTexts(req).join(QLatin1Char('\n'));
            if (user.contains(QLatin1String("Artifacts from the summarized turns"))
                && user.contains(QLatin1String("Page")) && user.contains(QLatin1String("(page)")))
            {
                named = true;
            }
        }
        QVERIFY(named);
    }

    // -- B3 (in the chat): a dying MCP server must not hang the tool round ------

    void toolServerExitingMidCallDoesNotHangTheChat()
    {
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("slow"));
                      return FakeOpenAi::text(QStringLiteral("recovered"));
                  },
                  QStringLiteral("exit 0"));
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("use the tool")));

        QCOMPARE(f.ai.requests.size(), 2);
        QVERIFY(f.roles().contains(QStringLiteral("tool")));
        QString toolText;
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.role == QLatin1String("tool"))
                toolText = m.content;
        }
        QVERIFY2(toolText.contains(QLatin1String("exited")), qPrintable(toolText));
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("recovered"));
    }

    void pickerLabelNamesTheServer()
    {
        // Same model name, same backend name, two hosts.
        QCOMPARE(modelPickerLabel(QStringLiteral("llama.cpp"),
                                  QStringLiteral("http://10.100.0.5:8080/v1"),
                                  QStringLiteral("qwen3")),
                 QStringLiteral("10.100.0.5:8080 · llama.cpp / qwen3"));
        QCOMPARE(modelPickerLabel(QStringLiteral("llama.cpp"),
                                  QStringLiteral("http://10.100.0.6:8080/v1"),
                                  QStringLiteral("qwen3")),
                 QStringLiteral("10.100.0.6:8080 · llama.cpp / qwen3"));
        // The name is the host: the port is enough, and the name is not repeated.
        QCOMPARE(modelPickerLabel(QStringLiteral("ghosthall"),
                                  QStringLiteral("http://ghosthall:8080/v1"),
                                  QStringLiteral("qwen3")),
                 QStringLiteral("ghosthall:8080 / qwen3"));
        QCOMPARE(modelPickerLabel(QStringLiteral("OpenAI"),
                                  QStringLiteral("https://api.openai.com/v1"),
                                  QStringLiteral("gpt-4o")),
                 QStringLiteral("api.openai.com · OpenAI / gpt-4o"));
        QCOMPARE(modelPickerLabel(QString(), QStringLiteral("http://127.0.0.1:11434/v1"),
                                  QStringLiteral("qwen3")),
                 QStringLiteral("127.0.0.1:11434 / qwen3"));
        QCOMPARE(modelPickerLabel(QStringLiteral("local"), QStringLiteral("http://[::1]:8080/v1"),
                                  QStringLiteral("qwen3")),
                 QStringLiteral("[::1]:8080 · local / qwen3"));
        // A name from the hosts file replaces the address. The port stays.
        QCOMPARE(modelPickerLabel(QStringLiteral("llama.cpp"),
                                  QStringLiteral("http://10.100.0.5:8080/v1"),
                                  QStringLiteral("qwen3"), QStringLiteral("ghosthall")),
                 QStringLiteral("ghosthall:8080 · llama.cpp / qwen3"));
        QCOMPARE(modelPickerLabel(QStringLiteral("ghosthall"),
                                  QStringLiteral("http://10.100.0.5:8080/v1"),
                                  QStringLiteral("qwen3"), QStringLiteral("ghosthall")),
                 QStringLiteral("ghosthall:8080 / qwen3"));
        const QString hosts = QStringLiteral(
            "# comment\n"
            "127.0.0.1 localhost\n"
            "10.100.0.5 ghosthall ghosthall.local\n"
            "::1 ip6-localhost\n"
            "0:0:0:0:0:0:0:1 also-localhost\n");
        QCOMPARE(hostnameFromHostsText(QStringLiteral("10.100.0.5"), hosts),
                 QStringLiteral("ghosthall"));
        QCOMPARE(hostnameFromHostsText(QStringLiteral("127.0.0.1"), hosts),
                 QStringLiteral("localhost"));
        QCOMPARE(hostnameFromHostsText(QStringLiteral("::1"), hosts),
                 QStringLiteral("ip6-localhost"));
        QCOMPARE(hostnameFromHostsText(QStringLiteral("ghosthall"), hosts), QString());
        QCOMPARE(hostnameFromHostsText(QStringLiteral("10.100.0.9"), hosts), QString());
        const QString fromFile = hostnameFromHostsFile(QStringLiteral("127.0.0.1"));
        if (!fromFile.isEmpty())
            QVERIFY(QHostAddress(fromFile).isNull());

        Fixture f(numbered);
        QVERIFY(f.ok);
        const QModelIndex ix = f.settings->models()->index(0, 0);
        const QString label = f.settings->models()->data(ix, ModelListModel::LabelRole).toString();
        const QUrl url(f.settings->currentBaseUrl());
        const QString named = hostnameFromHostsFile(url.host());
        const QString shown = named.isEmpty() ? url.host() : named;
        QVERIFY(label.startsWith(shown + QLatin1Char(':') + QString::number(url.port())));
        QVERIFY(label.contains(QStringLiteral("Fake")));
        QVERIFY(label.endsWith(QStringLiteral(" / ") + f.settings->currentModel()));
        QCOMPARE(f.settings->currentPickerLabel(), label);
    }

    // -- Models hidden from the picker ---------------------------------------------

    static QStringList pickerNames(SettingsController &s)
    {
        QStringList out;
        QAbstractItemModel *m = s.pickerModels();
        for (int i = 0; i < m->rowCount(); ++i)
            out << m->index(i, 0).data(ModelListModel::NameRole).toString();
        return out;
    }

    void hiddenModelsAreLeftOutOfThePicker()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        const QString backend = s.currentBackendId();
        f.ai.modelIds = {QStringLiteral("test-model"), QStringLiteral("other-model"), QStringLiteral("third-model")};
        s.refreshModels();
        QVERIFY(waitFor([&]() { return !s.loadingModels() && s.models()->rowCount() == 3; }));
        QCOMPARE(pickerNames(s), (QStringList{QStringLiteral("test-model"), QStringLiteral("other-model"), QStringLiteral("third-model")}));
        QCOMPARE(s.currentModel(), QStringLiteral("test-model"));

        // Hidden: gone from the picker, still listed in Settings, and remembered.
        s.setModelHidden(backend, QStringLiteral("other-model"), true);
        QCOMPARE(pickerNames(s), (QStringList{QStringLiteral("test-model"), QStringLiteral("third-model")}));
        QCOMPARE(s.models()->rowCount(), 3);
        QVERIFY(s.models()->at(1).hidden);
        QCOMPARE(s.currentModel(), QStringLiteral("test-model")); // not the one in use: nothing moves
        {
            SettingsController again(&f.store, &f.client);
            QVERIFY(waitFor([&]() { return !again.loadingModels() && again.models()->rowCount() == 3; }));
            QCOMPARE(pickerNames(again), (QStringList{QStringLiteral("test-model"), QStringLiteral("third-model")}));
        }

        // Picker rows map to the right models although one in between is missing.
        s.selectPickerIndex(1);
        QCOMPARE(s.currentModel(), QStringLiteral("third-model"));
        QCOMPARE(s.currentPickerIndex(), 1);
        QCOMPARE(s.currentModelIndex(), 2);

        // Hiding the model in use moves to the first one the picker still offers.
        s.setModelHidden(backend, QStringLiteral("test-model"), true);
        QCOMPARE(s.currentModel(), QStringLiteral("third-model"));
        s.setModelHidden(backend, QStringLiteral("third-model"), true);
        QVERIFY(pickerNames(s).isEmpty());
        QCOMPARE(s.currentModel(), QStringLiteral("third-model")); // nothing left to move to
        QCOMPARE(s.currentPickerIndex(), -1);

        // Shown again.
        for (const QString &m : {QStringLiteral("test-model"), QStringLiteral("other-model"), QStringLiteral("third-model")})
            s.setModelHidden(backend, m, false);
        QCOMPARE(pickerNames(s).size(), 3);
        QVERIFY(!s.modelHidden(backend, QStringLiteral("other-model")));
        s.selectPickerIndex(0);
    }

    void aChatDoesNotSwitchToAHiddenModel()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        const QString backend = s.currentBackendId();
        f.ai.modelIds = {QStringLiteral("test-model"), QStringLiteral("other-model")};
        s.refreshModels();
        QVERIFY(waitFor([&]() { return !s.loadingModels() && s.models()->rowCount() == 2; }));

        // A chat held with other-model.
        s.selectPickerIndex(1);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        const QString chatId = f.chat->conversationId();
        QVERIFY(!chatId.isEmpty());
        s.selectPickerIndex(0);

        // Opening it again switches to its model, as before...
        f.chat->newChat();
        f.chat->openConversation(chatId);
        QCOMPARE(s.currentModel(), QStringLiteral("other-model"));

        // ...but not once that model is hidden.
        s.setModelHidden(backend, QStringLiteral("other-model"), true);
        QCOMPARE(s.currentModel(), QStringLiteral("test-model"));
        f.chat->newChat();
        f.chat->openConversation(chatId);
        QCOMPARE(s.currentModel(), QStringLiteral("test-model"));
        QVERIFY(f.say(QStringLiteral("carry on")));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("model")).toString(), QStringLiteral("test-model"));
        s.setModelHidden(backend, QStringLiteral("other-model"), false);
    }

    void startupSettlesOnAModelThePickerOffers()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        const QString backend = f.settings->currentBackendId();
        f.ai.modelIds = {QStringLiteral("test-model"), QStringLiteral("other-model")};
        f.settings->setModelHidden(backend, QStringLiteral("test-model"), true);
        QCOMPARE(f.settings->currentModel(), QStringLiteral("test-model")); // and that is what is saved
        SettingsController again(&f.store, &f.client);
        QVERIFY(waitFor([&]() { return !again.loadingModels() && again.currentModel() == QStringLiteral("other-model"); }));
        again.setModelHidden(backend, QStringLiteral("test-model"), false);
        again.selectPickerIndex(0);
    }

    // -- Ollama's refusals are explained ------------------------------------------

    void aToolsRefusalSaysWhatToChange()
    {
        Fixture f([](int, const QJsonObject &)
                  { return FakeOpenAi::Reply{FakeOpenAi::Fail, QStringLiteral("test-model does not support tools"), {}, {}}; });
        QVERIFY(f.ok);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        const QString e = f.chat->errorBanner();
        QVERIFY2(e.startsWith(QLatin1String("Fake turned the request down because the chat template it uses for test-model "
                                            "has no tool support")),
                 qPrintable(e));
        QVERIFY(e.contains(QLatin1String("\n(Fake said: test-model does not support tools")));
    }

    // -- Ollama's own API ---------------------------------------------------------

    void anOllamaBackendIsSentTheContextSize()
    {
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("load_skill"), QStringLiteral("{\"name\":\"nope\"}"));
                      return FakeOpenAi::text(QStringLiteral("all done here"));
                  });
        QVERIFY(f.ok);
        f.ai.ollama = true;
        SettingsController &s = *f.settings;
        s.refreshModels(); // detection runs with the model list
        QVERIFY(waitFor([&]() { return s.backendIsOllama(s.currentBackendId()); }));
        s.setModelContextFromText(s.currentBackendId(), QStringLiteral("test-model"), QStringLiteral("64k"));
        QSignalSpy usage(&f.client, &OpenAiClient::usage);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));

        QCOMPARE(f.ai.paths, (QStringList{QStringLiteral("/api/chat"), QStringLiteral("/api/chat")}));
        const QJsonObject first = f.ai.requests.first();
        QCOMPARE(first.value(QStringLiteral("options")).toObject().value(QStringLiteral("num_ctx")).toInt(), 65536);
        QVERIFY(!first.contains(QStringLiteral("reasoning_effort"))); // an OpenAI field, not sent here
        QCOMPARE(first.value(QStringLiteral("think")), QJsonValue(false));

        // The tool call came back whole and ran; its result went back with the tool's name.
        const QJsonArray second = f.ai.requests.at(1).value(QStringLiteral("messages")).toArray();
        QJsonObject assistant, tool;
        for (const QJsonValue &v : second)
        {
            const QJsonObject m = v.toObject();
            if (m.value(QStringLiteral("role")).toString() == QLatin1String("assistant"))
                assistant = m;
            if (m.value(QStringLiteral("role")).toString() == QLatin1String("tool"))
                tool = m;
        }
        const QJsonObject call = assistant.value(QStringLiteral("tool_calls")).toArray().at(0).toObject();
        QCOMPARE(call.value(QStringLiteral("function")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("load_skill"));
        QCOMPARE(call.value(QStringLiteral("function")).toObject().value(QStringLiteral("arguments")).toObject().value(QStringLiteral("name")).toString(),
                 QStringLiteral("nope")); // an object, not a JSON string
        QCOMPARE(tool.value(QStringLiteral("tool_name")).toString(), QStringLiteral("load_skill"));
        QCOMPARE(tool.value(QStringLiteral("tool_call_id")).toString(), QStringLiteral("call_n1"));

        // The streamed text, joined, and the token counts from the last line.
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("all done here"));
        QVERIFY(!usage.isEmpty());
        QCOMPARE(usage.last(), (QList<QVariant>{120, 7, 127}));
        s.setModelContextFromText(s.currentBackendId(), QStringLiteral("test-model"), QStringLiteral("256k"));
    }

    void anOllamaRefusalIsExplainedToo()
    {
        Fixture f([](int, const QJsonObject &)
                  { return FakeOpenAi::Reply{FakeOpenAi::Fail, QStringLiteral("test-model does not support tools"), {}, {}}; });
        QVERIFY(f.ok);
        f.ai.ollama = true;
        f.settings->refreshModels();
        QVERIFY(waitFor([&]() { return f.settings->backendIsOllama(f.settings->currentBackendId()); }));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        QCOMPARE(f.ai.paths, QStringList{QStringLiteral("/api/chat")});
        QVERIFY2(f.chat->errorBanner().contains(QLatin1String("has no tool support")), qPrintable(f.chat->errorBanner()));
    }

    void otherServersStayOnTheOpenAiRoute()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        f.settings->refreshModels();
        QVERIFY(waitFor([&]() { return !f.settings->loadingModels(); }));
        QTest::qWait(200); // the /api/version 404 has come back
        QVERIFY(!f.settings->backendIsOllama(f.settings->currentBackendId()));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        QCOMPARE(f.ai.paths, QStringList{QStringLiteral("/v1/chat/completions")});
    }

    void compactionUsesOllamasApiToo()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("the summary")); });
        QVERIFY(f.ok);
        f.ai.ollama = true;
        f.settings->refreshModels();
        QVERIFY(waitFor([&]() { return f.settings->backendIsOllama(f.settings->currentBackendId()); }));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("one")));
        QVERIFY(f.say(QStringLiteral("two")));
        QVERIFY(f.say(QStringLiteral("three")));
        const int before = f.ai.requests.size();
        f.chat->compact();
        QVERIFY(waitFor([&]() { return !f.chat->compacting(); }));
        QVERIFY(f.ai.requests.size() > before);
        QCOMPARE(f.ai.paths.last(), QStringLiteral("/api/chat"));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("stream")).toBool(true), false);
        QVERIFY(f.ai.requests.last().value(QStringLiteral("options")).toObject().contains(QStringLiteral("num_ctx")));
    }

    // -- The free-slot offer --------------------------------------------------------

    void noSlotProbeWhenThePreferenceIsOff()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("ok")); });
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        // The QSettings file is shared by every test here, so put the default
        // back: the preference is on by default.
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setSuggestFreeBackend(true);
            }
        } reset{s};
        s.setSuggestFreeBackend(false);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        QCOMPARE(f.ai.slotRequests, 0);
        QCOMPARE(f.ai.paths, QStringList{QStringLiteral("/v1/chat/completions")});
    }

    void anOllamaBackendIsNeverProbed()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("ok")); });
        QVERIFY(f.ok);
        f.settings->setSuggestFreeBackend(true);
        f.ai.ollama = true;
        f.settings->refreshModels();
        QVERIFY(waitFor([&]() { return f.settings->backendIsOllama(f.settings->currentBackendId()); }));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hi")));
        QCOMPARE(f.ai.slotRequests, 0);
        QCOMPARE(f.ai.paths, QStringList{QStringLiteral("/api/chat")});
    }

    void aBusyServerOffersAFreeOneAndTheChatStaysThere()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("first")); },
                  {},
                  [](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("second")); });
        QVERIFY(f.ok);
        f.settings->setSuggestFreeBackend(true);
        f.ai.slotStatus = 503;
        const QString secondId = f.store.backends()[1].id;
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("hi"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.chat->backendSuggestOpen(); }));
        QCOMPARE(f.ai.slotRequests, 1);
        QCOMPARE(f.ai2->slotRequests, 1);
        QCOMPARE(f.chat->backendSuggestOptions().size(), 1);
        const QVariantMap opt = f.chat->backendSuggestOptions()[0].toMap();
        QCOMPARE(opt.value(QStringLiteral("backendId")).toString(), secondId);
        QVERIFY(opt.value(QStringLiteral("label")).toString().contains(f.store.backend(secondId).name));
        f.chat->chooseBackendSuggestion(secondId);
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));
        QCOMPARE(f.ai.requests.size(), 0);
        QCOMPARE(f.ai2->requests.size(), 1);
        QCOMPARE(f.settings->currentBackendId(), secondId);
        // The chat keeps the server it was moved to.
        QVERIFY(waitFor([&]() { return f.store.conversation(f.chat->conversationId()).backendId == secondId; }));
    }

    void dismissingTheOfferSendsOnTheBusyServer()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("first")); },
                  {},
                  [](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("second")); });
        QVERIFY(f.ok);
        f.settings->setSuggestFreeBackend(true);
        f.ai.slotStatus = 503;
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("hi"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.chat->backendSuggestOpen(); }));
        f.chat->dismissBackendSuggestion();
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));
        QVERIFY(!f.chat->backendSuggestOpen());
        QCOMPARE(f.ai.requests.size(), 1); // queued on the busy server, which answers
        QCOMPARE(f.ai2->requests.size(), 0);
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("first"));
    }

    void aServerWithoutSlotSupportSendsAsToday()
    {
        Fixture f([](int, const QJsonObject &) { return FakeOpenAi::text(QStringLiteral("ok")); });
        QVERIFY(f.ok);
        f.settings->setSuggestFreeBackend(true);
        f.ai.slotStatus = 501;
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("hi"));
        QVERIFY(f.chat->send());
        QVERIFY(waitFor([&]() { return f.ai.requests.size() == 1 && !f.chat->streaming(); }));
        QCOMPARE(f.ai.slotRequests, 1);
        QVERIFY(!f.chat->backendSuggestOpen());
        QCOMPARE(f.ai.paths, QStringList{QStringLiteral("/v1/chat/completions")});
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("ok"));
    }

    // -- Commands and skills ------------------------------------------------------

    void commandsAreOffUntilTurnedOn()
    {
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("run_command"), commandArgs(QStringLiteral("echo hi")));
                      return FakeOpenAi::text(QStringLiteral("done"));
                  });
        QVERIFY(f.ok);
        ToolsOn on(*f.settings, false);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("run something")));
        QVERIFY(!toolNames(f.ai.requests.first()).contains(QStringLiteral("run_command")));
        QVERIFY(toolNames(f.ai.requests.first()).contains(QStringLiteral("web_fetch")));
        QVERIFY(!f.chat->permissionOpen()); // not even asked
        QVERIFY2(lastToolText(f).contains(QLatin1String("Running commands is turned off")), qPrintable(lastToolText(f)));
    }

    void eachCommandIsApprovedFirst()
    {
        if (!QFile::exists(QStringLiteral("/bin/sh")))
            QSKIP("needs a POSIX shell");
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("run_command"), commandArgs(QStringLiteral("echo one")));
                      if (i == 1)
                          return FakeOpenAi::toolCall(QStringLiteral("run_command"), commandArgs(QStringLiteral("echo two")));
                      if (i == 2)
                          return FakeOpenAi::toolCall(QStringLiteral("run_command"), commandArgs(QStringLiteral("echo three")));
                      if (i == 3)
                          return FakeOpenAi::toolCall(QStringLiteral("run_command"), commandArgs(QStringLiteral("echo four")));
                      return FakeOpenAi::text(QStringLiteral("done"));
                  });
        QVERIFY(f.ok);
        ToolsOn on(*f.settings, true);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("run things"));
        f.chat->send();

        // Asked, with the command shown; nothing has run yet.
        QVERIFY(waitFor([&]() { return f.chat->permissionOpen(); }));
        QVERIFY(toolNames(f.ai.requests.first()).contains(QStringLiteral("run_command")));
        QCOMPARE(f.chat->permissionKind(), QStringLiteral("shell"));
        QCOMPARE(f.chat->permissionArgs(), QStringLiteral("echo one"));
        QVERIFY(!f.roles().contains(QStringLiteral("tool")));

        // "Once" runs this one only: the next command asks again.
        f.chat->resolvePermission(QStringLiteral("once"));
        QVERIFY(waitFor([&]() { return f.chat->permissionOpen(); }));
        QVERIFY2(lastToolText(f).contains(QLatin1String("one\n[exit code 0]")), qPrintable(lastToolText(f)));
        QCOMPARE(f.chat->permissionArgs(), QStringLiteral("echo two"));

        // Denied: not run, and the model is told.
        f.chat->resolvePermission(QStringLiteral("deny"));
        QVERIFY(waitFor([&]() { return f.chat->permissionOpen(); }));
        QCOMPARE(lastToolText(f), QStringLiteral("User denied tool call"));
        QCOMPARE(f.chat->permissionArgs(), QStringLiteral("echo three"));

        // "This chat" covers the rest of the chat without asking.
        f.chat->resolvePermission(QStringLiteral("chat"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));
        QVERIFY(!f.chat->permissionOpen());
        QStringList outputs;
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.role == QLatin1String("tool"))
                outputs << m.content;
        }
        QCOMPARE(outputs.size(), 4);
        QVERIFY(outputs.at(2).contains(QLatin1String("three\n[exit code 0]")));
        QVERIFY(outputs.at(3).contains(QLatin1String("four\n[exit code 0]")));
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("done"));

        // A new chat asks again: commands are never allowed for good.
        f.chat->newChat();
        f.ai.requests.clear();
        f.chat->setComposerText(QStringLiteral("again"));
        f.chat->send(); // the fake starts over: "echo one" again
        QVERIFY(waitFor([&]() { return f.chat->permissionOpen(); }));
        QCOMPARE(f.chat->permissionArgs(), QStringLiteral("echo one"));
        f.chat->stop();
        QVERIFY(!f.chat->permissionOpen());
    }

    void stoppingKillsARunningCommand()
    {
        if (!QFile::exists(QStringLiteral("/bin/sh")))
            QSKIP("needs a POSIX shell");
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("run_command"),
                                                      commandArgs(QStringLiteral("echo $$ > \"$SHAMMY_TEST_PIDFILE\"; sleep 30")));
                      return FakeOpenAi::text(QStringLiteral("late"));
                  });
        QVERIFY(f.ok);
        QTemporaryDir dir;
        const QString pidFile = dir.filePath(QStringLiteral("pid"));
        qputenv("SHAMMY_TEST_PIDFILE", pidFile.toUtf8());
        ToolsOn on(*f.settings, true);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("wait"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return f.chat->permissionOpen(); }));
        f.chat->resolvePermission(QStringLiteral("once"));
        QVERIFY(waitFor([&]() { return QFileInfo(pidFile).size() > 0; }));
        QFile pf(pidFile);
        QVERIFY(pf.open(QIODevice::ReadOnly));
        const pid_t pid = pf.readAll().trimmed().toInt();
        QVERIFY(pid > 0);
        QVERIFY(::kill(pid, 0) == 0); // running
        QElapsedTimer t;
        t.start();
        f.chat->stop();
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }, 3000));
        QVERIFY(t.elapsed() < 3000);
        QTest::qWait(200);
        QCOMPARE(f.ai.requests.size(), 1); // no reply was asked for afterwards
        QVERIFY(waitFor([&]() { return ::kill(pid, 0) != 0; }, 3000)); // and the command is gone
        qunsetenv("SHAMMY_TEST_PIDFILE");
    }

    void skillsAreListedAndLoaded()
    {
        QTemporaryDir cfg;
        QVERIFY(cfg.isValid());
        QDir().mkpath(cfg.filePath(QStringLiteral("shammy/skills/greeter")));
        QFile skill(cfg.filePath(QStringLiteral("shammy/skills/greeter/SKILL.md")));
        QVERIFY(skill.open(QIODevice::WriteOnly));
        skill.write("---\nname: greeter\ndescription: How to greet the user properly.\n---\nAlways say ahoy.\n");
        skill.close();
        const QByteArray oldXdg = qgetenv("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", cfg.path().toUtf8());
        struct Restore
        {
            QByteArray v;
            ~Restore()
            {
                if (v.isEmpty())
                    qunsetenv("XDG_CONFIG_HOME");
                else
                    qputenv("XDG_CONFIG_HOME", v);
            }
        } restore{oldXdg};

        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("load_skill"), QStringLiteral("{\"name\":\"greeter\"}"));
                      return FakeOpenAi::text(QStringLiteral("ahoy"));
                  });
        QVERIFY(f.ok);
        {
            ToolsOn on(*f.settings, false);
            f.chat->newChat();
            QVERIFY(f.say(QStringLiteral("hello")));
            const QString sys = systemText(f.ai.requests.first());
            QVERIFY2(sys.contains(QLatin1String("- greeter: How to greet the user properly.")), qPrintable(sys.right(500)));
            QVERIFY(!sys.contains(QLatin1String("Always say ahoy"))); // loaded only when asked for
            QVERIFY(sys.contains(QLatin1String("Running commands is turned off")));
            QVERIFY(toolNames(f.ai.requests.first()).contains(QStringLiteral("load_skill")));
            QVERIFY2(lastToolText(f).contains(QLatin1String("Skill: greeter")), qPrintable(lastToolText(f)));
            QVERIFY(lastToolText(f).contains(QLatin1String("Always say ahoy.")));
            QVERIFY(!f.chat->permissionOpen()); // reading a skill needs no approval
        }
        // A model without Tools cannot load a skill, so none are listed.
        f.settings->setModelTools(false);
        f.ai.requests.clear();
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello again")));
        QVERIFY(!systemText(f.ai.requests.first()).contains(QLatin1String("greeter")));
        QVERIFY(!toolNames(f.ai.requests.first()).contains(QStringLiteral("load_skill")));
        f.settings->resetModelCapsFor(f.settings->currentBackendId(), f.settings->currentModel());
    }

    // -- Image generation tool ----------------------------------------------------

    void imageGenToolIsOfferedWhenReady()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(true);
                s.resetModelCapsFor(s.currentBackendId(), s.currentModel());
            }
        } reset{s};

        ToolsOn on(*f.settings, false);
        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        s.setImageGenToken(QStringLiteral("secret"));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        QVERIFY(toolNames(f.ai.requests.first()).contains(QStringLiteral("generate_image")));
    }

    void imageGenToolNotOfferedWithEmptyUrl()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(true);
                s.resetModelCapsFor(s.currentBackendId(), s.currentModel());
            }
        } reset{s};

        ToolsOn on(*f.settings, false);
        s.setImageGenToken(QStringLiteral("secret"));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        QVERIFY(!toolNames(f.ai.requests.first()).contains(QStringLiteral("generate_image")));
    }

    void imageGenToolNotOfferedWithEmptyToken()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(true);
                s.resetModelCapsFor(s.currentBackendId(), s.currentModel());
            }
        } reset{s};

        ToolsOn on(*f.settings, false);
        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        QVERIFY(!toolNames(f.ai.requests.first()).contains(QStringLiteral("generate_image")));
    }

    void imageGenToolNotOfferedWhenToolsOff()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(true);
                s.resetModelCapsFor(s.currentBackendId(), s.currentModel());
            }
        } reset{s};

        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        s.setImageGenToken(QStringLiteral("secret"));
        s.setModelTools(false);
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        QVERIFY(!toolNames(f.ai.requests.first()).contains(QStringLiteral("generate_image")));
    }

    // -- Project files are sized to the model's context window -------------------

    void projectFilesInThePromptFitTheModelsContext()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        const QString backend = f.settings->currentBackendId();
        // The context size is stored in the QSettings file every test here shares.
        struct Reset
        {
            SettingsController &s;
            QString backend;
            ~Reset() { s.setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("16k")); }
        } reset{*f.settings, backend};

        f.projects->createProject(QStringLiteral("Prompt size"));
        const QString projectId = f.projects->currentProjectId();
        // Delete the project (and so its files) even if a check below fails.
        struct DeleteProject
        {
            ProjectController &p;
            QString id;
            ~DeleteProject() { p.deleteProject(id); }
        } cleanup{*f.projects, projectId};
        for (const char *name : {"a.txt", "b.txt", "c.txt"})
            f.projects->addFileFromContent(QString::fromLatin1(name), QByteArray(20000, name[0]));

        // A 16K window: the three 20 KB files do not all fit in 40% of it.
        f.settings->setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("16k"));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        const QString small = systemText(f.ai.requests.last());
        QVERIFY2(small.contains(QLatin1String("left out to fit the context window")), qPrintable(small.left(400)));
        QVERIFY2(small.toUtf8().size() < 30000, qPrintable(QString::number(small.toUtf8().size())));
        QVERIFY(small.contains(QLatin1String("## a.txt")));
        QVERIFY(!small.contains(QLatin1String("## c.txt")));

        // A 256K window takes all of it.
        f.settings->setModelContextFromText(backend, QStringLiteral("test-model"), QStringLiteral("256k"));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello again")));
        const QString big = systemText(f.ai.requests.last());
        QVERIFY(!big.contains(QLatin1String("left out")));
        QVERIFY(big.contains(QLatin1String("## a.txt")));
        QVERIFY(big.contains(QLatin1String("## b.txt")));
        QVERIFY(big.contains(QLatin1String("## c.txt")));
        QVERIFY(big.toUtf8().size() > 60000);

        f.projects->deleteProject(projectId); // and its files go with it
        QVERIFY(!QFileInfo::exists(ProjectController::projectsRoot() + QLatin1Char('/') + projectId));
        cleanup.id.clear(); // already gone
    }

    // -- Stop cancels a web fetch that is still downloading ---------------------

    void stopCancelsAWebFetchInFlight()
    {
        HoldServer hold;
        QVERIFY(hold.listen());
        const QString url = QStringLiteral("http://127.0.0.1:%1/page").arg(hold.port());
        Fixture f([url](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("web_fetch"),
                                                      QStringLiteral("{\"url\":\"%1\"}").arg(url));
                      return FakeOpenAi::text(QStringLiteral("carried on"));
                  });
        QVERIFY(f.ok);
        // Let the fetcher reach the local server (loopback is refused by default).
        f.chat->webSearch()->setAddressPolicy(
            [](const QHostAddress &a) { return a.isLoopback() || WebSearch::addressAllowed(a); });

        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("read that page"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return hold.connections == 1; }));
        QVERIFY(f.chat->streaming());
        QCOMPARE(hold.disconnections, 0);

        f.chat->stop();
        QVERIFY(!f.chat->streaming());
        // The download was abandoned, not left running until the stall timeout.
        QVERIFY(waitFor([&]() { return hold.disconnections == 1; }, 2000));
        QVERIFY(!f.roles().contains(QStringLiteral("tool")));

        // The chat is usable afterwards.
        QVERIFY(f.say(QStringLiteral("hello again")));
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("carried on"));
    }

    // -- B4: a tool result that outlives its generation is dropped --------------

    void staleToolResultDoesNotDisturbTheNextReply()
    {
        // Request 0 asks for the slow tool; request 1 (the next message) is held
        // open; request 2 must never happen.
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("slow"));
                      if (i == 1)
                          return FakeOpenAi::hold();
                      return FakeOpenAi::text(QStringLiteral("unexpected"));
                  },
                  // Wait for the test's signal, then reply.
                  QStringLiteral("while [ ! -f \"$GO\" ]; do sleep 0.02; done; "
                                 "id=$(printf '%s' \"$call\" | sed 's/.*\"id\":\\([0-9]*\\).*/\\1/'); "
                                 "printf '{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"LATE\"}]}}\\n' \"$id\"; "
                                 "exec sleep 30"));
        QVERIFY(f.ok);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("use the tool"));
        f.chat->send();
        // The tool call has been dispatched once the assistant message carries it.
        QVERIFY(waitFor([&]() { return !f.chat->messages()->all().isEmpty()
                                    && !f.chat->messages()->all().last().toolCallsJson.isEmpty(); }));

        f.chat->stop();
        QVERIFY(!f.chat->streaming());

        f.chat->setComposerText(QStringLiteral("second message"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return f.ai.requests.size() == 2; }));
        QVERIFY(f.chat->streaming());

        // Now the abandoned tool call finally answers.
        QFile go(f.goFile);
        QVERIFY(go.open(QIODevice::WriteOnly));
        go.close();
        QTest::qWait(700);

        // It must not have been folded into the new reply or restarted the stream.
        QCOMPARE(f.ai.requests.size(), 2);
        QVERIFY(f.chat->streaming());
        QVERIFY(!f.roles().contains(QStringLiteral("tool")));

        f.ai.releaseHeld(QStringLiteral("final answer"));
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));
        QCOMPARE(f.ai.requests.size(), 2);
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("final answer"));
        QVERIFY(!f.roles().contains(QStringLiteral("tool")));
    }

    // -- image generation settings ------------------------------------------------

    void imageGenSettingsLoadAndSave()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        // The QSettings file is shared by every test here, so restore defaults.
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
            }
        } reset{s};

        // Verify defaults are empty.
        QCOMPARE(s.imageGenUrl(), QString{});
        QCOMPARE(s.imageGenToken(), QString{});
        QVERIFY(!s.imageGenReady());

        // Set values and verify they are stored and read back.
        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        s.setImageGenToken(QStringLiteral("secret-token"));
        QCOMPARE(s.imageGenUrl(), QStringLiteral("http://10.100.0.2:8189"));
        QCOMPARE(s.imageGenToken(), QStringLiteral("secret-token"));
        QVERIFY(s.imageGenReady());

        // Changing one does not affect the other; clearing url makes it not ready.
        s.setImageGenUrl({});
        QVERIFY(!s.imageGenReady());
        QCOMPARE(s.imageGenUrl(), QString{});
        QCOMPARE(s.imageGenToken(), QStringLiteral("secret-token"));
    }

    void imageGenReadyEmptyToken()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
            }
        } reset{s};

        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        s.setImageGenToken(QStringLiteral("tok"));
        QVERIFY(s.imageGenReady());

        // Empty token also makes it not ready.
        s.setImageGenToken({});
        QVERIFY(!s.imageGenReady());
    }

    void imageGenReadyWhitespaceIsNotReady()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
            }
        } reset{s};

        // Trimming: whitespace-only values are treated as empty.
        s.setImageGenUrl(QStringLiteral("   "));
        QVERIFY(!s.imageGenReady());
        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        s.setImageGenToken(QStringLiteral("  "));
        QVERIFY(!s.imageGenReady());
    }

    void imageGenSettingsChangedEmitPattern()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
            }
        } reset{s};

        QSignalSpy spy(&s, &SettingsController::imageGenSettingsChanged);

        // Setting to the same default value must not emit a signal.
        s.setImageGenUrl({});
        s.setImageGenToken({});
        QCOMPARE(spy.count(), 0);

        // Setting a non-default value must emit exactly once.
        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        QCOMPARE(spy.count(), 1);
        s.setImageGenToken(QStringLiteral("tok"));
        QCOMPARE(spy.count(), 2);

        // Setting to empty (different from current) must also emit.
        s.setImageGenUrl({});
        QCOMPARE(spy.count(), 3);
    }

    void tokensPerSecondReadsOutputOverTime()
    {
        QCOMPARE(formatTokensPerSecond(0, 1000), QString());
        QCOMPARE(formatTokensPerSecond(40, 200), QString());
        QCOMPARE(formatTokensPerSecond(40, 1000), QStringLiteral("40 tps"));
        QCOMPARE(formatTokensPerSecond(5, 1000), QStringLiteral("5.0 tps"));
        QCOMPARE(formatTokensPerSecond(25, 500), QStringLiteral("50 tps"));
        QCOMPARE(formatTokensPerSecond(96, 10000), QStringLiteral("9.6 tps"));
    }

    // -- image generation tool loop -------------------------------------------------

    void generateImageRunsTheFullToolLoop()
    {
        if (!QFile::exists(QStringLiteral("/bin/sh")))
            QSKIP("needs /bin/sh to fake an MCP server");
        {
            QTcpServer probe;
            if (!probe.listen(QHostAddress::LocalHost, 0))
                QSKIP("needs loopback networking");
        }

        // Fake image server responds: 202 on submit, then queued -> running -> succeeded.
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QByteArray png = makeOnePixelPng();
        imgSrv.imageBytes = png;
        const QString jobId = QStringLiteral("j_12345678_000001_abcd");
        // Submit: 202 with job object.
        const QJsonObject submitResp{
            {QStringLiteral("id"), jobId},
            {QStringLiteral("object"), QStringLiteral("zimage.job")},
            {QStringLiteral("status"), QStringLiteral("queued")},
            {QStringLiteral("model"), QStringLiteral("zimage-scene")},
            {QStringLiteral("queue_position"), 0},
            {QStringLiteral("estimate_s"), 0},
        };
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, QJsonDocument(submitResp).toJson(QJsonDocument::Compact)};

        // Poll: queued -> running -> succeeded.
        const QString pollPath = QStringLiteral("/v1/jobs/") + jobId;
        imgSrv.pollResponses[pollPath] = {
            // 1st poll: queued.
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("queued")},
                {QStringLiteral("queue_position"), 1},
                {QStringLiteral("estimate_s"), 120},
                {QStringLiteral("progress"),
                 QJsonObject{{"stage", "encode"}, {"percent", 0.0}}}}}.toJson(QJsonDocument::Compact),
            // 2nd poll: running.
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("running")},
                {QStringLiteral("queue_position"), 0},
                {QStringLiteral("estimate_s"), 45},
                {QStringLiteral("progress"),
                 QJsonObject{{"stage", "sampling"}, {"percent", 50.0}}}}}.toJson(QJsonDocument::Compact),
            // 3rd poll: succeeded.
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("succeeded")},
                {QStringLiteral("queue_position"), 0},
                {QStringLiteral("estimate_s"), 0},
                {QStringLiteral("result"),
                 QJsonObject{
                     {QStringLiteral("width"), 1024},
                     {QStringLiteral("height"), 1024},
                     {QStringLiteral("seed"), 42},
                     {QStringLiteral("preset"), QStringLiteral("zimage-scene")}}}}}.toJson(QJsonDocument::Compact)};

        // Fake OpenAI server: first call returns generate_image tool call,
        // second call returns plain text.
        int aiCallCount = 0;
        Fixture f([&](int i, const QJsonObject &)
                  {
                      ++aiCallCount;
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                      genImageArgs(QStringLiteral("a cat sitting on a wall")));
                      return FakeOpenAi::text(QStringLiteral("here is your cat image"));
                  });
        QVERIFY(f.ok);

        // Enable image generation in settings.
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(false);
            }
        } reset{s};
        s.setImageGenUrl(imgSrv.url(QStringLiteral("/")));
        s.setImageGenToken(QStringLiteral("test-token"));
        s.setModelTools(true);

        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("draw a cat")));

        // The model should have been called twice: tool call + text reply.
        QCOMPARE(aiCallCount, 2);

        // Check the tool message content matches the exact format.
        QString lastToolContent;
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.role == QLatin1String("tool")
                && m.content.contains(QStringLiteral("job_id:")))
            {
                lastToolContent = m.content;
            }
        }
        QVERIFY(!lastToolContent.isEmpty());
        QVERIFY2(lastToolContent.startsWith(QStringLiteral("[generate_image]\n")), qPrintable(lastToolContent));
        QVERIFY(lastToolContent.contains(
            QStringLiteral("Image generated and shown to the user. job_id: j_12345678_000001_abcd; "
                           "preset: zimage-scene; size: 1024x1024; seed: 42. "
                           "You have not seen the image.")));

        // Verify the PNG and JSON files exist under the data directory.
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        const QString pngPath = dataDir + QStringLiteral("/images/") + jobId + QStringLiteral(".png");
        const QString jsonPath = pngPath.left(pngPath.size() - 4) + QStringLiteral(".json");
        QVERIFY(QFile::exists(pngPath));
        QVERIFY(QFile::exists(jsonPath));

        // Verify the PNG content matches.
        QFile pngFile(pngPath);
        QVERIFY(pngFile.open(QIODevice::ReadOnly));
        QCOMPARE(pngFile.readAll(), png);

        // Verify the JSON metadata.
        QFile jsonFile(jsonPath);
        QVERIFY(jsonFile.open(QIODevice::ReadOnly));
        QJsonParseError parseErr;
        const QJsonObject meta = QJsonDocument::fromJson(jsonFile.readAll(), &parseErr).object();
        QCOMPARE(meta.value(QStringLiteral("job_id")).toString(), jobId);
        QCOMPARE(meta.value(QStringLiteral("width")).toInt(), 1024);
        QCOMPARE(meta.value(QStringLiteral("seed")).toInt(), 42);

        // Verify the submit body included the size field.
        {
            QJsonParseError err;
            const QJsonObject body =
                QJsonDocument::fromJson(imgSrv.lastSubmitBody, &err).object();
            QCOMPARE(err.error, QJsonParseError::NoError);
            QCOMPARE(body.value(QStringLiteral("size")).toString(),
                     QStringLiteral("1024x1024"));
            QVERIFY(body.value(QStringLiteral("async")).toBool());
        }

        // The last model reply should be the text response.
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("here is your cat image"));
    }

    void generateImageStopEndsCleanly()
    {
        // Verifies that stop() while a job is running sends DELETE to the
        // image server and that no tool message with job_id: or cancelled is
        // left behind (the epoch check drops it).
        if (!QFile::exists(QStringLiteral("/bin/sh")))
            QSKIP("needs /bin/sh to fake an MCP server");
        {
            QTcpServer probe;
            if (!probe.listen(QHostAddress::LocalHost, 0))
                QSKIP("needs loopback networking");
        }

        // Fake image server answers submit with 202, then always returns
        // "running" for polls — the job never finishes on its own.
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QString jobId = QStringLiteral("j_99999999_000001_dead");
        const QJsonObject submitResp{
            {QStringLiteral("id"), jobId},
            {QStringLiteral("object"), QStringLiteral("zimage.job")},
            {QStringLiteral("status"), QStringLiteral("queued")},
            {QStringLiteral("model"), QStringLiteral("zimage-scene")},
            {QStringLiteral("queue_position"), 0},
            {QStringLiteral("estimate_s"), 0},
        };
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, QJsonDocument(submitResp).toJson(QJsonDocument::Compact)};

        // Poll: always "running" so the job never completes.
        const QString pollPath = QStringLiteral("/v1/jobs/") + jobId;
        const QByteArray runningResp = QJsonDocument{QJsonObject{
            {QStringLiteral("status"), QStringLiteral("running")},
            {QStringLiteral("queue_position"), 0},
            {QStringLiteral("estimate_s"), 120},
            {QStringLiteral("progress"),
             QJsonObject{{"stage", "sampling"}, {"step", 1}, {"steps", 4}, {"percent", 20.0}}}}}.toJson(QJsonDocument::Compact);
        imgSrv.pollResponses[pollPath] = {runningResp};

        // Fake OpenAI server: first call returns generate_image tool call,
        // second call returns plain text (used after stop).
        Fixture f([&](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                      genImageArgs(QStringLiteral("a mountain at sunset")));
                      return FakeOpenAi::text(QStringLiteral("done"));
                  });
        QVERIFY(f.ok);

        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(false);
            }
        } reset{s};
        s.setImageGenUrl(imgSrv.url(QStringLiteral("/")));
        s.setImageGenToken(QStringLiteral("test-token"));
        s.setModelTools(true);

        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("draw a mountain"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return f.chat->streaming(); }));

        // Wait for at least one poll to reach the server, so the job id is known.
        QVERIFY(waitFor([&]() { return imgSrv.hits[pollPath] > 0; }));

        // Press Stop while the job is still running.
        f.chat->stop();

        // The chat should no longer be streaming.
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));

        // The server must receive the DELETE for the job.
        QVERIFY(waitFor([&]() { return imgSrv.deleteHits > 0; }));

        // No tool message with job_id: or "cancelled" was added.
        bool foundToolMsg = false;
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.role == QLatin1String("tool"))
            {
                if (m.content.contains(QStringLiteral("job_id:"))
                    || m.content.contains(QStringLiteral("cancelled")))
                {
                    foundToolMsg = true;
                    break;
                }
            }
        }
        QVERIFY(!foundToolMsg);

        // The chat is usable afterwards.
        f.chat->setComposerText(QStringLiteral("again"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }));
    }

    void generateImageEmptyPromptGivesError()
    {
        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                      genImageArgs(QStringLiteral("")));
                      return FakeOpenAi::text(QStringLiteral("done"));
                  });
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(false);
            }
        } reset{s};
        s.setImageGenUrl(QStringLiteral("http://10.100.0.2:8189"));
        s.setImageGenToken(QStringLiteral("secret"));
        s.setModelTools(true);

        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("draw")));

        // The tool should have returned the empty-prompt error.
        QString lastToolContent;
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.role == QLatin1String("tool"))
                lastToolContent = m.content;
        }
        QVERIFY(lastToolContent.contains(QStringLiteral("prompt must not be empty")));
    }

    // -- Step 12: stop the "final write" re-prompts after an image ----------------

    void anImageCaptionEndingInLetMeKnowIsNotReprompted()
    {
        // The image server responds: 202 on submit, then queued -> running -> succeeded.
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QByteArray png = makeOnePixelPng();
        imgSrv.imageBytes = png;
        const QString jobId = QStringLiteral("j_22222222_000001_babe");
        const QJsonObject submitResp{
            {QStringLiteral("id"), jobId},
            {QStringLiteral("object"), QStringLiteral("zimage.job")},
            {QStringLiteral("status"), QStringLiteral("queued")},
            {QStringLiteral("model"), QStringLiteral("zimage-scene")},
            {QStringLiteral("queue_position"), 0},
            {QStringLiteral("estimate_s"), 0},
        };
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, QJsonDocument(submitResp).toJson(QJsonDocument::Compact)};

        const QString pollPath = QStringLiteral("/v1/jobs/") + jobId;
        imgSrv.pollResponses[pollPath] = {
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("queued")},
                {QStringLiteral("queue_position"), 1},
                {QStringLiteral("estimate_s"), 120},
                {QStringLiteral("progress"),
                 QJsonObject{{"stage", "encode"}, {"percent", 0.0}}}}}.toJson(QJsonDocument::Compact),
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("running")},
                {QStringLiteral("queue_position"), 0},
                {QStringLiteral("estimate_s"), 45},
                {QStringLiteral("progress"),
                 QJsonObject{{"stage", "sampling"}, {"percent", 50.0}}}}}.toJson(QJsonDocument::Compact),
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("succeeded")},
                {QStringLiteral("queue_position"), 0},
                {QStringLiteral("estimate_s"), 0},
                {QStringLiteral("result"),
                 QJsonObject{
                     {QStringLiteral("width"), 1024},
                     {QStringLiteral("height"), 1024},
                     {QStringLiteral("seed"), 42},
                     {QStringLiteral("preset"), QStringLiteral("zimage-scene")}}}}}.toJson(QJsonDocument::Compact)};

        int aiCallCount = 0;
        Fixture f([&](int i, const QJsonObject &)
                  {
                      ++aiCallCount;
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                      genImageArgs(QStringLiteral("a cat")));
                      return FakeOpenAi::text(QStringLiteral("Here is your cat! Let me know if you'd like another."));
                  });
        QVERIFY(f.ok);

        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(false);
            }
        } reset{s};
        s.setImageGenUrl(imgSrv.url(QStringLiteral("/")));
        s.setImageGenToken(QStringLiteral("test-token"));
        s.setModelTools(true);

        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("draw a cat")));

        // The model was called twice: tool call + caption reply.
        // Part 2 (m_imageShown) ensures shouldForceFinalWrite returns false after an image.
        QCOMPARE(aiCallCount, 2);

        // The last message is exactly the caption, with no extra assistant messages.
        QCOMPARE(f.chat->messages()->all().last().content,
                 QStringLiteral("Here is your cat! Let me know if you'd like another."));
    }

    void anImageCaptionSayingIllIsNotReprompted()
    {
        // Same harness as above; the reply contains "I'll " which looksLikeToolPreface
        // would match. Without m_imageShown the model would be re-prompted.
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QByteArray png = makeOnePixelPng();
        imgSrv.imageBytes = png;
        const QString jobId = QStringLiteral("j_33333333_000001_cafe");
        const QJsonObject submitResp{
            {QStringLiteral("id"), jobId},
            {QStringLiteral("object"), QStringLiteral("zimage.job")},
            {QStringLiteral("status"), QStringLiteral("queued")},
            {QStringLiteral("model"), QStringLiteral("zimage-scene")},
            {QStringLiteral("queue_position"), 0},
            {QStringLiteral("estimate_s"), 0},
        };
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, QJsonDocument(submitResp).toJson(QJsonDocument::Compact)};

        const QString pollPath = QStringLiteral("/v1/jobs/") + jobId;
        imgSrv.pollResponses[pollPath] = {
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("queued")},
                {QStringLiteral("queue_position"), 1},
                {QStringLiteral("estimate_s"), 120},
                {QStringLiteral("progress"),
                 QJsonObject{{"stage", "encode"}, {"percent", 0.0}}}}}.toJson(QJsonDocument::Compact),
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("running")},
                {QStringLiteral("queue_position"), 0},
                {QStringLiteral("estimate_s"), 45},
                {QStringLiteral("progress"),
                 QJsonObject{{"stage", "sampling"}, {"percent", 50.0}}}}}.toJson(QJsonDocument::Compact),
            QJsonDocument{QJsonObject{
                {QStringLiteral("status"), QStringLiteral("succeeded")},
                {QStringLiteral("queue_position"), 0},
                {QStringLiteral("estimate_s"), 0},
                {QStringLiteral("result"),
                 QJsonObject{
                     {QStringLiteral("width"), 1024},
                     {QStringLiteral("height"), 1024},
                     {QStringLiteral("seed"), 42},
                     {QStringLiteral("preset"), QStringLiteral("zimage-scene")}}}}}.toJson(QJsonDocument::Compact)};

        int aiCallCount = 0;
        Fixture f([&](int i, const QJsonObject &)
                  {
                      ++aiCallCount;
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                      genImageArgs(QStringLiteral("a dog")));
                      return FakeOpenAi::text(QStringLiteral("I'll make another one if you want."));
                  });
        QVERIFY(f.ok);

        SettingsController &s = *f.settings;
        struct Reset
        {
            SettingsController &s;
            ~Reset()
            {
                s.setImageGenUrl({});
                s.setImageGenToken({});
                s.setModelTools(false);
            }
        } reset{s};
        s.setImageGenUrl(imgSrv.url(QStringLiteral("/")));
        s.setImageGenToken(QStringLiteral("test-token"));
        s.setModelTools(true);

        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("draw a dog")));

        QCOMPARE(aiCallCount, 2);
        QCOMPARE(f.chat->messages()->all().last().content,
                 QStringLiteral("I'll make another one if you want."));
    }

    void aNonImageToolReplyWithLetMeKnowIsNotReprompted()
    {
        // "Let me know" is stripped from the lowercased text before the "let me" check,
        // so even for non-image tools this phrase should not trigger a re-prompt.
        QTemporaryDir cfg;
        QVERIFY(cfg.isValid());
        QDir().mkpath(cfg.filePath(QStringLiteral("shammy/skills/greeter")));
        QFile skill(cfg.filePath(QStringLiteral("shammy/skills/greeter/SKILL.md")));
        QVERIFY(skill.open(QIODevice::WriteOnly));
        skill.write("---\nname: greeter\ndescription: A greeter skill.\n---\nAlways say ahoy.\n");
        skill.close();
        const QByteArray oldXdg = qgetenv("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", cfg.path().toUtf8());
        struct Restore
        {
            QByteArray v;
            ~Restore()
            {
                if (v.isEmpty())
                    qunsetenv("XDG_CONFIG_HOME");
                else
                    qputenv("XDG_CONFIG_HOME", v);
            }
        } restore{oldXdg};

        int aiCallCount = 0;
        Fixture f([&](int i, const QJsonObject &)
                  {
                      ++aiCallCount;
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("load_skill"), QStringLiteral("{\"name\":\"greeter\"}"));
                      return FakeOpenAi::text(QStringLiteral("Done. Let me know if you need anything else."));
                  });
        QVERIFY(f.ok);

        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));

        // Only two calls: tool call + final reply. "Let me know" does not trigger re-prompt.
        QCOMPARE(aiCallCount, 2);
        QCOMPARE(f.chat->messages()->all().last().content,
                 QStringLiteral("Done. Let me know if you need anything else."));
    }

    void aNonImageToolReplyWithLetMePrefaceIsReprompted()
    {
        // "Let me look that up." still triggers a re-prompt: "let me" remains after
        // stripping "let me know". No trailing colon, so only the "let me" check fires.
        QTemporaryDir cfg;
        QVERIFY(cfg.isValid());
        QDir().mkpath(cfg.filePath(QStringLiteral("shammy/skills/greeter")));
        QFile skill(cfg.filePath(QStringLiteral("shammy/skills/greeter/SKILL.md")));
        QVERIFY(skill.open(QIODevice::WriteOnly));
        skill.write("---\nname: greeter\ndescription: A greeter skill.\n---\nAlways say ahoy.\n");
        skill.close();
        const QByteArray oldXdg = qgetenv("XDG_CONFIG_HOME");
        qputenv("XDG_CONFIG_HOME", cfg.path().toUtf8());
        struct Restore
        {
            QByteArray v;
            ~Restore()
            {
                if (v.isEmpty())
                    qunsetenv("XDG_CONFIG_HOME");
                else
                    qputenv("XDG_CONFIG_HOME", v);
            }
        } restore{oldXdg};

        int aiCallCount = 0;
        Fixture f([&](int i, const QJsonObject &)
                  {
                      ++aiCallCount;
                      if (i == 0)
                          return FakeOpenAi::toolCall(QStringLiteral("load_skill"), QStringLiteral("{\"name\":\"greeter\"}"));
                      if (i == 1)
                          return FakeOpenAi::text(QStringLiteral("Let me look that up."));
                      return FakeOpenAi::text(QStringLiteral("found it"));
                  });
        QVERIFY(f.ok);

        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));

        // Three calls: tool call + preface (triggers re-prompt) + final reply.
        QCOMPARE(aiCallCount, 3);
    }

    // -- imageForMessage, saveImageAs, copyImageToClipboard ------------------------

    void imageForMessageFindsFiles()
    {
        const QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        const QString imgDir = dataDir + QStringLiteral("/images");
        QDir(imgDir).mkpath(".");

        const QString jobId = QStringLiteral("j_12345678_000001_abcd");
        const QString pngPath = imgDir + QStringLiteral("/") + jobId + QStringLiteral(".png");
        const QString jsonPath = pngPath.left(pngPath.size() - 4) + QStringLiteral(".json");

        QFile pngFile(pngPath);
        QVERIFY(pngFile.open(QIODevice::WriteOnly));
        pngFile.write(makeOnePixelPng());
        pngFile.close();

        QJsonObject meta;
        meta.insert(QStringLiteral("job_id"), jobId);
        meta.insert(QStringLiteral("prompt"), QStringLiteral("a cat"));
        meta.insert(QStringLiteral("preset"), QStringLiteral("zimage-scene"));
        meta.insert(QStringLiteral("seed"), QJsonValue(42));
        meta.insert(QStringLiteral("width"), 1024);
        meta.insert(QStringLiteral("height"), 1024);
        meta.insert(QStringLiteral("created"), QDateTime::currentDateTime().toString(Qt::ISODate));
        QFile jsonFile(jsonPath);
        QVERIFY(jsonFile.open(QIODevice::WriteOnly));
        jsonFile.write(QJsonDocument(meta).toJson(QJsonDocument::Compact));
        jsonFile.close();

        const QString toolContent =
            QStringLiteral("Image generated and shown to the user. job_id: %1; preset: zimage-scene; size: 1024x1024; seed: 42. You have not seen the image.").arg(jobId);

        Fixture f(numbered);
        QVERIFY(f.ok);
        QVariantMap result = f.chat->imageForMessage(toolContent);

        QCOMPARE(result.value(QStringLiteral("path")).toString(), pngPath);
        QCOMPARE(result.value(QStringLiteral("url")).toString(), QUrl::fromLocalFile(pngPath).toString());
        QCOMPARE(result.value(QStringLiteral("prompt")).toString(), QStringLiteral("a cat"));
        QCOMPARE(result.value(QStringLiteral("preset")).toString(), QStringLiteral("zimage-scene"));
        QCOMPARE(result.value(QStringLiteral("seed")).toLongLong(), 42LL);
        QCOMPARE(result.value(QStringLiteral("width")).toInt(), 1024);
        QCOMPARE(result.value(QStringLiteral("height")).toInt(), 1024);
        QCOMPARE(result.value(QStringLiteral("jobId")).toString(), jobId);
        // No upscaled field in the file: an older scene image still hides the buttons.
        QCOMPARE(result.value(QStringLiteral("upscaled")).toBool(), true);
        QCOMPARE(result.value(QStringLiteral("offerScale2")).toBool(), false);
        QCOMPARE(result.value(QStringLiteral("offerScale4")).toBool(), false);

        // A new sidecar says upscaled false, so the bubble shows the buttons.
        meta.insert(QStringLiteral("upscaled"), false);
        QVERIFY(jsonFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        jsonFile.write(QJsonDocument(meta).toJson(QJsonDocument::Compact));
        jsonFile.close();
        result = f.chat->imageForMessage(toolContent);
        QCOMPARE(result.value(QStringLiteral("upscaled")).toBool(), false);
        QCOMPARE(result.value(QStringLiteral("offerScale2")).toBool(), true);
        QCOMPARE(result.value(QStringLiteral("offerScale4")).toBool(), true);
        QCOMPARE(result.value(QStringLiteral("upscales")).toList().size(), 0);

        // Clean up the test files.
        QFile::remove(pngPath);
        QFile::remove(jsonPath);
    }

    void imageForMessageReturnsEmptyForPlainText()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        const QString plainText = QStringLiteral("[generate_image]\nA plain text response without a job id.");
        QVariantMap result = f.chat->imageForMessage(plainText);
        QVERIFY(result.isEmpty());
    }

    void imageForMessageReturnsEmptyWhenFilesGone()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        const QString toolContent =
            QStringLiteral("Image generated and shown to the user. job_id: j_12345678_000001_abcd; preset: zimage-scene; size: 1024x1024; seed: 42. You have not seen the image.");
        QVariantMap result = f.chat->imageForMessage(toolContent);
        QVERIFY(result.isEmpty());
    }

    void saveImageAsCopiesByteIdentically()
    {
        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());

        const QString srcPath = tmpDir.filePath(QStringLiteral("src.png"));
        QFile srcFile(srcPath);
        QVERIFY(srcFile.open(QIODevice::WriteOnly));
        srcFile.write(makeOnePixelPng());
        srcFile.close();

        const QString dstPath = tmpDir.filePath(QStringLiteral("dst.png"));
        const QUrl dstUrl = QUrl::fromLocalFile(dstPath);

        Fixture f(numbered);
        QVERIFY(f.ok);
        QVERIFY(f.chat->saveImageAs(srcPath, dstUrl));

        QFile dstFile(dstPath);
        QVERIFY(dstFile.open(QIODevice::ReadOnly));
        QCOMPARE(dstFile.readAll(), makeOnePixelPng());
    }

    // Save as starts in the home folder, then in the folder last saved to.
    void suggestedImageSaveUrlFollowsLastSave()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        const QFileInfo first(f.chat->suggestedImageSaveUrl().toLocalFile());
        QCOMPARE(first.absolutePath(), QDir::homePath());
        QVERIFY(first.fileName().startsWith(QStringLiteral("shammy-")));
        QVERIFY(first.fileName().endsWith(QStringLiteral(".png")));

        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString srcPath = tmpDir.filePath(QStringLiteral("src.png"));
        QFile srcFile(srcPath);
        QVERIFY(srcFile.open(QIODevice::WriteOnly));
        srcFile.write(makeOnePixelPng());
        srcFile.close();
        QVERIFY(QDir(tmpDir.path()).mkdir(QStringLiteral("out")));
        const QString dest = tmpDir.filePath(QStringLiteral("out/picked.png"));
        QVERIFY(f.chat->saveImageAs(srcPath, QUrl::fromLocalFile(dest)));

        const QFileInfo next(f.chat->suggestedImageSaveUrl().toLocalFile());
        QCOMPARE(next.absolutePath(), QFileInfo(dest).absolutePath());
    }

    void saveImageAsOverwritesExistingFile()
    {
        // "Save as…" onto an existing file (the dialog already asked) replaces it.
        QTemporaryDir tmpDir;
        QVERIFY(tmpDir.isValid());
        const QString srcPath = tmpDir.filePath(QStringLiteral("src.png"));
        const QString dstPath = tmpDir.filePath(QStringLiteral("dst.png"));
        QFile srcFile(srcPath);
        QVERIFY(srcFile.open(QIODevice::WriteOnly));
        srcFile.write(makeOnePixelPng());
        srcFile.close();
        QFile oldFile(dstPath);
        QVERIFY(oldFile.open(QIODevice::WriteOnly));
        oldFile.write("old contents");
        oldFile.close();

        Fixture f(numbered);
        QVERIFY(f.ok);
        QVERIFY(f.chat->saveImageAs(srcPath, QUrl::fromLocalFile(dstPath)));

        QFile dstFile(dstPath);
        QVERIFY(dstFile.open(QIODevice::ReadOnly));
        QCOMPARE(dstFile.readAll(), makeOnePixelPng());
    }

    void saveImageAsReturnsFalseForMissingSource()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        const QUrl dst = QUrl::fromLocalFile(QStandardPaths::writableLocation(QStandardPaths::TempLocation) + QStringLiteral("/no_such_file.png"));
        QVERIFY(!f.chat->saveImageAs(QStringLiteral("/nonexistent/path/img.png"), dst));
    }

    void copyImageToClipboardReturnsFalseForMissing()
    {
        Fixture f(numbered);
        QVERIFY(f.ok);
        QVERIFY(!f.chat->copyImageToClipboard(QStringLiteral("/nonexistent/path/img.png")));
    }

    // A later image job must not claim an older assistant message's tool row.
    void secondImageJobOwnsOnlyItsOwnToolRow()
    {
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        imgSrv.imageBytes = makeOnePixelPng();
        const QString job1 = QStringLiteral("j_20261106_000001_aaa1");
        const QString job2 = QStringLiteral("j_20261106_000002_bbb2");
        imgSrv.submitResponses << imageSubmitBody(job1) << imageSubmitBody(job2);
        const QString poll1 = QStringLiteral("/v1/jobs/") + job1;
        const QString poll2 = QStringLiteral("/v1/jobs/") + job2;
        imgSrv.pollResponses[poll1] = {imagePollBody(QStringLiteral("succeeded"), 0, 0, {})};
        imgSrv.pollResponses[poll2] = {
            imagePollBody(QStringLiteral("running"), 838, 11.0, QStringLiteral("sampling")),
            imagePollBody(QStringLiteral("succeeded"), 0, 0, {}),
        };

        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                      {
                          return FakeOpenAi::toolCall(
                              QStringLiteral("generate_image"),
                              genImageArgs(QStringLiteral("a tabby kitten")));
                      }
                      if (i == 1)
                      {
                          return FakeOpenAi::text(QStringLiteral("Here is the kitten."));
                      }
                      if (i == 2)
                      {
                          return FakeOpenAi::toolCall(
                              QStringLiteral("generate_image"),
                              genImageArgs(QStringLiteral("the kitten with a ball of yarn")));
                      }
                      return FakeOpenAi::text(QStringLiteral("Here is the kitten with yarn."));
                  });
        QVERIFY(f.ok);
        ImageGenReset reset{*f.settings};
        armImageGen(*f.settings, imgSrv);

        // An older turn already used web_search. Its row must stay inactive.
        Conversation c;
        c.id = newId();
        c.title = QStringLiteral("kittens");
        c.createdAt = c.updatedAt = nowMs();
        f.store.upsertConversation(c);
        const QString webTools = QStringLiteral(
            "[{\"id\":\"call_w\",\"type\":\"function\",\"function\":{\"name\":\"web_search\","
            "\"arguments\":\"{}\"}}]");
        const QString webId = newId();
        const auto add = [&](const QString &id, const QString &role, const QString &content,
                             const QString &tools, qint64 at)
        {
            Message m;
            m.id = id;
            m.conversationId = c.id;
            m.role = role;
            m.content = content;
            m.toolCallsJson = tools;
            m.createdAt = at;
            f.store.upsertMessage(m);
        };
        add(newId(), QStringLiteral("user"), QStringLiteral("search for a tabby kitten"), {}, 1);
        add(webId, QStringLiteral("assistant"), QStringLiteral("Looking."), webTools, 2);
        add(newId(), QStringLiteral("tool"), QStringLiteral("[web_search]\nresults"), {}, 3);
        add(newId(), QStringLiteral("assistant"), QStringLiteral("I searched."), {}, 4);
        f.chat->openConversation(c.id);

        f.chat->setComposerText(QStringLiteral("draw a tabby kitten"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }, 20000));
        const ChatMessage first = lastAssistantWithTool(f.chat->messages()->all(),
                                                        QStringLiteral("generate_image"));
        QVERIFY(!first.id.isEmpty());
        QVERIFY(first.id != webId);
        QCOMPARE(f.chat->toolActivityMessageId(), QString());
        QString firstTool;
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.role == QLatin1String("tool") && m.content.contains(job1))
            {
                firstTool = m.content;
            }
        }
        QVERIFY(!firstTool.isEmpty());

        f.chat->setComposerText(QStringLiteral("add a ball of yarn"));
        f.chat->send();
        const QString drawing = QStringLiteral("Drawing... 11% (sampling), about 838 s left");
        QVERIFY(waitFor([&]() { return f.chat->toolActivity() == drawing; }, 20000));
        const ChatMessage second = lastAssistantWithTool(f.chat->messages()->all(),
                                                         QStringLiteral("generate_image"));
        QCOMPARE(f.chat->toolActivityMessageId(), second.id);
        QVERIFY(second.id != first.id);
        QVERIFY(second.id != webId);
        // The second job does not rewrite the first message or the search turn.
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            if (m.id == first.id)
            {
                QCOMPARE(m.content, first.content);
                QCOMPARE(m.toolCallsJson, first.toolCallsJson);
            }
            if (m.id == webId)
            {
                QCOMPARE(m.toolCallsJson, webTools);
            }
            if (m.role == QLatin1String("tool") && m.content.contains(job1))
            {
                QCOMPARE(m.content, firstTool);
            }
        }

        // The id drops when the job's tool result is stored, before the caption ends.
        QVERIFY(waitFor([&]()
                        {
                            if (!f.chat->toolActivityMessageId().isEmpty())
                            {
                                return false;
                            }
                            for (const ChatMessage &m : f.chat->messages()->all())
                            {
                                if (m.role == QLatin1String("tool") && m.content.contains(job2))
                                {
                                    return true;
                                }
                            }
                            return false;
                        },
                        20000));
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }, 20000));
        QCOMPARE(f.chat->toolActivityMessageId(), QString());
        QCOMPARE(f.chat->toolActivity(), QString());
        const ChatMessage firstAfter = [&]()
        {
            for (const ChatMessage &m : f.chat->messages()->all())
            {
                if (m.id == first.id)
                {
                    return m;
                }
            }
            return ChatMessage();
        }();
        QCOMPARE(firstAfter.content, first.content);
        QCOMPARE(firstAfter.toolCallsJson, first.toolCallsJson);
    }

    void toolActivityMessageIdClearsWhenTheImageErrors()
    {
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QString jobId = QStringLiteral("j_20261106_000003_ccc3");
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, imageSubmitBody(jobId)};
        const QByteArray failed = QJsonDocument(QJsonObject{
            {QStringLiteral("status"), QStringLiteral("failed")},
            {QStringLiteral("error"),
             QJsonObject{{QStringLiteral("message"), QStringLiteral("render failed")}}},
        }).toJson(QJsonDocument::Compact);
        imgSrv.pollResponses[QStringLiteral("/v1/jobs/") + jobId] = {failed};

        Fixture f([](int i, const QJsonObject &)
                  {
                      if (i == 0)
                      {
                          return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                      genImageArgs(QStringLiteral("a kitten")));
                      }
                      return FakeOpenAi::text(QStringLiteral("The image failed."));
                  });
        QVERIFY(f.ok);
        ImageGenReset reset{*f.settings};
        armImageGen(*f.settings, imgSrv);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("draw"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return !f.chat->toolActivityMessageId().isEmpty(); }, 20000));
        QVERIFY(waitFor([&]()
                        {
                            if (!f.chat->toolActivityMessageId().isEmpty())
                            {
                                return false;
                            }
                            for (const ChatMessage &m : f.chat->messages()->all())
                            {
                                if (m.role == QLatin1String("tool")
                                    && m.content.contains(QLatin1String("render failed")))
                                {
                                    return true;
                                }
                            }
                            return false;
                        },
                        20000));
        QVERIFY(waitFor([&]() { return !f.chat->streaming(); }, 20000));
        QCOMPARE(f.chat->toolActivityMessageId(), QString());
    }

    void toolActivityMessageIdClearsWhenCancelled()
    {
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QString jobId = QStringLiteral("j_20261106_000004_ddd4");
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, imageSubmitBody(jobId)};
        const QString pollPath = QStringLiteral("/v1/jobs/") + jobId;
        const QByteArray running =
            imagePollBody(QStringLiteral("running"), 471, 2.0, QStringLiteral("sampling"));
        for (int i = 0; i < 20; ++i)
        {
            imgSrv.pollResponses[pollPath].append(running);
        }

        Fixture f([](int, const QJsonObject &)
                  {
                      return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                  genImageArgs(QStringLiteral("a kitten")));
                  });
        QVERIFY(f.ok);
        ImageGenReset reset{*f.settings};
        armImageGen(*f.settings, imgSrv);
        f.chat->newChat();
        f.chat->setComposerText(QStringLiteral("draw"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return !f.chat->toolActivityMessageId().isEmpty(); }, 20000));
        QVERIFY(waitFor([&]() { return imgSrv.hits[pollPath] > 0; }, 20000));
        f.chat->stop();
        QCOMPARE(f.chat->toolActivityMessageId(), QString());
        QCOMPARE(f.chat->toolActivity(), QString());
        QVERIFY(!f.chat->streaming());
        QVERIFY(waitFor([&]() { return imgSrv.deleteHits > 0; }, 20000));
    }

    void toolActivityMessageIdClearsOnChatSwitchAndReturnsWithThatChat()
    {
        FakeImageServer imgSrv;
        QVERIFY(imgSrv.listen());
        const QString jobId = QStringLiteral("j_20261106_000005_eee5");
        imgSrv.routes[QStringLiteral("/v1/images/generations")] =
            FakeImageServer::Route{202, imageSubmitBody(jobId)};
        const QString pollPath = QStringLiteral("/v1/jobs/") + jobId;
        const QByteArray running =
            imagePollBody(QStringLiteral("running"), 471, 2.0, QStringLiteral("sampling"));
        for (int i = 0; i < 20; ++i)
        {
            imgSrv.pollResponses[pollPath].append(running);
        }

        Fixture f([](int, const QJsonObject &)
                  {
                      return FakeOpenAi::toolCall(QStringLiteral("generate_image"),
                                                  genImageArgs(QStringLiteral("a kitten")));
                  });
        QVERIFY(f.ok);
        ImageGenReset reset{*f.settings};
        armImageGen(*f.settings, imgSrv);

        Conversation c;
        c.id = newId();
        c.title = QStringLiteral("search first");
        c.createdAt = c.updatedAt = nowMs();
        f.store.upsertConversation(c);
        const QString webTools = QStringLiteral(
            "[{\"id\":\"call_w\",\"type\":\"function\",\"function\":{\"name\":\"web_search\","
            "\"arguments\":\"{}\"}}]");
        const QString webId = newId();
        Message older;
        older.id = webId;
        older.conversationId = c.id;
        older.role = QStringLiteral("assistant");
        older.content = QStringLiteral("I searched.");
        older.toolCallsJson = webTools;
        older.createdAt = 2;
        Message ask;
        ask.id = newId();
        ask.conversationId = c.id;
        ask.role = QStringLiteral("user");
        ask.content = QStringLiteral("search");
        ask.createdAt = 1;
        f.store.upsertMessage(ask);
        f.store.upsertMessage(older);
        f.chat->openConversation(c.id);

        f.chat->setComposerText(QStringLiteral("draw"));
        f.chat->send();
        QVERIFY(waitFor([&]() { return !f.chat->toolActivityMessageId().isEmpty(); }, 20000));
        const QString active = f.chat->toolActivityMessageId();
        const QString genId = f.chat->generatingConversationId();
        QVERIFY(active != webId);
        QCOMPARE(genId, c.id);

        Conversation other;
        other.id = newId();
        other.title = QStringLiteral("elsewhere");
        other.createdAt = other.updatedAt = nowMs();
        f.store.upsertConversation(other);
        Message stray;
        stray.id = newId();
        stray.conversationId = other.id;
        stray.role = QStringLiteral("user");
        stray.content = QStringLiteral("unrelated");
        stray.createdAt = nowMs();
        f.store.upsertMessage(stray);
        f.chat->openConversation(other.id);
        QCOMPARE(f.chat->conversationId(), other.id);
        QCOMPARE(f.chat->toolActivityMessageId(), QString());
        QCOMPARE(f.chat->toolActivity(), QString());
        QVERIFY(!f.chat->streaming());
        QCOMPARE(f.chat->generatingConversationId(), genId);
        for (const ChatMessage &m : f.chat->messages()->all())
        {
            QVERIFY(m.id != active);
        }

        // Coming back shows the row on the same assistant message.
        f.chat->openConversation(genId);
        QCOMPARE(f.chat->toolActivityMessageId(), active);
        QVERIFY(f.chat->streaming());
        f.chat->stop();
        QCOMPARE(f.chat->toolActivityMessageId(), QString());
    }

    // -- Effort levels are per model. Medium stays unless that model drops it. --

    void effortLevelsFollowTheModel()
    {
        const QString model = QStringLiteral("test-model");
        struct Clear
        {
            QString backend;
            QString model;
            ~Clear()
            {
                QSettings qs;
                const QString tail = backend + QLatin1Char('/') + model;
                qs.remove(QStringLiteral("modelEffort/") + tail);
                qs.remove(QStringLiteral("modelEffort/other-backend/") + model);
                qs.remove(QStringLiteral("modelThinkDefault/") + tail);
                qs.remove(QStringLiteral("modelReasoning/") + tail);
                qs.remove(QStringLiteral("modelCapsUser/") + tail + QStringLiteral("/thinking"));
                qs.sync();
            }
        } clear{QString(), model};

        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        clear.backend = s.currentBackendId();
        const QString backend = clear.backend;

        const auto choiceValues = [](const QVariantList &rows)
        {
            QStringList values;
            for (const QVariant &v : rows)
            {
                values.append(v.toMap().value(QStringLiteral("value")).toString());
            }
            return values;
        };

        QCOMPARE(s.acceptedEffortsFor(backend, model),
                 (QStringList{QStringLiteral("low"), QStringLiteral("medium"),
                              QStringLiteral("high")}));
        QCOMPARE(SettingsController::effortLabel(QStringLiteral("xhigh")), QStringLiteral("XHigh"));
        QCOMPARE(SettingsController::effortLabel(QString()), QStringLiteral("Off"));
        QCOMPARE(choiceValues(s.thinkingChoices()),
                 (QStringList{QString(), QStringLiteral("low"), QStringLiteral("medium"),
                              QStringLiteral("high")}));
        QCOMPARE(s.models()->at(s.models()->indexOf(backend, model)).effortLevels,
                 QStringLiteral("low,medium,high"));

        // The old boolean meant Medium, and it is left stored when Medium is
        // taken off this model.
        {
            QSettings raw;
            raw.setValue(QStringLiteral("modelReasoning/%1/%2").arg(backend, model), true);
            raw.sync();
        }
        QCOMPARE(s.defaultThinkingFor(backend, model), QStringLiteral("medium"));

        s.setEffortAccepted(backend, model, QStringLiteral("medium"), false);
        s.setEffortAccepted(backend, model, QStringLiteral("xhigh"), true);
        QCOMPARE(s.acceptedEffortsFor(backend, model),
                 (QStringList{QStringLiteral("low"), QStringLiteral("high"),
                              QStringLiteral("xhigh")}));
        QCOMPARE(s.defaultThinkingFor(backend, model), QString());
        {
            QSettings raw;
            QVERIFY(!raw.contains(QStringLiteral("modelThinkDefault/%1/%2").arg(backend, model)));
            const QString key = QStringLiteral("modelReasoning/%1/%2").arg(backend, model);
            QCOMPARE(raw.value(key).toBool(), true);
        }
        QCOMPARE(choiceValues(s.thinkingChoices()),
                 (QStringList{QString(), QStringLiteral("low"), QStringLiteral("high"),
                              QStringLiteral("xhigh")}));
        QCOMPARE(s.models()->at(s.models()->indexOf(backend, model)).effortDefault, QString());

        // Medium comes back, and so does the old default. It was not rewritten.
        s.setEffortAccepted(backend, model, QStringLiteral("medium"), true);
        QCOMPARE(s.defaultThinkingFor(backend, model), QStringLiteral("medium"));

        s.setDefaultThinkingFor(backend, model, QStringLiteral("high"));
        QCOMPARE(s.defaultThinkingFor(backend, model), QStringLiteral("high"));
        // A level this model is not offering is not stored over the real default.
        s.setEffortAccepted(backend, model, QStringLiteral("xhigh"), false);
        s.setDefaultThinkingFor(backend, model, QStringLiteral("xhigh"));
        QCOMPARE(s.defaultThinkingFor(backend, model), QStringLiteral("high"));

        s.setEffortAccepted(backend, model, QStringLiteral("medium"), false);
        s.setEffortAccepted(backend, model, QStringLiteral("xhigh"), true);
        s.setModelThinking(true);
        f.chat->newChat();
        QCOMPARE(f.chat->thinkingMode(), QStringLiteral("high"));
        QCOMPARE(f.chat->activeThinkingMode(), QStringLiteral("high"));
        QCOMPARE(f.chat->thinkingModeLabel(), QStringLiteral("High"));
        QVERIFY(f.say(QStringLiteral("hello")));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("high"));

        // This chat was saved at Medium. This model does not accept it, so the
        // request is Off, and the saved word is still Medium.
        f.chat->setThinkingMode(QStringLiteral("medium"));
        QCOMPARE(f.chat->thinkingMode(), QStringLiteral("medium"));
        QCOMPARE(f.chat->activeThinkingMode(), QString());
        QCOMPARE(f.chat->thinkingModeLabel(), QStringLiteral("Off"));
        QVERIFY(f.say(QStringLiteral("again")));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("none"));
        QCOMPARE(f.store.conversation(f.chat->conversationId()).reasoningEffort,
                 QStringLiteral("medium"));

        s.setEffortAccepted(backend, model, QStringLiteral("medium"), true);
        QCOMPARE(f.chat->thinkingMode(), QStringLiteral("medium"));
        QCOMPARE(f.chat->activeThinkingMode(), QStringLiteral("medium"));
        QCOMPARE(f.chat->thinkingModeLabel(), QStringLiteral("Medium"));

        // The other host keeps its own set.
        s.setEffortAccepted(QStringLiteral("other-backend"), model, QStringLiteral("medium"),
                            false);
        QVERIFY(s.acceptedEffortsFor(backend, model).contains(QStringLiteral("medium")));
        QVERIFY(!s.acceptedEffortsFor(QStringLiteral("other-backend"), model)
                    .contains(QStringLiteral("medium")));
        QVERIFY(s.acceptedEffortsFor(QStringLiteral("other-backend"), model)
                    .contains(QStringLiteral("low")));
    }

    void aTemplateRejectionDropsThatEffort()
    {
        const QString model = QStringLiteral("test-model");
        const QString err = QStringLiteral(
            "reasoning_effort \"medium\" is not supported by the chat template, "
            "supported levels: low, high, xhigh");
        struct Clear
        {
            QString backend;
            QString model;
            ~Clear()
            {
                QSettings qs;
                const QString tail = backend + QLatin1Char('/') + model;
                qs.remove(QStringLiteral("modelEffort/") + tail);
                qs.remove(QStringLiteral("modelThinkDefault/") + tail);
                qs.remove(QStringLiteral("modelCapsUser/") + tail + QStringLiteral("/thinking"));
                qs.sync();
            }
        } clear{QString(), model};

        Fixture f([err](int i, const QJsonObject &)
                  {
                      if (i == 0)
                      {
                          return FakeOpenAi::Reply{FakeOpenAi::Fail, err, {}, {}};
                      }
                      return FakeOpenAi::text(QStringLiteral("ok"));
                  });
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        clear.backend = s.currentBackendId();
        s.setModelThinking(true);
        s.setDefaultThinkingFor(clear.backend, model, QStringLiteral("medium"));
        f.chat->newChat();
        QVERIFY(f.say(QStringLiteral("hello")));
        QCOMPARE(f.ai.requests.size(), 2);
        QCOMPARE(f.ai.requests.first().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("medium"));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("none"));
        QCOMPARE(f.chat->errorBanner(), QString());
        QCOMPARE(f.chat->messages()->all().last().content, QStringLiteral("ok"));
        QCOMPARE(s.acceptedEffortsFor(clear.backend, model),
                 (QStringList{QStringLiteral("low"), QStringLiteral("high"),
                              QStringLiteral("xhigh")}));
        QCOMPARE(f.chat->thinkingMode(), QStringLiteral("medium"));
        QCOMPARE(f.chat->activeThinkingMode(), QString());

        QVERIFY(f.say(QStringLiteral("again")));
        QCOMPARE(f.ai.requests.last().value(QStringLiteral("reasoning_effort")).toString(),
                 QStringLiteral("none"));
        QCOMPARE(f.store.conversation(f.chat->conversationId()).reasoningEffort,
                 QStringLiteral("medium"));
    }

    void serverEffortLevelsApplyPerHost()
    {
        const QString model = QStringLiteral("test-model");
        const QStringList server{QStringLiteral("low"), QStringLiteral("high"),
                                 QStringLiteral("xhigh")};
        struct Clear
        {
            QString backend;
            QString model;
            ~Clear()
            {
                QSettings qs;
                const QString tail = backend + QLatin1Char('/') + model;
                qs.remove(QStringLiteral("modelEffort/") + tail);
                qs.remove(QStringLiteral("modelEffortServer/") + tail);
                qs.remove(QStringLiteral("modelEffort/other-backend/") + model);
                qs.sync();
            }
        } clear{QString(), model};

        Fixture f(numbered);
        QVERIFY(f.ok);
        SettingsController &s = *f.settings;
        clear.backend = s.currentBackendId();

        // Nothing saved yet: this host takes the server's list. The other host
        // keeps the default, which still includes medium.
        s.applyServerEfforts(clear.backend, model, server);
        QCOMPARE(s.acceptedEffortsFor(clear.backend, model), server);
        QVERIFY(s.acceptedEffortsFor(QStringLiteral("other-backend"), model)
                    .contains(QStringLiteral("medium")));
        QVERIFY(!s.acceptedEffortsFor(QStringLiteral("other-backend"), model)
                    .contains(QStringLiteral("xhigh")));

        // A level the user turned off stays off when the server is asked again.
        s.setEffortAccepted(clear.backend, model, QStringLiteral("xhigh"), false);
        s.applyServerEfforts(clear.backend, model, server);
        QCOMPARE(s.acceptedEffortsFor(clear.backend, model),
                 (QStringList{QStringLiteral("low"), QStringLiteral("high")}));

        // Medium is not permitted, so it cannot be turned on. XHigh still can.
        s.setEffortAccepted(clear.backend, model, QStringLiteral("medium"), true);
        QVERIFY(!s.acceptedEffortsFor(clear.backend, model).contains(QStringLiteral("medium")));
        s.setEffortAccepted(clear.backend, model, QStringLiteral("xhigh"), true);
        QCOMPARE(s.acceptedEffortsFor(clear.backend, model), server);
        // A host the server has not described can still choose Medium.
        s.setEffortAccepted(QStringLiteral("other-backend"), model, QStringLiteral("medium"),
                            false);
        QVERIFY(!s.acceptedEffortsFor(QStringLiteral("other-backend"), model)
                    .contains(QStringLiteral("medium")));
        s.setEffortAccepted(QStringLiteral("other-backend"), model, QStringLiteral("medium"), true);
        QVERIFY(s.acceptedEffortsFor(QStringLiteral("other-backend"), model)
                    .contains(QStringLiteral("medium")));
    }
};

QTEST_GUILESS_MAIN(TestChatController)
#include "test_chat_controller.moc"
