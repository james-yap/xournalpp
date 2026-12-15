# Direct PDF Editing (Self-Contained Hybrid PDF)

## Goal

Allow users to open a `.pdf` file in Xournal++, annotate it with all Xournal++ tools (pen, highlighter, eraser, text, images, LaTeX, layers, page insertion/deletion/reordering), and press **Save (`Ctrl+S` / `Cmd+S`)** to write directly back into the same `.pdf` file—with **no `.xopp` sidecar file** and no manual import/export workflow.

The saved `.pdf` must:
1. **Render identically in every standard PDF viewer** (macOS Preview, Microsoft Edge, Chrome, Acrobat, iOS Files, etc.), preserving original vector text, selectable text, links, and bookmarks.
2. **Reopen losslessly in Xournal++** with every stroke, layer, text box, image, LaTeX object, and added page 100% editable and erasable.

---

## Functional Requirements

### FR-1: Opening a PDF
- Opening any `.pdf` file via `File -> Open`, CLI argument, drag-and-drop, or OS file association loads it in **Direct PDF Mode** (when `ENABLE_QPDF` is enabled and no existing sidecar `.xopp` was autoloaded via `autoloadPdfXoj`).
- In Direct PDF Mode, `Document::filepath` is set to the `.pdf` path (in addition to `Document::pdfFilepath`), so:
  - The window title shows `<filename>.pdf` with `*` when modified.
  - Pressing **Save** saves directly back to that `.pdf` without prompting for a `.xopp` filename.
- **Reopening a Hybrid PDF:** If the opened `.pdf` contains an embedded Xournal++ document stream (`/XojDocument` in the PDF catalog):
  - Extract the embedded `.xopp` XML.
  - Strip Xournal++ visual overlay streams and Xournal++-added pages in memory to reconstruct the clean base PDF.
  - Load the clean base PDF into Poppler from memory (`poppler_document_new_from_bytes`) and cache the clean base PDF bytes on `Document`.
  - Parse the embedded `.xopp` XML via `LoadHandler` so all annotations, layers, and pages are restored as editable Xournal++ objects.
- **Opening a Plain PDF (no `/XojDocument`):**
  - Read the PDF bytes into memory, cache them as the clean base PDF on `Document`, and load Poppler from memory so the file on disk is never held open by Poppler.

