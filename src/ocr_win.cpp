// Windows' own OCR (Windows.Media.Ocr) for English: fast on small areas, nothing to install on most
// PCs (the English OCR part comes with English in Windows' languages).
#include "ocr.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>

#include <cstring>

using namespace winrt;
using namespace winrt::Windows::Graphics::Imaging;
using namespace winrt::Windows::Media::Ocr;

struct OcrImpl {
    OcrEngine engine{nullptr};
    uint32_t maxSide = 0;
};

OcrImpl *ocrCreate(QString *why)
{
    try {
        init_apartment(apartment_type::multi_threaded);
    } catch (...) {
    }
    try {
        OcrEngine e{nullptr};
        for (const wchar_t *tag : {L"en-US", L"en-GB", L"en"}) {
            Windows::Globalization::Language lang(tag);
            if (OcrEngine::IsLanguageSupported(lang)) {
                e = OcrEngine::TryCreateFromLanguage(lang);
                if (e)
                    break;
            }
        }
        if (!e) {
            *why = QStringLiteral("Windows' English OCR isn't installed. Settings → Time & language → Language: add English (United States), or in "
                                  "PowerShell as admin: Add-WindowsCapability -Online -Name \"Language.OCR~~~en-US~0.0.1.0\"");
            return nullptr;
        }
        auto *impl = new OcrImpl;
        impl->engine = e;
        impl->maxSide = OcrEngine::MaxImageDimension();
        qInfo("ocr: Windows OCR (%ls), up to %u px", e.RecognizerLanguage().DisplayName().c_str(), impl->maxSide);
        return impl;
    } catch (const hresult_error &e) {
        *why = QStringLiteral("Windows OCR: ") + QString::fromWCharArray(e.message().c_str());
        return nullptr;
    }
}

QString ocrRead(OcrImpl *impl, const QImage &img)
{
    if (img.isNull() || img.width() < 8 || img.height() < 8)
        return {};
    QImage i = img;
    if (uint32_t(i.width()) > impl->maxSide || uint32_t(i.height()) > impl->maxSide)
        i = i.scaled(int(impl->maxSide), int(impl->maxSide), Qt::KeepAspectRatio, Qt::SmoothTransformation);
    try {
        const uint32_t bytes = uint32_t(i.width()) * uint32_t(i.height()) * 4;
        Windows::Storage::Streams::Buffer buf(bytes);
        for (int y = 0; y < i.height(); ++y)
            memcpy(buf.data() + size_t(y) * size_t(i.width()) * 4, i.constScanLine(y), size_t(i.width()) * 4);
        buf.Length(bytes);
        SoftwareBitmap bmp = SoftwareBitmap::CreateCopyFromBuffer(buf, BitmapPixelFormat::Bgra8, i.width(), i.height(), BitmapAlphaMode::Ignore);
        OcrResult r = impl->engine.RecognizeAsync(bmp).get();
        QString out;
        for (const auto &line : r.Lines()) {
            if (!out.isEmpty())
                out += u'\n';
            out += QString::fromWCharArray(line.Text().c_str());
        }
        return out;
    } catch (const hresult_error &e) {
        qWarning("ocr: %ls", e.message().c_str());
        return {};
    }
}

void ocrDestroy(OcrImpl *impl) { delete impl; }
