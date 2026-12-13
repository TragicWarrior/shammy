#include "artifacts/CodeHighlighter.h"

#include <QRegularExpression>
#include <QtQuick/QQuickTextDocument>
#include <QSet>
#include <QStringList>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QtQml/qqml.h>

namespace
{

// How a language colours its text. Small on purpose: comments, strings,
// numbers, and keywords for the languages that turn up in chat.
enum Family
{
    Plain, // unknown, or "table": left exactly as it is
    Python,
    Shell,
    Sql,
    Json,
    Yaml,
    Clike, // C, C++, Java, JavaScript, TypeScript, Go, Rust and friends
};

Family familyFor(const QString &raw)
{
    const QString lang = raw.trimmed().toLower();
    if (lang == QLatin1String("python") || lang == QLatin1String("py") || lang == QLatin1String("python3"))
        return Python;
    if (lang == QLatin1String("sh") || lang == QLatin1String("bash") || lang == QLatin1String("shell")
        || lang == QLatin1String("zsh") || lang == QLatin1String("console"))
        return Shell;
    if (lang == QLatin1String("sql"))
        return Sql;
    if (lang == QLatin1String("json"))
        return Json;
    if (lang == QLatin1String("yaml") || lang == QLatin1String("yml"))
        return Yaml;
    static const QSet<QString> clike = {
        QStringLiteral("c"),
        QStringLiteral("h"),
        QStringLiteral("cpp"),
        QStringLiteral("c++"),
        QStringLiteral("cc"),
        QStringLiteral("cxx"),
        QStringLiteral("hpp"),
        QStringLiteral("java"),
        QStringLiteral("js"),
        QStringLiteral("javascript"),
        QStringLiteral("jsx"),
        QStringLiteral("mjs"),
        QStringLiteral("ts"),
        QStringLiteral("typescript"),
        QStringLiteral("tsx"),
        QStringLiteral("go"),
        QStringLiteral("rust"),
        QStringLiteral("rs"),
        QStringLiteral("csharp"),
        QStringLiteral("cs"),
        QStringLiteral("kotlin"),
        QStringLiteral("kt"),
        QStringLiteral("swift"),
        QStringLiteral("php"),
        QStringLiteral("dart"),
        QStringLiteral("scala"),
    };
    if (clike.contains(lang))
        return Clike;
    return Plain;
}

QString keywordPattern(const QStringList &words)
{
    QStringList escaped;
    escaped.reserve(words.size());
    for (const QString &w : words)
        escaped << QRegularExpression::escape(w);
    return QStringLiteral("\\b(?:") + escaped.join(QLatin1Char('|')) + QStringLiteral(")\\b");
}

QStringList pythonKeywords()
{
    return {
        QStringLiteral("and"),   QStringLiteral("as"),      QStringLiteral("assert"),
        QStringLiteral("async"), QStringLiteral("await"),   QStringLiteral("break"),
        QStringLiteral("class"), QStringLiteral("continue"), QStringLiteral("def"),
        QStringLiteral("del"),   QStringLiteral("elif"),    QStringLiteral("else"),
        QStringLiteral("except"), QStringLiteral("finally"), QStringLiteral("for"),
        QStringLiteral("from"),  QStringLiteral("global"),  QStringLiteral("if"),
        QStringLiteral("import"), QStringLiteral("in"),    QStringLiteral("is"),
        QStringLiteral("lambda"), QStringLiteral("nonlocal"), QStringLiteral("not"),
        QStringLiteral("or"),    QStringLiteral("pass"),    QStringLiteral("raise"),
        QStringLiteral("return"), QStringLiteral("try"),   QStringLiteral("while"),
        QStringLiteral("with"),  QStringLiteral("yield"),   QStringLiteral("True"),
        QStringLiteral("False"), QStringLiteral("None"),    QStringLiteral("self"),
    };
}

QStringList shellKeywords()
{
    return {
        QStringLiteral("if"),      QStringLiteral("then"),   QStringLiteral("else"),
        QStringLiteral("elif"),    QStringLiteral("fi"),     QStringLiteral("for"),
        QStringLiteral("while"),   QStringLiteral("until"),  QStringLiteral("do"),
        QStringLiteral("done"),    QStringLiteral("case"),   QStringLiteral("esac"),
        QStringLiteral("function"), QStringLiteral("in"),    QStringLiteral("return"),
        QStringLiteral("export"),  QStringLiteral("local"),  QStringLiteral("readonly"),
        QStringLiteral("unset"),   QStringLiteral("shift"),  QStringLiteral("source"),
        QStringLiteral("alias"),   QStringLiteral("set"),    QStringLiteral("eval"),
        QStringLiteral("exec"),    QStringLiteral("trap"),
    };
}

QStringList sqlKeywords()
{
    return {
        QStringLiteral("select"),  QStringLiteral("from"),    QStringLiteral("where"),
        QStringLiteral("insert"),  QStringLiteral("into"),    QStringLiteral("values"),
        QStringLiteral("update"),  QStringLiteral("set"),     QStringLiteral("delete"),
        QStringLiteral("create"),  QStringLiteral("drop"),    QStringLiteral("alter"),
        QStringLiteral("table"),   QStringLiteral("add"),     QStringLiteral("index"),
        QStringLiteral("view"),    QStringLiteral("join"),    QStringLiteral("inner"),
        QStringLiteral("left"),    QStringLiteral("right"),   QStringLiteral("outer"),
        QStringLiteral("full"),    QStringLiteral("cross"),   QStringLiteral("on"),
        QStringLiteral("group"),   QStringLiteral("by"),      QStringLiteral("order"),
        QStringLiteral("having"),  QStringLiteral("limit"),   QStringLiteral("offset"),
        QStringLiteral("distinct"), QStringLiteral("as"),     QStringLiteral("and"),
        QStringLiteral("or"),      QStringLiteral("not"),     QStringLiteral("null"),
        QStringLiteral("like"),    QStringLiteral("between"), QStringLiteral("in"),
        QStringLiteral("exists"),  QStringLiteral("union"),   QStringLiteral("all"),
        QStringLiteral("case"),    QStringLiteral("when"),    QStringLiteral("then"),
        QStringLiteral("else"),    QStringLiteral("end"),     QStringLiteral("primary"),
        QStringLiteral("key"),     QStringLiteral("foreign"), QStringLiteral("references"),
        QStringLiteral("default"), QStringLiteral("count"),   QStringLiteral("sum"),
        QStringLiteral("avg"),     QStringLiteral("min"),     QStringLiteral("max"),
    };
}

QStringList clikeKeywords()
{
    return {
        QStringLiteral("auto"),     QStringLiteral("bool"),      QStringLiteral("char"),
        QStringLiteral("double"),   QStringLiteral("float"),     QStringLiteral("int"),
        QStringLiteral("long"),     QStringLiteral("short"),     QStringLiteral("signed"),
        QStringLiteral("unsigned"), QStringLiteral("void"),      QStringLiteral("const"),
        QStringLiteral("constexpr"), QStringLiteral("static"),   QStringLiteral("extern"),
        QStringLiteral("inline"),   QStringLiteral("struct"),    QStringLiteral("class"),
        QStringLiteral("union"),    QStringLiteral("enum"),      QStringLiteral("typedef"),
        QStringLiteral("template"), QStringLiteral("namespace"), QStringLiteral("using"),
        QStringLiteral("public"),   QStringLiteral("private"),   QStringLiteral("protected"),
        QStringLiteral("virtual"),  QStringLiteral("override"),  QStringLiteral("final"),
        QStringLiteral("friend"),   QStringLiteral("operator"),  QStringLiteral("this"),
        QStringLiteral("nullptr"),  QStringLiteral("NULL"),      QStringLiteral("true"),
        QStringLiteral("false"),    QStringLiteral("if"),        QStringLiteral("else"),
        QStringLiteral("for"),      QStringLiteral("while"),     QStringLiteral("do"),
        QStringLiteral("switch"),   QStringLiteral("case"),      QStringLiteral("default"),
        QStringLiteral("break"),    QStringLiteral("continue"),  QStringLiteral("return"),
        QStringLiteral("goto"),     QStringLiteral("sizeof"),    QStringLiteral("try"),
        QStringLiteral("catch"),    QStringLiteral("throw"),     QStringLiteral("new"),
        QStringLiteral("delete"),   QStringLiteral("func"),      QStringLiteral("var"),
        QStringLiteral("let"),      QStringLiteral("function"),  QStringLiteral("import"),
        QStringLiteral("export"),   QStringLiteral("from"),      QStringLiteral("as"),
        QStringLiteral("async"),    QStringLiteral("await"),     QStringLiteral("typeof"),
        QStringLiteral("instanceof"), QStringLiteral("extends"), QStringLiteral("super"),
        QStringLiteral("yield"),    QStringLiteral("of"),        QStringLiteral("in"),
        QStringLiteral("interface"), QStringLiteral("type"),     QStringLiteral("fn"),
        QStringLiteral("mut"),      QStringLiteral("match"),     QStringLiteral("impl"),
        QStringLiteral("pub"),      QStringLiteral("use"),       QStringLiteral("mod"),
        QStringLiteral("crate"),    QStringLiteral("trait"),     QStringLiteral("loop"),
        QStringLiteral("move"),     QStringLiteral("ref"),       QStringLiteral("chan"),
        QStringLiteral("defer"),    QStringLiteral("select"),    QStringLiteral("go"),
        QStringLiteral("map"),      QStringLiteral("package"),   QStringLiteral("range"),
    };
}

const QString kNumber = QStringLiteral("\\b\\d[\\d_]*(?:\\.[\\d_]+)?(?:[eE][+-]?\\d+)?\\b");
const QString kStrings = QStringLiteral("\"(?:[^\"\\\\\\n]|\\\\.)*\"|'(?:[^'\\\\\\n]|\\\\.)*'");
const QString kStringsBacktick =
    QStringLiteral("\"(?:[^\"\\\\\\n]|\\\\.)*\"|'(?:[^'\\\\\\n]|\\\\.)*'|`(?:[^`\\\\]|\\\\.)*`");
// The first word of a shell command. Keywords alone leave a block of
// commands looking plain, which is most of the bash in imported chats.
const QString kShellCommand =
    QStringLiteral("(?:^|[\\n;&|({])[ \\t]*\\K[A-Za-z_][\\w.+-]*");

} // namespace

