#include "editor.hpp"

#include <algorithm>

namespace slate {

std::vector<Range> Editor::foldedSections() const {
    std::vector<Range> sections;
    sections.reserve(folded_.size());
    for (const auto& fold : folded_) sections.push_back(fold.range());
    return sections;
}

std::optional<Range> Editor::sectionRange(SectionKey key) const {
    const auto fixed = std::find_if(folded_.begin(), folded_.end(),
        [&](const CollapsedSection& fold) { return fold.key == key; });
    if (fixed != folded_.end()) return fixed->range();
    return document_.structure().sectionAt(key);
}

void Editor::shiftFolds(Range replaced, Offset inserted) {
    for (auto& fold : folded_) {
        if (fold.key.start >= replaced.end) {
            fold.key.start = fold.key.start - replaced.length() + inserted;
            fold.end = fold.end - replaced.length() + inserted;
        }
    }
}

std::optional<SectionKey> Editor::foldedKey(const Projection::Fold& fold) const {
    return foldedKey(Range{fold.section, fold.sectionEnd ? fold.sectionEnd : fold.source.end});
}

std::optional<SectionKey> Editor::foldedKey(Range section) const {
    for (const auto& fold : folded_)
        if (fold.range() == section) return fold.key;
    return std::nullopt;
}

std::optional<SectionKey> Editor::outerFoldAt(Offset source) const {
    if (const auto* fold = projection_.foldCovering(source)) return foldedKey(*fold);
    return {};
}

Projection Editor::makeProjection(std::wstring_view text, const std::vector<Range>& folds,
                                 const std::vector<Page>* printed) const {
    if (folds.empty()) return {std::wstring(text), {}};
    return projectCompactFolds(text, folds, apparentRows(text, printed), settings_.workflow.hiddenInfo);
}

std::vector<Range> Editor::apparentRows(std::wstring_view text, const std::vector<Page>* printed) const {
    if (!settings_.paged && !settings_.wrap) return logicalRows(text);
    std::vector<Range> rows;
    if (settings_.paged) {
        const auto temporary = printed ? std::vector<Page>{} : makePages(text);
        const auto& pages = printed ? *printed : temporary;
        rows.reserve(pages.size() * linesPerPage);
        for (const auto& page : pages)
            for (const auto& row : page.rows) rows.push_back(row.source);
    } else {
        for (const auto& row : plainWrappedRows(text, logicalRows(text))) rows.push_back(row.source);
    }
    return rows;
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
    if (!settings_.paged && settings_.wrap && settings_.wrapSnap == WrapSnap::pageWidth) printedPages();
    if (folded_.empty()) projection_ = {document_.text(), {}};
    else {
        const auto rows = apparentRows(document_.text(), printed);
        std::erase_if(folded_, [&](const CollapsedSection& fold) {
            const auto section = fold.range();
            if (!section.length() || section.end > document_.text().size()) return true;
            const auto at = [&](Offset offset) {
                return std::lower_bound(rows.begin(), rows.end(), offset,
                    [](Range row, Offset start) { return row.start < start; });
            };
            return at(section.end) - at(section.start) <= 3;
        });
        projection_ = projectCompactFolds(document_.text(), foldedSections(), rows, settings_.workflow.hiddenInfo);
    }
    if (printed && !projection_.folds.empty()) foldedPages_ = projectPages(*printed, projection_);
    if (!printed) updatePlainLayout();
    projectionRevision_ = document_.revision();
}

void Editor::invalidateFolds() {
    projectionRevision_ = otherProjectionRevision_ = 0;
}

bool Editor::canFold(Range section) const {
    const auto rows = apparentRows(document_.text(), settings_.paged ? &printed_ : nullptr);
    const auto at = [&](Offset offset) {
        return std::lower_bound(rows.begin(), rows.end(), offset,
            [](Range row, Offset start) { return row.start < start; });
    };
    return at(section.end) - at(section.start) > 3;
}

std::optional<SectionKey> Editor::foldMarkerAt(POINT point) const {
    if (projection_.folds.empty() || !textUnder(point) || drag_ || placement_) return {};
    const auto page = settings_.paged ? pageUnder(point).value_or(0) : 0;
    const auto body = settings_.paged ? pageBody(page) : plainBody();
    const auto count = settings_.paged ? pages()[page].rows.size() : plain_.rows.size();
    const auto index = lineAtY(point.y, body.top, count);
    const auto row = settings_.paged ? pages()[page].rows[index].source : plain_.rows[index];
    const auto next = std::lower_bound(projection_.folds.begin(), projection_.folds.end(), row.start,
        [](const Projection::Fold& fold, Offset start) { return fold.marker.end <= start; });
    if (next == projection_.folds.end() || !next->marker.length() || next->marker.start < row.start || next->marker.end > row.end) return {};
    const auto positions = textPositions(segment(projection_.text, row));
    const auto top = body.top + pageUnit(static_cast<int>(index) * paperLine);
    const auto x = point.x - body.left;
    if (point.y < top || point.y >= body.top + pageUnit(static_cast<int>(index + 1) * paperLine) ||
        x < positions[next->marker.start - row.start] || x >= positions[next->marker.end - row.start]) return {};
    return foldedKey(*next);
}

void Editor::openFoldMenu(POINT point) {
    const auto handle = handleAt(point);
    if (!handle || popup_ != Popup::none) return;
    const auto key = handleKey(*handle);
    if (!handle->higher || key != sectionCycle_) clearSectionCycle();
    const auto section = *sectionRange(key);
    const auto outer = outerFoldAt(key.start);
    const bool folded = outer.has_value() || foldedKey(section).has_value();
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    addMenuItem(menu, folded ? showSection : hideSection, folded ? L"Show" : L"Hide", folded || canFold(section));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addMenuItem(menu, copySection, L"Copy");
    addMenuItem(menu, cutSection, L"Cut");
    addMenuItem(menu, cutPlaceSection, L"Place", section.length() > 0);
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
    case showSection: toggleFoldAt(outer.value_or(key)); break;
    case copySection: copy(false, section); break;
    case cutSection: copy(true, section); break;
    case cutPlaceSection: startCutPlacement(section); break;
    case pasteSection: paste(section); break;
    case removeSection: replace(section, {}); break;
    case liquifySection: transformText(Action::liquify, section); break;
    }
    SetFocus(edit_);
}

