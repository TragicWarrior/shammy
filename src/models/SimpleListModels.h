#pragma once

#include "mcp/McpHost.h"
#include "openai/ChatTypes.h"

#include <QAbstractListModel>
#include <QSortFilterProxyModel>
#include <QUrl>

// How a model is named in the picker. The host (and port, when the URL has
// one) comes first, so two servers that offer the same model stay distinct
// even when their backend names match. `displayHost`, when set, replaces the
// address (a name from the local hosts file). The backend name is kept when
// it is not just that host. Elision keeps this start and the model's tail.
inline QString modelPickerLabel(const QString &backendName, const QString &baseUrl,
                                const QString &model, const QString &displayHost = {})
{
    QString raw = baseUrl.trimmed();
    QUrl url(raw);
    if (!raw.isEmpty() && url.host().isEmpty() && !raw.contains(QLatin1String("://")))
    {
        url = QUrl(QStringLiteral("http://") + raw);
    }
    const QString urlHost = url.host();
    const QString host = displayHost.trimmed().isEmpty() ? urlHost : displayHost.trimmed();
    QString server;
    QString rawServer;
    const auto endpoint = [](const QString &h, int port) {
        QString s;
        if (h.isEmpty())
        {
            return s;
        }
        s = h.contains(QLatin1Char(':')) ? (QLatin1Char('[') + h + QLatin1Char(']')) : h;
        if (port > 0)
        {
            s += QLatin1Char(':') + QString::number(port);
        }
        return s;
    };
    server = endpoint(host, url.port());
    rawServer = endpoint(urlHost, url.port());
    const QString name = backendName.trimmed();
    const bool nameAdds = !name.isEmpty() && name.compare(host, Qt::CaseInsensitive) != 0
                          && name.compare(urlHost, Qt::CaseInsensitive) != 0
                          && name.compare(server, Qt::CaseInsensitive) != 0
                          && name.compare(rawServer, Qt::CaseInsensitive) != 0;
    QString who = server;
    if (nameAdds)
    {
        who = who.isEmpty() ? name : (who + QStringLiteral(" · ") + name);
    }
    else if (who.isEmpty())
    {
        who = name;
    }
    const QString modelText = model.trimmed();
    if (who.isEmpty())
    {
        return modelText;
    }
    if (modelText.isEmpty())
    {
        return who;
    }
    return who + QStringLiteral(" / ") + modelText;
}

// A hostname for an IP from hosts-file text. Empty when `host` is already a
// name, or the text has no entry. No DNS.
QString hostnameFromHostsText(const QString &host, const QString &hostsText);
// The same, from the machine hosts file. Cached on size and mtime. No DNS,
// so a missing or slow resolver cannot stall the UI or any other lookup.
QString hostnameFromHostsFile(const QString &host);

class BackendListModel : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Roles { IdRole = Qt::UserRole + 1, NameRole, BaseUrlRole, ApiKeyRole, EnabledRole };
    explicit BackendListModel(QObject *parent = nullptr)
        : QAbstractListModel(parent)
    {
    }
    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : m_items.size();
    }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= m_items.size())
            return {};
        const Backend &b = m_items.at(index.row());
        switch (role)
        {
        case IdRole:
            return b.id;
        case NameRole:
            return b.name;
        case BaseUrlRole:
            return b.baseUrl;
        case ApiKeyRole:
            return b.apiKey;
        case EnabledRole:
            return b.enabled;
        default:
            return {};
        }
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return {{IdRole, "backendId"},
                {NameRole, "name"},
                {BaseUrlRole, "baseUrl"},
                {ApiKeyRole, "apiKey"},
                {EnabledRole, "enabled"}};
    }
    void setItems(const QList<Backend> &items)
    {
        beginResetModel();
        m_items = items;
        endResetModel();
    }

private:
    QList<Backend> m_items;
};

