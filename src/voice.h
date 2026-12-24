#pragma once
// The lines spoken: each character has a voice (a short recording and how to say things), a local
// server (scripts/hermes_voice.py, VoxCPM2) makes the sound, and what's made is kept to be played
// again at once. The newest line wins: an older one still being made is dropped.

#include "config.h"

#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>

class QNetworkAccessManager;
class QNetworkReply;
class QProcess;

struct VoiceProfile {
    QString name, gender, style; // gender: "m", "f" or empty; style: "slow, low and menacing tone"
    QString file;                // the recording, in Hermes' voices folder
};

namespace voices {
QString dir();
QList<VoiceProfile> load();
void save(const QList<VoiceProfile> &v);
QString import(const QString &file, QString *why); // copied into Hermes' folder; its new name, empty: why not
// who speaks this line: the character's own voice, else one of their gender (always the same one).
// nobody named: noName ("" the first voice, "-" nobody). nullptr: not spoken
const VoiceProfile *pick(const QList<VoiceProfile> &all, const GameContext &g, const QString &speaker, const QString &noName);
QString speakable(const QString &th); // what's read out: no (asides), [buttons], tags; empty: nothing to say
} // namespace voices

class Voice : public QObject {
    Q_OBJECT
public:
    explicit Voice(QNetworkAccessManager *net, QObject *parent = nullptr);
    ~Voice() override;

    void setSettings(const Settings &s);
    void setProfile(const Profile &p);
    void setVoices(const QList<VoiceProfile> &v) { m_voices = v; }

    void startServer(); // run by Hermes, or (engine "url") the one at the address is used
    void stopServer();

    void say(const QString &th, const QString &speaker);
    void test(const VoiceProfile &v, const QString &th);

    struct Said {
        QString th, sp;
    };
    void prepare(const QList<Said> &lines); // made ahead, one after another; live lines go first
    void stopPreparing();
    bool preparing() const { return m_total > 0; }

signals:
    void play(const QString &wav);
    void status(const QString &s);
    void prepared(int done, int total); // total 0: over

private:
    struct Job {
        QString text, style, sample, out;
        bool operator==(const Job &o) const { return out == o.out; }
    };
    QString root() const;
    Job job(const VoiceProfile &v, const QString &text) const;
    QNetworkReply *ask(const Job &j);
    QString keep(QNetworkReply *r, const Job &j); // the sound saved; else why not
    void live(const Job &j);
    void next();
    void checkHealth();
    void prune() const;

    QNetworkAccessManager *m_net;
    Settings m_set;
    Profile m_profile;
    QList<VoiceProfile> m_voices;
    QPointer<QProcess> m_proc;
    QTimer m_health, m_retry;
    QPointer<QNetworkReply> m_live, m_ahead;
    Job m_aheadJob;
    QList<Job> m_queue;
    int m_total = 0, m_failed = 0, m_waits = 0;
    QHash<QString, qint64> m_lately; // said a moment ago: OCR flipping between two reads doesn't say it again
};
