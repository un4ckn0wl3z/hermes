#include "voice.h"
#include "textkey.h"
#include "voicesetup.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUrl>

namespace voices {

QString dir()
{
    const QString d = store::dir() + QStringLiteral("/voices");
    QDir().mkpath(d);
    return d;
}

QList<VoiceProfile> load()
{
    QList<VoiceProfile> out;
    QFile f(dir() + QStringLiteral("/voices.json"));
    if (!f.open(QIODevice::ReadOnly))
        return out;
    for (const auto &v : QJsonDocument::fromJson(f.readAll()).array()) {
        const QJsonObject o = v.toObject();
        out.append({o["name"].toString(), o["gender"].toString(), o["style"].toString(), o["file"].toString()});
    }
    return out;
}

void save(const QList<VoiceProfile> &all)
{
    QJsonArray a;
    for (const auto &v : all)
        a.append(QJsonObject{{"name", v.name}, {"gender", v.gender}, {"style", v.style}, {"file", v.file}});
    QSaveFile f(dir() + QStringLiteral("/voices.json"));
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(a).toJson());
        f.commit();
    }
}

QString import(const QString &file, QString *why)
{
    const QFileInfo in(file);
    if (in.size() > 20 * 1024 * 1024) {
        *why = QStringLiteral("ไฟล์ใหญ่เกิน 20 MB — ใช้เสียงพูดแค่ 5–10 วินาที");
        return {};
    }
    const QString name = QStringLiteral("%1.%2").arg(QDateTime::currentMSecsSinceEpoch()).arg(in.suffix().toLower());
    if (!QFile::copy(file, dir() + u'/' + name)) {
        *why = QStringLiteral("อ่านไฟล์ไม่ได้: ") + file;
        return {};
    }
    return name;
}

static QChar genderOf(const QString &g)
{
    const QString s = g.trimmed().toLower();
    if (s.startsWith(u'f') || s.startsWith(QStringLiteral("หญิง")))
        return u'f';
    if (s.startsWith(u'm') || s.startsWith(QStringLiteral("ชาย")))
        return u'm';
    return {};
}

const VoiceProfile *pick(const QList<VoiceProfile> &all, const GameContext &g, const QString &speaker, const QString &noName)
{
    auto named = [&all](const QString &n) -> const VoiceProfile * {
        for (const auto &v : all)
            if (v.name == n)
                return &v;
        return nullptr;
    };
    if (all.isEmpty())
        return nullptr;
    if (speaker.trimmed().isEmpty()) {
        if (noName == QStringLiteral("-"))
            return nullptr;
        const VoiceProfile *v = named(noName);
        return v ? v : &all.first();
    }
    QChar gender;
    for (const auto &c : g.characters)
        if (c.name.compare(speaker.trimmed(), Qt::CaseInsensitive) == 0) {
            if (c.voice == QStringLiteral("-"))
                return nullptr;
            if (const VoiceProfile *v = named(c.voice); v && !c.voice.isEmpty())
                return v;
            gender = genderOf(c.gender);
        }
    QList<const VoiceProfile *> fit;
    for (const auto &v : all)
        if (!gender.isNull() && genderOf(v.gender) == gender)
            fit << &v;
    if (fit.isEmpty())
        for (const auto &v : all)
            fit << &v;
    return fit[qsizetype(textkey::hash64(speaker.trimmed().toLower()) % quint64(fit.size()))];
}

QString speakable(const QString &th)
{
    static const QRegularExpression out(QStringLiteral("\\([^)]*\\)|\\[[^\\]]*\\]|<[^>]*>|[*_#~♪♫]"));
    QString s = th;
    s.replace(out, QStringLiteral(" "));
    s = s.simplified();
    for (QChar c : s)
        if (c.isLetterOrNumber())
            return s;
    return {};
}

} // namespace voices

static QString cacheDir() { return store::dir() + QStringLiteral("/voice-cache"); }