// The highlighter itself: one per document, rebuilt when the language or the
// colours change. A multi-line comment (or a Python docstring) is tracked with
// the block state so its colour carries over to the next lines.
class CodeHighlightEngine : public QSyntaxHighlighter
{
public:
    explicit CodeHighlightEngine(QTextDocument *doc)
        : QSyntaxHighlighter(doc)
    {
    }

    void setLanguage(const QString &language)
    {
        m_family = familyFor(language);
        rebuild();
        rehighlight();
    }

    void setColors(const QColor &comment, const QColor &string, const QColor &keyword, const QColor &number)
    {
        m_comment = comment;
        m_string = string;
        m_keyword = keyword;
        m_number = number;
        rebuild();
        rehighlight();
    }

protected:
    void highlightBlock(const QString &text) override
    {
        if (!m_active)
            return;
        int start = 0;
        if (previousBlockState() == kInBlock)
        {
            const auto close = m_blockClose.match(text);
            if (!close.hasMatch())
            {
                setFormat(0, text.size(), m_blockFmt);
                setCurrentBlockState(kInBlock);
                return;
            }
            setFormat(0, close.capturedEnd(), m_blockFmt);
            start = close.capturedEnd();
        }
        while (start < text.size())
        {
            const auto m = m_master.match(text, start);
            if (!m.hasMatch())
                break;
            const int s = m.capturedStart();
            const int e = s + m.capturedLength();
            if (e <= s) // a zero-length match would never advance; stop here
                break;
            if (m.capturedStart(QStringLiteral("blockopen")) >= 0)
            {
                // The comment or docstring runs past this line.
                setFormat(s, text.size() - s, m_blockFmt);
                setCurrentBlockState(kInBlock);
                return;
            }
            if (m.capturedStart(QStringLiteral("block")) >= 0)
                setFormat(s, e - s, m_blockFmt);
            else if (m.capturedStart(QStringLiteral("lcom")) >= 0)
                setFormat(s, e - s, m_commentFmt);
            else if (m.capturedStart(QStringLiteral("str")) >= 0)
                setFormat(s, e - s, m_stringFmt);
            else if (m.capturedStart(QStringLiteral("num")) >= 0)
                setFormat(s, e - s, m_numberFmt);
            else if (m.capturedStart(QStringLiteral("kw")) >= 0
                     || m.capturedStart(QStringLiteral("cmd")) >= 0)
                setFormat(s, e - s, m_keywordFmt);
            start = e;
        }
        setCurrentBlockState(0);
    }

private:
    static constexpr int kInBlock = 1;

