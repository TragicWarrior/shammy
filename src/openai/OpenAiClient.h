#pragma once

#include "openai/ChatTypes.h"
#include "openai/OllamaNative.h"
#include "openai/SseParser.h"

#include <QByteArray>
#include <QObject>
#include <QNetworkAccessManager>
#include <QTimer>

class QNetworkReply;

class OpenAiClient : public QObject
{
    Q_OBJECT
public:
    explicit OpenAiClient(QObject *parent = nullptr);

    static QString normalizeBaseUrl(QString url);
    static QUrl chatCompletionsUrl(const QString &baseUrl);
    static QUrl modelsUrl(const QString &baseUrl);
    static QJsonArray messagesToJson(const QVector<ChatMessage> &msgs);
    static QByteArray buildChatBody(const ChatRequest &req);
    static QString defaultApiKey(const QString &key);

    void listModels(const QString &baseUrl, const QString &apiKey, const QString &backendId = {});
    void probeModel(const QString &baseUrl, const QString &apiKey, const QString &model);
    // Asks an Ollama server what context size it loaded `model` with.
    void probeLoadedContext(const QString &baseUrl, const QString &apiKey, const QString &backendId,
                            const QString &model);
    // llama.cpp /props names the effort levels of the loaded model's template.
    void probeTemplateEfforts(const QString &baseUrl, const QString &apiKey,
                              const QString &backendId);
    // Asks whether the server is Ollama (it alone answers /api/version).
    void detectOllama(const QString &baseUrl, const QString &apiKey, const QString &backendId);
    // What llama.cpp's /slots?fail_on_no_slot=1 says about free slots. This
    // only reads: nothing is reserved by a free answer.
    enum SlotStatus
    {
        SlotFree,     // 200: a slot is free
        SlotBusy,     // 503: every slot is busy
        SlotDisabled, // 501: the server has no slot support (--no-slots)
        SlotUnknown   // anything else: a network error, a 404, an odd code
    };
    Q_ENUM(SlotStatus)
    void probeSlots(const QString &backendId, const QString &baseUrl, const QString &apiKey);
    void streamChat(const ChatRequest &req);
    void completeChat(const ChatRequest &req);
    void abort();
    void abortComplete();
    bool busy() const { return m_reply != nullptr || m_completeReply != nullptr; }

signals:
    void modelsListed(const QString &backendId, const QStringList &ids, const QString &error);
    void ollamaDetected(const QString &backendId, bool isOllama);
    // `context` is 0 when the server is not Ollama, or has not loaded the model.
    void loadedContextProbed(const QString &backendId, const QString &model, int context);
    void templateEffortsProbed(const QString &backendId, const QString &model,
                               const QStringList &levels);
    void slotsProbed(const QString &backendId, OpenAiClient::SlotStatus status);
    void modelProbed(const QString &model, bool vision, bool tools, bool thinking, bool audio,
                     bool advertised);
    void chunk(const QString &text);
    void reasoning(const QString &text);
    void toolCallDelta(int index, const QString &id, const QString &name, const QString &argsDelta);
    void finished(const QString &finishReason);
    void failed(const QString &error);
    void usage(int promptTokens, int completionTokens, int totalTokens);
    // finishReason is the server's finish_reason, or Ollama's done_reason.
    // An absent reason is reported as "stop".
    void completed(const QString &text, const QString &finishReason);
    void completeFailed(const QString &error);

private:
    void applyAuth(QNetworkRequest *req, const QString &apiKey, const QString &extraHeadersJson) const;
    void onStreamReadyRead();
    void onStreamFinished();
    void onStreamIdle();
    void dispatchEvents(const QVector<SseParser::Event> &events);
    void finishStream(const QString &reason);
    void armIdleTimer();
    void clearReply();
    void abortInternal(bool notify);

    void onCompleteFinished();
    static QString httpErrorMessage(QNetworkReply *reply, const QByteArray &body, int status);

    QNetworkAccessManager m_nam;
    QNetworkReply *m_reply = nullptr;
    QNetworkReply *m_completeReply = nullptr;
    SseParser m_parser;
    OllamaNative::StreamParser m_ndjson;
    bool m_native = false; // the reply being read is Ollama's own stream
    QTimer m_idleTimer;
    bool m_gotDone = false;
    bool m_aborted = false;
    bool m_failed = false;
    bool m_gotEvent = false;
    QString m_finishReason;
};
