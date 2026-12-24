#pragma once
// Hermes' own copy of what the voices need — uv, Python, torch, VoxCPM and its model — all in one
// folder, apart from the PC's own Python: nothing in PATH or the registry, no cache elsewhere.
// Taking it out is deleting that folder.

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QProcessEnvironment>
#include <QStringList>
#include <QTimer>

class QFile;
class QNetworkAccessManager;
class QNetworkReply;
class QProcess;

class VoiceSetup : public QObject {
    Q_OBJECT
public:
    // what's fetched, and from where (tests: something small)
    struct Parts {
        QString uvUrl, uvSha256;
        QString torchIndex = QStringLiteral("https://download.pytorch.org/whl/cu128"); // CUDA 12.8: also the RTX 50 cards
        QStringList torch{QStringLiteral("torch==2.11.0"), QStringLiteral("torchaudio==2.11.0")};
        // torchcodec: the one made for that torch; the rest as it was on the day this was tried
        QStringList packages{QStringLiteral("voxcpm==2.0.3"), QStringLiteral("torchcodec==0.11.1"), QStringLiteral("--exclude-newer"), QStringLiteral("2026-12-24")};
        QString model = QStringLiteral("openbmb/VoxCPM2");
        qint64 needBytes = 20ll * 1024 * 1024 * 1024;
        Parts();
    };

    VoiceSetup(QNetworkAccessManager *net, QObject *parent = nullptr) : VoiceSetup(net, Parts(), parent) {}
    VoiceSetup(QNetworkAccessManager *net, const Parts &parts, QObject *parent = nullptr);
    ~VoiceSetup() override;

    static QString defaultRoot();
    static bool installed(const QString &root);
    static QString python(const QString &root); // in Hermes' copy (whether it's there or not)
    // for everything run from there: the PC's own Python settings kept out, every cache inside
    static QProcessEnvironment environment(const QString &root);

    void start(const QString &root); // carries on where a stopped one left off
    void cancel();
    bool running() const { return m_step >= 0; }
    static bool remove(const QString &root); // only what Hermes put there

signals:
    void progress(const QString &s);
    void finished(bool ok, const QString &why); // why empty and !ok: cancelled

private:
    void step(int n);
    void download();
    void run(const QString &program, const QStringList &args);
    void end(bool ok, const QString &why);

    QNetworkAccessManager *m_net;
    Parts m_parts;
    QString m_root, m_label, m_last;
    int m_step = -1;
    QPointer<QNetworkReply> m_reply;
    QPointer<QProcess> m_proc;
    QElapsedTimer m_clock;
    QTimer m_tell;
};
