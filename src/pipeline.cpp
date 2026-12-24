#include "pipeline.h"
#include "capture.h"
#include "ocr.h"
#include "textkey.h"

#include <QDateTime>
#include <QNetworkAccessManager>

static int letters(const QString &s)
{
    int n = 0;
    for (QChar c : s)
        n += c.isLetter();
    return n;
}

// a small grey copy of the picture, to see whether it changed
static QVector<uchar> signature(const QImage &img, int maxW = 192, int maxH = 48)
{
    QVector<uchar> out;
    if (img.isNull())
        return out;
    const QImage s = img.scaled(std::min(maxW, img.width()), std::min(maxH, img.height()), Qt::IgnoreAspectRatio, Qt::FastTransformation)
                         .convertToFormat(QImage::Format_Grayscale8);
    out.reserve(s.width() * s.height() + 2);
    out.append(uchar(s.width()));
    out.append(uchar(s.height()));
    for (int y = 0; y < s.height(); ++y)
        out.append(QVector<uchar>(s.constScanLine(y), s.constScanLine(y) + s.width()));
    return out;
}

static bool changed(const QVector<uchar> &a, const QVector<uchar> &b)
{
    if (a.size() != b.size())
        return true;
    int n = 0;
    for (qsizetype i = 2; i < a.size(); ++i)
        n += std::abs(int(a[i]) - int(b[i])) > 24;
    return n >= 3;
}

Pipeline::Pipeline(Memory *memory, QNetworkAccessManager *net, QObject *parent) : QObject(parent), m_memory(memory), m_net(net)
{
    m_clock.start();
    m_tick.setInterval(8);
    connect(&m_tick, &QTimer::timeout, this, &Pipeline::tick);
    m_hide.setSingleShot(true);
    connect(&m_hide, &QTimer::timeout, this, [this] {
        m_cur.active = false;
        m_cur.key.clear();
        m_cur.grams.clear();
        m_waitKey.clear();
        emit hideText();
    });
}

Pipeline::~Pipeline() { stop(); }

void Pipeline::setSettings(const Settings &s)
{
    const bool warm = s.fast.model != m_set.fast.model || s.fast.url != m_set.fast.url || s.fast.kind != m_set.fast.kind;
    m_set = s;
    if (warm)
        Translators::warm(m_set.fast, request({}, {}), m_net);
}

void Pipeline::setProfile(const Profile &p)
{
    const bool other = p.slug() != m_profile.slug();
    m_profile = p;
    m_profile.ctx.name = p.name;
    if (other) {
        m_turns.clear();
        m_recent.clear();
        m_memory->setGame(p.slug());
        Translators::warm(m_set.fast, request({}, {}), m_net);
    }
    if (m_source)
        m_source->setAreas({p.dialogue});
}

bool Pipeline::start(FrameSource *source, QString *why)
{
    stop();
    if (m_profile.dialogue.isEmpty()) {
        *why = tr("Pick where the original text is first (Pick areas).");
        return false;
    }
    m_source = source;
    m_source->setAreas({m_profile.dialogue});
    connect(m_source, &FrameSource::grabbed, this, &Pipeline::onGrab);
    connect(m_source, &FrameSource::failed, this, [this](const QString &w) { emit status(w); });
    if (!m_ocr) {
        m_ocr = new Ocr(this);
        connect(m_ocr, &Ocr::done, this, [this](const QString &d, qint64 seq, double ms) {
            const bool stable = m_seqStable.take(seq);
            onText(d, seq, ms, stable);
        });
        connect(m_ocr, &Ocr::failed, this, [this](const QString &w) { emit status(w); });
    }
    if (!m_source->start(why)) {
        disconnect(m_source, nullptr, this, nullptr);
        m_source = nullptr;
        return false;
    }
    m_sig.clear();
    m_dirty = false;
    m_tick.start();
    Translators::warm(m_set.fast, request({}, {}), m_net);
    emit status(tr("Watching (%1)").arg(m_source->name()));
    return true;
}

void Pipeline::stop()
{
    m_tick.stop();
    if (m_source) {
        disconnect(m_source, nullptr, this, nullptr);
        m_source->stop();
        m_source = nullptr;
    }
    cancelJobs();
    dropSpec();
    m_hide.stop();
    if (m_cur.active)
        emit hideText();
    m_cur = {};
}

void Pipeline::startProbe()
{
    m_probing = true;
    m_probeSeen = false;
}

