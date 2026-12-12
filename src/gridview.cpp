#include "editor.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <stdexcept>

namespace slate {
namespace {
constexpr Offset clipboardLimit = 64 * 1024 * 1024;
constexpr Offset maxGridColumn = 100000;

struct Clipboard {
    bool open;
    explicit Clipboard(HWND owner) : open(OpenClipboard(owner) != FALSE) {}
    ~Clipboard() { if (open) CloseClipboard(); }
};

struct LockedClipboardMemory {
    HANDLE memory;
    const void* data;
    explicit LockedClipboardMemory(UINT format)
        : memory(GetClipboardData(format)), data(memory ? GlobalLock(memory) : nullptr) {}
    ~LockedClipboardMemory() { if (data) GlobalUnlock(memory); }
};

UINT gridFormat() {
    static const auto format = RegisterClipboardFormatW(L"CleanSlate.TextGrid.1");
    return format;
}

bool putClipboard(UINT format, const void* bytes, std::size_t count) {
    if (!format) return false;
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, count);
    if (!memory) return false;
    if (const auto data = GlobalLock(memory)) {
        std::memcpy(data, bytes, count);
        GlobalUnlock(memory);
        if (SetClipboardData(format, memory)) return true;
    }
    GlobalFree(memory);
    return false;
}

// Clipboard format shared by Windows instances. Missing columns are transparent.
std::vector<std::uint32_t> encodeGrid(const TextGrid& grid) {
    std::vector<std::uint32_t> data;
    if (grid.rows.size() > clipboardLimit || grid.width > maxGridColumn) return data;
    data.push_back(static_cast<std::uint32_t>(grid.width));
    data.push_back(static_cast<std::uint32_t>(grid.rows.size()));
    for (const auto& row : grid.rows) {
        data.push_back(static_cast<std::uint32_t>(row.size()));
        for (const auto& [column, glyph] : row) {
            if (data.size() >= clipboardLimit / sizeof(std::uint32_t)) return {};
            data.push_back(static_cast<std::uint32_t>(column));
            data.push_back(static_cast<std::uint32_t>(glyph.size()));
            for (const auto unit : glyph) data.push_back(static_cast<std::uint32_t>(unit));
        }
    }
    return data;
}

TextGrid decodeGrid(std::span<const std::uint32_t> data) {
    if (data.size() < 2 || data[0] > maxGridColumn || data[1] > data.size() - 2) return {};
    TextGrid grid;
    grid.width = data[0];
    grid.rows.reserve(data[1]);
    const auto height = data[1];
    Offset offset = 2;
    for (Offset n = 0; n < height; ++n) {
        if (offset >= data.size()) return {};
        const auto count = data[offset++];
        if (count > grid.width || count > (data.size() - offset) / 3) return {};
        auto& row = grid.rows.emplace_back();
        row.reserve(count);
        for (Offset cell = 0; cell < count; ++cell) {
            if (offset + 2 >= data.size()) return {};
            const auto column = data[offset++];
            const auto length = data[offset++];
            if (column >= grid.width || (!row.empty() && column <= row.back().column) ||
                length < 1 || length > 2 || length > data.size() - offset) return {};
            std::wstring glyph;
            for (Offset i = 0; i < length; ++i) {
                const auto unit = data[offset++];
                if (!unit || unit > 0xffff || unit == L'\r' || unit == L'\n' || unit == L'\t') return {};
                glyph += static_cast<wchar_t>(unit);
            }
            if (nextGlyph(glyph, 0) != glyph.size()) return {};
            row.push_back({column, std::move(glyph)});
        }
    }
    return grid;
}

std::wstring clipboardText() {
    const LockedClipboardMemory item(CF_UNICODETEXT);
    if (!item.data) return {};
    const auto units = GlobalSize(item.memory) / sizeof(wchar_t);
    const auto text = static_cast<const wchar_t*>(item.data);
    return normalize(std::wstring_view(text, std::find(text, text + units, L'\0')));
}

TextGrid clipboardGrid() {
    const LockedClipboardMemory item(gridFormat());
    if (!item.data || GlobalSize(item.memory) > clipboardLimit) return {};
    const auto words = GlobalSize(item.memory) / sizeof(std::uint32_t);
    return decodeGrid({static_cast<const std::uint32_t*>(item.data), words});
}

} // namespace

std::vector<Range> Editor::selectionRanges() const {
    return selectedRanges_.empty() ? std::vector{document_.selection()} : selectedRanges_;
}

bool Editor::hasSelection() const {
    if (!selectedRanges_.empty()) return std::any_of(selectedRanges_.begin(), selectedRanges_.end(),
        [](Range span) { return span.length() > 0; });
    return document_.selection().length() > 0;
}

void Editor::clearMultipleSelection() {
    keyboardMoveLevel_.reset();
    selectedRanges_.clear();
    retainedSelection_.reset();
    rectangleAnchor_.reset();
    rectangleBase_.clear();
    rectangleRows_.clear();
    retainedRectangleBreaks_.clear();
    virtualCaret_.reset();
    rectangleGrab_ = keyboardRectangle_ = movingRectangleAnchor_ = false;
}

std::optional<GridBox> Editor::selectedBox() const {
    if (!rectangleAnchor_ || rectangleRows_.empty() || rectangleAnchor_->column == rectangleCaret_.column)
        return std::nullopt;
    auto box = gridBox(*rectangleAnchor_, rectangleCaret_);
    box.first.line = 0;
    box.last.line = rectangleRows_.size() - 1;
    return box;
}

