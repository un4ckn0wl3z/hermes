#include "devicewindow.h"

#include <QAudioDevice>
#include <QAudioInput>
#include <QAudioOutput>
#include <QDateTime>
#include <QGraphicsVideoItem>
#include <QKeyEvent>
#include <QMediaDevices>
#include <QMouseEvent>
#include <QPainter>
#include <QVideoFrame>
#include <QVideoSink>

class SubtitleItem : public QGraphicsItem {
public:
    QRectF boundingRect() const override { return m_rect; }
    void paint(QPainter *p, const QStyleOptionGraphicsItem *, QWidget *) override
    {
        if (!m_on)
            return;
        SubtitleLook look = m_look;
        if (m_cover) {
            p->setRenderHint(QPainter::Antialiasing);
            p->setPen(Qt::NoPen);
            p->setBrush(QColor(0, 0, 0, std::max(look.bgOpacity, 92) * 255 / 100));
            p->drawRoundedRect(m_rect, 10, 10);
            look.bgOpacity = 0;
        }
        SubtitlePainter::paint(*p, m_rect.toRect(), look, m_th, m_en, m_sp, m_final);
    }
    void set(const QRectF &r)
    {
        prepareGeometryChange();
        m_rect = r;
    }
    SubtitleLook m_look;
    QString m_th, m_en, m_sp;
    bool m_final = true, m_on = false, m_cover = false;

private:
    QRectF m_rect;
};

DeviceWindow::DeviceWindow(QWidget *parent) : QGraphicsView(parent)
{
    setWindowTitle(tr("Hermes — capture card"));
    setScene(&m_scene);
    setBackgroundBrush(Qt::black);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setRenderHint(QPainter::Antialiasing);
    m_video = new QGraphicsVideoItem;
    m_video->setAspectRatioMode(Qt::KeepAspectRatio);
    m_scene.addItem(m_video);
    m_sub = new SubtitleItem;
    m_sub->setZValue(10);
    m_scene.addItem(m_sub);
    m_session.setVideoOutput(m_video);
    connect(m_video->videoSink(), &QVideoSink::videoFrameChanged, this, &DeviceWindow::frame);
    resize(1280, 720);
}

DeviceWindow::~DeviceWindow() { closeDevice(); }

bool DeviceWindow::open(const QByteArray &cameraId, bool withSound, QString *why)
{
    closeDevice();
    QCameraDevice dev;
    for (const QCameraDevice &d : QMediaDevices::videoInputs())
        if (d.id() == cameraId)
            dev = d;
    if (dev.isNull()) {
        *why = tr("The capture card isn't there.");
        return false;
    }
    m_camera = new QCamera(dev, this);
    // its best format: the biggest, then the fastest
    QCameraFormat best;
    for (const QCameraFormat &f : dev.videoFormats()) {
        const auto area = [](const QCameraFormat &x) { return x.resolution().width() * x.resolution().height(); };
        if (best.isNull() || area(f) > area(best) || (area(f) == area(best) && f.maxFrameRate() > best.maxFrameRate()))
            best = f;
    }
    if (!best.isNull())
        m_camera->setCameraFormat(best);
    m_session.setCamera(m_camera);
    if (withSound) {
        // the card's own sound input (named like it), played here
        QAudioDevice in;
        const QString name = dev.description();
        for (const QAudioDevice &a : QMediaDevices::audioInputs())
            if (a.description().contains(name.left(12), Qt::CaseInsensitive) || name.contains(a.description().left(12), Qt::CaseInsensitive))
                in = a;
        if (!in.isNull()) {
            m_audioIn = new QAudioInput(in, this);
            m_audioOut = new QAudioOutput(this);
            m_session.setAudioInput(m_audioIn);
            m_session.setAudioOutput(m_audioOut);
        } else {
            qWarning("capture card: no sound input named like \"%s\"", qPrintable(name));
        }
    }
    m_camera->start();
    if (m_camera->error() != QCamera::NoError) {
        *why = m_camera->errorString();
        return false;
    }
    show();
    return true;
}

void DeviceWindow::closeDevice()
{
    if (m_camera)
        m_camera->stop();
    m_session.setCamera(nullptr);
    m_session.setAudioInput(nullptr);
    m_session.setAudioOutput(nullptr);
    delete m_camera;
    delete m_audioIn;
    delete m_audioOut;
}

void DeviceWindow::setAreas(const Areas &a)
{
    m_areas = a;
    layoutSubtitle();
}

void DeviceWindow::setOutput(const QRect &frameRect)
{
    m_output = frameRect;
    layoutSubtitle();
}

void DeviceWindow::setLook(const SubtitleLook &look, const QString &place)
{
    m_look = look;
    m_place = place;
    m_sub->m_look = look;
    layoutSubtitle();
}

