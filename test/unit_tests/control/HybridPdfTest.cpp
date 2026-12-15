#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <cairo-pdf.h>
#include <cairo.h>
#include <gtest/gtest.h>

#include "control/xojfile/LoadHandler.h"
#include "model/Document.h"
#include "model/DocumentHandler.h"
#include "model/Font.h"
#include "model/Layer.h"
#include "model/PageType.h"
#include "model/Point.h"
#include "model/Stroke.h"
#include "model/Text.h"
#include "model/XojPage.h"
#include "pdf/base/HybridPdfHandler.h"
#include "pdf/base/XojPdfDocument.h"
#include "pdf/base/XojPdfExport.h"
#include "pdf/base/XojPdfExportFactory.h"
#include "pdf/base/XojPdfPage.h"
#include "util/Color.h"
#include "util/StringUtils.h"
#include "util/Util.h"

#ifdef ENABLE_QPDF

namespace {

namespace fs = std::filesystem;

struct TempDir {
    fs::path path;
    explicit TempDir(const std::string& name) {
        path = fs::temp_directory_path() / ("xoj_hybrid_pdf_test_" + name);
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

// Create a clean multi-page white PDF with specified page dimensions (width, height)
void createPlainTestPdf(const fs::path& filepath, const std::vector<std::pair<double, double>>& pageSizes) {
    cairo_surface_t* surface =
            cairo_pdf_surface_create(char_cast(filepath.u8string().c_str()), pageSizes[0].first, pageSizes[0].second);
    ASSERT_EQ(cairo_surface_status(surface), CAIRO_STATUS_SUCCESS);
    cairo_t* cr = cairo_create(surface);

    for (size_t i = 0; i < pageSizes.size(); i++) {
        cairo_pdf_surface_set_size(surface, pageSizes[i].first, pageSizes[i].second);
        cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
        cairo_paint(cr);
        // Draw a small blue square in the top-left corner as original PDF background content
        cairo_set_source_rgb(cr, 0.0, 0.0, 1.0);
        cairo_rectangle(cr, 5, 5, 20, 20);
        cairo_fill(cr);
        cairo_show_page(cr);
    }

    cairo_destroy(cr);
    cairo_surface_finish(surface);
    cairo_surface_destroy(surface);
}

// Render a Poppler page and check if any strongly red pixel (R > 200, G < 50, B < 50) exists
bool pageHasRedPixels(const XojPdfPageSPtr& page) {
    const int w = static_cast<int>(std::ceil(page->getWidth()));
    const int h = static_cast<int>(std::ceil(page->getHeight()));
    cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(img);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);
    page->render(cr);
    cairo_destroy(cr);
    cairo_surface_flush(img);

    const unsigned char* data = cairo_image_surface_get_data(img);
    const int stride = cairo_image_surface_get_stride(img);
    bool foundRed = false;
    for (int y = 0; y < h && !foundRed; y++) {
        const auto* row = reinterpret_cast<const uint32_t*>(data + y * stride);
        for (int x = 0; x < w; x++) {
            uint32_t px = row[x];
            uint8_t r = (px >> 16) & 0xFF;
            uint8_t g = (px >> 8) & 0xFF;
            uint8_t b = px & 0xFF;
            if (r > 200 && g < 50 && b < 50) {
                foundRed = true;
                break;
            }
        }
    }
    cairo_surface_destroy(img);
    return foundRed;
}

std::unique_ptr<Stroke> makeRedStroke(double x1, double y1, double x2, double y2) {
    auto s = std::make_unique<Stroke>();
    s->setToolType(StrokeTool::PEN);
    s->setColor(Color(0xFFFF0000U));
    s->setWidth(6.0);
    s->addPoint(Point(x1, y1));
    s->addPoint(Point(x2, y2));
    return s;
}

std::unique_ptr<Document> openPdfAsDocument(const fs::path& pdfPath, DocumentHandler* handler) {
    auto extracted = xoj::pdf::HybridPdfHandler::inspectAndExtract(pdfPath);
    EXPECT_TRUE(extracted.success) << extracted.errorMessage;
    if (extracted.isHybrid) {
        std::vector<std::string> errors;
        LoadHandler loader(&errors);
        auto doc = loader.loadDocumentFromHybridPdf(extracted.xoppXml, pdfPath, extracted.cleanPdfBytes);
        EXPECT_TRUE(errors.empty());
        return doc;
    }

    auto doc = std::make_unique<Document>(handler);
    auto popplerBytes = std::make_unique<std::string>(*extracted.cleanPdfBytes);
    EXPECT_TRUE(doc->readPdf(pdfPath, true, false, std::move(popplerBytes)));
    doc->setCleanPdfBytes(extracted.cleanPdfBytes);
    doc->setFilepath(pdfPath);
    doc->setCreateBackupOnSave(false);
    return doc;
}

}  // namespace

TEST(HybridPdfTest, PlainPdfInspectAndLoad) {
    TempDir tmp("plain");
    fs::path pdfPath = tmp.path / "plain.pdf";
    createPlainTestPdf(pdfPath, {{200.0, 300.0}, {250.0, 350.0}});

    auto extracted = xoj::pdf::HybridPdfHandler::inspectAndExtract(pdfPath);
    ASSERT_TRUE(extracted.success);
    EXPECT_FALSE(extracted.isHybrid);
    EXPECT_TRUE(extracted.xoppXml.empty());
    ASSERT_NE(extracted.cleanPdfBytes, nullptr);
    EXPECT_FALSE(extracted.cleanPdfBytes->empty());
}

TEST(HybridPdfTest, SaveAndReopenRoundTrip) {
    TempDir tmp("roundtrip");
    fs::path pdfPath = tmp.path / "notes.pdf";
    createPlainTestPdf(pdfPath, {{200.0, 200.0}, {200.0, 200.0}, {200.0, 200.0}});

    DocumentHandler handler;
    auto doc = openPdfAsDocument(pdfPath, &handler);
    ASSERT_EQ(doc->getPageCount(), 3U);
    EXPECT_EQ(doc->getFilepath(), pdfPath);

    // Annotate page 0 with a red stroke
    doc->getPage(0)->getSelectedLayer()->addElement(makeRedStroke(50.0, 50.0, 150.0, 150.0));

    // Annotate page 2 with a text element
    auto txt = std::make_unique<Text>();
    txt->setText("Hello Hybrid PDF");
    txt->setFont(XojFont{"Sans", 14.0});
    txt->move(40.0, 60.0);
    txt->setColor(Color(0x008800U));
    doc->getPage(2)->getSelectedLayer()->addElement(std::move(txt));

    // Save directly back to the same PDF
    std::string errMsg;
    ASSERT_TRUE(xoj::pdf::HybridPdfHandler::saveHybridPdf(doc.get(), pdfPath, nullptr, errMsg)) << errMsg;

    // No stray temporary file
    fs::path tmpFile = pdfPath;
    tmpFile += u8".xojtmp";
    EXPECT_FALSE(fs::exists(tmpFile));

    // Verify independent PDF viewer (Poppler) sees the rendered red stroke on page 0
    XojPdfDocument viewerDoc;
    GError* gerr = nullptr;
    ASSERT_TRUE(viewerDoc.load(pdfPath, "", &gerr));
    ASSERT_EQ(viewerDoc.getPageCount(), 3U);
    EXPECT_TRUE(pageHasRedPixels(viewerDoc.getPage(0)));
    EXPECT_FALSE(pageHasRedPixels(viewerDoc.getPage(1)));

    // Reopen in Xournal++ via HybridPdfHandler + LoadHandler
    auto extracted = xoj::pdf::HybridPdfHandler::inspectAndExtract(pdfPath);
    ASSERT_TRUE(extracted.success);
    EXPECT_TRUE(extracted.isHybrid);
    EXPECT_FALSE(extracted.xoppXml.empty());
    ASSERT_NE(extracted.cleanPdfBytes, nullptr);

    // Verify stripped clean base PDF does NOT contain the baked red stroke
    XojPdfDocument cleanViewer;
    ASSERT_TRUE(cleanViewer.load(std::make_unique<std::string>(*extracted.cleanPdfBytes), "", &gerr));
    ASSERT_EQ(cleanViewer.getPageCount(), 3U);
    EXPECT_FALSE(pageHasRedPixels(cleanViewer.getPage(0)));

    // Load editable Document from embedded XML + clean base PDF
    std::vector<std::string> errors;
    LoadHandler loader(&errors);
    auto reopened = loader.loadDocumentFromHybridPdf(extracted.xoppXml, pdfPath, extracted.cleanPdfBytes);
    ASSERT_NE(reopened, nullptr);
    EXPECT_TRUE(errors.empty());
    EXPECT_EQ(reopened->getFilepath(), pdfPath);
    ASSERT_EQ(reopened->getPageCount(), 3U);
    EXPECT_EQ(reopened->getPdfPageCount(), 3U);

    // Check stroke on page 0
    auto p0Elems = reopened->getPage(0)->getSelectedLayer()->getElementsView();
    ASSERT_EQ(p0Elems.size(), 1U);
    EXPECT_EQ(p0Elems[0]->getType(), ELEMENT_STROKE);
    const auto* restoredStroke = dynamic_cast<const Stroke*>(p0Elems[0]);
    ASSERT_NE(restoredStroke, nullptr);
    EXPECT_EQ(restoredStroke->getColor(), Color(0xFFFF0000U));
    EXPECT_EQ(restoredStroke->getPointCount(), 2U);

    // Check text on page 2
    auto p2Elems = reopened->getPage(2)->getSelectedLayer()->getElementsView();
    ASSERT_EQ(p2Elems.size(), 1U);
    EXPECT_EQ(p2Elems[0]->getType(), ELEMENT_TEXT);
    const auto* restoredText = dynamic_cast<const Text*>(p2Elems[0]);
    ASSERT_NE(restoredText, nullptr);
    EXPECT_EQ(restoredText->getText(), "Hello Hybrid PDF");
}

TEST(HybridPdfTest, MultipleSavesInSameSessionAndEraseAll) {
    TempDir tmp("multisave");
    fs::path pdfPath = tmp.path / "multi.pdf";
    createPlainTestPdf(pdfPath, {{200.0, 200.0}});

    DocumentHandler handler;
    auto doc = openPdfAsDocument(pdfPath, &handler);

    // First save with 1 stroke
    doc->getPage(0)->getSelectedLayer()->addElement(makeRedStroke(30.0, 30.0, 80.0, 80.0));
    std::string errMsg;
    ASSERT_TRUE(xoj::pdf::HybridPdfHandler::saveHybridPdf(doc.get(), pdfPath, nullptr, errMsg)) << errMsg;

    // Second save in the same session with a 2nd stroke
    doc->getPage(0)->getSelectedLayer()->addElement(makeRedStroke(100.0, 30.0, 150.0, 80.0));
    ASSERT_TRUE(xoj::pdf::HybridPdfHandler::saveHybridPdf(doc.get(), pdfPath, nullptr, errMsg)) << errMsg;

    // Reopen and verify 2 editable strokes and clean base PDF
    auto reopened = openPdfAsDocument(pdfPath, &handler);
    ASSERT_EQ(reopened->getPageCount(), 1U);
    EXPECT_EQ(reopened->getPage(0)->getSelectedLayer()->getElementsView().size(), 2U);

    // Erase all strokes and save again
    auto* layer = reopened->getPage(0)->getSelectedLayer();
    while (layer->getElementsView().size() > 0) {
        layer->removeElement(layer->getElementsView()[0]);
    }
    ASSERT_TRUE(xoj::pdf::HybridPdfHandler::saveHybridPdf(reopened.get(), pdfPath, nullptr, errMsg)) << errMsg;

    // Verify independent PDF viewer no longer sees any red pixels
    XojPdfDocument viewerDoc;
    GError* gerr = nullptr;
    ASSERT_TRUE(viewerDoc.load(pdfPath, "", &gerr));
    ASSERT_EQ(viewerDoc.getPageCount(), 1U);
    EXPECT_FALSE(pageHasRedPixels(viewerDoc.getPage(0)));

    // Reopen again and verify 0 strokes
    auto reopenedEmpty = openPdfAsDocument(pdfPath, &handler);
    ASSERT_EQ(reopenedEmpty->getPageCount(), 1U);
    EXPECT_EQ(reopenedEmpty->getPage(0)->getSelectedLayer()->getElementsView().size(), 0U);
}

TEST(HybridPdfTest, PageMutationsRoundTrip) {
    TempDir tmp("mutations");
    fs::path pdfPath = tmp.path / "slides.pdf";
    // Distinct page dimensions so we can verify exact page identity: P0=200x200, P1=300x300, P2=400x400
    createPlainTestPdf(pdfPath, {{200.0, 200.0}, {300.0, 300.0}, {400.0, 400.0}});

    DocumentHandler handler;
    auto doc = openPdfAsDocument(pdfPath, &handler);
    ASSERT_EQ(doc->getPageCount(), 3U);

    // Delete P1 (index 1) -> remaining: [P0, P2]
    doc->deletePage(1);

    // Insert a blank solid page B (250x250) at index 1 -> [P0, B, P2]
    auto blankPage = std::make_shared<XojPage>(250.0, 250.0);
    blankPage->setBackgroundType(PageType(PageTypeFormat::Plain));
    blankPage->getSelectedLayer()->addElement(makeRedStroke(50.0, 50.0, 200.0, 200.0));
    doc->insertPage(blankPage, 1);

    // Add a stroke to P2 (now at index 2)
    doc->getPage(2)->getSelectedLayer()->addElement(makeRedStroke(60.0, 60.0, 300.0, 300.0));

    // Duplicate P0 at the end -> [P0, B, P2, P0_copy]
    PageRef dupP0(doc->getPage(0)->clone());
    doc->addPage(dupP0);

    std::string errMsg;
    ASSERT_TRUE(xoj::pdf::HybridPdfHandler::saveHybridPdf(doc.get(), pdfPath, nullptr, errMsg)) << errMsg;

    // Verify Poppler sees 4 pages with expected sizes
    XojPdfDocument viewerDoc;
    GError* gerr = nullptr;
    ASSERT_TRUE(viewerDoc.load(pdfPath, "", &gerr));
    ASSERT_EQ(viewerDoc.getPageCount(), 4U);
    EXPECT_NEAR(viewerDoc.getPage(0)->getWidth(), 200.0, 1.0);
    EXPECT_NEAR(viewerDoc.getPage(1)->getWidth(), 250.0, 1.0);
    EXPECT_NEAR(viewerDoc.getPage(2)->getWidth(), 400.0, 1.0);
    EXPECT_NEAR(viewerDoc.getPage(3)->getWidth(), 200.0, 1.0);
    EXPECT_TRUE(pageHasRedPixels(viewerDoc.getPage(1)));
    EXPECT_TRUE(pageHasRedPixels(viewerDoc.getPage(2)));

    // Reopen and verify all 4 pages, types, PDF page indices, and editable annotations
    auto reopened = openPdfAsDocument(pdfPath, &handler);
    ASSERT_EQ(reopened->getPageCount(), 4U);
    EXPECT_EQ(reopened->getPdfPageCount(), 3U);  // P0, P2, P0_copy (B was stripped!)

    EXPECT_TRUE(reopened->getPage(0)->getBackgroundType().isPdfPage());
    EXPECT_EQ(reopened->getPage(0)->getPdfPageNr(), 0U);
    EXPECT_NEAR(reopened->getPage(0)->getWidth(), 200.0, 1.0);

    EXPECT_FALSE(reopened->getPage(1)->getBackgroundType().isPdfPage());
    EXPECT_EQ(reopened->getPage(1)->getPdfPageNr(), npos);
    EXPECT_NEAR(reopened->getPage(1)->getWidth(), 250.0, 1.0);
    EXPECT_EQ(reopened->getPage(1)->getSelectedLayer()->getElementsView().size(), 1U);

    EXPECT_TRUE(reopened->getPage(2)->getBackgroundType().isPdfPage());
    EXPECT_EQ(reopened->getPage(2)->getPdfPageNr(), 1U);
    EXPECT_NEAR(reopened->getPage(2)->getWidth(), 400.0, 1.0);
    EXPECT_EQ(reopened->getPage(2)->getSelectedLayer()->getElementsView().size(), 1U);

    EXPECT_TRUE(reopened->getPage(3)->getBackgroundType().isPdfPage());
    EXPECT_EQ(reopened->getPage(3)->getPdfPageNr(), 2U);
    EXPECT_NEAR(reopened->getPage(3)->getWidth(), 200.0, 1.0);
}

TEST(HybridPdfTest, DeleteAllPdfPagesLeavesOnlyBlankPages) {
    TempDir tmp("all_blank");
    fs::path pdfPath = tmp.path / "only_blank.pdf";
    createPlainTestPdf(pdfPath, {{200.0, 200.0}});

    DocumentHandler handler;
    auto doc = openPdfAsDocument(pdfPath, &handler);

    auto blankPage = std::make_shared<XojPage>(300.0, 400.0);
    blankPage->setBackgroundType(PageType(PageTypeFormat::Plain));
    blankPage->getSelectedLayer()->addElement(makeRedStroke(40.0, 40.0, 200.0, 200.0));
    doc->addPage(blankPage);
    doc->deletePage(0);  // Remove the only original PDF page

    std::string errMsg;
    ASSERT_TRUE(xoj::pdf::HybridPdfHandler::saveHybridPdf(doc.get(), pdfPath, nullptr, errMsg)) << errMsg;

    auto reopened = openPdfAsDocument(pdfPath, &handler);
    ASSERT_EQ(reopened->getPageCount(), 1U);
    EXPECT_FALSE(reopened->getPage(0)->getBackgroundType().isPdfPage());
    EXPECT_NEAR(reopened->getPage(0)->getWidth(), 300.0, 1.0);
    EXPECT_EQ(reopened->getPage(0)->getSelectedLayer()->getElementsView().size(), 1U);
}

TEST(HybridPdfTest, StandardExportDoesNotEmbedXojDocument) {
    TempDir tmp("std_export");
    fs::path pdfPath = tmp.path / "source.pdf";
    fs::path exportPath = tmp.path / "exported.pdf";
    createPlainTestPdf(pdfPath, {{200.0, 200.0}});

    DocumentHandler handler;
    auto doc = openPdfAsDocument(pdfPath, &handler);
    doc->getPage(0)->getSelectedLayer()->addElement(makeRedStroke(50.0, 50.0, 150.0, 150.0));

    auto exporter = XojPdfExportFactory::createExport(doc.get(), nullptr, PdfExportBackend::QPDF);
    ASSERT_TRUE(exporter->createPdf(exportPath, false)) << exporter->getLastError();

    // Standard export must NOT embed /XojDocument
    auto extracted = xoj::pdf::HybridPdfHandler::inspectAndExtract(exportPath);
    ASSERT_TRUE(extracted.success);
    EXPECT_FALSE(extracted.isHybrid);

    // Yet the exported PDF still visibly renders the stroke
    XojPdfDocument viewerDoc;
    GError* gerr = nullptr;
    ASSERT_TRUE(viewerDoc.load(exportPath, "", &gerr));
    ASSERT_EQ(viewerDoc.getPageCount(), 1U);
    EXPECT_TRUE(pageHasRedPixels(viewerDoc.getPage(0)));
}

#endif  // ENABLE_QPDF
