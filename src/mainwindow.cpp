#include "mainwindow.h"
#include "capture.h"
#include "devicewindow.h"
#include "gameinfo.h"
#include "hotkeys.h"
#include "memory.h"
#include "overlay.h"
#include "picker.h"
#include "textkey.h"

#include <QApplication>
#include <QAudioOutput>
#include <QCameraDevice>
#include <QCheckBox>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QDateTime>
#include <QUrl>
#include <QNetworkRequest>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMediaDevices>
#include <QMediaPlayer>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>

enum HotkeyId { kToggle = 1, kAgain, kPick, kStartStop };

static QLabel *note(const QString &t)
{
    auto *l = new QLabel(t);
    l->setWordWrap(true);
    l->setStyleSheet(QStringLiteral("color:#9aa3ad"));
    return l;
}

static QString cell(QTableWidget *t, int r, int c) { return t->item(r, c) ? t->item(r, c)->text().trimmed() : QString(); }

static QString charVoice(QTableWidget *t, int r)
{
    const auto *c = qobject_cast<QComboBox *>(t->cellWidget(r, 2));
    return c ? c->currentData().toString() : QString();
}

MainWindow::MainWindow(Memory *memory, QWidget *parent) : QMainWindow(parent), m_memory(memory)
{
    setWindowTitle(QStringLiteral("Hermes — แปลซับบนจอแบบเรียลไทม์"));
    m_net = new QNetworkAccessManager(this);
    m_pipe = new Pipeline(memory, m_net, this);
    m_overlay = new Overlay;
    m_keys = new Hotkeys(this);
    m_set.load();
    m_igdb = new Igdb(m_net, this);
    m_voice = new Voice(m_net, this);
    m_voiceSetup = new VoiceSetup(m_net, this);
    m_voices = voices::load();
    m_voice->setVoices(m_voices);

    m_tabs = new QTabWidget;
    m_tabs->addTab(buildPlay(), QStringLiteral("เล่น"));
    m_tabs->addTab(buildGame(), QStringLiteral("เกม"));
    m_tabs->addTab(buildTranslators(), QStringLiteral("ตัวแปล"));
    m_tabs->addTab(buildVoice(), QStringLiteral("เสียง"));
    m_tabs->addTab(buildLook(), QStringLiteral("การแสดงผล"));
    m_tabs->addTab(buildHistory(), QStringLiteral("ประวัติ"));
    setCentralWidget(m_tabs);
    resize(980, 720);

    connect(m_pipe, &Pipeline::showText, m_overlay, &Overlay::showText);
    connect(m_pipe, &Pipeline::hideText, m_overlay, &Overlay::hideText);
    connect(m_pipe, &Pipeline::showText, this, [this](const QString &th, const QString &, const QString &sp, bool final) {
        m_th->setText(th.isEmpty() ? QStringLiteral("…") : th);
        m_th->setStyleSheet(final ? QStringLiteral("font-size:20px;color:#ffffff") : QStringLiteral("font-size:20px;color:#c8c8c8"));
        if (m_device)
            m_device->showText(th, {}, sp, final);
    });
    connect(m_pipe, &Pipeline::hideText, this, [this] {
        if (m_device)
            m_device->hideText();
    });
    connect(m_pipe, &Pipeline::say, m_voice, &Voice::say);
    connect(m_pipe, &Pipeline::read, this, [this](const QString &en, const QString &sp, double ms) {
        m_readEn->setText(en.isEmpty() ? QStringLiteral("—") : en);
        m_readSp->setText(sp.isEmpty() ? QStringLiteral("—") : sp);
        m_timing->setText(QStringLiteral("อ่าน %1 ms").arg(ms, 0, 'f', 0));
    });
    connect(m_pipe, &Pipeline::status, this, [this](const QString &s) { m_status->setText(s); });
    connect(m_pipe, &Pipeline::lineChanged, this, [this](const Line &l) {
        addHistoryRow(l);
        if (l.final) {
            QString t = QStringLiteral("อ่าน %1 ms").arg(l.ocrMs, 0, 'f', 0);
            if (l.kind.startsWith(QStringLiteral("memory")))
                t += QStringLiteral(" · จากคลัง (%1) ไม่ใช้ token").arg(l.kind.mid(8));
            else if (l.doneMs >= 0)
                t += QStringLiteral(" · คำแรก %1 ms · เสร็จ %2 ms · %3").arg(l.firstMs, 0, 'f', 0).arg(l.doneMs, 0, 'f', 0).arg(l.by);
            m_timing->setText(t);
            updateMemoryInfo();
        }
    });
    connect(m_keys, &Hotkeys::pressed, this, [this](int id) {
        switch (id) {
        case kToggle:
            m_overlayOn->setChecked(!m_overlayOn->isChecked());
            break;
        case kAgain:
            m_pipe->retranslate();
            break;
        case kPick:
            pickAreas(0);
            break;
        case kStartStop:
            startStop();
            break;
        }
    });
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(600);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] {
        uiToProfile();
        store::saveProfile(m_profile);
        m_pipe->setProfile(m_profile);
        m_voice->setProfile(m_profile);
    });
    m_fgTimer.setInterval(1500);
    connect(&m_fgTimer, &QTimer::timeout, this, &MainWindow::checkForeground);
    m_fgTimer.start();

    settingsToUi();
    applySettings();
    fillSources();
    loadProfiles(m_set.lastProfile);
    registerHotkeys();
    QTimer::singleShot(4000, this, &MainWindow::checkForUpdate); // after start-up, never in its way
}

MainWindow::~MainWindow()
{
    m_pipe->stop();
    delete m_voiceSetup;
    delete m_voice; // and its server: the card's memory is free again
    delete m_source;
    delete m_overlay;
    delete m_device;
}

void MainWindow::closeEvent(QCloseEvent *e)
{
    uiToSettings();
    m_set.save();
    uiToProfile();
    store::saveProfile(m_profile);
    m_pipe->stop();
    if (m_device)
        m_device->close();
    m_overlay->hide();
    e->accept();
    QApplication::quit();
}

// ------------------------------------------------------------------ play

QWidget *MainWindow::buildPlay()
{
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    auto *top = new QFormLayout;
    auto *prow = new QHBoxLayout;
    m_profiles = new QComboBox;
    m_profiles->setMinimumWidth(260);
    auto *add = new QPushButton(QStringLiteral("เกมใหม่"));
    auto *ren = new QPushButton(QStringLiteral("เปลี่ยนชื่อ"));
    auto *del = new QPushButton(QStringLiteral("ลบ"));
    prow->addWidget(m_profiles, 1);
    prow->addWidget(add);
    prow->addWidget(ren);
    prow->addWidget(del);
    top->addRow(QStringLiteral("เกม"), prow);
    auto *srow = new QHBoxLayout;
    m_sources = new QComboBox;
    m_sound = new QCheckBox(QStringLiteral("เล่นเสียงจากการ์ด"));
    m_sound->setChecked(true);
    auto *refresh = new QPushButton(QStringLiteral("หาใหม่"));
    srow->addWidget(m_sources, 1);
    srow->addWidget(m_sound);
    srow->addWidget(refresh);
    top->addRow(QStringLiteral("ภาพจาก"), srow);
    v->addLayout(top);

    auto *brow = new QHBoxLayout;
    m_pick = new QPushButton(QStringLiteral("เลือกพื้นที่ซับ  (Ctrl+Alt+A)"));
    auto *pickOut = new QPushButton(QStringLiteral("เลือกที่วางคำแปล"));
    pickOut->setMinimumHeight(40);
    m_start = new QPushButton(QStringLiteral("เริ่มแปล  (Ctrl+Alt+S)"));
    m_start->setMinimumHeight(40);
    m_pick->setMinimumHeight(40);
    QFont bf = m_start->font();
    bf.setPointSizeF(bf.pointSizeF() * 1.2);
    bf.setBold(true);
    m_start->setFont(bf);
    m_overlayOn = new QCheckBox(QStringLiteral("แสดงคำแปล  (Ctrl+Alt+T)"));
    m_overlayOn->setChecked(true);
    brow->addWidget(m_pick);
    brow->addWidget(pickOut);
    brow->addWidget(m_start, 1);
    brow->addWidget(m_overlayOn);
    v->addLayout(brow);
    m_areasInfo = note({});
    v->addWidget(m_areasInfo);

    auto *live = new QGroupBox(QStringLiteral("ตอนนี้"));
    auto *lf = new QFormLayout(live);
    m_readSp = new QLabel(QStringLiteral("—"));
    m_readEn = new QLabel(QStringLiteral("—"));
    m_readEn->setWordWrap(true);
    m_th = new QLabel(QStringLiteral("—"));
    m_th->setWordWrap(true);
    m_th->setStyleSheet(QStringLiteral("font-size:20px"));
    m_timing = new QLabel(QStringLiteral("—"));
    m_timing->setStyleSheet(QStringLiteral("color:#9aa3ad"));
    lf->addRow(QStringLiteral("คนพูด"), m_readSp);
    lf->addRow(QStringLiteral("อ่านได้"), m_readEn);
    lf->addRow(QStringLiteral("แปล"), m_th);
    lf->addRow(QStringLiteral("เวลา"), m_timing);
    v->addWidget(live);
    m_update = new QLabel;
    m_update->setWordWrap(true);
    m_update->setStyleSheet(QStringLiteral("background:#203a2a;border:1px solid #3c7a52;border-radius:4px;padding:6px"));
    m_update->hide();
    connect(m_update, &QLabel::linkActivated, this, [this](const QString &link) {
        if (link.startsWith(QStringLiteral("skip:"))) {
            m_set.skipVersion = link.mid(5);
            m_set.save();
        } else {
            QDesktopServices::openUrl(QUrl(link));
        }
        m_update->hide();
    });
    v->addWidget(m_update);
    m_status = new QLabel;
    m_status->setWordWrap(true);
    v->addWidget(m_status);
    v->addWidget(note(QStringLiteral("ปุ่มลัด (ใช้ได้ระหว่างเล่น): Ctrl+Alt+S เริ่ม/หยุด · Ctrl+Alt+T แสดง/ซ่อนคำแปล · Ctrl+Alt+R แปลบรรทัดนี้ใหม่ด้วยตัวแปลที่ดีกว่า · "
                              "Ctrl+Alt+A เลือกพื้นที่\n"
                              "เกมบน PC: ตั้งเกมเป็น borderless / windowed จะดีที่สุด (exclusive fullscreen อาจมองไม่เห็นคำแปล). "
                              "เครื่องเกม: เลือกการ์ดจับภาพใน \"ภาพจาก\" แล้วเล่นในหน้าต่างของ Hermes (ดับเบิลคลิก = เต็มจอ)")));
    v->addStretch();

    connect(m_profiles, &QComboBox::currentIndexChanged, this, [this] {
        if (!m_loading)
            switchProfile(m_profiles->currentData().toString());
    });
    connect(add, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name = QInputDialog::getText(this, QStringLiteral("เกมใหม่"), QStringLiteral("ชื่อเกม"), QLineEdit::Normal, {}, &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        Profile p;
        p.name = name;
        p.ctx.name = name;
        p.source = m_sources->currentData().toString();
        store::saveProfile(p);
        loadProfiles(p.slug());
    });
    connect(ren, &QPushButton::clicked, this, [this] {
        bool ok = false;
        const QString name =
            QInputDialog::getText(this, QStringLiteral("เปลี่ยนชื่อ"), QStringLiteral("ชื่อเกม"), QLineEdit::Normal, m_profile.name, &ok).trimmed();
        if (!ok || name.isEmpty() || name == m_profile.name)
            return;
        if (QMessageBox::question(this, QStringLiteral("เปลี่ยนชื่อ"),
                                  QStringLiteral("คำแปลในคลังผูกกับชื่อเกม ถ้าเปลี่ยนชื่อ คลังของชื่อเดิมจะไม่ถูกใช้ (ยังอยู่ในเครื่อง ถ้าเปลี่ยนกลับก็กลับมา) — เปลี่ยนไหม?")) !=
            QMessageBox::Yes)
            return;
        uiToProfile();
        const QString old = m_profile.slug();
        m_profile.name = name;
        m_profile.ctx.name = name;
        store::saveProfile(m_profile);
        if (old != m_profile.slug())
            store::removeProfile(old);
        loadProfiles(m_profile.slug());
    });
    connect(del, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, QStringLiteral("ลบ"), QStringLiteral("ลบการตั้งค่าของ \"%1\"? (คำแปลในคลังยังอยู่)").arg(m_profile.name)) !=
            QMessageBox::Yes)
            return;
        store::removeProfile(m_profile.slug());
        loadProfiles({});
    });
    connect(refresh, &QPushButton::clicked, this, &MainWindow::fillSources);
    connect(m_sources, &QComboBox::currentIndexChanged, this, [this] {
        m_sound->setVisible(sourceIsDevice());
        if (!m_loading) {
            m_profile.source = m_sources->currentData().toString();
            saveProfileSoon();
        }
    });
    connect(m_pick, &QPushButton::clicked, this, [this] { pickAreas(0); });
    connect(pickOut, &QPushButton::clicked, this, [this] { pickAreas(1); });
    connect(m_start, &QPushButton::clicked, this, &MainWindow::startStop);
    connect(m_overlayOn, &QCheckBox::toggled, this, [this](bool on) { m_overlay->setEnabledByUser(on); });
    return w;
}

