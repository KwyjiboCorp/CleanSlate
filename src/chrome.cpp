#include "editor.hpp"

#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace slate {
double animationProgress(ULONGLONG started, double duration) {
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    if (!enabled || !started || duration <= 0) return 1.0;
    const auto rest = 1.0 - std::min(1.0, (GetTickCount64() - started) / duration);
    return 1.0 - rest * rest * rest;
}

namespace {
constexpr int systemButtonWidth = 43;
constexpr int appButtonWidth = 51;
constexpr int viewButtonWidth = 82;
constexpr UINT menuBase = 4000;

void label(HDC dc, std::wstring_view value, RECT bounds, COLORREF ink, UINT flags) {
    SetTextColor(dc, ink);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, value.data(), static_cast<int>(value.size()), &bounds, flags | DT_NOPREFIX);
}

} // namespace

void roundRect(HDC dc, RECT bounds, int radius, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    const auto savedBrush = SelectObject(dc, brush);
    const auto savedPen = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, bounds.left, bounds.top, bounds.right, bounds.bottom, radius, radius);
    SelectObject(dc, savedPen);
    SelectObject(dc, savedBrush);
    DeleteObject(brush);
}

namespace {
void outline(HDC dc, RECT bounds, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FrameRect(dc, &bounds, brush);
    DeleteObject(brush);
}

void disc(HDC dc, RECT bounds, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    const auto previousBrush = SelectObject(dc, brush);
    const auto previousPen = SelectObject(dc, GetStockObject(NULL_PEN));
    Ellipse(dc, bounds.left, bounds.top, bounds.right, bounds.bottom);
    SelectObject(dc, previousPen);
    SelectObject(dc, previousBrush);
    DeleteObject(brush);
}
} // namespace

Paint::Buffer::~Buffer() {
    if (image) {
        SelectObject(dc, original);
        DeleteObject(image);
    }
    if (dc) DeleteDC(dc);
}

bool Paint::Buffer::reserve(HDC target, int requestedWidth, int requestedHeight) {
    if (requestedWidth <= 0 || requestedHeight <= 0) return false;
    if (!dc) dc = CreateCompatibleDC(target);
    if (!dc) return false;
    if (image && width >= requestedWidth && height >= requestedHeight) return true;
    const auto rounded = [](int size) { return (size + 127) / 128 * 128; };
    const auto next = CreateCompatibleBitmap(target, rounded(requestedWidth), rounded(requestedHeight));
    if (!next) return false;
    const auto old = SelectObject(dc, next);
    if (image) DeleteObject(image);
    else original = old;
    image = next;
    width = rounded(requestedWidth);
    height = rounded(requestedHeight);
    return true;
}

Paint::Paint(HWND window, Buffer& buffer) : window_(window) {
    target_ = BeginPaint(window_, &state_);
    GetClientRect(window_, &bounds);
    dc = target_;
    if (IsRectEmpty(&state_.rcPaint) || !buffer.reserve(target_, bounds.right, bounds.bottom)) return;
    saved_ = SaveDC(buffer.dc);
    if (!saved_) return;
    dc = buffer.dc;
    const auto& dirty = state_.rcPaint;
    IntersectClipRect(dc, dirty.left, dirty.top, dirty.right, dirty.bottom);
}

Paint::~Paint() {
    if (saved_) {
        const auto& rect = state_.rcPaint;
        BitBlt(target_, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
            dc, rect.left, rect.top, SRCCOPY);
        RestoreDC(dc, saved_);
    }
    EndPaint(window_, &state_);
}

void fill(HDC dc, const RECT& rect, COLORREF color) {
    const auto brush = CreateSolidBrush(color);
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
}

void stroke(HDC dc, COLORREF color, int x1, int y1, int x2, int y2) {
    const auto pen = CreatePen(PS_SOLID, 1, color);
    const auto previous = SelectObject(dc, pen);
    MoveToEx(dc, x1, y1, nullptr);
    LineTo(dc, x2, y2);
    SelectObject(dc, previous);
    DeleteObject(pen);
}

RECT Editor::headerButton(HeaderPart part) const {
    RECT rect{};
    GetClientRect(header_, &rect);
    if (part == HeaderPart::menu) {
        rect.right = scale(appButtonWidth);
        return rect;
    }
    const auto offset = static_cast<int>(HeaderPart::close) - static_cast<int>(part);
    const auto width = scale(systemButtonWidth);
    rect.right -= offset * width;
    rect.left = rect.right - width;
    if (part == HeaderPart::pin || part == HeaderPart::theme) OffsetRect(&rect, -scale(5), 0);
    return rect;
}

HeaderPart Editor::headerPart(POINT point) const {
    constexpr std::array parts{HeaderPart::menu, HeaderPart::theme, HeaderPart::pin,
        HeaderPart::minimize, HeaderPart::maximize, HeaderPart::close};
    for (const auto part : parts) {
        const auto rectangle = headerButton(part);
        if (PtInRect(&rectangle, point)) return part;
    }
    return HeaderPart::caption;
}

