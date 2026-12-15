#include <QAbstractListModel>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

// The sidebar × of a row that is not generating must stay shown while the
// pointer rests on it. The other row's spinner keeps the window dirty, which
// used to flip that × on and off.

namespace
{

const char *kQmlFiles[] = {
    "Sidebar.qml",
    "ThemedMenu.qml",
    "ThemedMenuItem.qml",
    "MenuIcon.qml",
};

// One chat row in the stub list.
struct ConvRow
{
    QString id;
    QString title;
    bool pinned = false;
    QString projectId;
};

// Conversations and favorites. Roles match the chat-row delegate. The count
// property mirrors ConversationListModel, which the sidebar sizes the
// expanded-project sublist against.
class ConvModel : public QAbstractListModel
{
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    QList<ConvRow> rows;

    int count() const
    {
        return rows.size();
    }

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : rows.size();
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows.size())
        {
            return {};
        }
        const ConvRow &row = rows.at(index.row());
        switch (role)
        {
        case Qt::UserRole + 1:
            return row.id;
        case Qt::UserRole + 2:
            return row.title;
        case Qt::UserRole + 3:
            return row.pinned;
        case Qt::UserRole + 4:
            return QString();
        case Qt::UserRole + 5:
            return row.projectId;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {
            {Qt::UserRole + 1, "conversationId"},
            {Qt::UserRole + 2, "title"},
            {Qt::UserRole + 3, "pinned"},
            {Qt::UserRole + 4, "modelName"},
            {Qt::UserRole + 5, "projectId"},
        };
    }

signals:
    void countChanged();
};

// One project row in the stub list.
struct ProjectRow
{
    QString projectId;
    QString name;
};

// Project list. Roles match the project-row delegate.
class ProjectModel : public QAbstractListModel
{
    Q_OBJECT

public:
    QList<ProjectRow> rows;

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : rows.size();
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows.size())
        {
            return {};
        }
        const ProjectRow &row = rows.at(index.row());
        switch (role)
        {
        case Qt::UserRole + 1:
            return row.projectId;
        case Qt::UserRole + 2:
            return row.name;
        default:
            return {};
        }
    }

    QHash<int, QByteArray> roleNames() const override
    {
        return {
            {Qt::UserRole + 1, "projectId"},
            {Qt::UserRole + 2, "name"},
        };
    }
};

// Stand-in for the chat context property. Only what Sidebar.qml reads.
class StubChat : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString conversationId MEMBER conversationId NOTIFY changed)
    Q_PROPERTY(QString generatingConversationId READ generatingConversationId
               WRITE setGeneratingConversationId NOTIFY changed)
    Q_PROPERTY(bool privateSession MEMBER privateSession NOTIFY changed)
    Q_PROPERTY(QString searchQuery MEMBER searchQuery NOTIFY changed)
    Q_PROPERTY(QObject *conversations MEMBER conversations NOTIFY changed)
    Q_PROPERTY(QObject *favorites MEMBER favorites NOTIFY changed)
    Q_PROPERTY(QString conversationProjectId MEMBER conversationProjectId
               NOTIFY conversationChanged)
    Q_PROPERTY(QObject *expandedProjectChats MEMBER expandedProjectChats
               NOTIFY conversationChanged)

public:
    QString conversationId = QStringLiteral("gen");
    bool privateSession = false;
    QString searchQuery;
    QObject *conversations = nullptr;
    QObject *favorites = nullptr;
    QString conversationProjectId;
    QObject *expandedProjectChats = nullptr;
    QString lastSetExpandedProject;

    QString generatingConversationId() const
    {
        return m_generatingConversationId;
    }

    void setGeneratingConversationId(const QString &id)
    {
        // The row spinner binds to this, so the notify has to fire.
        if (m_generatingConversationId == id)
        {
            return;
        }
        m_generatingConversationId = id;
        emit changed();
    }

    Q_INVOKABLE void newChat() {}
    Q_INVOKABLE void newPrivateChat() {}
    Q_INVOKABLE void openConversation(const QString &) {}
    Q_INVOKABLE void togglePin(const QString &) {}
    Q_INVOKABLE void deleteConversation(const QString &) {}
    Q_INVOKABLE void renameConversation(const QString &, const QString &) {}
    Q_INVOKABLE void moveToProject(const QString &, const QString &) {}
    Q_INVOKABLE void setExpandedProject(const QString &projectId)
    {
        lastSetExpandedProject = projectId;
    }

    // Mirrors openConversation: the current chat becomes the given one and
    // conversationChanged fires with its project already resolved.
    void openAs(const QString &id, const QString &projectId)
    {
        conversationId = id;
        conversationProjectId = projectId;
        emit conversationChanged();
    }

