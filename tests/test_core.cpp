// The parts that don't need Windows: keys, memory, packs, translators (against a fake server), the
// pipeline from read text to shown Thai.
#include "config.h"
#include "gameinfo.h"
#include "memory.h"
#include "pipeline.h"
#include "textkey.h"
#include "translators.h"
#include "voice.h"
#include "voicesetup.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

// A tiny HTTP server answering like Ollama (/api/chat, NDJSON) and OpenAI (/v1/chat/completions, SSE).
class FakeAi : public QObject {
    Q_OBJECT
public:
    QString answer = QStringLiteral("สวัสดีครับ");
    QList<QJsonObject> bodies;
    int port() const { return m_srv.serverPort(); }
    FakeAi()
    {
        m_srv.listen(QHostAddress::LocalHost);
        connect(&m_srv, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *s = m_srv.nextPendingConnection()) {
                auto *buf = new QByteArray;
                connect(s, &QTcpSocket::readyRead, this, [this, s, buf] {
                    *buf += s->readAll();
                    const qsizetype he = buf->indexOf("\r\n\r\n");
                    if (he < 0)
                        return;
                    const QByteArray head = buf->left(he);
                    qsizetype len = 0;
                    for (const QByteArray &l : head.split('\n'))
                        if (l.toLower().startsWith("content-length:"))
                            len = l.mid(15).trimmed().toLongLong();
                    if (buf->size() < he + 4 + len)
                        return;
                    const QByteArray body = buf->mid(he + 4, len);
                    bodies << QJsonDocument::fromJson(body).object();
                    const bool sse = head.contains("/chat/completions");
                    QByteArray out;
                    const QStringList pieces = {answer.left(3), answer.mid(3)};
                    if (sse) {
                        for (const QString &p : pieces)
                            out += "data: " +
                                   QJsonDocument(QJsonObject{{"choices", QJsonArray{QJsonObject{{"delta", QJsonObject{{"content", p}}}}}}}).toJson(QJsonDocument::Compact) +
                                   "\n\n";
                        out += "data: [DONE]\n\n";
                    } else {
                        for (const QString &p : pieces)
                            out += QJsonDocument(QJsonObject{{"message", QJsonObject{{"role", "assistant"}, {"content", p}}}, {"done", false}})
                                       .toJson(QJsonDocument::Compact) +
                                   "\n";
                        out += "{\"done\":true}\n";
                    }
                    s->write("HTTP/1.1 200 OK\r\nContent-Type: " + QByteArray(sse ? "text/event-stream" : "application/x-ndjson") +
                             "\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
                    s->disconnectFromHost();
                    buf->clear();
                });
                connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
                connect(s, &QObject::destroyed, this, [buf] { delete buf; });
            }
        });
    }

private:
    QTcpServer m_srv;
};

// The voice server: answers after a moment, or says it's loading.
class FakeVoice : public QObject {
    Q_OBJECT
public:
    QList<QJsonObject> asked;
    int code = 200, delay = 20;
    int port() const { return m_srv.serverPort(); }
    FakeVoice()
    {
        m_srv.listen(QHostAddress::LocalHost);
        connect(&m_srv, &QTcpServer::newConnection, this, [this] {
            QTcpSocket *s = m_srv.nextPendingConnection();
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QTcpSocket::readyRead, s, [this, s] {
                const QByteArray b = s->peek(s->bytesAvailable());
                const qsizetype he = b.indexOf("\r\n\r\n");
                const auto len = QRegularExpression(QStringLiteral("content-length: (\\d+)"), QRegularExpression::CaseInsensitiveOption).match(QString::fromLatin1(b));
                if (he < 0 || b.size() < he + 4 + len.captured(1).toInt())
                    return;
                s->readAll();
                asked << QJsonDocument::fromJson(b.mid(he + 4)).object();
                const int c = code;
                QTimer::singleShot(delay, s, [s, c] {
                    const QByteArray out = c == 200 ? QByteArray("RIFFsound") : QByteArray("{\"error\":\"loading\"}");
                    s->write("HTTP/1.1 " + QByteArray::number(c) + " x\r\nConnection: close\r\nContent-Length: " + QByteArray::number(out.size()) + "\r\n\r\n" + out);
                    s->disconnectFromHost();
                });
            });
        });
    }

private:
    QTcpServer m_srv;
};