std::vector<Offset> Editor::rectangleBreaks() const {
    auto breaks = retainedRectangleBreaks_;
    if (selectedBox()) {
        for (std::size_t row = 1; row < rectangleRows_.size(); ++row)
            breaks.push_back(rectangleRows_[row - 1].end);
    }
    return breaks;
}

void Editor::retainSelectionForClick() {
    auto ranges = mergeRanges(selectionRanges());
    auto breaks = rectangleBreaks();
    clearMultipleSelection();
    retainedSelection_ = std::move(ranges);
    retainedRectangleBreaks_ = std::move(breaks);
}

void Editor::setMultipleSelection(Range active) {
    clearSectionCycle();
    selectedRanges_ = *retainedSelection_;
    selectedRanges_.push_back(active);
    selectedRanges_ = mergeRanges(std::move(selectedRanges_));
    document_.select(active);
}

std::size_t Editor::gridRowCount() const {
    return settings_.paged ? spread_.firstRows.back() : plain_.rows.size();
}

std::size_t Editor::gridRowNumber(std::size_t page, std::size_t row) const {
    return settings_.paged ? spread_.firstRows[page] + row : row;
}

Editor::VisualRow Editor::gridRow(std::size_t line) const {
    line = std::min(line, gridRowCount() - 1);
    if (!settings_.paged) return {plain_.rows[line], 0, line};
    const auto& starts = spread_.firstRows;
    const auto page = static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), line) - starts.begin() - 1);
    const auto row = line - starts[page];
    return {pages()[page].rows[row].source, page, row};
}

GridPoint Editor::gridAt(Offset source, bool affinity) const {
    const auto display = projection_.toDisplay(source);
    auto page = settings_.paged ? pageAt(display) : 0;
    if (affinity && settings_.paged && activeRow_) {
        const auto bounds = pages()[activePage_].source();
        if (bounds.start <= display && display <= bounds.end) page = activePage_;
    }
    std::size_t index = settings_.paged ? pages()[page].rowAt(display, affinity ? activeRow_ : std::nullopt)
        : plainLineAt(display);
    if (!settings_.paged && affinity && activeRow_ && *activeRow_ < plain_.rows.size()) {
        const auto preferred = plain_.rows[*activeRow_];
        if (preferred.start <= display && display <= preferred.end) index = *activeRow_;
    }
    const auto line = gridRowNumber(page, index);
    const auto row = gridRow(line).text;
    return {line, gridColumns(segment(projection_.text, {row.start, std::clamp(display, row.start, row.end)}))};
}

Offset Editor::gridOffset(GridPoint point) const {
    if (point.line >= gridRowCount()) return document_.text().size();
    const auto row = gridRow(point.line).text;
    return projection_.toSource(row.start + columnOffset(segment(projection_.text, row), point.column));
}

GridPoint Editor::gridHit(POINT point) const {
    const auto page = settings_.paged ? pageUnder(point).value_or(activePage_) : 0;
    const auto body = settings_.paged ? pageBody(page) : plainBody();
    const auto count = settings_.paged ? pages()[page].rows.size() : plain_.rows.size();
    const auto extra = !settings_.paged || page + 1 == pages().size() ? 1000 : 0;
    const auto row = lineAtY(point.y, body.top, count + extra);
    const auto pixel = std::max<LONG>(0, point.x - body.left);
    return {gridRowNumber(page, row), std::min(maxGridColumn, static_cast<Offset>(
        std::llround(pixel / (pageScale_ * std::max(1, asciiAdvance_)))))};
}

GridPoint Editor::navigateGrid(GridPoint point, UINT key, bool structural) const {
    const auto count = gridRowCount();
    if (key == VK_HOME || key == VK_END) {
        if (structural) point.line = key == VK_HOME ? 0 : count - 1;
        point.column = key == VK_END && point.line < count ?
            gridColumns(segment(projection_.text, gridRow(point.line).text)) : 0;
    } else if (structural && (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN)) {
        const auto source = gridOffset(point);
        const auto& text = document_.text();
        const auto line = document_.lineAt(source).line;
        const auto& lines = document_.lines();
        auto target = source;
        const auto word = [](wchar_t unit) { return std::iswalnum(unit) || unit == L'_'; };
        if (key == VK_UP) target = source == lines[line].start && line ? lines[line - 1].start : lines[line].start;
        if (key == VK_DOWN) target = line + 1 < lines.size() ? lines[line + 1].start : text.size();
        if (key == VK_LEFT) {
            while (target && !word(text[target - 1])) target = previousGlyph(text, target);
            while (target && word(text[target - 1])) target = previousGlyph(text, target);
        }
        if (key == VK_RIGHT) {
            while (target < text.size() && word(text[target])) target = nextGlyph(text, target);
            while (target < text.size() && !word(text[target])) target = nextGlyph(text, target);
        }
        point = gridAt(target, false);
    } else if (key == VK_LEFT || key == VK_RIGHT) {
        if (key == VK_LEFT && point.column) --point.column;
        if (key == VK_RIGHT && point.column < maxGridColumn) ++point.column;
    } else {
        const auto step = key == VK_UP || key == VK_DOWN ? 1 :
            static_cast<std::size_t>(std::max(1, (canvasHeight_ - canvasTop()) / plainLine_ - 1));
        if (key == VK_UP || key == VK_PRIOR) point.line -= std::min(point.line, step);
        else point.line = std::min(count + 999, point.line + step);
    }
    return point;
}

bool Editor::gridNavigationKey(UINT key) {
    return key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN ||
        key == VK_HOME || key == VK_END || key == VK_PRIOR || key == VK_NEXT;
}