signals:
    void changed();
    void conversationChanged();

private:
    QString m_generatingConversationId;
};

// Navigator flags Sidebar persists. The Connections handler names the signal.
class StubSettings : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool rememberNavigatorState MEMBER rememberNavigatorState
               NOTIFY rememberNavigatorStateChanged)
    Q_PROPERTY(bool navProjectsOpen MEMBER navProjectsOpen NOTIFY changed)
    Q_PROPERTY(bool navFavoritesOpen MEMBER navFavoritesOpen NOTIFY changed)
    Q_PROPERTY(bool navChatsOpen MEMBER navChatsOpen NOTIFY changed)

public:
    bool rememberNavigatorState = true;
    bool navProjectsOpen = false;
    bool navFavoritesOpen = false;
    bool navChatsOpen = true;

signals:
    void rememberNavigatorStateChanged();
    void changed();
};

// Stand-in for the projects context property.
class StubProjects : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QObject *projects MEMBER projects NOTIFY changed)
    Q_PROPERTY(QString currentProjectId MEMBER currentProjectId NOTIFY changed)

public:
    QObject *projects = nullptr;
    QString currentProjectId;

    Q_INVOKABLE void goHome() {}
    Q_INVOKABLE void showChat() {}
    Q_INVOKABLE void openOverview() {}
    Q_INVOKABLE void openProject(const QString &) {}
    Q_INVOKABLE void deleteProject(const QString &) {}
    Q_INVOKABLE void renameProject(const QString &, const QString &) {}

signals:
    void changed();
};

// A Shammy module dir so Sidebar can see Theme and its sibling types.
bool prepareModule(const QString &dir)
{
    const QString root = QStringLiteral(QML_SOURCE_DIR "/qml");
    const QString components = root + QStringLiteral("/components");
    if (!QDir().mkpath(dir))
    {
        return false;
    }
    if (!QFile::link(root + QStringLiteral("/Theme.qml"), dir + QStringLiteral("/Theme.qml")))
    {
        return false;
    }
    for (const char *name : kQmlFiles)
    {
        const QString from = components + QLatin1Char('/') + QLatin1String(name);
        const QString to = dir + QLatin1Char('/') + QLatin1String(name);
        if (!QFile::link(from, to))
        {
            return false;
        }
    }
    QFile qmldir(dir + QStringLiteral("/qmldir"));
    if (!qmldir.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        return false;
    }
    const QByteArray text =
        "module Shammy\n"
        "singleton Theme 1.0 Theme.qml\n"
        "Sidebar 1.0 Sidebar.qml\n"
        "ThemedMenu 1.0 ThemedMenu.qml\n"
        "ThemedMenuItem 1.0 ThemedMenuItem.qml\n"
        "MenuIcon 1.0 MenuIcon.qml\n";
    return qmldir.write(text) == text.size();
}

const char *kDocument = R"qml(
import QtQuick
import QtQuick.Window
import Shammy 1.0
Window {
    width: 280
    height: 640
    visible: true
    Sidebar { anchors.fill: parent }
}
)qml";

// Depth-first walk. List delegates are visual children, not always findChildren.
void collectItems(QQuickItem *item, QList<QQuickItem *> *out)
{
    if (!item)
    {
        return;
    }
    out->append(item);
    const auto kids = item->childItems();
    for (QQuickItem *kid : kids)
    {
        collectItems(kid, out);
    }
}

QQuickItem *findText(QQuickItem *root, const QString &text)
{
    QList<QQuickItem *> all;
    collectItems(root, &all);
    for (QQuickItem *item : all)
    {
        if (item->property("text").toString() == text)
        {
            return item;
        }
    }
    return nullptr;
}