void MainWindow::fillSources()
{
    const QString keep = m_profile.source.isEmpty() ? m_sources->currentData().toString() : m_profile.source;
    m_loading = true;
    m_sources->clear();
    int i = 1;
    for (QScreen *s : QGuiApplication::screens()) {
        const QSize px = s->size() * s->devicePixelRatio();
        m_sources->addItem(QStringLiteral("จอ %1 — %2×%3 (%4)").arg(i++).arg(px.width()).arg(px.height()).arg(s->name()), QStringLiteral("screen:") + s->name());
    }
    for (const QCameraDevice &d : QMediaDevices::videoInputs())
        m_sources->addItem(QStringLiteral("การ์ดจับภาพ / กล้อง — %1").arg(d.description()), QStringLiteral("device:") + QString::fromLatin1(d.id().toBase64()));
    const int at = m_sources->findData(keep);
    m_sources->setCurrentIndex(at >= 0 ? at : 0);
    m_sound->setVisible(sourceIsDevice());
    m_loading = false;
}

bool MainWindow::sourceIsDevice() const { return m_sources->currentData().toString().startsWith(QStringLiteral("device:")); }

QScreen *MainWindow::chosenScreen() const
{
    const QString name = m_sources->currentData().toString().mid(7);
    for (QScreen *s : QGuiApplication::screens())
        if (s->name() == name)
            return s;
    return QGuiApplication::primaryScreen();
}

static QString rectText(const QRect &r) { return QStringLiteral("%1×%2 ที่ (%3, %4)").arg(r.width()).arg(r.height()).arg(r.x()).arg(r.y()); }

void MainWindow::ensureDevice()
{
    if (m_device)
        return;
    m_device = new DeviceWindow;
    connect(m_device, &DeviceWindow::picked, this, &MainWindow::picked);
}

void MainWindow::picked(const QRect &d, const QRect &o)
{
    if (!d.isEmpty())
        m_profile.dialogue = d;
    m_profile.output = o;
    // a box for the translation chosen: it goes there
    if (!o.isEmpty() && m_set.place != QStringLiteral("custom")) {
        m_set.place = QStringLiteral("custom");
        settingsToUi();
        applySettings();
    } else if (o.isEmpty() && m_set.place == QStringLiteral("custom")) {
        m_set.place = QStringLiteral("below");
        settingsToUi();
        applySettings();
    }
    profileToUi();
    saveProfileSoon();
}

void MainWindow::pickAreas(int firstStep)
{
    if (firstStep > 0 && m_profile.dialogue.isEmpty())
        firstStep = 0; // the original's area first
    if (sourceIsDevice()) {
        const QByteArray id = QByteArray::fromBase64(m_sources->currentData().toString().mid(7).toLatin1());
        ensureDevice();
        if (!m_device->isVisible()) {
            QString why;
            if (!m_device->open(id, m_sound->isChecked(), &why)) {
                m_status->setText(why);
                return;
            }
        }
        m_device->setLook(SubtitleLook::from(m_set), m_set.place);
        m_device->raise();
        m_device->activateWindow();
        m_device->startPicking(firstStep);
        return;
    }
    QScreen *s = chosenScreen();
    const bool wasVisible = isVisible();
    hide();
    m_overlay->hide();
    QTimer::singleShot(250, this, [this, s, wasVisible, firstStep] { // this window out of the picture first
        auto *p = new AreaPicker(s, m_profile.dialogue, m_profile.output, firstStep);
        connect(p, &AreaPicker::picked, this, [this, wasVisible](const QRect &d, const QRect &o) {
            picked(d, o);
            if (wasVisible)
                show();
        });
        connect(p, &AreaPicker::cancelled, this, [this, wasVisible] {
            if (wasVisible)
                show();
        });
        p->show();
        p->activateWindow();
        p->raise();
    });
}

void MainWindow::startStop()
{
    if (m_pipe->running()) {
        m_pipe->stop();
        delete m_source;
        m_source = nullptr;
        m_start->setText(QStringLiteral("เริ่มแปล  (Ctrl+Alt+S)"));
        m_status->setText(QStringLiteral("หยุดแล้ว"));
        return;
    }
    uiToProfile();
    uiToSettings();
    applySettings();
    m_pipe->setProfile(m_profile);
    m_voice->setProfile(m_profile);
    delete m_source;
    m_source = nullptr;
    if (sourceIsDevice()) {
        ensureDevice();
        m_device->setLook(SubtitleLook::from(m_set), m_set.place);
        m_device->setOutput(m_profile.output);
        m_source = new DeviceSource(m_device, QByteArray::fromBase64(m_sources->currentData().toString().mid(7).toLatin1()), m_sound->isChecked(), this);
    } else {
        m_source = makeScreenSource(chosenScreen()->name(), this);
        m_overlay->setArea(chosenScreen(), m_profile.dialogue, m_profile.output);
    }
    m_source->setOptions(captureOptions());
    QString why;
    if (!m_pipe->start(m_source, &why)) {
        m_status->setText(why);
        delete m_source;
        m_source = nullptr;
        return;
    }
    m_start->setText(QStringLiteral("หยุด  (Ctrl+Alt+S)"));
    if (m_set.voiceOn)
        m_voice->startServer();
    if (!sourceIsDevice()) {
        // does the capture see Hermes' own window? (Windows normally hides it) — a short test colour over the area
        m_pipe->startProbe();
        m_overlay->probe(true);
        QTimer::singleShot(450, this, [this] {
            const bool seen = m_pipe->endProbe();
            m_overlay->probe(false);
            m_overlay->setSeenByCapture(seen);
            qInfo("overlay: %s", seen ? "seen by the screen capture — kept off the area being read" : "hidden from the screen capture");
            if (seen)
                m_status->setText(QStringLiteral("Windows ไม่ซ่อนหน้าต่างคำแปลจากการจับภาพ — คำแปลจะไม่วางทับพื้นที่ที่อ่าน (โหมด \"ทับซับเดิม\" ใช้ไม่ได้)"));
        });
    }
}

// ------------------------------------------------------------------ game

static QTableWidget *table(const QStringList &heads)
{
    auto *t = new QTableWidget(0, heads.size());
    t->setHorizontalHeaderLabels(heads);
    t->horizontalHeader()->setStretchLastSection(true);
    t->verticalHeader()->hide();
    t->setMinimumHeight(140);
    return t;
}

static QHBoxLayout *addRemove(QTableWidget *t, MainWindow *w, const std::function<void()> &changed)
{
    auto *h = new QHBoxLayout;
    auto *a = new QPushButton(QStringLiteral("+ เพิ่ม"));
    auto *r = new QPushButton(QStringLiteral("− ลบแถวที่เลือก"));
    h->addWidget(a);
    h->addWidget(r);
    h->addStretch();
    QObject::connect(a, &QPushButton::clicked, w, [t] {
        t->insertRow(t->rowCount());
        t->setCurrentCell(t->rowCount() - 1, 0);
        t->editItem(t->item(t->rowCount() - 1, 0));
    });
    QObject::connect(r, &QPushButton::clicked, w, [t, changed] {
        if (t->currentRow() >= 0) {
            t->removeRow(t->currentRow());
            changed();
        }
    });
    return h;
}

