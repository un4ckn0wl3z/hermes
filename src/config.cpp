#include "config.h"
#include "memory.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>

QString Profile::slug() const { return Memory::slug(name); }

static QJsonObject rectJson(const QRect &r) { return QJsonObject{{"x", r.x()}, {"y", r.y()}, {"w", r.width()}, {"h", r.height()}}; }
static QRect rectFrom(const QJsonObject &o) { return QRect(o["x"].toInt(), o["y"].toInt(), o["w"].toInt(), o["h"].toInt()); }

QJsonObject Profile::toJson() const
{
    QJsonArray chars, gloss;
    for (const auto &c : ctx.characters)
        chars.append(QJsonObject{{"name", c.name}, {"gender", c.gender}, {"notes", c.notes}, {"voice", c.voice}});
    for (const auto &g : ctx.glossary)
        gloss.append(QJsonObject{{"en", g.first}, {"th", g.second}});
    return QJsonObject{{"name", name},
                       {"source", source},
                       {"dialogue", rectJson(dialogue)},
                       {"output", rectJson(output)},
                       {"exes", QJsonArray::fromStringList(exes)},
                       {"player", ctx.player},
                       {"summary", ctx.summary},
                       {"notes", ctx.notes},
                       {"characters", chars},
                       {"glossary", gloss}};
}

Profile Profile::fromJson(const QJsonObject &o)
{
    Profile p;
    p.name = o["name"].toString(p.name);
    p.source = o["source"].toString();
    p.dialogue = rectFrom(o["dialogue"].toObject());
    p.output = rectFrom(o["output"].toObject());
    for (const auto &e : o["exes"].toArray())
        p.exes << e.toString();
    p.ctx.name = p.name;
    p.ctx.player = o["player"].toString();
    p.ctx.summary = o["summary"].toString();
    p.ctx.notes = o["notes"].toString();
    for (const auto &c : o["characters"].toArray()) {
        const QJsonObject co = c.toObject();
        p.ctx.characters.append({co["name"].toString(), co["gender"].toString(), co["notes"].toString(), co["voice"].toString()});
    }
    for (const auto &g : o["glossary"].toArray()) {
        const QJsonObject go = g.toObject();
        p.ctx.glossary.append({go["en"].toString(), go["th"].toString()});
    }
    return p;
}

static void loadTr(QSettings &s, const QString &g, TranslatorConfig &c, const TranslatorConfig &def)
{
    s.beginGroup(g);
    c.kind = s.value("kind", def.kind).toString();
    c.url = s.value("url", def.url).toString();
    c.key = s.value("key", def.key).toString();
    c.model = s.value("model", def.model).toString();
    c.temperature = s.value("temperature", def.temperature).toDouble();
    c.numCtx = s.value("numCtx", def.numCtx).toInt();
    s.endGroup();
}

static void saveTr(QSettings &s, const QString &g, const TranslatorConfig &c)
{
    s.beginGroup(g);
    s.setValue("kind", c.kind);
    s.setValue("url", c.url);
    s.setValue("key", c.key);
    s.setValue("model", c.model);
    s.setValue("temperature", c.temperature);
    s.setValue("numCtx", c.numCtx);
    s.endGroup();
}

static QSettings *settingsFile()
{
    static QSettings s(store::dir() + QStringLiteral("/hermes.ini"), QSettings::IniFormat);
    return &s;
}

void Settings::load()
{
    QSettings &s = *settingsFile();
    TranslatorConfig f;
    f.kind = "ollama";
    f.url = "http://127.0.0.1:11434";
    f.model = "gemma3:12b";
    TranslatorConfig r;
    r.kind = "";
    loadTr(s, "fast", fast, f);
    loadTr(s, "refine", refine, r);
    const Settings d;
    eager = s.value("eager", d.eager).toBool();
    stableMs = s.value("stableMs", d.stableMs).toInt();
    maxWaitMs = s.value("maxWaitMs", d.maxWaitMs).toInt();
    holdMs = s.value("holdMs", d.holdMs).toInt();
    ocrScale = s.value("ocrScale", d.ocrScale).toDouble();
    fuzzyMin = s.value("fuzzyMin", d.fuzzyMin).toDouble();
    historyLines = s.value("historyLines", d.historyLines).toInt();
    useMemory = s.value("useMemory", d.useMemory).toBool();
    font = s.value("font", d.font).toString();
    fontPx = s.value("fontPx", d.fontPx).toInt();
    color = QColor(s.value("color", d.color.name()).toString());
    outline = QColor(s.value("outline", d.outline.name()).toString());
    bgOpacity = s.value("bgOpacity", d.bgOpacity).toInt();
    place = s.value("place", d.place).toString();
    showEnglish = s.value("showEnglish", d.showEnglish).toBool();
    packsUrl = s.value("packsUrl", d.packsUrl).toString();
    lastProfile = s.value("lastProfile").toString();
    captureFps = s.value("captureFps", d.captureFps).toInt();
    captureLowPriority = s.value("captureLowPriority", d.captureLowPriority).toBool();
    captureReleaseFirst = s.value("captureReleaseFirst", d.captureReleaseFirst).toBool();
    topmost = s.value("topmost", d.topmost).toString();
    overlayFps = s.value("overlayFps", d.overlayFps).toInt();
    checkUpdates = s.value("checkUpdates", d.checkUpdates).toBool();
    skipVersion = s.value("skipVersion").toString();
    voiceOn = s.value("voiceOn", d.voiceOn).toBool();
    voicePython = s.value("voicePython").toString();
    voiceUrl = s.value("voiceUrl", d.voiceUrl).toString();
    // 0.3.0 had no choice: a Python set there, or another address, goes on being used
    voiceEngine = s.value("voiceEngine", !voicePython.isEmpty() ? QStringLiteral("python") : voiceUrl != d.voiceUrl ? QStringLiteral("url") : d.voiceEngine).toString();
    voiceRoot = s.value("voiceRoot").toString();
    voiceNoName = s.value("voiceNoName").toString();
    voiceCut = s.value("voiceCut", d.voiceCut).toBool();
    voiceVolume = s.value("voiceVolume", d.voiceVolume).toInt();
    igdbId = s.value("igdbId").toString();
    igdbSecret = s.value("igdbSecret").toString();
    // 0.1.2: reading sooner (the old defaults, if they were never changed, move to the new ones)
    if (s.value("ver", 1).toInt() < 2) {
        if (stableMs == 90)
            stableMs = d.stableMs;
        if (maxWaitMs == 250)
            maxWaitMs = d.maxWaitMs;
    }
}

