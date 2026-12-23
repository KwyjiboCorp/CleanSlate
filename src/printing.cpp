#include "platform.hpp"

#include <commdlg.h>
#include <winspool.h>

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <system_error>
#include <unordered_map>
#include <utility>

namespace slate {
namespace {
// Keep the print worker's font, DC, and glyph cache independent of the window.
class PrintMetrics {
public:
    PrintMetrics() : dc_(CreateCompatibleDC(nullptr)), font_(editorFont(fontSize)) {
        if (dc_ && font_) {
            const auto previous = SelectObject(dc_, font_);
            if (previous && previous != HGDI_ERROR) return;
        }
        if (dc_) DeleteDC(dc_);
        if (font_) DeleteObject(font_);
        throw std::runtime_error("Could not prepare the print font.");
    }
    ~PrintMetrics() {
        DeleteDC(dc_);
        DeleteObject(font_);
    }

    int width(std::wstring_view glyph) {
        if (glyph == L"\u200b") return 0;
        if (glyph.size() == 1 && static_cast<unsigned>(glyph[0]) < ascii_.size()) {
            auto& width = ascii_[glyph[0]];
            if (!width) width = measure(glyph);
            return width;
        }
        const auto [item, inserted] = other_.try_emplace(std::wstring(glyph), 0);
        if (inserted) item->second = measure(glyph);
        return item->second;
    }

    std::vector<Page> pages(std::wstring_view text) {
        const auto space = width(L" ");
        int fixed = space;
        for (wchar_t unit = L'!'; unit <= L'~'; ++unit) {
            if (width(std::wstring_view(&unit, 1)) != space) fixed = 0;
        }
        return paginate(text, [&](std::wstring_view glyph) { return width(glyph); }, fixed);
    }

    const std::vector<int>& positions(std::wstring_view line) {
        positions_.resize(line.size() + 1);
        positions_.front() = 0;
        const int tab = 4 * std::max(1, width(L" "));
        int pixel = 0;
        for (Offset n = 0; n < line.size();) {
            const auto next = nextGlyph(line, n);
            std::fill(positions_.begin() + n + 1, positions_.begin() + next, pixel);
            pixel += line[n] == L'\t' ? tab - pixel % tab : width(line.substr(n, next - n));
            positions_[next] = pixel;
            n = next;
        }
        return positions_;
    }

private:
    HDC dc_;
    HFONT font_;
    std::array<int, 128> ascii_{};
    std::unordered_map<std::wstring, int> other_;
    std::vector<int> positions_;

    int measure(std::wstring_view glyph) const {
        SIZE size{};
        GetTextExtentPoint32W(dc_, glyph.data(), static_cast<int>(glyph.size()), &size);
        return size.cx;
    }
};

void letterPortrait(DEVMODEW& mode) {
    mode.dmFields = (mode.dmFields & ~(DM_PAPERLENGTH | DM_PAPERWIDTH)) | DM_PAPERSIZE | DM_ORIENTATION;
    mode.dmPaperSize = DMPAPER_LETTER;
    mode.dmOrientation = DMORIENT_PORTRAIT;
}

PrintTarget pdfPrinter(std::size_t pages) {
    wchar_t name[] = L"Microsoft Print to PDF";
    struct PrinterHandle {
        HANDLE value{};
        ~PrinterHandle() { if (value) ClosePrinter(value); }
    } printer;
    PrintTarget target;
    if (OpenPrinterW(name, &printer.value, nullptr)) {
        const auto size = DocumentPropertiesW(nullptr, printer.value, name, nullptr, nullptr, 0);
        if (size > 0) {
            std::vector<std::byte> data(static_cast<std::size_t>(size));
            auto* mode = reinterpret_cast<DEVMODEW*>(data.data());
            if (DocumentPropertiesW(nullptr, printer.value, name, mode, nullptr, DM_OUT_BUFFER) == IDOK) {
                letterPortrait(*mode);
                target.dc = CreateDCW(L"WINSPOOL", name, nullptr, mode);
            }
        }
    }
    if (!target.dc) throw std::runtime_error("Microsoft Print to PDF is unavailable on this system.");
    target.pages = {0, pages};
    return target;
}

// Spool into a sibling directory so a failed export cannot replace an existing PDF.
class PdfOutput {
public:
    explicit PdfOutput(const std::filesystem::path& target)
        : staging_(target.parent_path() / (L".CleanSlate-PDF-" + std::to_wstring(GetCurrentProcessId()) +
              L"-" + std::to_wstring(GetTickCount64()))), file_(staging_ / target.filename()) {
        if (!CreateDirectoryW(staging_.c_str(), nullptr)) fail("Could not create the PDF staging directory");
    }
    ~PdfOutput() {
        DeleteFileW(file_.c_str());
        RemoveDirectoryW(staging_.c_str());
    }
    const std::filesystem::path& file() const { return file_; }