bool Pipeline::endProbe()
{
    m_probing = false;
    m_sig.clear(); // the next picture starts the reading again
    return m_probeSeen;
}

void Pipeline::onGrab(const QImage &dialogue, qint64)
{
    if (m_probing) { // the test colour (magenta) over most of the area: the capture sees our window
        const QImage s = dialogue.scaled(64, 16).convertToFormat(QImage::Format_RGB32);
        int hits = 0;
        for (int y = 0; y < s.height(); ++y)
            for (int x = 0; x < s.width(); ++x) {
                const QRgb c = s.pixel(x, y);
                hits += qRed(c) > 200 && qGreen(c) < 70 && qBlue(c) > 200;
            }
        if (hits > s.width() * s.height() / 3)
            m_probeSeen = true;
        return;
    }
    const QVector<uchar> sig = signature(dialogue);
    m_d = dialogue;
    if (m_sig.isEmpty() || changed(sig, m_sig)) {
        m_sig = sig;
        m_lastChange = m_clock.elapsed();
        m_dirty = true;
    }
}

void Pipeline::tick()
{
    if (!m_dirty || !m_ocr)
        return;
    const qint64 now = m_clock.elapsed();
    if (now - m_lastChange >= m_set.stableMs) {
        ask(true);
        m_dirty = false;
    } else if (now - m_lastAsk >= m_set.maxWaitMs) {
        ask(false); // video moving behind the text: read anyway, the text decides
    }
}

void Pipeline::ask(bool stable)
{
    m_lastAsk = m_clock.elapsed();
    ++m_seq;
    m_seqStable[m_seq] = stable;
    if (m_seqStable.size() > 64)
        m_seqStable.clear();
    m_ocr->request(m_d, m_set.ocrScale, m_seq);
}

static bool alike(const QString &k1, const QSet<quint32> &g1, const QString &k2, const QSet<quint32> &g2)
{
    if (k1 == k2)
        return true;
    if (k1.size() >= 12 && k2.size() >= 12)
        return textkey::similarity(g1, g2) >= 0.9;
    return textkey::editRatio(k1, k2) >= 0.85;
}

// OCR may lose or misread the name; only two different names make it another line ("Mira: Yes." / "Joel: Yes.")
static bool sameSpeaker(const QString &a, const QString &b)
{
    return a.isEmpty() || b.isEmpty() || textkey::editRatio(a.toLower(), b.toLower()) >= 0.6;
}

std::optional<Memory::Hit> Pipeline::recall(const QString &en, const QString &sp, const QString &whole)
{
    const QString &player = m_profile.ctx.player;
    auto hit = m_memory->find(en, sp, player, m_set.fuzzyMin);
    if (!sp.isEmpty() && (!hit || !hit->human))
        if (auto old = m_memory->find(whole, {}, player, 1); old && (!hit || hit->kind == QStringLiteral("near") || old->human)) {
            m_memory->used(whole, {}, player);
            old->th = textkey::dropName(old->th, en);
            return old;
        }
    if (hit)
        m_memory->used(en, sp, player);
    return hit;
}

void Pipeline::remember(const QString &key, const QSet<quint32> &grams, const QString &en, const QString &sp, const QString &th)
{
    for (qsizetype i = 0; i < m_recent.size(); ++i)
        if (m_recent[i].key == key && sameSpeaker(m_recent[i].sp, sp)) {
            m_recent.remove(i);
            break;
        }
    m_recent.append({key, en, sp, th, grams});
    if (m_recent.size() > 8)
        m_recent.removeFirst();
}

