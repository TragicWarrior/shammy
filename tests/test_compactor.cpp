#include "compact/Compactor.h"

#include <QStringList>
#include <QtTest>

class TestCompactor : public QObject
{
    Q_OBJECT
private:
    static ChatMessage msg(const QString &role, const QString &content)
    {
        ChatMessage m;
        m.role = role;
        m.content = content;
        return m;
    }

private slots:
    void clampThreshold()
    {
        QCOMPARE(Compact::clampThreshold(80), 80);
        QCOMPARE(Compact::clampThreshold(10), Compact::kMinThresholdPct);
        QCOMPARE(Compact::clampThreshold(99), Compact::kMaxThresholdPct);
        QCOMPARE(Compact::clampThreshold(90), 90);
    }

    void parsePlainText()
    {
        const auto c = Compact::parseCommand(QStringLiteral("hello"));
        QVERIFY(c.name.isEmpty());
        QVERIFY(!c.passthrough);
    }

    void parseCompact()
    {
        const auto c = Compact::parseCommand(QStringLiteral("/compact"));
        QCOMPARE(c.name, QString("compact"));
        QVERIFY(c.args.isEmpty());
        QVERIFY(!c.passthrough);
    }

    void parseCompactArgs()
    {
        const auto c = Compact::parseCommand(QStringLiteral("/compact keep the auth bug"));
        QCOMPARE(c.name, QString("compact"));
        QCOMPARE(c.args, QString("keep the auth bug"));
    }

    void parseHelpCase()
    {
        const auto c = Compact::parseCommand(QStringLiteral("/Help"));
        QCOMPARE(c.name, QString("help"));
    }

    void parseEscape()
    {
        const auto c = Compact::parseCommand(QStringLiteral("//compact"));
        QVERIFY(c.name.isEmpty());
        QVERIFY(c.passthrough);
        QCOMPARE(c.args, QString("/compact"));
    }

    void parseBareSlash()
    {
        const auto c = Compact::parseCommand(QStringLiteral("/"));
        QVERIFY(c.name.isEmpty());
        QVERIFY(!c.passthrough);
    }

    void slashCatalog()
    {
        const auto all = Compact::slashCommands();
        QStringList names;
        for (const auto &c : all)
            names.append(c.name);
        QVERIFY(names.contains(QStringLiteral("compact")));
        QVERIFY(names.contains(QStringLiteral("help")));
        QVERIFY(names.contains(QStringLiteral("new")));
        QVERIFY(names.contains(QStringLiteral("quit")));
        QVERIFY(Compact::helpText().contains(QStringLiteral("/quit")));
        QVERIFY(Compact::unknownCommandText(QStringLiteral("nope")).contains(QStringLiteral("/nope")));
    }

    void matchingSlash()
    {
        QCOMPARE(Compact::matchingSlash(QStringLiteral("/")).size(), Compact::slashCommands().size());
        const auto c = Compact::matchingSlash(QStringLiteral("/c"));
        QCOMPARE(c.size(), 1);
        QCOMPARE(c.at(0).name, QString("compact"));
        const auto q = Compact::matchingSlash(QStringLiteral("/qu"));
        QCOMPARE(q.size(), 1);
        QCOMPARE(q.at(0).name, QString("quit"));
        QVERIFY(Compact::matchingSlash(QStringLiteral("/compact ")).isEmpty());
        QVERIFY(Compact::matchingSlash(QStringLiteral("//quit")).isEmpty());
        QVERIFY(Compact::matchingSlash(QStringLiteral("hello")).isEmpty());
        QVERIFY(Compact::matchingSlash(QStringLiteral("/nope")).isEmpty());
    }