void Editor::expandForEdit(Range span) {
    if (folded_.empty()) return;
    const auto selected = selectionBackward_ ? document_.selection().start : document_.selection().end;
    const auto caret = span.start <= selected && selected <= span.end ? selected : span.start;
    const auto anchor = caretAt(caret);
    if (!std::erase_if(folded_, [&](const CollapsedSection& fold) {
        const auto section = fold.range();
        return span.length() ? span.start < section.end && section.start < span.end :
            section.start <= span.start && span.start <= section.end;
    })) return;
    invalidateFolds();
    synchronize(false);
    const auto now = caretAt(caret);
    if (anchor.y >= canvasTop() && anchor.y < canvasHeight_)
        scrollTo({viewportScroll_.x + now.x - anchor.x, viewportScroll_.y + now.y - anchor.y});
}

void Editor::toggleFoldAt(SectionKey key) {
    captureSelection();
    key = outerFoldAt(key.start).value_or(key);
    const auto section = sectionRange(key);
    if (!section) return;
    auto prior = historyView();
    auto before = caretAt(key.start);
    before.y = std::clamp<LONG>(before.y, canvasTop(), std::max(canvasTop(), canvasHeight_ - plainLine_));
    if (foldedKey(*section)) {
        std::erase_if(folded_, [&](const CollapsedSection& fold) { return fold.range() == section; });
    }
    else {
        if (!canFold(*section)) return;
        folded_.push_back({key, section->end});
    }
    document_.recordView(std::move(prior));
    typing_ = false;
    virtualCaret_.reset();
    invalidateFolds();
    synchronize(false);
    const auto after = caretAt(key.start);
    const auto scroll = scrollPosition();
    scrollTo({scroll.x + (settings_.paged ? after.x - before.x : 0), scroll.y + after.y - before.y});
    SetFocus(edit_);
}

} // namespace slate
