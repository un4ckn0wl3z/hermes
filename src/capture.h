#pragma once
// Where pictures come from: a screen (DXGI desktop duplication on Windows — only when the screen
// changes, only the chosen areas copied off the card) or a capture card (a console), shown in
// Hermes' own window.

#include <QImage>
#include <QObject>
#include <QRect>
#include <QString>

struct Areas {
    QRect dialogue, speaker; // in the source's pixels (a screen: from its top-left)
};

// how hard the capture works (settings → การแสดงผล → ลดการกระตุก)
struct CaptureOptions {
    int fps = 30;             // at most this many pictures a second (0: every frame the screen shows — the old way)
    bool lowPriority = true;  // the capture thread at normal priority, not above the game's
    bool releaseFirst = true; // give the screen's frame back before reading the copy (never holds the desktop while waiting on the card)
};

class FrameSource : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void setOptions(const CaptureOptions &o) { m_opt = o; }
    virtual void setAreas(const Areas &a) = 0;
    virtual bool start(QString *why) = 0;
    virtual void stop() = 0;
    virtual QString name() const = 0;
signals:
    // the areas as they are now (sent when something on screen changed)
    void grabbed(const QImage &dialogue, const QImage &speaker, qint64 ms);
    void failed(const QString &why);

protected:
    CaptureOptions m_opt;
};

// a screen by its QScreen name (Windows: "\\.\DISPLAY1")
FrameSource *makeScreenSource(const QString &screenName, QObject *parent);