// True when the item and every ancestor up to the window would render. A
// hidden ListView keeps its delegates, so their own flag is not enough.
bool effectivelyVisible(QQuickItem *item)
{
    for (QQuickItem *cur = item; cur; cur = cur->parentItem())
    {
        if (!cur->isVisible())
        {
            return false;
        }
    }
    return true;
}

// The project row carrying the given id. Only the project delegate has both
// a name and a projectId; chat rows carry a projectId too.
QQuickItem *findProjectRow(QQuickItem *root, const QString &projectId)
{
    QList<QQuickItem *> all;
    collectItems(root, &all);
    for (QQuickItem *item : all)
    {
        if (item->property("name").isValid()
            && item->property("projectId").toString() == projectId)
        {
            return item;
        }
    }
    return nullptr;
}

// The generating row's spinner. A hidden row keeps the first frame and must
// not be counted as the running one.
QQuickItem *visibleSpinner(QQuickItem *root)
{
    const QStringList frames = {
        QStringLiteral("⠋"), QStringLiteral("⠙"), QStringLiteral("⠹"),
        QStringLiteral("⠸"), QStringLiteral("⠼"), QStringLiteral("⠴"),
        QStringLiteral("⠦"), QStringLiteral("⠧"), QStringLiteral("⠇"),
        QStringLiteral("⠏"),
    };
    QList<QQuickItem *> all;
    collectItems(root, &all);
    for (QQuickItem *item : all)
    {
        if (!frames.contains(item->property("text").toString()))
        {
            continue;
        }
        if (item->isVisible() && item->width() > 1)
        {
            return item;
        }
    }
    return nullptr;
}

QPoint scenePoint(QQuickItem *item, qreal x, qreal y)
{
    return item->mapToScene(QPointF(x, y)).toPoint();
}

// How many times `item` hides or shows, and how many spinner frames pass.
struct Watch
{
    int flips = 0;
    int spinChanges = 0;
};

Watch watch(QQuickItem *closeItem, QQuickItem *spinner, int ms)
{
    Watch result;
    QString last = spinner ? spinner->property("text").toString() : QString();
    const QMetaObject::Connection conn = QObject::connect(
        closeItem, &QQuickItem::visibleChanged, closeItem, [&]()
        {
            ++result.flips;
        });
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < ms)
    {
        QTest::qWait(40);
        if (!spinner)
        {
            continue;
        }
        const QString now = spinner->property("text").toString();
        if (now != last)
        {
            last = now;
            ++result.spinChanges;
        }
    }
    QObject::disconnect(conn);
    return result;
}

} // namespace

class TestSidebar : public QObject
{
    Q_OBJECT

private slots:
    // Use the app's Controls style (main.cpp sets Basic). The macOS native
    // style warns about the custom backgrounds, which fails failOnWarning.
    void initTestCase()
    {
        qputenv("QT_QUICK_CONTROLS_STYLE", QByteArray("Basic"));
    }