QWidget *MainWindow::buildGame()
{
    auto *inner = new QWidget;
    auto *v = new QVBoxLayout(inner);
    auto *ig = new QGroupBox(QStringLiteral("ข้อมูลเกม (ช่วยให้แปลถูกบริบท)"));
    auto *iv = new QVBoxLayout(ig);
    auto *ir = new QHBoxLayout;
    m_igdbBtn = new QPushButton(QStringLiteral("ดึงจาก IGDB…"));
    m_aiBtn = new QPushButton(QStringLiteral("ให้ AI ช่วยเติม (ชื่อไทย, คำศัพท์)"));
    auto *keys = new QPushButton(QStringLiteral("IGDB key…"));
    ir->addWidget(m_igdbBtn);
    ir->addWidget(m_aiBtn);
    ir->addWidget(keys);
    ir->addStretch();
    iv->addLayout(ir);
    m_infoStatus = note(QStringLiteral("IGDB: เรื่องย่อ + ตัวละคร (ชื่อ เพศ) ของจริง — ต้องมี key ฟรีของ Twitch. "
                                       "AI: ใช้ตัวแปลที่ตั้งไว้ (ตัวละเอียดถ้ามี) เติมเรื่องย่อ ชื่อไทยของตัวละคร และคำศัพท์ของเกม — ใช้หลัง IGDB จะแม่นกว่า; ตรวจก่อนใช้"));
    iv->addWidget(m_infoStatus);
    v->addWidget(ig);
    connect(m_igdbBtn, &QPushButton::clicked, this, &MainWindow::igdbSearch);
    connect(m_aiBtn, &QPushButton::clicked, this, &MainWindow::aiFill);
    connect(keys, &QPushButton::clicked, this, [this] { igdbKeysDialog(); });
    connect(m_igdb, &Igdb::failed, this, [this](const QString &w) {
        m_igdbBtn->setEnabled(true);
        m_infoStatus->setText(w);
    });
    connect(m_igdb, &Igdb::found, this, [this](const QList<GameHit> &hits) {
        m_igdbBtn->setEnabled(true);
        if (hits.isEmpty()) {
            m_infoStatus->setText(QStringLiteral("IGDB ไม่พบเกมชื่อนี้ — ลองชื่อภาษาอังกฤษเต็มๆ"));
            return;
        }
        QStringList labels;
        for (const auto &h : hits)
            labels << h.label();
        bool ok = false;
        const QString pick = QInputDialog::getItem(this, QStringLiteral("IGDB"), QStringLiteral("เกมไหน"), labels, 0, false, &ok);
        if (!ok)
            return;
        m_igdbBtn->setEnabled(false);
        m_infoStatus->setText(QStringLiteral("กำลังดึงข้อมูล…"));
        m_igdb->fetch(hits[labels.indexOf(pick)].id);
    });
    connect(m_igdb, &Igdb::fetched, this, [this](const QString &name, const QString &summary, const QList<Character> &chars) {
        m_igdbBtn->setEnabled(true);
        applyFound(summary, chars, {}, {});
        m_infoStatus->setText(QStringLiteral("จาก IGDB (%1): เรื่องย่อ%2 · ตัวละคร %3 คน — กด \"ให้ AI ช่วยเติม\" ต่อเพื่อชื่อไทยและคำศัพท์")
                                  .arg(name)
                                  .arg(summary.isEmpty() ? QStringLiteral(" (ไม่มี)") : QString())
                                  .arg(chars.size()));
    });
    auto *f = new QFormLayout;
    m_player = new QLineEdit;
    m_player->setPlaceholderText(QStringLiteral("ชื่อตัวละครของเรา (ถ้าเกมให้ตั้งเอง) — บรรทัดที่มีชื่อนี้ใช้คลังร่วมกับคนอื่นได้"));
    m_exes = new QLineEdit;
    m_exes->setPlaceholderText(QStringLiteral("เช่น eldenring.exe — เปลี่ยนมาเกมนี้เองเมื่อเกมอยู่หน้าจอ (ไม่ใส่ก็ได้)"));
    auto *exeRow = new QHBoxLayout;
    auto *grab = new QPushButton(QStringLiteral("ใช้เกมที่อยู่หน้าจอ (3 วิ)"));
    exeRow->addWidget(m_exes, 1);
    exeRow->addWidget(grab);
    m_summary = new QPlainTextEdit;
    m_summary->setPlaceholderText(QStringLiteral("เรื่องย่อ / โลกของเกม / เรื่องถึงไหนแล้ว (ภาษาไทยหรืออังกฤษก็ได้) — ช่วยให้แปลถูกบริบท"));
    m_summary->setMaximumHeight(110);
    m_notes = new QPlainTextEdit;
    m_notes->setPlaceholderText(QStringLiteral("สิ่งที่อยากให้ตัวแปลรู้ เช่น \"ตัวเอกพูดสุภาพ\", \"Hollow แปลว่า ผีกลวง\""));
    m_notes->setMaximumHeight(80);
    f->addRow(QStringLiteral("ชื่อผู้เล่น"), m_player);
    f->addRow(QStringLiteral("ไฟล์เกม"), exeRow);
    f->addRow(QStringLiteral("เรื่องย่อ"), m_summary);
    f->addRow(QStringLiteral("หมายเหตุ"), m_notes);
    v->addLayout(f);

    auto *cg = new QGroupBox(QStringLiteral("ตัวละคร (ชื่อตรงกับที่ขึ้นหน้าซับ, เพศช่วยเลือก ครับ/ค่ะ)"));
    auto *cv = new QVBoxLayout(cg);
    m_chars = table({QStringLiteral("ชื่อ"), QStringLiteral("เพศ (m/f)"), QStringLiteral("เสียง"), QStringLiteral("หมายเหตุ เช่น นิสัย, ความสัมพันธ์, ชื่อไทย")});
    m_chars->setColumnWidth(0, 180);
    m_chars->setColumnWidth(2, 190);
    connect(m_chars->model(), &QAbstractItemModel::rowsInserted, this, [this](const QModelIndex &, int a, int b) {
        for (int r = a; r <= b; ++r)
            setCharVoice(r, {});
    });
    cv->addWidget(m_chars);
    cv->addLayout(addRemove(m_chars, this, [this] { saveProfileSoon(); }));
    v->addWidget(cg);

    auto *gg = new QGroupBox(QStringLiteral("คำศัพท์ (แปลแบบนี้ทุกครั้ง)"));
    auto *gv = new QVBoxLayout(gg);
    m_gloss = table({QStringLiteral("อังกฤษ"), QStringLiteral("ไทย")});
    gv->addWidget(m_gloss);
    gv->addLayout(addRemove(m_gloss, this, [this] { saveProfileSoon(); }));
    v->addWidget(gg);

    auto *mg = new QGroupBox(QStringLiteral("คลังคำแปลของเกมนี้"));
    auto *mv = new QVBoxLayout(mg);
    m_memInfo = new QLabel;
    mv->addWidget(m_memInfo);
    auto *mr = new QHBoxLayout;
    auto *dl = new QPushButton(QStringLiteral("โหลดคลังของเกมนี้จาก repo"));
    auto *imp = new QPushButton(QStringLiteral("นำเข้าไฟล์…"));
    auto *expNew = new QPushButton(QStringLiteral("ส่งออกเฉพาะที่ยังไม่แชร์…"));
    auto *expAll = new QPushButton(QStringLiteral("ส่งออกทั้งหมด…"));
    mr->addWidget(dl);
    mr->addWidget(imp);
    mr->addWidget(expNew);
    mr->addWidget(expAll);
    mv->addLayout(mr);
    mv->addWidget(note(QStringLiteral("คลังคือไฟล์ th.jsonl ของเกม — แชร์ได้โดยส่ง Pull Request เข้า packs/<เกม>/th.jsonl ใน repo. "
                                      "บรรทัดที่เคยแปลแล้วขึ้นทันทีโดยไม่ใช้ตัวแปล (ไม่เสีย token)")));
    v->addWidget(mg);
    v->addStretch();

    for (QLineEdit *e : {m_player, m_exes})
        connect(e, &QLineEdit::textEdited, this, &MainWindow::saveProfileSoon);
    for (QPlainTextEdit *e : {m_summary, m_notes})
        connect(e, &QPlainTextEdit::textChanged, this, [this] {
            if (!m_loading)
                saveProfileSoon();
        });
    for (QTableWidget *t : {m_chars, m_gloss})
        connect(t, &QTableWidget::itemChanged, this, [this] {
            if (!m_loading)
                saveProfileSoon();
        });
    connect(grab, &QPushButton::clicked, this, [this, grab] {
        grab->setText(QStringLiteral("สลับไปที่เกม…"));
        QTimer::singleShot(3000, this, [this, grab] {
            const QString exe = Hotkeys::foregroundExe();
            grab->setText(QStringLiteral("ใช้เกมที่อยู่หน้าจอ (3 วิ)"));
            if (exe.isEmpty() || exe.compare(QStringLiteral("hermes.exe"), Qt::CaseInsensitive) == 0)
                return;
            QStringList l = m_exes->text().split(u',', Qt::SkipEmptyParts);
            for (QString &s : l)
                s = s.trimmed();
            if (!l.contains(exe, Qt::CaseInsensitive))
                l << exe;
            m_exes->setText(l.join(QStringLiteral(", ")));
            saveProfileSoon();
        });
    });
    connect(expNew, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("ส่งออก"), m_profile.slug() + QStringLiteral("-new.th.jsonl"), QStringLiteral("JSONL (*.jsonl)"));
        if (f.isEmpty())
            return;
        QFile out(f);
        if (out.open(QIODevice::WriteOnly))
            out.write(m_memory->exportPack(true, m_profile.ctx.player));
        updateMemoryInfo();
    });
    connect(expAll, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getSaveFileName(this, QStringLiteral("ส่งออก"), QStringLiteral("th.jsonl"), QStringLiteral("JSONL (*.jsonl)"));
        if (f.isEmpty())
            return;
        QFile out(f);
        if (out.open(QIODevice::WriteOnly))
            out.write(m_memory->exportPack(false, m_profile.ctx.player));
        updateMemoryInfo();
    });
    connect(imp, &QPushButton::clicked, this, [this] {
        const QString f = QFileDialog::getOpenFileName(this, QStringLiteral("นำเข้า"), {}, QStringLiteral("JSONL (*.jsonl *.json)"));
        if (f.isEmpty())
            return;
        QFile in(f);
        if (!in.open(QIODevice::ReadOnly))
            return;
        QString err;
        const int n = m_memory->importPack(in.readAll(), m_profile.ctx.player, &err);
        m_status->setText(QStringLiteral("นำเข้า %1 บรรทัด%2").arg(n).arg(err.isEmpty() ? QString() : QStringLiteral(" (บางบรรทัดอ่านไม่ได้: ") + err + u')'));
        updateMemoryInfo();
    });
    connect(dl, &QPushButton::clicked, this, [this, dl] {
        const QUrl u(m_set.packsUrl + u'/' + m_profile.slug() + QStringLiteral("/th.jsonl"));
        dl->setEnabled(false);
        QNetworkReply *r = m_net->get(QNetworkRequest(u));
        connect(r, &QNetworkReply::finished, this, [this, r, dl, u] {
            r->deleteLater();
            dl->setEnabled(true);
            if (r->error() != QNetworkReply::NoError) {
                m_memInfo->setText(QStringLiteral("ยังไม่มีคลังของเกมนี้ (%1)").arg(u.toString()));
                return;
            }
            QString err;
            const int n = m_memory->importPack(r->readAll(), m_profile.ctx.player, &err);
            updateMemoryInfo();
            m_status->setText(QStringLiteral("ได้คำแปลจากคลัง %1 บรรทัด").arg(n));
        });
    });
    auto *scroll = new QScrollArea;
    scroll->setWidget(inner);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    return scroll;
}

bool MainWindow::igdbKeysDialog()
{
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("IGDB key"));
    auto *f = new QFormLayout(&d);
    auto *how = new QLabel(QStringLiteral(
        "IGDB เป็นของ Twitch ใช้ฟรี: ไปที่ <a href=\"https://dev.twitch.tv/console/apps\">dev.twitch.tv/console/apps</a> (ล็อกอิน Twitch, เปิด 2FA) → "
        "Register Your Application → ชื่ออะไรก็ได้, OAuth Redirect URL: <b>http://localhost</b>, Category: Application Integration, "
        "Client Type: <b>Confidential</b> → Create → Manage → ก๊อป Client ID และกด New Secret"));
    how->setWordWrap(true);
    how->setOpenExternalLinks(true);
    auto *id = new QLineEdit(m_set.igdbId);
    auto *secret = new QLineEdit(m_set.igdbSecret);
    secret->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    f->addRow(how);
    f->addRow(QStringLiteral("Client ID"), id);
    f->addRow(QStringLiteral("Client Secret"), secret);
    auto *ok = new QPushButton(QStringLiteral("บันทึก"));
    f->addRow(ok);
    connect(ok, &QPushButton::clicked, &d, &QDialog::accept);
    d.resize(560, 240);
    if (d.exec() != QDialog::Accepted)
        return false;
    m_set.igdbId = id->text().trimmed();
    m_set.igdbSecret = secret->text().trimmed();
    m_set.save();
    return !m_set.igdbId.isEmpty() && !m_set.igdbSecret.isEmpty();
}

void MainWindow::igdbSearch()
{
    if ((m_set.igdbId.isEmpty() || m_set.igdbSecret.isEmpty()) && !igdbKeysDialog())
        return;
    m_igdb->setKeys(m_set.igdbId, m_set.igdbSecret);
    bool ok = false;
    const QString name = QInputDialog::getText(this, QStringLiteral("IGDB"), QStringLiteral("ชื่อเกม (ภาษาอังกฤษ)"), QLineEdit::Normal, m_profile.name, &ok).trimmed();
    if (!ok || name.isEmpty())
        return;
    m_igdbBtn->setEnabled(false);
    m_infoStatus->setText(QStringLiteral("กำลังค้น IGDB…"));
    m_igdb->search(name);
}

