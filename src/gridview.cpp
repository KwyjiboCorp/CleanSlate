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
                if (!unit || unit > 0xffff || unit == L'\r' || hardLineBreak(static_cast<wchar_t>(unit)) || unit == L'\t') return {};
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

std::vector<ParagraphFragment> Editor::workflowFragments() const {
    if (!steppedFragments_.empty()) return steppedFragments_;
    auto selected = mergeRanges(selectionRanges());
    auto rectangles = retainedRectangles_;
    if (!rectanglePieces_.empty()) rectangles.push_back(rectanglePieces_);
    std::vector<ParagraphFragment> fragments;
    std::vector<Range> occupied;
    for (std::size_t n = 0; n < rectangles.size(); ++n) {
        const auto covered = mergeRanges(occupied);
        const auto add = [&](Range part) {
            fragments.push_back({part, false, false, n + 1});
            occupied.push_back(part);
        };
        for (const auto part : rectangles[n]) {
            auto cursor = part.start;
            for (const auto taken : covered) {
                if (taken.end <= cursor) continue;
                if (taken.start >= part.end) break;
                if (cursor < taken.start) add({cursor, taken.start});
                cursor = std::max(cursor, taken.end);
            }
            if (cursor < part.end) add({cursor, part.end});
        }
    }
    const auto covered = mergeRanges(std::move(occupied));
    std::vector<Range> remainder;
    auto first = covered.begin();
    for (auto part : selected) {
        while (first != covered.end() && first->end <= part.start) ++first;
        auto cursor = part.start;
        for (auto overlap = first; overlap != covered.end() && overlap->start < part.end; ++overlap) {
            if (overlap->start > cursor) remainder.push_back({cursor, overlap->start});
            cursor = std::max(cursor, overlap->end);
        }
        if (cursor < part.end) remainder.push_back({cursor, part.end});
    }
    auto linear = document_.fragments(remainder);
    fragments.insert(fragments.end(), linear.begin(), linear.end());
    std::vector<Offset> origins(rectangles.size() + 1);
    for (std::size_t n = 0; n < rectangles.size(); ++n)
        if (!rectangles[n].empty()) origins[n + 1] = rectangles[n].front().start;
    const auto start = [&](const ParagraphFragment& part) { return part.rectangle ? origins[part.rectangle] : part.source.start; };
    std::stable_sort(fragments.begin(), fragments.end(), [&](const auto& a, const auto& b) { return start(a) < start(b); });
    return fragments;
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
    rectanglePieces_.clear();
    retainedRectangles_.clear();
    steppedFragments_.clear();
    handleAnchor_.reset();
    handleSequence_.clear();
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
    auto rectangles = std::move(retainedRectangles_);
    if (!rectanglePieces_.empty()) rectangles.push_back(std::move(rectanglePieces_));
    clearMultipleSelection();
    retainedRectangles_ = std::move(rectangles);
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
    if (settings_.paged || settings_.wrap) {
        const auto limit = settings_.paged ? (paperWidth - 2 * paperMargin) / std::max(1, asciiAdvance_) : wrapColumns();
        point.column = std::min<Offset>(point.column, std::max(1, limit));
    }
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
    rectanglePieces_ = spans;
    std::erase_if(rectanglePieces_, [](Range span) { return !span.length(); });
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
        selectionGesture_ = historyView();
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
    finishSelectionGesture();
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
    const bool unfolded = projection_.folds.empty();
    if (includeRectangles && unfolded && retainedRectangleBreaks_.empty() && rectangleBase_.empty()) {
        if (const auto box = selectedBox()) return copyGrid(text, rectangleRows_, ranges, box);
    }
    const auto merged = mergeRanges({ranges.begin(), ranges.end()});
    auto copy = copyGridWithBreaks(text, lines, merged, includeRectangles ? rectangleBreaks() : std::vector<Offset>{});
    if (unfolded && (settings_.paged || settings_.wrap) && !merged.empty()) {
        std::vector<Range> rows;
        rows.reserve(gridRowCount());
        for (Offset n = 0; n < gridRowCount(); ++n) rows.push_back(gridRow(n).text);
        copy.grid = copyGrid(text, rows, merged).grid;
    }
    return copy;
}

