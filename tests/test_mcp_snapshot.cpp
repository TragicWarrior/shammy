#include "controllers/McpController.h"
#include "mcp/McpHost.h"
#include "persist/Store.h"

#include <QTemporaryDir>
#include <QtTest>

// Settings edits MCP rows through a draft snapshot. A rename has to keep the
// server's env, cwd, and extra, and must not erase a different row.

class TestMcpSnapshot : public QObject
{
    Q_OBJECT

private slots:
    void renameKeepsEnvAndRejectsATakenName()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Store store;
        QVERIFY(store.open(dir.filePath(QStringLiteral("t.db"))));

        // Disabled, so apply does not start a process. The path is a temp file.
        McpHost host;
        host.setConfigPath(dir.filePath(QStringLiteral("mcp.json")));
        McpServerConfig alpha;
        alpha.name = QStringLiteral("alpha");
        alpha.command = QStringLiteral("/bin/true");
        alpha.args = {QStringLiteral("--one")};
        alpha.enabled = false;
        alpha.env.insert(QStringLiteral("TOKEN"), QStringLiteral("secret"));
        alpha.cwd = QStringLiteral("/tmp");
        alpha.extra.insert(QStringLiteral("type"), QStringLiteral("stdio"));
        McpServerConfig beta;
        beta.name = QStringLiteral("beta");
        beta.command = QStringLiteral("/bin/true");
        beta.enabled = false;
        beta.env.insert(QStringLiteral("OTHER"), QStringLiteral("1"));
        host.replaceConfigs({alpha, beta});

        McpController mcp(&host, &store);
        const QVariantList snap = mcp.serverSnapshot();
        QCOMPARE(snap.size(), 2);
        QCOMPARE(snap.at(0).toMap().value(QStringLiteral("savedName")).toString(),
                 QStringLiteral("alpha"));

        QVariantList edited = snap;
        QVariantMap row = edited.at(0).toMap();
        row.insert(QStringLiteral("name"), QStringLiteral("renamed"));
        row.insert(QStringLiteral("command"), QStringLiteral("/bin/false"));
        row.insert(QStringLiteral("args"), QStringLiteral("--two --three"));
        edited[0] = row;
        mcp.applyServerSnapshot(edited);

        const QList<McpServerConfig> cfgs = host.configs();
        QCOMPARE(cfgs.size(), 2);
        QCOMPARE(cfgs.at(0).name, QStringLiteral("renamed"));
        QCOMPARE(cfgs.at(0).command, QStringLiteral("/bin/false"));
        QCOMPARE(cfgs.at(0).args,
                 QStringList({QStringLiteral("--two"), QStringLiteral("--three")}));
        QCOMPARE(cfgs.at(0).env.value(QStringLiteral("TOKEN")), QStringLiteral("secret"));
        QCOMPARE(cfgs.at(0).cwd, QStringLiteral("/tmp"));
        QCOMPARE(cfgs.at(0).extra.value(QStringLiteral("type")).toString(),
                 QStringLiteral("stdio"));
        QCOMPARE(cfgs.at(1).name, QStringLiteral("beta"));
        QCOMPARE(cfgs.at(1).env.value(QStringLiteral("OTHER")), QStringLiteral("1"));

        // The other row is still in the draft, so this rename is refused.
        QVariantList clash = mcp.serverSnapshot();
        QVariantMap first = clash.at(0).toMap();
        first.insert(QStringLiteral("name"), QStringLiteral("beta"));
        clash[0] = first;
        mcp.applyServerSnapshot(clash);
        const QList<McpServerConfig> kept = host.configs();
        QCOMPARE(kept.size(), 2);
        QCOMPARE(kept.at(0).name, QStringLiteral("renamed"));
        QCOMPARE(kept.at(0).env.value(QStringLiteral("TOKEN")), QStringLiteral("secret"));
        QCOMPARE(kept.at(1).name, QStringLiteral("beta"));

        // A blank name does not delete the row. Remove does that.
        QVariantList blank = mcp.serverSnapshot();
        QVariantMap cleared = blank.at(0).toMap();
        cleared.insert(QStringLiteral("name"), QString());
        blank[0] = cleared;
        mcp.applyServerSnapshot(blank);
        QCOMPARE(host.configs().size(), 2);
        QCOMPARE(host.configs().at(0).name, QStringLiteral("renamed"));

        host.stopAll();
    }

    void editWithoutSavedNameStillKeepsEnv()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Store store;
        QVERIFY(store.open(dir.filePath(QStringLiteral("t.db"))));

        McpHost host;
        host.setConfigPath(dir.filePath(QStringLiteral("mcp.json")));
        McpServerConfig alpha;
        alpha.name = QStringLiteral("alpha");
        alpha.command = QStringLiteral("/bin/true");
        alpha.enabled = false;
        alpha.env.insert(QStringLiteral("TOKEN"), QStringLiteral("secret"));
        host.replaceConfigs({alpha});

        McpController mcp(&host, &store);
        QVariantMap row = mcp.serverSnapshot().at(0).toMap();
        row.remove(QStringLiteral("savedName"));
        row.insert(QStringLiteral("command"), QStringLiteral("/bin/false"));
        mcp.applyServerSnapshot({row});

        const QList<McpServerConfig> cfgs = host.configs();
        QCOMPARE(cfgs.size(), 1);
        QCOMPARE(cfgs.at(0).name, QStringLiteral("alpha"));
        QCOMPARE(cfgs.at(0).command, QStringLiteral("/bin/false"));
        QCOMPARE(cfgs.at(0).env.value(QStringLiteral("TOKEN")), QStringLiteral("secret"));
        host.stopAll();
    }
};

QTEST_MAIN(TestMcpSnapshot)
#include "test_mcp_snapshot.moc"