void MainWindow::applyFound(const QString &summary, const QList<Character> &chars, const QList<QPair<QString, QString>> &gloss,
                            const QHash<QString, QString> &thai)
{
    uiToProfile();
    if (!summary.trimmed().isEmpty() && !m_profile.ctx.summary.contains(summary.trimmed().left(80)))
        m_profile.ctx.summary = m_profile.ctx.summary.trimmed().isEmpty() ? summary.trimmed()
                                                                          : m_profile.ctx.summary.trimmed() + QStringLiteral("\n\n") + summary.trimmed();
    mergeCharacters(m_profile.ctx.characters, chars, thai);
    // the characters' Thai names: in the glossary too, so they're written the same every time
    QList<QPair<QString, QString>> g = gloss;
    for (auto it = thai.constBegin(); it != thai.constEnd(); ++it)
        g.prepend({it.key(), it.value()});
    mergeGlossary(m_profile.ctx.glossary, g);
    store::saveProfile(m_profile);
    profileToUi();
    m_pipe->setProfile(m_profile);
}

void MainWindow::aiFill()
{
    uiToSettings();
    // the better translator if there is one (it knows more), else the fast one
    TranslatorConfig c = m_set.refine.valid() && m_set.refine.kind != QStringLiteral("deepl") ? m_set.refine : m_set.fast;
    if (!c.valid() || c.kind == QStringLiteral("deepl")) {
        m_infoStatus->setText(QStringLiteral("ต้องมีตัวแปลที่เป็น AI (Ollama หรือ API แบบ OpenAI) ในแท็บตัวแปล"));
        return;
    }
    uiToProfile();
    GameContext g = m_profile.ctx;
    g.name = m_profile.name;
    m_aiBtn->setEnabled(false);
    m_infoStatus->setText(QStringLiteral("%1 กำลังเขียนข้อมูลเกม… (อาจใช้เวลาเป็นนาทีกับรุ่นใหญ่)").arg(c.label()));
    auto *job = askAiAboutGame(c, g, m_net, this);
    connect(job, &TranslateJob::done, this, [this, job, c](const QString &text, const QString &err) {
        job->deleteLater();
        m_aiBtn->setEnabled(true);
        if (!err.isEmpty()) {
            m_infoStatus->setText(c.label() + QStringLiteral(": ") + err);
            return;
        }
        AiGameInfo info;
        QString why;
        if (!readAiGameInfo(text, &info, &why)) {
            m_infoStatus->setText(why);
            qWarning("ai game info: %s — %s", qPrintable(why), qPrintable(text.left(500)));
            return;
        }
        if (!info.known) {
            m_infoStatus->setText(QStringLiteral("%1 ไม่รู้จักเกมนี้ — ลองดึงจาก IGDB ก่อน แล้วค่อยให้ AI ช่วยเติม").arg(c.label()));
            return;
        }
        const int before = m_profile.ctx.glossary.size();
        applyFound(info.summary, info.characters, info.glossary, info.thaiNames);
        m_infoStatus->setText(QStringLiteral("%1 เติมให้แล้ว: ตัวละคร %2 คน, คำศัพท์ใหม่ %3 คำ — ตรวจและแก้ได้ในตารางด้านล่าง")
                                  .arg(c.label())
                                  .arg(info.characters.size())
                                  .arg(m_profile.ctx.glossary.size() - before));
    });
}

void MainWindow::checkForUpdate()
{
    if (!m_set.checkUpdates || qEnvironmentVariableIsSet("HERMES_SHOTS"))
        return;
    QNetworkRequest req(QUrl(QStringLiteral("https://api.github.com/repos/un4ckn0wl3z/hermes/releases/latest")));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setHeader(QNetworkRequest::UserAgentHeader, QByteArray("Hermes/" HERMES_VERSION));
    req.setTransferTimeout(10000);
    QNetworkReply *r = m_net->get(req);
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        if (r->error() != QNetworkReply::NoError) { // offline, or no release yet: say nothing
            qInfo("update check: %s", qPrintable(r->errorString()));
            return;
        }
        const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
        const QString tag = o.value(QStringLiteral("tag_name")).toString();
        const QString url = o.value(QStringLiteral("html_url")).toString();
        if (tag.isEmpty() || o.value(QStringLiteral("draft")).toBool() || o.value(QStringLiteral("prerelease")).toBool())
            return;
        qInfo("update check: latest %s, this %s", qPrintable(tag), HERMES_VERSION);
        if (compareVersions(tag, QStringLiteral(HERMES_VERSION)) <= 0 || compareVersions(tag, m_set.skipVersion) == 0)
            return;
        m_update->setText(QStringLiteral("มี Hermes %1 ใหม่ (ตัวนี้ v%2) — <a href=\"%3\" style=\"color:#8fd6a8\">เปิดหน้าโหลด</a> · "
                                         "<a href=\"skip:%1\" style=\"color:#9aa3ad\">ไม่ต้องบอกเรื่องรุ่นนี้อีก</a>")
                              .arg(tag.toHtmlEscaped(), QStringLiteral(HERMES_VERSION), url.toHtmlEscaped()));
        m_update->show();
    });
}

void MainWindow::updateMemoryInfo()
{
    m_memInfo->setText(QStringLiteral("%1 บรรทัดในเครื่อง (ยังไม่ได้แชร์ %2) · ชื่อในคลัง: %3").arg(m_memory->count()).arg(m_memory->unshared()).arg(m_profile.slug()));
}

// ------------------------------------------------------------------ translators

QWidget *MainWindow::translatorBox(const QString &title, TrUi &ui, bool allowNone)
{
    auto *g = new QGroupBox(title);
    auto *f = new QFormLayout(g);
    ui.kind = new QComboBox;
    if (allowNone)
        ui.kind->addItem(QStringLiteral("ไม่ใช้"), QString());
    ui.kind->addItem(QStringLiteral("Ollama (AI ในเครื่อง / Ollama ตัวอื่น)"), QStringLiteral("ollama"));
    ui.kind->addItem(QStringLiteral("API แบบ OpenAI (OpenAI, Gemini, Ollama Cloud, LM Studio …)"), QStringLiteral("openai"));
    ui.kind->addItem(QStringLiteral("DeepL"), QStringLiteral("deepl"));
    ui.url = new QLineEdit;
    ui.key = new QLineEdit;
    ui.key->setEchoMode(QLineEdit::PasswordEchoOnEdit);
    ui.model = new QComboBox;
    ui.model->setEditable(true);
    ui.list = new QPushButton(QStringLiteral("ดูรุ่นที่มี"));
    auto *mrow = new QHBoxLayout;
    mrow->addWidget(ui.model, 1);
    mrow->addWidget(ui.list);
    ui.temp = new QDoubleSpinBox;
    ui.temp->setRange(0, 1.5);
    ui.temp->setSingleStep(0.1);
    ui.ctx = new QSpinBox;
    ui.ctx->setRange(0, 262144);
    ui.ctx->setSingleStep(2048);
    ui.ctx->setSpecialValueText(QStringLiteral("ค่าของ Ollama"));
    ui.test = new QPushButton(QStringLiteral("ลองแปล"));
    ui.result = new QLabel;
    ui.result->setWordWrap(true);
    f->addRow(QStringLiteral("ชนิด"), ui.kind);
    f->addRow(QStringLiteral("URL"), ui.url);
    f->addRow(QStringLiteral("Key"), ui.key);
    f->addRow(QStringLiteral("รุ่น"), mrow);
    f->addRow(QStringLiteral("ความสร้างสรรค์"), ui.temp);
    f->addRow(QStringLiteral("Context (Ollama)"), ui.ctx);
    f->addRow(ui.test, ui.result);
    auto refresh = [&ui] {
        const QString k = ui.kind->currentData().toString();
        ui.url->setEnabled(!k.isEmpty());
        ui.key->setEnabled(k == "openai" || k == "deepl");
        ui.model->setEnabled(k == "ollama" || k == "openai");
        ui.list->setEnabled(k == "ollama" || k == "openai");
        ui.ctx->setEnabled(k == "ollama");
        ui.temp->setEnabled(k == "ollama" || k == "openai");
        ui.test->setEnabled(!k.isEmpty());
        ui.url->setPlaceholderText(k == "ollama"   ? QStringLiteral("http://127.0.0.1:11434")
                                   : k == "openai" ? QStringLiteral("https://api.openai.com/v1  ·  https://generativelanguage.googleapis.com/v1beta/openai  ·  https://ollama.com/v1")
                                   : k == "deepl"  ? QStringLiteral("(เว้นว่าง: เลือกเองตาม key)")
                                                   : QString());
    };
    connect(ui.kind, &QComboBox::currentIndexChanged, this, [this, refresh] {
        refresh();
        if (!m_loading) {
            uiToSettings();
            applySettings();
        }
    });
    for (QLineEdit *e : {ui.url, ui.key})
        connect(e, &QLineEdit::editingFinished, this, [this] {
            uiToSettings();
            applySettings();
        });
    connect(ui.model, &QComboBox::currentTextChanged, this, [this] {
        if (!m_loading) {
            uiToSettings();
            applySettings();
        }
    });
    connect(ui.test, &QPushButton::clicked, this, [this, &ui] { testTranslator(ui); });
    connect(ui.list, &QPushButton::clicked, this, [this, &ui] { listModels(ui); });
    refresh();
    return g;
}

void MainWindow::readTranslator(const TrUi &ui, TranslatorConfig &c) const
{
    c.kind = ui.kind->currentData().toString();
    c.url = ui.url->text().trimmed();
    c.key = ui.key->text().trimmed();
    c.model = ui.model->currentText().trimmed();
    c.temperature = ui.temp->value();
    c.numCtx = ui.ctx->value();
}

void MainWindow::showTranslator(TrUi &ui, const TranslatorConfig &c)
{
    const int i = ui.kind->findData(c.kind);
    ui.kind->setCurrentIndex(i >= 0 ? i : 0);
    ui.url->setText(c.url);
    ui.key->setText(c.key);
    ui.model->setCurrentText(c.model);
    ui.temp->setValue(c.temperature);
    ui.ctx->setValue(c.numCtx);
}

void MainWindow::testTranslator(TrUi &ui)
{
    TranslatorConfig c;
    readTranslator(ui, c);
    if (!c.valid()) {
        ui.result->setText(QStringLiteral("ยังตั้งไม่ครบ"));
        return;
    }
    TranslateRequest r;
    r.ctx = m_profile.ctx;
    r.ctx.name = m_profile.name;
    r.src = QStringLiteral("Stay close to me. The bridge won't hold for long, and I'm not losing you again.");
    r.sp = QStringLiteral("Mira");
    ui.result->setText(QStringLiteral("กำลังแปล…"));
    auto *job = Translators::start(c, r, m_net, this);
    connect(job, &TranslateJob::partial, this, [&ui](const QString &t) { ui.result->setText(t); });
    connect(job, &TranslateJob::done, this, [&ui, job](const QString &t, const QString &err) {
        job->deleteLater();
        ui.result->setText(err.isEmpty() ? QStringLiteral("%1\n(คำแรก %2 ms)").arg(t).arg(job->firstMs(), 0, 'f', 0) : QStringLiteral("ไม่ได้: ") + err);
    });
}

