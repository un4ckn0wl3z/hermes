#include "overlay.h"

#include <QDateTime>

#include <QFontMetrics>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTextLayout>

#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif
#endif

SubtitleLook SubtitleLook::from(const Settings &s)
{
    SubtitleLook l;
    l.font = s.font;
    l.px = s.fontPx;
    l.color = s.color;
    l.outline = s.outline;
    l.bgOpacity = s.bgOpacity;
    l.showEnglish = s.showEnglish;
    return l;
}

namespace {

QFont fontOf(const SubtitleLook &look, double scale, bool bold)
{
    QFont f(look.font);
    f.setPixelSize(std::max(8, int(look.px * scale)));
    f.setBold(bold);
    f.setStyleStrategy(QFont::PreferAntialias);
    return f;
}

struct Block {
    QString text;
    QFont font;
    QColor color;
    qsizetype head = 0; // the first letters (the speaker's name) in a font and colour of their own
    QFont headFont;
    QColor headColor;
};

QList<Block> blocks(const SubtitleLook &look, const QString &th, const QString &en, const QString &sp, bool final)
{
    QList<Block> b;
    QColor c = look.color;
    if (!final)
        c.setAlphaF(0.85);
    // the name on the same line as what's said: "Mira: ยันประตูไว้!"
    const QString name = sp.isEmpty() ? QString() : sp + QStringLiteral(": ");
    b.append({name + (th.isEmpty() ? QStringLiteral("…") : th), fontOf(look, 1.0, false), c, name.size(), fontOf(look, 1.0, true),
              QColor(0xF2, 0xC1, 0x4E)});
    if (look.showEnglish && !en.isEmpty())
        b.append({en, fontOf(look, 0.6, false), QColor(220, 220, 220)});
    return b;
}

// the lines of one block at this width
QList<QTextLine> layoutBlock(QTextLayout &tl, const Block &b, int width)
{
    QTextOption o(Qt::AlignHCenter);
    o.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    tl.setTextOption(o);
    if (b.head > 0) {
        QTextLayout::FormatRange f;
        f.start = 0;
        f.length = int(b.head);
        f.format.setFont(b.headFont);
        tl.setFormats({f});
    }
    QList<QTextLine> lines;
    tl.beginLayout();
    qreal y = 0;
    while (true) {
        QTextLine l = tl.createLine();
        if (!l.isValid())
            break;
        l.setLineWidth(width);
        l.setPosition(QPointF(0, y));
        y += l.height();
        lines.append(l);
    }
    tl.endLayout();
    return lines;
}

constexpr int kPad = 12, kGap = 4;

} // namespace

int SubtitlePainter::height(const SubtitleLook &look, int width, const QString &th, const QString &en, const QString &sp)
{
    int h = kPad * 2;
    const auto bs = blocks(look, th, en, sp, true);
    for (int i = 0; i < bs.size(); ++i) {
        QTextLayout tl(bs[i].text, bs[i].font);
        for (const QTextLine &l : layoutBlock(tl, bs[i], width - kPad * 2))
            h += int(l.height());
        if (i)
            h += kGap;
    }
    return h;
}