void Pipeline::onText(const QString &dialogue, qint64, double ocrMs, bool stable)
{
    QStringList names{m_profile.ctx.player};
    for (const auto &c : m_profile.ctx.characters)
        names << c.name;
    const textkey::Said said = textkey::splitSpeaker(dialogue, names); // "Mira: Hold the gate!"
    const QString &en = said.text, &sp = said.sp;
    emit read(en, sp, ocrMs);
    if (letters(en) < 2) {
        // nothing there: the translation goes once it's been gone a moment (a moving picture: two empty reads)
        if (++m_empty >= (stable ? 1 : 2) && m_cur.active && !m_hide.isActive())
            m_hide.start(m_set.holdMs);
        return;
    }
    m_empty = 0;
    m_hide.stop();
    const textkey::Key k = textkey::key(en, m_profile.ctx.player);
    const QSet<quint32> grams = textkey::trigrams(k.exact);
    if (m_cur.active && sameSpeaker(sp, m_cur.sp) && alike(k.exact, grams, m_cur.key, m_cur.grams)) {
        dropSpec(); // a passing misread being guessed at: not needed
        return;     // the same line (OCR read it a little differently)
    }
    // a line shown a moment ago (OCR flipping between reads, or the line came back): shown again as it was
    for (qsizetype i = m_recent.size() - 1; i >= 0; --i) {
        const Recent &r = m_recent[i];
        if (!sameSpeaker(sp, r.sp) || !alike(k.exact, grams, r.key, r.grams))
            continue;
        settle();
        cancelJobs();
        dropSpec();
        m_cur = {m_cur.id, r.key, r.en, r.sp, r.grams, true};
        m_waitKey.clear();
        emit showText(r.th, r.en, r.sp, true);
        emit say(r.th, r.sp);
        return;
    }
    // from memory: at once, even on a first read (a known line is no misread)
    if (m_set.useMemory)
        if (auto hit = recall(en, sp, textkey::clean(dialogue))) {
            settle();
            cancelJobs();
            dropSpec();
            m_waitKey.clear();
            m_cur = {0, k.exact, en, sp, grams, true};
            present(en, sp, hit->th, QStringLiteral("memory: ") + hit->kind, ocrMs);
            return;
        }
    // a read while the picture moves (video behind the text): only once a second read agrees
    const bool confirmed = !m_waitKey.isEmpty() && alike(k.exact, grams, m_waitKey, textkey::trigrams(m_waitKey));
    if (!stable && !confirmed) {
        m_waitKey = k.exact;
        // translated already, unseen: if the next read agrees it's (nearly) ready — only with Ollama
        // (a paid API would be charged for misreads)
        if (m_set.eager && m_set.fast.kind == QStringLiteral("ollama"))
            speculate(en, sp, k.exact, grams, ocrMs);
        return;
    }
    // not eager: even a still picture needs a second read that agrees (fewer tokens)
    if (!m_set.eager && !confirmed) {
        m_waitKey = k.exact;
        return;
    }
    m_waitKey.clear();
    if (adoptSpec(k.exact, grams))
        return;
    settle();
    m_cur = {0, k.exact, en, sp, grams, true};
    translate(en, sp, ocrMs, false);
}

TranslateRequest Pipeline::request(const QString &en, const QString &sp) const
{
    TranslateRequest r;
    r.ctx = m_profile.ctx;
    r.ctx.name = m_profile.name;
    r.history = m_turns;
    r.src = en;
    r.sp = sp;
    return r;
}

Line *Pipeline::line(qint64 id)
{
    for (qsizetype i = m_lines.size() - 1; i >= 0; --i)
        if (m_lines[i].id == id)
            return &m_lines[i];
    return nullptr;
}

void Pipeline::emitLine(const Line &l) { emit lineChanged(l); }

void Pipeline::cancelJobs()
{
    for (QPointer<TranslateJob> *j : {&m_fastJob, &m_refineJob})
        if (*j) {
            (*j)->cancel();
            (*j)->deleteLater();
            *j = nullptr;
        }
}

void Pipeline::settle()
{
    Line *l = line(m_cur.id);
    if (!l || l->final)
        return;
    if (!l->th.isEmpty()) {
        commit(*l, l->th, l->by, QStringLiteral("translated")); // the fast one's line; the better one won't come now
        return;
    }
    // left before any words came: not kept (it was a passing read)
    const qint64 id = l->id;
    m_lines.erase(std::remove_if(m_lines.begin(), m_lines.end(), [id](const Line &x) { return x.id == id; }), m_lines.end());
}

void Pipeline::present(const QString &en, const QString &sp, const QString &th, const QString &kind, double ocrMs)
{
    Line l;
    l.id = m_nextId++;
    l.src = en;
    l.sp = sp;
    l.th = th;
    l.by = QStringLiteral("memory");
    l.kind = kind;
    l.ocrMs = ocrMs;
    l.firstMs = l.doneMs = 0;
    l.at = QDateTime::currentMSecsSinceEpoch();
    l.final = true;
    m_cur.id = l.id;
    m_lines.append(l);
    if (m_lines.size() > 2000)
        m_lines.remove(0, 500);
    // the conversation keeps going with it
    m_turns.append({en, sp, th});
    if (m_turns.size() > 2 * std::max(1, m_set.historyLines))
        m_turns.remove(0, m_turns.size() - m_set.historyLines);
    remember(m_cur.key, m_cur.grams, en, sp, th);
    emit showText(th, en, sp, true);
    emit say(th, sp);
    emitLine(l);
}