void MainWindow::listModels(TrUi &ui)
{
    TranslatorConfig c;
    readTranslator(ui, c);
    QString base = c.url;
    while (base.endsWith(u'/'))
        base.chop(1);
    QNetworkRequest q;
    if (c.kind == "ollama") {
        q.setUrl(QUrl((base.isEmpty() ? QStringLiteral("http://127.0.0.1:11434") : base) + QStringLiteral("/api/tags")));
    } else {
        q.setUrl(QUrl((base.isEmpty() ? QStringLiteral("https://api.openai.com/v1") : base) + QStringLiteral("/models")));
        if (!c.key.isEmpty())
            q.setRawHeader("Authorization", "Bearer " + c.key.toUtf8());
    }
    QNetworkReply *r = m_net->get(q);
    connect(r, &QNetworkReply::finished, this, [this, r, &ui, c] {
        r->deleteLater();
        const QJsonObject o = QJsonDocument::fromJson(r->readAll()).object();
        QStringList names;
        for (const auto &m : o.value(c.kind == "ollama" ? "models" : "data").toArray())
            names << m.toObject().value(c.kind == "ollama" ? "name" : "id").toString();
        names.sort();
        if (names.isEmpty()) {
            ui.result->setText(QStringLiteral("ดูรายชื่อไม่ได้: ") + r->errorString());
            return;
        }
        m_loading = true;
        const QString keep = ui.model->currentText();
        ui.model->clear();
        ui.model->addItems(names);
        ui.model->setCurrentText(keep);
        m_loading = false;
        ui.result->setText(QStringLiteral("มี %1 รุ่น").arg(names.size()));
    });
}

QWidget *MainWindow::buildTranslators()
{
    auto *inner = new QWidget;
    auto *v = new QVBoxLayout(inner);
    v->addWidget(note(QStringLiteral("ตัวแปลเร็ว: แปลทุกบรรทัดใหม่ ขึ้นทีละคำ (แนะนำ Ollama บนการ์ดของเรา เช่น gemma3:12b, qwen3:8b). "
                                     "ตัวแปลละเอียด (ไม่ใส่ก็ได้): แปลพร้อมกัน แล้วแทนที่คำแปลของตัวเร็วเมื่อเสร็จ และเป็นตัวที่ Ctrl+Alt+R ใช้")));
    v->addWidget(translatorBox(QStringLiteral("ตัวแปลเร็ว"), m_fastUi, false));
    v->addWidget(translatorBox(QStringLiteral("ตัวแปลละเอียด (แทนที่ทีหลัง)"), m_refineUi, true));
    auto *g = new QGroupBox(QStringLiteral("วิธีแปล"));
    auto *f = new QFormLayout(g);
    m_eager = new QCheckBox(QStringLiteral("แปลทันทีที่อ่านได้ (เร็วสุด; ถ้าใช้ API ที่เสียเงิน ปิดไว้จะรอให้ข้อความนิ่งก่อน ประหยัดกว่า)"));
    m_useMemory = new QCheckBox(QStringLiteral("ใช้คลังคำแปล (บรรทัดที่เคยแปลขึ้นทันที ไม่ใช้ token)"));
    m_fuzzy = new QDoubleSpinBox;
    m_fuzzy->setRange(0.7, 1.0);
    m_fuzzy->setSingleStep(0.01);
    m_fuzzy->setDecimals(2);
    f->addRow(m_eager);
    f->addRow(m_useMemory);
    f->addRow(QStringLiteral("ใกล้เคียงแค่ไหนถึงใช้จากคลัง (1 = ต้องตรงเป๊ะ)"), m_fuzzy);
    v->addWidget(g);
    v->addStretch();
    for (QCheckBox *c : {m_eager, m_useMemory})
        connect(c, &QCheckBox::toggled, this, [this] {
            if (!m_loading) {
                uiToSettings();
                applySettings();
            }
        });
    connect(m_fuzzy, &QDoubleSpinBox::valueChanged, this, [this] {
        if (!m_loading) {
            uiToSettings();
            applySettings();
        }
    });
    auto *scroll = new QScrollArea;
    scroll->setWidget(inner);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    return scroll;
}

// ------------------------------------------------------------------ voice

static void fillVoices(QComboBox *c, const QList<VoiceProfile> &all, const QString &automatic, const QString &chosen)
{
    const QSignalBlocker b(c);
    c->clear();
    c->addItem(automatic, QString());
    for (const auto &v : all)
        c->addItem(v.name, v.name);
    c->addItem(QStringLiteral("ไม่พูด"), QStringLiteral("-"));
    if (c->findData(chosen) < 0) // removed or renamed: kept, so it isn't lost by looking
        c->addItem(QStringLiteral("%1 (ไม่มีแล้ว)").arg(chosen), chosen);
    c->setCurrentIndex(c->findData(chosen));
}

void MainWindow::setCharVoice(int row, const QString &voice)
{
    auto *c = qobject_cast<QComboBox *>(m_chars->cellWidget(row, 2));
    if (!c) {
        c = new QComboBox;
        c->setFocusPolicy(Qt::StrongFocus);
        connect(c, &QComboBox::currentIndexChanged, this, &MainWindow::saveProfileSoon);
        m_chars->setCellWidget(row, 2, c);
    }
    fillVoices(c, m_voices, QStringLiteral("ตามเพศ (อัตโนมัติ)"), voice);
}

