#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace slate {

std::vector<WrappedLine> Editor::plainWrappedRows(std::wstring_view text, std::span<const Range> lines) const {
    if (settings_.wrapSnap != WrapSnap::pageWidth)
        return wrapLines(text, lines, settings_.wrap ? wrapColumns() : storedWrapColumns());
    const bool cached = text.data() == document_.text().data() && text.size() == document_.text().size() &&
        printRevision_ == document_.revision();
    const auto fresh = cached ? std::vector<Page>{} : makePages(text);
    const auto& sheets = cached ? printed_ : fresh;
    std::vector<WrappedLine> wrapped;
    for (const auto& page : sheets)
        for (const auto& row : page.rows) wrapped.push_back({row.source});
    return wrapped;
}

Editor::PlainLayout Editor::makePlainLayout(std::wstring_view text, std::span<const Range> lines) const {
    PlainLayout layout;
    if (settings_.wrap) {
        layout.columns = wrapColumns();
        const auto wrapped = plainWrappedRows(text, lines);
        layout.rows.reserve(wrapped.size());
        layout.hyphens.reserve(wrapped.size());
        for (const auto& [source, hyphen] : wrapped) {
            layout.rows.push_back(source);
            layout.hyphens.push_back(hyphen);
        }
        layout.width = plainWrapWidth();
        return layout;
    }

    layout.rows.assign(lines.begin(), lines.end());
    const auto dc = GetDC(workspace_);
    const auto font = SelectObject(dc, measureFont_);
    const int tab = 4 * std::max(1, measureGlyph(dc, L" "));
    for (const auto row : layout.rows) {
        int width = 0;
        const auto line = segment(text, row);
        if (asciiAdvance_ > 0 && std::all_of(line.begin(), line.end(), [](wchar_t unit) { return L' ' <= unit && unit <= L'~'; })) {
            layout.width = std::max(layout.width, static_cast<int>(row.length()) * asciiAdvance_);
            continue;
        }
        for (auto part = row.start; part < row.end;) {
            const auto next = nextGlyph(text, part);
            width += text[part] == L'\t' ? tab - width % tab : measureGlyph(dc, text.substr(part, next - part));
            part = next;
        }
        layout.width = std::max(layout.width, width);
    }
    SelectObject(dc, font);
    ReleaseDC(workspace_, dc);
    return layout;
}

void Editor::updatePlainLayout() {
    if (projection_.folds.empty()) {
        plain_ = makePlainLayout(document_.text(), document_.lines());
        return;
    }
    const auto source = apparentRows(document_.text());
    plain_ = {};
    plain_.rows = compactRows(source, projection_);
    if (settings_.wrap) {
        plain_.columns = wrapColumns();
        plain_.width = plainWrapWidth();
        const auto wrapped = plainWrappedRows(document_.text(), document_.lines());
        plain_.hyphens.resize(plain_.rows.size());
        for (std::size_t n = 0; n < plain_.rows.size(); ++n) {
            const auto& row = plain_.rows[n];
            const auto start = projection_.toSource(row.start);
            const auto match = std::lower_bound(wrapped.begin(), wrapped.end(), start,
                [](const WrappedLine& candidate, Offset source) { return candidate.source.start < source; });
            plain_.hyphens[n] = match != wrapped.end() && match->source.start == start &&
                projection_.toDisplay(match->source.end) == row.end && match->hyphen;
        }
    } else {
        for (const auto row : plain_.rows)
            plain_.width = std::max(plain_.width, static_cast<int>(gridColumns(segment(projection_.text, row))) * wrapCell());
    }
}

int Editor::wrapCell() const { return std::max(1, asciiAdvance_ ? asciiAdvance_ : asciiWidths_[L' ']); }

int Editor::storedWrapColumns() const {
    return settings_.wrapColumns ? settings_.wrapColumns :
        std::max(1, (paperWidth - 2 * paperMargin) / wrapCell());
}