Voice::Voice(QNetworkAccessManager *net, QObject *parent) : QObject(parent), m_net(net)
{
    m_health.setInterval(1500);
    connect(&m_health, &QTimer::timeout, this, &Voice::checkHealth);
    m_retry.setSingleShot(true);
    m_retry.setInterval(2000);
    connect(&m_retry, &QTimer::timeout, this, &Voice::next);
    prune();
}

Voice::~Voice()
{
    stopPreparing();
    if (m_live) {
        QNetworkReply *r = m_live;
        m_live = nullptr;
        r->abort();
    }
    stopServer();
}

void Voice::setSettings(const Settings &s)
{
    const bool other = s.voiceEngine != m_set.voiceEngine || s.voiceRoot != m_set.voiceRoot || s.voicePython != m_set.voicePython || s.voiceUrl != m_set.voiceUrl;
    const bool off = m_set.voiceOn && !s.voiceOn;
    m_set = s;
    if (off)
        stopPreparing();
    if (off || other)
        stopServer();
}

void Voice::setProfile(const Profile &p)
{
    if (p.slug() != m_profile.slug())
        stopPreparing();
    m_profile = p;
}

// ------------------------------------------------------------------ the server

QString Voice::root() const { return m_set.voiceRoot.isEmpty() ? VoiceSetup::defaultRoot() : m_set.voiceRoot; }

void Voice::startServer()
{
    if (m_proc)
        return;
    if (m_set.voiceEngine == QStringLiteral("url")) {
        m_health.start(); // someone else runs it: only see whether it's there
        return;
    }
    const bool own = m_set.voiceEngine == QStringLiteral("own");
    if (own ? !VoiceSetup::installed(root()) : m_set.voicePython.isEmpty()) {
        emit status(own ? QStringLiteral("ยังไม่ได้ติดตั้งตัวสร้างเสียง — แท็บเสียง → ติดตั้ง") : QStringLiteral("ยังไม่ได้เลือก Python ที่ลง voxcpm ไว้"));
        return;
    }
    const QString python = own ? VoiceSetup::python(root()) : m_set.voicePython;
    QFile in(QStringLiteral(":/hermes_voice.py"));
    const QString script = store::dir() + QStringLiteral("/hermes_voice.py");
    QSaveFile out(script);
    if (!in.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly) || out.write(in.readAll()) < 0 || !out.commit()) {
        emit status(QStringLiteral("เขียนไฟล์ไม่ได้: ") + script);
        return;
    }
    auto *p = new QProcess(this);
    m_proc = p;
    QProcessEnvironment env = own ? VoiceSetup::environment(root()) : QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("PYTHONUTF8"), QStringLiteral("1"));
    p->setProcessEnvironment(env);
    p->setProcessChannelMode(QProcess::MergedChannels);
    p->setStandardOutputFile(store::dir() + QStringLiteral("/voice.log"));
    connect(p, &QProcess::errorOccurred, this, [this, p, python](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || p != m_proc)
            return;
        m_health.stop();
        m_proc = nullptr;
        p->deleteLater();
        emit status(QStringLiteral("เปิด Python ไม่ได้: ") + python);
    });
    connect(p, &QProcess::finished, this, [this, p] {
        p->deleteLater();
        if (p != m_proc)
            return; // stopped by Hermes
        m_health.stop();
        m_proc = nullptr;
        emit status(QStringLiteral("ตัวสร้างเสียงปิดเอง — ดูสาเหตุใน %1/voice.log").arg(store::dir()));
    });
    p->start(python, {script, QStringLiteral("--port"), QString::number(QUrl(m_set.voiceUrl).port(8777)), QStringLiteral("--with-parent")});
    emit status(QStringLiteral("กำลังโหลดตัวสร้างเสียง…"));
    m_health.start();
}

void Voice::stopServer()
{
    m_health.stop();
    if (!m_proc)
        return;
    QProcess *p = m_proc;
    m_proc = nullptr;
    p->closeWriteChannel(); // it quits by itself when this closes
    if (!p->waitForFinished(1500)) {
        p->kill();
        p->waitForFinished(1000);
    }
    p->deleteLater();
}

