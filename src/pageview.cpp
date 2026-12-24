#include "editor.hpp"

#include <algorithm>
#include <cmath>

namespace slate {

int Editor::measureGlyph(HDC dc, std::wstring_view glyph) const {
    if (glyph == L"\u200b") return 0;
    if (glyph.size() == 1 && static_cast<unsigned>(glyph[0]) < asciiWidths_.size()) {
        auto& width = asciiWidths_[glyph[0]];
        if (width == 0) {
            SIZE size{};
            GetTextExtentPoint32W(dc, glyph.data(), 1, &size);
            width = size.cx;
        }
        return width;
    }
    const auto [item, inserted] = glyphWidths_.try_emplace(std::wstring(glyph), 0);
    if (inserted) {
        SIZE size{};
        GetTextExtentPoint32W(dc, glyph.data(), static_cast<int>(glyph.size()), &size);
        item->second = size.cx;
    }
    return item->second;
}

std::vector<Page> Editor::makePages(std::wstring_view text) const {
    const auto dc = GetDC(workspace_);
    const auto previous = SelectObject(dc, measureFont_);
    try {
        auto pages = paginate(text, [&](std::wstring_view glyph) { return measureGlyph(dc, glyph); }, asciiAdvance_);
        SelectObject(dc, previous);
        ReleaseDC(workspace_, dc);
        return pages;
    } catch (...) {
        SelectObject(dc, previous);
        ReleaseDC(workspace_, dc);
        throw;
    }
}

std::vector<int> Editor::textPositions(std::wstring_view line, HDC target) const {
    return textPositions(line, target, pageScale_);
}

std::vector<int> Editor::textPositions(std::wstring_view line, HDC target, double zoom) const {
    std::vector<int> positions(line.size() + 1, 0);
    const auto dc = target ? target : GetDC(workspace_);
    const auto previous = SelectObject(dc, measureFont_);
    const auto scaled = [&](int position) { return static_cast<int>(std::lround(zoom * position)); };
    const int tab = 4 * std::max(1, measureGlyph(dc, L" "));
    int pixel = 0;
    for (Offset start = 0; start < line.size();) {
        const auto next = nextGlyph(line, start);
        const auto glyph = line.substr(start, next - start);
        for (auto i = start + 1; i < next; ++i) positions[i] = scaled(pixel);
        pixel += glyph == L"\t" ? tab - pixel % tab : measureGlyph(dc, glyph);
        positions[next] = scaled(pixel);
        start = next;
    }
    SelectObject(dc, previous);
    if (!target) ReleaseDC(workspace_, dc);
    return positions;
}

Editor::Spread Editor::arrangePages(const std::vector<Page>& pages, int available) const {
    Spread result;
    const int side = scale(settings_.pagePadding);
    const int gap = scale(pageGap);
    const int width = pageUnit(paperWidth);
    const auto fits = [&](int count) { return available >= count * width + (count - 1) * gap + 2 * side; };
    result.columns = fits(4) && settings_.zoom == minimumZoom ? 4 : fits(2) ? 2 : 1;
    const auto used = std::min(result.columns, static_cast<int>(pages.size()));
    const auto spreadWidth = used * width + std::max(0, used - 1) * gap;
    result.left = std::max(side, (available - spreadWidth) / 2);
    result.width = result.left + spreadWidth + side;
    if (pages.empty()) return result;

    result.sheets.reserve(pages.size());
    result.firstRows.reserve(pages.size() + 1);
    result.firstRows.push_back(0);
    result.rowTops.reserve((pages.size() + result.columns - 1) / result.columns);
    int top = canvasTop() + scale(firstPageTop);
    for (std::size_t first = 0; first < pages.size(); first += result.columns) {
        result.rowTops.push_back(top);
        int rowHeight = 0;
        for (int col = 0; col < result.columns && first + col < pages.size(); ++col) {
            const auto left = result.left + col * (width + gap);
            const auto height = pageUnit(paperHeight - pages[first + col].hiddenRows * paperLine);
            result.sheets.push_back({left, top, left + width, top + height});
            result.firstRows.push_back(result.firstRows.back() + pages[first + col].rows.size());
            rowHeight = std::max(rowHeight, height);
        }
        top += rowHeight + gap;
    }
    result.height = top - gap + scale(24);
    return result;
}

const Editor::Spread& Editor::visibleSpread() const {
    if (placement_) return placement_->spread;
    return drag_ && drag_->moved ? (drag_->preview ? drag_->targetSpread : drag_->spread) : spread_;
}

std::size_t Editor::firstVisiblePage(const Spread& spread) const {
    const auto next = std::upper_bound(spread.rowTops.begin(), spread.rowTops.end(), viewportScroll_.y);
    const auto row = next == spread.rowTops.begin() ? 0 : next - spread.rowTops.begin() - 1;
    return static_cast<std::size_t>(row) * spread.columns;
}

RECT Editor::pageRect(std::size_t index) const {
    const auto& spread = visibleSpread();
    if (index >= spread.sheets.size()) return {};
    auto rect = spread.sheets[index];
    OffsetRect(&rect, -viewportScroll_.x, -viewportScroll_.y);
    return rect;
}

RECT Editor::paperBody(RECT sheet) const {
    InflateRect(&sheet, -pageUnit(paperMargin), -pageUnit(paperMargin));
    return sheet;
}

RECT Editor::pageBody(std::size_t index) const { return paperBody(pageRect(index)); }

std::optional<std::size_t> Editor::pageUnder(POINT point) const {
    if (point.x < 0 || point.x >= canvasWidth_ || point.y < 0 || point.y >= workspaceHeight_) return std::nullopt;
    const auto& spread = visibleSpread();
    for (auto i = firstVisiblePage(spread); i < spread.sheets.size(); ++i) {
        const auto rect = pageRect(i);
        if (rect.top > point.y) break;
        if (PtInRect(&rect, point)) return i;
    }
    return std::nullopt;
}

std::optional<std::size_t> Editor::textUnder(POINT point) const {
    if (settings_.paged) return pageUnder(point);
    if (point.x < marginOffset() + scale(gutterWidth) || point.x >= canvasWidth_ ||
        point.y < 0 || point.y >= workspaceHeight_) return std::nullopt;
    return 0;
}

std::size_t Editor::plainLineAt(Offset display) const {
    const auto row = std::upper_bound(plain_.rows.begin(), plain_.rows.end(), display,
        [](Offset value, Range span) { return value < span.start; });
    return row == plain_.rows.begin() ? 0 : static_cast<std::size_t>(row - plain_.rows.begin() - 1);
}

std::size_t Editor::lineAtY(int y, int top, std::size_t count) const {
    const auto distance = std::max(0, y - top);
    auto line = std::min(count - 1, static_cast<std::size_t>(distance / (pageScale_ * paperLine)));
    if (line + 1 < count && distance >= pageUnit(static_cast<int>(line + 1) * paperLine)) ++line;
    return line;
}

POINT Editor::caretAt(Offset source, std::optional<std::size_t> affinity) const {
    const auto display = projection_.toDisplay(source);
    auto body = plainBody();
    std::size_t line{};
    Range row;
    if (settings_.paged) {
        auto index = pageAt(display);
        if (affinity && *affinity < pages().size()) {
            const auto range = pages()[*affinity].source();
            if (range.start <= display && display <= range.end) index = *affinity;
        }
        const auto& page = pages()[index];
        const auto selection = document_.selection();
        const auto caret = selectionBackward_ ? selection.start : selection.end;
        line = page.rowAt(display, affinity == activePage_ && source == caret ? activeRow_ : std::nullopt);
        row = page.rows[line].source;
        body = pageBody(index);
    } else {
        line = plainLineAt(display);
        if (source == document_.selection().end && activeRow_ && *activeRow_ < plain_.rows.size()) {
            const auto preferred = plain_.rows[*activeRow_];
            if (preferred.start <= display && display <= preferred.end) line = *activeRow_;
        }
        row = plain_.rows[line];
    }
    const auto glyph = std::clamp(display, row.start, row.end);
    const auto positions = textPositions(segment(projection_.text, {row.start, glyph}));
    return {body.left + positions.back(), body.top + pageUnit(static_cast<int>(line) * paperLine)};
}

Editor::PageHit Editor::offsetAt(POINT point, std::size_t page) const {
    const auto body = settings_.paged ? pageBody(page) : plainBody();
    const auto count = settings_.paged ? pages()[page].rows.size() : plain_.rows.size();
    const auto line = lineAtY(point.y, body.top, count);
    const auto row = settings_.paged ? pages()[page].rows[line].source : plain_.rows[line];
    const auto text = segment(projection_.text, row);
    const auto positions = textPositions(text);
    const int x = point.x - body.left;
    auto glyph = static_cast<Offset>(std::lower_bound(positions.begin(), positions.end(), x) - positions.begin());
    if (glyph < positions.size() && glyph > 0) {
        const auto previous = previousGlyph(text, glyph);
        if (x < (positions[previous] + positions[glyph]) / 2) glyph = previous;
    }
    glyph = std::min(glyph, text.size());
    if (glyph > 0 && nextGlyph(text, glyph - 1) > glyph) --glyph;
    return {projection_.toSource(row.start + glyph), line};
}

void Editor::resetCaretBlink() {
    caretOn_ = true;
    const auto interval = GetCaretBlinkTime();
    if (GetFocus() == edit_ && interval && interval != INFINITE) {
        SetTimer(window_, caretTimer, interval, nullptr);
    }
    repaintGutter();
}

void Editor::clickPage(POINT point, WPARAM buttons) {
    const auto target = textUnder(point);
    if (!target) return;
    const bool multiple = (buttons & MK_CONTROL) || (GetKeyState(VK_CONTROL) & 0x8000);
    if (GetKeyState(VK_MENU) & 0x8000) {
        beginRectangle(gridHit(point), multiple);
        rectangleGrab_ = true;
        setRectangle(*rectangleAnchor_);
    } else {
        const auto [offset, row] = offsetAt(point, *target);
        const bool shiftDown = (buttons & MK_SHIFT) || (GetKeyState(VK_SHIFT) & 0x8000);
        const auto old = document_.selection();
        const auto anchor = shiftDown ? (selectionBackward_ ? old.end : old.start) : offset;
        mouseSelection_ = anchor;
        verticalGoal_.reset();
        selectionBackward_ = offset < anchor;
        typing_ = false;
        const Range range{std::min(anchor, offset), std::max(anchor, offset)};
        if (multiple) {
            retainSelectionForClick();
            setMultipleSelection(range);
        } else selectText(range);
        if (overtyping_ && !multiple && !shiftDown && !range.length()) moveOverwriteCaret(gridHit(point));
        else synchronize(true, *target, row);
    }
    SetCapture(workspace_);
    SetTimer(window_, selectionTimer, 30, nullptr);
}

void Editor::extendPageSelection(POINT point) {
    if (rectangleGrab_) {
        setRectangle(gridHit(point));
        return;
    }
    const auto target = textUnder(point);
    if (!target || !mouseSelection_) return;
    const auto anchor = *mouseSelection_;
    const auto [offset, row] = offsetAt(point, *target);
    selectionBackward_ = offset < anchor;
    const Range range{std::min(anchor, offset), std::max(anchor, offset)};
    if (retainedSelection_) setMultipleSelection(range);
    else selectText(range);
    synchronize(true, *target, row);
}

void Editor::scrollSelection() {
    if (!mouseSelection_ && !rectangleGrab_) return;
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    const auto delta = pointer.y < canvasTop() ? pointer.y - canvasTop() : pointer.y >= canvasHeight_ ? pointer.y - canvasHeight_ + 1 : 0;
    if (!delta || canvasHeight_ <= canvasTop()) return;
    scrollTo(false, viewportScroll_.y + std::clamp<LONG>(delta, -plainLine_ * 3, plainLine_ * 3));
    pointer.y = std::clamp<LONG>(pointer.y, canvasTop(), canvasHeight_ - 1);
    extendPageSelection(pointer);
}
void Editor::drawPage(HDC dc, std::size_t index, const Page& page) {
    const auto colors = palette();
    const auto rect = pageRect(index);
    auto shadow = rect;
    OffsetRect(&shadow, scale(2), scale(3));
    fill(dc, shadow, colors.line);
    fill(dc, rect, colors.paper);
    const auto brush = CreateSolidBrush(colors.line);
    FrameRect(dc, &rect, brush);
    DeleteObject(brush);
    const auto body = pageBody(index);

    if (!drag_ || !drag_->moved) {
        drawFoldBlocks(dc, body, &page);
        drawRows(dc, body, page.rows.size(), &page);
    }

    const auto previous = SelectObject(dc, uiFont_);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, colors.muted);
    const auto number = std::to_wstring(page.number);
    RECT footer{body.left, body.bottom, body.right, rect.bottom};
    DrawTextW(dc, number.c_str(), static_cast<int>(number.size()), &footer, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, previous);
}

