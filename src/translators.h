#pragma once
// Translators: Ollama on this PC (or any Ollama), OpenAI-compatible APIs (OpenAI, Gemini, Ollama
// Cloud, LM Studio, …) and DeepL. The chat ones stream: the Thai shows word by word.
//
// The request is built so the AI on this PC can keep what it has already read: the instructions
// and the game's details first, then the earlier lines as turns of a conversation (only ever
// added to), then the new line — so each new line costs only itself.

#include <QList>
#include <QObject>
#include <QPair>
#include <QPointer>
#include <QString>
#include <QVector>

class QNetworkAccessManager;
class QNetworkReply;

struct Character {
    QString name, gender, notes; // gender: "male", "female" or empty
    QString voice{};             // a voice's name; empty: one of their gender, "-": not spoken
};

struct GameContext {
    QString name, summary, notes, player;
    QList<Character> characters;
    QList<QPair<QString, QString>> glossary; // English → Thai
};

struct Turn {
    QString src, sp, th;
};

struct TranslateRequest {
    GameContext ctx;
    QVector<Turn> history; // earlier lines, oldest first
    QString src, sp;       // the line, who says it
};

struct TranslatorConfig {
    QString kind = "ollama"; // "ollama", "openai", "deepl", "" (none)
    QString url, key, model;
    double temperature = 0.2;
    int numCtx = 0; // Ollama's context length (0: Ollama's own)
    QString label() const;
    bool valid() const;
};

// One translation in progress.
class TranslateJob : public QObject {
    Q_OBJECT
public:
    void cancel();
    double firstMs() const { return m_firstMs; } // until the first words came
signals:
    void partial(const QString &soFar);
    void done(const QString &text, const QString &error); // error empty: fine

public: // the translator's side (translators.cpp)
    void finish(const QString &text, const QString &error);
    QPointer<QNetworkReply> m_reply;
    QByteArray m_buf;
    QString m_text;
    bool m_finished = false, m_inThink = false;
    double m_firstMs = -1;
    qint64 m_started = 0;
    int m_retries = 0;
};

class Translators {
public:
    static TranslateJob *start(const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net, QObject *parent);
    // loads the model and reads the fixed part of the request ahead (Ollama), so the first line is quick
    static void warm(const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net);
    static QString systemPrompt(const GameContext &g);
    static QString lineText(const QString &src, const QString &sp, const GameContext &g);
    static QString tidy(const QString &answer); // what the AI said → the Thai alone
    // one whole answer to a question (Ollama asked for JSON), for filling in a game's details
    static TranslateJob *ask(const TranslatorConfig &c, const QString &system, const QString &user, QNetworkAccessManager *net, QObject *parent);
};
