#include "gameinfo.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QUrlQuery>

QString GameHit::label() const
{
    QString s = name;
    if (year)
        s += QStringLiteral(" (%1)").arg(year);
    if (!platforms.isEmpty())
        s += QStringLiteral(" — ") + platforms;
    return s;
}

Igdb::Igdb(QNetworkAccessManager *net, QObject *parent) : QObject(parent), m_net(net) {}

void Igdb::setKeys(const QString &clientId, const QString &secret)
{
    if (clientId != m_id || secret != m_secret)
        m_token.clear();
    m_id = clientId.trimmed();
    m_secret = secret.trimmed();
}

void Igdb::withToken(const std::function<void()> &then)
{
    if (!m_token.isEmpty() && QDateTime::currentSecsSinceEpoch() < m_tokenUntil - 60) {
        then();
        return;
    }
    // Twitch's client-credentials token (an app's own, no user sign-in)
    QUrl u(QStringLiteral("https://id.twitch.tv/oauth2/token"));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("client_id"), m_id);
    q.addQueryItem(QStringLiteral("client_secret"), m_secret);
    q.addQueryItem(QStringLiteral("grant_type"), QStringLiteral("client_credentials"));
    QNetworkRequest r(u);
    r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/x-www-form-urlencoded"));
    QNetworkReply *rep = m_net->post(r, q.toString(QUrl::FullyEncoded).toUtf8());
    connect(rep, &QNetworkReply::finished, this, [this, rep, then] {
        rep->deleteLater();
        const QJsonObject o = QJsonDocument::fromJson(rep->readAll()).object();
        if (rep->error() != QNetworkReply::NoError || !o.contains("access_token")) {
            const QString m = o.value("message").toString();
            emit failed(QStringLiteral("Twitch: ") + (m.isEmpty() ? rep->errorString() : m) + QStringLiteral(" (Client ID / Secret ถูกไหม?)"));
            return;
        }
        m_token = o.value("access_token").toString();
        m_tokenUntil = QDateTime::currentSecsSinceEpoch() + o.value("expires_in").toInteger(3600);
        then();
    });
}

void Igdb::query(const QString &endpoint, const QByteArray &body, const std::function<void(const QByteArray &)> &then,
                 const std::function<void(const QString &)> &onFail, bool retried)
{
    withToken([=, this] {
        QNetworkRequest r(QUrl(QStringLiteral("https://api.igdb.com/v4/") + endpoint));
        r.setRawHeader("Client-ID", m_id.toUtf8());
        r.setRawHeader("Authorization", "Bearer " + m_token.toUtf8());
        r.setRawHeader("Accept", "application/json");
        r.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("text/plain"));
        QNetworkReply *rep = m_net->post(r, body);
        connect(rep, &QNetworkReply::finished, this, [=, this] {
            rep->deleteLater();
            const QByteArray all = rep->readAll();
            const int code = rep->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (code == 401 && !retried) { // the token ran out: a new one, once
                m_token.clear();
                query(endpoint, body, then, onFail, true);
                return;
            }
            if (rep->error() != QNetworkReply::NoError) {
                const QString why = QStringLiteral("IGDB %1: %2").arg(code).arg(QString::fromUtf8(all.left(300)));
                if (onFail)
                    onFail(why);
                else
                    emit failed(why);
                return;
            }
            then(all);
        });
    });
}

static QString quoted(QString s) { return QStringLiteral("\"") + s.replace(u'"', u' ') + QStringLiteral("\""); }

