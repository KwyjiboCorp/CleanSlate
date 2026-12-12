#include "editor.hpp"

#include <algorithm>

namespace slate {

std::vector<Range> Editor::foldedSections() const {
    std::vector<Range> sections;
    sections.reserve(folded_.size());
    for (const auto key : folded_) {
        if (const auto section = document_.structure().sectionAt(key)) sections.push_back(*section);
    }
    return sections;
}

std::optional<SectionKey> Editor::foldedKey(const Projection::Fold& fold) const {
    return foldedKey(Range{fold.section, fold.source.end});
}

std::optional<SectionKey> Editor::foldedKey(Range section) const {
    for (const auto key : folded_) {
        if (key.start == section.start && document_.structure().sectionAt(key) == section)
            return key;
    }
    return std::nullopt;
}

Projection Editor::makeProjection(std::wstring_view text, const std::vector<Range>& folds,
                                 const std::vector<Page>* printed) const {
    if (folds.empty()) return {std::wstring(text), {}};
    if (!settings_.paged) return projectFolds(text, folds, logicalRows(text));
    std::vector<Range> rows;
    const auto base = printed ? std::vector<Page>{} : makePages(text);
    const auto& pages = printed ? *printed : base;
    rows.reserve(pages.size() * linesPerPage);
    for (const auto& page : pages) {
        for (const auto& row : page.rows) rows.push_back(row.source);
    }
    const auto dc = GetDC(workspace_);
    const auto old = SelectObject(dc, measureFont_);
    const int space = std::max(1, measureGlyph(dc, L" "));
    int marker = space;
    for (const auto unit : foldMarker) marker += measureGlyph(dc, std::wstring_view(&unit, 1));
    const int room = paperWidth - 2 * paperMargin - marker;
    auto projection = projectFolds(text, folds, rows, [&](Range row) {
        int width = 0;
        auto at = row.start;
        while (at < row.end) {
            const auto next = nextGlyph(text, at);
            width += text[at] == L'\t' ? 4 * space - width % (4 * space) : measureGlyph(dc, text.substr(at, next - at));
            if (width > room) break;
            at = next;
        }
        return at;
    });
    SelectObject(dc, old);
    ReleaseDC(workspace_, dc);
    return projection;
}

const std::vector<Page>& Editor::printedPages() {
    if (printRevision_ != document_.revision()) {
        printed_ = makePages(document_.text());
        printRevision_ = document_.revision();
    }
    return printed_;
}

void Editor::refreshProjection() {
    if (projectionRevision_ == document_.revision()) return;
    const auto* printed = settings_.paged ? &printedPages() : nullptr;
    projection_ = makeProjection(document_.text(), foldedSections(), printed);
    if (printed && !projection_.folds.empty()) foldedPages_ = projectPages(*printed, projection_);
    if (!printed) updatePlainLayout();
    projectionRevision_ = document_.revision();
}

void Editor::invalidateFolds() {
    projectionRevision_ = otherProjectionRevision_ = 0;
}

bool Editor::canFold(Range section) const {
    if (!settings_.paged) {
        const auto line = std::min(document_.lineAt(section.start).line, document_.lines().size() - 1);
        return document_.lines()[line].end < section.end;
    }
    const auto next = std::upper_bound(printed_.begin(), printed_.end(), section.start,
        [](Offset source, const Page& page) { return source < page.source().start; });
    const auto& page = next == printed_.begin() ? printed_.front() : *std::prev(next);
    return page.rows[page.rowAt(section.start)].source.end < section.end;
}

void Editor::openFoldMenu(POINT point) {
    const auto handle = handleAt(point);
    if (!handle || popup_ != Popup::none) return;
    const auto key = handleKey(*handle);
    if (!handle->higher || key != sectionCycle_) clearSectionCycle();
    else cancelSectionClick();
    const auto section = *document_.structure().sectionAt(key);
    const bool folded = foldedKey(section).has_value();
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    addMenuItem(menu, folded ? showSection : hideSection, folded ? L"Show" : L"Hide", folded || canFold(section));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addMenuItem(menu, copySection, L"Copy");
    addMenuItem(menu, cutSection, L"Cut");
    addMenuItem(menu, cutPlaceSection, L"Cut & Place", section.length() > 0);
    addMenuItem(menu, pasteSection, key.level > 1 ? L"Paste (replace section)" : L"Paste (replace paragraph)",
        IsClipboardFormatAvailable(CF_UNICODETEXT));
    addMenuItem(menu, removeSection, key.level > 1 ? L"Delete section" : L"Delete paragraph");
    if (!handle->higher) addMenuItem(menu, liquifySection, L"Liquify", section.length() > 0);
    ClientToScreen(workspace_, &point);
    popup_ = Popup::section;
    const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr);
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    switch (selected) {
    case hideSection:
    case showSection: toggleFoldAt(key); break;
    case copySection: copy(false, section); break;
    case cutSection: copy(true, section); break;
    case cutPlaceSection: startCutPlacement(section); break;
    case pasteSection: paste(section); break;
    case removeSection: replace(section, {}); break;
    case liquifySection: transformText(false, false, section); break;
    }
    SetFocus(edit_);
}

void Editor::toggleFoldAt(SectionKey key) {
    captureSelection();
    const auto section = document_.structure().sectionAt(key);
    if (!section) return;
    auto before = caretAt(key.start);
    before.y = std::clamp<LONG>(before.y, canvasTop(), std::max(canvasTop(), canvasHeight_ - plainLine_));
    if (foldedKey(*section)) {
        std::erase_if(folded_, [&](SectionKey candidate) {
            return candidate.start == key.start && document_.structure().sectionAt(candidate) == section;
        });
    }
    else {
        if (!canFold(*section)) return;
        folded_.push_back(key);
    }
    virtualCaret_.reset();
    invalidateFolds();
    synchronize(false);
    const auto after = caretAt(key.start);
    const auto scroll = scrollPosition();
    scrollTo({scroll.x + (settings_.paged ? after.x - before.x : 0), scroll.y + after.y - before.y});
    SetFocus(edit_);
}

} // namespace slate
