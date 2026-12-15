#pragma once

#include "openai/ChatTypes.h"

#include <QAbstractListModel>

class ConversationListModel : public QAbstractListModel
{
    Q_OBJECT
    // QAbstractItemModel exposes no count property, and QML bindings need one
    // to size the sidebar's expanded-project sublist.
    Q_PROPERTY(int count READ count NOTIFY countChanged)
public:
    enum Roles
    {
        IdRole = Qt::UserRole + 1,
        TitleRole,
        ProjectIdRole,
        ModelRole,
        PinnedRole,
        UpdatedAtRole,
        BackendIdRole
    };
    explicit ConversationListModel(QObject *parent = nullptr);
    int count() const { return m_items.size(); }
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void setItems(const QList<Conversation> &items);

signals:
    void countChanged();

private:
    QList<Conversation> m_items;
};