bool Editor::wrapSnapped() const {
    if (zoomWrapColumns_) return false;
    if (settings_.wrapSnap == WrapSnap::always) return true;
    if (settings_.wrapSnap == WrapSnap::never || settings_.wrapSnap == WrapSnap::pageWidth) return false;
    const auto stored = plainBody().left + viewportScroll_.x +
        pageUnit(settings_.wrapColumns ? storedWrapColumns() * wrapCell() : paperWidth - 2 * paperMargin) + scale(gutterWidth);
    return stored > canvasWidth_ - scale(settings_.wrapPadding);
}

int Editor::wrapGuideEdge() const {
    if (settings_.wrapSnap == WrapSnap::pageWidth)
        return plainBody().left + pageUnit(paperWidth - 2 * paperMargin) + scale(gutterWidth);
    if (!wrapSnapped())
        return plainBody().left + pageUnit(plainWrapWidth()) + scale(gutterWidth);
    const auto first = plainBody().left + viewportScroll_.x + pageUnit(wrapCell()) + scale(gutterWidth);
    return std::max<int>(first, canvasWidth_ - scale(std::max(settings_.wrapPadding, settings_.wrapSnapOffset)));
}

int Editor::plainWrapWidth() const {
    if (settings_.wrapSnap == WrapSnap::pageWidth) return paperWidth - 2 * paperMargin;
    if (zoomWrapColumns_ && *zoomWrapColumns_ != storedWrapColumns()) return *zoomWrapColumns_ * wrapCell();
    if (wrapSnapped()) return wrapColumns() * wrapCell();
    return settings_.wrapColumns ? storedWrapColumns() * wrapCell() : paperWidth - 2 * paperMargin;
}

int Editor::wrapTextEdge() const {
    const auto guide = wrapGuideEdge() - scale(gutterWidth);
    return settings_.wrapSnap == WrapSnap::pageWidth ? guide :
        std::min<int>(guide, plainBody().left + pageUnit(wrapColumns() * wrapCell()));
}

int Editor::wrapColumns() const {
    if (settings_.wrapSnap == WrapSnap::pageWidth)
        return std::max(1, (paperWidth - 2 * paperMargin) / wrapCell());
    if (zoomWrapColumns_) return *zoomWrapColumns_;
    if (!wrapSnapped()) return storedWrapColumns();
    const auto width = wrapGuideEdge() - (plainBody().left + viewportScroll_.x) - scale(gutterWidth);
    return std::max(1, static_cast<int>(std::floor(width / (pageScale_ * wrapCell()) + 1e-6)));
}

RECT Editor::wrapGrip() const {
    if (settings_.paged || !settings_.wrap) return {};
    const auto x = wrapGuideEdge();
    return {x - scale(4), canvasTop(), x + scale(5), canvasHeight_};
}

void Editor::moveWrapGrip(POINT point) {
    if (settings_.wrapSnap == WrapSnap::pageWidth) return;
    const auto selected = document_.selection();
    const auto caret = selectionBackward_ ? selected.start : selected.end;
    const auto anchor = virtualCaret_ ? gridScreen(*virtualCaret_) : caretAt(caret);
    const auto previousOverride = std::exchange(zoomWrapColumns_, std::nullopt);
    const auto x = point.x - wrapAnchor_;
    if (wrapGrabSnapped_) {
        const auto offset = std::max(settings_.wrapPadding, MulDiv(canvasWidth_ - x, 96, dpi_));
        if (offset == std::max(settings_.wrapPadding, settings_.wrapSnapOffset)) return;
        settings_.wrapSnapOffset = offset > settings_.wrapPadding ? offset : 0;
    } else {
        const auto columns = std::clamp(static_cast<int>(std::lround((x - plainBody().left - scale(gutterWidth)) /
            (pageScale_ * wrapCell()))), 1, 100000);
        if (columns == storedWrapColumns() && !previousOverride) return;
        settings_.wrapColumns = columns;
    }
    layoutViewport();
    synchronize(false);
    const auto now = caretAt(caret);
    scrollTo({viewportScroll_.x + now.x - anchor.x, viewportScroll_.y + now.y - anchor.y});
    wrapGrabSnapped_ = wrapSnapped();
    repaintGutter();
}