class TestCore : public QObject {
    Q_OBJECT
private slots:
    void keysMatchOcrVariants()
    {
        const auto a = textkey::key(textkey::clean(QStringLiteral("I'll be back, Kai!")), QStringLiteral("Kai"));
        const auto b = textkey::key(textkey::clean(QStringLiteral("l’ll  be back, Kai")), QStringLiteral("Kai"));
        QCOMPARE(a.exact, b.exact);
        QCOMPARE(a.tmpl, b.tmpl);
        QCOMPARE(a.values, QStringList{QStringLiteral("Kai")});
        QCOMPARE(textkey::clean(QStringLiteral("some-\nthing  “quoted”")), QStringLiteral("something \"quoted\""));
    }

    void templates()
    {
        const auto k = textkey::key(QStringLiteral("You got 25 gold."));
        QCOMPARE(k.values, QStringList{QStringLiteral("25")});
        const QString t = textkey::toTemplate(QStringLiteral("ได้รับ 25 ทอง"), k.values);
        QCOMPARE(t, QStringLiteral("ได้รับ {0} ทอง"));
        QCOMPARE(textkey::fill(t, {QStringLiteral("1,200")}), QStringLiteral("ได้รับ 1,200 ทอง"));
        QVERIFY(textkey::toTemplate(QStringLiteral("ได้รับยี่สิบห้าทอง"), k.values).isEmpty());
    }

    void memoryFindsExactTemplateAndNear()
    {
        QTemporaryDir dir;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        m.setGame(QStringLiteral("test-game"));
        m.add(QStringLiteral("The bridge won't hold for long."), {}, QStringLiteral("สะพานทนได้อีกไม่นาน"), QStringLiteral("gemma3"), false, {});
        m.add(QStringLiteral("You got 25 gold."), {}, QStringLiteral("ได้รับ 25 ทอง"), QStringLiteral("gemma3"), false, {});
        auto h = m.find(QStringLiteral("The bridge won't hold for long."), {}, {});
        QVERIFY(h);
        QCOMPARE(h->kind, QStringLiteral("exact"));
        h = m.find(QStringLiteral("The bridge won't hoId for Iong"), {}, {}); // OCR: I for l, no full stop
        QVERIFY(h);
        QCOMPARE(h->kind, QStringLiteral("exact")); // look-alikes are the same key
        QCOMPARE(h->th, QStringLiteral("สะพานทนได้อีกไม่นาน"));
        h = m.find(QStringLiteral("You got 340 gold."), {}, {});
        QVERIFY(h);
        QCOMPARE(h->kind, QStringLiteral("template"));
        QCOMPARE(h->th, QStringLiteral("ได้รับ 340 ทอง"));
        h = m.find(QStringLiteral("The bridge won't hold fr long."), {}, {}, 0.85); // a letter lost: near
        QVERIFY(h);
        QCOMPARE(h->kind, QStringLiteral("near"));
        QVERIFY(!m.find(QStringLiteral("Something else entirely here."), {}, {}));
    }

    void speakersAndPeople()
    {
        QTemporaryDir dir;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        m.setGame(QStringLiteral("g"));
        m.add(QStringLiteral("I'm fine."), QStringLiteral("Mira"), QStringLiteral("ฉันไม่เป็นไรค่ะ"), QStringLiteral("ai"), false, {});
        m.add(QStringLiteral("I'm fine."), QStringLiteral("Joel"), QStringLiteral("ผมไม่เป็นไรครับ"), QStringLiteral("ai"), false, {});
        QCOMPARE(m.find(QStringLiteral("I'm fine."), QStringLiteral("Joel"), {})->th, QStringLiteral("ผมไม่เป็นไรครับ"));
        QCOMPARE(m.find(QStringLiteral("I'm fine."), QStringLiteral("Mira"), {})->th, QStringLiteral("ฉันไม่เป็นไรค่ะ"));
        QVERIFY(!m.find(QStringLiteral("I'm fine."), QStringLiteral("Bob"), {})); // short, someone else: not guessed
        // a person's translation isn't replaced by a machine's
        m.add(QStringLiteral("I'm fine."), QStringLiteral("Joel"), QStringLiteral("สบายดี"), QStringLiteral("person"), true, {});
        m.add(QStringLiteral("I'm fine."), QStringLiteral("Joel"), QStringLiteral("ผมโอเค"), QStringLiteral("ai"), false, {});
        QCOMPARE(m.find(QStringLiteral("I'm fine."), QStringLiteral("Joel"), {})->th, QStringLiteral("สบายดี"));
    }

