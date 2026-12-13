#include "artifacts/CodeHighlighter.h"

#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextLayout>
#include <QtTest>

// The highlighter only paints over the text area's document: the stored text
// stays plain, and a selection the user made survives.

namespace
{

// setFormat() writes the block layout's formats (what the text area draws),
// not the document's fragment collection, so read the colour back from there.
QColor colorAt(const QTextDocument &doc, int pos)
{
    const QTextBlock block = doc.findBlock(pos);
    if (!block.isValid())
        return QColor();
    const int offset = pos - block.position();
    for (const QTextLayout::FormatRange &range : block.layout()->formats())
    {
        if (range.start <= offset && offset < range.start + range.length)
            return range.format.foreground().color();
    }
    return QColor(); // no range covers the position: the text stays plain
}

// A highlighter with clearly distinct colours, already attached to the doc.
CodeHighlighter *highlight(QTextDocument *doc, const QString &language)
{
    // A real text area always carries a document layout, and Qt only emits
    // contentsChange for inserted text while one exists — the highlighter
    // hears about streaming tokens through that signal.
    doc->documentLayout();
    auto *h = new CodeHighlighter(doc);
    h->setCommentColor(QColor(Qt::red));
    h->setStringColor(QColor(Qt::green));
    h->setKeywordColor(QColor(Qt::blue));
    h->setNumberColor(QColor(Qt::darkYellow));
    h->setLanguage(language);
    h->setDocument(doc);
    return h;
}

} // namespace

class TestCodeHighlight : public QObject
{
    Q_OBJECT

private slots:
    void aCppBlockColoursKeywordsStringsCommentsAndNumbers()
    {
        QTextDocument doc;
        const QString code = QStringLiteral("int v = 42; // set it\nconst char *s = \"hi\";");
        doc.setPlainText(code);
        const auto h = highlight(&doc, QStringLiteral("cpp"));

        QCOMPARE(colorAt(doc, 0), QColor(Qt::blue));       // int
        QCOMPARE(colorAt(doc, 8), QColor(Qt::darkYellow)); // 42
        QCOMPARE(colorAt(doc, 12), QColor(Qt::red));       // // set it
        QCOMPARE(colorAt(doc, 22), QColor(Qt::blue));      // const
        QCOMPARE(colorAt(doc, 38), QColor(Qt::green));     // the opening quote
        QCOMPARE(colorAt(doc, 41), QColor(Qt::green));     // the closing quote
        // The text itself is untouched: Copy and selection read plain text.
        QCOMPARE(doc.toPlainText(), code);
    }

    void aUrlInsideAStringIsNotAComment()
    {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("s = \"http://example.com\""));
        const auto h = highlight(&doc, QStringLiteral("javascript"));

        QCOMPARE(colorAt(doc, 4), QColor(Qt::green)); // the opening quote
        QCOMPARE(colorAt(doc, 10), QColor(Qt::green)); // the // inside
        QCOMPARE(colorAt(doc, 11), QColor(Qt::green));
    }

    void aPythonDocstringKeepsItsColourAcrossLines()
    {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("x = \"\"\"\nhello\n\"\"\"\ny = 1"));
        const auto h = highlight(&doc, QStringLiteral("python"));

        QCOMPARE(colorAt(doc, 4), QColor(Qt::green));       // the opening """
        QCOMPARE(colorAt(doc, 9), QColor(Qt::green));       // inside hello
        QCOMPARE(colorAt(doc, 15), QColor(Qt::green));      // the closing """
        QCOMPARE(colorAt(doc, 18), QColor());               // y stays plain
        QCOMPARE(colorAt(doc, 22), QColor(Qt::darkYellow)); // the 1
    }

    void aShellBlockColoursItsKeywordsAndStrings()
    {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("for f in *.md; do\n  echo \"$f\"  # each file\ndone"));
        const auto h = highlight(&doc, QStringLiteral("bash"));

        QCOMPARE(colorAt(doc, 0), QColor(Qt::blue)); // for
        QCOMPARE(colorAt(doc, 25), QColor(Qt::green)); // "$f"
        QCOMPARE(colorAt(doc, 34), QColor(Qt::red)); // # each file
        // A command that is not a keyword still gets a colour.
        const int echoAt = doc.toPlainText().indexOf(QStringLiteral("echo"));
        QCOMPARE(colorAt(doc, echoAt), QColor(Qt::blue));
    }

    void aJsonBlockColoursStringsNumbersAndLiterals()
    {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("{\n  \"ok\": true,\n  \"n\": 3\n}"));
        const auto h = highlight(&doc, QStringLiteral("json"));
        const QString text = doc.toPlainText();

        QCOMPARE(colorAt(doc, text.indexOf(QLatin1Char('"'))), QColor(Qt::green));
        QCOMPARE(colorAt(doc, text.indexOf(QStringLiteral("true"))), QColor(Qt::blue));
        QCOMPARE(colorAt(doc, text.indexOf(QLatin1Char('3'))), QColor(Qt::darkYellow));
        QCOMPARE(doc.toPlainText(), text);
    }

    void anUnknownLanguageIsLeftPlain()
    {
        QTextDocument doc;
        const QString code = QStringLiteral("def x = 1  # note\n\"str\"");
        doc.setPlainText(code);
        const auto h = highlight(&doc, QStringLiteral("table"));

        QCOMPARE(colorAt(doc, 0), QColor()); // def
        QCOMPARE(colorAt(doc, 8), QColor()); // 1
        QCOMPARE(colorAt(doc, 11), QColor()); // #
        QCOMPARE(doc.toPlainText(), code);

        doc.setPlainText(code);
        const auto bare = highlight(&doc, QString());
        QCOMPARE(colorAt(doc, 0), QColor());
    }

    void aSelectionSurvivesRehighlighting()
    {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("def f():\n    return 1"));
        const auto h = highlight(&doc, QStringLiteral("python"));

        QTextCursor cursor(&doc);
        cursor.movePosition(QTextCursor::Start);
        cursor.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor, 3);
        QCOMPARE(cursor.selectionStart(), 0);
        QCOMPARE(cursor.selectionEnd(), 3);

        // The language is restated while the user holds a selection; the
        // highlighter must only repaint, never rebuild the document.
        h->setLanguage(QStringLiteral("json"));
        h->setLanguage(QStringLiteral("python"));
        QCOMPARE(cursor.selectionStart(), 0);
        QCOMPARE(cursor.selectionEnd(), 3);
        QCOMPARE(colorAt(doc, 0), QColor(Qt::blue)); // def is a keyword again
    }

    void streamingTokensKeepBeingColoured()
    {
        QTextDocument doc;
        doc.setPlainText(QStringLiteral("let x = 1"));
        const auto h = highlight(&doc, QStringLiteral("javascript"));
        QCOMPARE(colorAt(doc, 0), QColor(Qt::blue)); // let

        // More tokens arrive on a new block; it is coloured as it lands.
        doc.setPlainText(QStringLiteral("let x = 1\nconst y = 2"));
        QCOMPARE(colorAt(doc, 10), QColor(Qt::blue)); // const
        QCOMPARE(colorAt(doc, 20), QColor(Qt::darkYellow)); // 2
        QCOMPARE(doc.toPlainText(), QStringLiteral("let x = 1\nconst y = 2"));
    }
};

// Not GUILESS: forcing a document layout (which the streaming tests need)
// touches QFontDatabase, and Qt 6.10's QTEST_MAIN builds a QGuiApplication.
QTEST_MAIN(TestCodeHighlight)
#include "test_code_highlight.moc"