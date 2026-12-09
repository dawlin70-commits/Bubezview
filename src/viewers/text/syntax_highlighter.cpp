/**
 * @file syntax_highlighter.cpp
 * @brief Implementation of the native multi-language syntax highlighter.
 */

#include "syntax_highlighter.h"
#include <QFont>
#include <QColor>

TextSyntaxHighlighter::TextSyntaxHighlighter(QTextDocument *parent, bool isDark)
    : QSyntaxHighlighter(parent)
    , m_isDark(isDark)
{
    setupRules();
}

void TextSyntaxHighlighter::applyTheme(bool isDark)
{
    if (m_isDark != isDark) {
        m_isDark = isDark;
        setupRules();
        rehighlight();
    }
}

void TextSyntaxHighlighter::setHighlightingEnabled(bool enabled, bool rehighlightNow)
{
    if (m_enabled != enabled) {
        m_enabled = enabled;
        if (rehighlightNow) {
            rehighlight();
        }
    }
}

void TextSyntaxHighlighter::setupRules()
{
    m_rules.clear();

    // 1. Color Palettes
    const QColor keywordColor  = m_isDark ? QColor("#c678dd") : QColor("#7928ca"); // Purple / Magenta
    const QColor typeColor     = m_isDark ? QColor("#61afef") : QColor("#0070f3"); // Cyan / Blue
    const QColor stringColor   = m_isDark ? QColor("#98c379") : QColor("#22863a"); // Green
    const QColor numberColor   = m_isDark ? QColor("#d19a66") : QColor("#b08800"); // Orange / Ochre
    const QColor commentColor  = m_isDark ? QColor("#7f848e") : QColor("#6a737d"); // Muted Gray
    const QColor preprocColor  = m_isDark ? QColor("#e06c75") : QColor("#d73a49"); // Red / Coral

    // 2. Text Formats
    QTextCharFormat keywordFormat;
    keywordFormat.setForeground(keywordColor);
    keywordFormat.setFontWeight(QFont::Bold);

    QTextCharFormat typeFormat;
    typeFormat.setForeground(typeColor);
    typeFormat.setFontWeight(QFont::Medium);

    QTextCharFormat numberFormat;
    numberFormat.setForeground(numberColor);

    m_stringFormat = QTextCharFormat();
    m_stringFormat.setForeground(stringColor);

    m_singleLineCommentFormat = QTextCharFormat();
    m_singleLineCommentFormat.setForeground(commentColor);
    m_singleLineCommentFormat.setFontItalic(true);

    m_multiLineCommentFormat = QTextCharFormat();
    m_multiLineCommentFormat.setForeground(commentColor);
    m_multiLineCommentFormat.setFontItalic(true);

    m_preprocessorFormat = QTextCharFormat();
    m_preprocessorFormat.setForeground(preprocColor);

    auto addRule = [this](const QString &pattern, const QTextCharFormat &fmt) {
        QRegularExpression rx(pattern);
        rx.optimize();
        m_rules.append({rx, fmt});
    };

    // 3. Combined Keyword Pattern (single compiled regex instead of 78 separate scans per line)
    addRule(QStringLiteral(
        "\\b(?:def|class|import|from|return|if|else|elif|for|while|"
        "try|except|finally|with|as|pass|break|continue|True|False|"
        "None|and|or|not|in|is|lambda|async|await|yield|"
        "struct|enum|namespace|template|typename|public|protected|private|"
        "const|static|constexpr|explicit|virtual|override|final|new|delete|"
        "switch|case|default|sizeof|typedef|using|function|let|var|null|"
        "undefined|fn|mut|pub|impl|trait|select|insert|update|where|join|"
        "echo|local|fi|done|esac)\\b"),
        keywordFormat);

    // 4. Combined Type Pattern (single compiled regex instead of 20 separate scans per line)
    addRule(QStringLiteral(
        "\\b(?:int|char|bool|float|double|void|size_t|int32_t|int64_t|"
        "uint32_t|uint64_t|QString|QByteArray|std|string|vector|auto|"
        "self|this|nullptr)\\b"),
        typeFormat);

    // 5. Numbers (Hex, Integers, Floats)
    addRule(QStringLiteral("\\b0x[0-9a-fA-F]+\\b"), numberFormat);
    addRule(QStringLiteral("\\b[0-9]+(?:\\.[0-9]+)?\\b"), numberFormat);

    // 6. Decorators / Annotations (@override, @property, etc.)
    addRule(QStringLiteral("@[a-zA-Z_][a-zA-Z0-9_]*"), m_preprocessorFormat);
}