void SubtitlePainter::paint(QPainter &p, const QRect &r, const SubtitleLook &look, const QString &th, const QString &en, const QString &sp, bool final)
{
    p.setRenderHint(QPainter::Antialiasing);
    const auto bs = blocks(look, th, en, sp, final);
    // everything as outlined paths, so it reads on any picture
    QList<std::pair<QPainterPath, QColor>> paths;
    qreal y = 0, widest = 0;
    for (int i = 0; i < bs.size(); ++i) {
        if (i)
            y += kGap;
        QTextLayout tl(bs[i].text, bs[i].font);
        QPainterPath path, headPath;
        for (const QTextLine &l : layoutBlock(tl, bs[i], r.width() - kPad * 2)) {
            const qsizetype inHead = std::clamp<qsizetype>(bs[i].head - l.textStart(), 0, l.textLength());
            QString head = bs[i].text.mid(l.textStart(), inHead);
            QString part = bs[i].text.mid(l.textStart() + inHead, l.textLength() - inHead).trimmed();
            if (part.isEmpty())
                head = head.trimmed(); // else its last space stays, between the name and the words
            const qreal hw = head.isEmpty() ? 0 : QFontMetricsF(bs[i].headFont).horizontalAdvance(head);
            const qreal w = hw + QFontMetricsF(bs[i].font).horizontalAdvance(part);
            widest = std::max(widest, w);
            const QPointF at((r.width() - w) / 2, y + l.ascent());
            if (!head.isEmpty())
                headPath.addText(at, bs[i].headFont, head);
            path.addText(at + QPointF(hw, 0), bs[i].font, part);
            y += l.height();
        }
        if (!headPath.isEmpty())
            paths.append({headPath, bs[i].headColor});
        paths.append({path, bs[i].color});
    }
    const qreal totalH = y;
    const QPointF origin(r.left(), r.top() + (r.height() - totalH) / 2);
    if (look.bgOpacity > 0) {
        const qreal bw = std::min<qreal>(r.width(), widest + kPad * 3);
        QColor bg(0, 0, 0, look.bgOpacity * 255 / 100);
        p.setPen(Qt::NoPen);
        p.setBrush(bg);
        p.drawRoundedRect(QRectF(r.left() + (r.width() - bw) / 2, origin.y() - kPad / 2, bw, totalH + kPad), 10, 10);
    }
    p.translate(origin);
    const qreal ow = std::max(2.0, look.px / 9.0);
    for (const auto &[path, color] : paths) {
        p.strokePath(path, QPen(look.outline, ow, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.fillPath(path, color);
    }
    p.translate(-origin);
}

Overlay::Overlay(QWidget *parent) : QWidget(parent)
{
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus |
                   Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_TranslucentBackground);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setWindowTitle(QStringLiteral("Hermes overlay"));
    // games put themselves on top now and then: back on top — by default only when something is really over it,
    // since every move in the window order makes Windows put the screen together again (a hitch in games and video)
    m_topmost.setInterval(1000);
    connect(&m_topmost, &QTimer::timeout, this, [this] {
#ifdef _WIN32
        if (!isVisible() || m_topMode == QStringLiteral("off"))
            return;
        if (m_topMode == QStringLiteral("always") || coveredByAnother())
            SetWindowPos(HWND(winId()), HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
#endif
    });
    m_redraw.setSingleShot(true);
    connect(&m_redraw, &QTimer::timeout, this, [this] {
        m_lastDraw = QDateTime::currentMSecsSinceEpoch();
        update();
    });
}

bool Overlay::coveredByAnother() const
{
#ifdef _WIN32
    HWND me = HWND(const_cast<Overlay *>(this)->winId());
    RECT mine{};
    GetWindowRect(me, &mine);
    for (HWND h = GetWindow(me, GW_HWNDPREV); h; h = GetWindow(h, GW_HWNDPREV)) { // the windows above this one
        if (!IsWindowVisible(h) || IsIconic(h))
            continue;
        BOOL cloaked = FALSE;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof cloaked);
        if (cloaked)
            continue;
        RECT r{}, both{};
        if (GetWindowRect(h, &r) && IntersectRect(&both, &r, &mine))
            return true;
    }
#endif
    return false;
}

void Overlay::setTopmostMode(const QString &mode) { m_topMode = mode.isEmpty() ? QStringLiteral("covered") : mode; }

void Overlay::setMaxRedraws(int perSecond) { m_redrawGap = perSecond > 0 ? 1000 / perSecond : 0; }

void Overlay::makeNative()
{
#ifdef _WIN32
    HWND h = HWND(winId());
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    SetWindowLongPtrW(h, GWL_EXSTYLE, ex | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST);
    // not in screen captures: Hermes mustn't read its own Thai (nor recordings show it twice)
    if (!SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE))
        qWarning("overlay: can't hide from capture (Windows 10 2004 or newer needed); keep it off the original's area");
#endif
}

void Overlay::showEvent(QShowEvent *e)
{
    QWidget::showEvent(e);
    makeNative();
    m_topmost.start();
}

void Overlay::setLook(const SubtitleLook &look, const QString &place)
{
    m_look = look;
    m_place = place;
    this->place();
    update();
}

void Overlay::setArea(QScreen *screen, const QRect &area, const QRect &output)
{
    m_screen = screen;
    m_area = area;
    m_output = output;
    place();
}

void Overlay::setSeenByCapture(bool seen)
{
    m_seen = seen;
    place();
}

void Overlay::probe(bool on)
{
    m_probe = on;
    if (on && m_screen && !m_area.isEmpty()) {
        const double dpr = m_screen->devicePixelRatio();
        const QRect sg = m_screen->geometry();
        setGeometry(sg.x() + int(m_area.x() / dpr), sg.y() + int(m_area.y() / dpr), int(m_area.width() / dpr), int(m_area.height() / dpr));
        show();
        update();
    } else if (!on) {
        if (m_has && m_userOn)
            place();
        else
            hide();
    }
}

