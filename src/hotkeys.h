#pragma once
// Keys that work while a game is in front (Windows RegisterHotKey); also the game in front, to
// pick its profile.

#include <QAbstractNativeEventFilter>
#include <QHash>
#include <QKeySequence>
#include <QObject>

class Hotkeys : public QObject, public QAbstractNativeEventFilter {
    Q_OBJECT
public:
    explicit Hotkeys(QObject *parent = nullptr);
    ~Hotkeys() override;
    bool add(int id, const QKeySequence &keys); // false: taken by another program
    void clear();
    bool nativeEventFilter(const QByteArray &type, void *message, qintptr *result) override;
    static QString foregroundExe(); // the .exe of the window in front ("" if unknown)
signals:
    void pressed(int id);

private:
    QHash<int, QKeySequence> m_keys;
};