namespace {

/**
 * @brief Checks if a leading '#' at @p hashPos starts a C/C++ preprocessor directive.
 * @param text Full line text.
 * @param hashPos Index of the '#' character.
 * @return Length of the directive token (including '#'), or 0 if it is a regular comment.
 */
int matchCppPreprocessorDirective(const QString &text, int hashPos)
{
    static const QRegularExpression directiveRx(QStringLiteral(
        "^#\\s*(?:include|define|undef|if|ifdef|ifndef|elif|else|endif|pragma|error|warning|line)\\b"));
    const QRegularExpressionMatch m = directiveRx.match(text.mid(hashPos));
    return m.hasMatch() ? m.capturedLength() : 0;
}

} // namespace

void TextSyntaxHighlighter::highlightBlock(const QString &text)
{
    if (!m_enabled) {
        setCurrentBlockState(0);
        return;
    }

    // 1. Apply lightweight token rules (keywords, types, numbers, decorators)
    for (const HighlightingRule &rule : m_rules) {
        QRegularExpressionMatchIterator it = rule.pattern.globalMatch(text);
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            setFormat(match.capturedStart(), match.capturedLength(), rule.format);
        }
    }

    // 2. Single-pass lexical scan for strings, preprocessor directives, and single/multi-line comments.
    //    This prevents comments inside strings (e.g. "https://..." or "#38bdf8") from breaking
    //    highlighting and preserves C/C++ preprocessor directives (#include, #define) over '#' comments.
    setCurrentBlockState(0);

    const int len = text.length();
    int i = 0;

    // Continue an open multi-line comment from the previous block
    if (previousBlockState() == 1) {
        const int endIdx = text.indexOf(QLatin1String("*/"));
        if (endIdx < 0) {
            setFormat(0, len, m_multiLineCommentFormat);
            setCurrentBlockState(1);
            return;
        }
        setFormat(0, endIdx + 2, m_multiLineCommentFormat);
        i = endIdx + 2;
    }

    bool onlyLeadingWhitespace = (i == 0);

    while (i < len) {
        const QChar ch = text.at(i);

        // Quoted strings ("..." or '...') — only format when a matching closing quote exists on the line
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\'')) {
            onlyLeadingWhitespace = false;
            int j = i + 1;
            bool closed = false;
            while (j < len) {
                if (text.at(j) == QLatin1Char('\\')) {
                    j += 2; // Skip escaped character
                    continue;
                }
                if (text.at(j) == ch) {
                    closed = true;
                    break;
                }
                ++j;
            }
            if (closed) {
                setFormat(i, j - i + 1, m_stringFormat);
                i = j + 1;
                continue;
            }
            ++i;
            continue;
        }

        // C/C++ single-line comment (//...) and multi-line comment (/* ... */)
        if (ch == QLatin1Char('/') && i + 1 < len) {
            const QChar next = text.at(i + 1);
            if (next == QLatin1Char('/')) {
                setFormat(i, len - i, m_singleLineCommentFormat);
                break;
            }
            if (next == QLatin1Char('*')) {
                const int endIdx = text.indexOf(QLatin1String("*/"), i + 2);
                if (endIdx < 0) {
                    setFormat(i, len - i, m_multiLineCommentFormat);
                    setCurrentBlockState(1);
                    break;
                }
                setFormat(i, endIdx + 2 - i, m_multiLineCommentFormat);
                i = endIdx + 2;
                onlyLeadingWhitespace = false;
                continue;
            }
        }

        // Hash: C/C++ preprocessor directive at line start vs Python/Shell/YAML comment
        if (ch == QLatin1Char('#')) {
            if (onlyLeadingWhitespace) {
                const int dirLen = matchCppPreprocessorDirective(text, i);
                if (dirLen > 0) {
                    setFormat(i, dirLen, m_preprocessorFormat);
                    i += dirLen;
                    onlyLeadingWhitespace = false;
                    continue;
                }
            }
            setFormat(i, len - i, m_singleLineCommentFormat);
            break;
        }

        // SQL / Lua single-line comment (-- followed by whitespace, '-', or EOL, avoiding C++ i-- / --i)
        if (ch == QLatin1Char('-') && i + 1 < len && text.at(i + 1) == QLatin1Char('-')) {
            if (i + 2 == len || text.at(i + 2).isSpace() || text.at(i + 2) == QLatin1Char('-')) {
                setFormat(i, len - i, m_singleLineCommentFormat);
                break;
            }
        }

        if (!ch.isSpace()) {
            onlyLeadingWhitespace = false;
        }
        ++i;
    }
}