void Settings::save() const
{
    QSettings &s = *settingsFile();
    saveTr(s, "fast", fast);
    saveTr(s, "refine", refine);
    s.setValue("eager", eager);
    s.setValue("stableMs", stableMs);
    s.setValue("maxWaitMs", maxWaitMs);
    s.setValue("holdMs", holdMs);
    s.setValue("ocrScale", ocrScale);
    s.setValue("fuzzyMin", fuzzyMin);
    s.setValue("historyLines", historyLines);
    s.setValue("useMemory", useMemory);
    s.setValue("font", font);
    s.setValue("fontPx", fontPx);
    s.setValue("color", color.name());
    s.setValue("outline", outline.name());
    s.setValue("bgOpacity", bgOpacity);
    s.setValue("place", place);
    s.setValue("showEnglish", showEnglish);
    s.setValue("packsUrl", packsUrl);
    s.setValue("lastProfile", lastProfile);
    s.setValue("captureFps", captureFps);
    s.setValue("captureLowPriority", captureLowPriority);
    s.setValue("captureReleaseFirst", captureReleaseFirst);
    s.setValue("topmost", topmost);
    s.setValue("overlayFps", overlayFps);
    s.setValue("checkUpdates", checkUpdates);
    s.setValue("skipVersion", skipVersion);
    s.setValue("voiceOn", voiceOn);
    s.setValue("voiceEngine", voiceEngine);
    s.setValue("voiceRoot", voiceRoot);
    s.setValue("voicePython", voicePython);
    s.setValue("voiceUrl", voiceUrl);
    s.setValue("voiceNoName", voiceNoName);
    s.setValue("voiceCut", voiceCut);
    s.setValue("voiceVolume", voiceVolume);
    s.setValue("igdbId", igdbId);
    s.setValue("igdbSecret", igdbSecret);
    s.setValue("ver", 2);
    s.sync();
}

int compareVersions(const QString &a, const QString &b)
{
    auto parts = [](QString v) {
        v = v.trimmed();
        if (v.startsWith(u'v', Qt::CaseInsensitive))
            v.remove(0, 1);
        v = v.section(u'-', 0, 0); // "1.2.0-beta" → 1.2.0
        QList<int> n;
        for (const QString &p : v.split(u'.'))
            n << p.toInt();
        while (n.size() < 3)
            n << 0;
        return n;
    };
    const QList<int> x = parts(a), y = parts(b);
    for (int i = 0; i < std::max(x.size(), y.size()); ++i) {
        const int p = i < x.size() ? x[i] : 0, q = i < y.size() ? y[i] : 0;
        if (p != q)
            return p < q ? -1 : 1;
    }
    return 0;
}

namespace store {

QString dir()
{
    static const QString d = [] {
        QString p = qEnvironmentVariable("HERMES_HOME");
        if (p.isEmpty())
            p = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
        QDir().mkpath(p + QStringLiteral("/profiles"));
        return p;
    }();
    return d;
}

QStringList profiles()
{
    QStringList out;
    for (const QString &f : QDir(dir() + QStringLiteral("/profiles")).entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name))
        out << f.chopped(5);
    return out;
}

Profile loadProfile(const QString &slug)
{
    QFile f(dir() + QStringLiteral("/profiles/") + slug + QStringLiteral(".json"));
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return Profile::fromJson(QJsonDocument::fromJson(f.readAll()).object());
}

void saveProfile(const Profile &p)
{
    QFile f(dir() + QStringLiteral("/profiles/") + p.slug() + QStringLiteral(".json"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        f.write(QJsonDocument(p.toJson()).toJson());
}

void removeProfile(const QString &slug) { QFile::remove(dir() + QStringLiteral("/profiles/") + slug + QStringLiteral(".json")); }

} // namespace store
