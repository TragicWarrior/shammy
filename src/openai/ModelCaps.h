#pragma once

#include "openai/ChatTypes.h"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QUrl>

ModelCaps capsFromModelId(const QString &id);
ModelCaps capsFromOllamaShow(const QByteArray &json);
QUrl ollamaShowUrl(const QString &baseUrl);

// The context size Ollama loaded `model` with, from an /api/ps reply, or 0 if
// the model is not loaded or the reply does not say. This is the size that is
// really in use: Ollama ignores `num_ctx` on its OpenAI-compatible route, so it
// can be much smaller than the one set here.
QUrl ollamaPsUrl(const QString &baseUrl);

// Ollama refuses a request outright when it asks for something its template for
// the model lacks ("<model> does not support tools"), which reads as if the
// model could not. This says what is going on and what to change in Shammy,
// keeping Ollama's own words; any other error comes back unchanged.
QString explainServerError(const QString &error, const QString &backendName, const QString &model);

// A chat template that names the levels it accepts, as in
// reasoning_effort "medium" is not supported ..., supported levels: low, high, xhigh.
// Empty when `error` is not that refusal.
struct EffortRejection
{
    QString rejected;
    QStringList supported;
};
EffortRejection effortRejectionFromError(const QString &error);

// llama.cpp /props for the loaded model. Empty when the body has no
// chat_template_caps.reasoning_effort_levels.
struct TemplateEfforts
{
    QString model;
    QStringList levels;
};
TemplateEfforts templateEffortsFromLlamaProps(const QByteArray &json);
QUrl llamaPropsUrl(const QString &baseUrl);
// llama.cpp /slots with fail_on_no_slot: 200 when a slot is free, 503 when
// every slot is busy, 501 when the server was built without slot support.
QUrl llamaSlotsUrl(const QString &baseUrl);
int loadedContextFromOllamaPs(const QByteArray &json, const QString &model);
