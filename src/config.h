#pragma once
// What Hermes keeps: settings (QSettings, hermes.ini) and one profile per game (profiles/<slug>.json),
// both in Hermes' folder under %APPDATA%.

#include "translators.h"

#include <QColor>
#include <QJsonObject>
#include <QRect>
#include <QString>
#include <QStringList>

struct Profile {
    QString name = QStringLiteral("New game");
    QString source;       // "screen:<QScreen name>" or "device:<camera id>"
    QRect dialogue;       // where the original subtitle/dialogue is, in the source's pixels
    QRect output;         // where the translation goes (place "custom"; empty: by the original)
    QStringList exes;     // PC games: their .exe names, to pick this profile when they're in front
    GameContext ctx;      // name, summary, player, characters, glossary, notes
    QString slug() const; // the memory's and the pack's key for this game

    QJsonObject toJson() const;
    static Profile fromJson(const QJsonObject &o);
};

struct Settings {
    TranslatorConfig fast, refine; // refine: a better one that replaces the fast one's line (kind "" = none)
    bool eager = true;             // translate as soon as a line is read (else: once it stops changing)
    int stableMs = 60;             // the picture unchanged this long: read it
    int maxWaitMs = 120;           // still changing (video behind the text): read anyway this often (OCR takes ~15 ms)
    int holdMs = 400;              // the original gone this long: the translation goes too
    double ocrScale = 1.5;         // small text read better bigger
    double fuzzyMin = 0.9;         // a near line from memory: at least this alike
    int historyLines = 16;         // earlier lines sent with each new one
    bool useMemory = true;
    // the translation on screen
    QString font = QStringLiteral("Leelawadee UI");
    int fontPx = 30;
    QColor color = Qt::white, outline = Qt::black;
    int bgOpacity = 55; // %
    QString place = QStringLiteral("below"); // "below", "above", "cover" (over the original), "custom" (the game's own box)
    bool showEnglish = false;
    QString packsUrl = QStringLiteral("https://raw.githubusercontent.com/un4ckn0wl3z/hermes/main/packs");
    // less work while a game / video plays (การแสดงผล → ลดการกระตุก)
    int captureFps = 30;          // pictures a second at most (0 = every frame, the old way)
    bool captureLowPriority = true;
    bool captureReleaseFirst = true;
    QString topmost = QStringLiteral("covered"); // covered / always / off
    int overlayFps = 20;          // redraws a second while words stream in (0 = every word)
    bool checkUpdates = true; // look for a newer release on GitHub when Hermes opens
    QString skipVersion;      // "don't tell me again" for this release
    // the lines spoken (เสียง)
    bool voiceOn = false;
    QString voiceEngine = QStringLiteral("own"); // "own": Hermes' copy (voicesetup.h), "python": the person's Python, "url": it runs already
    QString voiceRoot;        // where Hermes' copy is (empty: the usual place)
    QString voicePython;      // "python": the one with voxcpm in it
    QString voiceUrl = QStringLiteral("http://127.0.0.1:8777");
    QString voiceNoName;      // lines with no speaker: a voice's name, "" the first voice, "-" not spoken
    bool voiceCut = true;     // a new line stops the one being said
    int voiceVolume = 90;     // %
    QString igdbId, igdbSecret; // a Twitch app's Client ID / Secret, for game details from IGDB
    QString lastProfile;

    void load();
    void save() const;
};

// a < b → negative, same → 0, a > b → positive; "v0.2.0" and "0.2" both work
int compareVersions(const QString &a, const QString &b);

namespace store {
QString dir();                 // Hermes' folder
QStringList profiles();        // slugs
Profile loadProfile(const QString &slug);
void saveProfile(const Profile &p);
void removeProfile(const QString &slug);
} // namespace store