void Overlay::setEnabledByUser(bool on)
{
    m_userOn = on;
    if (!on)
        hide();
    else if (m_has)
        show();
}

void Overlay::place()
{
    if (!m_screen || m_area.isEmpty() || m_probe)
        return;
    const double dpr = m_screen->devicePixelRatio();
    const QRect sg = m_screen->geometry();
    auto logical = [&](const QRect &r) {
        return QRect(sg.x() + int(r.x() / dpr), sg.y() + int(r.y() / dpr), int(r.width() / dpr), int(r.height() / dpr));
    };
    const QRect a = logical(m_area);
    QString mode = m_place;
    if (mode == QStringLiteral("custom") && m_output.isEmpty())
        mode = QStringLiteral("below");
    const QRect out = mode == QStringLiteral("custom") ? logical(m_output) : QRect();
    const int w = mode == QStringLiteral("custom") ? std::max(200, out.width())
                                                  : std::min(sg.width(), std::max(a.width(), std::min(sg.width() * 2 / 3, 900)));
    // the box: at least two lines tall, and it only grows while a line is up (no jumping as words come)
    const int two = SubtitlePainter::height(m_look, w, QStringLiteral("ก\u2028ก"), {}, m_sp);
    const int need = SubtitlePainter::height(m_look, w, m_th.isEmpty() ? QStringLiteral("ก") : m_th, m_en, m_sp);
    m_minH = std::max({m_minH, need, two});
    int h = m_minH;
    if (mode == QStringLiteral("cover"))
        h = std::max(h, a.height());
    if (mode == QStringLiteral("custom"))
        h = std::max(h, out.height());
    // where: below / above flip when there's no room (never over the area being read, unless asked to cover it)
    int x = a.center().x() - w / 2, y;
    if (mode == QStringLiteral("custom")) {
        x = out.x();
        y = out.y();
    } else if (mode == QStringLiteral("cover")) {
        y = a.center().y() - h / 2;
    } else {
        const bool roomBelow = a.bottom() + 6 + h <= sg.bottom(), roomAbove = a.top() - 6 - h >= sg.top();
        const bool above = mode == QStringLiteral("above") ? (roomAbove || !roomBelow) : (!roomBelow && roomAbove);
        y = above ? a.top() - h - 6 : a.bottom() + 6;
    }
    x = std::clamp(x, sg.left(), std::max(sg.left(), sg.right() - w));
    y = std::clamp(y, sg.top(), std::max(sg.top(), sg.bottom() - h));
    QRect g(x, y, w, h);
    // the capture sees this window: if it would cover the text being read, it moves off it
    if (m_seen && g.intersects(a)) {
        const int above = a.top() - h - 6, below = a.bottom() + 6;
        if (above >= sg.top())
            g.moveTop(above);
        else if (below + h <= sg.bottom())
            g.moveTop(below);
        else // no room either side: the side with more of it, narrowed into the space left
            g = a.top() - sg.top() > sg.bottom() - a.bottom() ? QRect(x, sg.top(), w, a.top() - sg.top() - 2)
                                                              : QRect(x, a.bottom() + 2, w, sg.bottom() - a.bottom() - 2);
    }
    if (g != geometry())
        setGeometry(g);
}

void Overlay::showText(const QString &th, const QString &en, const QString &sp, bool final)
{
    m_th = th;
    m_en = en;
    m_sp = sp;
    m_final = final;
    m_has = true;
    place();
    if (m_userOn && !isVisible())
        show();
    // words streaming in: redraws no more often than set (each one sends the whole box to Windows); the last one at once
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (final || m_redrawGap <= 0 || now - m_lastDraw >= m_redrawGap) {
        m_redraw.stop();
        m_lastDraw = now;
        update();
    } else if (!m_redraw.isActive()) {
        m_redraw.start(int(m_redrawGap - (now - m_lastDraw)));
    }
}

void Overlay::hideText()
{
    m_has = false;
    m_minH = 0;
    m_redraw.stop();
    if (!m_probe)
        hide();
}

void Overlay::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    if (m_probe) {
        p.fillRect(rect(), QColor(255, 0, 255));
        return;
    }
    SubtitleLook look = m_look;
    if (m_place == QStringLiteral("cover") && !m_seen) { // the original hidden under it
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, std::max(look.bgOpacity, 92) * 255 / 100));
        p.drawRoundedRect(QRectF(rect()), 10, 10);
        look.bgOpacity = 0;
    }
    SubtitlePainter::paint(p, rect(), look, m_th, m_en, m_sp, m_final);
}