POINT Editor::scrollPosition() const { return viewportScroll_; }

Editor::Scrollbar Editor::scrollbar(bool horizontal) const {
    const auto position = scrollPosition();
    const int viewport = horizontal ?
        canvasWidth_ - (settings_.paged ? 0 : marginOffset() + scale(gutterWidth + 26)) : canvasHeight_;
    int extent{};
    if (settings_.paged) {
        const auto& spread = visibleSpread();
        extent = spread.width;
        if (!horizontal && !spread.sheets.empty()) {
            const auto& sheets = drag_ && drag_->moved ?
                (drag_->preview ? drag_->targetPages : drag_->pages) : visiblePages();
            const auto first = (spread.sheets.size() - 1) / spread.columns * spread.columns;
            extent = 0;
            for (auto page = first; page < spread.sheets.size(); ++page) {
                const auto bottom = spread.sheets[page].top + pageUnit(paperMargin +
                    static_cast<int>(sheets[page].rows.size()) * paperLine);
                extent = std::max(extent, static_cast<int>(bottom));
            }
        }
    } else if (horizontal) {
        extent = settings_.wrap && wrapSnapped() ? 0 :
            pageUnit(visiblePlain().width) + scale(settings_.wrap ? gutterWidth + 5 : 3);
    } else {
        const auto rows = drag_ && drag_->moved ? drag_->rowCount : visiblePlain().rows.size();
        extent = pageUnit(static_cast<int>(rows) * paperLine) + plainTop() + scale(3);
    }

    if (placement_) {
        const auto head = placementScreen(placement_->position);
        const auto right = head.x + viewportScroll_.x +
            pageUnit(static_cast<int>(placement_->grid.width) * std::max(1, asciiAdvance_));
        const auto bottom = head.y + viewportScroll_.y + plainLine_;
        if (horizontal && !settings_.paged) {
            const auto bodyLeft = plainBody().left + viewportScroll_.x;
            extent = std::max(extent, static_cast<int>(right - bodyLeft) + scale(10));
        } else if (!horizontal) {
            extent = std::max(extent, static_cast<int>(bottom) + scale(10));
        }
    }

    if (!placement_ && (rectangleActive() || virtualCaret_)) {
        const auto corner = rectangleActive() ? gridBox(*rectangleAnchor_, rectangleCaret_).last : *virtualCaret_;
        const auto virtualEnd = gridScreen(corner);
        if (horizontal) {
            const int bodyLeft = settings_.paged ? 0 : static_cast<int>(plainBody().left + viewportScroll_.x);
            extent = std::max(extent, static_cast<int>(virtualEnd.x + viewportScroll_.x) - bodyLeft + scale(20));
        } else {
            extent = std::max(extent, static_cast<int>(virtualEnd.y + viewportScroll_.y) + plainLine_ + scale(10));
        }
    }

    if (!horizontal) {
        const int line = std::max(1, plainLine_);
        const int safeHeight = std::max(0, viewport - canvasTop());
        extent += static_cast<int>(std::lround(2.0 * safeHeight / (3.0 * line))) * line;
    }

    Scrollbar bar;
    bar.limit = std::max(0, extent - std::max(0, viewport));
    bar.offset = std::clamp(static_cast<int>(horizontal ? position.x : position.y), 0, bar.limit);
    if (!bar.limit || viewport <= 0 || !(horizontal ? horizontalBar_ : verticalBar_)) return bar;

    const int inset = scale(10);
    const int trackWidth = scale(scrollbarGutter - 7);
    bar.track = horizontal
        ? RECT{settings_.paged ? scale(10) : marginOffset() + scale(gutterWidth), canvasHeight_, canvasWidth_ - inset, canvasHeight_ + trackWidth}
        : RECT{canvasWidth_, canvasTop() + inset, canvasWidth_ + trackWidth, canvasHeight_ - inset};
    const int length = horizontal ? bar.track.right - bar.track.left : bar.track.bottom - bar.track.top;
    if (length <= 0) return {};
    const int leadingPad = horizontal ? 0 : canvasTop();
    const int thumbLength = std::clamp(MulDiv(length, viewport - leadingPad, extent - leadingPad), std::min(scale(29), length), length);
    const int leading = MulDiv(length - thumbLength, bar.offset, bar.limit);
    bar.thumb = bar.track;
    if (horizontal) {
        bar.thumb.left += leading;
        bar.thumb.right = bar.thumb.left + thumbLength;
    } else {
        bar.thumb.top += leading;
        bar.thumb.bottom = bar.thumb.top + thumbLength;
    }
    return bar;
}