QWidget *MainWindow::buildVoice()
{
    auto *inner = new QWidget;
    auto *v = new QVBoxLayout(inner);
    m_voiceOn = new QCheckBox(QStringLiteral("พูดคำแปลเป็นเสียง"));
    v->addWidget(m_voiceOn);
    m_voiceStatus = note({});
    v->addWidget(m_voiceStatus);

    auto *g = new QGroupBox(QStringLiteral("เสียง"));
    auto *gv = new QVBoxLayout(g);
    gv->addWidget(note(QStringLiteral("แต่ละเสียงมาจากไฟล์ตัวอย่าง 5–10 วินาที (ห้องเงียบ ไม่มีดนตรี) — ใช้เสียงของคุณเอง หรือของคนที่อนุญาตแล้วเท่านั้น. "
                                      "ไฟล์เดียวใช้ทำหลายเสียงได้ด้วยสไตล์ที่ต่างกัน. เลือกว่าใครใช้เสียงไหนในแท็บเกม → ตัวละคร. เสียงอยู่ในเครื่องนี้ ไม่ติดไปกับคลังที่แชร์")));
    m_voiceTable = new QTableWidget(0, 3);
    m_voiceTable->setHorizontalHeaderLabels(
        {QStringLiteral("ชื่อเสียง"), QStringLiteral("เพศ (m/f)"), QStringLiteral("สไตล์ (อังกฤษ เช่น slow, low and menacing tone — เว้นว่าง = ตามตัวอย่าง)")});
    m_voiceTable->horizontalHeader()->setStretchLastSection(true);
    m_voiceTable->setColumnWidth(0, 200);
    m_voiceTable->verticalHeader()->hide();
    m_voiceTable->setMinimumHeight(150);
    gv->addWidget(m_voiceTable);
    auto *gr = new QHBoxLayout;
    auto *add = new QPushButton(QStringLiteral("+ เพิ่มจากไฟล์เสียง…"));
    auto *dup = new QPushButton(QStringLiteral("ทำสำเนา (เปลี่ยนสไตล์)"));
    auto *del = new QPushButton(QStringLiteral("− ลบ"));
    auto *hear = new QPushButton(QStringLiteral("▶ ลองฟัง"));
    for (QPushButton *b : {add, dup, del, hear})
        gr->addWidget(b);
    gr->addStretch();
    gv->addLayout(gr);
    v->addWidget(g);

    auto *o = new QGroupBox(QStringLiteral("การพูด"));
    auto *f = new QFormLayout(o);
    m_voiceNoName = new QComboBox;
    m_voiceCut = new QCheckBox(QStringLiteral("บรรทัดใหม่มา ตัดประโยคเก่าทันที (ปิด = พูดจบก่อน แล้วข้ามไปบรรทัดล่าสุด)"));
    m_voiceVolume = new QSlider(Qt::Horizontal);
    m_voiceVolume->setRange(0, 100);
    m_voiceAhead = new QPushButton(QStringLiteral("สร้างเสียงล่วงหน้าจากคลังของเกมนี้"));
    f->addRow(QStringLiteral("บรรทัดที่ไม่มีชื่อคนพูด"), m_voiceNoName);
    f->addRow(m_voiceCut);
    f->addRow(QStringLiteral("ความดัง"), m_voiceVolume);
    f->addRow(m_voiceAhead);
    f->addRow(note(QStringLiteral("เสียงที่สร้างแล้วเก็บไว้ เล่นได้ทันทีครั้งต่อไป (สูงสุด 4 GB). สร้างล่วงหน้าตอนไม่ได้เล่นเกม — ใช้การ์ดจอเต็มที่")));
    v->addWidget(o);

    auto *s = new QGroupBox(QStringLiteral("ตัวสร้างเสียง (VoxCPM2 — การ์ด NVIDIA, ใช้ VRAM ราว 8 GB)"));
    auto *sf = new QFormLayout(s);
    m_voiceEngine = new QComboBox;
    m_voiceEngine->addItem(QStringLiteral("ของ Hermes เอง (แยกจาก Python ของเครื่อง)"), QStringLiteral("own"));
    m_voiceEngine->addItem(QStringLiteral("Python ที่ลง voxcpm ไว้เอง"), QStringLiteral("python"));
    m_voiceEngine->addItem(QStringLiteral("รันอยู่แล้ว / เครื่องอื่นในบ้าน"), QStringLiteral("url"));
    sf->addRow(QStringLiteral("ใช้"), m_voiceEngine);
    m_voiceOwnRow = new QWidget;
    auto *ov = new QVBoxLayout(m_voiceOwnRow);
    ov->setContentsMargins(0, 0, 0, 0);
    m_voiceEngineInfo = note({});
    ov->addWidget(m_voiceEngineInfo);
    auto *orow = new QHBoxLayout;
    m_voiceInstall = new QPushButton;
    m_voiceMove = new QPushButton(QStringLiteral("ที่เก็บ…"));
    m_voiceRemove = new QPushButton(QStringLiteral("ถอนออก"));
    for (QPushButton *b : {m_voiceInstall, m_voiceMove, m_voiceRemove})
        orow->addWidget(b);
    orow->addStretch();
    ov->addLayout(orow);
    sf->addRow(m_voiceOwnRow);
    m_voicePython = new QLineEdit;
    m_voicePython->setPlaceholderText(QStringLiteral("python.exe ที่ลง voxcpm ไว้ เช่น C:\\voice\\Scripts\\python.exe — Hermes เปิดและปิดให้เอง"));
    m_voicePyRow = new QWidget;
    auto *browse = new QPushButton(QStringLiteral("เลือก…"));
    auto *pr = new QHBoxLayout(m_voicePyRow);
    pr->setContentsMargins(0, 0, 0, 0);
    pr->addWidget(m_voicePython, 1);
    pr->addWidget(browse);
    m_voiceUrl = new QLineEdit;
    sf->addRow(QStringLiteral("Python"), m_voicePyRow);
    sf->addRow(QStringLiteral("ที่อยู่"), m_voiceUrl);
    sf->addRow(note(QStringLiteral("เครื่องอื่นในบ้าน: ใส่ที่อยู่ของเครื่องนั้น เช่น http://192.168.1.20:8777 (วิธีรันอยู่ใน scripts/hermes_voice.py)")));
    v->addWidget(s);
    v->addStretch();

    auto changed = [this] {
        if (!m_loading) {
            uiToSettings();
            applySettings();
        }
    };
    connect(m_voiceOn, &QCheckBox::toggled, this, [this, changed](bool on) {
        changed();
        if (!on) {
            m_voiceNext.clear();
            if (m_voicePlayer)
                m_voicePlayer->stop();
        } else if (!m_loading && m_pipe->running()) {
            m_voice->startServer();
        }
    });
    connect(m_voiceCut, &QCheckBox::toggled, this, changed);
    connect(m_voiceEngine, &QComboBox::currentIndexChanged, this, [this, changed] {
        changed();
        voiceEngineToUi();
    });
    connect(m_voiceInstall, &QPushButton::clicked, this, [this] {
        if (m_voiceSetup->running()) {
            m_voiceSetup->cancel();
            return;
        }
#ifdef _WIN32
        if (!QFile::exists(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows")) + QStringLiteral("\\System32\\nvcuda.dll"))) {
            m_voiceEngineInfo->setText(QStringLiteral("ไม่พบไดรเวอร์ NVIDIA ในเครื่องนี้ — ตัวสร้างเสียงต้องใช้การ์ด NVIDIA"));
            return;
        }
#endif
        if (QMessageBox::question(this, QStringLiteral("ติดตั้งตัวสร้างเสียง"),
                                  QStringLiteral("โหลด Python, PyTorch, VoxCPM และโมเดลเสียง (รวมหลาย GB ต้องมีที่ว่างราว 20 GB) ไว้ที่\n%1\n\nไม่แตะ Python ของเครื่อง หยุดแล้วทำต่อทีหลังได้")
                                      .arg(QDir::toNativeSeparators(voiceRoot()))) != QMessageBox::Yes)
            return;
        m_voiceSetup->start(voiceRoot());
        if (m_voiceSetup->running())
            voiceEngineToUi();
    });
    connect(m_voiceMove, &QPushButton::clicked, this, [this, changed] {
        const QString d = QFileDialog::getExistingDirectory(this, QStringLiteral("เก็บตัวสร้างเสียงไว้ใน"), QFileInfo(voiceRoot()).path());
        if (d.isEmpty())
            return;
        m_set.voiceRoot = QDir::cleanPath(d) + QStringLiteral("/Hermes-voice-engine"); // a folder of its own inside the one chosen
        changed();
        voiceEngineToUi();
    });
    connect(m_voiceRemove, &QPushButton::clicked, this, [this] {
        if (QMessageBox::question(this, QStringLiteral("ถอนตัวสร้างเสียง"),
                                  QStringLiteral("ลบ Python, VoxCPM และโมเดลของ Hermes ที่\n%1\n\nไฟล์เสียงของคุณและเสียงที่สร้างแล้วยังอยู่").arg(QDir::toNativeSeparators(voiceRoot()))) != QMessageBox::Yes)
            return;
        m_voice->stopPreparing();
        m_voice->stopServer();
        const bool ok = VoiceSetup::remove(voiceRoot());
        voiceEngineToUi();
        if (!ok)
            m_voiceEngineInfo->setText(QStringLiteral("ลบไม่หมด (ไฟล์อาจถูกใช้อยู่) — ปิด Hermes แล้วลองใหม่"));
    });
    connect(m_voiceSetup, &VoiceSetup::progress, m_voiceEngineInfo, &QLabel::setText);
    connect(m_voiceSetup, &VoiceSetup::finished, this, [this](bool ok, const QString &why) {
        voiceEngineToUi();
        if (!ok)
            m_voiceEngineInfo->setText(why.isEmpty() ? QStringLiteral("หยุดแล้ว — กดติดตั้งเพื่อทำต่อ") : why);
        else if (m_pipe->running() && m_set.voiceOn)
            m_voice->startServer();
    });
    connect(m_voiceNoName, &QComboBox::currentIndexChanged, this, changed);
    connect(m_voiceVolume, &QSlider::valueChanged, this, changed);
    for (QLineEdit *e : {m_voicePython, m_voiceUrl})
        connect(e, &QLineEdit::editingFinished, this, changed);
    connect(browse, &QPushButton::clicked, this, [this, changed] {
        const QString p = QFileDialog::getOpenFileName(this, QStringLiteral("Python ที่ลง voxcpm ไว้"), m_voicePython->text(), QStringLiteral("Python (python.exe python python3);;* (*)"));
        if (!p.isEmpty()) {
            m_voicePython->setText(p);
            changed();
        }
    });
    auto freeName = [this](const QString &want) {
        auto taken = [this](const QString &n) {
            return n == QStringLiteral("-") || std::any_of(m_voices.begin(), m_voices.end(), [&n](const VoiceProfile &x) { return x.name == n; });
        };
        QString n = want;
        for (int i = 2; taken(n); ++i)
            n = QStringLiteral("%1 %2").arg(want).arg(i);
        return n;
    };
    connect(add, &QPushButton::clicked, this, [this, freeName] {
        const QString p = QFileDialog::getOpenFileName(this, QStringLiteral("ไฟล์เสียงตัวอย่าง (ของคุณเอง หรือคนที่อนุญาตแล้ว)"), {}, QStringLiteral("เสียง (*.wav *.flac *.mp3)"));
        if (p.isEmpty())
            return;
        QString why;
        const QString file = voices::import(p, &why);
        if (file.isEmpty()) {
            m_voiceStatus->setText(why);
            return;
        }
        uiToVoices();
        m_voices.append({freeName(QFileInfo(p).completeBaseName()), {}, {}, file});
        voicesToUi();
        uiToVoices();
        m_voiceTable->selectRow(m_voiceTable->rowCount() - 1);
    });
    connect(dup, &QPushButton::clicked, this, [this, freeName] {
        const int r = m_voiceTable->currentRow();
        if (r < 0 || r >= m_voices.size())
            return;
        VoiceProfile p = m_voices[r];
        p.name = freeName(p.name);
        m_voices.append(p);
        voicesToUi();
        uiToVoices();
        m_voiceTable->selectRow(m_voiceTable->rowCount() - 1);
    });
    connect(del, &QPushButton::clicked, this, [this] {
        const int r = m_voiceTable->currentRow();
        if (r < 0 || r >= m_voices.size() ||
            QMessageBox::question(this, QStringLiteral("ลบเสียง"), QStringLiteral("ลบเสียง \"%1\"?").arg(m_voices[r].name)) != QMessageBox::Yes)
            return;
        const QString file = m_voices.takeAt(r).file;
        if (std::none_of(m_voices.begin(), m_voices.end(), [&file](const VoiceProfile &x) { return x.file == file; }))
            QFile::remove(voices::dir() + u'/' + file); // Hermes' own copy; the original stays
        voicesToUi();
        uiToVoices();
    });
    connect(hear, &QPushButton::clicked, this, [this] {
        const int r = std::max(0, m_voiceTable->currentRow());
        if (r >= m_voices.size()) {
            m_voiceStatus->setText(QStringLiteral("เพิ่มเสียงก่อน"));
            return;
        }
        uiToSettings();
        applySettings();
        m_voice->test(m_voices[r], QStringLiteral("ยันประตูไว้! อย่าให้พวกมันเข้ามาได้"));
    });
    connect(m_voiceTable, &QTableWidget::itemChanged, this, [this] {
        if (!m_loading)
            uiToVoices();
    });
    connect(m_voiceAhead, &QPushButton::clicked, this, [this] {
        if (m_voice->preparing()) {
            m_voice->stopPreparing();
            return;
        }
        uiToSettings();
        applySettings();
        uiToProfile();
        m_voice->setProfile(m_profile);
        QStringList names{m_profile.ctx.player};
        for (const auto &c : m_profile.ctx.characters)
            names << c.name;
        QList<Voice::Said> all;
        for (const auto &e : m_memory->entries()) {
            const textkey::Said s = e.sp.isEmpty() ? textkey::splitSpeaker(e.src, names) : textkey::Said{e.sp, e.src};
            all.append({e.sp.isEmpty() && !s.sp.isEmpty() ? textkey::dropName(e.th, s.text) : e.th, s.sp}); // "Mira: …" kept whole by older versions
        }
        m_voiceStatus->setText(all.isEmpty() ? QStringLiteral("คลังของเกมนี้ยังว่าง") : m_voices.isEmpty() ? QStringLiteral("เพิ่มเสียงก่อน") : QStringLiteral("มีเสียงครบแล้ว"));
        m_voice->prepare(all);
    });
    connect(m_voice, &Voice::prepared, this, [this](int done, int total) {
        m_voiceAhead->setText(total ? QStringLiteral("หยุดสร้างล่วงหน้า (%1 / %2)").arg(done).arg(total) : QStringLiteral("สร้างเสียงล่วงหน้าจากคลังของเกมนี้"));
    });
    connect(m_voice, &Voice::status, this, [this](const QString &s) {
        m_voiceStatus->setText(s);
        if (m_pipe->running())
            m_status->setText(s);
    });
    connect(m_voice, &Voice::play, this, &MainWindow::playVoice);
    auto *scroll = new QScrollArea;
    scroll->setWidget(inner);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    return scroll;
}

QString MainWindow::voiceRoot() const { return m_set.voiceRoot.isEmpty() ? VoiceSetup::defaultRoot() : m_set.voiceRoot; }

void MainWindow::voiceEngineToUi()
{
    const QString e = m_voiceEngine->currentData().toString();
    m_voiceOwnRow->setVisible(e == QStringLiteral("own"));
    m_voicePyRow->setEnabled(e == QStringLiteral("python"));
    m_voiceUrl->setEnabled(e != QStringLiteral("own"));
    const bool busy = m_voiceSetup->running(), in = VoiceSetup::installed(voiceRoot());
    m_voiceEngine->setEnabled(!busy);
    m_voiceInstall->setText(busy ? QStringLiteral("หยุดติดตั้ง") : in ? QStringLiteral("ติดตั้งแล้ว") : QStringLiteral("ติดตั้ง"));
    m_voiceInstall->setEnabled(busy || !in);
    m_voiceMove->setEnabled(!busy && !in);
    m_voiceRemove->setEnabled(!busy && QDir(voiceRoot()).exists());
    if (!busy)
        m_voiceEngineInfo->setText((in ? QStringLiteral("พร้อมใช้ อยู่ที่ %1") : QStringLiteral("ยังไม่ได้ติดตั้ง — จะเก็บทุกอย่างไว้ที่ %1 (ราว 20 GB ระหว่างติดตั้ง)")).arg(QDir::toNativeSeparators(voiceRoot())));
}

void MainWindow::voicesToUi()
{
    const bool was = m_loading;
    m_loading = true;
    m_voiceTable->setRowCount(0);
    for (const auto &p : m_voices) {
        const int r = m_voiceTable->rowCount();
        m_voiceTable->insertRow(r);
        m_voiceTable->setItem(r, 0, new QTableWidgetItem(p.name));
        m_voiceTable->setItem(r, 1, new QTableWidgetItem(p.gender));
        m_voiceTable->setItem(r, 2, new QTableWidgetItem(p.style));
    }
    fillVoices(m_voiceNoName, m_voices, QStringLiteral("เสียงแรกในตาราง"), m_set.voiceNoName);
    m_loading = was;
}

void MainWindow::uiToVoices()
{
    for (int r = 0; r < m_voiceTable->rowCount() && r < m_voices.size(); ++r) {
        VoiceProfile &p = m_voices[r];
        const QString name = cell(m_voiceTable, r, 0);
        const bool taken = std::any_of(m_voices.begin(), m_voices.end(), [&](const VoiceProfile &x) { return &x != &p && x.name == name; });
        if (name != p.name && !name.isEmpty() && name != QStringLiteral("-") && !taken) { // whoever has it keeps it under its new name
            for (int c = 0; c < m_chars->rowCount(); ++c)
                if (charVoice(m_chars, c) == p.name)
                    setCharVoice(c, name);
            if (m_set.voiceNoName == p.name)
                m_set.voiceNoName = name;
            p.name = name;
        }
        p.gender = cell(m_voiceTable, r, 1);
        p.style = cell(m_voiceTable, r, 2);
    }
    voices::save(m_voices);
    m_voice->setVoices(m_voices);
    for (int c = 0; c < m_chars->rowCount(); ++c)
        setCharVoice(c, charVoice(m_chars, c));
    fillVoices(m_voiceNoName, m_voices, QStringLiteral("เสียงแรกในตาราง"), m_set.voiceNoName);
    saveProfileSoon();
}

void MainWindow::playVoice(const QString &wav)
{
    if (!m_voicePlayer) {
        m_voicePlayer = new QMediaPlayer(this);
        m_voiceOut = new QAudioOutput(this);
        m_voiceOut->setVolume(float(m_set.voiceVolume) / 100.f);
        m_voicePlayer->setAudioOutput(m_voiceOut);
        connect(m_voicePlayer, &QMediaPlayer::mediaStatusChanged, this, [this](QMediaPlayer::MediaStatus s) {
            if (s == QMediaPlayer::EndOfMedia && !m_voiceNext.isEmpty())
                QTimer::singleShot(0, this, [this] { playVoice(std::exchange(m_voiceNext, QString())); });
        });
        connect(m_voicePlayer, &QMediaPlayer::errorOccurred, this, [this](QMediaPlayer::Error, const QString &e) { m_voiceStatus->setText(QStringLiteral("เล่นเสียงไม่ได้: ") + e); });
    }
    if (wav.isEmpty())
        return;
    if (!m_set.voiceCut && m_voicePlayer->playbackState() == QMediaPlayer::PlayingState) {
        m_voiceNext = wav; // only the newest waits
        return;
    }
    m_voiceNext.clear();
    m_voicePlayer->setSource({}); // the same file again starts over
    m_voicePlayer->setSource(QUrl::fromLocalFile(wav));
    m_voicePlayer->play();
}

// ------------------------------------------------------------------ look & reading

static void paintButton(QPushButton *b, const QColor &c)
{
    b->setStyleSheet(QStringLiteral("background:%1;min-width:60px;min-height:22px;border:1px solid #666").arg(c.name()));
    b->setProperty("color", c);
}

QWidget *MainWindow::buildLook()
{
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    auto *g = new QGroupBox(QStringLiteral("คำแปลบนจอ"));
    auto *f = new QFormLayout(g);
    m_font = new QFontComboBox;
    m_fontPx = new QSpinBox;
    m_fontPx->setRange(12, 120);
    m_fontPx->setSuffix(QStringLiteral(" px"));
    m_color = new QPushButton;
    m_outline = new QPushButton;
    m_bg = new QSpinBox;
    m_bg->setRange(0, 100);
    m_bg->setSuffix(QStringLiteral(" %"));
    m_place = new QComboBox;
    m_place->addItem(QStringLiteral("ใต้ซับเดิม"), QStringLiteral("below"));
    m_place->addItem(QStringLiteral("เหนือซับเดิม"), QStringLiteral("above"));
    m_place->addItem(QStringLiteral("ทับซับเดิม (บังของเดิม)"), QStringLiteral("cover"));
    m_place->addItem(QStringLiteral("ที่ที่เลือกเอง (ต่อเกม — ปุ่ม \"เลือกที่วางคำแปล\")"), QStringLiteral("custom"));
    m_showEn = new QCheckBox(QStringLiteral("แสดงภาษาอังกฤษที่อ่านได้ด้วย (ตัวเล็ก)"));
    f->addRow(QStringLiteral("ฟอนต์"), m_font);
    f->addRow(QStringLiteral("ขนาด"), m_fontPx);
    f->addRow(QStringLiteral("สีตัวอักษร"), m_color);
    f->addRow(QStringLiteral("สีขอบ"), m_outline);
    f->addRow(QStringLiteral("พื้นหลังทึบ"), m_bg);
    f->addRow(QStringLiteral("ตำแหน่ง"), m_place);
    f->addRow(m_showEn);
    m_checkUpd = new QCheckBox(QStringLiteral("เช็กเวอร์ชันใหม่ตอนเปิดโปรแกรม (ถาม GitHub ครั้งเดียว ไม่โหลดอะไรเอง)"));
    v->addWidget(g);
    auto *r = new QGroupBox(QStringLiteral("การอ่าน"));
    auto *rf = new QFormLayout(r);
    m_stable = new QSpinBox;
    m_stable->setRange(20, 1000);
    m_stable->setSuffix(QStringLiteral(" ms"));
    m_maxWait = new QSpinBox;
    m_maxWait->setRange(50, 3000);
    m_maxWait->setSuffix(QStringLiteral(" ms"));
    m_hold = new QSpinBox;
    m_hold->setRange(0, 5000);
    m_hold->setSuffix(QStringLiteral(" ms"));
    m_ocrScale = new QDoubleSpinBox;
    m_ocrScale->setRange(1, 4);
    m_ocrScale->setSingleStep(0.25);
    m_ocrScale->setSuffix(QStringLiteral(" เท่า"));
    m_history = new QSpinBox;
    m_history->setRange(0, 100);
    m_history->setSuffix(QStringLiteral(" บรรทัด"));
    m_packsUrl = new QLineEdit;
    rf->addRow(QStringLiteral("ภาพนิ่งนานเท่านี้แล้วอ่าน"), m_stable);
    rf->addRow(QStringLiteral("ภาพขยับตลอด (มีวิดีโอข้างหลัง): อ่านทุก"), m_maxWait);
    rf->addRow(QStringLiteral("ซับเดิมหายไปนานเท่านี้ คำแปลหายตาม"), m_hold);
    rf->addRow(QStringLiteral("ขยายภาพก่อนอ่าน (ตัวเล็ก = ขยายมาก)"), m_ocrScale);
    rf->addRow(QStringLiteral("บรรทัดก่อนหน้าที่ส่งไปเป็นบริบท"), m_history);
    rf->addRow(QStringLiteral("ที่อยู่คลังคำแปล (packs)"), m_packsUrl);
    rf->addRow(m_checkUpd);
    v->addWidget(r);

    auto *perf = new QGroupBox(QStringLiteral("ลดการกระตุก (เกม / วิดีโอที่เล่นอยู่)"));
    auto *pf = new QFormLayout(perf);
    m_capFps = new QSpinBox;
    m_capFps->setRange(0, 240);
    m_capFps->setSuffix(QStringLiteral(" ครั้ง/วินาที"));
    m_capFps->setSpecialValueText(QStringLiteral("ทุกเฟรม (แบบเดิม)"));
    m_capLow = new QCheckBox(QStringLiteral("จับภาพด้วย priority ปกติ ไม่แย่ง CPU เกม (มีผลตอนกดเริ่มใหม่)"));
    m_capRelease = new QCheckBox(QStringLiteral("คืนภาพหน้าจอให้ Windows ก่อนอ่าน ไม่ให้ CPU นั่งรอการ์ดจอ"));
    m_topmost = new QComboBox;
    m_topmost->addItem(QStringLiteral("เฉพาะตอนมีหน้าต่างอื่นมาทับ"), QStringLiteral("covered"));
    m_topmost->addItem(QStringLiteral("ทุก 1 วินาที (แบบเดิม)"), QStringLiteral("always"));
    m_topmost->addItem(QStringLiteral("ไม่ดัน"), QStringLiteral("off"));
    m_ovFps = new QSpinBox;
    m_ovFps->setRange(0, 120);
    m_ovFps->setSuffix(QStringLiteral(" ครั้ง/วินาที"));
    m_ovFps->setSpecialValueText(QStringLiteral("ทุกคำ (แบบเดิม)"));
    pf->addRow(QStringLiteral("จับภาพจอสูงสุด"), m_capFps);
    pf->addRow(m_capLow);
    pf->addRow(m_capRelease);
    pf->addRow(QStringLiteral("ดันคำแปลขึ้นบนสุด"), m_topmost);
    pf->addRow(QStringLiteral("วาดคำแปลใหม่ขณะคำกำลังมา สูงสุด"), m_ovFps);
    pf->addRow(note(QStringLiteral("ค่าเริ่ม 30 / ปกติ / คืนก่อน / เมื่อโดนทับ / 20 — ตั้งทุกช่องเป็น \"แบบเดิม\" = เหมือน 0.2.0. "
                                   "ตอนคำแปลขึ้น Windows ต้องผสมภาพหน้าต่างคำแปลกับเกม (overlay ทุกตัวเป็นแบบนี้); ตอนไม่มีซับ หน้าต่างคำแปลถูกซ่อนจริง")));
    v->addWidget(perf);
    v->addStretch();
    for (QPushButton *b : {m_color, m_outline})
        connect(b, &QPushButton::clicked, this, [this, b] {
            const QColor c = QColorDialog::getColor(b->property("color").value<QColor>(), this);
            if (c.isValid()) {
                paintButton(b, c);
                uiToSettings();
                applySettings();
            }
        });
    auto changed = [this] {
        if (!m_loading) {
            uiToSettings();
            applySettings();
        }
    };
    connect(m_font, &QFontComboBox::currentFontChanged, this, changed);
    for (QSpinBox *s : {m_fontPx, m_bg, m_stable, m_maxWait, m_hold, m_history})
        connect(s, &QSpinBox::valueChanged, this, changed);
    connect(m_ocrScale, &QDoubleSpinBox::valueChanged, this, changed);
    connect(m_place, &QComboBox::currentIndexChanged, this, changed);
    connect(m_showEn, &QCheckBox::toggled, this, changed);
    connect(m_checkUpd, &QCheckBox::toggled, this, changed);
    for (QCheckBox *c : {m_capLow, m_capRelease})
        connect(c, &QCheckBox::toggled, this, changed);
    for (QSpinBox *s : {m_capFps, m_ovFps})
        connect(s, &QSpinBox::valueChanged, this, changed);
    connect(m_topmost, &QComboBox::currentIndexChanged, this, changed);
    connect(m_packsUrl, &QLineEdit::editingFinished, this, changed);
    return w;
}

// ------------------------------------------------------------------ history

QWidget *MainWindow::buildHistory()
{
    auto *w = new QWidget;
    auto *v = new QVBoxLayout(w);
    v->addWidget(note(QStringLiteral("ดับเบิลคลิกคำแปลเพื่อแก้ — คำแปลที่คนแก้จะเก็บในคลังเป็นแบบดีที่สุด และใช้แทนครั้งต่อไป")));
    m_hist = new QTableWidget(0, 6);
    m_hist->setHorizontalHeaderLabels(
        {QStringLiteral("เวลา"), QStringLiteral("คนพูด"), QStringLiteral("อังกฤษ"), QStringLiteral("ไทย"), QStringLiteral("โดย"), QStringLiteral("ใช้เวลา")});
    m_hist->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_hist->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    m_hist->verticalHeader()->hide();
    m_hist->setWordWrap(true);
    v->addWidget(m_hist);
    connect(m_hist, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *it) {
        if (m_loading || it->column() != 3)
            return;
        m_pipe->edit(it->data(Qt::UserRole).toLongLong(), it->text());
    });
    return w;
}