    void publish(const std::filesystem::path& target) const {
        ULONGLONG changed = GetTickCount64();
        std::uintmax_t previousSize{};
        for (;;) {
            std::error_code error;
            const auto size = std::filesystem::file_size(file_, error);
            if (!error && size != previousSize) {
                previousSize = size;
                changed = GetTickCount64();
            }
            if (!error && size >= 10 && complete()) break;
            if (GetTickCount64() - changed >= 60000)
                throw std::runtime_error("The printer did not finish writing the PDF.");
            Sleep(150);
        }
        if (!MoveFileExW(file_.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            fail("Could not save the finished PDF");
    }

private:
    std::filesystem::path staging_, file_;

    static void fail(const char* operation) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
    }

    bool complete() const {
        const auto file = CreateFileW(file_.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{}, tail{};
        char begin[5]{};
        char end[1024]{};
        DWORD header{}, length{};
        const bool leading = ReadFile(file, begin, sizeof(begin), &header, nullptr) && header == sizeof(begin);
        const bool sized = GetFileSizeEx(file, &size);
        tail.QuadPart = std::max<LONGLONG>(0, size.QuadPart - sizeof(end));
        const bool trailing = sized && SetFilePointerEx(file, tail, nullptr, FILE_BEGIN) &&
            ReadFile(file, end, sizeof(end), &length, nullptr);
        CloseHandle(file);
        return leading && trailing && std::string_view(begin, sizeof(begin)) == "%PDF-" &&
            std::string_view(end, length).find("%%EOF") != std::string_view::npos;
    }
};

void spool(PrintTarget& target, std::wstring_view title, std::wstring_view text, const std::vector<Page>& pages,
           const std::filesystem::path* output, PrintMetrics& metrics, const Progress& progress) {
    const auto dc = target.dc;
    const auto dpiX = GetDeviceCaps(dc, LOGPIXELSX);
    const auto dpiY = GetDeviceCaps(dc, LOGPIXELSY);
    if (!dpiX || !dpiY ||
        std::abs(MulDiv(GetDeviceCaps(dc, PHYSICALWIDTH), 96, dpiX) - paperWidth) > 4 ||
        std::abs(MulDiv(GetDeviceCaps(dc, PHYSICALHEIGHT), 96, dpiY) - paperHeight) > 4) {
        throw std::runtime_error("Choose a printer that supports Letter paper in portrait orientation.");
    }

    const auto name = std::wstring(title);
    DOCINFOW doc{sizeof(doc), name.c_str(), output ? output->c_str() : nullptr, nullptr, 0};
    struct PrintFont {
        HFONT value{editorFont(fontSize)};
        ~PrintFont() { if (value) DeleteObject(value); }
    } font;
    if (!font.value) throw std::runtime_error("Could not create the printer font.");
    SetLastError(ERROR_SUCCESS);
    if (StartDocW(dc, &doc) <= 0) {
        if (!output && GetLastError() == ERROR_CANCELLED) return;
        throw std::runtime_error("Could not start the print job.");
    }

    const auto last = std::min(target.pages.end, pages.size());
    const auto count = last > target.pages.start ? last - target.pages.start : 0;
    try {
        for (auto p = target.pages.start; p < last; ++p) {
            if (StartPage(dc) <= 0) throw std::runtime_error("The printer could not start a page.");
            SetMapMode(dc, MM_ANISOTROPIC);
            SetWindowExtEx(dc, 96, 96, nullptr);
            SetViewportExtEx(dc, dpiX, dpiY, nullptr);
            SetViewportOrgEx(dc, -GetDeviceCaps(dc, PHYSICALOFFSETX), -GetDeviceCaps(dc, PHYSICALOFFSETY), nullptr);
            const auto previous = SelectObject(dc, font.value);
            if (!previous || previous == HGDI_ERROR) throw std::runtime_error("The printer could not select the font.");
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(0, 0, 0));
            try {
                int y = paperMargin;
                for (const auto& row : pages[p].rows) {
                    const auto line = segment(text, row.source);
                    if (!drawTextRow(dc, line, metrics.positions(line), paperMargin, y))
                        throw std::runtime_error("The printer could not draw a line of text.");
                    y += paperLine;
                }
            } catch (...) {
                SelectObject(dc, previous);
                throw;
            }
            SelectObject(dc, previous);
            if (EndPage(dc) <= 0) throw std::runtime_error("The printer could not finish a page.");
            progress(static_cast<int>(990.0 * (p + 1 - target.pages.start) / count));
        }
        if (EndDoc(dc) <= 0) throw std::runtime_error("The printer could not finish the document.");
    } catch (...) {
        AbortDoc(dc);
        throw;
    }
}
} // namespace

std::vector<Page> preparePrint(std::wstring_view text) { return PrintMetrics{}.pages(text); }

PrintTarget::~PrintTarget() { if (dc) DeleteDC(dc); }
PrintTarget::PrintTarget(PrintTarget&& other) noexcept : dc(std::exchange(other.dc, nullptr)), pages(other.pages) {}

PrintTarget choosePrinter(HWND owner, std::size_t pages) {
    PRINTDLGW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.nMinPage = dialog.nFromPage = 1;
    dialog.nMaxPage = dialog.nToPage = static_cast<WORD>(std::min<std::size_t>(pages, 65535));
    dialog.Flags = PD_RETURNDC | PD_NOSELECTION | PD_USEDEVMODECOPIESANDCOLLATE;
    const bool accepted = PrintDlgW(&dialog);
    const auto error = accepted ? 0 : CommDlgExtendedError();
    if (accepted && dialog.hDevMode) {
        if (const auto mode = static_cast<DEVMODEW*>(GlobalLock(dialog.hDevMode))) {
            letterPortrait(*mode);
            if (const auto letter = ResetDCW(dialog.hDC, mode)) dialog.hDC = letter;
            GlobalUnlock(dialog.hDevMode);
        }
    }
    if (dialog.hDevMode) GlobalFree(dialog.hDevMode);
    if (dialog.hDevNames) GlobalFree(dialog.hDevNames);
    PrintTarget target;
    target.dc = dialog.hDC;
    if (error) throw std::runtime_error("The printer could not be opened.");
    if (!accepted) {
        if (target.dc) DeleteDC(std::exchange(target.dc, nullptr));
        return target;
    }
    target.pages = dialog.Flags & PD_PAGENUMS ? Range{static_cast<std::size_t>(dialog.nFromPage - 1), dialog.nToPage}
        : Range{0, pages};
    return target;
}

void printPages(PrintTarget& target, std::wstring_view title, std::wstring_view text,
                const std::vector<Page>& pages, const Progress& progress) {
    PrintMetrics metrics;
    spool(target, title, text, pages, nullptr, metrics, progress);
}

void exportPdf(std::wstring_view title, std::wstring_view text, const std::vector<Page>* prepared,
               const std::filesystem::path& path, const Progress& progress) {
    PrintMetrics metrics;
    const auto calculated = prepared ? std::vector<Page>{} : metrics.pages(text);
    const auto& pages = prepared ? *prepared : calculated;
    auto target = pdfPrinter(pages.size());
    PdfOutput output(path);
    progress(0);
    spool(target, title, text, pages, &output.file(), metrics, progress);
    // Release the printer context before waiting for its file handle to close.
    DeleteDC(std::exchange(target.dc, nullptr));
    output.publish(path);
    progress(1000);
}
} // namespace slate
