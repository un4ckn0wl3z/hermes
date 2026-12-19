// Screens. Windows: DXGI desktop duplication — the card tells us when the screen changed, and only
// the chosen areas are copied off it (a few hundred KB, well under a millisecond). Elsewhere (and if
// duplication can't start): QScreen::grabWindow every 33 ms.

#include "capture.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMutex>
#include <QPixmap>
#include <QScreen>
#include <QThread>
#include <QTimer>

#include <atomic>
#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;
#endif

namespace {

// QScreen polling (logical pixels × the screen's scale = its pixels)
class QtScreenSource : public FrameSource {
public:
    QtScreenSource(const QString &screen, QObject *parent) : FrameSource(parent), m_screenName(screen)
    {
        m_timer.setInterval(33);
        connect(&m_timer, &QTimer::timeout, this, &QtScreenSource::tick);
    }
    void setAreas(const Areas &a) override { m_areas = a; }
    void setOptions(const CaptureOptions &o) override
    {
        m_opt = o;
        m_timer.setInterval(o.fps > 0 ? std::max(5, 1000 / o.fps) : 16);
    }
    bool start(QString *why) override
    {
        if (!screen()) {
            *why = QStringLiteral("no screen %1").arg(m_screenName);
            return false;
        }
        m_timer.start();
        return true;
    }
    void stop() override { m_timer.stop(); }
    QString name() const override { return QStringLiteral("screen (polling)"); }

private:
    QScreen *screen() const
    {
        for (QScreen *s : QGuiApplication::screens())
            if (s->name() == m_screenName)
                return s;
        return QGuiApplication::primaryScreen();
    }
    QImage grab(QScreen *s, const QRect &r) const
    {
        if (r.isEmpty())
            return {};
        const double dpr = s->devicePixelRatio();
        const QRect l(int(r.x() / dpr), int(r.y() / dpr), int(std::ceil(r.width() / dpr)), int(std::ceil(r.height() / dpr)));
        return s->grabWindow(0, l.x(), l.y(), l.width(), l.height()).toImage().convertToFormat(QImage::Format_ARGB32);
    }
    void tick()
    {
        QScreen *s = screen();
        if (!s)
            return;
        emit grabbed(grab(s, m_areas.dialogue), grab(s, m_areas.speaker), QDateTime::currentMSecsSinceEpoch());
    }
    QString m_screenName;
    Areas m_areas;
    QTimer m_timer;
};

#ifdef _WIN32
class DxgiSource : public FrameSource {
public:
    DxgiSource(const QString &screen, QObject *parent) : FrameSource(parent), m_screenName(screen) {}
    ~DxgiSource() override { stop(); }
    void setAreas(const Areas &a) override
    {
        QMutexLocker l(&m_mutex);
        m_areas = a;
    }
    QString name() const override { return QStringLiteral("screen (DXGI)"); }
    void setOptions(const CaptureOptions &o) override
    {
        QMutexLocker l(&m_mutex);
        m_opt = o;
    }

    bool start(QString *why) override
    {
        stop();
        if (!open(why))
            return false;
        m_stop = false;
        m_thread = QThread::create([this] { loop(); });
        m_thread->setObjectName(QStringLiteral("screen capture"));
        m_thread->start(m_opt.lowPriority ? QThread::NormalPriority : QThread::TimeCriticalPriority);
        return true;
    }
    void stop() override
    {
        m_stop = true;
        if (m_thread) {
            m_thread->wait();
            delete m_thread;
            m_thread = nullptr;
        }
        m_dup.Reset();
        m_stagings[0].Reset();
        m_stagings[1].Reset();
    }

private:
    bool open(QString *why)
    {
        ComPtr<IDXGIFactory1> f;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) {
            *why = QStringLiteral("no DXGI");
            return false;
        }
        ComPtr<IDXGIAdapter1> adapter;
        for (UINT a = 0; f->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a) {
            ComPtr<IDXGIOutput> out;
            for (UINT o = 0; adapter->EnumOutputs(o, &out) != DXGI_ERROR_NOT_FOUND; ++o) {
                DXGI_OUTPUT_DESC d{};
                out->GetDesc(&d);
                if (QString::fromWCharArray(d.DeviceName) == m_screenName || m_screenName.isEmpty()) {
                    m_adapter = adapter;
                    m_output = out;
                    m_desk = QRect(d.DesktopCoordinates.left, d.DesktopCoordinates.top, d.DesktopCoordinates.right - d.DesktopCoordinates.left,
                                   d.DesktopCoordinates.bottom - d.DesktopCoordinates.top);
                    break;
                }
                out.Reset();
            }
            if (m_output)
                break;
            adapter.Reset();
        }
        if (!m_output) {
            *why = QStringLiteral("no screen named %1").arg(m_screenName);
            return false;
        }
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        if (FAILED(D3D11CreateDevice(m_adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2,
                                     D3D11_SDK_VERSION, &m_dev, nullptr, &m_ctx))) {
            *why = QStringLiteral("no D3D11 device");
            return false;
        }
        return duplicate(why);
    }

