#include "hotkeys.h"

#include <QCoreApplication>
#include <QFileInfo>

#ifdef _WIN32
#include <windows.h>
#endif

Hotkeys::Hotkeys(QObject *parent) : QObject(parent) { QCoreApplication::instance()->installNativeEventFilter(this); }

Hotkeys::~Hotkeys()
{
    clear();
    QCoreApplication::instance()->removeNativeEventFilter(this);
}

#ifdef _WIN32
static UINT vk(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return UINT('A' + (key - Qt::Key_A));
    if (key >= Qt::Key_0 && key <= Qt::Key_9)
        return UINT('0' + (key - Qt::Key_0));
    if (key >= Qt::Key_F1 && key <= Qt::Key_F24)
        return UINT(VK_F1 + (key - Qt::Key_F1));
    switch (key) {
    case Qt::Key_Space: return VK_SPACE;
    case Qt::Key_Insert: return VK_INSERT;
    case Qt::Key_Delete: return VK_DELETE;
    case Qt::Key_Home: return VK_HOME;
    case Qt::Key_End: return VK_END;
    case Qt::Key_PageUp: return VK_PRIOR;
    case Qt::Key_PageDown: return VK_NEXT;
    case Qt::Key_Pause: return VK_PAUSE;
    default: return 0;
    }
}
#endif

bool Hotkeys::add(int id, const QKeySequence &keys)
{
    if (keys.isEmpty())
        return false;
    m_keys[id] = keys;
#ifdef _WIN32
    const QKeyCombination c = keys[0];
    UINT mods = MOD_NOREPEAT;
    if (c.keyboardModifiers() & Qt::ControlModifier)
        mods |= MOD_CONTROL;
    if (c.keyboardModifiers() & Qt::AltModifier)
        mods |= MOD_ALT;
    if (c.keyboardModifiers() & Qt::ShiftModifier)
        mods |= MOD_SHIFT;
    if (c.keyboardModifiers() & Qt::MetaModifier)
        mods |= MOD_WIN;
    const UINT k = vk(c.key());
    return k && RegisterHotKey(nullptr, id, mods, k);
#else
    return false;
#endif
}

void Hotkeys::clear()
{
#ifdef _WIN32
    for (int id : m_keys.keys())
        UnregisterHotKey(nullptr, id);
#endif
    m_keys.clear();
}

bool Hotkeys::nativeEventFilter(const QByteArray &type, void *message, qintptr *)
{
#ifdef _WIN32
    if (type == "windows_generic_MSG") {
        const MSG *m = static_cast<const MSG *>(message);
        if (m->message == WM_HOTKEY && m_keys.contains(int(m->wParam))) {
            emit pressed(int(m->wParam));
            return true;
        }
    }
#else
    Q_UNUSED(type);
    Q_UNUSED(message);
#endif
    return false;
}

QString Hotkeys::foregroundExe()
{
#ifdef _WIN32
    HWND w = GetForegroundWindow();
    if (!w)
        return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p)
        return {};
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    QString out;
    if (QueryFullProcessImageNameW(p, 0, buf, &n))
        out = QFileInfo(QString::fromWCharArray(buf, int(n))).fileName();
    CloseHandle(p);
    return out;
#else
    return {};
#endif
}