std::optional<LONG> Editor::visibleCaretY() const {
    if (!edit_ || !plainLine_ || !workspaceWidth_ || placement_ || drag_) return {};
    const auto selection = document_.selection();
    const auto caret = virtualCaret_ ? gridScreen(*virtualCaret_) : caretAt(selectionBackward_ ? selection.start : selection.end);
    if (caret.y < canvasTop() || caret.y + plainLine_ > canvasHeight_) return {};
    return caret.y;
}

void Editor::anchorCaretY(std::optional<LONG> y) {
    if (!y) return;
    const auto selection = document_.selection();
    const auto caret = virtualCaret_ ? gridScreen(*virtualCaret_) : caretAt(selectionBackward_ ? selection.start : selection.end);
    const auto safeY = std::clamp(*y, static_cast<LONG>(canvasTop()), std::max<LONG>(canvasTop(), canvasHeight_ - plainLine_));
    scrollTo(false, viewportScroll_.y + caret.y - safeY);
}

void Editor::beginAutoscroll(POINT point) {
    if (!scrollbar(true).limit && !scrollbar(false).limit) return;
    autoscroll_ = Autoscroll{point, std::chrono::steady_clock::now()};
    if (!drag_) SetCapture(workspace_);
    SetTimer(window_, autoscrollTimer, USER_TIMER_MINIMUM, nullptr);
    repaintGutter();
}

void Editor::endAutoscroll() {
    if (!autoscroll_) return;
    const POINT stop{viewportScroll_.x + std::lround(autoscroll_->x), viewportScroll_.y + std::lround(autoscroll_->y)};
    autoscroll_.reset();
    KillTimer(window_, autoscrollTimer);
    scrollTo(stop);
    if (!drag_ && GetCapture() == workspace_) ReleaseCapture();
    refreshWorkspaceCursor();
    repaintGutter();
}

void Editor::tickAutoscroll() {
    if (!autoscroll_) return;
    if (GetActiveWindow() != window_ || GetCapture() != workspace_ || busy()) {
        endAutoscroll();
        return;
    }
    auto& scroll = *autoscroll_;
    const auto tick = std::chrono::steady_clock::now();
    const auto elapsed = std::min(0.05, std::chrono::duration<double>(tick - scroll.updated).count());
    scroll.updated = tick;
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    const auto advance = [&](LONG delta, LONG current, int limit, double& fraction) {
        const auto magnitude = std::max<LONG>(0, std::abs(delta) - scale(9)) * 96.0 / dpi_;
        // Use a gentle ramp within the first few pixels for reading, then accelerate.
        const auto speed = std::min(2000.0, magnitude * (2.8 + 0.30 * magnitude)) * dpi_ / 96.0;
        const auto next = std::clamp(current + fraction + std::copysign(speed, static_cast<double>(delta)) * elapsed,
            0.0, static_cast<double>(limit));
        const auto whole = static_cast<LONG>(next);
        fraction = next - whole;
        return whole;
    };
    SetCursor(autoscrollCursor(pointer));
    const auto before = viewportScroll_;
    const auto oldX = scroll.x, oldY = scroll.y;
    const POINT next{advance(pointer.x - scroll.origin.x, before.x, scrollbar(true).limit, scroll.x),
                     advance(pointer.y - scroll.origin.y, before.y, scrollbar(false).limit, scroll.y)};
    const bool fractionChanged = oldX != scroll.x || oldY != scroll.y;
    scrollTo(next);
    if (drag_ && (before.x != viewportScroll_.x || before.y != viewportScroll_.y)) dragTo(pointer);
    if (fractionChanged) repaintGutter();
}