class ModelListModel : public QAbstractListModel
{
    Q_OBJECT
public:
    struct Entry
    {
        QString backendId;
        QString backendName;
        QString baseUrl;
        QString displayHost; // from the hosts file, empty to show the URL host
        QString model;
        bool vision = false;
        bool tools = false;
        bool thinking = false;
        bool audio = false;
        bool advertised = false;
        bool overridden = false;
        int context = 16384;
        QString contextLabel;
        QString effortLevels;  // accepted levels, comma-separated
        QString effortDefault; // effective default for new chats, empty is Off
        QString effortPermitted; // server ceiling, empty when the server has not said
        bool hidden = false; // left out of the model picker
    };
    enum Roles
    {
        NameRole = Qt::UserRole + 1,
        BackendIdRole,
        BackendNameRole,
        LabelRole,
        CapVisionRole,
        CapToolsRole,
        CapThinkingRole,
        CapAudioRole,
        CapAdvertisedRole,
        CapOverriddenRole,
        ContextRole,
        ContextLabelRole,
        EffortLevelsRole,
        EffortDefaultRole,
        EffortPermittedRole,
        HiddenRole
    };
    explicit ModelListModel(QObject *parent = nullptr)
        : QAbstractListModel(parent)
    {
    }
    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : m_items.size();
    }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= m_items.size())
        {
            return {};
        }
        const Entry &e = m_items.at(index.row());
        switch (role)
        {
        case NameRole:
        case Qt::DisplayRole:
            return e.model;
        case BackendIdRole:
            return e.backendId;
        case BackendNameRole:
            return e.backendName;
        case LabelRole:
            return modelPickerLabel(e.backendName, e.baseUrl, e.model, e.displayHost);
        case CapVisionRole:
            return e.vision;
        case CapToolsRole:
            return e.tools;
        case CapThinkingRole:
            return e.thinking;
        case CapAudioRole:
            return e.audio;
        case CapAdvertisedRole:
            return e.advertised;
        case CapOverriddenRole:
            return e.overridden;
        case ContextRole:
            return e.context;
        case ContextLabelRole:
            return e.contextLabel;
        case EffortLevelsRole:
            return e.effortLevels;
        case EffortDefaultRole:
            return e.effortDefault;
        case EffortPermittedRole:
            return e.effortPermitted;
        case HiddenRole:
            return e.hidden;
        default:
            return {};
        }
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return {{NameRole, "name"},
                {BackendIdRole, "backendId"},
                {BackendNameRole, "backendName"},
                {LabelRole, "label"},
                {CapVisionRole, "capVision"},
                {CapToolsRole, "capTools"},
                {CapThinkingRole, "capThinking"},
                {CapAudioRole, "capAudio"},
                {CapAdvertisedRole, "capAdvertised"},
                {CapOverriddenRole, "capOverridden"},
                {ContextRole, "context"},
                {ContextLabelRole, "contextLabel"},
                {EffortLevelsRole, "effortLevels"},
                {EffortDefaultRole, "effortDefault"},
                {EffortPermittedRole, "effortPermitted"},
                {HiddenRole, "hidden"}};
    }
    void updateContext(int row, int context, const QString &label)
    {
        if (row < 0 || row >= m_items.size())
        {
            return;
        }
        m_items[row].context = context;
        m_items[row].contextLabel = label;
        const QModelIndex ix = index(row);
        emit dataChanged(ix, ix, {ContextRole, ContextLabelRole});
    }
    void updateEffort(int row, const QString &levels, const QString &effortDefault,
                      const QString &effortPermitted)
    {
        if (row < 0 || row >= m_items.size())
        {
            return;
        }
        Entry &e = m_items[row];
        if (e.effortLevels == levels && e.effortDefault == effortDefault
            && e.effortPermitted == effortPermitted)
        {
            return;
        }
        e.effortLevels = levels;
        e.effortDefault = effortDefault;
        e.effortPermitted = effortPermitted;
        const QModelIndex ix = index(row);
        emit dataChanged(ix, ix, {EffortLevelsRole, EffortDefaultRole, EffortPermittedRole});
    }
    void updateHidden(int row, bool hidden)
    {
        if (row < 0 || row >= m_items.size() || m_items.at(row).hidden == hidden)
        {
            return;
        }
        m_items[row].hidden = hidden;
        const QModelIndex ix = index(row);
        emit dataChanged(ix, ix, {HiddenRole});
    }
    // Refresh the capability fields of one row in place (used when a probe
    // completes or the user overrides a capability).
    void updateCaps(int row, bool vision, bool tools, bool thinking, bool audio, bool advertised,
                    bool overridden)
    {
        if (row < 0 || row >= m_items.size())
        {
            return;
        }
        Entry &e = m_items[row];
        e.vision = vision;
        e.tools = tools;
        e.thinking = thinking;
        e.audio = audio;
        e.advertised = advertised;
        e.overridden = overridden;
        const QModelIndex ix = index(row);
        emit dataChanged(ix, ix,
                         {CapVisionRole, CapToolsRole, CapThinkingRole, CapAudioRole,
                          CapAdvertisedRole, CapOverriddenRole});
    }
    void setEntries(const QList<Entry> &items)
    {
        beginResetModel();
        m_items = items;
        endResetModel();
    }
    // Model names across all backends, in list order (may contain duplicates
    // when the same model name is served by more than one backend).
    QStringList ids() const
    {
        QStringList out;
        out.reserve(m_items.size());
        for (const Entry &e : m_items)
        {
            out.append(e.model);
        }
        return out;
    }
    int indexOf(const QString &backendId, const QString &model) const
    {
        for (int i = 0; i < m_items.size(); ++i)
        {
            if (m_items.at(i).backendId == backendId && m_items.at(i).model == model)
            {
                return i;
            }
        }
        return -1;
    }
    Entry at(int row) const
    {
        return (row >= 0 && row < m_items.size()) ? m_items.at(row) : Entry{};
    }

