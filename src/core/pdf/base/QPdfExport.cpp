#include "QPdfExport.h"

#ifdef ENABLE_QPDF

#include <algorithm>
#include <sstream>  // for ostringstream
#include <vector>   // for vector

#include <qpdf/DLL.h>
#if QPDF_MAJOR_VERSION == 11
#define POINTERHOLDER_TRANSITION 4  // Only used for QPDF 11
#endif
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include "model/Document.h"   // for Document
#include "util/Assert.h"      // for xoj_assert
#include "util/PathUtil.h"    // for safeRenameFile
#include "util/Util.h"        // for npos
#include "util/i18n.h"        // for _
#include "util/safe_casts.h"  // for strict_cast

#include "config.h"      // for PROJECT_STRING
#include "filesystem.h"  // for path

QPdfExport::QPdfExport(const Document* doc, ProgressListener* progressListener):
        HybridPdfExport(doc, progressListener) {}

QPdfExport::~QPdfExport() = default;

void QPdfExport::setEmbeddedXoppXml(std::string xml) { this->embeddedXoppXml = std::move(xml); }

static void reorderBackgrounds(QPDF& background, const std::vector<HybridPdfExport::OutputPageInfo>& outputPageInfos) {
    auto pageHelper = QPDFPageDocumentHelper(background);
    // We may need to shuffle the pages around: Remember the original pages addresses.
    auto backgroundPages = pageHelper.getAllPages();
    auto count = backgroundPages.size();
    // Count occurrences of background pages: the user might have duplicated or removed pages
    auto occurrences = HybridPdfExport::countOccurrences(count, outputPageInfos);

    size_t nbValidPages = 0;
    for (size_t i = 0; i < outputPageInfos.size(); i++) {
        auto n = outputPageInfos[i].pdfBackgroundPageNumber;
        if (n != npos) {
#if QPDF_MAJOR_VERSION >= 11
            if (const auto& ps = background.getAllPages();
                !ps[nbValidPages].isSameObjectAs(backgroundPages[n].getObjectHandle())) {
#else
            {
                const auto& ps = background.getAllPages();
#endif
                if (nbValidPages > 0) {
                    auto prevPage = ps[nbValidPages - 1];
                    pageHelper.removePage(backgroundPages[n]);
                    pageHelper.addPageAt(backgroundPages[n], false, prevPage);
                } else {
                    pageHelper.removePage(backgroundPages[n]);
                    pageHelper.addPage(backgroundPages[n], true);
                }
            }
            if (occurrences[n].number >= 2) {
                // Keep a copy for next time
                backgroundPages[n].getObjectHandle().makeResourcesIndirect(background);
                backgroundPages[n] = backgroundPages[n].shallowCopyPage();
                pageHelper.addPage(backgroundPages[n], false);  // Append the copy
#if QPDF_MAJOR_VERSION >= 11
                xoj_assert(background.getAllPages().back().isSameObjectAs(backgroundPages[n].getObjectHandle()));
#endif
            }
            nbValidPages++;
            occurrences[n].number--;
        }
    }

    // The backgrounds are in place. Remove the unused backgrounds.
    auto pages = pageHelper.getAllPages();  // Makes a copy of the vector, so the iterators don't get invalidated
    for (auto it = std::next(pages.begin(), as_signed(nbValidPages)); it != pages.end(); it++) {
        pageHelper.removePage(*it);
    }
    xoj_assert(as_signed(background.getAllPages().size()) ==
               std::count_if(outputPageInfos.begin(), outputPageInfos.end(),
                             [](auto&& a) { return a.pdfBackgroundPageNumber != npos; }));
}

static QPDFObjectHandle makeStream(QPDF& pdf, const std::string& data) {
#if QPDF_MAJOR_VERSION > 11 || (QPDF_MAJOR_VERSION == 11 && QPDF_MINOR_VERSION >= 2)
    return pdf.newStream(data);
#else
    return QPDFObjectHandle::newStream(&pdf, data);
#endif
}

bool QPdfExport::overlayAndSave(const fs::path& saveDestination, std::stringstream& overlaystream,
                                const std::vector<OutputPageInfo>& outputPageInfos) {
    const bool embedXopp = embeddedXoppXml.has_value();
    fs::path tmpDestination;

    try {
        const bool hasAnyOverlay = std::any_of(outputPageInfos.begin(), outputPageInfos.end(),
                                               [](const auto& info) { return info.hasOverlay; });
        const bool hasAnyPdfBackground = std::any_of(outputPageInfos.begin(), outputPageInfos.end(),
                                                     [](const auto& info) { return info.pdfBackgroundPageNumber != npos; });

        std::string overlaydata;
        QPDF overlay;
        std::vector<QPDFPageObjectHelper> overlayPages;
        std::vector<QPDFObjectHandle> overlaysAsXObjects;

        if (hasAnyOverlay) {
            overlaydata = overlaystream.str();
            overlay.processMemoryFile("overlay", overlaydata.data(), overlaydata.length());
            overlayPages = QPDFPageDocumentHelper(overlay).getAllPages();
            overlaysAsXObjects.reserve(overlayPages.size());
            for (auto&& p: overlayPages) {
                auto&& xobj = overlaysAsXObjects.emplace_back(p.getFormXObjectForPage());
                xobj.getDict().getKey("/Group").removeKey("/I");
            }
        }

        // Keep cleanBytes alive for the lifetime of `background` when loading from memory
        auto cleanBytes = doc->getCleanPdfBytes();
        QPDF background;
        if (hasAnyPdfBackground) {
            const char* pwd = doc->getPdfPassword().empty() ? nullptr : doc->getPdfPassword().c_str();
            if (cleanBytes && !cleanBytes->empty()) {
                background.processMemoryFile("background", cleanBytes->data(), cleanBytes->length(), pwd);
            } else {
                background.processFile(char_cast(doc->getPdfFilepath().u8string().c_str()), pwd);
            }
            reorderBackgrounds(background, outputPageInfos);
        } else {
            background.emptyPDF();
        }

        for (size_t n = 0, overlayPagesConsumed = 0; n < outputPageInfos.size(); n++) {
            auto [hasOverlay, bgIndex] = outputPageInfos[n];
            if (hasOverlay) {
                if (bgIndex != npos) {
                    auto page = QPDFPageObjectHelper(background.getAllPages()[n]);
                    // See qpdf/examples/pdf-overlay-page.cc

                    // Find a unique resource name for the new form XObject
                    QPDFObjectHandle resources = page.getAttribute("/Resources", true);
                    int min_suffix = 1;
                    std::string name = resources.getUniqueResourceName("/Fx", min_suffix);

                    auto localXObj = background.copyForeignObject(overlaysAsXObjects[overlayPagesConsumed]);
                    if (embedXopp) {
                        localXObj.getDict().replaceKey("/XojOverlayXObj", QPDFObjectHandle::newBool(true));
                    }

                    // Generate content to place the form XObject centered within destination page's trim box.
                    QPDFMatrix m;
                    std::string content =
                            page.placeFormXObject(localXObj, name, page.getCropBox().getArrayAsRectangle(), m);
                    if (!content.empty()) {
                        // Append the content to the page's content. Surround the original content with q...Q to
                        // isolate the new content from the page's original content.
                        resources.mergeResources("<< /XObject << >> >>"_qpdf);
                        resources.getKey("/XObject").replaceKey(name, localXObj);

                        auto prefixStream = makeStream(background, "q\n");
                        auto suffixStream = makeStream(background, "\nQ\n" + content);
                        if (embedXopp) {
                            prefixStream.getDict().replaceKey("/XojOverlayPrefix", QPDFObjectHandle::newBool(true));
                            suffixStream.getDict().replaceKey("/XojOverlaySuffix", QPDFObjectHandle::newBool(true));
                        }
                        page.addPageContents(prefixStream, true);
                        page.addPageContents(suffixStream, false);
                    }
                } else {
                    // Simply insert the overlay as a page
                    if (n == 0) {
                        QPDFPageDocumentHelper(background).addPage(overlayPages[overlayPagesConsumed], true);
                    } else {
                        QPDFPageDocumentHelper(background)
                                .addPageAt(overlayPages[overlayPagesConsumed], false, background.getAllPages()[n - 1]);
                    }
                    if (embedXopp) {
                        QPDFObjectHandle addedPage = background.getAllPages()[n];
                        addedPage.replaceKey("/XojAddedPage", QPDFObjectHandle::newBool(true));
                    }
                }
                overlayPagesConsumed++;
            }
        }

        if (embedXopp) {
            auto xojStream = makeStream(background, *embeddedXoppXml);
            xojStream.getDict().replaceKey("/XojFormatVersion", QPDFObjectHandle::newInteger(1));
            background.getRoot().replaceKey("/XojDocument", xojStream);
        }

        auto info = [&]() {
            auto trailer = background.getTrailer();
            if (trailer.hasKey("/Info")) {
                return trailer.getKey("/Info");
            }
            auto info = QPDFObjectHandle::newDictionary();
            trailer.replaceKey("/Info", info);
            return info;
        }();

        auto replaceKey = [&](const char* key, const std::string& val) {
            QPDFObjectHandle str = info.newString(val);
            str.makeDirect();
            info.replaceKey(key, str);
        };

        replaceKey("/Producer", (std::string(PROJECT_STRING) + " + QPDF " + QPDF_VERSION));
        replaceKey("/ModDate", createPDFDateStringForNow());

        if (embedXopp) {
            tmpDestination = saveDestination;
            tmpDestination += u8".xojtmp";

            QPDFWriter writer(background, char_cast(tmpDestination.u8string().data()));
            writer.write();

            std::error_code ec;
            fs::rename(tmpDestination, saveDestination, ec);
            if (ec) {
                // Fallback for cross-filesystem or Windows overwrite semantics
                if (!Util::safeRenameFile(tmpDestination, saveDestination)) {
                    throw std::runtime_error("Failed to atomically replace target PDF: " + ec.message());
                }
            }
        } else {
            QPDFWriter writer(background, char_cast(saveDestination.u8string().data()));  // is UTF8 ok?
            writer.write();
        }
    } catch (const std::exception& e) {
        if (!tmpDestination.empty()) {
            std::error_code ec;
            fs::remove(tmpDestination, ec);
        }
        this->lastError = _("Error with overlay or final export:");
        this->lastError += std::string("\n") + e.what();
        return false;
    }
    return true;
}
#endif
