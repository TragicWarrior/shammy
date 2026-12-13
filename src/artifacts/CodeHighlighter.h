#pragma once

#include <QColor>
#include <QObject>
#include <QString>
#include <QTextDocument>

class CodeHighlightEngine;

// Colours the code of a chat code block: comments, strings, numbers, and
// keywords for the languages that turn up in chat. It only paints over the
// document's text as it changes, so the stored text stays plain and copying
// and selecting keep working. One instance per text area, set up from QML.
class CodeHighlighter : public QObject
{
    Q_OBJECT
    // The text area's document, set once from QML. The highlighter works on
    // it while a reply streams; it never replaces the document.
    Q_PROPERTY(QTextDocument *document READ document WRITE setDocument)
    Q_PROPERTY(QString language READ language WRITE setLanguage NOTIFY languageChanged)
    Q_PROPERTY(QColor commentColor READ commentColor WRITE setCommentColor)
    Q_PROPERTY(QColor stringColor READ stringColor WRITE setStringColor)
    Q_PROPERTY(QColor keywordColor READ keywordColor WRITE setKeywordColor)
    Q_PROPERTY(QColor numberColor READ numberColor WRITE setNumberColor)
public:
    explicit CodeHighlighter(QObject *parent = nullptr);
    ~CodeHighlighter() override;

    // Makes the type usable from QML as Shammy.Highlight.CodeHighlighter.
    static void registerType();

    QTextDocument *document() const { return m_document; }
    void setDocument(QTextDocument *doc);

    QString language() const { return m_language; }
    void setLanguage(const QString &language);

    QColor commentColor() const { return m_commentColor; }
    void setCommentColor(const QColor &c);
    QColor stringColor() const { return m_stringColor; }
    void setStringColor(const QColor &c);
    QColor keywordColor() const { return m_keywordColor; }
    void setKeywordColor(const QColor &c);
    QColor numberColor() const { return m_numberColor; }
    void setNumberColor(const QColor &c);

signals:
    void languageChanged();

private:
    QTextDocument *m_document = nullptr;
    CodeHighlightEngine *m_engine = nullptr;
    QString m_language;
    QColor m_commentColor {QStringLiteral("#7d7d7d")};
    QColor m_stringColor {QStringLiteral("#98c379")};
    QColor m_keywordColor {QStringLiteral("#82aaff")};
    QColor m_numberColor {QStringLiteral("#d19a66")};
};