    void packsRoundTripAndPersist()
    {
        QTemporaryDir dir;
        QByteArray pack;
        {
            Memory m;
            QVERIFY(m.open(dir.filePath("a.db")));
            m.setGame(QStringLiteral("g"));
            m.add(QStringLiteral("Welcome back, Kai."), QStringLiteral("Mira"), QStringLiteral("ยินดีต้อนรับกลับ Kai"), QStringLiteral("ai"), false,
                  QStringLiteral("Kai"));
            m.add(QStringLiteral("Open the gate."), {}, QStringLiteral("เปิดประตู"), QStringLiteral("person"), true, QStringLiteral("Kai"));
            QCOMPARE(m.unshared(), 2);
            pack = m.exportPack(true, QStringLiteral("Kai"));
            QCOMPARE(m.unshared(), 0);
            QVERIFY(!pack.contains("Kai")); // the player's own name stays here
        }
        { // kept on disk
            Memory m;
            QVERIFY(m.open(dir.filePath("a.db")));
            m.setGame(QStringLiteral("g"));
            QCOMPARE(m.count(), 2);
        }
        Memory other; // another player, another name
        QVERIFY(other.open(dir.filePath("b.db")));
        other.setGame(QStringLiteral("g"));
        QCOMPARE(other.importPack(pack, QStringLiteral("Lena")), 2);
        auto h = other.find(QStringLiteral("Welcome back, Lena."), QStringLiteral("Mira"), QStringLiteral("Lena"));
        QVERIFY(h);
        QCOMPARE(h->th, QStringLiteral("ยินดีต้อนรับกลับ Lena"));
        QVERIFY(other.find(QStringLiteral("Open the gate."), {}, {})->human);
        QCOMPARE(other.importPack(pack, QStringLiteral("Lena")), 0); // nothing new
    }

    void ollamaStreams()
    {
        FakeAi ai;
        QNetworkAccessManager net;
        TranslatorConfig c;
        c.kind = "ollama";
        c.url = QStringLiteral("http://127.0.0.1:%1").arg(ai.port());
        c.model = "m";
        TranslateRequest r;
        r.ctx.name = QStringLiteral("Test Game");
        r.ctx.characters.append({QStringLiteral("Mira"), QStringLiteral("f"), {}});
        r.history.append({QStringLiteral("Hi."), QStringLiteral("Mira"), QStringLiteral("หวัดดี")});
        r.src = QStringLiteral("Hello.");
        r.sp = QStringLiteral("Mira");
        auto *job = Translators::start(c, r, &net, nullptr);
        QSignalSpy part(job, &TranslateJob::partial), done(job, &TranslateJob::done);
        QVERIFY(done.wait(5000));
        QVERIFY(part.size() >= 2);
        QCOMPARE(done.first().at(0).toString(), QStringLiteral("สวัสดีครับ"));
        QVERIFY(done.first().at(1).toString().isEmpty());
        const QJsonArray msgs = ai.bodies.last()["messages"].toArray();
        QCOMPARE(msgs.size(), 4); // system, the earlier line and its answer, the new line
        QCOMPARE(msgs.last().toObject()["content"].toString(), QStringLiteral("[Mira (female)] Hello."));
        QVERIFY(msgs.first().toObject()["content"].toString().contains(QStringLiteral("Mira (female)")));
        QCOMPARE(ai.bodies.last()["think"].toBool(true), false);
        delete job;
    }

    void openAiStreams()
    {
        FakeAi ai;
        ai.answer = QStringLiteral("\"ไปกันเถอะ\"");
        QNetworkAccessManager net;
        TranslatorConfig c;
        c.kind = "openai";
        c.url = QStringLiteral("http://127.0.0.1:%1/v1").arg(ai.port());
        c.model = "gpt";
        c.key = "k";
        TranslateRequest r;
        r.src = QStringLiteral("Let's go.");
        auto *job = Translators::start(c, r, &net, nullptr);
        QSignalSpy done(job, &TranslateJob::done);
        QVERIFY(done.wait(5000));
        QCOMPARE(done.first().at(0).toString(), QStringLiteral("ไปกันเถอะ")); // quotes taken off
        delete job;
    }