    bool duplicate(QString *why)
    {
        m_dup.Reset();
        HRESULT hr = E_FAIL;
        ComPtr<IDXGIOutput5> o5;
        if (SUCCEEDED(m_output.As(&o5))) {
            const DXGI_FORMAT fmts[] = {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT}; // SDR, HDR desktop
            hr = o5->DuplicateOutput1(m_dev.Get(), 0, 2, fmts, &m_dup);
        }
        if (FAILED(hr)) {
            ComPtr<IDXGIOutput1> o1;
            if (SUCCEEDED(m_output.As(&o1)))
                hr = o1->DuplicateOutput(m_dev.Get(), &m_dup);
        }
        if (FAILED(hr)) {
            *why = QStringLiteral("can't watch this screen (desktop duplication: 0x%1)").arg(quint32(hr), 8, 16, QLatin1Char('0'));
            return false;
        }
        DXGI_OUTDUPL_DESC dd{};
        m_dup->GetDesc(&dd);
        m_fp16 = dd.ModeDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        return true;
    }

    // the area copied on the card into its staging texture (empty: nothing to copy)
    QRect copyIn(ID3D11Texture2D *desk, const QRect &want, int slot)
    {
        const QRect r = want.intersected(QRect(0, 0, m_desk.width(), m_desk.height()));
        if (r.isEmpty())
            return {};
        D3D11_TEXTURE2D_DESC sd{};
        desk->GetDesc(&sd);
        ComPtr<ID3D11Texture2D> &st = m_stagings[slot];
        D3D11_TEXTURE2D_DESC cur{};
        if (st)
            st->GetDesc(&cur);
        if (!st || cur.Width != UINT(r.width()) || cur.Height != UINT(r.height()) || cur.Format != sd.Format) {
            st.Reset();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = UINT(r.width());
            td.Height = UINT(r.height());
            td.MipLevels = td.ArraySize = 1;
            td.Format = sd.Format;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_STAGING;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &st)))
                return {};
        }
        D3D11_BOX box{UINT(r.left()), UINT(r.top()), 0, UINT(r.right() + 1), UINT(r.bottom() + 1), 1};
        m_ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, desk, 0, &box);
        return r;
    }

    // the copy read back to memory. wait=false: asks the card without blocking and sleeps between asks
    QImage readOut(const QRect &r, int slot, bool wait)
    {
        if (r.isEmpty())
            return {};
        ID3D11Texture2D *st = m_stagings[slot].Get();
        D3D11_TEXTURE2D_DESC sd{};
        st->GetDesc(&sd);
        D3D11_MAPPED_SUBRESOURCE m{};
        HRESULT hr;
        if (wait) {
            hr = m_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m);
        } else {
            m_ctx->Flush();
            int tries = 0;
            while ((hr = m_ctx->Map(st, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)) == DXGI_ERROR_WAS_STILL_DRAWING && ++tries < 200)
                QThread::usleep(500);
        }
        if (FAILED(hr))
            return {};
        QImage img(r.width(), r.height(), QImage::Format_ARGB32);
        if (sd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
            // HDR desktop (linear, 1.0 = 80 nits): the brightest part (usually the text) made white
            float peak = 1.f;
            for (int y = 0; y < r.height(); ++y) {
                const auto *p = reinterpret_cast<const uint16_t *>(static_cast<const uint8_t *>(m.pData) + size_t(y) * m.RowPitch);
                for (int x = 0; x < r.width() * 4; x += 4)
                    for (int c = 0; c < 3; ++c)
                        peak = std::max(peak, half(p[x + c]));
            }
            for (int y = 0; y < r.height(); ++y) {
                const auto *p = reinterpret_cast<const uint16_t *>(static_cast<const uint8_t *>(m.pData) + size_t(y) * m.RowPitch);
                auto *q = reinterpret_cast<QRgb *>(img.scanLine(y));
                for (int x = 0; x < r.width(); ++x) {
                    auto g = [&](int c) { return int(std::pow(std::clamp(half(p[x * 4 + c]) / peak, 0.f, 1.f), 1 / 2.2f) * 255.f + 0.5f); };
                    q[x] = qRgb(g(0), g(1), g(2));
                }
            }
        } else {
            for (int y = 0; y < r.height(); ++y)
                memcpy(img.scanLine(y), static_cast<const uint8_t *>(m.pData) + size_t(y) * m.RowPitch, size_t(r.width()) * 4);
        }
        m_ctx->Unmap(st, 0);
        return img;
    }

    static float half(uint16_t h)
    {
        const uint32_t sign = uint32_t(h & 0x8000u) << 16, e = (h >> 10) & 0x1fu, m = h & 0x3ffu;
        if (e == 0)
            return 0.f; // tiny values: black
        const uint32_t f = e == 31 ? (sign | 0x7f800000u | (m << 13)) : (sign | ((e + 112) << 23) | (m << 13));
        float out;
        memcpy(&out, &f, 4);
        return out;
    }

    void loop()
    {
        int lost = 0;
        QElapsedTimer clock;
        clock.start();
        qint64 next = 0; // the next picture no sooner than this
        while (!m_stop) {
            CaptureOptions o;
            {
                QMutexLocker l(&m_mutex);
                o = m_opt;
            }
            if (o.fps > 0) {
                const qint64 wait = next - clock.elapsed();
                if (wait > 0) { // the screen's frames pile up meanwhile: the next one asked for is the newest
                    QThread::msleep(ulong(std::min<qint64>(wait, 100)));
                    continue;
                }
            }
            if (!m_dup) {
                QString why;
                if (!duplicate(&why)) {
                    if (++lost == 50)
                        emit failed(why);
                    QThread::msleep(200);
                    continue;
                }
                lost = 0;
                m_first = true;
            }
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> res;
            const HRESULT hr = m_dup->AcquireNextFrame(100, &info, &res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT)
                continue;
            if (FAILED(hr)) { // the mode changed, a full-screen game took over, a UAC prompt…
                m_dup.Reset();
                QThread::msleep(50);
                continue;
            }
            if (info.LastPresentTime.QuadPart == 0 && !m_first) { // only the mouse moved
                m_dup->ReleaseFrame();
                continue;
            }
            m_first = false;
            ComPtr<ID3D11Texture2D> tex;
            res.As(&tex);
            Areas a;
            {
                QMutexLocker l(&m_mutex);
                a = m_areas;
            }
            QImage d, s;
            if (tex) {
                const QRect rd = copyIn(tex.Get(), a.dialogue, 0), rs = copyIn(tex.Get(), a.speaker, 1);
                if (o.releaseFirst) {
                    tex.Reset();
                    res.Reset();
                    m_dup->ReleaseFrame();
                }
                d = readOut(rd, 0, !o.releaseFirst);
                s = readOut(rs, 1, !o.releaseFirst);
                if (!o.releaseFirst)
                    m_dup->ReleaseFrame();
            } else {
                m_dup->ReleaseFrame();
            }
            if (o.fps > 0)
                next = clock.elapsed() + 1000 / o.fps;
            if (!d.isNull())
                emit grabbed(d, s, QDateTime::currentMSecsSinceEpoch());
        }
    }

    QString m_screenName;
    QMutex m_mutex;
    Areas m_areas;
    QThread *m_thread = nullptr;
    std::atomic<bool> m_stop{false};
    ComPtr<IDXGIAdapter1> m_adapter;
    ComPtr<IDXGIOutput> m_output;
    ComPtr<ID3D11Device> m_dev;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<IDXGIOutputDuplication> m_dup;
    ComPtr<ID3D11Texture2D> m_stagings[2];
    QRect m_desk;
    bool m_fp16 = false, m_first = true;
};