bool Editor::writeSelectionClipboard(std::span<const Range> ranges, bool includeRectangles) {
    auto copied = copySelection(ranges, includeRectangles);
    if (includeRectangles && ((!rectangleAnchor_ && ranges.size() > 1) ||
        !rectangleBase_.empty() || !retainedRectangles_.empty()))
        copied.text = document_.fragmentText(workflowFragments(), settings_.workflow.combinePartial,
            settings_.workflow.smartMerge, settings_.workflow.mergeHyphenatedBreaks);
    return writeGridClipboard(copied);
}

bool Editor::writeGridClipboard(const GridCopy& selected, bool requireGrid) {
    if (selected.text.empty() && selected.grid.empty()) return false;
    const auto plain = lineEndings(selected.text, Newline::crlf);
    const auto data = encodeGrid(selected.grid);
    if (requireGrid && data.empty()) return false;
    const Clipboard clipboard(window_);
    if (!clipboard.open || !EmptyClipboard()) return false;
    if (!putClipboard(CF_UNICODETEXT, plain.c_str(), (plain.size() + 1) * sizeof(wchar_t))) return false;
    if (!data.empty() && putClipboard(gridFormat(), data.data(), data.size() * sizeof(data.front()))) return true;
    return !requireGrid;
}

void Editor::applyGridEdit(Snapshot snapshot, bool remapFolds, std::optional<HistoryView> before, bool showCaret) {
    document_.rememberView(before ? std::move(*before) : historyView());
    typing_ = false;
    selectionBackward_ = false;
    verticalGoal_.reset();
    clearSectionCycle();
    if (remapFolds && snapshot.text != document_.text()) {
        // Preserve folds wholly before or after the changed span.
        const auto change = difference(document_.text(), snapshot.text,
            {document_.text().size(), document_.text().size()}, snapshot.text.size());
        expandForEdit(change.replaced);
        shiftFolds(change.replaced, change.inserted.size());
    }
    document_.apply(std::move(snapshot));
    synchronize(showCaret);
    updateTitle();
}

Range Editor::preserveInlineTab(Range range, std::wstring_view inserted) const {
    const auto& text = document_.text();
    if (!settings_.preserveInlineTabs || virtualCaret_ || range.end >= text.size() ||
        text[range.end] != L'\t' || inserted.empty() ||
        inserted.find_first_of(L"\t\n\f") != inserted.npos) return range;
    const auto line = document_.lines()[document_.lineAt(range.start).line];
    if (range.end > line.end) return range;
    auto start = line.start;
    const auto row = gridRow(gridAt(range.start).line).text;
    const auto apparentStart = projection_.toSource(row.start);
    if (apparentStart >= line.start && apparentStart <= range.start) start = apparentStart;
    const auto before = gridColumns(segment(text, {start, range.end}));
    const auto after = gridColumns(segment(text, {start, range.start})) + gridColumns(inserted);
    if (after == nextColumn(L'\t', before)) ++range.end;
    return range;
}

void Editor::typeText(std::wstring_view inserted, bool consecutive) {
    if (selectedRanges_.empty()) {
        const auto range = preserveInlineTab(overtypeSpan(document_.selection(), inserted), inserted);
        replace(range, inserted, consecutive, activePage_);
    } else replaceSelected(inserted, TextEntry::typed);
}

void Editor::insertLineBreak(bool soft) {
    constexpr std::wstring_view softBreaks[] = {L"\n\u00a0", L"\n\u200b", L"\n "};
    replaceSelected(soft ? softBreaks[static_cast<std::size_t>(settings_.softBreakSpace)] : L"\n", TextEntry::newline);
}