qint64 Pipeline::newLine(const QString &en, const QString &sp, double ocrMs)
{
    Line l;
    l.id = m_nextId++;
    l.src = en;
    l.sp = sp;
    l.ocrMs = ocrMs;
    l.at = QDateTime::currentMSecsSinceEpoch();
    l.kind = QStringLiteral("translating");
    m_lines.append(l); // shown in the history once it's done
    if (m_lines.size() > 2000)
        m_lines.remove(0, 500);
    return l.id;
}

void Pipeline::translate(const QString &en, const QString &sp, double ocrMs, bool refineOnly)
{
    cancelJobs();
    const qint64 id = newLine(en, sp, ocrMs);
    m_cur.id = id;
    const TranslateRequest req = request(en, sp);
    const bool haveRefine = m_set.refine.valid();
    const TranslatorConfig &cfg = refineOnly && haveRefine ? m_set.refine : m_set.fast;
    if (!cfg.valid()) {
        emit status(tr("No translator set up (Translators tab)."));
        return;
    }
    m_fastJob = startFast(id, cfg, req, refineOnly);
    if (haveRefine && !refineOnly)
        m_refineJob = startRefine(id, req);
}

TranslateJob *Pipeline::startFast(qint64 id, const TranslatorConfig &cfg, const TranslateRequest &req, bool refineOnly)
{
    auto *fast = Translators::start(cfg, req, m_net, this);
    const QString by = cfg.label();
    connect(fast, &TranslateJob::partial, this, [this, id](const QString &t) {
        Line *l = line(id);
        if (!l)
            return;
        l->partial = t;
        if (!l->spec && id == m_cur.id && m_cur.active)
            emit showText(t, m_cur.en, m_cur.sp, false);
    });
    connect(fast, &TranslateJob::done, this, [this, id, fast, by, refineOnly](const QString &t, const QString &err) {
        fast->deleteLater();
        Line *l = line(id);
        if (!l || l->final)
            return; // the better one came first
        l->firstMs = fast->firstMs();
        l->doneMs = double(QDateTime::currentMSecsSinceEpoch() - l->at);
        if (l->spec) { // still a guess: kept for when (if) the next read agrees
            l->fastDone = true;
            l->fastText = t;
            l->fastErr = err;
            l->by = by;
            return;
        }
        fastFinished(*l, t, err, by, refineOnly);
    });
    return fast;
}

void Pipeline::fastFinished(Line &l, const QString &t, const QString &err, const QString &by, bool refineOnly)
{
    const qint64 id = l.id;
    if (!err.isEmpty() || t.isEmpty()) {
        emit status(by + QStringLiteral(": ") + (err.isEmpty() ? tr("gave nothing") : err));
        if (!m_refineJob) {
            l.kind = QStringLiteral("error");
            emitLine(l);
        }
        return;
    }
    const bool refining = m_set.refine.valid() && !refineOnly && m_refineJob;
    if (id == m_cur.id && m_cur.active) {
        emit showText(t, m_cur.en, m_cur.sp, !refining);
        if (!refining)
            emit say(t, m_cur.sp);
    }
    if (refining) { // shown now; the better one replaces it (and is the one kept)
        l.th = t;
        l.by = by;
        l.kind = QStringLiteral("translated");
        emitLine(l);
        return;
    }
    commit(l, t, by, refineOnly ? QStringLiteral("refined") : QStringLiteral("translated"));
}

TranslateJob *Pipeline::startRefine(qint64 id, const TranslateRequest &req)
{
    auto *ref = Translators::start(m_set.refine, req, m_net, this);
    const QString refBy = m_set.refine.label();
    connect(ref, &TranslateJob::done, this, [this, id, ref, refBy](const QString &t, const QString &err) {
        Line *l = line(id);
        ref->deleteLater();
        if (!l || l->kind == QStringLiteral("edited"))
            return;
        if (!err.isEmpty() || t.isEmpty()) {
            emit status(refBy + QStringLiteral(": ") + (err.isEmpty() ? tr("gave nothing") : err));
            if (!l->th.isEmpty()) { // the fast one's words stay
                if (id == m_cur.id && m_cur.active)
                    emit say(l->th, m_cur.sp);
                commit(*l, l->th, l->by, QStringLiteral("translated"));
            }
            return;
        }
        if (id == m_cur.id && m_cur.active) {
            emit showText(t, m_cur.en, m_cur.sp, true);
            emit say(t, m_cur.sp);
        }
        commit(*l, t, refBy, QStringLiteral("refined"));
    });
    return ref;
}

