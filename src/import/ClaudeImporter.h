#pragma once

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QStringList>
#include <QVariantList>

#include <functional>

class ProjectController;
class SettingsController;
class Store;

class ClaudeImporter : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QVariantList projects READ projects NOTIFY projectsChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)
    Q_PROPERTY(QString importingId READ importingId NOTIFY importingIdChanged)
    // Non-empty once a dry run has a report. The report itself is summaryRows.
    Q_PROPERTY(QString summary READ summary NOTIFY summaryChanged)
    // One map per checked row: title, badge, idle, and a list of detail lines.
    Q_PROPERTY(QVariantList summaryRows READ summaryRows NOTIFY summaryChanged)
    // One line per imported project, plus the loose-chat line, after a run.
    Q_PROPERTY(QStringList resultLines READ resultLines NOTIFY resultLinesChanged)
public:
    explicit ClaudeImporter(ProjectController *projects, Store *store, SettingsController *settings,
                            QObject *parent = nullptr);

    QVariantList projects() const { return m_projects; }
    bool busy() const { return m_busy; }
    QString error() const { return m_error; }
    QString status() const { return m_status; }
    QString importingId() const { return m_importingId; }
    QString summary() const { return m_summary; }
    QVariantList summaryRows() const { return m_summaryRows; }
    QStringList resultLines() const { return m_resultLines; }

    Q_INVOKABLE void refresh();
    // Dry run for the checked rows: reads Claude and compares with what is
    // stored here, writes nothing, and leaves the counts in summary().
    Q_INVOKABLE void preview(const QVariantList &projectUuids, bool includeLoose);
    // The confirmed import of what preview() checked.
    Q_INVOKABLE void confirmImport();

signals:
    void projectsChanged();
    void busyChanged();
    void errorChanged();
    void statusChanged();
    void importingIdChanged();
    void summaryChanged();
    void resultLinesChanged();

private:
    struct Session
    {
        QString orgId;
        QString cookieHeader;
    };

    bool ensureSession(QString *error);
    void setBusy(bool v);
    void setError(const QString &s);
    void setStatus(const QString &s);
    void setImportingId(const QString &id);
    void setSummary(const QString &s);
    void getJson(const QString &path, const std::function<void(QJsonDocument, QString)> &done);
    // Holds busy across a whole multi-request operation, including the gap
    // between sequential requests, until releaseBusy() ends it.
    void holdBusy();
    void releaseBusy();
    QString workingImportId() const { return QStringLiteral("__working__"); }
    void probeNext();
    void probeProject(const QString &uuid);
    void probeLoosePage();
    void finishPreview();
    void failProbe(const QString &err);
    void importNextRow();
    void importProject(const QString &uuid);
    void startLooseImport();
    void loadLooseChatPage();
    void importNextChat();
    void finishImport();
    void finishRun();
    void failRun(const QString &err);

    ProjectController *m_projectsCtl = nullptr;
    Store *m_store = nullptr;
    SettingsController *m_settings = nullptr;
    QNetworkAccessManager m_nam;
    Session m_session;
    QVariantList m_projects;
    bool m_busy = false;
    int m_pending = 0;
    int m_holdBusy = 0;
    QString m_error;
    QString m_status;
    QString m_importingId;
    QString m_summary;
    QVariantList m_summaryRows;
    QString m_importLocalId;
    QString m_importName;
    int m_importFiles = 0;
    int m_importChats = 0;
    int m_importChatTotal = 0;
    bool m_importOverCap = false;
    bool m_importUpdated = false;
    bool m_importLoose = false;
    int m_importLooseCreated = 0;
    int m_importLooseUpdated = 0;
    int m_listOffset = 0;
    QString m_importNote;
    QStringList m_resultLines;
    QList<QJsonObject> m_chatQueue;
    // The checked rows, kept between the dry run and the confirmed import.
    QStringList m_selUuids;
    bool m_selLoose = false;
    // Dry-run state.
    QVariantList m_previewQueue;
    bool m_previewLoose = false;
    QVariantList m_previewRows;
    int m_probeOffset = 0;
    int m_probeCreated = 0;
    int m_probeUpdated = 0;
    // Confirmed-run state: the projects left, and whether loose chats follow.
    QVariantList m_importQueue;
    bool m_importLoosePending = false;
};