void Editor::replaceSelected(std::wstring_view inserted, TextEntry entry) {
    const auto replacement = [&](Range range) {
        const auto line = document_.lines()[document_.lineAt(range.start).line];
        const auto prefix = segment(document_.text(), {line.start, std::min(range.start, line.end)});
        const auto end = prefix.find_first_not_of(L'\t');
        const auto indent = prefix.substr(0, end);
        std::wstring result(1, L'\n');
        result.append(indent);
        result.append(inserted.substr(1));
        return result;
    };
    const bool carryTabs = entry == TextEntry::newline && settings_.preserveNewlineTabs;
    if (selectedRanges_.empty()) {
        auto range = document_.selection();
        if (entry == TextEntry::typed) range = preserveInlineTab(range, inserted);
        if (carryTabs) replace(range, replacement(range));
        else replace(range, inserted);
        return;
    }
    const auto ranges = mergeRanges(selectionRanges());
    auto before = historyView();
    clearMultipleSelection();
    std::wstring text;
    text.reserve(document_.text().size());
    Offset cursor = 0, caret = 0;
    for (auto range = ranges.begin(); range != ranges.end(); ++range) {
        auto replaced = entry == TextEntry::typed ? preserveInlineTab(*range, inserted) : *range;
        if (std::next(range) != ranges.end()) replaced.end = std::min(replaced.end, std::next(range)->start);
        text.append(segment(document_.text(), {cursor, replaced.start}));
        if (carryTabs) text.append(replacement(replaced));
        else text.append(inserted);
        if (range == ranges.begin()) caret = text.size();
        cursor = replaced.end;
    }
    text.append(std::wstring_view(document_.text()).substr(cursor));
    applyGridEdit({std::move(text), {caret, caret}}, true, std::move(before));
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
    auto before = historyView();
    clearMultipleSelection();
    if (multiple) selectedRanges_ = std::move(change.ranges);
    const auto caret = multiple ? selectedRanges_.front() : change.ranges.front();
    applyGridEdit({std::move(change.text), caret}, true, std::move(before));
}

bool Editor::selectionContainsParagraphBreak() const {
    const auto& boundaries = document_.structure().boundaries;
    for (const auto range : selectionRanges()) {
        const auto first = std::lower_bound(boundaries.begin(), boundaries.end(), range.start,
            [](const Boundary& boundary, Offset start) { return boundary.span.start < start; });
        if (first != boundaries.end() && first->span.end <= range.end) return true;
    }
    return false;
}