void MainWindow::addHistoryRow(const Line &l)
{
    m_loading = true;
    int row = -1;
    for (int r = m_hist->rowCount() - 1; r >= 0 && r >= m_hist->rowCount() - 50; --r)
        if (m_hist->item(r, 3) && m_hist->item(r, 3)->data(Qt::UserRole).toLongLong() == l.id) {
            row = r;
            break;
        }
    if (row < 0) {
        row = m_hist->rowCount();
        m_hist->insertRow(row);
        if (m_hist->rowCount() > 1000)
            m_hist->removeRow(0), --row;
    }
    auto ro = [](const QString &t) {
        auto *i = new QTableWidgetItem(t);
        i->setFlags(i->flags() & ~Qt::ItemIsEditable);
        return i;
    };
    m_hist->setItem(row, 0, ro(QDateTime::fromMSecsSinceEpoch(l.at).toString(QStringLiteral("HH:mm:ss"))));
    m_hist->setItem(row, 1, ro(l.sp));
    m_hist->setItem(row, 2, ro(l.src));
    auto *th = new QTableWidgetItem(l.th);
    th->setData(Qt::UserRole, l.id);
    m_hist->setItem(row, 3, th);
    m_hist->setItem(row, 4, ro(l.kind.startsWith(QStringLiteral("memory")) ? QStringLiteral("คลัง (%1)").arg(l.kind.mid(8)) : l.by.isEmpty() ? l.kind : l.by));
    m_hist->setItem(row, 5, ro(l.doneMs < 0 ? QString() : QStringLiteral("%1 ms").arg(l.doneMs + l.ocrMs, 0, 'f', 0)));
    m_hist->scrollToBottom();
    m_loading = false;
}