// DXGI first; if it can't start, polling
class AutoScreenSource : public FrameSource {
public:
    AutoScreenSource(const QString &screen, QObject *parent) : FrameSource(parent), m_dxgi(screen, this), m_qt(screen, this)
    {
        for (FrameSource *s : {static_cast<FrameSource *>(&m_dxgi), static_cast<FrameSource *>(&m_qt)}) {
            connect(s, &FrameSource::grabbed, this, &FrameSource::grabbed);
            connect(s, &FrameSource::failed, this, &FrameSource::failed);
        }
    }
    void setAreas(const Areas &a) override
    {
        m_dxgi.setAreas(a);
        m_qt.setAreas(a);
    }
    void setOptions(const CaptureOptions &o) override
    {
        m_dxgi.setOptions(o);
        m_qt.setOptions(o);
    }
    bool start(QString *why) override
    {
        if (m_dxgi.start(why)) {
            m_using = &m_dxgi;
            return true;
        }
        qWarning("capture: %s — polling the screen instead", qPrintable(*why));
        m_using = &m_qt;
        return m_qt.start(why);
    }
    void stop() override
    {
        m_dxgi.stop();
        m_qt.stop();
    }
    QString name() const override { return m_using ? m_using->name() : QStringLiteral("screen"); }

private:
    DxgiSource m_dxgi;
    QtScreenSource m_qt;
    FrameSource *m_using = nullptr;
};
#endif

} // namespace

FrameSource *makeScreenSource(const QString &screenName, QObject *parent)
{
#ifdef _WIN32
    return new AutoScreenSource(screenName, parent);
#else
    return new QtScreenSource(screenName, parent);
#endif
}