private:
    QList<Entry> m_items;
};

class ArtifactListModel : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Roles
    {
        IdRole = Qt::UserRole + 1,
        IdentifierRole,
        TitleRole,
        TypeRole,
        LanguageRole,
        ContentRole,
        VersionRole,
        MessageIdRole
    };
    explicit ArtifactListModel(QObject *parent = nullptr)
        : QAbstractListModel(parent)
    {
    }
    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : m_items.size();
    }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= m_items.size())
            return {};
        const Artifact &a = m_items.at(index.row());
        switch (role)
        {
        case IdRole:
            return a.id;
        case IdentifierRole:
            return a.identifier;
        case TitleRole:
        case Qt::DisplayRole:
            return a.title;
        case TypeRole:
            return a.type;
        case LanguageRole:
            return a.language;
        case ContentRole:
            return a.content;
        case VersionRole:
            return a.version;
        case MessageIdRole:
            return a.messageId;
        default:
            return {};
        }
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return {{IdRole, "artifactId"},     {IdentifierRole, "identifier"},
                {TitleRole, "title"},       {TypeRole, "type"},
                {LanguageRole, "language"}, {ContentRole, "content"},
                {VersionRole, "version"},   {MessageIdRole, "messageId"}};
    }
    void setItems(const QList<Artifact> &items)
    {
        beginResetModel();
        m_items = items;
        endResetModel();
    }
    Artifact at(int row) const
    {
        return (row >= 0 && row < m_items.size()) ? m_items.at(row) : Artifact{};
    }

private:
    QList<Artifact> m_items;
};

class McpServerListModel : public QAbstractListModel
{
    Q_OBJECT
public:
    enum Roles
    {
        NameRole = Qt::UserRole + 1,
        CommandRole,
        EnabledRole,
        StateRole,
        ToolCountRole,
        ErrorRole
    };
    struct Row
    {
        QString name;
        QString command;
        bool enabled = true;
        QString state;
        int toolCount = 0;
        QString error;
    };
    explicit McpServerListModel(QObject *parent = nullptr)
        : QAbstractListModel(parent)
    {
    }
    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : m_items.size();
    }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= m_items.size())
            return {};
        const Row &r = m_items.at(index.row());
        switch (role)
        {
        case NameRole:
            return r.name;
        case CommandRole:
            return r.command;
        case EnabledRole:
            return r.enabled;
        case StateRole:
            return r.state;
        case ToolCountRole:
            return r.toolCount;
        case ErrorRole:
            return r.error;
        default:
            return {};
        }
    }
    QHash<int, QByteArray> roleNames() const override
    {
        return {{NameRole, "name"},
                {CommandRole, "command"},
                {EnabledRole, "enabled"},
                {StateRole, "state"},
                {ToolCountRole, "toolCount"},
                {ErrorRole, "error"}};
    }
    void setItems(const QList<Row> &items)
    {
        beginResetModel();
        m_items = items;
        endResetModel();
    }

private:
    QList<Row> m_items;
};

// The models offered in the model picker: all of them except those hidden in
// Settings. Settings itself lists every model, so that they can be shown again.
class PickerModelsProxy : public QSortFilterProxyModel
{
    Q_OBJECT
public:
    explicit PickerModelsProxy(ModelListModel *source, QObject *parent = nullptr)
        : QSortFilterProxyModel(parent)
    {
        setSourceModel(source);
    }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override
    {
        return !sourceModel()->index(row, 0, parent).data(ModelListModel::HiddenRole).toBool();
    }
};