    // Pointer on another row's × while a chat generates: the × stays put.
    void closeStaysShownWhileAnotherChatGenerates()
    {
        // The × width binding loops through its own hover area. macOS CI
        // prints other warnings, so only this file fails the test.
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Sidebar\\.qml")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString moduleDir = dir.filePath(QStringLiteral("Shammy"));
        QVERIFY(prepareModule(moduleDir));

        ConvModel conversations;
        conversations.rows = {
            {QStringLiteral("gen"), QStringLiteral("Generating chat"), false},
            {QStringLiteral("other"), QStringLiteral("Other chat"), false},
        };
        ConvModel favorites;
        ProjectModel projectsModel;

        StubChat chat;
        chat.conversations = &conversations;
        chat.favorites = &favorites;
        chat.setGeneratingConversationId(QStringLiteral("gen"));
        StubProjects projects;
        projects.projects = &projectsModel;
        StubSettings settings;

        QQmlEngine engine;
        engine.addImportPath(dir.path());
        engine.rootContext()->setContextProperty(QStringLiteral("chat"), &chat);
        engine.rootContext()->setContextProperty(QStringLiteral("projects"), &projects);
        engine.rootContext()->setContextProperty(QStringLiteral("settings"), &settings);

        QQmlComponent component(&engine);
        component.setData(kDocument, QUrl());
        QVERIFY2(!component.isError(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        QQuickItem *content = window->contentItem();
        QTRY_VERIFY_WITH_TIMEOUT(findText(content, QStringLiteral("Other chat")) != nullptr, 2000);
        QQuickItem *title = findText(content, QStringLiteral("Other chat"));
        QVERIFY(title);
        QQuickItem *row = title->parentItem();
        QVERIFY(row);
        QTRY_VERIFY(row->width() > 50);
        QTRY_VERIFY(row->height() > 10);

        // The other row's spinner is the dirty source. It has to be running.
        QTRY_VERIFY_WITH_TIMEOUT(visibleSpinner(content) != nullptr, 1000);

        // Title side of the row, not the ×. The control should appear and stay.
        // Hidden, the × takes no width, so the title reaches further right.
        QPointer<QQuickItem> rowWatch(row);
        QQuickItem *closeBefore = findText(row, QStringLiteral("×"));
        QVERIFY(closeBefore);
        QVERIFY(closeBefore->width() < 1.0);
        const qreal titleRightIdle = title->mapToItem(content, QPointF(title->width(), 0)).x();
        const QPoint titlePt = scenePoint(row, 24, row->height() / 2.0);
        QTest::mouseMove(window, titlePt);
        QTest::qWait(150);
        QQuickItem *closeItem = findText(row, QStringLiteral("×"));
        QVERIFY2(closeItem, "close control did not appear on row hover");
        QVERIFY(closeItem->isVisible());
        QVERIFY(closeItem->width() > 1);
        const qreal titleRightHot = title->mapToItem(content, QPointF(title->width(), 0)).x();
        QVERIFY2(titleRightHot < titleRightIdle,
                 "showing the × did not give the title back its trailing space");

        // Rest the pointer on the × itself for 800 ms.
        const QPoint closePt = scenePoint(closeItem, closeItem->width() / 2.0,
                                           closeItem->height() / 2.0);
        QTest::mouseMove(window, closePt);
        // Let the move land. The bug then keeps flipping; a fixed × stays shown.
        QTest::qWait(80);
        QQuickItem *spinner = visibleSpinner(content);
        QVERIFY(spinner);
        const Watch parked = watch(closeItem, spinner, 800);
        QVERIFY2(parked.spinChanges >= 5, "spinner did not advance; the dirty frames were missing");
        QCOMPARE(parked.flips, 0);
        QVERIFY(!rowWatch.isNull());
        QCOMPARE(rowWatch.data(), row);
        QVERIFY(closeItem->isVisible());

        // The × still opens the confirm dialog.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, closePt);
        QTRY_VERIFY(findText(content, QStringLiteral("Delete chat?")) != nullptr);
        QQuickItem *cancel = findText(content, QStringLiteral("Cancel"));
        QVERIFY(cancel);
        const QPoint cancelPt = scenePoint(cancel, cancel->width() / 2.0, cancel->height() / 2.0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, cancelPt);
        QQuickItem *heading = nullptr;
        const auto dialogGone = [&]() {
            heading = findText(content, QStringLiteral("Delete chat?"));
            return heading == nullptr || !heading->isVisible();
        };
        QTRY_VERIFY_WITH_TIMEOUT(dialogGone(), 1000);

        // Leaving the row hides the ×.
        QTest::mouseMove(window, QPoint(8, 8));
        QTest::qWait(150);
        QVERIFY(!closeItem->isVisible());
    }

    // Opening a chat that belongs to a project reveals the project in the
    // sidebar and lists the chat under its name, star and delete included.
    void openingProjectChatExpandsItsProject()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Sidebar\\.qml")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString moduleDir = dir.filePath(QStringLiteral("Shammy"));
        QVERIFY(prepareModule(moduleDir));

        ConvModel conversations;
        conversations.rows = {
            {QStringLiteral("gen"), QStringLiteral("Current chat"), false, QString()},
        };
        ConvModel favorites;
        ConvModel expandedChats;
        expandedChats.rows = {
            {QStringLiteral("pchat"), QStringLiteral("Project chat"), true, QStringLiteral("p1")},
        };
        ProjectModel projectsModel;
        projectsModel.rows = {
            {QStringLiteral("p1"), QStringLiteral("Alpha")},
        };

        StubChat chat;
        chat.conversations = &conversations;
        chat.favorites = &favorites;
        chat.expandedProjectChats = &expandedChats;
        StubProjects projects;
        projects.projects = &projectsModel;
        StubSettings settings;

        QQmlEngine engine;
        engine.addImportPath(dir.path());
        engine.rootContext()->setContextProperty(QStringLiteral("chat"), &chat);
        engine.rootContext()->setContextProperty(QStringLiteral("projects"), &projects);
        engine.rootContext()->setContextProperty(QStringLiteral("settings"), &settings);

        QQmlComponent component(&engine);
        component.setData(kDocument, QUrl());
        QVERIFY2(!component.isError(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        QQuickItem *content = window->contentItem();
        // The section starts closed.
        QQuickItem *alpha = findText(content, QStringLiteral("Alpha"));
        QVERIFY2(alpha == nullptr || !effectivelyVisible(alpha),
                 "projects section opened without being asked");

        // Opening the project chat forces the section open and fills the
        // sublist from the expanded-project model.
        chat.openAs(QStringLiteral("pchat"), QStringLiteral("p1"));
        const auto alphaShown = [&]() {
            QQuickItem *a = findText(content, QStringLiteral("Alpha"));
            return a != nullptr && effectivelyVisible(a);
        };
        QTRY_VERIFY_WITH_TIMEOUT(alphaShown(), 2000);
        QCOMPARE(chat.lastSetExpandedProject, QStringLiteral("p1"));

        QQuickItem *chatTitle = findText(content, QStringLiteral("Project chat"));
        QVERIFY2(chatTitle, "the opened chat is missing from the sublist");
        QQuickItem *subRow = chatTitle->parentItem();
        QVERIFY(subRow);
        QVERIFY(effectivelyVisible(subRow));

        // A pinned row shows its ★ without hover, like every other list.
        QQuickItem *star = findText(subRow, QStringLiteral("★"));
        QVERIFY2(star, "the sublist row lost its star control");
        QVERIFY(star->isVisible());

        // Hovering the sublist row reveals the × too.
        QTest::mouseMove(window, scenePoint(subRow, 20, subRow->height() / 2.0));
        QTRY_VERIFY_WITH_TIMEOUT(findText(subRow, QStringLiteral("×")) != nullptr, 2000);
        QQuickItem *close = findText(subRow, QStringLiteral("×"));
        QVERIFY(close->isVisible());
        QTRY_VERIFY(close->width() > 1);

        // The caret zone (left edge) collapses the sublist again.
        QQuickItem *projRow = findProjectRow(content, QStringLiteral("p1"));
        QVERIFY(projRow);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          scenePoint(projRow, 9, 15));
        QCOMPARE(chat.lastSetExpandedProject, QString());
        const auto sublistHidden = [&]() {
            QQuickItem *t = findText(content, QStringLiteral("Project chat"));
            return t == nullptr || !effectivelyVisible(t);
        };
        QTRY_VERIFY_WITH_TIMEOUT(sublistHidden(), 2000);

        // Clicking the caret again re-expands it.
        projRow = findProjectRow(content, QStringLiteral("p1"));
        QVERIFY(projRow);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          scenePoint(projRow, 9, 15));
        QCOMPARE(chat.lastSetExpandedProject, QStringLiteral("p1"));
        QTRY_VERIFY_WITH_TIMEOUT(!sublistHidden(), 2000);

        // Re-opening the same project chat after a manual collapse reveals
        // it again; opening it while already expanded is a no-op.
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          scenePoint(findProjectRow(content, QStringLiteral("p1")), 9, 15));
        QCOMPARE(chat.lastSetExpandedProject, QString());
        chat.openAs(QStringLiteral("pchat"), QStringLiteral("p1"));
        QTRY_VERIFY_WITH_TIMEOUT(!sublistHidden(), 2000);
        QCOMPARE(chat.lastSetExpandedProject, QStringLiteral("p1"));
        chat.openAs(QStringLiteral("pchat"), QStringLiteral("p1"));
        QTest::qWait(150);
        QVERIFY(!sublistHidden());
    }

