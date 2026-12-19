// Hermes — realtime translation of on-screen subtitles and game dialogue (English → Thai).
#include "config.h"
#include "mainwindow.h"
#include "memory.h"

#include <QApplication>
#include <QDateTime>
#include <QFile>
#include <QMessageBox>
#include <QMutex>
#include <QPalette>
#include <QStyleFactory>
#include <QTabWidget>
#include <QTimer>

static QFile *g_log = nullptr;
static QMutex g_logMutex;

static void logHandler(QtMsgType t, const QMessageLogContext &, const QString &msg)
{
    static const char *kinds[] = {"debug", "warn", "crit", "fatal", "info"};
    const QByteArray line = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss.zzz")).toUtf8() + ' ' + kinds[std::min<int>(t, 4)] + ' ' +
                            msg.toUtf8() + '\n';
    QMutexLocker l(&g_logMutex);
    if (g_log) {
        g_log->write(line);
        g_log->flush();
    }
    fwrite(line.constData(), 1, size_t(line.size()), stderr);
}

static void darkTheme(QApplication &app)
{
    app.setStyle(QStyleFactory::create(QStringLiteral("Fusion")));
    QPalette p;
    const QColor bg(0x17, 0x1a, 0x1f), base(0x20, 0x24, 0x2b), text(0xe6, 0xe8, 0xeb), gold(0xf2, 0xc1, 0x4e);
    p.setColor(QPalette::Window, bg);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, base);
    p.setColor(QPalette::AlternateBase, bg);
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, QColor(0x2a, 0x2f, 0x37));
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::Highlight, gold);
    p.setColor(QPalette::HighlightedText, Qt::black);
    p.setColor(QPalette::ToolTipBase, base);
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::PlaceholderText, QColor(0x80, 0x88, 0x92));
    p.setColor(QPalette::Disabled, QPalette::Text, QColor(0x70, 0x76, 0x80));
    p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x70, 0x76, 0x80));
    app.setPalette(p);
}

int main(int argc, char **argv)
{
    QApplication::setHighDpiScaleFactorRoundingPolicy(Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("un4ckn0wl3z"));
    QApplication::setApplicationName(QStringLiteral("Hermes"));
    QApplication::setApplicationVersion(QStringLiteral(HERMES_VERSION));
    QFile log(store::dir() + QStringLiteral("/hermes.log"));
    if (log.open(QIODevice::WriteOnly | QIODevice::Truncate))
        g_log = &log;
    qInstallMessageHandler(logHandler);
    qInfo("Hermes %s, data in %s", HERMES_VERSION, qPrintable(store::dir()));
    darkTheme(app);

    Memory memory;
    QString err;
    if (!memory.open(store::dir() + QStringLiteral("/memory.db"), &err)) {
        QMessageBox::critical(nullptr, QStringLiteral("Hermes"), QStringLiteral("เปิดคลังคำแปลไม่ได้: ") + err);
        return 1;
    }
    MainWindow w(&memory);
    w.show();
    // for checking the look: each tab saved as a picture, then out
    if (const QString shots = qEnvironmentVariable("HERMES_SHOTS"); !shots.isEmpty())
        QTimer::singleShot(800, &w, [&w, shots] {
            auto *tabs = w.findChild<QTabWidget *>();
            for (int i = 0; tabs && i < tabs->count(); ++i) {
                tabs->setCurrentIndex(i);
                QApplication::processEvents();
                w.grab().save(QStringLiteral("%1/tab%2.png").arg(shots).arg(i));
            }
            QApplication::quit();
        });
    const int rc = app.exec();
    qInstallMessageHandler(nullptr);
    g_log = nullptr;
    return rc;
}
