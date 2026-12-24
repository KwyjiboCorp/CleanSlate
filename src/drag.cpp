#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <limits>

namespace slate {

std::vector<Editor::CanvasRow> Editor::canvasRows(std::wstring_view source, const Projection& projection,
                                                   const std::vector<Page>& pages, const Spread& spread) const {
    std::vector<CanvasRow> rows;
    if (settings_.paged) {
        for (std::size_t page = 0; page < pages.size(); ++page) {
            const auto body = paperBody(spread.sheets[page]);
            for (std::size_t line = 0; line < pages[page].rows.size(); ++line) {
                rows.push_back({pages[page].rows[line].source,
                    {body.left, body.top + pageUnit(static_cast<int>(line) * paperLine)}});
            }
        }
    } else {
        const auto lines = logicalRows(projection.text);
        const auto left = marginOffset() + scale(gutterWidth + 10);
        const auto add = [&](Range row, bool hyphen) {
            rows.push_back({row, {left, plainTop() + pageUnit(static_cast<int>(rows.size()) * paperLine)}, hyphen});
        };
        if (!projection.folds.empty() && projection.folds.front().sectionEnd) {
            for (auto row : compactRows(apparentRows(source), projection)) add(row, false);
        } else if (settings_.wrap) {
            for (const auto& row : plainWrappedRows(projection.text, lines)) add(row.source, row.hyphen);
        } else {
            for (const auto line : lines) add(line, false);
        }
    }
    return rows;
}

POINT Editor::rowPoint(const std::vector<CanvasRow>& rows, Offset offset) const {
    const auto next = std::upper_bound(rows.begin(), rows.end(), offset,
        [](Offset value, const CanvasRow& row) { return value < row.text.start; });
    return (next == rows.begin() ? rows.front() : *std::prev(next)).origin;
}

std::vector<Range> Editor::dragSections(const MovePreview* move) const {
    std::vector<Range> sections;
    const auto add = [&](Range section) {
        if (move) {
            const auto start = move->map(section.start);
            const auto end = move->map(section.end - 1) + 1;
            const auto length = move->snapshot.text.size();
            section = {std::min({start, end, length}), std::min(std::max(start, end), length)};
        }
        if (!section.length()) return;
        sections.push_back(section);
    };
    for (const auto key : folded_) {
        if (const auto section = document_.structure().sectionAt(key)) add(*section);
    }
    if (drag_->compact) for (const auto group : drag_->groups) add(group);
    if (drag_->autoCompact && !drag_->compact) {
        if (move) sections.push_back(move->selectionRanges.front());
        else for (const auto& piece : drag_->pieces) add(piece.source);
    }
    return sections;
}

void Editor::beginDrag(const Handle& handle, POINT point, WPARAM buttons) {
    captureSelection();
    auto key = handleKey(handle);
    if (!handle.higher || key != sectionCycle_) clearSectionCycle();
    Drag session;
    session.origin = session.pointer = point;
    session.section = key;
    session.higherHandle = handle.higher;
    const bool movesSection = handle.higher || key.level > 1;
    session.shiftDown = (buttons & MK_SHIFT) || (GetKeyState(VK_SHIFT) & 0x8000);
    session.clickModifiers = ((buttons & MK_CONTROL) || (GetKeyState(VK_CONTROL) & 0x8000) ? MK_CONTROL : 0) | (session.shiftDown ? MK_SHIFT : 0);
    session.altDown = (GetKeyState(VK_MENU) & 0x8000) != 0;
    session.originalSelection = document_.selection();
    session.originalBackward = selectionBackward_;
    session.originalRanges = selectedRanges_;
    const auto& structure = document_.structure();
    const auto scope = structure.sectionAt(key).value_or(structure.paragraphs[handle.paragraph]);
    const auto selected = selectionRanges();
    const bool amongSelection = std::any_of(selected.begin(), selected.end(), [&](Range part) {
        return (part.start <= scope.start && scope.end <= part.end) ||
            (!movesSection && selected.size() > 1 && part.start < scope.end && scope.start < part.end);
    });
    session.pieces = amongSelection ? workflowFragments() : document_.fragments(std::vector{scope});
    if (session.pieces.empty()) session.pieces = document_.fragments(std::vector{scope});
    if (movesSection && key.level > 1) {
        const auto count = structure.paragraphs.size();
        std::vector<bool> included(count);
        for (const auto& piece : session.pieces) {
            auto first = groupAt(structure.paragraphs, piece.source.start);
            if (structure.paragraphs[first].end <= piece.source.start && first + 1 < count) ++first;
            const auto last = groupAt(structure.paragraphs, piece.source.end - 1);
            for (auto n = first; n <= last; ++n) included[n] = true;
        }
        session.pieces.clear();
        for (std::size_t n = 0; n < count;) {
            if (!included[n]) { ++n; continue; }
            const auto first = n++;
            while (n < count && included[n]) ++n;
            session.pieces.push_back({{structure.paragraphs[first].start, structure.paragraphs[n - 1].end}});
        }
    }
    session.groups = structure.groups(key.level);
    session.destination = session.pendingDestination = std::numeric_limits<std::size_t>::max();
    const auto index = settings_.paged ? pageUnder(point).value_or(0) : 0;
    const auto body = settings_.paged ? pageBody(index) : plainBody();
    session.grabbedSource = offsetAt({body.left, point.y}, index).offset;
    drag_ = std::move(session);
    SetCapture(workspace_);
    SetCursor(LoadCursorW(nullptr, IDC_HAND));
}

void Editor::startDragAnimation() {
    auto& drag = *drag_;
    drag.moved = true;
    selectedRanges_.clear();
    for (const auto& piece : drag.pieces) selectedRanges_.push_back(piece.source);
    selectedRanges_ = mergeRanges(std::move(selectedRanges_));
    document_.select(selectedRanges_.front());
    selectionBackward_ = false;
    typing_ = false;
    updateIndicators();
    const auto rows = apparentRows(document_.text(), settings_.paged ? &printedPages() : nullptr);
    Offset height = 0;
    for (const auto piece : mergeRanges(selectedRanges_)) {
        const auto first = std::lower_bound(rows.begin(), rows.end(), piece.start,
            [](Range row, Offset offset) { return row.end <= offset; });
        const auto end = std::lower_bound(first, rows.end(), piece.end,
            [](Range row, Offset offset) { return row.start < offset; });
        height += static_cast<Offset>(end - first);
    }
    drag.autoCompact = static_cast<double>(height) * plainLine_ * 100 >
        (canvasHeight_ - canvasTop()) * settings_.workflow.dragCollapsePercent;
    if (!refreshDragModifiers()) rebuildDrag(false);
    drag.lastTick = GetTickCount64();
    SetFocus(workspace_);
    SetTimer(window_, dragTimer, 16, nullptr);
}

bool Editor::refreshDragModifiers() {
    auto& drag = *drag_;
    const bool compact = drag.shiftDown;
    if (compact == drag.compact) return false;
    rebuildDrag(compact);
    return true;
}

void Editor::rebuildDrag(bool compact) {
    auto& drag = *drag_;
    const bool preserveAnchor = !drag.rows.empty();
    const bool preserveScroll = preserveAnchor && compact != drag.compact;
    const auto anchor = drag.snapTo;
    drag.compact = compact;
    const auto* printed = settings_.paged ? &printedPages() : nullptr;
    drag.view = makeProjection(document_.text(), dragSections(nullptr), printed);
    if (printed) {
        drag.pages = projectPages(*printed, drag.view);
        drag.spread = arrangePages(drag.pages, canvasWidth_);
    }
    const auto rows = canvasRows(document_.text(), drag.view, drag.pages, drag.spread);
    drag.rowCount = rows.size();
    drag.blockedDropBands.clear();
    for (const auto& fold : drag.view.folds) {
        if (!fold.marker.length()) continue;
        const auto first = drag.view.toDisplay(fold.section);
        const auto last = std::max(fold.secondRow.end, fold.lastRow.end) - 1;
        if (!settings_.paged) {
            const auto top = rowPoint(rows, first).y + plainLine_ / 2;
            const auto bottom = rowPoint(rows, last).y + plainLine_ / 2;
            if (top < bottom)
                drag.blockedDropBands.push_back({std::numeric_limits<LONG>::min(), top, std::numeric_limits<LONG>::max(), bottom});
            continue;
        }
        const auto firstPage = pageIndexAt(drag.pages, first);
        const auto lastPage = pageIndexAt(drag.pages, last);
        for (auto page = firstPage; page <= lastPage; ++page) {
            const auto& sheet = drag.pages[page];
            const auto bounds = drag.spread.sheets[page];
            const auto body = paperBody(bounds);
            const auto from = page == firstPage ? sheet.rowAt(first) : 0;
            const auto through = page == lastPage ? sheet.rowAt(last) : sheet.rows.size() - 1;
            const auto top = body.top + pageUnit(static_cast<int>(from) * paperLine) +
                (page == firstPage ? plainLine_ / 2 : 0);
            const auto bottom = body.top + pageUnit(static_cast<int>(through + 1) * paperLine) -
                (page == lastPage ? plainLine_ / 2 : 0);
            if (top < bottom) drag.blockedDropBands.push_back({bounds.left, top, bounds.right, bottom});
        }
    }
    drag.targets.clear();
    drag.dropOffsets.clear();
    const auto& structure = document_.structure();
    const auto add = [&](Offset offset, bool afterRow) {
        if (!drag.dropOffsets.empty() && drag.dropOffsets.back() == offset) return;
        if (const auto* folded = drag.view.foldCovering(offset); folded && offset > folded->section) return;
        auto at = rowPoint(rows, drag.view.toDisplay(offset));
        if (afterRow) at.y += plainLine_ / 2;
        drag.targets.push_back(at);
        drag.dropOffsets.push_back(offset);
    };
    const bool movesSection = drag.higherHandle || drag.section.level > 1;
    if (!movesSection) {
        if (document_.lineAt(structure.content.start).line >= 2) add(0, false);
        add(structure.content.start, false);
        for (std::size_t n = 0; n < structure.boundaries.size(); ++n) {
            const auto& gap = structure.boundaries[n];
            if (gap.strength > 1) add(gap.span.start, true);
            add(gap.span.end, false);
        }
    } else {
        for (auto paragraph : structure.paragraphs) add(paragraph.end, true);
    }
    add(structure.content.end, true);
    if (!movesSection && document_.paragraphStepTarget(0, structure.paragraphs.size() - 1, 1))
        add(document_.text().size(), false);
    drag.rows.clear();
    const auto displayedPiece = [&](const ParagraphFragment& part) {
        return Range{drag.view.toDisplay(part.source.start), drag.view.toDisplay(part.source.end)};
    };
    std::vector<Range> displayed;
    for (const auto& part : drag.pieces) displayed.push_back(displayedPiece(part));
    displayed = mergeRanges(std::move(displayed));
    if (displayed.empty()) {
        const auto source = drag.view.toDisplay(drag.section.start);
        displayed.push_back({source, std::min(source + 1, drag.view.text.size())});
    }
    const auto grabbed = drag.view.toDisplay(drag.grabbedSource);
    drag.heldOrigin = rowPoint(rows, displayed.front().start);
    if (!preserveAnchor) drag.grabOffset.x = drag.heldOrigin.x - scrollPosition().x - drag.origin.x;
    drag.placeholderHeight = 0;
    drag.floatingRows.clear();
    drag.floatingView.reset();
    drag.floatingWidth = 0;
    const auto dc = GetDC(workspace_);
    drag.rows.reserve(rows.size());
    for (auto item = rows.begin(); item != rows.end(); ++item) {
        const auto& row = *item;
        if (!row.text.length()) continue;
        const auto marker = std::lower_bound(drag.view.folds.begin(), drag.view.folds.end(), row.text.start,
            [](const Projection::Fold& fold, Offset position) { return fold.display.end <= position; });
        const bool dim = marker != drag.view.folds.end() && marker->marker.start <= row.text.start;
        const auto selected = std::lower_bound(displayed.begin(), displayed.end(), row.text.start,
            [](Range range, Offset offset) { return range.end <= offset; });
        for (auto span = selected; span != displayed.end() && span->start < row.text.end; ++span) {
            const auto part = Range{std::max(row.text.start, span->start), std::min(row.text.end, span->end)};
            drag.floatingRows.push_back({drag.placeholderHeight, part, row.hyphen && part.end == row.text.end});
            drag.placeholderHeight += plainLine_;
            const auto width = textPositions(segment(drag.view.text, part), dc).back();
            drag.floatingWidth = std::max(drag.floatingWidth, width);
        }
        drag.rows.push_back({row.text, dim, row.origin.x, static_cast<double>(row.origin.x), row.origin.x,
            row.origin.y, static_cast<double>(row.origin.y), row.origin.y, row.hyphen});
    }
    const auto hit = std::upper_bound(drag.floatingRows.begin(), drag.floatingRows.end(), grabbed,
        [](Offset offset, const Drag::FloatingRow& row) { return offset < row.text.start; });
    drag.grabOffset.y = (hit == drag.floatingRows.begin() ? 0 : -std::prev(hit)->y) - plainLine_ / 2;
    ReleaseDC(workspace_, dc);
    drag.sourceFloatingRows = drag.floatingRows;
    drag.sourceFloatingHeight = drag.placeholderHeight;
    drag.sourceFloatingWidth = drag.floatingWidth;
    drag.transition = 0;
    retargetDrag(drag.destination);
    if (preserveScroll) {
        // Keep the drop slot at the same screen coordinates when the temporary
        // folds change document height, even at the ends of the scroll range.
        viewportScroll_.y += drag.snapTo.y - anchor.y;
        if (settings_.paged) viewportScroll_.x += drag.snapTo.x - anchor.x;
    }
}

double Editor::dragProgress() const { return animationProgress(drag_->transition, 155); }

void Editor::retargetDrag(std::size_t destination) {
    auto& drag = *drag_;
    const auto progress = dragProgress();
    drag.destination = destination;
    drag.preview = destination < drag.dropOffsets.size() ?
        document_.previewSplice(drag.pieces, drag.dropOffsets[destination], drag.higherHandle || drag.section.level > 1,
            settings_.workflow.combinePartial, settings_.workflow.smartMerge) : std::nullopt;
    std::vector<CanvasRow> positions;
    Projection after;
    drag.snapTo = drag.heldOrigin;
    drag.placeholders.clear();
    drag.settledRows.clear();
    if (drag.preview) {
        const auto text = std::wstring_view(drag.preview->snapshot.text);
        auto printed = settings_.paged ? makePages(text) : std::vector<Page>{};
        after = makeProjection(text, dragSections(&*drag.preview), settings_.paged ? &printed : nullptr);
        if (settings_.paged) {
            drag.targetPages = after.folds.empty() ? std::move(printed) : projectPages(printed, after);
            drag.targetSpread = arrangePages(drag.targetPages, canvasWidth_);
        }
        positions = canvasRows(text, after, drag.targetPages, drag.targetSpread);
        const auto inserted = drag.preview->selectionRanges.front();
        const Range target{after.toDisplay(inserted.start), after.toDisplay(inserted.end)};
        drag.snapTo = rowPoint(positions, after.toDisplay(drag.preview->map(drag.pieces.front().source.start)));
        const int pitch = plainLine_;
        const int width = settings_.paged ? pageUnit(paperWidth - 2 * paperMargin) :
            canvasWidth_ - marginOffset() - scale(gutterWidth + 26);
        const auto first = std::lower_bound(positions.begin(), positions.end(), target.start,
            [](const CanvasRow& row, Offset offset) { return row.text.end < offset; });
        drag.floatingRows.clear();
        drag.placeholderHeight = drag.floatingWidth = 0;
        const auto dc = GetDC(workspace_);

        for (auto i = first; i != positions.end() && i->text.start < target.end; ++i) {
            const auto& row = *i;
            if (row.text.end == target.start && row.text.start < target.start) continue;
            const Range visible{std::max(row.text.start, target.start), std::min(row.text.end, target.end)};
            drag.floatingRows.push_back({drag.placeholderHeight, visible, row.hyphen && visible.end == row.text.end});
            drag.placeholderHeight += pitch;
            drag.floatingWidth = std::max(drag.floatingWidth, textPositions(segment(after.text, visible), dc).back());
            const auto x = row.origin.x - scale(4);
            const auto y = row.origin.y;
            const auto right = !settings_.paged && settings_.wrap ?
                std::min<LONG>(x + width, wrapTextEdge() + scrollPosition().x) : x + width;
            if (!drag.placeholders.empty() && drag.placeholders.back().left == x &&
                std::abs(drag.placeholders.back().bottom - y) <= 1)
                drag.placeholders.back().bottom = y + pitch;
            else drag.placeholders.push_back({x, y, right, y + pitch});
        }
        ReleaseDC(workspace_, dc);

    }

    for (auto& row : drag.rows) {
        row.from += (row.target - row.from) * progress;
        row.fromX += (row.targetX - row.fromX) * progress;
        POINT target{row.originX, row.origin};
        if (drag.preview) {
            const auto offset = drag.preview->map(drag.view.toSource(row.text.start));
            // A standalone marker shares the source endpoint of the visible line.
            // Match it to the last row of the folded marker in the new view.
            auto display = after.toDisplay(offset);
            if (row.marker) {
                const auto fold = std::lower_bound(after.folds.begin(), after.folds.end(), offset,
                    [](const Projection::Fold& entry, Offset value) { return entry.source.start < value; });
                if (fold != after.folds.end() && fold->source.start == offset) display = fold->display.end - 1;
            }
            target = rowPoint(positions, display);
        }
        row.target = target.y;
        row.targetX = target.x;
    }
    if (drag.preview) {
        const auto inserted = drag.preview->selectionRanges.front();
        const Range target{after.toDisplay(inserted.start), after.toDisplay(inserted.end)};
        std::erase_if(positions, [&](const CanvasRow& row) {
            return target.start <= row.text.start && row.text.start < target.end;
        });
        std::stable_sort(positions.begin(), positions.end(),
            [](const CanvasRow& left, const CanvasRow& right) { return left.origin.y < right.origin.y; });
        drag.settledRows = std::move(positions);
        drag.floatingView = std::move(after);
    }
    else {
        drag.floatingView.reset();
        drag.floatingRows = drag.sourceFloatingRows;
        drag.placeholderHeight = drag.sourceFloatingHeight;
        drag.floatingWidth = drag.sourceFloatingWidth;
    }
    drag.paintOrder.resize(drag.rows.size());
    std::iota(drag.paintOrder.begin(), drag.paintOrder.end(), 0);
    std::stable_sort(drag.paintOrder.begin(), drag.paintOrder.end(),
        [&](std::size_t lhs, std::size_t rhs) { return drag.rows[lhs].target < drag.rows[rhs].target; });
    drag.transition = GetTickCount64();
}

void Editor::dragTo(POINT point) {
    auto& drag = *drag_;
    if (drag.settling) return;
    drag.pointer = point;
    if (document_.structure().paragraphs.size() < 2) return;
    if (!drag.moved && std::abs(point.x - drag.origin.x) + std::abs(point.y - drag.origin.y) < scale(5)) return;
    if (!drag.moved) startDragAnimation();

    const auto scroll = scrollPosition();
    const POINT pointer{point.x + scroll.x, point.y + scroll.y};
    if (drag.targets.empty() || std::any_of(drag.blockedDropBands.begin(), drag.blockedDropBands.end(),
        [&](const RECT& band) { return PtInRect(&band, pointer); })) {
        drag.pendingDestination = std::numeric_limits<std::size_t>::max();
        SetCursor(LoadCursorW(nullptr, IDC_NO));
        repaintGutter();
        return;
    }
    SetCursor(LoadCursorW(nullptr, IDC_HAND));
    const auto key = [&](POINT world) -> std::pair<std::size_t, LONG> {
        if (!settings_.paged) return {0, world.y};
        const auto& spread = drag.spread;
        const int stride = pageUnit(paperWidth) + scale(pageGap);
        const auto col = std::clamp((static_cast<int>(world.x) - spread.left) / stride, 0, spread.columns - 1);
        const auto next = std::upper_bound(spread.rowTops.begin(), spread.rowTops.end(), world.y);
        const auto row = next == spread.rowTops.begin() ? 0 : next - spread.rowTops.begin() - 1;
        return {static_cast<std::size_t>(row) * spread.columns + col, world.y};
    };
    const int pitch = plainLine_;
    const POINT world{point.x + scroll.x, std::clamp<LONG>(point.y, canvasTop(), canvasHeight_) + scroll.y - pitch / 2};
    const auto found = std::lower_bound(drag.targets.begin(), drag.targets.end(), key(world),
        [&](POINT position, const auto& offset) { return key(position) < offset; });
    auto destination = static_cast<std::size_t>(found - drag.targets.begin());
    if (destination == drag.targets.size()) --destination;
    else if (destination && key(drag.targets[destination - 1]).first == key(world).first &&
        (key(drag.targets[destination]).first != key(world).first ||
         std::abs(drag.targets[destination - 1].y - world.y) <= std::abs(drag.targets[destination].y - world.y)))
        --destination;
    drag.pendingDestination = destination;
    repaintGutter();
}

void Editor::dragTick() {
    if (!drag_ || !drag_->moved) return;
    auto& drag = *drag_;
    if (drag.settling) {
        if (animationProgress(drag.snapStarted, 140) >= 1.0) completeDrag();
        else repaintGutter();
        return;
    }
    const auto now = GetTickCount64();
    const auto elapsed = now - drag.lastTick;
    drag.lastTick = now;
    const auto edge = scale(46);
    const auto y = drag.pointer.y;
    const auto outside = y < canvasTop() + edge ? y - canvasTop() - edge : y > canvasHeight_ - edge ? y - canvasHeight_ + edge : 0;
    if (outside) {
        drag.scrollRemainder += std::clamp(outside * 16.0, -1350.0, 1350.0) * elapsed / 1000.0;
        const int step = static_cast<int>(drag.scrollRemainder);
        drag.scrollRemainder -= step;
        if (step) {
            const auto old = scrollPosition().y;
            const auto limit = scrollbar(false).limit;
            const auto next = std::clamp(old + step, std::min(0L, old), std::max<LONG>(limit, old));
            viewportScroll_.y = next;
            if (old != next) dragTo(drag.pointer);
        }
    }
    const bool changed = drag.destination != drag.pendingDestination;
    if (changed) retargetDrag(drag.pendingDestination);
    if (changed || (drag.transition && now - drag.transition < 180)) repaintGutter();
}

void Editor::finishDrag(bool commit) {
    auto& drag = *drag_;
    if (drag.settling) return;
    if (!drag.moved) {
        const auto key = drag.section;
        const auto higher = drag.higherHandle;
        const bool ctrl = (drag.clickModifiers & MK_CONTROL) != 0;
        const bool shift = (drag.clickModifiers & MK_SHIFT) != 0;
        const bool alt = drag.altDown;
        drag_.reset();
        if (GetCapture() == workspace_) ReleaseCapture();
        if (commit) {
            pendingHandleClick_ = HandleClick{key, higher, ctrl, shift, alt};
            SetFocus(edit_);
            SetTimer(window_, handleClickTimer, GetDoubleClickTime(), nullptr);
        }
        return;
    }
    if (commit && drag.destination != drag.pendingDestination) retargetDrag(drag.pendingDestination);
    if (drag.compact) rebuildDrag(false);
    drag.settling = true;
    drag.dropped = commit && drag.preview.has_value();
    drag.snapFrom = {drag.pointer.x + drag.grabOffset.x, drag.pointer.y + drag.grabOffset.y};
    drag.snapStarted = GetTickCount64();
    if (!drag.dropped) {
        drag.destination = std::numeric_limits<std::size_t>::max();
        rebuildDrag(drag.compact);
    }
    if (GetCapture() == workspace_) ReleaseCapture();
    if (animationProgress(drag.snapStarted, 140) >= 1.0) completeDrag();
    else repaintGutter();
}

void Editor::completeDrag() {
    auto session = std::move(*drag_);
    drag_.reset();
    KillTimer(window_, dragTimer);
    if (session.dropped && session.preview) {
        selectedRanges_ = std::move(session.originalRanges);
        document_.select(session.originalSelection);
        selectionBackward_ = session.originalBackward;
        commitMove(std::move(*session.preview), session.pieces);
        clearMultipleSelection();
        updateTitle();
    } else {
        selectedRanges_ = std::move(session.originalRanges);
        document_.select(session.originalSelection);
        selectionBackward_ = session.originalBackward;
    }
    synchronize(false);
    SetFocus(edit_);
    repaintGutter();
}

void Editor::drawDrag(HDC dc, bool drawFloating) {
    if (!drag_ || !drag_->moved) return;
    const auto& drag = *drag_;
    const auto progress = dragProgress();
    const auto scroll = scrollPosition();
    std::vector<Range> held;
    for (const auto& piece : drag.pieces)
        held.push_back({drag.view.toDisplay(piece.source.start), drag.view.toDisplay(piece.source.end)});
    held = mergeRanges(std::move(held));
    const int pitch = plainLine_;
    const auto saved = SaveDC(dc);
    const int left = settings_.paged ? 0 : marginOffset() + scale(gutterWidth);
    IntersectClipRect(dc, drawFloating ? 0 : left, 0, drawFloating ? workspaceWidth_ : canvasWidth_, workspaceHeight_);
    SelectObject(dc, editFont_);
    SetBkMode(dc, TRANSPARENT);

    if (!drawFloating) {
        for (auto slot : drag.placeholders) {
            OffsetRect(&slot, -scroll.x, -scroll.y);
            if (!settings_.paged && settings_.wrap) slot.right = std::min<LONG>(slot.right, wrapTextEdge());
            if (IsRectEmpty(&slot)) continue;
            roundRect(dc, slot, scale(8), settings_.paged ? palette().line : palette().hover);
        }
        if (drag.floatingView && progress >= 1.0) {
            const auto first = std::lower_bound(drag.settledRows.begin(), drag.settledRows.end(), scroll.y - pitch + 1,
                [](const CanvasRow& row, int y) { return row.origin.y < y; });
            for (auto row = first; row != drag.settledRows.end() && row->origin.y < scroll.y + workspaceHeight_; ++row) {
                SetTextColor(dc, palette().ink);
                drawProjectedRow(dc, *drag.floatingView, row->text, row->origin.x - scroll.x,
                    row->origin.y - scroll.y, pitch, {}, row->hyphen);
            }
            RestoreDC(dc, saved);
            return;
        }
        for (auto slot : drag.placeholders) {
            OffsetRect(&slot, -scroll.x, -scroll.y);
            if (!settings_.paged && settings_.wrap) slot.right = std::min<LONG>(slot.right, wrapTextEdge());
            if (IsRectEmpty(&slot)) continue;
            ExcludeClipRect(dc, slot.left, slot.top, slot.right, slot.bottom);
        }
        const auto draw = [&](const Drag::RowMotion& row) {
            const auto part = std::lower_bound(held.begin(), held.end(), row.text.start,
                [](Range range, Offset offset) { return range.end <= offset; });
            if (part != held.end() && part->start <= row.text.start && row.text.end <= part->end) return;
            const int y = static_cast<int>(std::lround(row.from + (row.target - row.from) * progress)) - scroll.y;
            if (y + pitch <= 0 || y >= workspaceHeight_) return;
            const int x = static_cast<int>(std::lround(row.fromX + (row.targetX - row.fromX) * progress)) - scroll.x;
            int clip = 0;
            if (part != held.end() && part->start < row.text.end) {
                clip = SaveDC(dc);
                const auto positions = textPositions(segment(drag.view.text, row.text), dc);
                for (auto span = part; span != held.end() && span->start < row.text.end; ++span) {
                    const auto from = std::max(span->start, row.text.start) - row.text.start;
                    const auto to = std::min(span->end, row.text.end) - row.text.start;
                    ExcludeClipRect(dc, x + positions[from], y, x + positions[to], y + pitch);
                }
            }
            SetTextColor(dc, row.marker ? palette().muted : palette().ink);
            drawProjectedRow(dc, drag.view, row.text, x, y, pitch, {}, row.hyphen);
            if (clip) RestoreDC(dc, clip);
        };
        if (progress < 1.0) {
            for (const auto& row : drag.rows) draw(row);
        } else {
            const auto first = std::lower_bound(drag.paintOrder.begin(), drag.paintOrder.end(), scroll.y - pitch + 1,
                [&](std::size_t row, int y) { return drag.rows[row].target < y; });
            for (auto i = first; i != drag.paintOrder.end() && drag.rows[*i].target < scroll.y + workspaceHeight_; ++i)
                draw(drag.rows[*i]);
        }

        RestoreDC(dc, saved);
        return;
    }

    POINT floating{drag.pointer.x + drag.grabOffset.x,
        drag.pointer.y + std::max<LONG>(drag.grabOffset.y, -drag.placeholderHeight + pitch / 2)};
    if (drag.settling) {
        const auto snap = animationProgress(drag.snapStarted, 140);
        floating.x = drag.snapFrom.x + std::lround((drag.snapTo.x - scroll.x - drag.snapFrom.x) * snap);
        floating.y = drag.snapFrom.y + std::lround((drag.snapTo.y - scroll.y - drag.snapFrom.y) * snap);
    }
    const RECT outline{floating.x - scale(7), floating.y - scale(4),
        floating.x + drag.floatingWidth + scale(32), floating.y + drag.placeholderHeight + scale(5)};
    auto shadow = outline;
    OffsetRect(&shadow, scale(2), scale(3));
    roundRect(dc, shadow, scale(10), palette().line);
    roundRect(dc, outline, scale(10), palette().selection);

    const auto first = std::lower_bound(drag.floatingRows.begin(), drag.floatingRows.end(), -floating.y - pitch + 1,
        [](const Drag::FloatingRow& row, int y) { return row.y < y; });
    for (auto i = first; i != drag.floatingRows.end() && i->y + floating.y < workspaceHeight_; ++i) {
        SetTextColor(dc, palette().ink);
        drawProjectedRow(dc, drag.floatingView ? *drag.floatingView : drag.view, i->text, floating.x, floating.y + i->y, pitch, {}, i->hyphen);
    }
    RestoreDC(dc, saved);
}

} // namespace slate