void Editor::renderHeader() {
    Paint paint(header_, headerBuffer_);
    const auto dc = paint.dc;
    const auto colors = palette();
    const auto bounds = paint.bounds;
    fill(dc, bounds, colors.chrome);
    fill(dc, {0, bounds.bottom - 1, bounds.right, bounds.bottom}, colors.line);
    const int mid = bounds.bottom / 2;

    constexpr std::array parts{HeaderPart::menu, HeaderPart::theme, HeaderPart::pin,
        HeaderPart::minimize, HeaderPart::maximize, HeaderPart::close};
    for (const auto part : parts) {
        auto rect = headerButton(part);
        const auto x = (rect.left + rect.right) / 2;
        const bool hot = part == hotPart_ || part == pressedPart_ || (part == HeaderPart::menu && popup_ == Popup::app);
        const bool pinned = part == HeaderPart::pin && settings_.pin;
        const auto ink = part == HeaderPart::close && hot ? colors.closeInk :
            pinned ? colors.accent : hot ? colors.ink : colors.muted;
        if (hot || pinned) {
            --rect.bottom;
            fill(dc, rect, part == HeaderPart::close ? colors.closeHover : colors.hover);
        }
        const int half = scale(5);
        switch (part) {
        case HeaderPart::menu:
            DrawIconEx(dc, x - scale(11), mid - scale(11), icon_, scale(22), scale(22), 0, nullptr, DI_NORMAL);
            break;
        case HeaderPart::theme: {
            const auto radius = scale(8);
            const auto halfRadius = std::max(2, radius / 2);
            const auto dot = std::max(1, scale(1));
            const auto background = hot ? colors.hover : colors.chrome;
            disc(dc, {x - radius, mid - radius, x + radius + 1, mid + radius + 1}, ink);
            const auto saved = SaveDC(dc);
            IntersectClipRect(dc, x - radius, mid - radius, x, mid + radius + 1);
            disc(dc, {x - radius + 1, mid - radius + 1, x + radius, mid + radius}, background);
            RestoreDC(dc, saved);
            disc(dc, {x - halfRadius, mid - 2 * halfRadius + 1, x + halfRadius + 1, mid + 1}, background);
            disc(dc, {x - halfRadius, mid, x + halfRadius + 1, mid + 2 * halfRadius}, ink);
            disc(dc, {x - dot, mid - halfRadius - dot, x + dot + 1, mid - halfRadius + dot + 1}, ink);
            disc(dc, {x - dot, mid + halfRadius - dot, x + dot + 1, mid + halfRadius + dot + 1}, background);
            break;
        }
        case HeaderPart::pin: {
            std::array<POINT, 8> points{{
                {-4,-7}, {4,-7}, {3,-5}, {2,-1}, {5,2}, {-5,2}, {-2,-1}, {-3,-5}
            }};
            for (auto& point : points) {
                const auto px = point.x;
                const auto py = point.y;
                point.x = x + scale(pinned ? px : (px - py) * 3 / 4);
                point.y = mid + scale(pinned ? py : (px + py) * 3 / 4);
            }
            const auto brush = CreateSolidBrush(ink);
            const auto previousBrush = SelectObject(dc, brush);
            const auto previousPen = SelectObject(dc, GetStockObject(NULL_PEN));
            Polygon(dc, points.data(), static_cast<int>(points.size()));
            SelectObject(dc, previousPen);
            SelectObject(dc, previousBrush);
            DeleteObject(brush);
            stroke(dc, ink, x - (pinned ? 0 : scale(1)), mid + scale(1),
                x - (pinned ? 0 : scale(5)), mid + scale(7));
            break;
        }
        case HeaderPart::minimize:
            stroke(dc, ink, x - half, mid, x + half + 1, mid);
            break;
        case HeaderPart::maximize:
            if (maximized_) {
                outline(dc, {x - half + scale(3), mid - half - scale(2), x + half + scale(3), mid + half - scale(2)}, ink);
                const RECT front{x - half, mid - half + scale(1), x + half, mid + half + scale(1)};
                fill(dc, front, hot ? colors.hover : colors.chrome);
                outline(dc, front, ink);
            } else {
                outline(dc, {x - half, mid - half, x + half + 1, mid + half + 1}, ink);
            }
            break;
        case HeaderPart::close:
            stroke(dc, ink, x - half, mid - half, x + half + 1, mid + half + 1);
            stroke(dc, ink, x + half, mid - half, x - half - 1, mid + half + 1);
            break;
        default: break;
        }
    }

    const auto divider = headerButton(HeaderPart::minimize).left - scale(3);
    stroke(dc, colors.line, divider, mid - scale(8), divider, mid + scale(8));
    const auto rect = headerFilename();
    const auto previous = SelectObject(dc, uiFont_);
    if (!IsRectEmpty(&rect)) {
        const bool open = popup_ == Popup::windows;
        if (open) roundRect(dc, rect, scale(5), colors.windowMenu);
        label(dc, filenameLabel(), rect, open ? colors.windowMenuInk : colors.muted,
            DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }
    SelectObject(dc, previous);
}

RECT Editor::headerFilename() const {
    RECT bounds{};
    GetClientRect(header_, &bounds);
    const auto center = bounds.right / 2;
    const LONG left = std::max<LONG>(scale(appButtonWidth + 4), center - scale(220));
    const LONG right = std::min<LONG>(headerButton(HeaderPart::theme).left - scale(7), center + scale(220));
    if (right <= left) return {};
    const auto title = filenameLabel();
    const auto dc = GetDC(header_);
    if (!dc) return {};
    const auto previous = SelectObject(dc, uiFont_);
    SIZE extent{};
    GetTextExtentPoint32W(dc, title.c_str(), static_cast<int>(title.size()), &extent);
    SelectObject(dc, previous);
    ReleaseDC(header_, dc);
    const auto width = std::min(right - left, extent.cx + 2 * scale(8));
    const auto x = std::clamp(center - width / 2, left, right - width);
    return {x, scale(3), x + width, bounds.bottom - scale(3)};
}

RECT Editor::statusButton() const {
    RECT rect{};
    GetClientRect(status_, &rect);
    return {rect.right - scale(viewButtonWidth + 9), scale(3), rect.right - scale(9), rect.bottom - scale(3)};
}

RECT Editor::zoomReset() const {
    const auto button = statusButton();
    return {button.left - scale(61), button.top, button.left - scale(8), button.bottom};
}

RECT Editor::zoomTrack() const {
    const auto reset = zoomReset();
    return {reset.left - scale(114), reset.top, reset.left - scale(27), reset.bottom};
}

RECT Editor::zoomStep(bool increase) const {
    const auto track = zoomTrack();
    const auto edge = increase ? track.right : track.left;
    return {edge + scale(increase ? 2 : -22), track.top,
        edge + scale(increase ? 22 : -2), track.bottom};
}

void Editor::stepZoom(int steps, std::optional<POINT> pointer) {
    auto zoom = settings_.zoom;
    const auto step = steps < 0 ? -10 : 10;
    for (int i = 0; i < std::abs(steps); ++i) {
        const auto next = zoom + step;
        zoom = (zoom < 100 && next > 100) || (zoom > 100 && next < 100) ? 100 : next;
    }
    changeZoom(zoom, true, pointer);
}

void Editor::changeZoom(int zoom, bool persist, std::optional<POINT>) {
    zoom = std::clamp(zoom, minimumZoom, maximumZoom);
    if (zoom == settings_.zoom) return;
    captureSelection();
    const auto selection = document_.selection();
    const auto source = selectionBackward_ ? selection.start : selection.end;
    const auto page = settings_.paged ? std::optional{activePage_} : std::nullopt;
    const auto virtualPosition = virtualCaret_;
    const auto anchor = virtualPosition ? gridScreen(*virtualPosition) : caretAt(source, page);
    settings_.zoom = zoom;
    verticalGoal_.reset();
    layoutWorkspace();
    if (virtualPosition) {
        virtualCaret_ = virtualPosition;
        layoutViewport();
    }
    const auto point = virtualCaret_ ? gridScreen(*virtualCaret_) : caretAt(source, page);
    scrollTo({viewportScroll_.x + point.x - anchor.x, viewportScroll_.y + point.y - anchor.y});
    InvalidateRect(status_, nullptr, FALSE);
    if (persist) {
        settingsPending_ = true;
        SetTimer(window_, settingsTimer, 250, nullptr);
    }
}

void Editor::renderStatus() {
    Paint paint(status_, statusBuffer_);
    const auto colors = palette();
    const auto bounds = paint.bounds;
    const auto dc = paint.dc;
    fill(dc, bounds, colors.chrome);
    stroke(dc, colors.line, 0, 0, bounds.right, 0);
    const auto previous = SelectObject(dc, uiFont_);
    if (busy()) {
        const auto amount = taskProgress_.load(std::memory_order_relaxed);
        const auto split = std::max(scale(115), static_cast<int>(bounds.right / 3));
        label(dc, taskLabel_, {scale(14), 0, split - scale(9), bounds.bottom}, colors.ink,
            DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        const auto middle = bounds.bottom / 2;
        const auto width = static_cast<int>(bounds.right) - split - scale(57);
        if (width > 0) {
            roundRect(dc, {split, middle - scale(3), split + width, middle + scale(3)}, scale(6), colors.line);
            if (amount < 0) {
                const auto mark = std::max(1, width / 4);
                const auto phase = GetTickCount64() % 1600;
                const int start = split + static_cast<int>((width - mark) * (phase <= 800 ? phase : 1600 - phase) / 800);
                roundRect(dc, {start, middle - scale(3), start + mark, middle + scale(3)}, scale(6), colors.accent);
            } else {
                const auto filled = MulDiv(width, std::min(amount, 1000), 1000);
                if (filled) roundRect(dc, {split, middle - scale(3), split + filled, middle + scale(3)}, scale(6), colors.accent);
                label(dc, std::to_wstring(amount / 10) + L"%", {split + width, 0, bounds.right - scale(12), bounds.bottom},
                    colors.muted, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
            }
        }
        SelectObject(dc, previous);
        return;
    }
    const auto range = document_.selection();
    const auto caret = selectionBackward_ ? range.start : range.end;
    const auto [line, column] = document_.lineAt(caret);
    auto position = L"Ln " + std::to_wstring(line + 1) + L", Col " + std::to_wstring(column + 1);
    std::wstring counts, compact, hierarchy;
    const auto chosen = hasSelection();
    const auto& structure = document_.structure();
    if (settings_.hierarchyScore != CountVisibility::hidden && !structure.scores.empty()) {
        POINT pointer{};
        GetCursorPos(&pointer);
        ScreenToClient(workspace_, &pointer);
        const auto hovered = handleAt(pointer);
        std::optional<SectionKey> key;
        if (hovered) key = handleKey(*hovered);
        else if (settings_.hierarchyScore == CountVisibility::always) {
            const auto first = chosen && !selectedRanges_.empty() ? std::min_element(selectedRanges_.begin(), selectedRanges_.end(),
                [](Range a, Range b) { return a.start < b.start; })->start : chosen ? range.start : caret;
            auto n = groupAt(structure.paragraphs, first);
            if (chosen && n + 1 < structure.paragraphs.size() && structure.paragraphs[n].end <= first) ++n;
            key = sectionCycle_ && sectionCycle_->start == structure.paragraphs[n].start ?
                *sectionCycle_ : SectionKey{structure.paragraphs[n].start, 1};
        }
        if (key) {
            const auto& score = structure.scores[groupAt(structure.paragraphs, key->start)];
            hierarchy = std::to_wstring(structure.sectionOrder(*key)) + L" (" + formatTenths(score.weight) + L")";
        }
    }
    const auto countedRange = chosen ? range : Range{0, document_.text().size()};
    const auto visible = [&](SelectionCount kind) {
        const auto mode = settings_.selectionCounts[static_cast<std::size_t>(kind)];
        return mode == CountVisibility::always || (chosen && mode == CountVisibility::selection);
    };
    const auto add = [&](std::size_t n, const wchar_t* name, const wchar_t* shortName, bool edited = false) {
        if (!counts.empty()) { counts += L"   "; compact += L"  "; }
        const auto number = std::to_wstring(n);
        counts += number + L" " + name;
        if (n != 1) counts += L"s";
        compact += number + shortName;
        if (edited) { counts += L"*"; compact += L"*"; }
    };
    if (visible(SelectionCount::characters) || visible(SelectionCount::words) ||
        visible(SelectionCount::lines) || (chosen && visible(SelectionCount::paragraphs))) {
        if (countedRevision_ != document_.revision() || countedSelection_ != countedRange || !selectedRanges_.empty()) {
            selectionStats_ = {};
            const auto ranges = selectedRanges_.empty() ? std::vector{countedRange} : mergeRanges(selectedRanges_);
            std::vector<Range> lines, paragraphs;
            for (const auto span : ranges) {
                if (!span.length()) continue;
                const auto stats = document_.stats(span);
                selectionStats_.characters += stats.characters;
                selectionStats_.words += stats.words;
                lines.push_back({document_.lineAt(span.start).line, document_.lineAt(span.end - 1).line + 1});
                const auto& blocks = document_.structure().paragraphs;
                const auto first = std::lower_bound(blocks.begin(), blocks.end(), span.start,
                    [](Range part, Offset start) { return part.end <= start; });
                const auto end = std::lower_bound(first, blocks.end(), span.end,
                    [](Range part, Offset start) { return part.start < start; });
                paragraphs.push_back({static_cast<Offset>(first - blocks.begin()), static_cast<Offset>(end - blocks.begin())});
            }
            for (const auto line : mergeRanges(std::move(lines))) selectionStats_.lines += line.length();
            for (const auto para : mergeRanges(std::move(paragraphs))) selectionStats_.paragraphs += para.length();
            countedRevision_ = selectedRanges_.empty() ? document_.revision() : 0;
            countedSelection_ = countedRange;
        }
    }
    if (visible(SelectionCount::characters)) add(selectionStats_.characters, L"character", L" ch");
    if (visible(SelectionCount::words)) add(selectionStats_.words, L"word", L" w");
    if (visible(SelectionCount::lines)) add(chosen ? selectionStats_.lines : document_.lines().size(), L"line", L" ln");
    if (visible(SelectionCount::paragraphs))
        add(chosen ? selectionStats_.paragraphs : document_.structure().paragraphs.size(), L"paragraph", L" ¶");
    if (visible(SelectionCount::pages)) {
        const auto& pages = printedPages();
        if (!chosen) add(pages.size(), L"page", L" pg");
        else {
            std::vector<Range> ranges;
            for (const auto span : selectionRanges())
                if (span.length()) ranges.push_back({pageIndexAt(pages, span.start), pageIndexAt(pages, span.end - 1) + 1});
            Offset count = 0;
            for (auto part : mergeRanges(std::move(ranges))) count += part.length();
            add(count, L"page", L" pg");
        }
    }
    if (settings_.workflow.changedParagraphs) {
        if (editedCountRevision_ != document_.revision()) {
            editedCount_ = document_.editedParagraphs();
            editedCountRevision_ = document_.revision();
        }
        if (document_.dirty() && editedCount_) add(editedCount_, L"paragraph", L" ¶", true);
    }
    if (!hierarchy.empty()) position += L"     " + hierarchy;
    if (!counts.empty()) position += L"     " + counts;
    const auto button = statusButton();
    const auto track = zoomTrack();
    const auto reset = zoomReset();
    const auto formatRight = zoomStep(false).left - scale(9);
    const auto formatWidth = formatRight > scale(counts.empty() ? 240 : 510) ? scale(104) : 0;
    if (!counts.empty() || !hierarchy.empty()) {
        const auto fits = [&](const std::wstring& string) {
            SIZE size{};
            GetTextExtentPoint32W(dc, string.data(), static_cast<int>(string.size()), &size);
            return size.cx <= formatRight - formatWidth - scale(14);
        };
        if (!hierarchy.empty()) {
            counts = counts.empty() ? hierarchy : hierarchy + L"   " + counts;
            compact = compact.empty() ? hierarchy : hierarchy + L"  " + compact;
        }
        if (!fits(position)) position = fits(counts) ? counts : compact;
    }
    label(dc, position, {scale(14), 0, formatRight - formatWidth, bounds.bottom}, colors.muted,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    if (formatWidth) label(dc, formatLabel(format_), {formatRight - formatWidth, 0, formatRight, bounds.bottom},
        colors.muted, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);

    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(status_, &pointer);
    const auto mid = (track.top + track.bottom) / 2;
    const auto dot = scale(4);
    const auto positionX = track.left + dot +
        MulDiv(track.right - track.left - 2 * dot, settings_.zoom - minimumZoom, maximumZoom - minimumZoom);
    roundRect(dc, {track.left + dot, mid - 1, track.right - dot, mid + 2}, 3, colors.line);
    disc(dc, {positionX - dot, mid - dot, positionX + dot + 1, mid + dot + 1},
        zoomGrab_ || PtInRect(&track, pointer) ? colors.accent : colors.muted);
    for (const bool increase : {false, true}) {
        const auto step = zoomStep(increase);
        if (PtInRect(&step, pointer)) roundRect(dc, step, scale(6), colors.hover);
        const auto center = (step.left + step.right) / 2;
        const auto half = scale(4);
        stroke(dc, colors.ink, center - half, mid, center + half + 1, mid);
        if (increase) stroke(dc, colors.ink, center, mid - half, center, mid + half + 1);
    }
    if (PtInRect(&reset, pointer)) roundRect(dc, reset, scale(6), colors.hover);
    label(dc, std::to_wstring(settings_.zoom) + L"%", reset, colors.ink, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    if (PtInRect(&button, pointer)) roundRect(dc, button, scale(6), colors.hover);
    const int x = button.left + scale(10);
    const int y = (button.top + button.bottom - scale(11)) / 2;
    if (settings_.paged) outline(dc, {x + scale(3), y + scale(3), x + scale(12), y + scale(14)}, colors.muted);
    outline(dc, {x, y, x + scale(9), y + scale(11)}, colors.muted);
    label(dc, settings_.paged ? L"Paged" : L"Plain",
        {button.left + scale(28), button.top, button.right, button.bottom},
        colors.ink, DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, previous);
}

void Editor::measureMenu(MEASUREITEMSTRUCT& item) const {
    item.itemHeight = static_cast<UINT>(scale(25));
    const bool section = item.itemID >= hideSection && item.itemID < restoreWindow;
    const bool compact = item.itemID >= restoreWindow && item.itemID < wrapAdjust;
    item.itemWidth = static_cast<UINT>(scale(section ? 178 : compact ? 206 : 245));
}

void Editor::drawMenu(const DRAWITEMSTRUCT& item) const {
    if (!item.itemData) return;
    const auto name = std::wstring_view(reinterpret_cast<const wchar_t*>(item.itemData));
    std::wstring shortcut;
    if (item.itemID >= menuBase && item.itemID < menuBase + actionCount)
        shortcut = chordName(settings_.keys[item.itemID - menuBase]);
    if (item.itemID == cutPlaceSection) shortcut = chordName(settings_.keys[index(Action::cutPlace)]);
    if (item.itemID == placementApply) shortcut = L"Enter";
    if (item.itemID == placementCancel) shortcut = L"Esc";
    const auto colors = palette();
    const auto rect = item.rcItem;
    const bool disabled = item.itemState & ODS_GRAYED;
    fill(item.hDC, rect, item.itemState & ODS_SELECTED ? (popup_ == Popup::input ? colors.selection : colors.hover) : colors.chrome);
    const auto previous = SelectObject(item.hDC, uiFont_);
    auto padded = rect;
    InflateRect(&padded, -scale(12), 0);
    if (item.itemID == pinWindow || item.itemID == followTheme || item.itemID == toggleCleanMode) {
        const bool on = (item.itemState & ODS_CHECKED) != 0;
        const auto mid = (rect.top + rect.bottom) / 2;
        const auto edge = padded.right;
        roundRect(item.hDC, {edge - scale(24), mid - scale(6), edge, mid + scale(6)}, scale(12),
            on ? colors.accent : colors.line);
        const auto knob = edge - scale(on ? 6 : 18);
        disc(item.hDC, {knob - scale(4), mid - scale(4), knob + scale(4), mid + scale(4)},
            on ? colors.canvas : colors.muted);
        padded.right -= scale(32);
    }
    if ((item.itemID >= placementFill && item.itemID <= placementObscure) ||
        (item.itemID >= wrapAdjust && item.itemID <= wrapToggle)) {
        if (item.itemState & ODS_CHECKED) {
            const auto x = padded.left + scale(3);
            const auto y = (rect.top + rect.bottom) / 2;
            disc(item.hDC, {x - scale(3), y - scale(3), x + scale(3), y + scale(3)}, colors.accent);
        }
        padded.left += scale(15);
    }
    label(item.hDC, name, padded, disabled ? colors.muted : colors.ink,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    label(item.hDC, shortcut, padded, colors.muted, DT_SINGLELINE | DT_VCENTER | DT_RIGHT);
    SelectObject(item.hDC, previous);
}

HMENU Editor::createMenu(HBRUSH brush) const {
    const auto menu = CreatePopupMenu();
    MENUINFO menuInfo{};
    menuInfo.cbSize = sizeof(menuInfo);
    menuInfo.fMask = MIM_BACKGROUND;
    menuInfo.hbrBack = brush;
    SetMenuInfo(menu, &menuInfo);
    return menu;
}

void Editor::addMenuItem(HMENU menu, UINT id, const wchar_t* name, bool enabled, bool checked, HMENU child) const {
    MENUITEMINFOW item{};
    item.cbSize = sizeof(item);
    item.fMask = MIIM_FTYPE | MIIM_ID | MIIM_STATE | MIIM_STRING | MIIM_DATA;
    item.fType = MFT_OWNERDRAW;
    item.fState = (enabled ? MFS_ENABLED : MFS_DISABLED) | (checked ? MFS_CHECKED : 0);
    item.wID = id;
    item.dwTypeData = const_cast<wchar_t*>(name);
    item.dwItemData = reinterpret_cast<ULONG_PTR>(name);
    if (child) {
        item.fMask |= MIIM_SUBMENU;
        item.hSubMenu = child;
    }
    InsertMenuItemW(menu, static_cast<UINT>(GetMenuItemCount(menu)), TRUE, &item);
}

void Editor::openMenu() {
    if (busy() || popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    auto add = [&](Action action, bool enabled = true) {
        const auto name = action == Action::view ? (settings_.paged ? L"Plain View" : L"Paged View") : commands[index(action)].label;
        addMenuItem(menu, menuBase + static_cast<UINT>(action), name, enabled);
    };

    for (const auto action : {Action::newFile, Action::newWindow, Action::open, Action::save, Action::saveAs}) add(action);
    add(Action::revert, !path_.empty() && document_.dirty());
    add(Action::print);
    add(Action::pdf);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::undo, placement_ || document_.canUndo());
    add(Action::redo, document_.canRedo());
    add(Action::cut, hasSelection());
    add(Action::cutPlace, hasSelection());
    add(Action::copy, hasSelection());
    add(Action::paste, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::pasteInline, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::pastePlace, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::selectAll);
    add(Action::find);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::view);
    add(Action::structure);
    const auto tools = createMenu(brush);
    for (const auto action : {Action::liquifyAll, Action::bakeAll, Action::rewrapAll}) {
        addMenuItem(tools, menuBase + static_cast<UINT>(action), commands[index(action)].label,
            !document_.text().empty());
    }
    addMenuItem(tools, menuBase + static_cast<UINT>(Action::insertSymbol), toolNames[index(Tool::symbols)]);
    addMenuItem(menu, toolsSubmenu, L"Tools", true, false, tools);
    add(Action::settings);
    add(Action::close);

    popup_ = Popup::app;
    updateBar(headerAnimation_, true, true, 1.0, GetTickCount64());
    positionChrome();
    POINT anchor{scale(7), scale(titleHeight + 3)};
    ClientToScreen(window_, &anchor);
    InvalidateRect(header_, nullptr, FALSE);
    const auto selected = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_RIGHTBUTTON, anchor.x, anchor.y, 0, window_, nullptr));
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    InvalidateRect(header_, nullptr, FALSE);
    if (selected >= menuBase && selected < menuBase + actionCount) run(static_cast<Action>(selected - menuBase));
}

void Editor::openWorkspaceMenu(POINT point) {
    if (popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    const auto add = [&](Action action, bool enabled = true) {
        addMenuItem(menu, menuBase + static_cast<UINT>(action), commands[index(action)].label, enabled);
    };
    add(Action::undo, placement_ || document_.canUndo());
    add(Action::redo, document_.canRedo());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::cut, hasSelection());
    add(Action::cutPlace, hasSelection());
    add(Action::copy, hasSelection());
    add(Action::paste, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::pasteInline, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::pastePlace, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::erase, hasSelection());
    add(Action::eraseCells, hasSelection());
    add(Action::selectAll);
    add(Action::find);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::indent);
    add(Action::outdent);
    if (hasSelection()) {
        add(Action::liquify);
        if (selectionContainsParagraphBreak()) add(Action::liquifyParagraphs);
        add(Action::bakeWrapping);
    }
    const auto signs = createMenu(brush);
    addMenuItem(signs, signsHidden, L"Off", true, settings_.formattingSigns == CountVisibility::hidden);
    addMenuItem(signs, signsSelection, L"Selected text only", true, settings_.formattingSigns == CountVisibility::selection);
    addMenuItem(signs, signsAlways, L"Always", true, settings_.formattingSigns == CountVisibility::always);
    addMenuItem(menu, signsMenu, L"Formatting signs", true, false, signs);
    add(Action::insertSymbol);
    if (!settings_.paged) addMenuItem(menu, wrapToggle, L"Enable line wrapping", true, settings_.wrap);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::properties, !path_.empty());
    ClientToScreen(workspace_, &point);
    popup_ = Popup::workspace;
    const auto chosen = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr));
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    if (chosen >= signsHidden && chosen <= signsAlways) {
        settings_.formattingSigns = chosen == signsHidden ? CountVisibility::hidden :
            chosen == signsSelection ? CountVisibility::selection : CountVisibility::always;
        saveSettings();
        repaintGutter();
    } else if (chosen == wrapToggle) applyWrapCommand(chosen);
    else if (chosen >= menuBase && chosen < menuBase + actionCount) run(static_cast<Action>(chosen - menuBase));
}