void Editor::compositeAutoscroll(HDC target, HDC scene) const {
    const auto x = autoscroll_->x, y = autoscroll_->y;
    const auto top = canvasTop();
    const auto height = canvasHeight_ - top, width = canvasWidth_;
    BitBlt(target, 0, 0, workspaceWidth_, workspaceHeight_, scene, 0, 0, SRCCOPY);
    // Interpolate the four neighboring canvas pixels. The controls are drawn afterwards.
    double weight = (1.0 - x) * (1.0 - y);
    const auto sample = [&](int dx, int dy, double part) {
        if (part <= 0.0 || width <= dx || height <= dy) return;
        weight += part;
        const auto alpha = static_cast<BYTE>(std::lround(part * 255 / weight));
        AlphaBlend(target, 0, top, width - dx, height - dy, scene, dx, top + dy,
            width - dx, height - dy, BLENDFUNCTION{AC_SRC_OVER, 0, alpha, 0});
    };
    sample(1, 0, x * (1.0 - y));
    sample(0, 1, (1.0 - x) * y);
    sample(1, 1, x * y);
}

HCURSOR Editor::autoscrollCursor(POINT pointer) {
    if (!autoscroll_) return LoadCursorW(nullptr, IDC_SIZEALL);
    constexpr int size = 32;
    constexpr double octant = 0.7853981633974483;
    const auto x = horizontalBar_ ? pointer.x - autoscroll_->origin.x : 0;
    const auto y = verticalBar_ ? pointer.y - autoscroll_->origin.y : 0;
    if (std::max(std::abs(x), std::abs(y)) <= scale(9)) return LoadCursorW(nullptr, IDC_SIZEALL);
    const auto direction = (static_cast<int>(std::lround(std::atan2(static_cast<double>(y), x) / octant)) + 8) % 8;
    auto& cursor = autoscrollCursors_[direction];
    if (!cursor) {
        std::array<BYTE, size * size / 8> mask, ink{};
        mask.fill(255);
        const double angle = direction * octant;
        for (int row = 0; row < size; ++row) {
            for (int column = 0; column < size; ++column) {
                const auto dx = column - 15.0, dy = row - 15.0;
                const auto ahead = dx * std::cos(angle) + dy * std::sin(angle);
                const auto side = std::abs(dy * std::cos(angle) - dx * std::sin(angle));
                const bool border = (ahead >= -7 && ahead <= 2 && side <= 2.5) ||
                    (ahead >= 0 && ahead <= 9 && side <= (9 - ahead) * 0.70);
                if (!border) continue;
                const bool interior = (ahead >= -5.7 && ahead <= 1.7 && side <= 1.2) ||
                    (ahead >= 1.1 && ahead <= 7 && side <= (7.4 - ahead) * 0.70);
                const auto at = row * (size / 8) + column / 8;
                const auto bit = static_cast<BYTE>(0x80 >> (column % 8));
                mask[at] &= static_cast<BYTE>(~bit);
                if (interior) ink[at] |= bit;
            }
        }
        cursor = CreateCursor(instance_, 15, 15, size, size, mask.data(), ink.data());
    }
    return cursor ? cursor : LoadCursorW(nullptr, IDC_SIZEALL);
}