void Editor::beginRectangle(GridPoint point, bool additive) {
    if (additive) {
        retainSelectionForClick();
        rectangleBase_ = std::move(*retainedSelection_);
        retainedSelection_.reset();
    } else clearMultipleSelection();
    rectangleAdditive_ = additive;
    rectangleAnchor_ = rectangleCaret_ = point;
}

bool Editor::rectangleActive() const { return rectangleAnchor_ && (keyboardRectangle_ || rectangleGrab_); }

POINT Editor::gridScreen(GridPoint point) const {
    const auto row = gridRow(point.line);
    const auto body = settings_.paged ? pageBody(row.page) : plainBody();
    const auto extra = point.line >= gridRowCount() ? point.line - gridRowCount() + 1 : 0;
    return {body.left + pageUnit(static_cast<int>(point.column) * std::max(1, asciiAdvance_)),
        body.top + pageUnit(static_cast<int>(row.row + extra) * paperLine)};
}

void Editor::revealGrid(GridPoint point) {
    const auto caret = gridScreen(point);
    auto to = viewportScroll_;
    const auto left = settings_.paged ? scale(8) : marginOffset() + scale(gutterWidth + 10);
    if (caret.x < left) to.x += caret.x - left;
    if (caret.x + advance_ >= canvasWidth_) to.x += caret.x + advance_ - canvasWidth_ + scale(6);
    if (caret.y < canvasTop()) to.y += caret.y - canvasTop();
    if (caret.y + plainLine_ > canvasHeight_) to.y += caret.y + plainLine_ - canvasHeight_;
    scrollTo(to);
}

void Editor::moveOverwriteCaret(GridPoint point) {
    const auto row = gridRow(point.line);
    const auto offset = gridOffset(point);
    selectText({offset, offset});
    selectionBackward_ = typing_ = false;
    verticalGoal_.reset();
    const auto columns = gridColumns(segment(projection_.text, row.text));
    const bool softEnd = point.line + 1 < gridRowCount() && row.text.end == gridRow(point.line + 1).text.start;
    if (point.line >= gridRowCount() || point.column > columns || (point.column == columns && softEnd))
        virtualCaret_ = point;
    synchronize(false, row.page, row.row);
    layoutViewport();
    revealGrid(point);
    if (GetActiveWindow() == window_) SetFocus(edit_);
}

void Editor::setRectangle(GridPoint point, bool moveAnchor) {
    movingRectangleAnchor_ = moveAnchor;
    if (moveAnchor) rectangleAnchor_ = point;
    else rectangleCaret_ = point;
    const auto box = gridBox(*rectangleAnchor_, rectangleCaret_);
    rectangleRows_.clear();
    std::vector<Range> spans;
    if (box.first.column < box.last.column) {
        const auto last = std::min(gridRowCount() - 1, box.last.line);
        for (auto line = box.first.line; line <= last; ++line) {
            const auto row = gridRow(line).text;
            rectangleRows_.push_back({projection_.toSource(row.start), projection_.toSource(row.end)});
            spans.push_back({gridOffset({line, box.first.column}), gridOffset({line, box.last.column})});
        }
    }
    if (!rectangleBase_.empty()) {
        spans.insert(spans.end(), rectangleBase_.begin(), rectangleBase_.end());
        spans = mergeRanges(std::move(spans));
    }
    selectedRanges_ = std::move(spans);
    const auto caret = gridOffset(point);
    const auto row = gridRow(point.line);
    document_.select({caret, caret});
    selectionBackward_ = false;
    typing_ = false;
    verticalGoal_.reset();
    clearSectionCycle();
    synchronize(false, row.page, row.row);
    layoutViewport();
    if (keyboardRectangle_) {
        revealGrid(point);
        SetFocus(edit_);
    }
}

bool Editor::rectangleKey(UINT key, unsigned modifiers) {
    if (!gridNavigationKey(key)) return false;
    const bool continuing = keyboardRectangle_;
    if (!continuing) {
        const auto caret = selectionBackward_ ? document_.selection().start : document_.selection().end;
        beginRectangle(virtualCaret_ ? *virtualCaret_ : gridAt(caret), (modifiers & control) != 0);
        keyboardRectangle_ = true;
    }
    const bool anchor = (modifiers & shift) != 0;
    const auto point = anchor ? *rectangleAnchor_ : rectangleCaret_;
    const bool structural = (modifiers & control) &&
        (key == VK_HOME || key == VK_END || (continuing && !rectangleAdditive_));
    setRectangle(navigateGrid(point, key, structural), anchor);
    return true;
}

void Editor::finishRectangle() {
    if (!rectangleActive()) return;
    keyboardRectangle_ = rectangleGrab_ = movingRectangleAnchor_ = false;
    layoutViewport();
    repaintGutter();
}

void Editor::drawRectangleShade(HDC dc, std::size_t row, int x, int y, int height) const {
    if (!rectangleActive()) return;
    const auto box = gridBox(*rectangleAnchor_, rectangleCaret_);
    if (row < box.first.line || row > box.last.line) return;
    const auto pixel = [&](Offset column) { return x + pageUnit(static_cast<int>(column) * std::max(1, asciiAdvance_)); };
    fill(dc, {pixel(box.first.column), y, pixel(box.last.column), y + height}, palette().hover);
}