void Editor::openWrapMenu(POINT point) {
    if (popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    addMenuItem(menu, wrapAdjust, L"Adjust to workspace", true, settings_.wrapSnap == WrapSnap::adjust);
    addMenuItem(menu, wrapAlways, L"Always snap", true, settings_.wrapSnap == WrapSnap::always);
    addMenuItem(menu, wrapNever, L"Never snap", true, settings_.wrapSnap == WrapSnap::never);
    addMenuItem(menu, wrapPageWidth, L"Snap to page width", true, settings_.wrapSnap == WrapSnap::pageWidth);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addMenuItem(menu, wrapToggle, L"Enable line wrapping", true, settings_.wrap);
    for (const auto action : {Action::liquifyAll, Action::bakeAll}) {
        addMenuItem(menu, menuBase + static_cast<UINT>(action), commands[index(action)].label,
            !document_.text().empty());
    }
    ClientToScreen(workspace_, &point);
    popup_ = Popup::workspace;
    const auto chosen = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr));
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    if (chosen >= wrapAdjust && chosen <= wrapToggle) applyWrapCommand(chosen);
    else if (chosen >= menuBase && chosen < menuBase + actionCount) run(static_cast<Action>(chosen - menuBase));
}

void Editor::applyWrapCommand(UINT command) {
    const auto selection = document_.selection();
    const auto source = selectionBackward_ ? selection.start : selection.end;
    const auto anchor = virtualCaret_ ? gridScreen(*virtualCaret_) : caretAt(source);
    const bool leavingPageWidth = settings_.wrapSnap == WrapSnap::pageWidth &&
        command >= wrapAdjust && command < wrapPageWidth;
    const auto previousEdge = wrapGuideEdge();
    if (command == wrapToggle) settings_.wrap = !settings_.wrap;
    else {
        const auto mode = static_cast<WrapSnap>(command - wrapAdjust);
        if (leavingPageWidth) {
            if (mode == WrapSnap::always) {
                const auto offset = MulDiv(canvasWidth_ - previousEdge, 96, dpi_);
                settings_.wrapSnapOffset = offset > settings_.wrapPadding ? offset : 0;
            } else {
                settings_.wrapColumns = 0;
            }
        }
        settings_.wrapSnap = mode;
    }
    virtualCaret_.reset();
    activeRow_.reset();
    invalidateFolds();
    synchronize(false);
    const auto point = caretAt(source);
    const int horizontal = leavingPageWidth ? (wrapSnapped() ? 0 : wrapGuideEdge() - previousEdge) : point.x - anchor.x;
    scrollTo({viewportScroll_.x + horizontal, viewportScroll_.y + point.y - anchor.y});
    saveSettings();
    SetFocus(edit_);
}