void Editor::transformText(Action action, std::optional<Range> section) {
    captureSelection();
    const auto& original = document_.text();
    const auto& structure = document_.structure();
    const auto selected = mergeRanges(selectionRanges());
    auto active = section ? *section : document_.selection();
    auto selections = section ? std::vector<Range>{} : mergeRanges(selectedRanges_);
    struct Edit {
        Range range;
        std::wstring replacement;
        Offset resultStart{};
    };
    std::vector<Edit> edits;
    const auto apply = [&](std::wstring_view input) {
        std::wstring result;
        result.reserve(input.size());
        Offset cursor = 0;
        for (auto& edit : edits) {
            result.append(segment(input, {cursor, edit.range.start}));
            edit.resultStart = result.size();
            result.append(edit.replacement);
            cursor = edit.range.end;
        }
        result.append(input.substr(cursor));
        const auto map = [&](Offset source) {
            const auto next = std::upper_bound(edits.begin(), edits.end(), source,
                [](Offset offset, const Edit& edit) { return offset < edit.range.start; });
            if (next == edits.begin()) return source;
            const auto& edit = *std::prev(next);
            if (source < edit.range.end)
                return edit.resultStart + std::min(source - edit.range.start, edit.replacement.size());
            return edit.resultStart + edit.replacement.size() + source - edit.range.end;
        };
        active = {map(active.start), map(active.end)};
        for (auto& range : selections) range = {map(range.start), map(range.end)};
        edits.clear();
        return result;
    };

    std::optional<std::wstring> transformed;
    if (action == Action::liquify || action == Action::liquifyParagraphs ||
        action == Action::liquifyAll || action == Action::rewrapAll) {
        const bool paragraphs = action != Action::liquify;
        const auto& ranges = paragraphs ? structure.paragraphs : section ? std::vector{*section} : selected;
        auto selection = selected.begin();
        for (const auto range : ranges) {
            if (action == Action::liquifyParagraphs) {
                while (selection != selected.end() && selection->end <= range.start) ++selection;
                if (selection == selected.end() || selection->start >= range.end) continue;
            }
            const auto line = segment(original, range);
            auto flattened = inlinePaste(line, settings_.workflow.smartMerge && settings_.workflow.mergeHyphenatedBreaks);
            if (paragraphs) {
                if (flattened.empty()) continue;
                const auto indent = structure.paragraphIndent(range.start);
                flattened.insert(0, std::min(indent, line.size()), L'\t');
            }
            if (flattened != line) edits.push_back({range, std::move(flattened)});
        }
        if (!edits.empty()) transformed = apply(original);
    }

    if (action == Action::bakeWrapping || action == Action::bakeAll || action == Action::rewrapAll) {
        const std::wstring_view input = transformed ? std::wstring_view(*transformed) : original;
        const auto ranges = action == Action::bakeWrapping ? selected : std::vector{Range{0, input.size()}};
        auto selection = ranges.begin();
        std::optional<WrappedLine> previous;
        const auto add = [&](WrappedLine row) {
            if (previous && previous->source.end == row.source.start && previous->source.length()) {
                const auto at = row.source.start;
                while (selection != ranges.end() && selection->end <= at) ++selection;
                if (selection != ranges.end() && selection->start < at)
                    edits.push_back({{at, at}, previous->hyphen ? L"-\n" : L"\n"});
            }
            previous = row;
        };
        if (settings_.paged) {
            const auto consume = [&](const std::vector<Page>& pages) {
                for (const auto& page : pages)
                    for (const auto& line : page.rows) add({line.source});
            };
            if (transformed) consume(makePages(input));
            else consume(printedPages());
        } else {
            const auto lines = transformed ? logicalRows(input) : document_.lines();
            for (const auto& line : plainWrappedRows(input, lines)) add(line);
        }
        if (!edits.empty()) transformed = apply(input);
    }

    if (!transformed || *transformed == original) return;
    auto before = historyView();
    clearMultipleSelection();
    selectedRanges_ = std::move(selections);
    applyGridEdit({std::move(*transformed), active}, true, std::move(before));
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
        return plainWrappedRows(document_.text(), document_.lines());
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
        const auto mapped = projection_.toSource(row.start + at);
        anchor = {virtualCaret_ ? mapped : caret,
            static_cast<std::ptrdiff_t>(point.column) - static_cast<std::ptrdiff_t>(gridColumns(line.substr(0, at))),
            0, at == row.length() && at != 0 && (virtualCaret_ || mapped == caret)};
    }
    beginPlacement();
    placement_->anchor = anchor;
    placement_->grid = std::move(grid);
    refreshPlacement();
    const auto origin = placement_->sourceCaret;
    if (origin.y >= canvasTop() && origin.y < canvasHeight_) {
        const auto target = placementScreen(placement_->position);
        scrollTo({viewportScroll_.x + target.x - origin.x, viewportScroll_.y + target.y - origin.y});
    }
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
    beginPlacement();
    auto& place = *placement_;
    const auto source = caretAt(ranges.front().start);
    place.grid = std::move(lifted.grid);
    place.cut = std::move(ranges);
    place.mode = GridMode::overlap;
    place.position = lifted.origin;
    place.paged = settings_.paged;
    place.columns = !settings_.paged && settings_.wrap ? wrapColumns() : 0;
    place.layout = stageVisualGrid(document_.text(), std::move(rows), place.cut);
    place.anchor = placementAnchor(place.position);
    refreshPlacement();
    if (source.y >= canvasTop() && source.y < canvasHeight_) {
        const auto target = placementScreen(place.position);
        scrollTo({viewportScroll_.x + target.x - source.x, viewportScroll_.y + target.y - source.y});
    }
    movePlacement(place.position, true);
    SetFocus(edit_);
}