    void rebuild()
    {
        m_commentFmt.setForeground(QBrush(m_comment));
        m_stringFmt.setForeground(QBrush(m_string));
        m_keywordFmt.setForeground(QBrush(m_keyword));
        m_numberFmt.setForeground(QBrush(m_number));
        m_blockFmt = m_commentFmt;
        m_master = QRegularExpression();
        m_blockClose = QRegularExpression();
        m_active = false;
        if (m_family == Plain)
            return;
        QString blockOpen;
        QString blockClose;
        QString lineComment;
        QString strings = kStrings;
        QString keywords;
        QString command;
        switch (m_family)
        {
        case Python:
            blockOpen = QStringLiteral("\"\"\"|'''");
            blockClose = QStringLiteral("\"\"\"|'''");
            lineComment = QStringLiteral("#[^\\n]*");
            keywords = keywordPattern(pythonKeywords());
            m_blockFmt = m_stringFmt; // a docstring reads as a string
            break;
        case Shell:
            lineComment = QStringLiteral("#[^\\n]*");
            strings = kStringsBacktick;
            keywords = keywordPattern(shellKeywords());
            command = kShellCommand;
            break;
        case Sql:
            blockOpen = QStringLiteral("/\\*");
            blockClose = QStringLiteral("\\*/");
            lineComment = QStringLiteral("--[^\\n]*");
            keywords = keywordPattern(sqlKeywords());
            break;
        case Json:
            keywords = keywordPattern({QStringLiteral("true"), QStringLiteral("false"), QStringLiteral("null")});
            break;
        case Yaml:
            lineComment = QStringLiteral("#[^\\n]*");
            break;
        case Clike:
            blockOpen = QStringLiteral("/\\*");
            blockClose = QStringLiteral("\\*/");
            // A "//" inside a URL is not a comment.
            lineComment = QStringLiteral("(?<!:)//[^\\n]*");
            strings = kStringsBacktick;
            keywords = keywordPattern(clikeKeywords());
            break;
        case Plain:
            break;
        }
        QString pattern;
        if (!blockOpen.isEmpty())
        {
            pattern += QStringLiteral("(?<block>(?:%1)[\\s\\S]*?(?:%2))|(?<blockopen>(?:%1))|")
                           .arg(blockOpen, blockClose);
        }
        if (!lineComment.isEmpty())
            pattern += QStringLiteral("(?<lcom>%1)|").arg(lineComment);
        pattern += QStringLiteral("(?<str>%1)|(?<num>%2)").arg(strings, kNumber);
        if (!keywords.isEmpty())
            pattern += QStringLiteral("|(?<kw>%1)").arg(keywords);
        if (!command.isEmpty())
            pattern += QStringLiteral("|(?<cmd>%1)").arg(command);
        m_master = QRegularExpression(pattern);
        if (!blockOpen.isEmpty())
            m_blockClose = QRegularExpression(blockClose);
        m_active = m_master.isValid() && !pattern.isEmpty();
    }