void Editor::drawVirtualRectangle(HDC dc) const {
    if (!rectangleActive()) return;
    const auto box = gridBox(*rectangleAnchor_, rectangleCaret_);
    const auto firstVirtual = gridRowCount();
    if (box.last.line < firstVirtual || box.first.column >= box.last.column) return;
    const auto left = gridScreen({firstVirtual, box.first.column});
    const auto right = gridScreen({firstVirtual, box.last.column});
    const auto top = left.y + pageUnit(static_cast<int>(std::max(box.first.line, firstVirtual) - firstVirtual) * paperLine);
    const auto bottom = left.y + pageUnit(static_cast<int>(box.last.line - firstVirtual + 1) * paperLine);
    const RECT area{std::max<LONG>(0, left.x), std::max<LONG>(canvasTop(), top),
        std::min<LONG>(canvasWidth_, right.x), std::min<LONG>(canvasHeight_, bottom)};
    if (!IsRectEmpty(&area)) fill(dc, area, palette().hover);
}

GridCopy Editor::copySelection(std::span<const Range> ranges, bool includeRectangles) const {
    const auto& text = document_.text();
    const auto& lines = document_.lines();
    if (!includeRectangles) return copyGrid(text, lines, ranges);
    if (retainedRectangleBreaks_.empty() && rectangleBase_.empty()) {
        if (const auto box = selectedBox()) return copyGrid(text, rectangleRows_, ranges, box);
    }
    return copyGridWithBreaks(text, lines, ranges, rectangleBreaks());
}

bool Editor::writeSelectionClipboard(std::span<const Range> ranges, bool includeRectangles) {
    const auto selected = copySelection(ranges, includeRectangles);
    if (selected.text.empty() && selected.grid.empty()) return false;
    const auto plain = lineEndings(selected.text, Newline::crlf);
    const auto data = encodeGrid(selected.grid);
    const Clipboard clipboard(window_);
    if (!clipboard.open || !EmptyClipboard()) return false;
    if (!putClipboard(CF_UNICODETEXT, plain.c_str(), (plain.size() + 1) * sizeof(wchar_t))) return false;
    if (!data.empty()) putClipboard(gridFormat(), data.data(), data.size() * sizeof(data.front()));
    return true;
}

void Editor::applyGridEdit(Snapshot snapshot, bool remapFolds) {
    typing_ = false;
    selectionBackward_ = false;
    verticalGoal_.reset();
    clearSectionCycle();
    if (remapFolds && snapshot.text != document_.text()) {
        // Preserve folds wholly before or after the changed span.
        const auto change = difference(document_.text(), snapshot.text,
            {document_.text().size(), document_.text().size()}, snapshot.text.size());
        const auto end = change.replaced.end;
        std::erase_if(folded_, [&](SectionKey key) {
            const auto section = document_.structure().sectionAt(key);
            return section && section->start < end && section->end > change.replaced.start;
        });
        for (auto& key : folded_) {
            if (key.start >= end) key.start = key.start - change.replaced.length() + change.inserted.size();
        }
    }
    document_.apply(std::move(snapshot));
    synchronize();
    updateTitle();
}

void Editor::replaceSelected(std::wstring_view inserted) {
    if (selectedRanges_.empty()) {
        replace(document_.selection(), inserted);
        return;
    }
    const auto ranges = selectionRanges();
    clearMultipleSelection();
    std::wstring text;
    text.reserve(document_.text().size());
    const Offset caret = ranges.front().start + inserted.size();
    Offset cursor = 0;
    for (const auto range : ranges) {
        text.append(segment(document_.text(), {cursor, range.start}));
        text.append(inserted);
        cursor = range.end;
    }
    text.append(std::wstring_view(document_.text()).substr(cursor));
    applyGridEdit({std::move(text), {caret, caret}});
}

void Editor::indent(bool increase) {
    captureSelection();
    if (virtualCaret_) {
        if (increase) replaceSelected(L"\t");
        return;
    }
    const auto ranges = selectionRanges();
    auto change = indentLines(document_.text(), document_.lines(), ranges, increase);
    if (change.text == document_.text()) return;
    const bool multiple = !selectedRanges_.empty();
    clearMultipleSelection();
    if (multiple) selectedRanges_ = std::move(change.ranges);
    const auto caret = multiple ? selectedRanges_.front() : change.ranges.front();
    applyGridEdit({std::move(change.text), caret});
}

