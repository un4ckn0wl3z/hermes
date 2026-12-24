#pragma once
// From pictures to Thai on screen:
//   the areas change → once they hold still (or every so often if video moves behind them) → OCR
//   → a new line? → from memory (instant) or a translator (streamed; a better one may replace it)
//   → shown, kept in memory and in the conversation sent with the next lines.

#include "capture.h"
#include "config.h"
#include "memory.h"
#include "translators.h"

#include <QElapsedTimer>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QVector>

class Ocr;
class QNetworkAccessManager;

struct Line {
    qint64 id = 0;
    QString src, sp, th, by, kind; // kind: "memory: exact" / "near" / "template", "translated", "refined", "edited", "error"
    double ocrMs = 0, firstMs = -1, doneMs = -1;
    qint64 at = 0;
    bool final = false;
    // the translator's side while it runs
    bool spec = false;     // started on a first read, not shown until a second read agrees
    QString partial;       // the words so far
    bool fastDone = false; // the fast one ended while the line was still a guess
    QString fastText, fastErr;
};

class Pipeline : public QObject {
    Q_OBJECT
public:
    Pipeline(Memory *memory, QNetworkAccessManager *net, QObject *parent = nullptr);
    ~Pipeline() override;

    void setSettings(const Settings &s);
    void setProfile(const Profile &p);
    const Profile &profile() const { return m_profile; }

    bool start(FrameSource *source, QString *why); // source is not owned
    void stop();
    bool running() const { return m_source != nullptr; }

    // the parts, also for tests
    void onGrab(const QImage &dialogue, qint64 ms);
    void onText(const QString &dialogue, qint64 seq, double ocrMs, bool stable);

    void retranslate();                                   // the line on screen again, with the better translator
    void edit(qint64 lineId, const QString &th);          // a person's translation: kept as the best one
    const QVector<Line> &lines() const { return m_lines; } // the history (newest last)
    // the overlay's test colour over the text area: does the capture see it?
    void startProbe();
    bool endProbe(); // true: the capture sees Hermes' own window

signals:
    void showText(const QString &th, const QString &en, const QString &sp, bool final);
    void hideText();
    void say(const QString &th, const QString &sp); // the line on screen has its last words: can be spoken
    void lineChanged(const Line &line);
    void read(const QString &en, const QString &sp, double ms); // every OCR read (for the live view)
    void status(const QString &s);

private:
    void ask(bool stable);
    void tick();
    void present(const QString &en, const QString &sp, const QString &th, const QString &kind, double ocrMs);
    void translate(const QString &en, const QString &sp, double ocrMs, bool refineOnly);
    qint64 newLine(const QString &en, const QString &sp, double ocrMs);
    TranslateJob *startFast(qint64 id, const TranslatorConfig &cfg, const TranslateRequest &req, bool refineOnly);
    TranslateJob *startRefine(qint64 id, const TranslateRequest &req);
    void fastFinished(Line &l, const QString &t, const QString &err, const QString &by, bool refineOnly);
    // a line read once while the picture moves: translated already (unseen), shown if the next read agrees
    void speculate(const QString &en, const QString &sp, const QString &key, const QSet<quint32> &grams, double ocrMs);
    bool adoptSpec(const QString &key, const QSet<quint32> &grams);
    void dropSpec();
    void commit(Line &l, const QString &th, const QString &by, const QString &kind);
    // the line from memory; also one kept before the name was taken off it ("Mira: Hold the gate!")
    std::optional<Memory::Hit> recall(const QString &en, const QString &sp, const QString &whole);
    TranslateRequest request(const QString &en, const QString &sp) const;
    Line *line(qint64 id);
    void emitLine(const Line &l);
    void cancelJobs();
    void settle(); // the line being translated is left: what it has is kept, else it's dropped
    void remember(const QString &key, const QSet<quint32> &grams, const QString &en, const QString &sp, const QString &th);

    Memory *m_memory;
    QNetworkAccessManager *m_net;
    Settings m_set;
    Profile m_profile;
    QPointer<FrameSource> m_source;
    Ocr *m_ocr = nullptr;

    // watching the areas
    QVector<uchar> m_sig;
    QImage m_d;
    bool m_dirty = false;
    qint64 m_lastChange = 0, m_lastAsk = 0, m_seq = 0;
    QHash<qint64, bool> m_seqStable;
    QTimer m_tick;
    QElapsedTimer m_clock;

    // the line now
    struct Current {
        qint64 id = 0;
        QString key, en, sp;
        QSet<quint32> grams;
        bool active = false;
    } m_cur;
    QString m_waitKey; // a line read once while the picture was moving: a second read must agree
    int m_empty = 0;   // reads in a row with nothing in them
    struct Recent {    // lines shown lately: OCR flipping between two reads doesn't start over
        QString key, en, sp, th;
        QSet<quint32> grams;
    };
    QVector<Recent> m_recent;
    // the overlay seen by the capture? (checked at start with a test colour)
    bool m_probing = false, m_probeSeen = false;
    QTimer m_hide;
    QPointer<TranslateJob> m_fastJob, m_refineJob, m_specJob;
    struct Spec {
        qint64 id = 0;
        QString key;
        QSet<quint32> grams;
    } m_spec;

    QVector<Turn> m_turns; // the conversation sent with each line (only added to, trimmed in jumps)
    QVector<Line> m_lines;
    qint64 m_nextId = 1;
};
