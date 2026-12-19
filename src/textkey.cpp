#include "textkey.h"

#include <QRegularExpression>

namespace textkey {

static QString tidyQuotes(QString s)
{
    static const struct {
        const char16_t *from;
        const char16_t *to;
    } kMap[] = {{u"\u2018", u"'"}, {u"\u2019", u"'"}, {u"\u201A", u"'"}, {u"\u2032", u"'"}, {u"`", u"'"},  {u"\u00B4", u"'"},
                {u"\u201C", u"\""}, {u"\u201D", u"\""}, {u"\u201E", u"\""}, {u"\u2026", u"..."}, {u"\u2013", u"-"}, {u"\u2014", u" - "},
                {u"\u00A0", u" "}};
    for (const auto &m : kMap)
        s.replace(QString::fromUtf16(m.from), QString::fromUtf16(m.to));
    return s;
}

QString clean(const QString &ocr)
{
    QString s = tidyQuotes(ocr.normalized(QString::NormalizationForm_KC));
    static const QRegularExpression ws(QStringLiteral("\\s+"));
    s.replace(ws, QStringLiteral(" "));
    // a word cut over two lines: "some-" "thing"
    static const QRegularExpression hyph(QStringLiteral("(\\w)- (\\w)"));
    s.replace(hyph, QStringLiteral("\\1\\2"));
    return s.trimmed();
}

static const QRegularExpression &numberRe()
{
    static const QRegularExpression re(QStringLiteral("\\d(?:[\\d,.]*\\d)?"));
    return re;
}

// lower case, no spaces/punctuation but '?', '#' and '@'; letters OCR mixes up made one
static QString squash(const QString &s)
{
    QString out;
    out.reserve(s.size());
    for (QChar c : s) {
        if (c.isLetter()) {
            c = c.toLower();
            if (c == u'l')
                c = u'i';
            out += c;
        } else if (c.isDigit()) {
            out += c == u'0' ? u'o' : c == u'1' ? u'i' : c;
        } else if (c == u'?' || c == u'#' || c == u'@') {
            out += c;
        } else if (c == u'|' || c == u'!') {
            // '!' and 'l'/'I' are read for each other at the end of words: both dropped/merged
            if (c == u'|')
                out += u'i';
        }
    }
    return out;
}

Key key(const QString &clean, const QString &playerName)
{
    Key k;
    const QString lower = clean.toLower();
    k.exact = squash(lower);
    // the variable parts, in the order they're in the line
    struct Part {
        qsizetype at, len;
        QString value;
        QChar mark;
    };
    QList<Part> parts;
    auto it = numberRe().globalMatch(clean);
    while (it.hasNext()) {
        const auto m = it.next();
        parts.append({m.capturedStart(), m.capturedLength(), m.captured(), u'#'});
    }
    const QString name = playerName.trimmed();
    if (name.size() >= 2) {
        const QRegularExpression nameRe(QStringLiteral("\\b") + QRegularExpression::escape(name) + QStringLiteral("\\b"),
                                        QRegularExpression::CaseInsensitiveOption);
        auto ni = nameRe.globalMatch(clean);
        while (ni.hasNext()) {
            const auto m = ni.next();
            parts.append({m.capturedStart(), m.capturedLength(), m.captured(), u'@'});
        }
    }
    if (parts.isEmpty())
        return k;
    std::sort(parts.begin(), parts.end(), [](const Part &a, const Part &b) { return a.at < b.at; });
    QString t;
    qsizetype pos = 0;
    for (const auto &p : parts) {
        if (p.at < pos)
            continue; // overlapping (a number inside the name)
        t += lower.mid(pos, p.at - pos);
        t += p.mark;
        k.values << p.value;
        pos = p.at + p.len;
    }
    t += lower.mid(pos);
    k.tmpl = squash(t);
    return k;
}

QString toTemplate(const QString &translation, const QStringList &values)
{
    QString out;
    qsizetype pos = 0;
    for (int i = 0; i < values.size(); ++i) {
        const qsizetype at = translation.indexOf(values[i], pos, Qt::CaseInsensitive);
        if (at < 0)
            return {};
        out += translation.mid(pos, at - pos);
        out += QStringLiteral("{%1}").arg(i);
        pos = at + values[i].size();
    }
    out += translation.mid(pos);
    return out;
}

QString fill(const QString &tmpl, const QStringList &values)
{
    QString out = tmpl;
    for (int i = 0; i < values.size(); ++i)
        out.replace(QStringLiteral("{%1}").arg(i), values[i]);
    return out;
}

quint64 hash64(const QString &s)
{
    const QByteArray b = s.toUtf8();
    quint64 h = 1469598103934665603ull; // FNV-1a
    for (char c : b) {
        h ^= quint8(c);
        h *= 1099511628211ull;
    }
    return h;
}

QSet<quint32> trigrams(const QString &key)
{
    QSet<quint32> out;
    const QString s = QStringLiteral("  ") + key + QStringLiteral(" ");
    for (qsizetype i = 0; i + 3 <= s.size(); ++i)
        out.insert(quint32(qHash(QStringView(s).mid(i, 3))));
    return out;
}

double similarity(const QSet<quint32> &a, const QSet<quint32> &b)
{
    if (a.isEmpty() || b.isEmpty())
        return 0;
    const QSet<quint32> &small = a.size() < b.size() ? a : b, &big = a.size() < b.size() ? b : a;
    int common = 0;
    for (quint32 x : small)
        common += big.contains(x);
    return 2.0 * common / double(a.size() + b.size());
}

double editRatio(const QString &a, const QString &b)
{
    if (a == b)
        return 1;
    const qsizetype n = a.size(), m = b.size();
    if (!n || !m)
        return 0;
    QVector<int> prev(m + 1), cur(m + 1);
    for (qsizetype j = 0; j <= m; ++j)
        prev[j] = int(j);
    for (qsizetype i = 1; i <= n; ++i) {
        cur[0] = int(i);
        for (qsizetype j = 1; j <= m; ++j)
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1)});
        std::swap(prev, cur);
    }
    return 1.0 - double(prev[m]) / double(std::max(n, m));
}

} // namespace textkey