void Voice::checkHealth()
{
    QNetworkRequest q(QUrl(m_set.voiceUrl + QStringLiteral("/health")));
    q.setTransferTimeout(1400);
    QNetworkReply *r = m_net->get(q);
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        if (!m_health.isActive())
            return;
        if (r->error() != QNetworkReply::NoError) {
            if (!m_proc) {
                m_health.stop();
                emit status(QStringLiteral("ไม่มีตัวสร้างเสียงที่ %1").arg(m_set.voiceUrl));
            }
            return; // still starting
        }
        const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
        const QString err = o["error"].toString();
        if (!err.isEmpty() || o["ready"].toBool()) {
            m_health.stop();
            emit status(err.isEmpty() ? QStringLiteral("ตัวสร้างเสียงพร้อม") : QStringLiteral("โหลดตัวสร้างเสียงไม่ได้: ") + err);
        }
    });
}

// ------------------------------------------------------------------ making and keeping

Voice::Job Voice::job(const VoiceProfile &v, const QString &text) const
{
    Job j;
    j.text = text;
    j.style = v.style;
    j.sample = voices::dir() + u'/' + v.file;
    const QFileInfo fi(j.sample);
    QCryptographicHash h(QCryptographicHash::Sha1);
    for (const QString &s : {QStringLiteral("voxcpm2/1"), v.file, QString::number(fi.size()), v.style, text}) {
        h.addData(s.toUtf8());
        h.addData(QByteArray(1, '\0'));
    }
    j.out = cacheDir() + u'/' + QString::fromLatin1(h.result().toHex()) + QStringLiteral(".wav");
    return j;
}

QNetworkReply *Voice::ask(const Job &j)
{
    QFile f(j.sample);
    if (!f.open(QIODevice::ReadOnly))
        return nullptr;
    QNetworkRequest q(QUrl(m_set.voiceUrl + QStringLiteral("/tts")));
    q.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    q.setRawHeader("X-Hermes", "1");
    q.setTransferTimeout(120000); // nothing comes until the whole line is made
    return m_net->post(q, QJsonDocument(QJsonObject{{"text", j.text},
                                                    {"style", j.style},
                                                    {"ref", QString::fromLatin1(f.readAll().toBase64())},
                                                    {"ext", QFileInfo(j.sample).suffix()}})
                              .toJson(QJsonDocument::Compact));
}

QString Voice::keep(QNetworkReply *r, const Job &j)
{
    const QByteArray d = r->readAll();
    if (r->error() != QNetworkReply::NoError) {
        const QString why = QJsonDocument::fromJson(d).object()["error"].toString();
        return why.isEmpty() ? r->errorString() : why;
    }
    if (!d.startsWith("RIFF"))
        return QStringLiteral("ไม่ได้เสียงกลับมา");
    QDir().mkpath(cacheDir());
    QSaveFile f(j.out);
    if (!f.open(QIODevice::WriteOnly) || f.write(d) != d.size() || !f.commit())
        return QStringLiteral("เขียนไฟล์ไม่ได้: ") + j.out;
    return {};
}

void Voice::say(const QString &th, const QString &speaker)
{
    if (!m_set.voiceOn)
        return;
    const QString text = voices::speakable(th);
    const VoiceProfile *v = voices::pick(m_voices, m_profile.ctx, speaker, m_set.voiceNoName);
    if (text.isEmpty() || !v)
        return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_lately.removeIf([now](QHash<QString, qint64>::iterator it) { return now - it.value() > 10000; });
    const QString key = speaker + u'\n' + text;
    if (m_lately.contains(key))
        return;
    m_lately.insert(key, now);
    live(job(*v, text));
}

void Voice::test(const VoiceProfile &v, const QString &th)
{
    startServer();
    live(job(v, voices::speakable(th)));
}

