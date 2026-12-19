// Not Windows: no OCR (tests feed text straight to the pipeline). HERMES_FAKE_OCR=1 reads nothing
// but says it's ready, so the rest can be tried.
#include "ocr.h"

struct OcrImpl {
    int unused = 0;
};

OcrImpl *ocrCreate(QString *why)
{
    if (qEnvironmentVariableIsSet("HERMES_FAKE_OCR"))
        return new OcrImpl;
    *why = QStringLiteral("OCR is only on Windows");
    return nullptr;
}

QString ocrRead(OcrImpl *, const QImage &) { return {}; }

void ocrDestroy(OcrImpl *impl) { delete impl; }