void Editor::transformText(bool bake, bool whole, std::optional<Range> section) {
    captureSelection();
    const auto& text = document_.text();
    const auto ranges = section ? std::vector{*section} :
        whole ? (bake ? std::vector{Range{0, text.size()}} : document_.structure().paragraphs) :
        mergeRanges(selectionRanges());
    struct Edit {
        Range range;
        std::wstring replacement;
        Offset resultStart{};
    };
    std::vector<Edit> edits;
    if (bake) {
        std::size_t next = 0;
        std::optional<WrappedLine> previous;
        const auto row = [&](WrappedLine current) {
            if (previous && previous->source.end == current.source.start && previous->source.length()) {
                const auto at = current.source.start;
                while (next < ranges.size() && ranges[next].end <= at) ++next;
                if (next < ranges.size() && ranges[next].start < at)
                    edits.push_back({{at, at}, previous->hyphen ? L"-\n" : L"\n"});
            }
            previous = current;
        };
        if (settings_.paged) {
            for (const auto& page : printedPages())
                for (const auto& line : page.rows) row({line.source});
        } else {
            const auto columns = settings_.wrap ? wrapColumns() : storedWrapColumns();
            for (const auto& line : wrapLines(text, document_.lines(), columns)) row(line);
        }
    } else {
        for (auto range : ranges) {
            const auto original = segment(text, range);
            auto flattened = inlinePaste(original);
            if (whole) {
                if (flattened.empty()) continue;
                // Keep the tabs that contribute to the paragraph and collection order.
                const auto indent = document_.structure().sectionOrder({range.start, 1}) - 1;
                flattened.insert(0, std::min(indent, original.size()), L'\t');
            }
            if (flattened != original) edits.push_back({range, std::move(flattened)});
        }
    }
    if (edits.empty()) return;

    std::wstring result;
    result.reserve(text.size());
    Offset cursor = 0;
    for (auto& edit : edits) {
        result.append(segment(text, {cursor, edit.range.start}));
        edit.resultStart = result.size();
        result.append(edit.replacement);
        cursor = edit.range.end;
    }
    result.append(std::wstring_view(text).substr(cursor));
    const auto map = [&](Offset source) {
        const auto next = std::upper_bound(edits.begin(), edits.end(), source,
            [](Offset offset, const Edit& edit) { return offset < edit.range.start; });
        if (next == edits.begin()) return source;
        const auto& edit = *std::prev(next);
        if (source < edit.range.end)
            return edit.resultStart + std::min(source - edit.range.start, edit.replacement.size());
        return edit.resultStart + edit.replacement.size() + source - edit.range.end;
    };
    const auto old = section ? *section : document_.selection();
    const Range active{map(old.start), map(old.end)};
    auto selections = mergeRanges(selectedRanges_);
    for (auto& range : selections) range = {map(range.start), map(range.end)};
    clearMultipleSelection();
    if (!section) selectedRanges_ = std::move(selections);
    applyGridEdit({std::move(result), active});
}

const Editor::PlainLayout& Editor::visiblePlain() const { return placement_ ? placement_->plain : plain_; }
const std::vector<Page>& Editor::visiblePages() const { return placement_ ? placement_->pages : pages(); }

std::vector<WrappedLine> Editor::placementRows() {
    std::vector<WrappedLine> rows;
    if (settings_.paged) {
        const auto& printed = printedPages();
        for (const auto& page : printed)
            for (const auto& row : page.rows) rows.push_back({row.source});
    } else if (settings_.wrap) {
        return wrapLines(document_.text(), document_.lines(), wrapColumns());
    } else {
        for (auto line : document_.lines()) rows.push_back({line});
    }
    return rows;
}

void Editor::startPlacement() {
    placementClipboardDeadline_ = GetTickCount64() + 320;
    tryPlacementClipboard();
}

void Editor::cancelPlacementClipboard() {
    if (!placementClipboardDeadline_) return;
    placementClipboardDeadline_ = 0;
    KillTimer(window_, placementClipboardTimer);
}

void Editor::tryPlacementClipboard() {
    if (!placementClipboardDeadline_) return;
    if (busy() || rolled_ || placement_) {
        cancelPlacementClipboard();
        return;
    }
    TextGrid grid;
    bool retry = false;
    {
        const Clipboard clipboard(window_);
        if (!clipboard.open) retry = true;
        else {
            grid = clipboardGrid();
            if (grid.empty()) grid = textGrid(clipboardText());
            retry = grid.empty() && IsClipboardFormatAvailable(CF_UNICODETEXT);
        }
    }
    // Clipboard owners may still be publishing or rendering a format when the chord arrives.
    if (retry && GetTickCount64() < placementClipboardDeadline_ &&
        SetTimer(window_, placementClipboardTimer, 20, nullptr)) return;
    cancelPlacementClipboard();
    if (grid.empty()) return;
    captureSelection();
    const auto caret = selectionBackward_ ? document_.selection().start : document_.selection().end;
    const auto point = virtualCaret_ ? *virtualCaret_ : gridAt(caret);
    PlacementAnchor anchor;
    if (point.line >= gridRowCount()) {
        anchor = {document_.text().size(), static_cast<std::ptrdiff_t>(point.column),
            static_cast<std::ptrdiff_t>(point.line - gridRowCount() + 1)};
    } else {
        const auto row = gridRow(point.line).text;
        const auto line = segment(projection_.text, row);
        const auto at = virtualCaret_ ? columnOffset(line, point.column) :
            std::clamp(projection_.toDisplay(caret), row.start, row.end) - row.start;
        anchor = {projection_.toSource(row.start + at),
            static_cast<std::ptrdiff_t>(point.column) - static_cast<std::ptrdiff_t>(gridColumns(line.substr(0, at))),
            0, at == row.length() && at != 0};
    }
    placement_.emplace();
    placement_->anchor = anchor;
    placement_->grid = std::move(grid);
    refreshPlacement();
    movePlacement(placement_->position, true);
    SetFocus(edit_);
}

void Editor::startCutPlacement(std::optional<Range> section) {
    cancelPlacementClipboard();
    captureSelection();
    auto ranges = section ? std::vector{*section} : mergeRanges(selectionRanges());
    if (ranges.empty()) return;
    auto rows = placementRows();
    auto lifted = liftGrid(document_.text(), rows, ranges);
    if (lifted.grid.empty()) return;
    placement_.emplace();
    auto& place = *placement_;
    place.grid = std::move(lifted.grid);
    place.cut = std::move(ranges);
    place.mode = GridMode::overlap;
    place.position = lifted.origin;
    place.paged = settings_.paged;
    place.columns = !settings_.paged && settings_.wrap ? wrapColumns() : 0;
    place.layout = stageVisualGrid(document_.text(), std::move(rows), place.cut);
    place.anchor = placementAnchor(place.position);
    refreshPlacement();
    movePlacement(place.position, true);
    SetFocus(edit_);
}