void Voice::live(const Job &j)
{
    if (QNetworkReply *old = m_live) { // the newest line wins
        m_live = nullptr;
        old->abort();
    }
    if (QFile::exists(j.out)) {
        emit play(j.out);
        next();
        return;
    }
    if (QNetworkReply *r = m_ahead) { // the card is for this line now; that one again later
        m_ahead = nullptr;
        m_queue.prepend(m_aheadJob);
        r->abort();
    }
    QNetworkReply *r = ask(j);
    if (!r) {
        emit status(QStringLiteral("ไม่มีไฟล์เสียงต้นแบบ: ") + j.sample);
        return;
    }
    m_live = r;
    connect(r, &QNetworkReply::finished, this, [this, r, j] {
        r->deleteLater();
        if (r != m_live)
            return; // a newer line took over
        m_live = nullptr;
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString why = keep(r, j);
        if (why.isEmpty())
            emit play(j.out);
        else if (code == 503 || (m_proc && code == 0))
            emit status(QStringLiteral("ตัวสร้างเสียงยังโหลดไม่เสร็จ — บรรทัดนี้ไม่มีเสียง"));
        else
            emit status(QStringLiteral("สร้างเสียงไม่ได้: ") + why);
        next();
    });
}

void Voice::prepare(const QList<Said> &lines)
{
    stopPreparing();
    QSet<QString> seen;
    for (const Said &l : lines) {
        const QString text = voices::speakable(l.th);
        const VoiceProfile *v = voices::pick(m_voices, m_profile.ctx, l.sp, m_set.voiceNoName);
        if (text.isEmpty() || !v)
            continue;
        const Job j = job(*v, text);
        if (seen.contains(j.out) || QFile::exists(j.out))
            continue;
        seen.insert(j.out);
        m_queue << j;
    }
    if (m_queue.isEmpty()) {
        emit prepared(0, 0);
        return;
    }
    m_total = int(m_queue.size());
    m_failed = m_waits = 0;
    startServer();
    emit prepared(0, m_total);
    next();
}

void Voice::stopPreparing()
{
    m_retry.stop();
    m_queue.clear();
    const bool was = m_total > 0;
    m_total = 0;
    if (QNetworkReply *r = m_ahead) {
        m_ahead = nullptr;
        r->abort();
    }
    if (was)
        emit prepared(0, 0);
}

void Voice::next()
{
    if (!m_total || m_live || m_ahead || m_retry.isActive())
        return;
    if (m_queue.isEmpty()) {
        const int made = m_total - m_failed;
        m_total = 0;
        emit prepared(0, 0);
        emit status(QStringLiteral("สร้างเสียงล่วงหน้าเสร็จ %1 บรรทัด").arg(made) +
                    (m_failed ? QStringLiteral(" (ไม่ได้ %1)").arg(m_failed) : QString()));
        return;
    }
    m_aheadJob = m_queue.takeFirst();
    QNetworkReply *r = ask(m_aheadJob);
    if (!r) {
        ++m_failed;
        m_retry.start(0);
        return;
    }
    m_ahead = r;
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        if (r != m_ahead)
            return;
        m_ahead = nullptr;
        const int code = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString why = keep(r, m_aheadJob);
        if (code == 503 || code == 0) { // loading, or not there yet
            m_queue.prepend(m_aheadJob);
            if (code == 0 && !m_proc && ++m_waits > 3) {
                stopPreparing();
                emit status(QStringLiteral("ไม่มีตัวสร้างเสียงที่ ") + m_set.voiceUrl);
                return;
            }
            m_retry.start(2000);
            return;
        }
        m_waits = 0;
        if (!why.isEmpty()) {
            ++m_failed;
            qWarning("voice: %s", qPrintable(why));
            if (m_failed >= 5 && m_failed == m_total - int(m_queue.size())) { // nothing works: no use going on
                stopPreparing();
                emit status(QStringLiteral("สร้างเสียงไม่ได้: ") + why);
                return;
            }
        }
        emit prepared(m_total - int(m_queue.size()), m_total);
        next();
    });
}

// the oldest sounds go when there's more than 4 GB of them
void Voice::prune() const
{
    const QFileInfoList l = QDir(cacheDir()).entryInfoList({QStringLiteral("*.wav")}, QDir::Files, QDir::Time); // newest first
    qint64 sum = 0;
    for (const QFileInfo &f : l)
        if ((sum += f.size()) > 4ll * 1024 * 1024 * 1024)
            QFile::remove(f.filePath());
}
