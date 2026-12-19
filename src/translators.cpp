#include "translators.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>

QString TranslatorConfig::label() const
{
    if (kind == "deepl")
        return QStringLiteral("DeepL");
    return model.isEmpty() ? kind : model;
}

bool TranslatorConfig::valid() const
{
    if (kind == "ollama")
        return !model.isEmpty();
    if (kind == "openai")
        return !model.isEmpty() && !url.isEmpty();
    if (kind == "deepl")
        return !key.isEmpty();
    return false;
}

static QString genderWord(const QString &g)
{
    if (g.startsWith(u'm', Qt::CaseInsensitive))
        return QStringLiteral("male");
    if (g.startsWith(u'f', Qt::CaseInsensitive))
        return QStringLiteral("female");
    return {};
}

QString Translators::systemPrompt(const GameContext &g)
{
    QString s = QStringLiteral(
        "You translate the English dialogue and subtitles of a video game into natural, spoken Thai for a Thai player, line by line, as they "
        "appear on screen.\n"
        "Rules:\n"
        "- Reply with the Thai translation of the last line only. No notes, no quotes, no English, no romanisation.\n"
        "- The English was read from the screen by OCR and may have small errors (l/I, 0/O, missing punctuation): translate what the game meant.\n"
        "- Match how the speaker talks: their gender and how they relate to the listener decide pronouns and particles "
        "(ผม/ฉัน/ข้า/เรา, ครับ/ค่ะ/นะ/จ้ะ, or none). Keep each character consistent with earlier lines.\n"
        "- Keep the names and terms in the glossary exactly as given. Other names: write them in Thai script the way Thai fans would.\n"
        "- Keep numbers, button names and keys ([A], LB, E, Enter) as they are.\n"
        "- Short, natural lines that fit on screen; game UI text (menus, items, quests) translated as a Thai game would.\n");
    if (!g.name.isEmpty())
        s += QStringLiteral("\nGame: %1\n").arg(g.name);
    if (!g.summary.trimmed().isEmpty())
        s += QStringLiteral("Story so far / setting:\n%1\n").arg(g.summary.trimmed());
    if (!g.player.trimmed().isEmpty())
        s += QStringLiteral("The player's character is called %1.\n").arg(g.player.trimmed());
    if (!g.characters.isEmpty()) {
        s += QStringLiteral("Characters:\n");
        for (const auto &c : g.characters) {
            if (c.name.trimmed().isEmpty())
                continue;
            s += QStringLiteral("- %1").arg(c.name.trimmed());
            const QString gw = genderWord(c.gender);
            if (!gw.isEmpty())
                s += QStringLiteral(" (%1)").arg(gw);
            if (!c.notes.trimmed().isEmpty())
                s += QStringLiteral(": %1").arg(c.notes.trimmed());
            s += u'\n';
        }
    }
    if (!g.glossary.isEmpty()) {
        s += QStringLiteral("Glossary (English → Thai):\n");
        for (const auto &p : g.glossary)
            if (!p.first.trimmed().isEmpty())
                s += QStringLiteral("- %1 → %2\n").arg(p.first.trimmed(), p.second.trimmed());
    }
    if (!g.notes.trimmed().isEmpty())
        s += QStringLiteral("Notes from the player:\n%1\n").arg(g.notes.trimmed());
    return s;
}

QString Translators::lineText(const QString &src, const QString &sp, const GameContext &g)
{
    if (sp.trimmed().isEmpty())
        return src;
    QString who = sp.trimmed();
    for (const auto &c : g.characters)
        if (c.name.compare(who, Qt::CaseInsensitive) == 0 && !genderWord(c.gender).isEmpty())
            who += QStringLiteral(" (%1)").arg(genderWord(c.gender));
    return QStringLiteral("[%1] %2").arg(who, src);
}

QString Translators::tidy(const QString &answer)
{
    QString s = answer;
    static const QRegularExpression think(QStringLiteral("<think>.*?</think>"), QRegularExpression::DotMatchesEverythingOption);
    s.remove(think);
    s = s.trimmed();
    static const QRegularExpression label(QStringLiteral("^(thai|th|translation|ไทย|คำแปล)\\s*[:：]\\s*"), QRegularExpression::CaseInsensitiveOption);
    s.remove(label);
    static const QRegularExpression speaker(QStringLiteral("^\\[[^\\]]{1,40}\\]\\s*"));
    s.remove(speaker);
    const QString pairs[][2] = {{"\"", "\""}, {"“", "”"}, {"「", "」"}, {"'", "'"}};
    for (const auto &p : pairs)
        if (s.size() >= 2 && s.startsWith(p[0]) && s.endsWith(p[1]))
            s = s.mid(p[0].size(), s.size() - p[0].size() - p[1].size()).trimmed();
    return s;
}