void Editor::drawAutoscroll(HDC dc) const {
    if (!autoscroll_) return;
    const auto at = autoscroll_->origin;
    const auto ink = palette().muted;
    const auto radius = scale(10);
    const RECT bounds{at.x - radius, at.y - radius, at.x + radius + 1, at.y + radius + 1};
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto pen = CreatePen(PS_SOLID, 1, ink);
    const auto oldBrush = SelectObject(dc, brush);
    const auto oldPen = SelectObject(dc, pen);
    Ellipse(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
    const auto arm = scale(5);
    stroke(dc, ink, at.x - arm, at.y, at.x + arm + 1, at.y);
    stroke(dc, ink, at.x, at.y - arm, at.x, at.y + arm + 1);
}

void Editor::scrollTo(POINT position) {
    position.x = std::clamp<LONG>(position.x, 0, scrollbar(true).limit);
    position.y = std::clamp<LONG>(position.y, 0, scrollbar(false).limit);
    if (viewportScroll_.x == position.x && viewportScroll_.y == position.y) return;
    const bool across = viewportScroll_.x != position.x;
    viewportScroll_ = position;
    if (across) refreshToolbar();
    positionComposition();
    if (settings_.hierarchyScore != CountVisibility::hidden) updateIndicators();
    repaintGutter();
}

void Editor::scrollTo(bool horizontal, int offset) {
    auto position = viewportScroll_;
    if (horizontal) position.x = offset;
    else position.y = offset;
    scrollTo(position);
}

bool Editor::scrollPress(POINT point) {
    for (const bool horizontal : {false, true}) {
        const auto bar = scrollbar(horizontal);
        if (!PtInRect(&bar.track, point)) continue;
        const int leading = horizontal ? bar.thumb.left : bar.thumb.top;
        const int coordinate = horizontal ? point.x : point.y;
        const int thumb = horizontal ? bar.thumb.right - bar.thumb.left : bar.thumb.bottom - bar.thumb.top;
        scrollGrab_ = ScrollGrab{horizontal, PtInRect(&bar.thumb, point) ? coordinate - leading : thumb / 2};
        SetCapture(workspace_);
        scrollDrag(point);
        return true;
    }
    return false;
}

void Editor::scrollDrag(POINT point) {
    const auto& grab = *scrollGrab_;
    const auto bar = scrollbar(grab.horizontal);
    const int coordinate = grab.horizontal ? point.x : point.y;
    const int start = grab.horizontal ? bar.track.left : bar.track.top;
    const int travel = grab.horizontal ?
        (bar.track.right - bar.track.left) - (bar.thumb.right - bar.thumb.left) :
        (bar.track.bottom - bar.track.top) - (bar.thumb.bottom - bar.thumb.top);
    if (travel > 0) scrollTo(grab.horizontal, MulDiv(coordinate - start - grab.anchor, bar.limit, travel));
}

LRESULT Editor::wheel(UINT message, WPARAM wParam, LPARAM lParam) {
    if (scrollGrab_ || (drag_ && drag_->settling)) return 0;
    if (!drag_ && !placement_ && toolbarWheel(wParam, lParam)) return 0;
    if (!drag_ && (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL)) {
        zoomWheelRemainder_ += GET_WHEEL_DELTA_WPARAM(wParam);
        const auto steps = zoomWheelRemainder_ / WHEEL_DELTA;
        zoomWheelRemainder_ %= WHEEL_DELTA;
        if (steps) {
            POINT pointer{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(workspace_, &pointer);
            stepZoom(steps, pointer);
        }
        return 0;
    }
    zoomWheelRemainder_ = 0;
    const bool across = message == WM_MOUSEHWHEEL || (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT);
    UINT units = 3;
    SystemParametersInfoW(across ? SPI_GETWHEELSCROLLCHARS : SPI_GETWHEELSCROLLLINES, 0, &units, 0);
    const std::int64_t amount = units == WHEEL_PAGESCROLL ? canvasHeight_ - canvasTop()
        : static_cast<std::int64_t>(units) * (across ? advance_ : plainLine_);
    const auto bar = scrollbar(across);
    const int direction = message == WM_MOUSEHWHEEL ? 1 : -1;
    const auto target = std::clamp<std::int64_t>(
        bar.offset + direction * amount * GET_WHEEL_DELTA_WPARAM(wParam) / WHEEL_DELTA, 0, bar.limit);
    if (target == bar.offset) return 0;
    scrollTo(across, static_cast<int>(target));
    if (drag_) dragTo(drag_->pointer);
    return 0;
}

void Editor::drawScrollbars(HDC dc) {
    const auto colors = palette();
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    for (const bool horizontal : {false, true}) {
        const auto bar = scrollbar(horizontal);
        if (IsRectEmpty(&bar.track) || IsRectEmpty(&bar.thumb)) continue;
        const bool active = scrollGrab_ && scrollGrab_->horizontal == horizontal;
        const bool hot = active || PtInRect(&bar.track, pointer);
        auto track = bar.track;
        auto thumb = bar.thumb;
        const int inset = scale(hot ? 3 : 5);
        InflateRect(&track, horizontal ? 0 : -inset, horizontal ? -inset : 0);
        InflateRect(&thumb, horizontal ? 0 : -inset, horizontal ? -inset : 0);
        if (hot) roundRect(dc, track, scale(8), colors.line);
        if (!horizontal) drawScrollSelection(dc, bar);
        roundRect(dc, thumb, scale(8), active ? colors.accent : hot ? colors.muted : colors.hover);
    }
}

void Editor::drawScrollSelection(HDC dc, const Scrollbar& bar) const {
    if ((drag_ && drag_->moved) || placement_) return;
    const auto draw = [&](Range selection, COLORREF ink, int lane, bool onlyOutside) {
        if (!selection.length()) return;
        const auto from = projection_.toDisplay(selection.start);
        const auto through = projection_.toDisplay(selection.end - 1);
        int start{}, end{};
        if (settings_.paged) {
            const auto first = pageAt(from);
            const auto last = pageAt(through);
            const auto bounds = [&](std::size_t page, std::size_t row) -> int {
                return spread_.sheets[page].top + pageUnit(paperMargin) + pageUnit(static_cast<int>(row) * paperLine);
            };
            start = bounds(first, pages()[first].rowAt(from));
            end = bounds(last, pages()[last].rowAt(through) + 1);
            if (last > first) {
                start = std::min(start, bounds(first + 1, 0));
                const auto firstOnLastRow = last - last % spread_.columns;
                for (auto page = std::max(first, firstOnLastRow); page < last; ++page)
                    end = std::max(end, bounds(page, pages()[page].rows.size()));
                if (firstOnLastRow > first) {
                    const auto previous = firstOnLastRow - 1;
                    end = std::max(end, bounds(previous, pages()[previous].rows.size()));
                }
            }
        } else {
            start = plainTop() + pageUnit(static_cast<int>(plainLineAt(from)) * paperLine);
            end = plainTop() + pageUnit(static_cast<int>(plainLineAt(through) + 1) * paperLine);
        }
        if (onlyOutside && start >= viewportScroll_.y + canvasTop() && end <= viewportScroll_.y + canvasHeight_) return;
        const int height = bar.track.bottom - bar.track.top;
        const int extent = canvasHeight_ - canvasTop() + bar.limit;
        const int thickness = std::min(height, scale(2));
        const int top = bar.track.top + std::clamp(MulDiv(height, start - canvasTop(), extent), 0, height - thickness);
        const int bottom = std::clamp(static_cast<int>(bar.track.top) + MulDiv(height, end - canvasTop(), extent),
            top + thickness, static_cast<int>(bar.track.bottom));
        const auto x = bar.track.left + scale(lane);
        fill(dc, {x, top, x + scale(2), bottom}, ink);
    };
    for (const auto range : selectionRanges()) draw(range, palette().selection, 1, false);
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    if (const auto handle = handleAt(pointer))
        if (const auto section = sectionRange(handleKey(*handle)))
            draw(*section, dark_ ? RGB(79, 78, 105) : RGB(216, 218, 237), -2, true);
}

} // namespace slate
