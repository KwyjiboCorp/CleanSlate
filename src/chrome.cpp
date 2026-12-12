#include "editor.hpp"

#include <algorithm>
#include <array>
#include <cmath>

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
        const auto ink = part == HeaderPart::close && hot ? RGB(255,255,255) :
            pinned ? colors.accent : hot ? colors.ink : colors.muted;
        if (hot || pinned) {
            --rect.bottom;
            fill(dc, rect, part == HeaderPart::close ? RGB(178,45,50) : colors.hover);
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
    const auto name = path_.empty() ? std::wstring(L"Untitled.txt") : path_.filename().wstring();
    const auto caption = name + (document_.dirty() ? L"  •" : L"");
    const auto center = bounds.right / 2;
    const int titleLeft = std::max(scale(appButtonWidth + 4), static_cast<int>(center - scale(220)));
    const int titleRight = std::min(static_cast<int>(headerButton(HeaderPart::theme).left) - scale(7),
        static_cast<int>(center + scale(220)));
    const auto previous = SelectObject(dc, uiFont_);
    if (titleRight > titleLeft) {
        const auto half = std::min(center - titleLeft, titleRight - center);
        const auto rect = half > scale(40) ? RECT{center - half, 0, center + half, bounds.bottom} :
            RECT{titleLeft, 0, titleRight, bounds.bottom};
        label(dc, caption, rect, colors.muted, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    }
    SelectObject(dc, previous);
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

void Editor::changeZoom(int zoom, bool persist, std::optional<POINT> pointer) {
    zoom = std::clamp(zoom, minimumZoom, maximumZoom);
    if (zoom == settings_.zoom) return;
    captureSelection();
    const auto selection = document_.selection();
    auto source = selectionBackward_ ? selection.start : selection.end;
    const auto oldScale = pageScale_;
    std::optional<std::size_t> sheet;
    if (settings_.paged && pointer) sheet = pageUnder(*pointer);
    POINT offset{};
    if (sheet) {
        const auto bounds = pageRect(*sheet);
        offset = {pointer->x - bounds.left, pointer->y - bounds.top};
    } else if (pointer && !settings_.paged) {
        if (textUnder(*pointer)) {
            source = offsetAt(*pointer, 0).offset;
            const auto before = caretAt(source);
            offset = {pointer->x - before.x, pointer->y - before.y};
        } else pointer.reset();
    } else {
        pointer.reset();
    }

    const auto preferredPage = settings_.paged ? std::optional{activePage_} : std::nullopt;
    POINT anchor = pointer ? *pointer : caretAt(source, preferredPage);
    if (!pointer) {
        anchor.x = std::clamp<LONG>(anchor.x, scale(12), std::max(scale(12), canvasWidth_ - scale(18)));
        const auto top = canvasTop() + scale(6);
        anchor.y = std::clamp<LONG>(anchor.y, top, std::max(top, canvasHeight_ - plainLine_));
    }
    settings_.zoom = zoom;
    verticalGoal_.reset();
    layoutWorkspace();
    auto point = caretAt(source, preferredPage);
    if (sheet) {
        const auto bounds = pageRect(*sheet);
        point = {bounds.left, bounds.top};
    }
    const auto ratio = pageScale_ / oldScale;
    const auto scroll = scrollPosition();
    scrollTo({scroll.x + point.x + std::lround(offset.x * ratio) - anchor.x,
              scroll.y + point.y + std::lround(offset.y * ratio) - anchor.y});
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
    const auto level = sectionCycle_ ? L"Level " + std::to_wstring(document_.structure().sectionOrder(*sectionCycle_)) : std::wstring{};
    if (!level.empty()) position += L"     " + level;
    std::wstring counts, compact;
    if (range.length() && std::any_of(settings_.selectionCounts.begin(), settings_.selectionCounts.end(), [](bool enabled) { return enabled; })) {
        if (countedRevision_ != document_.revision() || countedSelection_ != range) {
            selectionStats_ = document_.selectionStats();
            countedRevision_ = document_.revision();
            countedSelection_ = range;
        }
        const auto add = [&](SelectionCount kind, std::size_t n, const wchar_t* name, const wchar_t* shortName) {
            if (!settings_.selectionCounts[static_cast<std::size_t>(kind)]) return;
            if (!counts.empty()) { counts += L"   "; compact += L"  "; }
            const auto number = std::to_wstring(n);
            counts += number + L" " + name;
            if (n != 1) counts += L"s";
            compact += number + shortName;
        };
        add(SelectionCount::characters, selectionStats_.characters, L"character", L" ch");
        add(SelectionCount::words, selectionStats_.words, L"word", L" w");
        add(SelectionCount::lines, selectionStats_.lines, L"line", L" ln");
        add(SelectionCount::paragraphs, selectionStats_.paragraphs, L"paragraph", L" ¶");
        if (settings_.selectionCounts[static_cast<std::size_t>(SelectionCount::pages)]) {
            if (countedPageRevision_ != document_.revision() || countedPageSelection_ != range) {
                selectedPages_ = pagesTouched(printedPages(), range);
                countedPageRevision_ = document_.revision();
                countedPageSelection_ = range;
            }
            add(SelectionCount::pages, selectedPages_, L"page", L" pg");
        }
        position += L"     " + counts;
    } else if (!range.length()) {
        const auto count = document_.structure().paragraphs.size();
        if (count) position += L"     " + std::to_wstring(count) + (count == 1 ? L" paragraph" : L" paragraphs");
    }
    const auto button = statusButton();
    const auto track = zoomTrack();
    const auto reset = zoomReset();
    const auto formatRight = zoomStep(false).left - scale(9);
    const auto formatWidth = formatRight > scale(counts.empty() ? 240 : 510) ? scale(104) : 0;
    if (!counts.empty()) {
        const auto fits = [&](const std::wstring& string) {
            SIZE size{};
            GetTextExtentPoint32W(dc, string.data(), static_cast<int>(string.size()), &size);
            return size.cx <= formatRight - formatWidth - scale(14);
        };
        if (!level.empty()) {
            counts = level + L"   " + counts;
            compact = level + L"  " + compact;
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
    fill(item.hDC, rect, item.itemState & ODS_SELECTED ? colors.hover : colors.chrome);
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
    label(item.hDC, name, padded, disabled ? colors.muted : colors.ink, DT_SINGLELINE | DT_VCENTER);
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

    for (const auto action : {Action::newFile, Action::open, Action::save, Action::saveAs, Action::print, Action::pdf}) add(action);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::undo, document_.canUndo());
    add(Action::redo, document_.canRedo());
    add(Action::cut, hasSelection());
    add(Action::cutPlace, hasSelection());
    add(Action::copy, hasSelection());
    add(Action::paste, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::pasteInline, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::pastePlace, IsClipboardFormatAvailable(CF_UNICODETEXT));
    add(Action::selectAll);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::view);
    add(Action::structure);
    const auto tools = createMenu(brush);
    for (const auto action : {Action::liquifyAll, Action::bakeAll, Action::rewrapAll}) {
        addMenuItem(tools, menuBase + static_cast<UINT>(action), commands[index(action)].label,
            !document_.text().empty());
    }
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
    add(Action::undo, document_.canUndo());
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
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::indent);
    add(Action::outdent);
    if (hasSelection()) {
        add(Action::liquify);
        if (selectionContainsParagraphBreak()) add(Action::liquifyParagraphs);
        add(Action::bakeWrapping);
    }
    if (!settings_.paged) addMenuItem(menu, wrapToggle, L"Enable line wrapping", true, settings_.wrap);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    add(Action::properties, !path_.empty());
    ClientToScreen(workspace_, &point);
    popup_ = Popup::workspace;
    const auto chosen = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr));
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    if (chosen == wrapToggle) applyWrapCommand(chosen);
    else if (chosen >= menuBase && chosen < menuBase + actionCount) run(static_cast<Action>(chosen - menuBase));
}