    // A chat without a project never forces the section open.
    void plainChatLeavesProjectsClosed()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Sidebar\\.qml")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString moduleDir = dir.filePath(QStringLiteral("Shammy"));
        QVERIFY(prepareModule(moduleDir));

        ConvModel conversations;
        conversations.rows = {
            {QStringLiteral("gen"), QStringLiteral("Current chat"), false, QString()},
        };
        ConvModel favorites;
        ConvModel expandedChats;
        ProjectModel projectsModel;
        projectsModel.rows = {
            {QStringLiteral("p1"), QStringLiteral("Alpha")},
        };

        StubChat chat;
        chat.conversations = &conversations;
        chat.favorites = &favorites;
        chat.expandedProjectChats = &expandedChats;
        StubProjects projects;
        projects.projects = &projectsModel;
        StubSettings settings;

        QQmlEngine engine;
        engine.addImportPath(dir.path());
        engine.rootContext()->setContextProperty(QStringLiteral("chat"), &chat);
        engine.rootContext()->setContextProperty(QStringLiteral("projects"), &projects);
        engine.rootContext()->setContextProperty(QStringLiteral("settings"), &settings);

        QQmlComponent component(&engine);
        component.setData(kDocument, QUrl());
        QVERIFY2(!component.isError(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        chat.openAs(QStringLiteral("gen"), QString());
        QTest::qWait(250);
        QVERIFY(chat.lastSetExpandedProject.isEmpty());
        QQuickItem *alpha = findText(window->contentItem(), QStringLiteral("Alpha"));
        QVERIFY2(alpha == nullptr || !effectivelyVisible(alpha),
                 "a plain chat opened the projects section");
    }

    // Opening a chat of another project moves the expansion over; the
    // accordion keeps only one sublist open.
    void openingAnotherProjectChatMovesExpansion()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Sidebar\\.qml")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString moduleDir = dir.filePath(QStringLiteral("Shammy"));
        QVERIFY(prepareModule(moduleDir));

        ConvModel conversations;
        conversations.rows = {
            {QStringLiteral("gen"), QStringLiteral("Current chat"), false, QString()},
        };
        ConvModel favorites;
        ConvModel expandedChats;
        expandedChats.rows = {
            {QStringLiteral("pchat"), QStringLiteral("Project chat"), false, QStringLiteral("p1")},
        };
        ProjectModel projectsModel;
        projectsModel.rows = {
            {QStringLiteral("p1"), QStringLiteral("Alpha")},
            {QStringLiteral("p2"), QStringLiteral("Beta")},
        };

        StubChat chat;
        chat.conversations = &conversations;
        chat.favorites = &favorites;
        chat.expandedProjectChats = &expandedChats;
        StubProjects projects;
        projects.projects = &projectsModel;
        StubSettings settings;

        QQmlEngine engine;
        engine.addImportPath(dir.path());
        engine.rootContext()->setContextProperty(QStringLiteral("chat"), &chat);
        engine.rootContext()->setContextProperty(QStringLiteral("projects"), &projects);
        engine.rootContext()->setContextProperty(QStringLiteral("settings"), &settings);

        QQmlComponent component(&engine);
        component.setData(kDocument, QUrl());
        QVERIFY2(!component.isError(), qPrintable(component.errorString()));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));

        QQuickItem *content = window->contentItem();
        chat.openAs(QStringLiteral("pchat"), QStringLiteral("p1"));
        const auto alphaExpanded = [&]() {
            QQuickItem *a = findProjectRow(content, QStringLiteral("p1"));
            return a != nullptr && a->property("expanded").toBool();
        };
        QTRY_VERIFY_WITH_TIMEOUT(alphaExpanded(), 2000);

        // A chat of the second project: Alpha folds, Beta unfolds.
        chat.openAs(QStringLiteral("pchat"), QStringLiteral("p2"));
        QCOMPARE(chat.lastSetExpandedProject, QStringLiteral("p2"));
        const auto betaExpanded = [&]() {
            QQuickItem *b = findProjectRow(content, QStringLiteral("p2"));
            return b != nullptr && b->property("expanded").toBool();
        };
        QTRY_VERIFY_WITH_TIMEOUT(betaExpanded(), 2000);
        QQuickItem *alphaRow = findProjectRow(content, QStringLiteral("p1"));
        QVERIFY(alphaRow);
        QVERIFY(!alphaRow->property("expanded").toBool());
    }
};

QTEST_MAIN(TestSidebar)
#include "test_sidebar.moc"
