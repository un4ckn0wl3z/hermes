#pragma once
// Turning what OCR read into keys that find the same line again — on this PC or someone else's,
// whose OCR read it a little differently.

#include <QSet>
#include <QString>
#include <QStringList>

namespace textkey {

// What's shown and translated: the lines joined, spaces and quotes tidied.
QString clean(const QString &ocr);

struct Key {
    QString exact;      // for matching: lower case, no spaces or punctuation (but '?'), OCR look-alikes merged
    QString tmpl;       // the same with numbers as '#' and the player's name as '@' (empty: nothing variable)
    QStringList values; // the numbers / name taken out, in order ("{0}", "{1}" …)
};
Key key(const QString &clean, const QString &playerName = {});

// A translation of the concrete line → its template ("You got 25 gold" / "ได้ 25 ทอง" →
// "ได้ {0} ทอง"); empty when a value isn't in the translation as it was.
QString toTemplate(const QString &translation, const QStringList &values);
// "ได้ {0} ทอง" + {"40"} → "ได้ 40 ทอง"
QString fill(const QString &tmpl, const QStringList &values);

quint64 hash64(const QString &s);
QSet<quint32> trigrams(const QString &key);
double similarity(const QSet<quint32> &a, const QSet<quint32> &b); // Dice, 0–1
double editRatio(const QString &a, const QString &b);                 // 1 − edits / longer length

} // namespace textkey
