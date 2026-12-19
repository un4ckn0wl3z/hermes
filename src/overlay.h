#pragma once
// The translation on screen: a see-through window above everything (the mouse goes through it,
// and screen capture — Hermes' own included — doesn't see it), placed by the original's area.

#include "config.h"

#include <QPointer>
#include <QTimer>
#include <QWidget>

class QScreen;

// what's drawn (also in the capture-card window)
struct SubtitleLook {
    QString font;
    int px = 30;
    QColor color = Qt::white, outline = Qt::black;
    int bgOpacity = 55;
    bool showEnglish = false;
    static SubtitleLook from(const Settings &s);
};

class SubtitlePainter {
public:
    // the height the text needs at this width
    static int height(const SubtitleLook &look, int width, const QString &th, const QString &en, const QString &sp);
    static void paint(QPainter &p, const QRect &r, const SubtitleLook &look, const QString &th, const QString &en, const QString &sp, bool final);
};

class Overlay : public QWidget {
    Q_OBJECT
public:
    explicit Overlay(QWidget *parent = nullptr);
    void setLook(const SubtitleLook &look, const QString &place);
    // the original's area and (place "custom") where the translation goes: a screen's pixels from its top-left
    void setArea(QScreen *screen, const QRect &area, const QRect &output = {});
    // the capture sees this window (Windows didn't hide it): never over the area that's read
    void setSeenByCapture(bool seen);
    // a test colour over the area, to find out whether the capture sees this window
    void probe(bool on);
    // "covered": back on top only when another window is over it (default) · "always": every second (the old way) · "off"
    void setTopmostMode(const QString &mode);
    // at most this many redraws a second while words stream in (0: every word)
    void setMaxRedraws(int perSecond);
    void setEnabledByUser(bool on); // the hotkey: shown or not
    bool enabledByUser() const { return m_userOn; }

public slots:
    void showText(const QString &th, const QString &en, const QString &sp, bool final);
    void hideText();

protected:
    void paintEvent(QPaintEvent *) override;
    void showEvent(QShowEvent *) override;

private:
    void place();
    void makeNative();
    SubtitleLook m_look;
    QString m_place = QStringLiteral("below");
    QPointer<QScreen> m_screen;
    QRect m_area, m_output;
    bool m_seen = false, m_probe = false;
    int m_minH = 0; // grows while a line is up, so the box doesn't jump as words come
    QString m_th, m_en, m_sp;
    bool m_final = true, m_userOn = true, m_has = false;
    QTimer m_topmost, m_redraw;
    QString m_topMode = QStringLiteral("covered");
    int m_redrawGap = 50;
    qint64 m_lastDraw = 0;
    bool coveredByAnother() const;
};
