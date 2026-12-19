#pragma once
// A game's details for better translations, like TMDB for films:
//   IGDB (Twitch's game database; a free Twitch app's Client ID + Secret) — the story and the
//   characters with their gender;
//   the AI (Ollama on this PC or an API) — fills in what it knows: the story, who's who, the
//   Thai names Thai players use, the game's own words.

#include "translators.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <functional>

class QNetworkAccessManager;

struct GameHit {
    qint64 id = 0;
    QString name, platforms;
    int year = 0;
    QString label() const;
};

class Igdb : public QObject {
    Q_OBJECT
public:
    Igdb(QNetworkAccessManager *net, QObject *parent = nullptr);
    void setKeys(const QString &clientId, const QString &secret);
    bool hasKeys() const { return !m_id.isEmpty() && !m_secret.isEmpty(); }
    void search(const QString &name);
    void fetch(qint64 gameId);
signals:
    void found(const QList<GameHit> &games);
    void fetched(const QString &name, const QString &summary, const QList<Character> &characters);
    void failed(const QString &why);

private:
    void withToken(const std::function<void()> &then);
    void query(const QString &endpoint, const QByteArray &body, const std::function<void(const QByteArray &)> &then,
               const std::function<void(const QString &)> &onFail = {}, bool retried = false);
    QNetworkAccessManager *m_net;
    QString m_id, m_secret, m_token;
    qint64 m_tokenUntil = 0;
};

// asking the AI about a game: the question, and its answer read back
struct AiGameInfo {
    bool known = false;
    QString summary;
    QList<Character> characters;
    QList<QPair<QString, QString>> glossary;
    QHash<QString, QString> thaiNames; // English name → Thai
};
TranslateJob *askAiAboutGame(const TranslatorConfig &c, const GameContext &now, QNetworkAccessManager *net, QObject *parent);
bool readAiGameInfo(const QString &answer, AiGameInfo *out, QString *why);

// adding what was found to what the profile has (nothing a person wrote is replaced)
void mergeCharacters(QList<Character> &into, const QList<Character> &found, const QHash<QString, QString> &thaiNames = {});
int mergeGlossary(QList<QPair<QString, QString>> &into, const QList<QPair<QString, QString>> &found);