void Editor::openPlacementMenu(POINT point) {
    if (!placement_ || placementPrompt_ || popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    const auto mode = placement_->mode;
    addMenuItem(menu, placementFill, L"Fill", true, mode == GridMode::fill);
    addMenuItem(menu, placementOverlap, L"Overlap", true, mode == GridMode::overlap);
    addMenuItem(menu, placementObscure, L"Obscure", true, mode == GridMode::obscure);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addMenuItem(menu, placementApply, L"Apply");
    addMenuItem(menu, placementCancel, L"Cancel");
    ClientToScreen(workspace_, &point);
    popup_ = Popup::placement;
    const auto chosen = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr));
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    if (!placement_) return;
    if (chosen == placementApply || chosen == placementCancel) finishPlacement(chosen == placementApply);
    else if (chosen >= placementFill && chosen <= placementObscure) {
        placement_->mode = static_cast<GridMode>(chosen - placementFill);
        refreshPlacement();
    }
}

void Editor::openWindowsMenu() {
    if (popup_ != Popup::none) return;
    const auto rect = headerFilename();
    std::vector<HWND> windows;
    EnumWindows([](HWND candidate, LPARAM data) -> BOOL {
        wchar_t name[32]{};
        if (IsWindowVisible(candidate) && GetClassNameW(candidate, name, static_cast<int>(std::size(name))) &&
            std::wstring_view(name) == L"CleanSlate")
            reinterpret_cast<std::vector<HWND>*>(data)->push_back(candidate);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&windows));

    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    constexpr std::wstring_view suffix = L" — CleanSlate";
    constexpr UINT firstWindow = 0xd000;
    std::vector<std::wstring> titles;
    titles.reserve(windows.size());
    for (const auto candidate : windows) {
        auto& title = titles.emplace_back(static_cast<std::size_t>(GetWindowTextLengthW(candidate)) + 1, L'\0');
        title.resize(GetWindowTextW(candidate, title.data(), static_cast<int>(title.size())));
        if (title.ends_with(suffix)) title.resize(title.size() - suffix.size());
    }
    for (std::size_t n = 0; n < windows.size(); ++n)
        addMenuItem(menu, firstWindow + static_cast<UINT>(n), titles[n].c_str(), true, windows[n] == window_);
    POINT anchor{rect.left, rect.bottom + scale(3)};
    ClientToScreen(header_, &anchor);
    popup_ = Popup::windows;
    animateBar(false);
    RedrawWindow(header_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    const auto chosen = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, anchor.x, anchor.y, 0, window_, nullptr));
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    InvalidateRect(header_, nullptr, FALSE);
    if (chosen < firstWindow || chosen - firstWindow >= windows.size()) return;
    const auto target = windows[chosen - firstWindow];
    if (!IsWindow(target)) return;
    const auto foreground = GetLastActivePopup(target);
    if (IsIconic(target)) ShowWindowAsync(target, SW_RESTORE);
    SetForegroundWindow(IsWindowVisible(foreground) ? foreground : target);
}

