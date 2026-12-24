#include "voicesetup.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QStorageInfo>

#ifdef _WIN32
static const QString kExe = QStringLiteral(".exe");
#else
static const QString kExe;
#endif

static const char kReady[] = "ready-1"; // another number: what's installed is too old for this Hermes

VoiceSetup::Parts::Parts()
{
    // from uv's own releases, checked against the sums below
    const QString at = QStringLiteral("https://github.com/astral-sh/uv/releases/download/0.14.0/");
#ifdef _WIN32
    uvUrl = at + QStringLiteral("uv-x86_64-pc-windows-msvc.zip");
    uvSha256 = QStringLiteral("4599e5fcab7f4eb1c1524c2ead0a95f825971b5d32015cdc22477193b4b7e27f");
#else
    uvUrl = at + QStringLiteral("uv-x86_64-unknown-linux-gnu.tar.gz");
    uvSha256 = QStringLiteral("5ef099434875a9c9178db4c6d058b829f9b0619aaf9258ee38dec848acc216b9");
#endif
}

VoiceSetup::VoiceSetup(QNetworkAccessManager *net, const Parts &parts, QObject *parent) : QObject(parent), m_net(net), m_parts(parts)
{
    m_tell.setInterval(1000);
    connect(&m_tell, &QTimer::timeout, this, [this] {
        const qint64 s = m_clock.elapsed() / 1000;
        emit progress(QStringLiteral("%1 (%2:%3)%4").arg(m_label).arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0')).arg(m_last.isEmpty() ? QString() : QStringLiteral(" · ") + m_last.left(120)));
    });
}

VoiceSetup::~VoiceSetup()
{
    disconnect(this, nullptr, nullptr, nullptr);
    cancel();
}

QString VoiceSetup::defaultRoot()
{
    if (const QString h = qEnvironmentVariable("HERMES_HOME"); !h.isEmpty())
        return h + QStringLiteral("/voice-engine");
    // Local, not Roaming: many GB that belong to this PC
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + QStringLiteral("/voice-engine");
}

bool VoiceSetup::installed(const QString &root) { return QFile::exists(root + u'/' + QLatin1String(kReady)) && QFile::exists(python(root)); }

QString VoiceSetup::python(const QString &root)
{
#ifdef _WIN32
    return root + QStringLiteral("/env/Scripts/python.exe");
#else
    return root + QStringLiteral("/env/bin/python");
#endif
}

QProcessEnvironment VoiceSetup::environment(const QString &root)
{
    QProcessEnvironment e = QProcessEnvironment::systemEnvironment();
    for (const QString &k : e.keys())
        for (const char *p : {"PYTHON", "PIP_", "UV_", "CONDA", "VIRTUAL_ENV", "HF_", "HUGGINGFACE", "TRANSFORMERS_", "TORCH_", "MODELSCOPE_"})
            if (k.startsWith(QLatin1String(p), Qt::CaseInsensitive)) {
                e.remove(k);
                break;
            }
    auto in = [&](const char *k, const char *folder) { e.insert(QLatin1String(k), QDir::toNativeSeparators(root + QLatin1String(folder))); };
    in("UV_PYTHON_INSTALL_DIR", "/python");
    in("UV_CACHE_DIR", "/cache");
    in("HF_HOME", "/models");
    in("TORCH_HOME", "/models/torch");
    in("MODELSCOPE_CACHE", "/models/modelscope");
    for (const auto &[k, v] : {std::pair("UV_NO_CONFIG", "1"), {"UV_MANAGED_PYTHON", "1"}, {"UV_PYTHON_INSTALL_REGISTRY", "0"}, {"UV_PYTHON_INSTALL_BIN", "0"},
                               {"UV_NO_PROGRESS", "1"}, {"PYTHONNOUSERSITE", "1"}, {"PYTHONUTF8", "1"}, {"HF_HUB_DISABLE_SYMLINKS_WARNING", "1"}, {"HF_HUB_DISABLE_TELEMETRY", "1"}})
        e.insert(QLatin1String(k), QLatin1String(v));
    return e;
}

void VoiceSetup::start(const QString &root)
{
    if (running())
        return;
    m_root = QDir::cleanPath(root);
    if (!QDir().mkpath(m_root + QStringLiteral("/uv"))) {
        emit finished(false, QStringLiteral("สร้างโฟลเดอร์ไม่ได้: ") + m_root);
        return;
    }
    // what a stopped one has already fetched counts (roughly: once Python is in, half may be there)
    const qint64 need = QFile::exists(python(m_root)) ? m_parts.needBytes / 2 : m_parts.needBytes, free = QStorageInfo(m_root).bytesAvailable();
    if (free >= 0 && free < need) {
        emit finished(false, QStringLiteral("ที่ว่างไม่พอ: ต้องมีราว %1 GB เหลือ %2 GB — เลือกที่เก็บอื่น").arg(need >> 30).arg(free >> 30));
        return;
    }
    QFile::remove(m_root + u'/' + QLatin1String(kReady));
    m_clock.start();
    m_tell.start();
    step(0);
}

void VoiceSetup::step(int n)
{
    static const int kSteps = 6;
    m_step = n;
    m_last.clear();
    auto label = [&](const QString &s) {
        m_label = QStringLiteral("%1/%2 %3").arg(n + 1).arg(kSteps).arg(s);
        emit progress(m_label);
    };
    const QString uv = m_root + QStringLiteral("/uv/uv") + kExe, py = python(m_root);
    switch (n) {
    case 0:
        label(QStringLiteral("ตัวติดตั้ง (uv)"));
        if (QFile::exists(uv))
            step(1);
        else
            download();
        return;
    case 1: { // tar comes with Windows 10 and later, and opens zips too
        label(QStringLiteral("แตกไฟล์"));
        if (QFile::exists(uv)) {
            step(2);
            return;
        }
#ifdef _WIN32
        run(qEnvironmentVariable("SystemRoot", QStringLiteral("C:\\Windows")) + QStringLiteral("\\System32\\tar.exe"), {"-xf", "download", "uv.exe"});
#else
        run(QStringLiteral("tar"), {"-xf", "download", "--strip-components=1"});
#endif
        return;
    }
    case 2:
        label(QStringLiteral("Python 3.12 ของ Hermes"));
        if (QFile::exists(py))
            step(3);
        else
            run(uv, {"venv", "--clear", "--python", "3.12", m_root + QStringLiteral("/env")});
        return;
    case 3:
        label(QStringLiteral("PyTorch (ราว 3 GB)"));
        run(uv, QStringList{"pip", "install", "--python", py, "--index-url", m_parts.torchIndex} + m_parts.torch);
        return;
    case 4:
        label(QStringLiteral("VoxCPM"));
        run(uv, QStringList{"pip", "install", "--python", py} + m_parts.packages); // torch from the step before stays
        return;
    case 5:
        label(QStringLiteral("โมเดลเสียง (หลาย GB)"));
        if (m_parts.model.isEmpty())
            step(6);
        else
            run(py, {"-c", "import sys; from huggingface_hub import snapshot_download; snapshot_download(sys.argv[1])", m_parts.model});
        return;
    default: {
        QDir(m_root + QStringLiteral("/cache")).removeRecursively(); // the packages are in place
        QSaveFile f(m_root + u'/' + QLatin1String(kReady));
        const bool ok = f.open(QIODevice::WriteOnly) && f.write("Hermes") > 0 && f.commit();
        end(ok, ok ? QString() : QStringLiteral("เขียนไฟล์ไม่ได้: ") + m_root);
    }
    }
}

void VoiceSetup::download()
{
    QNetworkRequest q{QUrl(m_parts.uvUrl)};
    q.setTransferTimeout(30000);
    QNetworkReply *r = m_net->get(q);
    m_reply = r;
    connect(r, &QNetworkReply::downloadProgress, this, [this](qint64 got, qint64 all) {
        if (all > 0)
            m_last = QStringLiteral("%1 / %2 MB").arg(got >> 20).arg(all >> 20);
    });
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        if (r != m_reply)
            return;
        m_reply = nullptr;
        if (r->error() != QNetworkReply::NoError) {
            end(false, QStringLiteral("โหลดไม่ได้: ") + r->errorString());
            return;
        }
        const QByteArray d = r->readAll();
        if (QCryptographicHash::hash(d, QCryptographicHash::Sha256).toHex() != m_parts.uvSha256.toLatin1()) {
            end(false, QStringLiteral("ไฟล์ที่โหลดมาไม่ตรงกับต้นฉบับ (sha256) — ไม่ใช้"));
            return;
        }
        QSaveFile f(m_root + QStringLiteral("/uv/download"));
        if (!f.open(QIODevice::WriteOnly) || f.write(d) != d.size() || !f.commit()) {
            end(false, QStringLiteral("เขียนไฟล์ไม่ได้: ") + m_root);
            return;
        }
        step(1);
    });
}