void Editor::beginPlacement() {
    releasePlacementInput();
    const auto selection = document_.selection();
    const auto caret = selectionBackward_ ? selection.start : selection.end;
    const auto screen = virtualCaret_ ? gridScreen(*virtualCaret_) : caretAt(caret, activePage_);
    placement_.emplace();
    auto& place = *placement_;
    place.sourceCaret = screen;
    place.sourceScroll = viewportScroll_;
    place.sourcePage = activePage_;
    place.sourceRow = activeRow_;
    place.sourceVirtual = virtualCaret_;
    place.sourcePaged = settings_.paged;
    place.sourceColumns = plain_.columns;
    place.sourceZoom = settings_.zoom;
}

void Editor::releasePlacementInput() {
    placementEnter_ = false;
    if (placement_) {
        placement_->grab.reset();
        placement_->outsidePress = false;
    }
    mouseSelection_.reset();
    retainedSelection_.reset();
    paragraphDoubleClick_.reset();
    finishRectangle();
    KillTimer(window_, selectionTimer);
    if (GetCapture() == workspace_) ReleaseCapture();
}

void Editor::refreshWorkspaceCursor() {
    POINT pointer{};
    if (GetCursorPos(&pointer) && WindowFromPoint(pointer) == workspace_)
        SendMessageW(workspace_, WM_SETCURSOR, reinterpret_cast<WPARAM>(workspace_), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
}

void Editor::eraseSelectionCells(std::vector<Range> ranges) {
    if (ranges.empty()) return;
    auto edit = blankGridCells(document_.text(), ranges);
    if (edit.placed.empty()) return;
    clearMultipleSelection();
    if (edit.placed.size() > 1) selectedRanges_ = std::move(edit.placed);
    applyGridEdit(std::move(edit.snapshot));
}

void Editor::abandonDestination(bool copy) {
    if (!placement_ || placementPrompt_) return;
    if (copy && !writeGridClipboard({gridClipboardText(placement_->grid), placement_->grid}, true)) return;
    auto cut = std::move(placement_->cut);
    finishPlacement(false);
    if (!cut.empty()) eraseSelectionCells(std::move(cut));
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
    GridWrap reflow;
    if (limit) {
        reflow = [&](std::wstring_view text) {
            if (!settings_.paged) return plainWrappedRows(text, logicalRows(text));
            std::vector<WrappedLine> rows;
            for (const auto& page : makePages(text))
                for (const auto& row : page.rows) rows.push_back({row.source});
            return rows;
        };
    }
    place.preview = previewGrid(place.layout, edit, static_cast<Offset>(std::max<std::ptrdiff_t>(0, through)), reflow);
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
    if (placementPrompt_) return true;
    if (!placementContains(point)) placement_->outsidePress = true;
    else {
        const auto hit = placementHit(point);
        const auto origin = placement_->position;
        placement_->grab = GridOrigin{hit.line - origin.line, hit.column - origin.column};
        placement_->grabPointer = point;
        SetCursor(grabbingCursor_);
    }
    SetCapture(workspace_);
    return true;
}

bool Editor::placementRelease(POINT point) {
    if (!placement_) return false;
    if (placementPrompt_) return true;
    const bool apply = placement_->outsidePress && !placementContains(point);
    if (placement_->grab) placementDrag(point);
    releasePlacementInput();
    if (apply) finishPlacement(true);
    else refreshWorkspaceCursor();
    return true;
}

void Editor::placementDrag(POINT point) {
    auto& previous = placement_->grabPointer;
    if (point.x == previous.x && point.y == previous.y) return;
    previous = point;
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
    if (placementPrompt_) return false;
    if (!placement_) return true;
    releasePlacementInput();
    bool bake = false;
    if (apply && placement_->preview.touchesWrap) {
        placementPrompt_ = true;
        const auto answer = MessageBoxW(window_,
            L"Some target lines wrap dynamically. Bake wrapping to preserve the preview?\n\n"
            L"Choose No to apply the placement and let the text reflow.",
            L"Place", MB_YESNOCANCEL | MB_ICONQUESTION);
        placementPrompt_ = false;
        if (answer != IDYES && answer != IDNO) {
            SetFocus(edit_);
            refreshWorkspaceCursor();
            repaintGutter();
            return false;
        }
        bake = answer == IDYES;
    }
    POINT destination{};
    if (apply) {
        destination = placementScreen(placement_->position);
        if (!placement_->placed.empty()) {
            const auto first = std::min_element(placement_->placed.begin(), placement_->placed.end(),
                [](Range left, Range right) { return left.start < right.start; });
            const auto point = gridPoint(placement_->view.text, placement_->preview.rows, first->start);
            destination = placementScreen({static_cast<std::ptrdiff_t>(point.line), static_cast<std::ptrdiff_t>(point.column)});
        }
    }
    auto place = std::move(*placement_);
    placement_.reset();
    if (apply && (!place.placed.empty() || !place.cut.empty())) {
        auto edit = commitVisualGrid(place.layout, place.preview,
            {{std::move(place.view.text), document_.selection()}, std::move(place.placed), {}}, bake);
        clearMultipleSelection();
        if (edit.placed.empty()) {
            const auto caret = std::min(place.cut.front().start, edit.snapshot.text.size());
            edit.snapshot.selection = {caret, caret};
        } else {
            auto ranges = mergeRanges(std::move(edit.placed));
            edit.snapshot.selection = ranges.front();
            if (ranges.size() > 1) selectedRanges_ = std::move(ranges);
        }
        const auto selection = edit.snapshot.selection;
        const bool anchor = destination.y >= canvasTop() && destination.y < canvasHeight_ &&
            destination.x >= 0 && destination.x < canvasWidth_;
        applyGridEdit(std::move(edit.snapshot), true, {}, !anchor);
        if (anchor) {
            const auto point = caretAt(selection.start);
            scrollTo({viewportScroll_.x + point.x - destination.x, viewportScroll_.y + point.y - destination.y});
        }
    } else {
        virtualCaret_.reset();
        layoutViewport();
        const bool sameLayout = place.sourcePaged == settings_.paged && place.sourceZoom == settings_.zoom &&
            (settings_.paged || place.sourceColumns == plain_.columns);
        if (sameLayout) {
            virtualCaret_ = place.sourceVirtual;
            synchronize(false, place.sourcePage, place.sourceRow);
            layoutViewport();
            scrollTo(place.sourceScroll);
        } else {
            synchronize(false);
            layoutViewport();
            const auto selection = document_.selection();
            const auto caret = caretAt(selectionBackward_ ? selection.start : selection.end, activePage_);
            scrollTo({viewportScroll_.x + caret.x - place.sourceCaret.x,
                viewportScroll_.y + caret.y - place.sourceCaret.y});
        }
    }
    layoutViewport();
    repaintGutter();
    SetFocus(edit_);
    refreshWorkspaceCursor();
    return true;
}

bool Editor::resolvePlacement() {
    if (placementPrompt_) return false;
    if (!placement_) return true;
    if (placement_->preview.touchesWrap) return finishPlacement(true);
    releasePlacementInput();
    placementPrompt_ = true;
    const auto answer = MessageBoxW(window_, L"Apply the pending placement?", L"Place",
        MB_YESNOCANCEL | MB_ICONQUESTION);
    placementPrompt_ = false;
    if (answer != IDYES && answer != IDNO) {
        SetFocus(edit_);
        refreshWorkspaceCursor();
        return false;
    }
    return finishPlacement(answer == IDYES);
}
} // namespace slate