### FR-2: Saving Directly to PDF
- When `SaveJob` runs and `Document::filepath` has a `.pdf` extension (and `ENABLE_QPDF` is enabled):
  1. Render all Xournal++ annotations into a Cairo PDF overlay stream (via `HybridPdfExport` / `QPdfExport`).
  2. Composite the overlay onto the **clean base PDF** (from `Document`'s in-memory `cleanPdfBytes`, falling back to `pdfFilepath` if absent), handling page reordering, duplication, deletion, and insertion of non-PDF pages.
  3. Tag every Xournal++-generated visual overlay and added page in the output PDF so they can be cleanly stripped on future opens (see Container Format below).
  4. Serialize the Xournal++ `.xopp` XML into memory with PDF background `pageno` values remapped to match the output PDF's sequential clean-page indices.
  5. Embed the Flate-compressed `.xopp` XML stream into the output PDF catalog under `/XojDocument`.
  6. Write the output PDF to a temporary sibling file (`<target>.xojtmp`) and **atomically rename** it over `<target>` so a crash or disk-full error never corrupts the original PDF.
  7. Keep the live `Document`'s `cleanPdfBytes` and page `pdfPageNr` mappings untouched so **repeated `Ctrl+S` saves** and **Undo/Redo after Save** (including undoing a deleted PDF page) continue to work seamlessly.

### FR-3: Save As
- `Save As...` allows saving as either `.pdf` (Hybrid PDF) or `.xopp` (traditional Xournal++ file).
- When the current document is a `.pdf`, `Save As...` defaults to `.pdf` and offers both `.pdf` and `.xopp` filters.
- Saving as `.xopp` continues to work identically to upstream Xournal++.

### FR-4: Explicit Export as PDF
- `File -> Export as PDF` and `File -> Export As...` continue to export clean, standard PDFs **without** embedding `/XojDocument`.
- Exporting from a document loaded in Direct PDF Mode reads from `cleanPdfBytes` when available, so exporting works reliably even after direct in-place saves.

### FR-5: Autosave & Crash Recovery
- `AutosaveJob` continues to write lightweight `.autosave.xopp` recovery files (rather than rewriting a potentially large PDF on a timer).
- When `filepath` is `foo.pdf`, autosave writes `.foo.autosave.xopp` as before.

### FR-6: Preserving External Edits Between Sessions
- Because visual overlays are stripped selectively by tag rather than storing a stale duplicate of the entire original PDF, annotations added externally in another PDF viewer (e.g., `/Annots` added in macOS Preview or Edge) between Xournal++ sessions are preserved when reopening in Xournal++.

### FR-7: Graceful Handling of Edge Cases
- **Repeated saves in one session:** Must never double-bake strokes onto the PDF.
- **Page mutations (insert blank page, delete PDF page, reorder pages, duplicate PDF page):** Must round-trip accurately across save -> close -> reopen, AND remain undoable in the same session after saving.
- **Empty / unannotated PDF pages:** Pages without annotations are copied cleanly without unnecessary overlay XObjects.
- **Zero PDF pages remaining (user deleted all original PDF pages and only kept blank pages):** Handled gracefully by building a new QPDF document from the overlay pages while still embedding `/XojDocument`.
- **Password-protected PDFs:** Pass the document password through to QPDF when reading/stripping.
- **Atomic write safety:** Never truncate or partially overwrite the target `.pdf` in place.

---

## Hybrid PDF Container Format Specification

All custom metadata uses standard PDF 1.7 indirect objects and dictionary keys via QPDF:

| Location | Key | Value / Purpose |
| --- | --- | --- |
| PDF Catalog (`/Root`) | `/XojDocument` | Indirect PDF stream (Flate-compressed) containing the UTF-8 `.xopp` XML document. Stream dictionary includes `/XojFormatVersion 1`. |
| Added non-PDF page dict | `/XojAddedPage` | `true` — Marks pages inserted by Xournal++ (blank, ruled, graph, image) that did not originate from the base PDF. Stripped when reconstructing the clean base PDF on reopen. |
| Overlay prefix content stream dict | `/XojOverlayPrefix` | `true` — Marks the `q\n` graphics-state save stream prepended to an annotated PDF page. Stripped on reopen. |
| Overlay suffix content stream dict | `/XojOverlaySuffix` | `true` — Marks the `\nQ\n...` stream that draws the overlay Form XObject. Stripped on reopen. |
| Overlay Form XObject dict | `/XojOverlayXObj` | `true` — Marks the Cairo-generated Form XObject added to `/Resources /XObject`. Removed from `/Resources /XObject` on reopen. |

### Page Index Remapping Rule

Suppose the base PDF has pages `[P0, P1, P2]`, and the user deletes `P1`, inserts a blank page `B` at index 1, and keeps `P0` and `P2`.
- Output PDF pages:
  - Index 0: `P0` + overlay (clean PDF index `0`)
  - Index 1: `B` (`/XojAddedPage true`)
  - Index 2: `P2` + overlay (clean PDF index `1`)
- Embedded `/XojDocument` XML records:
  - Page 0: `<background type="pdf" pageno="1"/>` (1-based -> 0-based index `0` -> `P0`)
  - Page 1: `<background type="solid" .../>`
  - Page 2: `<background type="pdf" pageno="2"/>` (1-based -> 0-based index `1` -> `P2`)
- On reopen:
  - Stripping `/XojAddedPage` leaves `[P0, P2]` at indices `[0, 1]`.
  - Stripping `/XojOverlay*` restores clean `P0` and `P2`.
  - `LoadHandler` maps `pageno="1"` -> `P0`, solid -> `B`, `pageno="2"` -> `P2`.

---

## Architecture & Key Files

| Component | Files | Responsibility |
| --- | --- | --- |
| Memory streams | `src/util/include/util/MemoryInputStream.h`, `src/util/include/util/MemoryOutputStream.h` | In-memory `InputStream` / `OutputStream` implementations for `LoadHandler` and `SaveHandler`. |
| Hybrid PDF QPDF engine | `src/core/pdf/base/QPdfExport.h`, `src/core/pdf/base/QPdfExport.cpp`, `src/core/pdf/base/HybridPdfExport.h`, `src/core/pdf/base/HybridPdfExport.cpp`, `src/core/pdf/base/HybridPdfHandler.h`, `src/core/pdf/base/HybridPdfHandler.cpp` | Tagging overlays & added pages, embedding `/XojDocument`, reading/stripping `/XojOverlay*` & `/XojAddedPage` on open, and atomic save. |
| Document model | `src/core/model/Document.h`, `src/core/model/Document.cpp` | Hold in-memory `cleanPdfBytes` (`std::shared_ptr<const std::string>`) alongside `pdfDocument`. |
| XML Save / Load | `src/core/control/xojfile/SaveHandler.h`, `src/core/control/xojfile/SaveHandler.cpp`, `src/core/control/xojfile/LoadHandler.h`, `src/core/control/xojfile/LoadHandler.cpp` | Support PDF page-index remapping during embedded XML serialization, and loading from in-memory XML + clean PDF bytes. |
| Control & Jobs | `src/core/control/Control.cpp`, `src/core/control/jobs/SaveJob.cpp`, `src/core/gui/dialog/XojSaveDlg.h`, `src/core/gui/dialog/XojSaveDlg.cpp` | Direct PDF open/save lifecycle, Save As `.pdf` / `.xopp` support. |
| Tests | `test/unit_tests/control/HybridPdfTest.cpp` | Round-trip tests covering strokes, multiple saves, page insertion/deletion/reordering/duplication, external PDF compatibility, and non-hybrid PDF opening. |

---

## Verification Checklist

- [x] Build succeeds cleanly with `ENABLE_QPDF=ON` and unit tests enabled.
- [x] All existing Xournal++ unit tests pass (133 existing + 6 new = 139/139).
- [x] Opening a plain PDF caches clean PDF bytes in memory and sets `filepath` to the `.pdf`.
- [x] Saving directly to `.pdf` produces a valid PDF readable by Poppler (with rendered strokes visible) and contains `/XojDocument`.
- [x] Reopening the saved Hybrid PDF restores all strokes, text, layers, and page geometry losslessly.
- [x] Saving multiple times in one session does not duplicate overlays.
- [x] Deleting a PDF page, inserting a blank page, duplicating a PDF page, and reordering pages all round-trip accurately across save -> reopen.
- [x] Deleting all original PDF pages (leaving only blank pages) saves and reopens cleanly.
- [x] Explicit `Export as PDF` does NOT embed `/XojDocument` and works from in-memory `cleanPdfBytes`.
- [x] Atomic save uses a temp file + rename and leaves no stray `.xojtmp` files on success.