void DeviceWindow::frame(const QVideoFrame &f)
{
    if (!f.isValid())
        return;
    if (f.size() != m_frameSize) {
        m_frameSize = f.size();
        layoutSubtitle();
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastGrab < m_gapMs && m_pickStep < 0)
        return; // 30 reads a second are plenty (settings)
    if (m_areas.dialogue.isEmpty() && m_pickStep < 0)
        return;
    m_lastGrab = now;
    m_last = f.toImage();
    if (m_pickStep >= 0 || m_last.isNull())
        return;
    auto crop = [&](const QRect &r) { return r.isEmpty() ? QImage() : m_last.copy(r.intersected(m_last.rect())).convertToFormat(QImage::Format_ARGB32); };
    emit grabbed(crop(m_areas.dialogue), crop(m_areas.speaker), now);
}

QRectF DeviceWindow::videoRect() const
{
    const QSizeF native = m_frameSize.isValid() ? QSizeF(m_frameSize) : QSizeF(16, 9);
    QSizeF s = native.scaled(viewport()->size(), Qt::KeepAspectRatio);
    return QRectF(QPointF((viewport()->width() - s.width()) / 2, (viewport()->height() - s.height()) / 2), s);
}

QPoint DeviceWindow::toFrame(const QPoint &v) const
{
    const QRectF r = videoRect();
    if (!m_frameSize.isValid() || r.width() <= 0)
        return {};
    return QPoint(int((v.x() - r.x()) * m_frameSize.width() / r.width()), int((v.y() - r.y()) * m_frameSize.height() / r.height()));
}

QRect DeviceWindow::toView(const QRect &f) const
{
    const QRectF r = videoRect();
    if (!m_frameSize.isValid() || f.isEmpty())
        return {};
    const double sx = r.width() / m_frameSize.width(), sy = r.height() / m_frameSize.height();
    return QRect(int(r.x() + f.x() * sx), int(r.y() + f.y() * sy), int(f.width() * sx), int(f.height() * sy));
}

void DeviceWindow::resizeEvent(QResizeEvent *e)
{
    QGraphicsView::resizeEvent(e);
    m_scene.setSceneRect(QRectF(QPointF(0, 0), viewport()->size()));
    m_video->setSize(viewport()->size());
    layoutSubtitle();
}

void DeviceWindow::layoutSubtitle()
{
    const QRect a = toView(m_areas.dialogue);
    const QRectF vr = videoRect();
    QRectF r;
    const QRect out = toView(m_output);
    if (m_place == QStringLiteral("custom") && !out.isEmpty()) {
        const int h = std::max(out.height(), SubtitlePainter::height(m_look, out.width(), m_sub->m_th.isEmpty() ? QStringLiteral("ก") : m_sub->m_th,
                                                                     m_sub->m_en, m_sub->m_sp));
        r = QRectF(out.x(), out.y(), out.width(), h);
    } else if (a.isEmpty()) {
        r = QRectF(vr.left() + vr.width() * 0.1, vr.bottom() - vr.height() * 0.22, vr.width() * 0.8, vr.height() * 0.2);
    } else {
        const int w = std::max(a.width(), int(vr.width() * 0.6));
        const int h = std::max(SubtitlePainter::height(m_look, w, m_sub->m_th.isEmpty() ? QStringLiteral("ก") : m_sub->m_th, m_sub->m_en, m_sub->m_sp),
                               m_place == QStringLiteral("cover") ? a.height() : 0);
        int y = m_place == QStringLiteral("cover") ? a.center().y() - h / 2 : m_place == QStringLiteral("above") ? a.top() - h - 4 : a.bottom() + 4;
        if (m_place != QStringLiteral("cover") && (y + h > vr.bottom() || y < vr.top())) // no room: the other side
            y = y > a.top() ? a.top() - h - 4 : a.bottom() + 4;
        r = QRectF(a.center().x() - w / 2.0, std::clamp<double>(y, vr.top(), vr.bottom() - h), w, h);
    }
    m_sub->m_cover = m_place == QStringLiteral("cover") && !a.isEmpty();
    m_sub->set(r);
    m_sub->update();
}

void DeviceWindow::showText(const QString &th, const QString &en, const QString &sp, bool final)
{
    m_sub->m_th = th;
    m_sub->m_en = en;
    m_sub->m_sp = sp;
    m_sub->m_final = final;
    m_sub->m_on = true;
    layoutSubtitle();
}

void DeviceWindow::hideText()
{
    m_sub->m_on = false;
    m_sub->update();
}

void DeviceWindow::startPicking(int firstStep)
{
    m_pickStep = firstStep;
    m_pickD = m_areas.dialogue;
    m_pickS = m_areas.speaker;
    m_pickO = m_output;
    setCursor(Qt::CrossCursor);
    viewport()->update();
}