void VoiceSetup::run(const QString &program, const QStringList &args)
{
    auto *p = new QProcess(this);
    m_proc = p;
    p->setProcessEnvironment(environment(m_root));
    p->setProcessChannelMode(QProcess::MergedChannels);
    p->setWorkingDirectory(m_step == 1 ? m_root + QStringLiteral("/uv") : m_root); // tar: no folder names it may not read (Thai)
    auto *log = new QFile(m_root + QStringLiteral("/setup.log"), p);
    log->open(m_step <= 1 ? QIODevice::WriteOnly | QIODevice::Truncate : QIODevice::WriteOnly | QIODevice::Append);
    log->write("\n$ " + program.toUtf8() + ' ' + args.join(u' ').toUtf8() + '\n');
    connect(p, &QProcess::readyRead, this, [this, p, log] {
        const QByteArray d = p->readAll();
        log->write(d);
        log->flush();
        static const QRegularExpression cut(QStringLiteral("[\\r\\n]+"));
        const QStringList l = QString::fromUtf8(d).split(cut, Qt::SkipEmptyParts);
        if (!l.isEmpty() && !l.last().trimmed().isEmpty())
            m_last = l.last().trimmed();
    });
    connect(p, &QProcess::errorOccurred, this, [this, p](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || p != m_proc)
            return;
        m_proc = nullptr;
        p->deleteLater();
        end(false, QStringLiteral("เปิดไม่ได้: ") + p->program());
    });
    connect(p, &QProcess::finished, this, [this, p](int code, QProcess::ExitStatus st) {
        p->deleteLater();
        if (p != m_proc)
            return;
        m_proc = nullptr;
        if (code || st != QProcess::NormalExit) {
            end(false, QStringLiteral("%1 ไม่สำเร็จ: %2 — รายละเอียดใน %3/setup.log (กดติดตั้งอีกครั้งเพื่อทำต่อ)").arg(m_label, m_last.left(200), m_root));
            return;
        }
        step(m_step + 1);
    });
    p->start(program, args);
}

void VoiceSetup::cancel()
{
    if (!running())
        return;
    if (QNetworkReply *r = m_reply) {
        m_reply = nullptr;
        r->abort();
    }
    if (QProcess *p = m_proc) {
        m_proc = nullptr;
        p->kill();
        p->waitForFinished(3000);
        p->deleteLater();
    }
    end(false, {});
}

void VoiceSetup::end(bool ok, const QString &why)
{
    m_step = -1;
    m_tell.stop();
    emit finished(ok, why);
}

bool VoiceSetup::remove(const QString &root)
{
    if (root.isEmpty())
        return false;
    bool ok = true;
    for (const char *d : {"/uv", "/python", "/env", "/models", "/cache"})
        ok = QDir(root + QLatin1String(d)).removeRecursively() && ok;
    QFile::remove(root + u'/' + QLatin1String(kReady));
    QFile::remove(root + QStringLiteral("/setup.log"));
    QDir().rmdir(root); // only if nothing else is in it
    return ok;
}
