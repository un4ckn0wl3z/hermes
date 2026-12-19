#include "memory.h"
#include "textkey.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QUuid>

static const char *kSchema = "CREATE TABLE IF NOT EXISTS lines(game TEXT NOT NULL, src TEXT NOT NULL, sp TEXT NOT NULL DEFAULT '', th TEXT NOT NULL,"
                             " by TEXT, human INTEGER DEFAULT 0, uses INTEGER DEFAULT 0, shared INTEGER DEFAULT 0, updated INTEGER,"
                             " PRIMARY KEY(game, src, sp))";

// Writes go to their own thread (and connection): finding and showing a line never waits on disk.
class DbWriter : public QObject {
    Q_OBJECT
public:
    explicit DbWriter(QString file) : m_file(std::move(file)) {}
public slots:
    void upsert(const QString &game, const QString &src, const QString &sp, const QString &th, const QString &by, bool human, int uses, bool shared,
                qint64 updated)
    {
        if (!ensure())
            return;
        QSqlQuery q(QSqlDatabase::database(m_conn));
        q.prepare("INSERT INTO lines(game,src,sp,th,by,human,uses,shared,updated) VALUES(?,?,?,?,?,?,?,?,?) "
                  "ON CONFLICT(game,src,sp) DO UPDATE SET th=excluded.th, by=excluded.by, human=excluded.human, uses=excluded.uses, "
                  "shared=excluded.shared, updated=excluded.updated");
        q.addBindValue(game);
        q.addBindValue(src);
        q.addBindValue(sp.isNull() ? QStringLiteral("") : sp); // NOT NULL: no speaker is ''
        q.addBindValue(th);
        q.addBindValue(by);
        q.addBindValue(human ? 1 : 0);
        q.addBindValue(uses);
        q.addBindValue(shared ? 1 : 0);
        q.addBindValue(updated);
        if (!q.exec())
            qWarning("memory: can't save a line: %s", qPrintable(q.lastError().text()));
    }
    void markShared(const QString &game)
    {
        if (!ensure())
            return;
        QSqlQuery q(QSqlDatabase::database(m_conn));
        q.prepare("UPDATE lines SET shared=1 WHERE game=?");
        q.addBindValue(game);
        q.exec();
    }
    void closeDb()
    {
        if (!m_conn.isEmpty()) {
            QSqlDatabase::database(m_conn).close();
            const QString c = m_conn;
            m_conn.clear();
            QSqlDatabase::removeDatabase(c);
        }
    }

private:
    bool ensure()
    {
        if (!m_conn.isEmpty())
            return true;
        m_conn = QStringLiteral("hermes-writer-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_conn);
        db.setDatabaseName(m_file);
        if (!db.open()) {
            qWarning("memory: can't open %s for writing", qPrintable(m_file));
            return false;
        }
        QSqlQuery(db).exec("PRAGMA journal_mode=WAL");
        QSqlQuery(db).exec("PRAGMA synchronous=NORMAL");
        return true;
    }
    QString m_file, m_conn;
};

Memory::Memory(QObject *parent) : QObject(parent) {}

Memory::~Memory()
{
    if (m_writer) {
        QMetaObject::invokeMethod(m_writer, "closeDb", Qt::BlockingQueuedConnection);
        m_thread.quit();
        m_thread.wait();
        delete m_writer;
    }
    if (!m_conn.isEmpty()) {
        QSqlDatabase::database(m_conn).close();
        const QString c = m_conn;
        m_conn.clear();
        QSqlDatabase::removeDatabase(c);
    }
}

bool Memory::open(const QString &file, QString *err)
{
    m_conn = QStringLiteral("hermes-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_conn);
    db.setDatabaseName(file);
    if (!db.open()) {
        if (err)
            *err = db.lastError().text();
        return false;
    }
    QSqlQuery q(db);
    q.exec("PRAGMA journal_mode=WAL");
    if (!q.exec(kSchema)) {
        if (err)
            *err = q.lastError().text();
        return false;
    }
    m_writer = new DbWriter(file);
    m_writer->moveToThread(&m_thread);
    m_thread.setObjectName(QStringLiteral("memory writer"));
    m_thread.start(QThread::LowPriority);
    return true;
}

QString Memory::slug(const QString &name)
{
    QString s = name.toLower().normalized(QString::NormalizationForm_KD);
    static const QRegularExpression bad(QStringLiteral("[^a-z0-9\\x{0E00}-\\x{0E7F}]+"));
    s.replace(bad, QStringLiteral("-"));
    while (s.startsWith(u'-'))
        s.remove(0, 1);
    while (s.endsWith(u'-'))
        s.chop(1);
    return s.isEmpty() ? QStringLiteral("game") : s;
}

void Memory::setGame(const QString &game)
{
    m_game = game;
    m_entries.clear();
    m_byExact.clear();
    m_byTmpl.clear();
    m_postings.clear();
    if (m_conn.isEmpty())
        return;
    QSqlQuery q(QSqlDatabase::database(m_conn));
    q.prepare("SELECT src, sp, th, by, human, uses, shared, updated FROM lines WHERE game=?");
    q.addBindValue(game);
    q.exec();
    while (q.next()) {
        Entry e;
        e.src = q.value(0).toString();
        e.sp = q.value(1).toString();
        e.th = q.value(2).toString();
        e.by = q.value(3).toString();
        e.human = q.value(4).toInt() != 0;
        e.uses = q.value(5).toInt();
        e.shared = q.value(6).toInt() != 0;
        e.updated = q.value(7).toLongLong();
        m_entries.append(e);
    }
    for (int i = 0; i < m_entries.size(); ++i)
        index(i, m_player);
    qInfo("memory: %lld lines for %s", qlonglong(m_entries.size()), qPrintable(game));
}

void Memory::index(int i, const QString &player)
{
    Entry &e = m_entries[i];
    const textkey::Key k = textkey::key(e.src, player);
    e.exact = k.exact;
    m_byExact[e.exact].append(i);
    e.tmpl.clear();
    e.tmplTh.clear();
    if (!k.tmpl.isEmpty()) {
        e.tmplTh = textkey::toTemplate(e.th, k.values);
        if (!e.tmplTh.isEmpty()) {
            e.tmpl = k.tmpl;
            m_byTmpl[e.tmpl].append(i);
        }
    }
    if (e.exact.size() >= 12) {
        e.grams = textkey::trigrams(e.exact);
        for (quint32 g : std::as_const(e.grams))
            m_postings[g].append(i);
    }
}

// the best line among those with this key: same speaker, then none given, then a person's, then most used
static int best(const QVector<Memory::Entry> &all, const QVector<int> &ids, const QString &speaker, bool strictSpeaker)
{
    int pick = -1, pickScore = -1;
    for (int i : ids) {
        const auto &e = all[i];
        int s = 0;
        if (!speaker.isEmpty() && e.sp.compare(speaker, Qt::CaseInsensitive) == 0)
            s += 1000;
        else if (e.sp.isEmpty())
            s += 500;
        else if (strictSpeaker)
            continue; // a short line said by someone else: may need other words
        if (e.human)
            s += 200;
        s += std::min(e.uses, 199);
        if (s > pickScore) {
            pickScore = s;
            pick = i;
        }
    }
    return pick;
}

int Memory::findExact(const QString &exact, const QString &speaker, bool strictSpeaker) const
{
    auto it = m_byExact.constFind(exact);
    if (it == m_byExact.constEnd())
        return -1;
    return best(m_entries, *it, speaker, strictSpeaker);
}

std::optional<Memory::Hit> Memory::find(const QString &clean, const QString &speaker, const QString &player, double fuzzyMin) const
{
    if (clean.isEmpty())
        return std::nullopt;
    if (player != m_player) { // the name changed: build the template index again
        auto *self = const_cast<Memory *>(this);
        self->m_player = player;
        self->m_byExact.clear();
        self->m_byTmpl.clear();
        self->m_postings.clear();
        for (int i = 0; i < m_entries.size(); ++i)
            self->index(i, player);
    }
    const textkey::Key k = textkey::key(clean, player);
    const bool strict = k.exact.size() < 12 && !speaker.isEmpty();
    if (int i = findExact(k.exact, speaker, strict); i >= 0) {
        const auto &e = m_entries[i];
        return Hit{e.th, e.by, e.human, 1.0, QStringLiteral("exact")};
    }
    if (!k.tmpl.isEmpty()) {
        auto it = m_byTmpl.constFind(k.tmpl);
        if (it != m_byTmpl.constEnd()) {
            const int i = best(m_entries, *it, speaker, strict);
            if (i >= 0) {
                const auto &e = m_entries[i];
                return Hit{textkey::fill(e.tmplTh, k.values), e.by, e.human, 1.0, QStringLiteral("template")};
            }
        }
    }
    if (k.exact.size() < 12 || fuzzyMin >= 1)
        return std::nullopt;
    // nearly the same: the lines sharing the most three-letter pieces, then measured
    const QSet<quint32> grams = textkey::trigrams(k.exact);
    QHash<int, int> shared;
    for (quint32 g : grams) {
        auto it = m_postings.constFind(g);
        if (it == m_postings.constEnd() || it->size() > 4000)
            continue; // a piece in almost every line tells nothing
        for (int i : *it)
            ++shared[i];
    }
    int pick = -1;
    double pickScore = 0;
    const int need = int(grams.size() * fuzzyMin * 0.8);
    for (auto it = shared.constBegin(); it != shared.constEnd(); ++it) {
        if (it.value() < need)
            continue;
        const auto &e = m_entries[it.key()];
        const double ratio = double(e.exact.size()) / double(k.exact.size());
        if (ratio < 0.8 || ratio > 1.25)
            continue;
        if (!speaker.isEmpty() && !e.sp.isEmpty() && e.sp.compare(speaker, Qt::CaseInsensitive) != 0)
            continue;
        const double s = textkey::similarity(grams, e.grams) + (e.human ? 0.001 : 0);
        if (s > pickScore) {
            pickScore = s;
            pick = it.key();
        }
    }
    if (pick >= 0 && pickScore >= fuzzyMin) {
        const auto &e = m_entries[pick];
        return Hit{e.th, e.by, e.human, std::min(1.0, pickScore), QStringLiteral("near")};
    }
    return std::nullopt;
}

void Memory::write(const Entry &e)
{
    if (!m_writer || m_game.isEmpty())
        return;
    QMetaObject::invokeMethod(m_writer, "upsert", Qt::QueuedConnection, Q_ARG(QString, m_game), Q_ARG(QString, e.src), Q_ARG(QString, e.sp),
                              Q_ARG(QString, e.th), Q_ARG(QString, e.by), Q_ARG(bool, e.human), Q_ARG(int, e.uses), Q_ARG(bool, e.shared),
                              Q_ARG(qint64, e.updated));
}

void Memory::add(const QString &clean, const QString &speaker, const QString &th, const QString &by, bool human, const QString &player)
{
    if (clean.isEmpty() || th.trimmed().isEmpty())
        return;
    if (player != m_player)
        find(QStringLiteral("x"), {}, player); // rebuilds the index for this name
    const textkey::Key k = textkey::key(clean, player);
    // the same line by the same speaker: improved, not added (a person's words aren't replaced by a machine's)
    auto it = m_byExact.constFind(k.exact);
    if (it != m_byExact.constEnd())
        for (int i : *it) {
            Entry &e = m_entries[i];
            if (e.sp.compare(speaker, Qt::CaseInsensitive) != 0)
                continue;
            if (e.human && !human)
                return;
            e.th = th.trimmed();
            e.by = by;
            e.human = human;
            e.shared = false;
            e.updated = QDateTime::currentSecsSinceEpoch();
            if (!e.tmpl.isEmpty())
                e.tmplTh = textkey::toTemplate(e.th, k.values);
            write(e);
            return;
        }
    Entry e;
    e.src = clean;
    e.sp = speaker;
    e.th = th.trimmed();
    e.by = by;
    e.human = human;
    e.updated = QDateTime::currentSecsSinceEpoch();
    m_entries.append(e);
    index(m_entries.size() - 1, player);
    write(m_entries.last());
}

void Memory::used(const QString &clean, const QString &speaker, const QString &player)
{
    const textkey::Key k = textkey::key(clean, player);
    const int i = findExact(k.exact, speaker, false);
    if (i < 0)
        return;
    Entry &e = m_entries[i];
    ++e.uses;
    if (e.uses <= 3 || e.uses % 10 == 0) // not every time: a count is enough
        write(e);
}

int Memory::unshared() const
{
    int n = 0;
    for (const auto &e : m_entries)
        n += !e.shared;
    return n;
}

// the player's own name isn't shared: "{player}" in its place, filled with the next player's name
static QString unname(const QString &s, const QString &player)
{
    if (player.trimmed().size() < 2)
        return s;
    QString o = s;
    o.replace(QRegularExpression(QStringLiteral("\\b") + QRegularExpression::escape(player.trimmed()) + QStringLiteral("\\b"),
                                 QRegularExpression::CaseInsensitiveOption),
              QStringLiteral("{player}"));
    return o;
}

QByteArray Memory::exportPack(bool onlyUnshared, const QString &player)
{
    QByteArray out;
    QJsonObject head{{"hermes", 1}, {"game", m_game}, {"lang", "th"}, {"made", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)}};
    out += QJsonDocument(head).toJson(QJsonDocument::Compact) + '\n';
    for (auto &e : m_entries) {
        if (onlyUnshared && e.shared)
            continue;
        QJsonObject o{{"src", unname(e.src, player)}, {"th", unname(e.th, player)}};
        if (!e.sp.isEmpty())
            o["sp"] = e.sp;
        if (!e.by.isEmpty())
            o["by"] = e.by;
        if (e.human)
            o["human"] = true;
        if (e.uses)
            o["uses"] = e.uses;
        out += QJsonDocument(o).toJson(QJsonDocument::Compact) + '\n';
        e.shared = true;
    }
    if (m_writer)
        QMetaObject::invokeMethod(m_writer, "markShared", Qt::QueuedConnection, Q_ARG(QString, m_game));
    return out;
}

int Memory::importPack(const QByteArray &jsonl, const QString &player, QString *err)
{
    int changed = 0, lineNo = 0;
    for (const QByteArray &line : jsonl.split('\n')) {
        ++lineNo;
        if (line.trimmed().isEmpty())
            continue;
        QJsonParseError pe{};
        const QJsonObject o = QJsonDocument::fromJson(line, &pe).object();
        if (pe.error != QJsonParseError::NoError) {
            if (err)
                *err = QStringLiteral("line %1: %2").arg(lineNo).arg(pe.errorString());
            continue;
        }
        if (o.contains("hermes"))
            continue; // the header
        QString src = textkey::clean(o.value("src").toString()), th = o.value("th").toString().trimmed();
        if (src.contains(QStringLiteral("{player}"))) {
            if (player.trimmed().isEmpty())
                continue; // a line with the player's name: needs ours (set in the game's page)
            src.replace(QStringLiteral("{player}"), player.trimmed());
            th.replace(QStringLiteral("{player}"), player.trimmed());
        }
        if (src.isEmpty() || th.isEmpty())
            continue;
        const QString sp = o.value("sp").toString();
        const bool human = o.value("human").toBool();
        // kept: a line already here, unless the pack's is a person's and ours isn't
        const textkey::Key k = textkey::key(src, player);
        bool have = false, ourHuman = false;
        if (auto it = m_byExact.constFind(k.exact); it != m_byExact.constEnd())
            for (int i : *it)
                if (m_entries[i].sp.compare(sp, Qt::CaseInsensitive) == 0) {
                    have = true;
                    ourHuman = m_entries[i].human;
                }
        if (have && (ourHuman || !human))
            continue;
        add(src, sp, th, o.value("by").toString(QStringLiteral("pack")), human, player);
        Entry &e = m_entries[findExact(k.exact, sp, false)];
        e.uses = std::max(e.uses, o.value("uses").toInt());
        e.shared = true; // it came from the pack: nothing to share back
        write(e);
        ++changed;
    }
    return changed;
}

#include "memory.moc"
