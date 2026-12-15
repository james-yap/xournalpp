#include "HybridPdfHandler.h"

#include <fstream>
#include <iterator>
#include <memory>
#include <sstream>
#include <vector>

#include "control/xojfile/SaveHandler.h"
#include "model/Document.h"
#include "util/MemoryOutputStream.h"
#include "util/StringUtils.h"
#include "util/i18n.h"

#ifdef ENABLE_QPDF
#include <qpdf/Buffer.hh>
#include <qpdf/DLL.h>
#if QPDF_MAJOR_VERSION == 11
#define POINTERHOLDER_TRANSITION 4  // Only used for QPDF 11
#endif
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include "QPdfExport.h"
#endif

namespace xoj::pdf {

namespace {

bool readFileBytes(const fs::path& path, std::string& out, std::string& errorMessage) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        errorMessage = FS(_F("Failed to open PDF file \"{1}\"") % path.u8string());
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ifs.bad()) {
        errorMessage = FS(_F("Failed to read PDF file \"{1}\"") % path.u8string());
        return false;
    }
    out = oss.str();
    return true;
}

#ifdef ENABLE_QPDF
bool isXojOverlayStream(QPDFObjectHandle& obj) {
    if (!obj.isStream()) {
        return false;
    }
    auto dict = obj.getDict();
    return dict.hasKey("/XojOverlayPrefix") || dict.hasKey("/XojOverlaySuffix");
}

void stripPageOverlays(QPDFPageObjectHelper& page) {
    QPDFObjectHandle pageObj = page.getObjectHandle();

    // 1. Strip tagged overlay content streams from /Contents
    if (pageObj.hasKey("/Contents")) {
        QPDFObjectHandle contents = pageObj.getKey("/Contents");
        if (contents.isArray()) {
            auto kept = QPDFObjectHandle::newArray();
            const int nItems = contents.getArrayNItems();
            bool strippedAny = false;
            for (int i = 0; i < nItems; i++) {
                QPDFObjectHandle item = contents.getArrayItem(i);
                if (isXojOverlayStream(item)) {
                    strippedAny = true;
                } else {
                    kept.appendItem(item);
                }
            }
            if (strippedAny) {
                if (kept.getArrayNItems() == 0) {
                    pageObj.removeKey("/Contents");
                } else {
                    pageObj.replaceKey("/Contents", kept);
                }
            }
        } else if (isXojOverlayStream(contents)) {
            pageObj.removeKey("/Contents");
        }
    }

    // 2. Strip tagged overlay Form XObjects from /Resources /XObject
    if (pageObj.hasKey("/Resources")) {
        QPDFObjectHandle resources = pageObj.getKey("/Resources");
        if (resources.isDictionary() && resources.hasKey("/XObject")) {
            QPDFObjectHandle xobjects = resources.getKey("/XObject");
            if (xobjects.isDictionary()) {
                std::vector<std::string> keysToRemove;
                for (const auto& key: xobjects.getKeys()) {
                    QPDFObjectHandle val = xobjects.getKey(key);
                    if (val.isStream() && val.getDict().hasKey("/XojOverlayXObj")) {
                        keysToRemove.push_back(key);
                    }
                }
                for (const auto& key: keysToRemove) {
                    xobjects.removeKey(key);
                }
            }
        }
    }
}
#endif

}  // namespace

ExtractedHybridPdf HybridPdfHandler::inspectAndExtract(const fs::path& pdfPath, const std::string& password) {
    ExtractedHybridPdf result;

    auto rawBytes = std::make_shared<std::string>();
    if (!readFileBytes(pdfPath, *rawBytes, result.errorMessage)) {
        return result;
    }

#ifndef ENABLE_QPDF
    result.success = true;
    result.isHybrid = false;
    result.cleanPdfBytes = std::move(rawBytes);
    return result;
#else
    try {
        QPDF qpdf;
        const char* pwd = password.empty() ? nullptr : password.c_str();
        qpdf.processMemoryFile(char_cast(pdfPath.u8string().c_str()), rawBytes->data(), rawBytes->length(), pwd);

        QPDFObjectHandle root = qpdf.getRoot();
        if (!root.hasKey("/XojDocument")) {
            result.success = true;
            result.isHybrid = false;
            result.cleanPdfBytes = std::move(rawBytes);
            return result;
        }

        QPDFObjectHandle xojObj = root.getKey("/XojDocument");
        if (!xojObj.isStream()) {
            // Unexpected format; treat as a plain PDF rather than failing to open
            result.success = true;
            result.isHybrid = false;
            result.cleanPdfBytes = std::move(rawBytes);
            return result;
        }

        auto streamData = xojObj.getStreamData();
        result.xoppXml.assign(reinterpret_cast<const char*>(streamData->getBuffer()), streamData->getSize());
        result.isHybrid = true;

        // Remove embedded Xournal++ catalog entry
        root.removeKey("/XojDocument");

        // Remove Xournal++-added non-PDF pages and strip visual overlays from remaining PDF pages
        auto pageHelper = QPDFPageDocumentHelper(qpdf);
        auto pages = pageHelper.getAllPages();
        for (auto& p: pages) {
            if (p.getObjectHandle().hasKey("/XojAddedPage")) {
                pageHelper.removePage(p);
            } else {
                stripPageOverlays(p);
            }
        }

        // Serialize the clean base PDF to memory if any original PDF pages remain
        if (!pageHelper.getAllPages().empty()) {
            QPDFWriter writer(qpdf);
            writer.setOutputMemory();
            writer.write();
            std::unique_ptr<Buffer> buf(writer.getBuffer());
            result.cleanPdfBytes =
                    std::make_shared<std::string>(reinterpret_cast<const char*>(buf->getBuffer()), buf->getSize());
        }

        result.success = true;
        return result;
    } catch (const std::exception& e) {
        // If QPDF fails to inspect (e.g. non-standard PDF), fall back to letting Poppler handle it as plain PDF
        result.errorMessage = e.what();
        result.success = true;
        result.isHybrid = false;
        result.cleanPdfBytes = std::move(rawBytes);
        return result;
    }
#endif
}

bool HybridPdfHandler::saveHybridPdf(const Document* doc, const fs::path& target, ProgressListener* listener,
                                     std::string& errorMessage) {
#ifndef ENABLE_QPDF
    errorMessage = _("Direct PDF saving requires QPDF support.");
    return false;
#else
    SaveHandler saveHandler;
    saveHandler.setRemapPdfPageNumbers(true);
    saveHandler.prepareSave(doc, target);

    MemoryOutputStream xmlOut;
    saveHandler.saveTo(&xmlOut, target, nullptr);
    if (!saveHandler.getErrorMessage().empty()) {
        errorMessage = saveHandler.getErrorMessage();
        return false;
    }

    QPdfExport pdfExport(doc, listener);
    pdfExport.setEmbeddedXoppXml(xmlOut.take());
    if (!pdfExport.createPdf(target, false)) {
        errorMessage = pdfExport.getLastError();
        return false;
    }
    return true;
#endif
}

}  // namespace xoj::pdf
