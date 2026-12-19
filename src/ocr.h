#pragma once
// Reading the text in the areas. Windows: Windows' own OCR (Windows.Media.Ocr, English), on a
// thread of its own; only the newest pictures are read (older ones waiting are dropped).

#include <QImage>
#include <QMutex>
#include <QObject>
#include <QThread>

struct OcrImpl;

class Ocr : public QObject {
    Q_OBJECT
public:
    explicit Ocr(QObject *parent = nullptr);
    ~Ocr() override;
    // asks for a read; a request still waiting is replaced
    void request(const QImage &dialogue, const QImage &speaker, double scale, qint64 seq);
    bool busy() const;
signals:
    void done(const QString &dialogue, const QString &speaker, qint64 seq, double ms);
    void failed(const QString &why);

private:
    void work();
    QThread m_thread;
    QObject *m_worker = nullptr; // lives on m_thread: what runs there is queued to it
    mutable QMutex m_mutex;
    struct Job {
        QImage d, s;
        double scale = 1;
        qint64 seq = 0;
        bool set = false;
    } m_next;
    bool m_running = false;
    OcrImpl *m_impl = nullptr; // lives on m_thread
};

// what the platform's OCR does (ocr_win.cpp / ocr_none.cpp); called on the OCR thread only
OcrImpl *ocrCreate(QString *why);
QString ocrRead(OcrImpl *impl, const QImage &img);
void ocrDestroy(OcrImpl *impl);
