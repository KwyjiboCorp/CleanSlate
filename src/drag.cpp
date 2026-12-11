#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace slate {

std::vector<Editor::CanvasRow> Editor::canvasRows(const Projection& projection,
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
        if (settings_.wrap) {
            for (const auto& row : wrapLines(projection.text, lines, wrapColumns())) add(row.source, row.hyphen);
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
    const auto add = [&](Range section, std::size_t level) {
        if (move) {
            const auto start = level > move->level ? move->mapSlot(section.start) : move->map(section.start);
            const auto end = level > move->level ? move->mapSlot(section.end) : move->map(section.end);
            section = {std::min(start, end), std::max(start, end)};
        }
        sections.push_back(section);
    };
    for (const auto key : folded_) {
        if (const auto section = document_.structure().sectionAt(key)) add(*section, document_.structure().sectionOrder(key));
    }
    if (drag_->compact) for (const auto group : drag_->groups) add(group, document_.structure().sectionOrder(drag_->section));
    return sections;
}

void Editor::beginDrag(const Handle& handle, POINT point) {
    captureSelection();
    auto key = handleKey(handle);
    if (!handle.higher || key != sectionCycle_) clearSectionCycle();
    else if (pendingSectionClick_) {
        // Windows delivers WM_LBUTTONDBLCLK in place of a qualifying second down.
        applySectionClick();
        key = handleKey(handle);
    }
    Drag session;
    session.origin = session.pointer = point;
    session.section = key;
    session.higherHandle = handle.higher;
    session.controlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    session.shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    session.groups = document_.structure().dragGroups(key, false);
    session.from = groupAt(session.groups, key.start);
    session.destination = session.pendingDestination = session.from;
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
    document_.select(drag.groups[drag.from]);
    selectionBackward_ = false;
    typing_ = false;
    updateIndicators();
    if (!refreshDragModifiers()) rebuildDrag(false);
    drag.lastTick = GetTickCount64();
    SetFocus(workspace_);
    SetTimer(window_, dragTimer, 16, nullptr);
}

bool Editor::refreshDragModifiers() {
    auto& drag = *drag_;
    const bool paragraphDrops = drag.controlDown && document_.structure().sectionOrder(drag.section) > 1;
    const bool compact = !paragraphDrops && drag.shiftDown;
    if (paragraphDrops == drag.paragraphDrops && compact == drag.compact) return false;
    if (paragraphDrops != drag.paragraphDrops) {
        const auto anchor = drag.destination < drag.groups.size()
            ? drag.groups[drag.destination].start : document_.structure().content.end;
        drag.paragraphDrops = paragraphDrops;
        drag.groups = document_.structure().dragGroups(drag.section, paragraphDrops);
        drag.from = groupAt(drag.groups, drag.section.start);
        drag.destination = static_cast<std::size_t>(std::lower_bound(drag.groups.begin(), drag.groups.end(), anchor,
            [](Range group, Offset start) { return group.start < start; }) - drag.groups.begin());
        drag.pendingDestination = drag.destination;
    }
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
    const auto rows = canvasRows(drag.view, drag.pages, drag.spread);
    drag.rowCount = rows.size();
    drag.targets.clear();
    for (const auto group : drag.groups) drag.targets.push_back(rowPoint(rows, drag.view.toDisplay(group.start)));
    drag.heldOrigin = drag.targets[drag.from];
    auto end = rowPoint(rows, drag.view.toDisplay(drag.groups.back().end));
    end.y += plainLine_;
    drag.targets.push_back(end);
    drag.rows.clear();
    const auto held = drag.groups[drag.from];
    const Range displayed{drag.view.toDisplay(held.start), drag.view.toDisplay(held.end)};
    const auto firstHeld = std::lower_bound(rows.begin(), rows.end(), displayed.start,
        [](const CanvasRow& row, Offset offset) { return row.text.start < offset; });
    const auto lastHeld = std::lower_bound(firstHeld, rows.end(), displayed.end,
        [](const CanvasRow& row, Offset offset) { return row.text.start < offset; });
    const auto grabbed = drag.view.toDisplay(drag.grabbedSource);
    const auto hit = std::upper_bound(firstHeld, lastHeld, grabbed,
        [](Offset offset, const CanvasRow& row) { return offset < row.text.start; });
    const auto inset = static_cast<int>(hit == firstHeld ? 0 : hit - firstHeld - 1);
    const auto scroll = scrollPosition();
    if (!preserveAnchor) drag.grabOffset.x = drag.heldOrigin.x - scroll.x - drag.origin.x;
    drag.grabOffset.y = -pageUnit(inset * paperLine) - plainLine_ / 2;
    drag.placeholderHeight = pageUnit(static_cast<int>(lastHeld - firstHeld) * paperLine);
    drag.floatingRows.clear();
    drag.floatingWidth = 0;
    const auto dc = GetDC(workspace_);
    drag.rows.reserve(rows.size());
    for (auto item = rows.begin(); item != rows.end(); ++item) {
        const auto& row = *item;
        if (!row.text.length()) continue;
        const auto marker = std::lower_bound(drag.view.folds.begin(), drag.view.folds.end(), row.text.start,
            [](const Projection::Fold& fold, Offset position) { return fold.display.end <= position; });
        const bool dim = marker != drag.view.folds.end() && marker->display.end - foldMarker.size() <= row.text.start;
        if (item >= firstHeld && item < lastHeld) {
            drag.floatingRows.push_back({drag.rows.size(), pageUnit(static_cast<int>(item - firstHeld) * paperLine)});
            const auto line = segment(drag.view.text, row.text);
            const auto width = asciiAdvance_ && std::all_of(line.begin(), line.end(), [](wchar_t c) { return c >= L' ' && c <= L'~'; })
                ? pageUnit(static_cast<int>(line.size()) * asciiAdvance_) : textPositions(line, dc).back();
            drag.floatingWidth = std::max(drag.floatingWidth, width);
        }
        drag.rows.push_back({row.text, dim, row.origin.x, static_cast<double>(row.origin.x), row.origin.x,
            row.origin.y, static_cast<double>(row.origin.y), row.origin.y, row.hyphen});
    }
    ReleaseDC(workspace_, dc);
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
    drag.preview = document_.previewSectionMove(drag.section, drag.groups, destination);
    std::vector<CanvasRow> positions;
    Projection after;
    drag.snapTo = drag.heldOrigin;
    drag.placeholders.clear();
    if (drag.preview) {
        const auto text = std::wstring_view(drag.preview->snapshot.text);
        auto printed = settings_.paged ? movePages(printedPages(), *drag.preview) : std::vector<Page>{};
        after = makeProjection(text, dragSections(&*drag.preview), settings_.paged ? &printed : nullptr);
        if (settings_.paged) {
            drag.targetPages = after.folds.empty() ? std::move(printed) : projectPages(printed, after);
            drag.targetSpread = arrangePages(drag.targetPages, canvasWidth_);
        }
        positions = canvasRows(after, drag.targetPages, drag.targetSpread);
        const auto group = drag.groups[drag.from];
        const Range target{after.toDisplay(drag.preview->map(group.start)), after.toDisplay(drag.preview->map(group.end))};
        drag.snapTo = rowPoint(positions, target.start);
        const int pitch = plainLine_;
        const int width = settings_.paged ? pageUnit(paperWidth - 2 * paperMargin) :
            canvasWidth_ - marginOffset() - scale(gutterWidth + 26);
        const auto first = std::lower_bound(positions.begin(), positions.end(), target.start,
            [](const CanvasRow& row, Offset offset) { return row.text.start < offset; });
        for (auto i = first; i != positions.end() && i->text.start < target.end; ++i) {
            const auto& row = *i;
            const auto x = row.origin.x - scale(4);
            const auto y = row.origin.y;
            if (!drag.placeholders.empty() && drag.placeholders.back().left == x &&
                std::abs(drag.placeholders.back().bottom - y) <= 1)
                drag.placeholders.back().bottom = y + pitch;
            else drag.placeholders.push_back({x, y, x + width, y + pitch});
        }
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
    if (drag.groups.size() < 2) return;
    if (!drag.moved && std::abs(point.x - drag.origin.x) + std::abs(point.y - drag.origin.y) < scale(5)) return;
    if (!drag.moved) startDragAnimation();

    const auto scroll = scrollPosition();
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
    const auto end = std::prev(drag.targets.end());
    const auto found = std::upper_bound(drag.targets.begin(), end, key(world),
        [&](const auto& offset, POINT position) { return offset < key(position); });
    const auto destination = static_cast<std::size_t>(found - drag.targets.begin());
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
        drag_.reset();
        if (GetCapture() == workspace_) ReleaseCapture();
        if (commit) selectHandle(key, higher);
        return;
    }
    if (commit && drag.destination != drag.pendingDestination) retargetDrag(drag.pendingDestination);
    if (drag.compact) rebuildDrag(false);
    drag.settling = true;
    drag.dropped = commit && drag.preview.has_value();
    drag.snapFrom = {drag.pointer.x + drag.grabOffset.x, drag.pointer.y + drag.grabOffset.y};
    drag.snapStarted = GetTickCount64();
    if (!drag.dropped) retargetDrag(drag.from);
    if (GetCapture() == workspace_) ReleaseCapture();
    if (animationProgress(drag.snapStarted, 140) >= 1.0) completeDrag();
    else repaintGutter();
}

void Editor::completeDrag() {
    auto session = std::move(*drag_);
    drag_.reset();
    KillTimer(window_, dragTimer);
    if (session.dropped && session.preview) {
        commitMove(std::move(*session.preview));
        updateTitle();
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
    const auto group = drag.groups[drag.from];
    const Range held{drag.view.toDisplay(group.start), drag.view.toDisplay(group.end)};
    const int pitch = plainLine_;
    const auto saved = SaveDC(dc);
    const int left = settings_.paged ? 0 : marginOffset() + scale(gutterWidth);
    IntersectClipRect(dc, drawFloating ? 0 : left, 0, drawFloating ? workspaceWidth_ : canvasWidth_, workspaceHeight_);
    SelectObject(dc, editFont_);
    SetBkMode(dc, TRANSPARENT);

    if (!drawFloating) {
        for (auto slot : drag.placeholders) {
            OffsetRect(&slot, -scroll.x, -scroll.y);
            roundRect(dc, slot, scale(8), settings_.paged ? palette().line : palette().hover);
        }
        const auto draw = [&](const Drag::RowMotion& row) {
            if (held.start <= row.text.start && row.text.start < held.end) return;
            const int y = static_cast<int>(std::lround(row.from + (row.target - row.from) * progress)) - scroll.y;
            if (y + pitch <= 0 || y >= workspaceHeight_) return;
            const int x = static_cast<int>(std::lround(row.fromX + (row.targetX - row.fromX) * progress)) - scroll.x;
            SetTextColor(dc, row.marker ? palette().muted : palette().ink);
            drawProjectedRow(dc, drag.view, row.text, x, y, pitch, {}, row.hyphen);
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

    POINT floating{drag.pointer.x + drag.grabOffset.x, drag.pointer.y + drag.grabOffset.y};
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
        const auto& row = drag.rows[i->index];
        SetTextColor(dc, row.marker ? palette().muted : palette().ink);
        drawProjectedRow(dc, drag.view, row.text, floating.x, floating.y + i->y, pitch, {}, row.hyphen);
    }
    RestoreDC(dc, saved);
}

} // namespace slate