void Editor::openWindowMenu(POINT point) {
    if (busy() || popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    addMenuItem(menu, restoreWindow, L"Restore", maximized_ || rolled_ || IsIconic(window_));
    addMenuItem(menu, moveWindow, L"Move", !maximized_);
    addMenuItem(menu, sizeWindow, L"Size", !maximized_ && !rolled_);
    addMenuItem(menu, minimizeWindow, L"Minimize", !rolled_ && !IsIconic(window_));
    addMenuItem(menu, maximizeWindow, L"Maximize", !maximized_ && !rolled_);
    addMenuItem(menu, closeWindow, L"Close");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addMenuItem(menu, pinWindow, L"Pin window on top", true, settings_.pin);
    addMenuItem(menu, toggleTheme, dark_ ? L"Toggle to light mode" : L"Toggle to dark mode");
    addMenuItem(menu, followTheme, L"Use system theme", true, settings_.systemTheme);
    addMenuItem(menu, toggleCleanMode, L"Clean mode", true, cleanMode_);

    ClientToScreen(header_, &point);
    popup_ = Popup::window;
    const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr);
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    switch (selected) {
    case restoreWindow:
        if (rolled_) toggleRoll();
        else if (maximized_) toggleMaximize();
        else ShowWindow(window_, SW_RESTORE);
        break;
    case moveWindow: SendMessageW(window_, WM_SYSCOMMAND, SC_MOVE, 0); break;
    case sizeWindow: SendMessageW(window_, WM_SYSCOMMAND, SC_SIZE, 0); break;
    case minimizeWindow: headerCommand(HeaderPart::minimize); break;
    case maximizeWindow: headerCommand(HeaderPart::maximize); break;
    case closeWindow: headerCommand(HeaderPart::close); break;
    case pinWindow: headerCommand(HeaderPart::pin); break;
    case toggleTheme: headerCommand(HeaderPart::theme); break;
    case followTheme:
        settings_.systemTheme = true;
        applyThemePreference();
        saveSettings();
        break;
    case toggleCleanMode: setCleanMode(!cleanMode_); break;
    }
}

