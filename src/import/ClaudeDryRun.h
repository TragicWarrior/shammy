#pragma once

#include <QJsonArray>

#include <QString>

class Store;

// What an import would change, counted before anything is written. The dry run
// only reads: it never merges a chat, writes a project file, or touches the
// instructions. The counts mirror what the real import does: a file is replaced
// when the project already holds one with that name, and a chat is an update
// when its Claude id is already a local chat.
class ClaudeDryRun
{
public:
    struct ProjectCounts
    {
        bool update = false; // the project, or one with the same name, is already here
        int filesAdded = 0;
        int filesReplaced = 0;
        int chatsCreated = 0;
        int chatsUpdated = 0;
        bool nothingToDo() const { return filesAdded + filesReplaced + chatsCreated + chatsUpdated == 0; }
    };

    struct ChatCounts
    {
        int created = 0;
        int updated = 0;
    };

    // Count what importing this project would change. `docs` and `conversations`
    // are the listings the importer already fetches for the project.
    static ProjectCounts project(Store *store, const QString &sourceId, const QString &name,
                                 const QJsonArray &docs, const QJsonArray &conversations);

    // Count the chats a listing would create or update. Temporary chats and
    // entries without an id are skipped; with onlyLoose, chats that are in a
    // project are skipped too, so only the account-wide listing keeps the ones
    // that are not in a project.
    static ChatCounts chats(Store *store, const QJsonArray &list, bool onlyLoose);
};