    void aiGameInfo()
    {
        AiGameInfo info;
        QString why;
        QVERIFY(readAiGameInfo(QStringLiteral("Here you go:\n```json\n{\"known\":true,\"summary\":\"A story.\",\"characters\":[{\"name\":\"Mira\","
                                              "\"gender\":\"Female\",\"thai\":\"มิร่า\",\"notes\":\"calm\"}],\"glossary\":[{\"en\":\"Ashen One\",\"th\":\"ผู้มอดไหม้\"}]}\n```"),
                               &info, &why));
        QVERIFY(info.known);
        QCOMPARE(info.characters.first().gender, QStringLiteral("f"));
        QCOMPARE(info.thaiNames.value(QStringLiteral("Mira")), QStringLiteral("มิร่า"));
        QList<Character> have{{QStringLiteral("mira"), {}, QStringLiteral("my note")}};
        mergeCharacters(have, info.characters, info.thaiNames);
        QCOMPARE(have.size(), 1);
        QCOMPARE(have.first().gender, QStringLiteral("f"));
        QVERIFY(have.first().notes.startsWith(QStringLiteral("ชื่อไทย: มิร่า")));
        QList<QPair<QString, QString>> g{{QStringLiteral("ashen one"), QStringLiteral("x")}};
        QCOMPARE(mergeGlossary(g, info.glossary), 0); // a person's entry stays
        QVERIFY(readAiGameInfo(QStringLiteral("{\"known\": false}"), &info, &why));
        QVERIFY(!info.known);
    }

    void versions()
    {
        QVERIFY(compareVersions(QStringLiteral("v0.2.0"), QStringLiteral("0.1.0")) > 0);
        QCOMPARE(compareVersions(QStringLiteral("v0.2"), QStringLiteral("0.2.0")), 0);
        QVERIFY(compareVersions(QStringLiteral("0.10.0"), QStringLiteral("0.9.9")) > 0);
        QVERIFY(compareVersions(QStringLiteral("v1.0.0-beta"), QStringLiteral("1.0.1")) < 0);
        QVERIFY(compareVersions(QStringLiteral("v0.3.0"), QString()) > 0);
    }

    void speakerOnTheLine()
    {
        auto is = [](const char *ocr, const char *sp, const char *text, const QStringList &known = {}) {
            const auto s = textkey::splitSpeaker(QString::fromUtf8(ocr), known);
            const bool ok = s.sp == QString::fromUtf8(sp) && s.text == QString::fromUtf8(text);
            if (!ok)
                qWarning() << ocr << "->" << s.sp << s.text;
            return ok;
        };
        QVERIFY(is("Mira: Hold the gate!", "Mira", "Hold the gate!"));
        QVERIFY(is("MIRA : Hold the\ngate!", "MIRA", "Hold the gate!"));
        QVERIFY(is("Mira:Hold on: wait", "Mira", "Hold on: wait"));
        QVERIFY(is("Captain of the Guard: Halt!", "Captain of the Guard", "Halt!"));
        QVERIFY(is("Guard 2 (whispering): Over there.", "Guard 2", "Over there."));
        QVERIFY(is("[Dr. O'Neil]: Yes.", "Dr. O'Neil", "Yes."));
        // not names
        for (const char *t : {"In Spanish: Let's go!", "Objective: Find Mira", "We meet at 10:30 sharp", "Here's the thing: run.", "20 WEAR STYLE (11:",
                              "Look: a bird", "See https://a.b", "Mira:", "Follow me."})
            QVERIFY(is(t, "", t));
        // two people in one read: left whole
        QVERIFY(is("Mira: Hi.\nJoel: Hey.", "", "Mira: Hi. Joel: Hey."));
        // a known name: any form, and alone on the first line
        const QStringList known{QString(), QStringLiteral("the old one"), QStringLiteral("Mira")};
        QVERIFY(is("the old one: Go.", "the old one", "Go.", known));
        QVERIFY(is("MIRA\nHold the gate!", "MIRA", "Hold the gate!", known));
        QVERIFY(is("MIRA\nHold the gate!", "", "MIRA Hold the gate!"));
        QCOMPARE(textkey::dropName(QStringLiteral("มิร่า: ยันไว้!"), QStringLiteral("Hold it!")), QStringLiteral("ยันไว้!"));
        QCOMPARE(textkey::dropName(QStringLiteral("ตอนนี้ 10:30"), QStringLiteral("It's 10:30")), QStringLiteral("ตอนนี้ 10:30"));
    }