void Igdb::search(const QString &name)
{
    if (!hasKeys()) {
        emit failed(QStringLiteral("ยังไม่ได้ใส่ IGDB key"));
        return;
    }
    const QByteArray body =
        QStringLiteral("search %1; fields name,first_release_date,platforms.abbreviation,platforms.name; limit 20;").arg(quoted(name)).toUtf8();
    query(QStringLiteral("games"), body, [this](const QByteArray &all) {
        QList<GameHit> hits;
        for (const auto &v : QJsonDocument::fromJson(all).array()) {
            const QJsonObject o = v.toObject();
            GameHit h;
            h.id = o.value("id").toInteger();
            h.name = o.value("name").toString();
            if (const qint64 t = o.value("first_release_date").toInteger())
                h.year = QDateTime::fromSecsSinceEpoch(t).date().year();
            QStringList ps;
            for (const auto &p : o.value("platforms").toArray()) {
                const QJsonObject po = p.toObject();
                ps << (po.value("abbreviation").toString().isEmpty() ? po.value("name").toString() : po.value("abbreviation").toString());
            }
            h.platforms = ps.join(QStringLiteral(", "));
            hits << h;
        }
        emit found(hits);
    });
}

static QString genderOf(const QJsonObject &c)
{
    // newer: character_gender {name}; older: gender 0 male, 1 female, 2 other
    const QString n = c.value("character_gender").toObject().value("name").toString().toLower();
    if (n.startsWith(u'm'))
        return QStringLiteral("m");
    if (n.startsWith(u'f'))
        return QStringLiteral("f");
    if (c.contains("gender")) {
        const int g = c.value("gender").toInt(-1);
        return g == 0 ? QStringLiteral("m") : g == 1 ? QStringLiteral("f") : QString();
    }
    return {};
}

void Igdb::fetch(qint64 gameId)
{
    const QByteArray gq = QStringLiteral("fields name,summary,storyline; where id = %1;").arg(gameId).toUtf8();
    query(QStringLiteral("games"), gq, [this, gameId](const QByteArray &all) {
        const QJsonObject g = QJsonDocument::fromJson(all).array().first().toObject();
        const QString name = g.value("name").toString();
        QString summary = g.value("summary").toString().trimmed();
        const QString story = g.value("storyline").toString().trimmed();
        if (!story.isEmpty())
            summary += (summary.isEmpty() ? QString() : QStringLiteral("\n\n")) + story;
        auto chars = [this, name, summary](const QByteArray &list) {
            QList<Character> out;
            for (const auto &v : QJsonDocument::fromJson(list).array()) {
                const QJsonObject c = v.toObject();
                QString notes = c.value("description").toString().simplified();
                if (notes.size() > 240)
                    notes = notes.left(237) + QStringLiteral("…");
                QStringList akas;
                for (const auto &a : c.value("akas").toArray())
                    akas << a.toString();
                if (!akas.isEmpty())
                    notes = QStringLiteral("aka %1. %2").arg(akas.join(QStringLiteral(", ")), notes).trimmed();
                out.append({c.value("name").toString(), genderOf(c), notes});
            }
            emit fetched(name, summary, out);
        };
        const QByteArray cq = QStringLiteral("fields name,description,akas,gender,character_gender.name; where games = (%1); limit 200;").arg(gameId).toUtf8();
        const QByteArray cqOld = QStringLiteral("fields name,description,akas,gender; where games = (%1); limit 200;").arg(gameId).toUtf8();
        // character_gender is newer: asked again without it if IGDB doesn't know the field
        query(QStringLiteral("characters"), cq, chars, [this, cqOld, chars](const QString &) { query(QStringLiteral("characters"), cqOld, chars); });
    });
}

TranslateJob *askAiAboutGame(const TranslatorConfig &c, const GameContext &now, QNetworkAccessManager *net, QObject *parent)
{
    const QString system = QStringLiteral(
        "You know video games well. You help a translator who translates a game's dialogue from English into Thai, line by line, "
        "by writing what they need to know about the game. Answer with JSON only, in this shape:\n"
        "{\"known\": true, \"summary\": \"…\", \"characters\": [{\"name\": \"…\", \"gender\": \"m\", \"thai\": \"…\", \"notes\": \"…\"}], "
        "\"glossary\": [{\"en\": \"…\", \"th\": \"…\"}]}\n"
        "- known: false (and nothing else) if you don't really know this game. Never make up a game, its story or its characters.\n"
        "- summary: in English, 4–8 sentences: the setting, the main story, the tone, how characters usually talk.\n"
        "- characters: the important ones (up to 30). name exactly as the game writes it on screen; gender m, f or \"\"; "
        "thai: the name in Thai script as Thai players write it; notes: in English, who they are and how they speak "
        "(polite, rough, old-fashioned…) and to whom.\n"
        "- glossary: up to 40 of the game's own words that appear in dialogue (places, factions, titles, items, made-up terms) "
        "with the Thai a Thai release or Thai fans use; keep proper names as Thai script.");
    QString user = QStringLiteral("Game: %1\n").arg(now.name);
    if (!now.summary.trimmed().isEmpty())
        user += QStringLiteral("What we have about it (may be from IGDB):\n%1\n").arg(now.summary.trimmed());
    if (!now.characters.isEmpty()) {
        user += QStringLiteral("Characters we have:\n");
        for (const auto &ch : now.characters)
            user += QStringLiteral("- %1 %2 %3\n").arg(ch.name, ch.gender, ch.notes.left(160));
    }
    user += QStringLiteral("Write the JSON.");
    return Translators::ask(c, system, user, net, parent);
}

