#pragma once

#include "config.h"
#include "pipeline.h"
#include "voice.h"
#include "voicesetup.h"

#include <QMainWindow>
#include <QPointer>
#include <QTimer>

class DeviceWindow;
class FrameSource;
class Hotkeys;
class Igdb;
class Memory;
class Overlay;
class QCheckBox;
class QComboBox;
class QAudioOutput;
class QFontComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QMediaPlayer;
class QNetworkAccessManager;
class QSlider;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;
class QTableWidget;
class QTabWidget;
class QScreen;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(Memory *memory, QWidget *parent = nullptr);
    ~MainWindow() override;

protected:
    void closeEvent(QCloseEvent *) override;

private:
    QWidget *buildPlay();
    QWidget *buildGame();
    QWidget *buildTranslators();
    QWidget *buildLook();
    QWidget *buildVoice();
    QWidget *buildHistory();
    void voiceEngineToUi();
    QString voiceRoot() const;
    void voicesToUi();
    void uiToVoices(); // the table → the list, saved
    void setCharVoice(int row, const QString &voice);
    void playVoice(const QString &wav);
    struct TrUi {
        QComboBox *kind;
        QLineEdit *url, *key;
        QComboBox *model;
        QDoubleSpinBox *temp;
        QSpinBox *ctx;
        QPushButton *test, *list;
        QLabel *result;
    };
    QWidget *translatorBox(const QString &title, TrUi &ui, bool allowNone);
    void readTranslator(const TrUi &ui, TranslatorConfig &c) const;
    void showTranslator(TrUi &ui, const TranslatorConfig &c);
    void testTranslator(TrUi &ui);
    void listModels(TrUi &ui);

    void loadProfiles(const QString &select);
    void switchProfile(const QString &slug);
    void profileToUi();
    void uiToProfile();
    void saveProfileSoon();
    void settingsToUi();
    void uiToSettings();
    void applySettings();
    void fillSources();
    bool sourceIsDevice() const;
    QScreen *chosenScreen() const;
    void pickAreas(int firstStep);
    void ensureDevice();
    void picked(const QRect &d, const QRect &o);
    void startStop();
    void updateMemoryInfo();
    void addHistoryRow(const Line &l);
    void registerHotkeys();
    void checkForeground();
    void checkForUpdate();
    void igdbSearch();
    void aiFill();
    bool igdbKeysDialog();
    void applyFound(const QString &summary, const QList<Character> &chars, const QList<QPair<QString, QString>> &gloss, const QHash<QString, QString> &thai);

    Memory *m_memory;
    QNetworkAccessManager *m_net;
    Pipeline *m_pipe;
    Overlay *m_overlay;
    QPointer<DeviceWindow> m_device;
    Voice *m_voice;
    VoiceSetup *m_voiceSetup;
    QMediaPlayer *m_voicePlayer = nullptr;
    QAudioOutput *m_voiceOut = nullptr;
    QString m_voiceNext; // said after the one playing (when a new line doesn't cut it off)
    QList<VoiceProfile> m_voices;
    FrameSource *m_source = nullptr;
    Hotkeys *m_keys;
    Settings m_set;
    Profile m_profile;
    QTimer m_saveTimer, m_fgTimer;
    bool m_loading = false;

    QTabWidget *m_tabs;
    // play
    QComboBox *m_profiles, *m_sources;
    QCheckBox *m_sound, *m_overlayOn;
    QPushButton *m_start, *m_pick;
    QLabel *m_readEn, *m_readSp, *m_th, *m_timing, *m_status, *m_areasInfo;
    // game
    QLineEdit *m_player, *m_exes;
    QPlainTextEdit *m_summary, *m_notes;
    QTableWidget *m_chars, *m_gloss;
    QLabel *m_memInfo, *m_infoStatus;
    QPushButton *m_igdbBtn, *m_aiBtn;
    Igdb *m_igdb;
    // translators
    TrUi m_fastUi{}, m_refineUi{};
    QCheckBox *m_eager, *m_useMemory;
    QDoubleSpinBox *m_fuzzy;
    // look & reading
    QFontComboBox *m_font;
    QComboBox *m_place;
    QSpinBox *m_fontPx, *m_bg, *m_stable, *m_maxWait, *m_hold, *m_history;
    QDoubleSpinBox *m_ocrScale;
    QPushButton *m_color, *m_outline;
    QCheckBox *m_showEn, *m_checkUpd, *m_capLow, *m_capRelease;
    QSpinBox *m_capFps, *m_ovFps;
    QComboBox *m_topmost;
    CaptureOptions captureOptions() const;
    QLabel *m_update;
    QLineEdit *m_packsUrl;
    // voice
    QCheckBox *m_voiceOn, *m_voiceCut;
    QTableWidget *m_voiceTable;
    QComboBox *m_voiceNoName;
    QComboBox *m_voiceEngine;
    QLineEdit *m_voicePython, *m_voiceUrl;
    QWidget *m_voiceOwnRow, *m_voicePyRow;
    QPushButton *m_voiceInstall, *m_voiceMove, *m_voiceRemove;
    QLabel *m_voiceEngineInfo;
    QSlider *m_voiceVolume;
    QPushButton *m_voiceAhead;
    QLabel *m_voiceStatus;
    // history
    QTableWidget *m_hist;
};