void Editor::openWrapMenu(POINT point) {
    if (popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    addMenuItem(menu, wrapAdjust, L"Adjust to workspace", true, settings_.wrapSnap == WrapSnap::adjust);
    addMenuItem(menu, wrapAlways, L"Always snap", true, settings_.wrapSnap == WrapSnap::always);
    addMenuItem(menu, wrapNever, L"Never snap", true, settings_.wrapSnap == WrapSnap::never);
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
    if (command == wrapToggle) settings_.wrap = !settings_.wrap;
    else settings_.wrapSnap = static_cast<WrapSnap>(command - wrapAdjust);
    virtualCaret_.reset();
    activeRow_.reset();
    updatePlainLayout();
    layoutViewport();
    synchronize(false);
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
    case WM_RBUTTONUP:
        if (placement_) finishPlacement(false);
        else openWindowMenu(point);
        return 0;
    case WM_CAPTURECHANGED:
        pressedPart_ = HeaderPart::none;
        captionPress_.reset();
        return 0;
    case WM_MOUSEMOVE: {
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
        if (zoomGrab_) zoomAtPointer();
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, status_, 0};
        TrackMouseEvent(&track);
        InvalidateRect(status_, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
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
    const double opacity = settings_.chromeOpacityPercent / 100.0 * (autoHide && !sliding ? animation.progress : 1.0);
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
    const bool held = bottom ? zoomGrab_ : (popup_ == Popup::app || popup_ == Popup::window ||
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

void Editor::toggleMaximize() {
    if (rolled_ || rollStarted_) return;
    changingWindowMode_ = true;
    if (!maximized_) {
        savedWindow_.length = sizeof(savedWindow_);
        GetWindowPlacement(window_, &savedWindow_);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
        const auto& rect = monitor.rcMonitor;
        maximized_ = true;
        if (settings_.cleanOnMaximize) setCleanMode(true);
        SetWindowPos(window_, settings_.pin ? HWND_TOPMOST : HWND_TOP,
            rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top, SWP_FRAMECHANGED | SWP_NOACTIVATE);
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
}


} // namespace slate
