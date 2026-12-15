/*
 * Xournal++
 *
 * Self-contained Hybrid PDF support: reads and writes PDFs with an embedded
 * lossless `.xopp` XML stream and strippable visual annotation overlays.
 *
 * @author Xournal++ Team
 * https://github.com/xournalpp/xournalpp
 *
 * @license GNU GPLv2 or later
 */

#pragma once

#include <memory>
#include <string>

#include "config-features.h"
#include "filesystem.h"

class Document;
class ProgressListener;

namespace xoj::pdf {

struct ExtractedHybridPdf {
    bool success = false;
    bool isHybrid = false;
    std::string xoppXml;
    std::shared_ptr<const std::string> cleanPdfBytes;
    std::string errorMessage;
};

class HybridPdfHandler {
public:
    /**
     * Inspects a PDF file on disk.
     * - If it contains an embedded Xournal++ document (`/XojDocument`), extracts the XML and
     *   strips Xournal++ overlay streams and added pages in memory to produce `cleanPdfBytes`.
     * - If it is a plain PDF, returns `isHybrid = false` with the raw PDF bytes in `cleanPdfBytes`.
     */
    static ExtractedHybridPdf inspectAndExtract(const fs::path& pdfPath, const std::string& password = "");

    /**
     * Saves `doc` directly as a self-contained Hybrid PDF to `target` (atomically via a temporary file).
     * Requires `doc` to be locked (at least shared) by the caller if accessed from a worker thread.
     */
    static bool saveHybridPdf(const Document* doc, const fs::path& target, ProgressListener* listener,
                              std::string& errorMessage);

    /**
     * Returns true if Hybrid PDF direct save/load is supported in this build (requires QPDF).
     */
    static constexpr bool isSupported() {
#ifdef ENABLE_QPDF
        return true;
#else
        return false;
#endif
    }
};

}  // namespace xoj::pdf