    void planTooShort()
    {
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("hi")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("hello")));
        QVERIFY(!Compact::plan(msgs).canCompact());
        QVERIFY(!Compact::plan(msgs, 1).canCompact());
    }

    void planManualKeepsLastUserTurn()
    {
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("one")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a1")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("two")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a2")));
        QVERIFY(!Compact::plan(msgs, 2).canCompact());
        const auto p = Compact::plan(msgs, 1);
        QVERIFY(p.canCompact());
        QCOMPARE(p.summarized.size(), 2);
        QCOMPARE(p.tail.at(0).content, QString("two"));
    }

    void planKeepsLastTwoUserTurns()
    {
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("one")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a1")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("two")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a2")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("three")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a3")));
        const auto p = Compact::plan(msgs, 2);
        QVERIFY(p.canCompact());
        QCOMPARE(p.summarized.size(), 2);
        QCOMPARE(p.summarized.at(0).content, QString("one"));
        QCOMPARE(p.tail.size(), 4);
        QCOMPARE(p.tail.at(0).content, QString("two"));
    }

    void planDoesNotSplitToolTurn()
    {
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("old")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("old-a")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("use tool")));
        ChatMessage asst;
        asst.role = QStringLiteral("assistant");
        asst.content = QStringLiteral("calling");
        asst.toolCallsJson = QStringLiteral("[{}]");
        msgs.append(asst);
        ChatMessage tool;
        tool.role = QStringLiteral("tool");
        tool.content = QStringLiteral("result");
        msgs.append(tool);
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("done")));
        const auto p = Compact::plan(msgs, 1);
        QVERIFY(p.canCompact());
        QCOMPARE(p.tail.size(), 4);
        QCOMPARE(p.tail.at(0).role, QString("user"));
        QCOMPARE(p.tail.at(1).role, QString("assistant"));
        QCOMPARE(p.tail.at(2).role, QString("tool"));
    }

    void planForAPreSendKeepsTheNewMessage()
    {
        // The pre-send gate plans after the new user message is appended. With
        // the automatic keep of two user turns, the tail holds the second-newest
        // exchange plus the new message, so the prompt survives the summary.
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("old one")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a1")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("old two")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("a2")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("the new prompt")));
        const auto p = Compact::plan(msgs);
        QVERIFY(p.canCompact());
        QCOMPARE(p.summarized.size(), 2);
        QCOMPARE(p.summarized.at(0).content, QString("old one"));
        QCOMPARE(p.tail.size(), 3);
        QCOMPARE(p.tail.at(0).content, QString("old two"));
        QCOMPARE(p.tail.last().content, QString("the new prompt"));
    }

    void transcriptAndRequest()
    {
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("hi")));
        const QString t = Compact::transcript(msgs);
        QVERIFY(t.contains(QStringLiteral("user:")));
        QVERIFY(t.contains(QStringLiteral("hi")));
        const auto req = Compact::summaryRequest(t, QStringLiteral("keep paths"));
        QCOMPARE(req.size(), 2);
        QCOMPARE(req.at(0).role, QString("system"));
        QVERIFY(req.at(1).content.contains(QStringLiteral("keep paths")));
    }

    void transcriptFillsFromTheEnd()
    {
        // Each turn is clipped to 4,000 characters before the 24,000 budget,
        // so one huge turn still fits. Enough full turns overflow it.
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("user"),
                        QStringLiteral("OLDEST-MARKER") + QString(5000, QLatin1Char('A'))));
        for (int i = 0; i < 6; ++i)
        {
            msgs.append(msg(QStringLiteral("assistant"),
                            QStringLiteral("MID-%1-").arg(i) + QString(5000, QLatin1Char('M'))));
        }
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("KEEP-NEAR-TAIL")));
        const QString t = Compact::transcript(msgs);
        QVERIFY(t.contains(QStringLiteral("KEEP-NEAR-TAIL")));
        QVERIFY(t.contains(QStringLiteral("MID-5-")));
        QVERIFY(!t.contains(QStringLiteral("OLDEST-MARKER")));
        QVERIFY(t.startsWith(QStringLiteral("...")));
    }

    void transcriptCapsReasoningApartFromTheBody()
    {
        ChatMessage m = msg(QStringLiteral("assistant"), QString(5000, QLatin1Char('B')));
        m.reasoning = QStringLiteral("REASON-HEAD") + QString(5000, QLatin1Char('R'))
                      + QStringLiteral("REASON-TAIL");
        const QString t = Compact::transcript({m});
        const int head = t.indexOf(QStringLiteral("REASON-HEAD"));
        const int tail = t.indexOf(QStringLiteral("REASON-TAIL"));
        QVERIFY(head >= 0);
        QVERIFY(tail > head);
        QVERIFY(tail - head <= 800);
        QVERIFY(!t.contains(QString(4500, QLatin1Char('B'))));
    }

    void transcriptIncludesToolAndAttachmentNames()
    {
        ChatMessage user = msg(QStringLiteral("user"), QStringLiteral("look this up"));
        ContentPart image;
        image.type = QStringLiteral("image");
        image.title = QStringLiteral("diagram.png");
        image.imageDataUrl = QStringLiteral("data:image/png;base64,SHOULD-NOT-LEAK");
        user.attachments.append(image);
        ContentPart file;
        file.identifier = QStringLiteral("notes.md");
        user.attachments.append(file);

        ChatMessage asst = msg(QStringLiteral("assistant"), QStringLiteral("calling"));
        asst.toolCallsJson = QStringLiteral("[{\"function\":{\"name\":\"web_search\"}}]");
        ChatMessage tool = msg(QStringLiteral("tool"),
                               QStringLiteral("[web_search]\nfound the page RESULT-MARKER"));

        const QString t = Compact::transcript({user, asst, tool});
        QVERIFY(t.contains(QStringLiteral("[tool] web_search")));
        QVERIFY(t.contains(QStringLiteral("RESULT-MARKER")));
        QVERIFY(t.contains(QStringLiteral("[attachment] diagram.png")));
        QVERIFY(t.contains(QStringLiteral("[attachment] notes.md")));
        QVERIFY(!t.contains(QStringLiteral("SHOULD-NOT-LEAK")));
    }

    void transcriptKeepsPriorSummaryAndTheTurnsAfterIt()
    {
        QVector<ChatMessage> msgs;
        msgs.append(msg(QStringLiteral("system"),
                        QString(20000, QLatin1Char('P')) + QStringLiteral("PRIOR-SUMMARY-TAIL")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("NEW-DROPPED-TURN")));
        msgs.append(msg(QStringLiteral("assistant"), QStringLiteral("ack")));
        msgs.append(msg(QStringLiteral("user"), QStringLiteral("kept-latest")));
        const auto p = Compact::plan(msgs, 1);
        QVERIFY(p.canCompact());
        QCOMPARE(p.tail.at(0).content, QString("kept-latest"));
        const QString t = Compact::transcript(p.summarized);
        QVERIFY(t.contains(QStringLiteral("Previous summary:")));
        QVERIFY(t.contains(QStringLiteral("PRIOR-SUMMARY-TAIL")));
        QVERIFY(t.contains(QStringLiteral("NEW-DROPPED-TURN")));
        QVERIFY(!t.contains(QStringLiteral("kept-latest")));
        QVERIFY(!t.contains(QString(9000, QLatin1Char('P'))));
        const auto req = Compact::summaryRequest(t, {});
        QVERIFY(req.at(1).content.contains(QStringLiteral("PRIOR-SUMMARY-TAIL")));
        QVERIFY(req.at(1).content.contains(QStringLiteral("NEW-DROPPED-TURN")));
    }
};

QTEST_MAIN(TestCompactor)
#include "test_compactor.moc"