void Pipeline::speculate(const QString &en, const QString &sp, const QString &key, const QSet<quint32> &grams, double ocrMs)
{
    if (m_spec.id && m_spec.key == key)
        return; // already on it
    dropSpec();
    if (!m_set.fast.valid())
        return;
    const qint64 id = newLine(en, sp, ocrMs);
    line(id)->spec = true;
    m_spec = {id, key, grams};
    m_specJob = startFast(id, m_set.fast, request(en, sp), false);
}

void Pipeline::dropSpec()
{
    if (m_specJob) {
        m_specJob->cancel();
        m_specJob->deleteLater();
        m_specJob = nullptr;
    }
    if (m_spec.id) {
        const qint64 id = m_spec.id;
        m_lines.erase(std::remove_if(m_lines.begin(), m_lines.end(), [id](const Line &x) { return x.id == id; }), m_lines.end());
    }
    m_spec = {};
}

bool Pipeline::adoptSpec(const QString &key, const QSet<quint32> &grams)
{
    if (!m_spec.id)
        return false;
    if (!alike(key, grams, m_spec.key, m_spec.grams)) {
        dropSpec();
        return false;
    }
    settle();
    cancelJobs();
    Line *l = line(m_spec.id);
    if (!l) {
        m_spec = {};
        return false;
    }
    l->spec = false;
    const qint64 id = l->id;
    m_cur = {id, m_spec.key, l->src, l->sp, m_spec.grams, true};
    m_fastJob = m_specJob;
    m_specJob = nullptr;
    const TranslateRequest req = request(l->src, l->sp);
    m_spec = {};
    if (m_set.refine.valid())
        m_refineJob = startRefine(id, req);
    l = line(id);
    if (l->fastDone)
        fastFinished(*l, l->fastText, l->fastErr, l->by, false); // it was done before the second read: shown at once
    else if (!l->partial.isEmpty())
        emit showText(l->partial, l->src, l->sp, false);
    return true;
}

void Pipeline::commit(Line &l, const QString &th, const QString &by, const QString &kind)
{
    l.th = th;
    l.by = by;
    l.kind = kind;
    l.final = true;
    if (l.doneMs < 0)
        l.doneMs = double(QDateTime::currentMSecsSinceEpoch() - l.at);
    m_memory->add(l.src, l.sp, th, by, false, m_profile.ctx.player);
    // the conversation: added to (so the AI can keep what it read), trimmed only now and then
    bool replaced = false;
    if (!m_turns.isEmpty() && m_turns.last().src == l.src && m_turns.last().sp == l.sp) {
        m_turns.last().th = th;
        replaced = true;
    }
    if (!replaced)
        m_turns.append({l.src, l.sp, th});
    if (m_turns.size() > 2 * std::max(1, m_set.historyLines))
        m_turns.remove(0, m_turns.size() - m_set.historyLines);
    const textkey::Key k = textkey::key(l.src, m_profile.ctx.player);
    remember(k.exact, textkey::trigrams(k.exact), l.src, l.sp, th);
    emitLine(l);
}

void Pipeline::retranslate()
{
    if (!m_cur.active || m_cur.en.isEmpty())
        return;
    translate(m_cur.en, m_cur.sp, 0, true);
}

void Pipeline::edit(qint64 lineId, const QString &th)
{
    Line *l = line(lineId);
    if (!l || th.trimmed().isEmpty())
        return;
    l->th = th.trimmed();
    l->by = QStringLiteral("person");
    l->kind = QStringLiteral("edited");
    l->final = true;
    m_memory->add(l->src, l->sp, l->th, QStringLiteral("person"), true, m_profile.ctx.player);
    for (auto &t : m_turns)
        if (t.src == l->src && t.sp == l->sp)
            t.th = l->th;
    for (auto &r : m_recent)
        if (r.en == l->src && r.sp == l->sp)
            r.th = l->th;
    if (lineId == m_cur.id && m_cur.active)
        emit showText(l->th, m_cur.en, m_cur.sp, true);
    emitLine(*l);
}