    Family m_family = Plain;
    bool m_active = false;
    QColor m_comment {QStringLiteral("#7d7d7d")};
    QColor m_string {QStringLiteral("#98c379")};
    QColor m_keyword {QStringLiteral("#82aaff")};
    QColor m_number {QStringLiteral("#d19a66")};
    QRegularExpression m_master;
    QRegularExpression m_blockClose;
    QTextCharFormat m_commentFmt;
    QTextCharFormat m_stringFmt;
    QTextCharFormat m_keywordFmt;
    QTextCharFormat m_numberFmt;
    QTextCharFormat m_blockFmt;
};

CodeHighlighter::CodeHighlighter(QObject *parent)
    : QObject(parent)
{
}

CodeHighlighter::~CodeHighlighter()
{
    // The engine is a child of the document, so the document may already
    // have deleted it. destroyed() clears the pointer in that case.
    delete m_engine;
}

void CodeHighlighter::registerType()
{
    static const bool done = []() {
        qmlRegisterType<CodeHighlighter>("Shammy.Highlight", 1, 0, "CodeHighlighter");
        return true;
    }();
    Q_UNUSED(done);
}

void CodeHighlighter::setDocumentObject(QObject *object)
{
    if (m_documentObject == object)
        return;
    if (m_documentObject)
        disconnect(m_documentObject, nullptr, this, nullptr);
    m_documentObject = object;
    if (!object)
    {
        setDocument(nullptr);
        return;
    }
    if (auto *quick = qobject_cast<QQuickTextDocument *>(object))
    {
        connect(quick, &QQuickTextDocument::textDocumentChanged, this, [this, quick]() {
            if (m_documentObject == quick)
                setDocument(quick->textDocument());
        });
        setDocument(quick->textDocument());
        return;
    }
    setDocument(qobject_cast<QTextDocument *>(object));
}