Editor::PlacementAnchor Editor::placementAnchor(GridOrigin point) const {
    const auto& rows = placement_->layout.source;
    const auto last = static_cast<std::ptrdiff_t>(rows.size()) - 1;
    if (point.line < 0) return {0, point.column, point.line};
    if (point.line > last) return {document_.text().size(), point.column, point.line - last};
    const auto row = rows[point.line].source;
    const auto line = segment(document_.text(), row);
    const auto offset = columnOffset(line, static_cast<Offset>(std::max<std::ptrdiff_t>(0, point.column)));
    return {row.start + offset, point.column - static_cast<std::ptrdiff_t>(gridColumns(line.substr(0, offset))),
        0, offset == line.size() && !line.empty()};
}

GridOrigin Editor::placementOrigin(PlacementAnchor anchor) const {
    const auto& rows = placement_->layout.source;
    if (anchor.outside < 0) return {anchor.outside, anchor.column};
    if (anchor.outside > 0) return {static_cast<std::ptrdiff_t>(rows.size()) - 1 + anchor.outside, anchor.column};
    auto row = std::upper_bound(rows.begin(), rows.end(), anchor.source,
        [](Offset source, const WrappedLine& candidate) { return source < candidate.source.start; }) - 1;
    if (anchor.rowEnd && row != rows.begin() && row->source.start == anchor.source &&
        std::prev(row)->source.end == anchor.source) --row;
    const auto end = std::clamp(anchor.source, row->source.start, row->source.end);
    return {row - rows.begin(), anchor.column +
        static_cast<std::ptrdiff_t>(gridColumns(segment(document_.text(), {row->source.start, end})))};
}

void Editor::updatePlacementLayout(bool refresh) {
    auto& place = *placement_;
    const int columns = !settings_.paged && settings_.wrap ? wrapColumns() : 0;
    if (place.layout.rows.empty() || place.paged != settings_.paged || place.columns != columns) {
        place.layout = stageVisualGrid(document_.text(), placementRows(), place.cut);
        place.paged = settings_.paged;
        place.columns = columns;
        place.position = placementOrigin(place.anchor);
        refresh = true;
    }
    if (refresh) composePlacement();
}

int Editor::placementColumnLimit() const {
    return settings_.paged ? std::max(1, (paperWidth - 2 * paperMargin) / std::max(1, asciiAdvance_)) :
        settings_.wrap ? wrapColumns() : 0;
}

void Editor::composePlacement() {
    auto& place = *placement_;
    const auto limit = placementColumnLimit();
    auto edit = placeGrid(place.layout.text, place.layout.rows, place.grid, place.position, place.mode,
        limit ? std::optional<Offset>(limit) : std::nullopt);
    const auto through = place.position.line + static_cast<std::ptrdiff_t>(place.grid.rows.size());
    place.preview = previewGrid(place.layout, edit, static_cast<Offset>(std::max<std::ptrdiff_t>(0, through)));
    place.view.text = std::move(edit.snapshot.text);
    place.placed = std::move(edit.placed);
    if (settings_.paged) {
        place.pages.clear();
        for (Offset start = 0; start < place.preview.rows.size(); start += linesPerPage) {
            auto& page = place.pages.emplace_back();
            page.number = place.pages.size();
            const auto end = std::min(start + linesPerPage, place.preview.rows.size());
            for (auto row = start; row < end; ++row) page.rows.push_back({place.preview.rows[row]});
        }
    } else {
        place.plain.rows = place.preview.rows;
        place.plain.hyphens = place.preview.hyphens;
        place.plain.width = limit ? limit * std::max(1, asciiAdvance_) : plain_.width;
    }
}

void Editor::refreshPlacement() {
    updatePlacementLayout(true);
    layoutViewport();
    repaintGutter();
}

void Editor::movePlacement(GridOrigin position, bool reveal) {
    auto& place = *placement_;
    const auto limit = static_cast<std::ptrdiff_t>(maxGridColumn);
    const auto lines = static_cast<std::ptrdiff_t>(place.layout.rows.size());
    position.line = std::clamp(position.line, -limit, lines + 1000);
    position.column = std::clamp(position.column, -limit, limit);
    if (position != place.position) {
        place.position = position;
        place.anchor = placementAnchor(position);
        refreshPlacement();
    }
    if (!reveal) return;
    const auto point = placementScreen(place.position);
    auto scroll = viewportScroll_;
    if (point.y < canvasTop()) scroll.y += point.y - canvasTop();
    if (point.y + plainLine_ > canvasHeight_) scroll.y += point.y + plainLine_ - canvasHeight_;
    const auto left = settings_.paged ? scale(8) : marginOffset() + scale(gutterWidth + 10);
    if (point.x < left) scroll.x += point.x - left;
    if (point.x >= canvasWidth_ - advance_) scroll.x += point.x + advance_ - canvasWidth_;
    scrollTo(scroll);
}

POINT Editor::placementScreen(GridOrigin point) const {
    std::ptrdiff_t row = point.line;
    auto body = plainBody();
    if (settings_.paged) {
        const auto count = static_cast<std::ptrdiff_t>(placement_->pages.size());
        const auto page = std::clamp<std::ptrdiff_t>(row / linesPerPage, 0, count - 1);
        body = pageBody(static_cast<Offset>(page));
        row -= page * linesPerPage;
    }
    return {body.left + pageUnit(static_cast<int>(point.column) * std::max(1, asciiAdvance_)),
        body.top + pageUnit(static_cast<int>(row) * paperLine)};
}