void TranslateJob::cancel()
{
    m_finished = true; // first: aborting calls the finished handler, which must not report an error
    if (m_reply)
        m_reply->abort();
}

void TranslateJob::finish(const QString &text, const QString &error)
{
    if (m_finished)
        return;
    m_finished = true;
    emit done(Translators::tidy(text), error);
}

static QJsonArray chatMessages(const TranslateRequest &r)
{
    QJsonArray m;
    m.append(QJsonObject{{"role", "system"}, {"content", Translators::systemPrompt(r.ctx)}});
    for (const auto &t : r.history) {
        m.append(QJsonObject{{"role", "user"}, {"content", Translators::lineText(t.src, t.sp, r.ctx)}});
        m.append(QJsonObject{{"role", "assistant"}, {"content", t.th}});
    }
    if (!r.src.isEmpty())
        m.append(QJsonObject{{"role", "user"}, {"content", Translators::lineText(r.src, r.sp, r.ctx)}});
    return m;
}

static QString base(QString url, const QString &fallback)
{
    url = url.trimmed();
    if (url.isEmpty())
        url = fallback;
    while (url.endsWith(u'/'))
        url.chop(1);
    return url;
}

static QNetworkRequest jsonRequest(const QUrl &u)
{
    QNetworkRequest q(u);
    q.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    q.setAttribute(QNetworkRequest::Http2AllowedAttribute, true);
    q.setTransferTimeout(60000);
    return q;
}

