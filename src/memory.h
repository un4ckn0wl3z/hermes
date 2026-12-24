#pragma once
// Translation memory: every line translated once is kept (SQLite, per game) and found again
// without asking a translator — exactly, as a template ("You got {0} gold"), or by being nearly
// the same (another OCR read it slightly differently). Packs (JSONL) carry a game's lines to other
// players.

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>
#include <QThread>
#include <QVector>

#include <optional>

class DbWriter;

class Memory : public QObject {
    Q_OBJECT
public:
    struct Entry {
        QString src, sp, th, by;
        bool human = false;
        int uses = 0;
        bool shared = false;
        qint64 updated = 0;
        // worked out when loaded
        QString exact, tmpl, tmplTh;
        QSet<quint32> grams;
    };
    struct Hit {
        QString th, by;
        bool human = false;
        double score = 1; // 1 exact / template, below: nearly the same
        QString kind;     // "exact", "template", "near"
    };

    explicit Memory(QObject *parent = nullptr);
    ~Memory() override;

    bool open(const QString &file, QString *err = nullptr); // the database file
    void setGame(const QString &game);                       // loads that game's lines
    QString game() const { return m_game; }

    // fuzzyMin: how alike a near line must be (0–1); shortLen: shorter keys need the same speaker
    std::optional<Hit> find(const QString &clean, const QString &speaker, const QString &player, double fuzzyMin = 0.9) const;
    void add(const QString &clean, const QString &speaker, const QString &th, const QString &by, bool human, const QString &player);
    void used(const QString &clean, const QString &speaker, const QString &player); // a hit was shown: counts for packs

    int count() const { return m_entries.size(); }
    int unshared() const;
    const QVector<Entry> &entries() const { return m_entries; }

    // packs: one JSON object per line, the first a header {"hermes":1,"game":…,"lang":"th"}
    QByteArray exportPack(bool onlyUnshared, const QString &player);
    int importPack(const QByteArray &jsonl, const QString &player, QString *err = nullptr); // lines added or improved

    static QString slug(const QString &name);

private:
    int findExact(const QString &exact, const QString &speaker, bool strictSpeaker) const;
    void index(int i, const QString &player);
    void write(const Entry &e);

    QString m_conn, m_game;
    QVector<Entry> m_entries;
    QHash<QString, QVector<int>> m_byExact, m_byTmpl;
    QHash<quint32, QVector<int>> m_postings;
    QThread m_thread;
    DbWriter *m_writer = nullptr;
    QString m_player; // the name the template index was built with
};