void Editor::headerCommand(HeaderPart part) {
    switch (part) {
    case HeaderPart::menu: openMenu(); break;
    case HeaderPart::theme:
        settings_.systemTheme = false;
        settings_.dark = !dark_;
        applyThemePreference();
        saveSettings();
        break;
    case HeaderPart::pin:
        settings_.pin = !settings_.pin;
        SetWindowPos(window_, settings_.pin ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        saveSettings();
        if (rolled_) toggleRoll();
        InvalidateRect(header_, nullptr, FALSE);
        break;
    case HeaderPart::minimize: minimize(); break;
    case HeaderPart::maximize: if (!rolled_ && !rollStarted_) toggleMaximize(); break;
    case HeaderPart::close: run(Action::close); break;
    default: break;
    }
}

LRESULT Editor::headerMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    switch (message) {
    case WM_PAINT: renderHeader(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDBLCLK:
        if (headerPart(point) == HeaderPart::caption) {
            captionPress_.reset();
            if (GetCapture() == header_) ReleaseCapture();
            if (rolled_) toggleRoll();
            else toggleMaximize();
        }
        return 0;
    case WM_LBUTTONDOWN: {
        cancelPlacementClipboard();
        const auto part = headerPart(point);
        if (part == HeaderPart::caption && !maximized_) {
            POINT screen = point;
            ClientToScreen(header_, &screen);
            captionPress_ = screen;
            SetCapture(header_);
        } else if (part != HeaderPart::caption) {
            pressedPart_ = part;
            SetCapture(header_);
            InvalidateRect(header_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        const auto pressed = pressedPart_;
        pressedPart_ = HeaderPart::none;
        captionPress_.reset();
        if (GetCapture() == header_) ReleaseCapture();
        InvalidateRect(header_, nullptr, FALSE);
        if (pressed != HeaderPart::none && pressed == headerPart(point)) headerCommand(pressed);
        return 0;
    }
    case WM_RBUTTONUP: {
        const auto label = headerFilename();
        if (PtInRect(&label, point)) openWindowsMenu();
        else if (placement_) finishPlacement(false);
        else openWindowMenu(point);
        return 0;
    }
    case WM_CAPTURECHANGED:
        pressedPart_ = HeaderPart::none;
        captionPress_.reset();
        return 0;
    case WM_MOUSEMOVE: {
        updateToolbarPointer();
        if (captionPress_) {
            POINT screen = point;
            ClientToScreen(header_, &screen);
            if (std::abs(screen.x - captionPress_->x) >= GetSystemMetricsForDpi(SM_CXDRAG, dpi_) ||
                std::abs(screen.y - captionPress_->y) >= GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) {
                captionPress_.reset();
                if (GetCapture() == header_) ReleaseCapture();
                SendMessageW(window_, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(screen.x, screen.y));
                return 0;
            }
        }
        const auto part = headerPart(point);
        if (hotPart_ != part) {
            hotPart_ = part;
            InvalidateRect(header_, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, header_, 0};
        TrackMouseEvent(&track);
        return 0;
    }
    case WM_MOUSELEAVE:
        updateToolbarPointer();
        hotPart_ = HeaderPart::none;
        InvalidateRect(header_, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(header_, message, wParam, lParam);
}

LRESULT Editor::statusMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (busy() && (message == WM_LBUTTONDOWN || message == WM_LBUTTONUP || message == WM_LBUTTONDBLCLK)) return 0;
    const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    const auto track = zoomTrack();
    const auto zoomAtPointer = [&] {
        const auto relative = static_cast<int>(point.x - track.left) - scale(4);
        const auto span = std::max(1, static_cast<int>(track.right - track.left) - scale(8));
        const int zoom = minimumZoom + MulDiv(relative, maximumZoom - minimumZoom, span);
        changeZoom(std::abs(zoom - 100) <= 2 ? 100 : zoom, false);
    };
    switch (message) {
    case WM_RBUTTONUP:
        if (placement_) finishPlacement(false);
        return 0;
    case WM_PAINT: renderStatus(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_LBUTTONDOWN:
        if (PtInRect(&track, point)) {
            zoomGrab_ = true;
            SetCapture(status_);
            zoomAtPointer();
        }
        return 0;
    case WM_LBUTTONUP: {
        if (zoomGrab_) {
            zoomAtPointer();
            zoomGrab_ = false;
            ReleaseCapture();
            saveSettings();
            return 0;
        }
        const auto button = statusButton();
        const auto reset = zoomReset();
        const auto minus = zoomStep(false);
        const auto plus = zoomStep(true);
        if (PtInRect(&button, point)) switchView();
        else if (PtInRect(&reset, point)) changeZoom(100);
        else if (PtInRect(&minus, point)) stepZoom(-1);
        else if (PtInRect(&plus, point)) stepZoom(1);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (zoomGrab_) { zoomGrab_ = false; saveSettings(); }
        return 0;
    case WM_MOUSEMOVE: {
        updateToolbarPointer();
        if (zoomGrab_) zoomAtPointer();
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, status_, 0};
        TrackMouseEvent(&track);
        InvalidateRect(status_, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
        updateToolbarPointer();
        InvalidateRect(status_, nullptr, FALSE);
        return 0;
    }
    return DefWindowProcW(status_, message, wParam, lParam);
}

void Editor::positionBar(HWND bar, int height, bool bottom, bool autoHide, const BarAnimation& animation) {
    RECT client{};
    GetClientRect(window_, &client);
    const bool sliding = autoHide && settings_.headerAnimation == HeaderAnimation::slide;
    const auto offset = sliding ? static_cast<int>(std::lround(height * (1.0 - animation.progress))) : 0;
    const int top = bottom ? client.bottom - height + offset : -offset;
    const double opacity = interfaceStyle().opacity / 100.0 * (autoHide && !sliding ? animation.progress : 1.0);
    const auto alpha = static_cast<BYTE>(std::lround(255 * opacity));
    const bool visible = !(bottom && (rolled_ || rollStarted_)) && alpha != 0 && (!sliding || animation.progress > 0.001);
    RECT previous{};
    GetWindowRect(bar, &previous);
    MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&previous), 2);
    const RECT next{0, top, client.right, top + height};
    const bool wasVisible = (GetWindowLongPtrW(bar, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible) {
        BYTE current{};
        if (!GetLayeredWindowAttributes(bar, nullptr, &current, nullptr) || current != alpha)
            SetLayeredWindowAttributes(bar, 0, alpha, LWA_ALPHA);
    }
    if (EqualRect(&next, &previous) && visible == wasVisible) return;
    SetWindowPos(bar, HWND_TOP, 0, top, client.right, height, SWP_NOACTIVATE | SWP_NOCOPYBITS |
        (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    RECT exposed{};
    UnionRect(&exposed, &previous, &next);
    InvalidateRect(workspace_, &exposed, FALSE);
    if (visible) RedrawWindow(bar, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
}

void Editor::positionChrome() {
    if (!header_ || !status_) return;
    const bool clean = cleanMode_ && !rolled_ && !rollStarted_;
    positionBar(header_, scale(titleHeight), false, clean && settings_.hideHeader, headerAnimation_);
    positionBar(status_, scale(statusHeight), true, clean && settings_.hideStatus && !busy(), statusAnimation_);
}

void Editor::paintChrome() {
    // Present the canvas first, then refresh both visible layered surfaces.
    RedrawWindow(workspace_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
    for (const auto bar : {header_, status_}) {
        if (!IsWindowVisible(bar)) continue;
        BYTE alpha{};
        if (GetLayeredWindowAttributes(bar, nullptr, &alpha, nullptr))
            SetLayeredWindowAttributes(bar, 0, alpha, LWA_ALPHA);
        RedrawWindow(bar, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
    }
}

void Editor::updateBar(BarAnimation& animation, bool active, bool heldOpen, double proximity, ULONGLONG now) {
    if (active || heldOpen) animation.lastHover = now;
    if (heldOpen) {
        animation.progress = animation.from = animation.goal = 1.0;
        animation.locked = true;
        return;
    }
    const bool waiting = !active && now - animation.lastHover < static_cast<ULONGLONG>(settings_.chromeDelayMs);
    if (!active && !waiting) animation.locked = false;

    const bool gradual = settings_.headerAnimation == HeaderAnimation::gradual;
    if (gradual && active && !animation.locked) {
        // Smootherstep keeps the slope gentle at both ends of the hover area.
        animation.progress = proximity * proximity * proximity * (proximity * (6 * proximity - 15) + 10);
        animation.goal = animation.from = animation.progress;
        animation.locked = proximity >= 1.0;
        return;
    }

    if (gradual && waiting) return;
    const double goal = animation.locked || (!gradual && (active || (waiting && animation.goal == 1.0))) ? 1.0 : 0.0;
    if (goal != animation.goal) {
        animation.goal = goal;
        animation.from = animation.progress;
        animation.transition = now;
    }
    if (animation.progress != goal) {
        const auto duration = settings_.headerAnimation == HeaderAnimation::slide ? 155 : settings_.chromeFadeMs;
        animation.progress = animation.from + (goal - animation.from) * animationProgress(animation.transition, duration);
    }
    if (goal == 1.0 && animation.progress == 1.0 && active) animation.locked = true;
}

void Editor::animateBar(bool bottom) {
    if (bottom && busy()) return;
    if (!cleanMode_ || rolled_ || rollStarted_ || IsIconic(window_)) return;
    const auto height = scale(bottom ? statusHeight : titleHeight);
    POINT pointer{};
    GetCursorPos(&pointer);
    const auto under = WindowFromPoint(pointer);
    ScreenToClient(window_, &pointer);
    RECT client{};
    GetClientRect(window_, &client);
    const bool inside = PtInRect(&client, pointer) && (under == window_ || IsChild(window_, under));
    const auto distance = (bottom ? client.bottom - 1 - pointer.y : pointer.y) - height;
    const auto radius = interfaceFadeRadius();
    const double proximity = std::clamp((radius - distance) / (radius * (2.0 / 3.0)), 0.0, 1.0);
    const bool held = bottom ? zoomGrab_ : (popup_ == Popup::app || popup_ == Popup::window || popup_ == Popup::windows ||
        pressedPart_ != HeaderPart::none || captionPress_.has_value());
    auto& animation = bottom ? statusAnimation_ : headerAnimation_;
    const auto progress = animation.progress;
    updateBar(animation, inside && distance < radius, held, proximity, GetTickCount64());
    if (progress != animation.progress) positionBar(bottom ? status_ : header_, height, bottom, true, animation);
}

void Editor::refreshChrome() {
    headerAnimation_ = {};
    statusAnimation_ = {};
    headerAnimation_.lastHover = statusAnimation_.lastHover = GetTickCount64();
    const bool active = cleanMode_ && !rolled_ && !rollStarted_;
    if (active && settings_.hideHeader) SetTimer(window_, headerTimer, 16, nullptr);
    else KillTimer(window_, headerTimer);
    if (active && settings_.hideStatus) SetTimer(window_, statusTimer, 16, nullptr);
    else KillTimer(window_, statusTimer);
    positionChrome();
}

void Editor::setCleanMode(bool enabled) {
    if (cleanMode_ == enabled) return;
    cleanMode_ = enabled;
    refreshChrome();
}

void Editor::minimize() {
    if (settings_.pin || rolled_) toggleRoll();
    else ShowWindow(window_, SW_MINIMIZE);
}

void Editor::toggleRoll() {
    if (maximized_) toggleMaximize();
    RECT rect{};
    GetWindowRect(window_, &rect);
    if (!rolled_ && !rollStarted_) expandedHeight_ = rect.bottom - rect.top;
    rollFrom_ = rect.bottom - rect.top;
    rolled_ = !rolled_;
    rollStarted_ = GetTickCount64();
    refreshChrome();
    SetTimer(window_, rollTimer, 16, nullptr);
    animateRoll();
}

void Editor::animateRoll() {
    const auto progress = animationProgress(rollStarted_, 175);
    const auto target = rolled_ ? scale(titleHeight) : expandedHeight_;
    const auto height = static_cast<int>(std::lround(rollFrom_ + (target - rollFrom_) * progress));
    RECT rect{};
    GetWindowRect(window_, &rect);
    SetWindowPos(window_, nullptr, 0, 0, rect.right - rect.left, height,
        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (progress < 1.0) return;
    KillTimer(window_, rollTimer);
    rollStarted_ = 0;
    refreshChrome();
    if (!rolled_) {
        layout();
        SetFocus(edit_);
    }
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_NOERASE);
}

void Editor::fitMaximizedWindow(bool raise) {
    const auto monitor = MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return;
    auto bounds = info.rcMonitor;
    // Leave the shell's activation strip outside this borderless window.
    constexpr LONG revealPixels = 2;
    const bool primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
    APPBARDATA primaryBar{};
    primaryBar.cbSize = sizeof(primaryBar);
    const bool primaryAutoHide = primary && (SHAppBarMessage(ABM_GETSTATE, &primaryBar) & ABS_AUTOHIDE) &&
        SHAppBarMessage(ABM_GETTASKBARPOS, &primaryBar);
    for (const UINT edge : {ABE_LEFT, ABE_TOP, ABE_RIGHT, ABE_BOTTOM}) {
        APPBARDATA bar{};
        bar.cbSize = sizeof(bar);
        bar.uEdge = edge;
        bar.rc = info.rcMonitor;
        const bool autohide = SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) ||
            (primary && SHAppBarMessage(ABM_GETAUTOHIDEBAR, &bar)) ||
            (primaryAutoHide && primaryBar.uEdge == edge);
        if (!autohide) continue;
        switch (edge) {
        case ABE_LEFT: bounds.left += revealPixels; break;
        case ABE_TOP: bounds.top += revealPixels; break;
        case ABE_RIGHT: bounds.right -= revealPixels; break;
        case ABE_BOTTOM: bounds.bottom -= revealPixels; break;
        }
    }
    RECT current{};
    GetWindowRect(window_, &current);
    if (raise || !EqualRect(&bounds, &current))
        SetWindowPos(window_, settings_.pin ? HWND_TOPMOST : HWND_TOP, bounds.left, bounds.top,
            bounds.right - bounds.left, bounds.bottom - bounds.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | (raise ? 0 : SWP_NOZORDER));
}

void Editor::toggleMaximize() {
    if (rolled_ || rollStarted_) return;
    changingWindowMode_ = true;
    bool unpinned = false;
    if (!maximized_) {
        savedWindow_.length = sizeof(savedWindow_);
        GetWindowPlacement(window_, &savedWindow_);
        unpinned = std::exchange(settings_.pin, false);
        if (unpinned) SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        maximized_ = true;
        if (settings_.cleanOnMaximize) setCleanMode(true);
        fitMaximizedWindow(true);
    } else {
        maximized_ = false;
        if (settings_.cleanOnMaximize && !settings_.defaultClean) setCleanMode(false);
        SetWindowPlacement(window_, &savedWindow_);
        SetWindowPos(window_, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
    changingWindowMode_ = false;
    layout();
    InvalidateRect(header_, nullptr, FALSE);
    if (unpinned) saveSettings();
}


} // namespace slate
