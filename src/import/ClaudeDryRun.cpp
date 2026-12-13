#include "import/ClaudeDryRun.h"

#include "persist/Store.h"

#include <QJsonObject>
#include <QStringList>

ClaudeDryRun::ProjectCounts ClaudeDryRun::project(Store *store, const QString &sourceId, const QString &name,
                                                  const QJsonArray &docs, const QJsonArray &conversations)
{
    ProjectCounts out;
    if (!store)
        return out;
    // The same lookup the import itself uses to tell a new project from an update.
    Project local = store->projectBySourceId(sourceId);
    if (local.id.isEmpty())
        local = store->projectByName(name);
    out.update = !local.id.isEmpty();
    QStringList localNames;
    if (out.update)
    {
        for (const ProjectFile &f : store->projectFiles(local.id))
            localNames << f.filename;
    }
    for (const QJsonValue &v : docs)
    {
        const QString filename = v.toObject().value(QStringLiteral("file_name")).toString();
        if (filename.isEmpty())
            continue;
        if (localNames.contains(filename))
            ++out.filesReplaced;
        else
        {
            ++out.filesAdded;
            localNames << filename;
        }
    }
    const ChatCounts c = chats(store, conversations, false);
    out.chatsCreated = c.created;
    out.chatsUpdated = c.updated;
    return out;
}

ClaudeDryRun::ChatCounts ClaudeDryRun::chats(Store *store, const QJsonArray &list, bool onlyLoose)
{
    ChatCounts out;
    if (!store)
        return out;
    for (const QJsonValue &v : list)
    {
        const QJsonObject c = v.toObject();
        if (c.value(QStringLiteral("is_temporary")).toBool())
            continue;
        if (onlyLoose && !c.value(QStringLiteral("project_uuid")).toString().isEmpty())
            continue;
        const QString uuid = c.value(QStringLiteral("uuid")).toString();
        if (uuid.isEmpty())
            continue;
        if (store->conversation(uuid).id.isEmpty())
            ++out.created;
        else
            ++out.updated;
    }
    return out;
}