GridOrigin Editor::placementHit(POINT point) const {
    const auto& place = *placement_;
    std::size_t page = 0;
    if (settings_.paged) {
        if (const auto under = pageUnder(point)) page = *under;
        else {
            auto closest = std::numeric_limits<LONG>::max();
            for (auto i = firstVisiblePage(place.spread); i < place.pages.size(); ++i) {
                const auto sheet = pageRect(i);
                const auto distance = std::abs(point.x - std::clamp(point.x, sheet.left, sheet.right)) +
                    std::abs(point.y - std::clamp(point.y, sheet.top, sheet.bottom));
                if (distance < closest) {
                    page = i;
                    closest = distance;
                }
                if (sheet.top > std::max<LONG>(point.y, workspaceHeight_)) break;
            }
        }
    }
    const auto body = settings_.paged ? pageBody(page) : plainBody();
    const auto column = static_cast<std::ptrdiff_t>(
        std::llround((point.x - body.left) / (pageScale_ * std::max(1, asciiAdvance_))));
    const auto distance = point.y - body.top;
    auto visual = static_cast<std::ptrdiff_t>(std::floor(distance / (pageScale_ * paperLine)));
    if (distance >= pageUnit(static_cast<int>(visual + 1) * paperLine)) ++visual;
    if (settings_.paged) {
        if (page > 0) visual = std::max<std::ptrdiff_t>(0, visual);
        if (page + 1 < place.pages.size()) visual = std::min<std::ptrdiff_t>(linesPerPage - 1, visual);
    }
    return {static_cast<std::ptrdiff_t>(page) * linesPerPage + visual, column};
}

bool Editor::placementPress(POINT point) {
    if (!placement_) return false;
    if (!placementContains(point)) return !finishPlacement(true);
    const auto hit = placementHit(point);
    const auto origin = placement_->position;
    placement_->grab = GridOrigin{hit.line - origin.line, hit.column - origin.column};
    SetCapture(workspace_);
    return true;
}

void Editor::placementDrag(POINT point) {
    const auto target = placementHit(point);
    const auto grab = *placement_->grab;
    movePlacement({target.line - grab.line, target.column - grab.column});
}

std::vector<Editor::PlacementSlice> Editor::placementSlices() const {
    std::vector<PlacementSlice> slices;
    const auto& place = *placement_;
    const auto origin = place.position;
    const auto right = origin.column + static_cast<std::ptrdiff_t>(place.grid.width);
    const auto end = origin.line + static_cast<std::ptrdiff_t>(place.grid.rows.size());
    const auto step = std::max(1, asciiAdvance_);
    const auto limit = placementColumnLimit();
    const auto add = [&](const RECT& body, std::ptrdiff_t row, LONG y, LONG height) {
        if (row < origin.line || row >= end || y + height <= canvasTop() || y >= canvasHeight_) return;
        const auto x = [&](std::ptrdiff_t c) { return body.left + pageUnit(static_cast<int>(c) * step); };
        const RECT bounds{x(origin.column), y, x(right), y + height};
        if (bounds.right <= 0 || bounds.left >= canvasWidth_) return;
        RECT solid{};
        if (row >= 0) {
            const LONG columnLimit = limit ? x(limit) : body.right;
            solid = {std::max(body.left, bounds.left), bounds.top,
                std::min({columnLimit, body.right, bounds.right, static_cast<LONG>(canvasWidth_)}), bounds.bottom};
        }
        slices.push_back({bounds, solid, static_cast<Offset>(row - origin.line), body.left});
    };
    const auto collect = [&](const RECT& body, std::ptrdiff_t offset, std::ptrdiff_t count) {
        const auto low = std::max<std::ptrdiff_t>(0, origin.line - offset);
        const auto high = std::min(end - offset, count);
        if (low >= high) return;
        const auto first = std::max(low, static_cast<std::ptrdiff_t>(lineAtY(canvasTop(), body.top, static_cast<Offset>(count))));
        for (auto n = first; n < high; ++n) {
            const auto y = body.top + pageUnit(static_cast<int>(n) * paperLine);
            if (y >= canvasHeight_) break;
            add(body, offset + n, y, body.top + pageUnit(static_cast<int>(n + 1) * paperLine) - y);
        }
    };
    if (origin.line < 0) {
        const auto body = settings_.paged ? pageBody(0) : plainBody();
        const int pitch = std::max(1, plainLine_);
        const auto from = std::max(origin.line, static_cast<std::ptrdiff_t>((canvasTop() - body.top) / pitch - 1));
        for (auto row = from; row < std::min<std::ptrdiff_t>(0, end); ++row)
            add(body, row, body.top + pageUnit(static_cast<int>(row) * paperLine), pitch);
    }
    if (settings_.paged) {
        for (auto page = firstVisiblePage(place.spread); page < place.pages.size() && pageRect(page).top < canvasHeight_; ++page)
            collect(pageBody(page), static_cast<std::ptrdiff_t>(page) * linesPerPage, place.pages[page].rows.size());
    } else {
        collect(plainBody(), 0, static_cast<std::ptrdiff_t>(place.preview.rows.size()));
    }
    return slices;
}

bool Editor::placementContains(POINT point) const {
    if (!placement_) return false;
    const auto slices = placementSlices();
    return std::any_of(slices.begin(), slices.end(), [&](const PlacementSlice& slice) {
        return PtInRect(&slice.bounds, point) != FALSE;
    });
}

