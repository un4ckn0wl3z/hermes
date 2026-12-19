#pragma once
// Picking areas on a screen: the screen frozen, drag a box around where the original text shows
// (then, optionally, where the speaker's name shows).

#include <QImage>
#include <QRect>
#include <QWidget>

class QScreen;

class AreaPicker : public QWidget {
    Q_OBJECT
public:
    // current: the areas now (the screen's pixels), drawn to start from
    AreaPicker(QScreen *screen, const QRect &dialogue, const QRect &speaker, const QRect &output, int firstStep = 0);
signals:
    void picked(const QRect &dialogue, const QRect &speaker, const QRect &output); // the screen's pixels; speaker/output may be empty
    void cancelled();

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void keyPressEvent(QKeyEvent *) override;

private:
    QRect toPixels(const QRect &logical) const;
    QRect toLogical(const QRect &pixels) const;
    QRect &cur();
    QScreen *m_screen;
    QImage m_shot;
    QRect m_dialogue, m_speaker, m_output; // logical, in this window
    int m_step = 0;                        // 0: dialogue, 1: speaker, 2: where the translation goes
    QPoint m_from;
    bool m_drag = false;
};