void CodeHighlighter::setDocument(QTextDocument *doc)
{
    if (m_document == doc)
        return;
    if (m_document)
        disconnect(m_document, nullptr, this, nullptr);
    QObject *previous = m_engine;
    m_engine = nullptr;
    delete previous;
    m_document = doc;
    if (!m_document)
        return;
    m_engine = new CodeHighlightEngine(m_document);
    // The document owns the engine. When it goes first, forget the pointer
    // instead of deleting it again from this wrapper.
    connect(m_engine, &QObject::destroyed, this, [this]() {
        m_engine = nullptr;
    });
    connect(m_document, &QObject::destroyed, this, [this]() {
        m_document = nullptr;
        m_engine = nullptr;
    });
    m_engine->setColors(m_commentColor, m_stringColor, m_keywordColor, m_numberColor);
    m_engine->setLanguage(m_language);
}

void CodeHighlighter::setLanguage(const QString &language)
{
    if (m_language == language)
        return;
    m_language = language;
    if (m_engine)
        m_engine->setLanguage(language);
    emit languageChanged();
}

void CodeHighlighter::setCommentColor(const QColor &c)
{
    if (m_commentColor == c)
        return;
    m_commentColor = c;
    if (m_engine)
        m_engine->setColors(m_commentColor, m_stringColor, m_keywordColor, m_numberColor);
}

void CodeHighlighter::setStringColor(const QColor &c)
{
    if (m_stringColor == c)
        return;
    m_stringColor = c;
    if (m_engine)
        m_engine->setColors(m_commentColor, m_stringColor, m_keywordColor, m_numberColor);
}

void CodeHighlighter::setKeywordColor(const QColor &c)
{
    if (m_keywordColor == c)
        return;
    m_keywordColor = c;
    if (m_engine)
        m_engine->setColors(m_commentColor, m_stringColor, m_keywordColor, m_numberColor);
}

void CodeHighlighter::setNumberColor(const QColor &c)
{
    if (m_numberColor == c)
        return;
    m_numberColor = c;
    if (m_engine)
        m_engine->setColors(m_commentColor, m_stringColor, m_keywordColor, m_numberColor);
}