void Editor::drawPlacement(HDC dc) const {
    if (!placement_) return;
    const auto slices = placementSlices();
    if (slices.empty()) return;
    const auto& colors = palette();
    const auto saved = SaveDC(dc);
    IntersectClipRect(dc, 0, canvasTop(), canvasWidth_, canvasHeight_);
    SetBkMode(dc, TRANSPARENT);

    // Tint only the part of the footprint outside the writable document.
    const auto& place = *placement_;
    const auto pixelDC = CreateCompatibleDC(dc);
    const auto pixel = pixelDC ? CreateCompatibleBitmap(dc, 1, 1) : nullptr;
    if (pixel) {
        const auto previous = SelectObject(pixelDC, pixel);
        fill(pixelDC, {0, 0, 1, 1}, colors.accent);
        for (const auto& slice : slices) {
            const auto clip = SaveDC(dc);
            if (!IsRectEmpty(&slice.solid))
                ExcludeClipRect(dc, slice.solid.left, slice.solid.top, slice.solid.right, slice.solid.bottom);
            const auto tint = [&](Offset from, Offset to) {
                const auto x = [&](Offset column) {
                    const auto cell = place.position.column + static_cast<std::ptrdiff_t>(column);
                    return slice.textLeft + pageUnit(static_cast<int>(cell) * std::max(1, asciiAdvance_));
                };
                const auto left = x(from);
                const auto width = x(to) - left;
                if (width > 0) AlphaBlend(dc, left, slice.bounds.top, width, slice.bounds.bottom - slice.bounds.top,
                    pixelDC, 0, 0, 1, 1, {AC_SRC_OVER, 0, 22, 0});
            };
            if (place.mode == GridMode::fill) tint(0, place.grid.width);
            else {
                const auto& row = place.grid.rows[slice.gridRow];
                auto cell = row.begin();
                while (cell != row.end()) {
                    const auto from = cell->column;
                    auto to = from + 1;
                    while (++cell != row.end() && cell->column == to) ++to;
                    tint(from, to);
                }
            }
            RestoreDC(dc, clip);
        }
        SelectObject(pixelDC, previous);
        DeleteObject(pixel);
    }
    if (pixelDC) DeleteDC(pixelDC);

    std::vector<RECT> outline;
    const auto solid = CreateRectRgn(0, 0, 0, 0);
    const auto row = CreateRectRgn(0, 0, 0, 0);
    for (const auto& slice : slices) {
        const auto& box = slice.bounds;
        if (!outline.empty() && outline.back().left == box.left && outline.back().right == box.right &&
            std::abs(outline.back().bottom - box.top) <= 1) outline.back().bottom = box.bottom;
        else outline.push_back(box);
        if (solid && row && !IsRectEmpty(&slice.solid)) {
            SetRectRgn(row, slice.solid.left, slice.solid.top, slice.solid.right + 1, slice.solid.bottom);
            CombineRgn(solid, solid, row, RGN_OR);
        }
    }
    const auto brush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const auto draw = [&](COLORREF color) {
        const auto pen = CreatePen(PS_DASH, 1, color);
        const auto old = SelectObject(dc, pen);
        for (const auto box : outline) Rectangle(dc, box.left, box.top, box.right + 1, box.bottom);
        SelectObject(dc, old);
        DeleteObject(pen);
    };
    const auto base = settings_.paged ? colors.desk : colors.canvas;
    const auto faint = [](BYTE background, BYTE foreground) { return (5 * background + foreground) / 6; };
    draw(RGB(faint(GetRValue(base), GetRValue(colors.accent)), faint(GetGValue(base), GetGValue(colors.accent)),
        faint(GetBValue(base), GetBValue(colors.accent))));
    if (solid && row) {
        ExtSelectClipRgn(dc, solid, RGN_AND);
        draw(colors.accent);
    }
    SelectObject(dc, brush);
    if (row) DeleteObject(row);
    if (solid) DeleteObject(solid);
    RestoreDC(dc, saved);
}

bool Editor::finishPlacement(bool apply) {
    if (!placement_) return true;
    bool bake = false;
    if (apply && placement_->preview.touchesWrap) {
        const auto answer = MessageBoxW(window_, L"Some target lines wrap dynamically. Bake-in the wrapping to preserve layout?",
            L"Paste & Place", MB_YESNOCANCEL | MB_ICONQUESTION);
        if (answer != IDYES && answer != IDNO) {
            SetFocus(edit_);
            return false;
        }
        bake = answer == IDYES;
    }
    auto place = std::move(*placement_);
    placement_.reset();
    if (GetCapture() == workspace_) ReleaseCapture();
    if (apply && (!place.placed.empty() || !place.cut.empty())) {
        auto edit = commitVisualGrid(place.layout, place.preview,
            {{std::move(place.view.text), document_.selection()}, std::move(place.placed), {}}, bake);
        clearMultipleSelection();
        if (edit.placed.empty()) {
            const auto caret = std::min(place.cut.front().start, edit.snapshot.text.size());
            edit.snapshot.selection = {caret, caret};
        } else if (edit.placed.size() > 1) {
            selectedRanges_ = std::move(edit.placed);
        }
        applyGridEdit(std::move(edit.snapshot));
    }
    layoutViewport();
    repaintGutter();
    SetFocus(edit_);
    return true;
}

bool Editor::resolvePlacement() {
    if (!placement_) return true;
    const auto answer = MessageBoxW(window_, L"Apply changes?", L"Paste & Place", MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer != IDYES && answer != IDNO) return false;
    return finishPlacement(answer == IDYES);
}
} // namespace slate
