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

class FrameSource : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    virtual void setAreas(const Areas &a) = 0;
    virtual bool start(QString *why) = 0;
    virtual void stop() = 0;
    virtual QString name() const = 0;
signals:
    // the areas as they are now (sent when something on screen changed)
    void grabbed(const QImage &dialogue, const QImage &speaker, qint64 ms);
    void failed(const QString &why);
};

// a screen by its QScreen name (Windows: "\\.\DISPLAY1")
FrameSource *makeScreenSource(const QString &screenName, QObject *parent);
