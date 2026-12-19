#include "ocr.h"

#include <QElapsedTimer>
#include <QMetaObject>

Ocr::Ocr(QObject *parent) : QObject(parent)
{
    m_thread.setObjectName(QStringLiteral("ocr"));
    m_worker = new QObject;
    m_worker->moveToThread(&m_thread);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_thread.start(QThread::HighPriority);
}

Ocr::~Ocr()
{
    QMetaObject::invokeMethod(
        m_worker,
        [this] {
            if (m_impl)
                ocrDestroy(m_impl);
            m_impl = nullptr;
        },
        Qt::BlockingQueuedConnection);
    m_thread.quit();
    m_thread.wait();
}

bool Ocr::busy() const
{
    QMutexLocker l(&m_mutex);
    return m_running;
}

void Ocr::request(const QImage &dialogue, const QImage &speaker, double scale, qint64 seq)
{
    QMutexLocker l(&m_mutex);
    m_next = {dialogue, speaker, scale, seq, true};
    if (m_running)
        return; // taken when the read now running ends
    m_running = true;
    QMetaObject::invokeMethod(m_worker, [this] { work(); }, Qt::QueuedConnection);
}

static QImage prepare(const QImage &img, double scale)
{
    if (img.isNull())
        return {};
    QImage i = img.convertToFormat(QImage::Format_ARGB32);
    if (scale > 1.01) {
        const int w = int(i.width() * scale), h = int(i.height() * scale);
        if (w <= 4000 && h <= 4000)
            i = i.scaled(w, h, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    return i;
}

// on the OCR thread
void Ocr::work()
{
    if (!m_impl) {
        QString why;
        m_impl = ocrCreate(&why);
        if (!m_impl) {
            {
                QMutexLocker l(&m_mutex);
                m_running = false;
                m_next.set = false;
            }
            emit failed(why);
            return;
        }
    }
    while (true) {
        Job j;
        {
            QMutexLocker l(&m_mutex);
            if (!m_next.set) {
                m_running = false;
                return;
            }
            j = m_next;
            m_next.set = false;
        }
        QElapsedTimer t;
        t.start();
        const QString d = ocrRead(m_impl, prepare(j.d, j.scale));
        const QString s = j.s.isNull() ? QString() : ocrRead(m_impl, prepare(j.s, j.scale));
        emit done(d, s, j.seq, double(t.nsecsElapsed()) / 1e6);
    }
}