    // lines kept before the name was taken off them still come from memory, without the name twice
    void namedLinesFromMemory()
    {
        QTemporaryDir dir;
        FakeAi ai;
        QNetworkAccessManager net;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        Pipeline p(&m, &net);
        Settings s;
        s.fast.kind = "ollama";
        s.fast.url = QStringLiteral("http://127.0.0.1:%1").arg(ai.port());
        s.fast.model = "m";
        p.setSettings(s);
        Profile pr;
        pr.name = QStringLiteral("Named Game");
        p.setProfile(pr);
        m.add(QStringLiteral("Mira: Hold the gate!"), {}, QStringLiteral("มิร่า: ยันประตูไว้!"), QStringLiteral("ai"), false, {});
        m.add(QStringLiteral("Yes."), QStringLiteral("Mira"), QStringLiteral("ค่ะ"), QStringLiteral("ai"), false, {});
        m.add(QStringLiteral("Yes."), QStringLiteral("Joel"), QStringLiteral("ครับ"), QStringLiteral("ai"), false, {});
        QSignalSpy shown(&p, &Pipeline::showText);
        p.onText(QStringLiteral("Mira: Hold the gate!"), 1, 10, true);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ยันประตูไว้!"));
        QCOMPARE(shown.last().at(2).toString(), QStringLiteral("Mira"));
        // a person's words on the old line win over a machine's on the new one
        m.add(QStringLiteral("Mira: Get down!"), {}, QStringLiteral("หมอบ!"), QStringLiteral("person"), true, {});
        m.add(QStringLiteral("Get down!"), {}, QStringLiteral("ลงมา!"), QStringLiteral("ai"), false, {});
        p.onText(QStringLiteral("Mira: Get down!"), 2, 10, true);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("หมอบ!"));
        // the same words by someone else are another line
        p.onText(QStringLiteral("Mira: Yes."), 3, 10, true);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ค่ะ"));
        p.onText(QStringLiteral("Joel: Yes."), 4, 10, true);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ครับ"));
        QCOMPARE(shown.last().at(2).toString(), QStringLiteral("Joel"));
    }

    void whoSpeaksWithWhichVoice()
    {
        const QList<VoiceProfile> v{{"hero", "m", "", "a.wav"}, {"villain", "m", "slow", "a.wav"}, {"lady", "f", "", "b.wav"}};
        GameContext g;
        g.characters = {{"Mira", "f", ""}, {"Joel", "male", "", "villain"}, {"Radio", "", "", "-"}, {"Old", "m", "", "gone"}};
        auto who = [&](const QString &sp, const QString &noName = {}) {
            const VoiceProfile *p = voices::pick(v, g, sp, noName);
            return p ? p->name : QStringLiteral("nobody");
        };
        QCOMPARE(who("MIRA"), QStringLiteral("lady"));
        QCOMPARE(who("Joel"), QStringLiteral("villain"));
        QCOMPARE(who("Radio"), QStringLiteral("nobody"));
        QVERIFY(who("Old") != QStringLiteral("lady")); // their voice was removed: another of their gender
        QCOMPARE(who("Stranger"), who("stranger"));     // always the same one
        QCOMPARE(who({}), QStringLiteral("hero"));
        QCOMPARE(who({}, "lady"), QStringLiteral("lady"));
        QCOMPARE(who({}, "-"), QStringLiteral("nobody"));
        QVERIFY(!voices::pick({}, g, "Mira", {}));
        QCOMPARE(voices::speakable(QStringLiteral("(ถอนหายใจ) กด [E] <i>ไปกัน</i>")), QStringLiteral("กด ไปกัน"));
        QVERIFY(voices::speakable(QStringLiteral("… (เงียบ)")).isEmpty());
        // the voice is kept with the game
        Profile p;
        p.ctx = g;
        QCOMPARE(Profile::fromJson(p.toJson()).ctx.characters[1].voice, QStringLiteral("villain"));
    }

    void spokenLines()
    {
        QFile sample(voices::dir() + QStringLiteral("/a.wav"));
        QVERIFY(sample.open(QIODevice::WriteOnly));
        sample.write("me");
        sample.close();
        FakeVoice srv;
        QNetworkAccessManager net;
        Voice v(&net);
        Settings s;
        s.voiceEngine = QStringLiteral("url");
        s.voiceUrl = QStringLiteral("http://127.0.0.1:%1").arg(srv.port());
        v.setSettings(s);
        v.setVoices({{"hero", "m", "calm", "a.wav"}});
        QSignalSpy play(&v, &Voice::play), status(&v, &Voice::status), prepared(&v, &Voice::prepared);
        const QString run = QString::number(QDateTime::currentMSecsSinceEpoch()); // nothing kept from an earlier run
        v.say(run + QStringLiteral("ปิดอยู่"), "Joel"); // off: silent
        s.voiceOn = true;
        v.setSettings(s);
        v.say(run + QStringLiteral("หนึ่ง"), "Joel"); // a newer line comes before it's made: only that one is heard
        v.say(run + QStringLiteral("สอง"), "Joel");
        QVERIFY(play.wait(3000));
        QTest::qWait(100);
        QCOMPARE(play.size(), 1);
        QCOMPARE(srv.asked.last()["text"].toString(), run + QStringLiteral("สอง"));
        QCOMPARE(srv.asked.last()["style"].toString(), QStringLiteral("calm"));
        QCOMPARE(QByteArray::fromBase64(srv.asked.last()["ref"].toString().toLatin1()), QByteArray("me"));
        QVERIFY(QFile::exists(play.last().at(0).toString()));
        // OCR flipping back: not said again; someone else saying it: from the kept sound, nothing asked
        const int asked = int(srv.asked.size());
        v.say(run + QStringLiteral("สอง"), "Joel");
        QCOMPARE(play.size(), 1);
        v.say(run + QStringLiteral("สอง"), "Bob");
        QCOMPARE(play.size(), 2);
        QCOMPARE(srv.asked.size(), asked);
        // still loading: told, not played
        srv.code = 503;
        v.say(run + QStringLiteral("สาม"), "Joel");
        QTRY_COMPARE_WITH_TIMEOUT(status.size(), 1, 3000);
        QCOMPARE(play.size(), 2);
        // ahead of time: each once, a live line goes first and the one it pushed aside is made after
        srv.code = 200;
        srv.delay = 60;
        v.prepare({{run + QStringLiteral("สอง"), "Joel"}, {run + QStringLiteral("ก"), "Joel"}, {run + QStringLiteral("ก"), "Joel"}, {run + QStringLiteral("ข"), "Joel"}});
        QCOMPARE(prepared.last().at(1).toInt(), 2);
        QTest::qWait(20);
        v.say(run + QStringLiteral("สด"), "Joel");
        QTRY_VERIFY_WITH_TIMEOUT(!v.preparing(), 5000);
        QCOMPARE(play.size(), 3);
        const int before = int(srv.asked.size());
        v.say(run + QStringLiteral("ก"), "Joel");
        v.say(run + QStringLiteral("ข"), "Joel");
        QCOMPARE(play.size(), 5);
        QCOMPARE(srv.asked.size(), before);
    }

    void voiceEngineOfItsOwn()
    {
        qputenv("PYTHONPATH", "/somewhere");
        qputenv("PIP_INDEX_URL", "http://elsewhere");
        QTemporaryDir dir;
        const QString root = dir.filePath("engine");
        const QProcessEnvironment e = VoiceSetup::environment(root);
        QVERIFY(!e.contains("PYTHONPATH")); // the PC's own Python settings stay out
        QVERIFY(!e.contains("PIP_INDEX_URL"));
        QCOMPARE(e.value("PYTHONNOUSERSITE"), QStringLiteral("1"));
        QCOMPARE(QDir::fromNativeSeparators(e.value("HF_HOME")), root + QStringLiteral("/models"));
        qunsetenv("PYTHONPATH");
        qunsetenv("PIP_INDEX_URL");
        QVERIFY(!VoiceSetup::installed(root));

        // what's downloaded isn't what it should be: not used
        FakeVoice srv;
        QNetworkAccessManager net;
        VoiceSetup::Parts p;
        p.uvUrl = QStringLiteral("http://127.0.0.1:%1/uv").arg(srv.port());
        p.needBytes = 0;
        VoiceSetup s(&net, p);
        QSignalSpy end(&s, &VoiceSetup::finished);
        s.start(root);
        QVERIFY(end.wait(3000));
        QCOMPARE(end.last().at(0).toBool(), false);
        QVERIFY(end.last().at(1).toString().contains(QStringLiteral("sha256")));
        QVERIFY(!QFile::exists(root + QStringLiteral("/uv/download")));
        s.start(root); // stopped by the person: no reason given
        s.cancel();
        QCOMPARE(end.last().at(1).toString(), QString());
        QVERIFY(!s.running());
        p.needBytes = std::numeric_limits<qint64>::max();
        VoiceSetup big(&net, p);
        QSignalSpy no(&big, &VoiceSetup::finished);
        big.start(root);
        QCOMPARE(no.size(), 1); // no room: told before anything is fetched

        // taking it out leaves what isn't Hermes'
        QVERIFY(QDir().mkpath(root + QStringLiteral("/env/x")));
        QFile mine(root + QStringLiteral("/mine.txt"));
        QVERIFY(mine.open(QIODevice::WriteOnly));
        mine.close();
        QVERIFY(VoiceSetup::remove(root));
        QVERIFY(!QDir(root + QStringLiteral("/env")).exists());
        QVERIFY(mine.exists());
    }

    void tidyAnswers()
    {
        QCOMPARE(Translators::tidy(QStringLiteral("<think>hmm</think>\nThai: [Mira] ไปเลย")), QStringLiteral("ไปเลย"));
        QCOMPARE(Translators::tidy(QStringLiteral("“เปิดประตู”")), QStringLiteral("เปิดประตู"));
    }

    void pipelineMemoryThenTranslator()
    {
        QTemporaryDir dir;
        FakeAi ai;
        ai.answer = QStringLiteral("ระวังข้างหลัง");
        QNetworkAccessManager net;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        Pipeline p(&m, &net);
        Settings s;
        s.fast.kind = "ollama";
        s.fast.url = QStringLiteral("http://127.0.0.1:%1").arg(ai.port());
        s.fast.model = "m";
        p.setSettings(s);
        Profile pr;
        pr.name = QStringLiteral("Pipe Game");
        p.setProfile(pr);
        m.add(QStringLiteral("Follow me."), {}, QStringLiteral("ตามมา"), QStringLiteral("ai"), false, {});
        QSignalSpy shown(&p, &Pipeline::showText), lines(&p, &Pipeline::lineChanged), said(&p, &Pipeline::say);
        // from memory: at once, nothing asked
        const int asked = ai.bodies.size();
        p.onText(QStringLiteral("Follow me."), 1, 20, true);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ตามมา"));
        QCOMPARE(shown.last().at(3).toBool(), true);
        QCOMPARE(ai.bodies.size(), asked);
        // the same line read again: nothing new
        const int n = shown.size();
        p.onText(QStringLiteral("Follow me"), 2, 20, true);
        QCOMPARE(shown.size(), n);
        // a new line: translated, streamed, then kept
        p.onText(QStringLiteral("Mira: Watch your\nback."), 3, 20, true);
        QTRY_VERIFY_WITH_TIMEOUT(m.find(QStringLiteral("Watch your back."), QStringLiteral("Mira"), {}).has_value(), 5000);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ระวังข้างหลัง"));
        QCOMPARE(shown.last().at(2).toString(), QStringLiteral("Mira"));
        QCOMPARE(said.size(), 2); // each line once, whole
        QCOMPARE(said.last(), QVariantList({QStringLiteral("ระวังข้างหลัง"), QStringLiteral("Mira")}));
        // and the earlier line goes with the next one as context
        p.onText(QStringLiteral("Something new here."), 4, 20, true);
        QTRY_VERIFY_WITH_TIMEOUT(m.find(QStringLiteral("Something new here."), {}, {}).has_value(), 5000);
        const QJsonArray msgs = ai.bodies.last()["messages"].toArray();
        QVERIFY(msgs.size() >= 5);
        QVERIFY(msgs[msgs.size() - 2].toObject()["content"].toString().contains(QStringLiteral("ระวังข้างหลัง")));
    }

    void notEagerWaitsForSecondRead()
    {
        QTemporaryDir dir;
        FakeAi ai;
        QNetworkAccessManager net;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        Pipeline p(&m, &net);
        Settings s;
        s.eager = false;
        s.fast.kind = "ollama";
        s.fast.url = QStringLiteral("http://127.0.0.1:%1").arg(ai.port());
        s.fast.model = "m";
        p.setSettings(s);
        Profile pr;
        pr.name = QStringLiteral("Wait Game");
        p.setProfile(pr);
        auto asked = [&ai] { // requests for this line (not the warm-up ones)
            int n = 0;
            for (const auto &b : ai.bodies)
                n += b["messages"].toArray().last().toObject()["content"].toString().contains(QStringLiteral("Hold on"));
            return n;
        };
        p.onText(QStringLiteral("Hold on a second."), 1, 10, true); // still picture, but not eager: waits
        QTest::qWait(100);
        QCOMPARE(asked(), 0);
        p.onText(QStringLiteral("Hold on a second."), 2, 10, true); // the same again: go
        QTRY_COMPARE_WITH_TIMEOUT(asked(), 1, 3000);
    }

    // a video behind the text: OCR flips between the whole line and bits of it — nothing flickers
    void flippingReadsDontFlicker()
    {
        QTemporaryDir dir;
        FakeAi ai;
        ai.answer = QStringLiteral("ใจเย็นๆ สิ");
        QNetworkAccessManager net;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        Pipeline p(&m, &net);
        Settings s;
        s.fast.kind = "ollama";
        s.fast.url = QStringLiteral("http://127.0.0.1:%1").arg(ai.port());
        s.fast.model = "m";
        p.setSettings(s);
        Profile pr;
        pr.name = QStringLiteral("Flip Game");
        p.setProfile(pr);
        QSignalSpy shown(&p, &Pipeline::showText), lines(&p, &Pipeline::lineChanged);
        const QString full = QStringLiteral("Be cool, don't you know."), part = QStringLiteral("Be now.");
        p.onText(full, 1, 10, false); // moving picture: waits for a second read
        p.onText(full, 2, 10, false); // agreed: translated
        QTRY_VERIFY_WITH_TIMEOUT(m.find(full, {}, {}).has_value(), 5000);
        QTest::qWait(50);
        const int asked = ai.bodies.size(), rows = lines.size();
        for (int i = 0; i < 6; ++i) { // flipping: a part read once at a time never takes over
            p.onText(part, 10 + 2 * i, 10, false);
            p.onText(full, 11 + 2 * i, 10, false);
        }
        QTest::qWait(100);
        Q_UNUSED(asked); // misreads may be guessed at (Ollama), but nothing of them is shown or kept
        QCOMPARE(lines.size(), rows);
        QVERIFY(!m.find(part, {}, {}).has_value());
        for (const auto &call : shown)
            QVERIFY(!call.at(0).toString().isEmpty()); // never an empty box
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ใจเย็นๆ สิ"));
        // the line coming back after another one: shown at once, not translated again
        ai.answer = QStringLiteral("อะไรนะ");
        p.onText(QStringLiteral("What did you say?"), 40, 10, true);
        QTRY_VERIFY_WITH_TIMEOUT(m.find(QStringLiteral("What did you say?"), {}, {}).has_value(), 5000);
        QTest::qWait(50);
        const int asked2 = ai.bodies.size();
        p.onText(full, 41, 10, true);
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ใจเย็นๆ สิ"));
        QCOMPARE(ai.bodies.size(), asked2);
    }

    // the first read of a moving picture is translated unseen; the second read shows it at once
    void firstReadTranslatedAhead()
    {
        QTemporaryDir dir;
        FakeAi ai;
        ai.answer = QStringLiteral("ไปทางนี้");
        QNetworkAccessManager net;
        Memory m;
        QVERIFY(m.open(dir.filePath("m.db")));
        Pipeline p(&m, &net);
        Settings s;
        s.fast.kind = "ollama";
        s.fast.url = QStringLiteral("http://127.0.0.1:%1").arg(ai.port());
        s.fast.model = "m";
        p.setSettings(s);
        Profile pr;
        pr.name = QStringLiteral("Ahead Game");
        p.setProfile(pr);
        QSignalSpy shown(&p, &Pipeline::showText);
        p.onText(QStringLiteral("This way, quickly."), 1, 10, false);
        QTest::qWait(300); // the answer comes while waiting for the second read
        QCOMPARE(shown.size(), 0);
        p.onText(QStringLiteral("This way, quickly."), 2, 10, false);
        QVERIFY(!shown.isEmpty()); // shown at the second read, nothing more to wait for
        QCOMPARE(shown.last().at(0).toString(), QStringLiteral("ไปทางนี้"));
        QVERIFY(m.find(QStringLiteral("This way, quickly."), {}, {}).has_value());
    }
};

int main(int argc, char **argv)
{
    QTemporaryDir home; // never the person's own Hermes folder
    qputenv("HERMES_HOME", home.path().toUtf8());
    QGuiApplication app(argc, argv);
    TestCore t;
    return QTest::qExec(&t, argc, argv);
}
#include "test_core.moc"