static QByteArray ollamaBody(const TranslatorConfig &c, const TranslateRequest &r, bool noThink, int predict)
{
    QJsonObject opts{{"temperature", c.temperature}, {"num_predict", predict}};
    if (c.numCtx > 0)
        opts["num_ctx"] = c.numCtx;
    QJsonObject body{{"model", c.model}, {"messages", chatMessages(r)}, {"stream", true}, {"keep_alive", "30m"}, {"options", opts}};
    if (noThink)
        body["think"] = false;
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

// the text so far, without a model's <think> part
static void addText(TranslateJob *job, QString &text, bool &inThink, const QString &piece)
{
    QString p = piece;
    while (!p.isEmpty()) {
        if (inThink) {
            const qsizetype e = p.indexOf(QStringLiteral("</think>"));
            if (e < 0)
                return;
            p = p.mid(e + 8);
            inThink = false;
        } else {
            const qsizetype b = p.indexOf(QStringLiteral("<think>"));
            if (b < 0) {
                text += p;
                break;
            }
            text += p.left(b);
            p = p.mid(b + 7);
            inThink = true;
        }
    }
    Q_UNUSED(job);
}

static void startOllama(TranslateJob *job, const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net, bool noThink)
{
    const QUrl u(base(c.url, QStringLiteral("http://127.0.0.1:11434")) + QStringLiteral("/api/chat"));
    QNetworkReply *rep = net->post(jsonRequest(u), ollamaBody(c, r, noThink, 300));
    job->m_reply = rep;
    QObject::connect(rep, &QNetworkReply::readyRead, job, [job, rep] {
        job->m_buf += rep->readAll();
        qsizetype nl;
        while ((nl = job->m_buf.indexOf('\n')) >= 0) {
            const QByteArray line = job->m_buf.left(nl).trimmed();
            job->m_buf.remove(0, nl + 1);
            if (line.isEmpty())
                continue;
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (o.contains("error")) {
                job->m_buf = "!" + o.value("error").toString().toUtf8();
                return;
            }
            const QString piece = o.value("message").toObject().value("content").toString();
            if (!piece.isEmpty()) {
                if (job->m_firstMs < 0)
                    job->m_firstMs = double(QDateTime::currentMSecsSinceEpoch() - job->m_started);
                addText(job, job->m_text, job->m_inThink, piece);
                emit job->partial(Translators::tidy(job->m_text));
            }
        }
    });
    QObject::connect(rep, &QNetworkReply::finished, job, [job, rep, c, r, net, noThink] {
        rep->deleteLater();
        if (job->m_finished)
            return;
        const QByteArray rest = rep->readAll();
        QString err;
        if (job->m_buf.startsWith('!'))
            err = QString::fromUtf8(job->m_buf.mid(1));
        else if (rep->error() != QNetworkReply::NoError) {
            // Ollama's own words (what's left unread, without a newline), not just "Internal Server Error"
            const QJsonObject o = QJsonDocument::fromJson((job->m_buf + rest).trimmed()).object();
            err = o.contains("error") ? o.value("error").toString() : rep->errorString();
            const int code = rep->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (code)
                err = QStringLiteral("Ollama %1: %2").arg(code).arg(err);
        }
        qWarning("ollama (%s): %s", qPrintable(c.model), qPrintable(err.isEmpty() ? QStringLiteral("ok") : err));
        // a model that can't be told "don't think" (or Ollama that doesn't know the word): asked again without it
        if (!err.isEmpty() && noThink && job->m_text.isEmpty() && job->m_retries++ == 0) {
            job->m_buf.clear();
            job->m_text.clear();
            startOllama(job, c, r, net, false);
            return;
        }
        job->finish(job->m_text, err);
    });
}

static void startOpenAi(TranslateJob *job, const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net)
{
    const QUrl u(base(c.url, QStringLiteral("https://api.openai.com/v1")) + QStringLiteral("/chat/completions"));
    QNetworkRequest q = jsonRequest(u);
    if (!c.key.isEmpty())
        q.setRawHeader("Authorization", "Bearer " + c.key.toUtf8());
    QJsonObject body{{"model", c.model}, {"messages", chatMessages(r)}, {"stream", true}, {"temperature", c.temperature}, {"max_tokens", 300}};
    QNetworkReply *rep = net->post(q, QJsonDocument(body).toJson(QJsonDocument::Compact));
    job->m_reply = rep;
    QObject::connect(rep, &QNetworkReply::readyRead, job, [job, rep] {
        job->m_buf += rep->readAll();
        qsizetype nl;
        while ((nl = job->m_buf.indexOf('\n')) >= 0) {
            const QByteArray line = job->m_buf.left(nl).trimmed();
            job->m_buf.remove(0, nl + 1);
            if (!line.startsWith("data:"))
                continue;
            const QByteArray data = line.mid(5).trimmed();
            if (data == "[DONE]")
                continue;
            const QJsonObject o = QJsonDocument::fromJson(data).object();
            const QJsonArray ch = o.value("choices").toArray();
            if (ch.isEmpty())
                continue;
            const QString piece = ch.first().toObject().value("delta").toObject().value("content").toString();
            if (!piece.isEmpty()) {
                if (job->m_firstMs < 0)
                    job->m_firstMs = double(QDateTime::currentMSecsSinceEpoch() - job->m_started);
                addText(job, job->m_text, job->m_inThink, piece);
                emit job->partial(Translators::tidy(job->m_text));
            }
        }
    });
    QObject::connect(rep, &QNetworkReply::finished, job, [job, rep] {
        rep->deleteLater();
        if (job->m_finished)
            return;
        QString err;
        if (rep->error() != QNetworkReply::NoError) {
            const QByteArray rest = job->m_buf + rep->readAll();
            const QJsonObject o = QJsonDocument::fromJson(rest).object();
            err = o.value("error").toObject().value("message").toString();
            if (err.isEmpty())
                err = rep->errorString();
        }
        job->finish(job->m_text, err);
    });
}

static void startDeepl(TranslateJob *job, const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net)
{
    const QString host = c.key.trimmed().endsWith(QStringLiteral(":fx")) ? QStringLiteral("https://api-free.deepl.com") : QStringLiteral("https://api.deepl.com");
    QNetworkRequest q = jsonRequest(QUrl(base(c.url, host) + QStringLiteral("/v2/translate")));
    q.setRawHeader("Authorization", "DeepL-Auth-Key " + c.key.trimmed().toUtf8());
    // DeepL reads context (not translated, not charged): the game and the last lines
    QStringList ctx;
    if (!r.ctx.name.isEmpty())
        ctx << QStringLiteral("Video game: %1.").arg(r.ctx.name);
    const int from = std::max(0, int(r.history.size()) - 6);
    for (int i = from; i < r.history.size(); ++i)
        ctx << (r.history[i].sp.isEmpty() ? r.history[i].src : r.history[i].sp + QStringLiteral(": ") + r.history[i].src);
    QJsonObject body{{"text", QJsonArray{r.src}}, {"source_lang", "EN"}, {"target_lang", "TH"}};
    if (!ctx.isEmpty())
        body["context"] = ctx.join(u'\n');
    QNetworkReply *rep = net->post(q, QJsonDocument(body).toJson(QJsonDocument::Compact));
    job->m_reply = rep;
    QObject::connect(rep, &QNetworkReply::finished, job, [job, rep] {
        rep->deleteLater();
        if (job->m_finished)
            return;
        const QByteArray all = rep->readAll();
        const QJsonObject o = QJsonDocument::fromJson(all).object();
        if (rep->error() != QNetworkReply::NoError) {
            const QString m = o.value("message").toString();
            job->finish({}, m.isEmpty() ? rep->errorString() : m);
            return;
        }
        const QJsonArray t = o.value("translations").toArray();
        job->m_firstMs = double(QDateTime::currentMSecsSinceEpoch() - job->m_started);
        job->finish(t.isEmpty() ? QString() : t.first().toObject().value("text").toString(), t.isEmpty() ? QStringLiteral("DeepL gave nothing") : QString());
    });
}

TranslateJob *Translators::start(const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net, QObject *parent)
{
    auto *job = new TranslateJob;
    job->setParent(parent);
    job->m_started = QDateTime::currentMSecsSinceEpoch();
    if (c.kind == "ollama")
        startOllama(job, c, r, net, true);
    else if (c.kind == "openai")
        startOpenAi(job, c, r, net);
    else if (c.kind == "deepl")
        startDeepl(job, c, r, net);
    else
        QMetaObject::invokeMethod(job, [job] { job->finish({}, QStringLiteral("no translator chosen")); }, Qt::QueuedConnection);
    return job;
}

void Translators::warm(const TranslatorConfig &c, const TranslateRequest &r, QNetworkAccessManager *net)
{
    if (c.kind != "ollama" || c.model.isEmpty())
        return;
    // the fixed part read once (one token asked for): later lines start from it
    TranslateRequest w = r;
    w.src = QStringLiteral("Hello.");
    const QUrl u(base(c.url, QStringLiteral("http://127.0.0.1:11434")) + QStringLiteral("/api/chat"));
    QJsonObject opts{{"temperature", c.temperature}, {"num_predict", 1}};
    if (c.numCtx > 0)
        opts["num_ctx"] = c.numCtx;
    QJsonObject body{{"model", c.model}, {"messages", chatMessages(w)}, {"stream", false}, {"keep_alive", "30m"}, {"options", opts}};
    QNetworkReply *rep = net->post(jsonRequest(u), QJsonDocument(body).toJson(QJsonDocument::Compact));
    QObject::connect(rep, &QNetworkReply::finished, rep, &QObject::deleteLater);
}

TranslateJob *Translators::ask(const TranslatorConfig &c, const QString &system, const QString &user, QNetworkAccessManager *net, QObject *parent)
{
    // one answer, not streamed (JSON asked for): used to fill in a game's details
    auto *job = new TranslateJob;
    job->setParent(parent);
    job->m_started = QDateTime::currentMSecsSinceEpoch();
    const QJsonArray msgs{QJsonObject{{"role", "system"}, {"content", system}}, QJsonObject{{"role", "user"}, {"content", user}}};
    QNetworkReply *rep = nullptr;
    if (c.kind == "ollama") {
        QJsonObject opts{{"temperature", 0.2}, {"num_predict", 4000}};
        if (c.numCtx > 0)
            opts["num_ctx"] = c.numCtx;
        const QJsonObject body{{"model", c.model}, {"messages", msgs}, {"stream", false}, {"format", "json"}, {"keep_alive", "30m"}, {"options", opts}};
        QNetworkRequest q = jsonRequest(QUrl(base(c.url, QStringLiteral("http://127.0.0.1:11434")) + QStringLiteral("/api/chat")));
        q.setTransferTimeout(300000);
        rep = net->post(q, QJsonDocument(body).toJson(QJsonDocument::Compact));
    } else if (c.kind == "openai") {
        QNetworkRequest q = jsonRequest(QUrl(base(c.url, QStringLiteral("https://api.openai.com/v1")) + QStringLiteral("/chat/completions")));
        q.setTransferTimeout(300000);
        if (!c.key.isEmpty())
            q.setRawHeader("Authorization", "Bearer " + c.key.toUtf8());
        const QJsonObject body{{"model", c.model}, {"messages", msgs}, {"temperature", 0.2}};
        rep = net->post(q, QJsonDocument(body).toJson(QJsonDocument::Compact));
    } else {
        QMetaObject::invokeMethod(job, [job] { job->finish({}, QStringLiteral("this needs an AI (Ollama or an OpenAI-compatible API), not DeepL")); }, Qt::QueuedConnection);
        return job;
    }
    job->m_reply = rep;
    const bool ollama = c.kind == "ollama";
    QObject::connect(rep, &QNetworkReply::finished, job, [job, rep, ollama] {
        rep->deleteLater();
        if (job->m_finished)
            return;
        const QJsonObject o = QJsonDocument::fromJson(rep->readAll()).object();
        if (rep->error() != QNetworkReply::NoError) {
            QString m = ollama ? o.value("error").toString() : o.value("error").toObject().value("message").toString();
            job->finish({}, m.isEmpty() ? rep->errorString() : m);
            return;
        }
        QString text = ollama ? o.value("message").toObject().value("content").toString()
                              : o.value("choices").toArray().first().toObject().value("message").toObject().value("content").toString();
        static const QRegularExpression think(QStringLiteral("<think>.*?</think>"), QRegularExpression::DotMatchesEverythingOption);
        text.remove(think);
        job->m_firstMs = double(QDateTime::currentMSecsSinceEpoch() - job->m_started);
        job->m_finished = true;
        emit job->done(text.trimmed(), {}); // not tidied: it's JSON
    });
    return job;
}