void DeviceWindow::drawForeground(QPainter *p, const QRectF &)
{
    if (m_pickStep < 0)
        return;
    p->fillRect(QRect(0, 0, viewport()->width(), 40), QColor(0, 0, 0, 190));
    p->setPen(Qt::white);
    p->drawText(QRect(12, 0, viewport()->width() - 24, 40), Qt::AlignVCenter,
                m_pickStep == 0   ? QStringLiteral("1/3  ลากกรอบรอบที่ซับเดิมขึ้น   Enter: ต่อไป   Esc: ยกเลิก")
                : m_pickStep == 1 ? QStringLiteral("2/3  กรอบชื่อคนพูด (ถ้ามี)   Enter: ต่อไป   S: ไม่มี   Backspace: ย้อน")
                                  : QStringLiteral("3/3  กรอบที่จะให้คำแปลขึ้น   Enter: เสร็จ   S: วางอัตโนมัติ   Backspace: ย้อน"));
    auto box = [&](const QRect &f, const QColor &c) {
        const QRect v = toView(f);
        if (v.isEmpty())
            return;
        p->setPen(QPen(c, 2));
        p->setBrush(Qt::NoBrush);
        p->drawRect(v);
    };
    box(m_pickD, QColor(0xF2, 0xC1, 0x4E));
    box(m_pickS, QColor(0x6E, 0xC8, 0xFF));
    box(m_pickO, QColor(0x7E, 0xE0, 0x8E));
}

void DeviceWindow::mousePressEvent(QMouseEvent *e)
{
    if (m_pickStep < 0)
        return QGraphicsView::mousePressEvent(e);
    m_from = e->position().toPoint();
    m_drag = true;
}

void DeviceWindow::mouseMoveEvent(QMouseEvent *e)
{
    if (m_pickStep < 0 || !m_drag)
        return QGraphicsView::mouseMoveEvent(e);
    const QRect r = QRect(toFrame(m_from), toFrame(e->position().toPoint())).normalized();
    (m_pickStep == 0 ? m_pickD : m_pickStep == 1 ? m_pickS : m_pickO) = r;
    viewport()->update();
}

void DeviceWindow::mouseReleaseEvent(QMouseEvent *e)
{
    if (m_pickStep < 0 || !m_drag)
        return QGraphicsView::mouseReleaseEvent(e);
    m_drag = false;
    const QRect r = QRect(toFrame(m_from), toFrame(e->position().toPoint())).normalized();
    if (r.width() >= 12 && r.height() >= 8) {
        (m_pickStep == 0 ? m_pickD : m_pickStep == 1 ? m_pickS : m_pickO) = r;
        if (m_pickStep < 2)
            ++m_pickStep;
    }
    viewport()->update();
}

void DeviceWindow::mouseDoubleClickEvent(QMouseEvent *e)
{
    if (m_pickStep >= 0)
        return;
    isFullScreen() ? showNormal() : showFullScreen();
    e->accept();
}

void DeviceWindow::keyPressEvent(QKeyEvent *e)
{
    if (m_pickStep >= 0) {
        switch (e->key()) {
        case Qt::Key_Escape:
            m_pickStep = -1;
            unsetCursor();
            viewport()->update();
            return;
        case Qt::Key_Backspace:
            if (m_pickStep > 0)
                --m_pickStep;
            viewport()->update();
            return;
        case Qt::Key_S:
            if (m_pickStep == 1)
                m_pickS = {};
            if (m_pickStep == 2)
                m_pickO = {};
            [[fallthrough]];
        case Qt::Key_Return:
        case Qt::Key_Enter:
            if (m_pickD.isEmpty())
                return;
            if (m_pickStep < 2) {
                ++m_pickStep;
                viewport()->update();
                return;
            }
            m_pickStep = -1;
            unsetCursor();
            viewport()->update();
            emit picked(m_pickD, m_pickS, m_pickO);
            return;
        default:
            break;
        }
    }
    if (e->key() == Qt::Key_F11)
        isFullScreen() ? showNormal() : showFullScreen();
    else if (e->key() == Qt::Key_Escape && isFullScreen())
        showNormal();
    else
        QGraphicsView::keyPressEvent(e);
}

DeviceSource::DeviceSource(DeviceWindow *w, QByteArray id, bool sound, QObject *parent)
    : FrameSource(parent), m_w(w), m_id(std::move(id)), m_sound(sound)
{
    connect(w, &DeviceWindow::grabbed, this, &FrameSource::grabbed);
}

void DeviceSource::setAreas(const Areas &a)
{
    if (m_w)
        m_w->setAreas(a);
}

void DeviceSource::setOptions(const CaptureOptions &o)
{
    m_opt = o;
    if (m_w)
        m_w->setMaxFps(o.fps);
}

bool DeviceSource::start(QString *why) { return m_w && m_w->open(m_id, m_sound, why); }

void DeviceSource::stop()
{
    if (m_w)
        m_w->closeDevice();
}