RECT Editor::caretBox() const {
    if (rectangleActive() || virtualCaret_) {
        const auto point = gridScreen(rectangleActive() ?
            (movingRectangleAnchor_ ? *rectangleAnchor_ : rectangleCaret_) : *virtualCaret_);
        const auto inset = std::max(1, pageUnit(2));
        return {point.x, point.y + inset, point.x + advance_, point.y + plainLine_ - inset};
    }
    const auto selection = document_.selection();
    const auto start = selection.start;
    const auto point = caretAt(start, activePage_);
    int width = overtyping_ ? advance_ : 1;
    if (overtyping_) {
        const auto next = overtypeSpan({start, start}, L" ").end;
        if (next != start) {
            const auto after = caretAt(next, activePage_);
            width = after.y == point.y && after.x > point.x ? static_cast<int>(after.x - point.x) :
                std::max(1, textPositions(segment(document_.text(), {start, next})).back());
        }
    }
    const auto inset = std::max(1, pageUnit(2));
    const auto right = settings_.paged ? pageBody(activePage_).right : static_cast<LONG>(canvasWidth_);
    const auto x = point.x == right ? point.x - 1 : point.x;
    return {x, point.y + inset, x + width, point.y + plainLine_ - inset};
}

void Editor::drawRows(HDC dc, const RECT& body, std::size_t count, const Page* page) {
    if (!count) return;
    const auto saved = SaveDC(dc);
    const int clipLeft = page ? body.left : marginOffset() + scale(gutterWidth);
    const auto edge = page && settings_.workflow.hiddenInfo && !projection_.folds.empty()
        ? body.right + pageUnit(paperMargin) - scale(5) : body.right;
    IntersectClipRect(dc, clipLeft, std::max(0L, body.top), edge, body.bottom);
    RECT dirty{};
    if (GetClipBox(dc, &dirty) != NULLREGION) {
        const auto colors = palette();
        SelectObject(dc, editFont_);
        SetTextColor(dc, colors.ink);
        SetBkMode(dc, TRANSPARENT);
        const auto selection = document_.selection();
        const auto& view = placement_ ? placement_->view : projection_;
        std::vector<Range> displayed;
        if (!placement_) {
            for (const auto span : selectionRanges())
                displayed.push_back({projection_.toDisplay(span.start), projection_.toDisplay(span.end)});
        }
        const auto selected = placement_ ? std::span<const Range>(placement_->placed) : std::span<const Range>(displayed);
        const auto& plain = visiblePlain();
        const auto firstGridRow = page && placement_ ? (page->number - 1) * linesPerPage :
            page && rectangleActive() ? gridRowNumber(static_cast<std::size_t>(page - pages().data()), 0) : 0;
        const auto wrapTint = dark_ ? RGB(76, 82, 111) : RGB(214, 218, 241);
        for (auto line = lineAtY(dirty.top, body.top, count); line < count; ++line) {
            const auto y = body.top + pageUnit(static_cast<int>(line) * paperLine);
            if (y >= dirty.bottom) break;
            const auto span = page ? page->rows[line].source : plain.rows[line];
            const auto height = body.top + pageUnit(static_cast<int>(line + 1) * paperLine) - y;
            if (!placement_) drawRectangleShade(dc, firstGridRow + line, body.left, y, height);
            const auto tint = placement_ && placement_->layout.continued(firstGridRow + line) ?
                std::optional<COLORREF>(wrapTint) : std::nullopt;
            drawProjectedRow(dc, view, span, body.left, y, height, selected,
                !page && !plain.hyphens.empty() && plain.hyphens[line], tint);
        }
        const bool active = !placement_ && !rectangleActive() && !virtualCaret_ && (!page || page == &pages()[activePage_]);
        if (caretOn_ && active && GetFocus() == edit_ && !selection.length() && !hasSelection() && !textDrop_) {
            const auto box = caretBox();
            if (overtyping_) {
                const auto pen = CreateSolidBrush(colors.accent);
                FrameRect(dc, &box, pen);
                DeleteObject(pen);
            } else {
                stroke(dc, colors.accent, box.left, box.top, box.left, box.bottom);
            }
        }
    }
    RestoreDC(dc, saved);
}

} // namespace slate