// ------------------------------------------------------------------ profiles & settings

void MainWindow::loadProfiles(const QString &select)
{
    QStringList slugs = store::profiles();
    if (slugs.isEmpty()) {
        Profile p;
        p.name = QStringLiteral("My game");
        p.ctx.name = p.name;
        store::saveProfile(p);
        slugs = store::profiles();
    }
    m_loading = true;
    m_profiles->clear();
    for (const QString &s : slugs)
        m_profiles->addItem(store::loadProfile(s).name, s);
    int at = m_profiles->findData(select);
    m_profiles->setCurrentIndex(at >= 0 ? at : 0);
    m_loading = false;
    switchProfile(m_profiles->currentData().toString());
}

void MainWindow::switchProfile(const QString &slug)
{
    if (slug.isEmpty())
        return;
    if (!m_profile.name.isEmpty() && m_saveTimer.isActive()) {
        m_saveTimer.stop();
        uiToProfile();
        store::saveProfile(m_profile);
    }
    m_profile = store::loadProfile(slug);
    m_profile.ctx.name = m_profile.name;
    m_set.lastProfile = slug;
    m_set.save();
    profileToUi();
    m_pipe->setProfile(m_profile);
    m_voice->setProfile(m_profile);
    updateMemoryInfo();
    if (m_pipe->running() && !sourceIsDevice())
        m_overlay->setArea(chosenScreen(), m_profile.dialogue, m_profile.output);
}

void MainWindow::profileToUi()
{
    m_loading = true;
    const int at = m_sources->findData(m_profile.source);
    if (at >= 0)
        m_sources->setCurrentIndex(at);
    m_player->setText(m_profile.ctx.player);
    m_exes->setText(m_profile.exes.join(QStringLiteral(", ")));
    m_summary->setPlainText(m_profile.ctx.summary);
    m_notes->setPlainText(m_profile.ctx.notes);
    m_chars->setRowCount(0);
    for (const auto &c : m_profile.ctx.characters) {
        const int r = m_chars->rowCount();
        m_chars->insertRow(r);
        m_chars->setItem(r, 0, new QTableWidgetItem(c.name));
        m_chars->setItem(r, 1, new QTableWidgetItem(c.gender));
        setCharVoice(r, c.voice);
        m_chars->setItem(r, 3, new QTableWidgetItem(c.notes));
    }
    m_gloss->setRowCount(0);
    for (const auto &g : m_profile.ctx.glossary) {
        const int r = m_gloss->rowCount();
        m_gloss->insertRow(r);
        m_gloss->setItem(r, 0, new QTableWidgetItem(g.first));
        m_gloss->setItem(r, 1, new QTableWidgetItem(g.second));
    }
    m_areasInfo->setText(m_profile.dialogue.isEmpty() ? QStringLiteral("ยังไม่ได้เลือกพื้นที่ซับ — กด \"เลือกพื้นที่ซับ\"")
                                                      : QStringLiteral("พื้นที่ซับ: %1%2")
                                                            .arg(rectText(m_profile.dialogue))
                                                            .arg(m_profile.output.isEmpty() ? QStringLiteral(" · คำแปล: วางอัตโนมัติ")
                                                                                            : QStringLiteral(" · คำแปล: ") + rectText(m_profile.output)));
    m_loading = false;
    if (m_pipe->running())
        m_pipe->setProfile(m_profile);
    if (m_device) {
        m_device->setAreas({m_profile.dialogue});
        m_device->setOutput(m_profile.output);
    }
    if (m_pipe->running() && !sourceIsDevice())
        m_overlay->setArea(chosenScreen(), m_profile.dialogue, m_profile.output);
}

void MainWindow::uiToProfile()
{
    m_profile.source = m_sources->currentData().toString();
    m_profile.ctx.player = m_player->text().trimmed();
    m_profile.exes.clear();
    for (const QString &e : m_exes->text().split(u',', Qt::SkipEmptyParts))
        if (!e.trimmed().isEmpty())
            m_profile.exes << e.trimmed();
    m_profile.ctx.summary = m_summary->toPlainText();
    m_profile.ctx.notes = m_notes->toPlainText();
    m_profile.ctx.characters.clear();
    for (int r = 0; r < m_chars->rowCount(); ++r)
        if (!cell(m_chars, r, 0).isEmpty())
            m_profile.ctx.characters.append({cell(m_chars, r, 0), cell(m_chars, r, 1), cell(m_chars, r, 3), charVoice(m_chars, r)});
    m_profile.ctx.glossary.clear();
    for (int r = 0; r < m_gloss->rowCount(); ++r)
        if (!cell(m_gloss, r, 0).isEmpty())
            m_profile.ctx.glossary.append({cell(m_gloss, r, 0), cell(m_gloss, r, 1)});
    m_profile.ctx.name = m_profile.name;
}

void MainWindow::saveProfileSoon()
{
    if (!m_loading)
        m_saveTimer.start();
}

void MainWindow::settingsToUi()
{
    m_loading = true;
    showTranslator(m_fastUi, m_set.fast);
    showTranslator(m_refineUi, m_set.refine);
    m_eager->setChecked(m_set.eager);
    m_useMemory->setChecked(m_set.useMemory);
    m_fuzzy->setValue(m_set.fuzzyMin);
    m_font->setCurrentFont(QFont(m_set.font));
    m_fontPx->setValue(m_set.fontPx);
    paintButton(m_color, m_set.color);
    paintButton(m_outline, m_set.outline);
    m_bg->setValue(m_set.bgOpacity);
    const int pi = m_place->findData(m_set.place);
    m_place->setCurrentIndex(pi >= 0 ? pi : 0);
    m_showEn->setChecked(m_set.showEnglish);
    m_checkUpd->setChecked(m_set.checkUpdates);
    m_capFps->setValue(m_set.captureFps);
    m_capLow->setChecked(m_set.captureLowPriority);
    m_capRelease->setChecked(m_set.captureReleaseFirst);
    m_topmost->setCurrentIndex(std::max(0, m_topmost->findData(m_set.topmost)));
    m_ovFps->setValue(m_set.overlayFps);
    m_stable->setValue(m_set.stableMs);
    m_maxWait->setValue(m_set.maxWaitMs);
    m_hold->setValue(m_set.holdMs);
    m_ocrScale->setValue(m_set.ocrScale);
    m_history->setValue(m_set.historyLines);
    m_packsUrl->setText(m_set.packsUrl);
    m_voiceOn->setChecked(m_set.voiceOn);
    m_voiceCut->setChecked(m_set.voiceCut);
    m_voiceEngine->setCurrentIndex(std::max(0, m_voiceEngine->findData(m_set.voiceEngine)));
    m_voicePython->setText(m_set.voicePython);
    m_voiceUrl->setText(m_set.voiceUrl);
    m_voiceVolume->setValue(m_set.voiceVolume);
    voicesToUi();
    voiceEngineToUi();
    m_loading = false;
}

void MainWindow::uiToSettings()
{
    readTranslator(m_fastUi, m_set.fast);
    readTranslator(m_refineUi, m_set.refine);
    m_set.eager = m_eager->isChecked();
    m_set.useMemory = m_useMemory->isChecked();
    m_set.fuzzyMin = m_fuzzy->value();
    m_set.font = m_font->currentFont().family();
    m_set.fontPx = m_fontPx->value();
    m_set.color = m_color->property("color").value<QColor>();
    m_set.outline = m_outline->property("color").value<QColor>();
    m_set.bgOpacity = m_bg->value();
    m_set.place = m_place->currentData().toString();
    m_set.showEnglish = m_showEn->isChecked();
    m_set.checkUpdates = m_checkUpd->isChecked();
    m_set.captureFps = m_capFps->value();
    m_set.captureLowPriority = m_capLow->isChecked();
    m_set.captureReleaseFirst = m_capRelease->isChecked();
    m_set.topmost = m_topmost->currentData().toString();
    m_set.overlayFps = m_ovFps->value();
    m_set.stableMs = m_stable->value();
    m_set.maxWaitMs = m_maxWait->value();
    m_set.holdMs = m_hold->value();
    m_set.ocrScale = m_ocrScale->value();
    m_set.historyLines = m_history->value();
    m_set.packsUrl = m_packsUrl->text().trimmed();
    m_set.voiceOn = m_voiceOn->isChecked();
    m_set.voiceCut = m_voiceCut->isChecked();
    m_set.voiceEngine = m_voiceEngine->currentData().toString();
    m_set.voicePython = m_voicePython->text().trimmed();
    m_set.voiceUrl = m_voiceUrl->text().trimmed();
    while (m_set.voiceUrl.endsWith(u'/'))
        m_set.voiceUrl.chop(1);
    m_set.voiceNoName = m_voiceNoName->currentData().toString();
    m_set.voiceVolume = m_voiceVolume->value();
}

void MainWindow::applySettings()
{
    m_set.save();
    m_pipe->setSettings(m_set);
    m_voice->setSettings(m_set);
    if (m_voiceOut)
        m_voiceOut->setVolume(float(m_set.voiceVolume) / 100.f);
    m_overlay->setLook(SubtitleLook::from(m_set), m_set.place);
    m_overlay->setTopmostMode(m_set.topmost);
    m_overlay->setMaxRedraws(m_set.overlayFps);
    if (m_source)
        m_source->setOptions(captureOptions());
    if (m_device)
        m_device->setLook(SubtitleLook::from(m_set), m_set.place);
}

CaptureOptions MainWindow::captureOptions() const
{
    CaptureOptions o;
    o.fps = m_set.captureFps;
    o.lowPriority = m_set.captureLowPriority;
    o.releaseFirst = m_set.captureReleaseFirst;
    return o;
}

void MainWindow::registerHotkeys()
{
    QStringList taken;
    const struct {
        int id;
        const char *keys;
    } keys[] = {{kToggle, "Ctrl+Alt+T"}, {kAgain, "Ctrl+Alt+R"}, {kPick, "Ctrl+Alt+A"}, {kStartStop, "Ctrl+Alt+S"}};
    for (const auto &k : keys)
        if (!m_keys->add(k.id, QKeySequence(QString::fromLatin1(k.keys))))
            taken << QString::fromLatin1(k.keys);
#ifdef _WIN32
    if (!taken.isEmpty())
        m_status->setText(QStringLiteral("ปุ่มลัดที่โปรแกรมอื่นใช้อยู่: ") + taken.join(QStringLiteral(", ")));
#endif
}

void MainWindow::checkForeground()
{
    const QString exe = Hotkeys::foregroundExe();
    if (exe.isEmpty())
        return;
    for (const QString &slug : store::profiles()) {
        if (slug == m_profile.slug())
            continue;
        const Profile p = store::loadProfile(slug);
        for (const QString &e : p.exes)
            if (e.compare(exe, Qt::CaseInsensitive) == 0) {
                const int at = m_profiles->findData(slug);
                if (at >= 0) {
                    m_profiles->setCurrentIndex(at);
                    m_status->setText(QStringLiteral("เปลี่ยนเป็น %1 (%2 อยู่หน้าจอ)").arg(p.name, exe));
                }
                return;
            }
    }
}
