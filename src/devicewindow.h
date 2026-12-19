#pragma once
// A capture card (a console): its picture and sound in Hermes' own window, the translation drawn
// on it, the areas read from its frames.

#include "capture.h"
#include "overlay.h"

#include <QCamera>
#include <QGraphicsView>
#include <QMediaCaptureSession>
#include <QPointer>

class QAudioInput;
class QAudioOutput;
class QGraphicsVideoItem;
class QVideoFrame;
class SubtitleItem;

class DeviceWindow : public QGraphicsView {
    Q_OBJECT
public:
    explicit DeviceWindow(QWidget *parent = nullptr);
    ~DeviceWindow() override;
    bool open(const QByteArray &cameraId, bool withSound, QString *why);
    void closeDevice();
    void setAreas(const Areas &a);
    void setMaxFps(int fps) { m_gapMs = fps > 0 ? 1000 / fps : 0; }
    void setOutput(const QRect &frameRect); // place "custom": where the translation goes
    void setLook(const SubtitleLook &look, const QString &place);
    void startPicking(int firstStep = 0); // drag the areas on the picture
    QImage lastFrame() const { return m_last; }

public slots:
    void showText(const QString &th, const QString &en, const QString &sp, bool final);
    void hideText();

signals:
    void grabbed(const QImage &dialogue, const QImage &speaker, qint64 ms);
    void picked(const QRect &dialogue, const QRect &speaker, const QRect &output);

protected:
    void resizeEvent(QResizeEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseDoubleClickEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void drawForeground(QPainter *p, const QRectF &r) override;

private:
    void frame(const QVideoFrame &f);
    QRectF videoRect() const;            // where the picture is in the view
    QPoint toFrame(const QPoint &view) const;
    QRect toView(const QRect &frame) const;
    void layoutSubtitle();

    QGraphicsScene m_scene;
    QGraphicsVideoItem *m_video = nullptr;
    SubtitleItem *m_sub = nullptr;
    QPointer<QCamera> m_camera;
    QPointer<QAudioInput> m_audioIn;
    QPointer<QAudioOutput> m_audioOut;
    QMediaCaptureSession m_session;
    Areas m_areas;
    QImage m_last;
    QSize m_frameSize;
    qint64 m_lastGrab = 0;
    int m_gapMs = 33; // the newest picture at most this often (settings: pictures a second)
    // picking
    int m_pickStep = -1; // -1 not picking, 0 text, 1 speaker, 2 where the translation goes
    QRect m_pickD, m_pickS, m_pickO; // frame pixels
    QRect m_output;
    QPoint m_from;
    bool m_drag = false;
    QString m_place = QStringLiteral("cover");
    SubtitleLook m_look;
};

// the window as a FrameSource for the pipeline
class DeviceSource : public FrameSource {
public:
    DeviceSource(DeviceWindow *w, QByteArray id, bool sound, QObject *parent);
    void setAreas(const Areas &a) override;
    void setOptions(const CaptureOptions &o) override;
    bool start(QString *why) override;
    void stop() override;
    QString name() const override { return QStringLiteral("capture card"); }

private:
    QPointer<DeviceWindow> m_w;
    QByteArray m_id;
    bool m_sound;
};