bool readAiGameInfo(const QString &answer, AiGameInfo *out, QString *why)
{
    // the JSON in the answer (some models wrap it in ``` or say something first)
    const qsizetype a = answer.indexOf(u'{'), b = answer.lastIndexOf(u'}');
    if (a < 0 || b <= a) {
        *why = QStringLiteral("AI didn't answer with JSON");
        return false;
    }
    QJsonParseError pe{};
    const QJsonObject o = QJsonDocument::fromJson(answer.mid(a, b - a + 1).toUtf8(), &pe).object();
    if (pe.error != QJsonParseError::NoError) {
        *why = QStringLiteral("AI's JSON: ") + pe.errorString();
        return false;
    }
    out->known = o.value("known").toBool(true);
    if (!out->known)
        return true;
    out->summary = o.value("summary").toString().trimmed();
    for (const auto &v : o.value("characters").toArray()) {
        const QJsonObject c = v.toObject();
        const QString name = c.value("name").toString().trimmed();
        if (name.isEmpty())
            continue;
        QString g = c.value("gender").toString().trimmed().toLower();
        g = g.startsWith(u'm') ? QStringLiteral("m") : g.startsWith(u'f') ? QStringLiteral("f") : QString();
        out->characters.append({name, g, c.value("notes").toString().trimmed()});
        const QString th = c.value("thai").toString().trimmed();
        if (!th.isEmpty())
            out->thaiNames.insert(name, th);
    }
    for (const auto &v : o.value("glossary").toArray()) {
        const QJsonObject g = v.toObject();
        const QString en = g.value("en").toString().trimmed(), th = g.value("th").toString().trimmed();
        if (!en.isEmpty() && !th.isEmpty())
            out->glossary.append({en, th});
    }
    return true;
}

void mergeCharacters(QList<Character> &into, const QList<Character> &found, const QHash<QString, QString> &thaiNames)
{
    for (const auto &f : found) {
        Character *have = nullptr;
        for (auto &c : into)
            if (c.name.compare(f.name, Qt::CaseInsensitive) == 0)
                have = &c;
        QString notes = f.notes;
        if (thaiNames.contains(f.name))
            notes = QStringLiteral("ชื่อไทย: %1. %2").arg(thaiNames.value(f.name), notes).trimmed();
        if (!have) {
            into.append({f.name, f.gender, notes});
            continue;
        }
        if (have->gender.isEmpty())
            have->gender = f.gender;
        if (have->notes.isEmpty())
            have->notes = notes;
        else if (thaiNames.contains(f.name) && !have->notes.contains(thaiNames.value(f.name)))
            have->notes = QStringLiteral("ชื่อไทย: %1. %2").arg(thaiNames.value(f.name), have->notes);
    }
}

int mergeGlossary(QList<QPair<QString, QString>> &into, const QList<QPair<QString, QString>> &found)
{
    int n = 0;
    for (const auto &f : found) {
        bool have = false;
        for (const auto &g : into)
            have = have || g.first.compare(f.first, Qt::CaseInsensitive) == 0;
        if (!have) {
            into.append(f);
            ++n;
        }
    }
    return n;
}
