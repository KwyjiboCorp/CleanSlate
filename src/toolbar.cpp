#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace slate {
namespace {
constexpr int toolButton = 27;
constexpr int panelWidth = 250;
constexpr int toolGap = 6;
constexpr UINT toolInputBase = 201;
constexpr ULONGLONG revealHold = 750, revealFade = 250;

RECT inset(RECT rect, int amount) {
    InflateRect(&rect, -amount, -amount);
    return rect;
}

void label(HDC dc, std::wstring_view text, RECT rect, COLORREF ink, UINT flags = DT_LEFT) {
    SetTextColor(dc, ink);
    DrawTextW(dc, text.data(), static_cast<int>(text.size()), &rect,
        flags | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
}

double proximity(RECT bounds, POINT point, int radius) {
    const auto x = std::max({bounds.left - point.x, point.x - bounds.right, 0L});
    const auto y = std::max({bounds.top - point.y, point.y - bounds.bottom, 0L});
    return std::clamp(1.0 - std::hypot(static_cast<double>(x), static_cast<double>(y)) / std::max(1, radius), 0.0, 1.0);
}
} // namespace

Editor::ToolLayout Editor::toolbarLayout() const {
    ToolLayout result;
    const auto gap = scale(toolGap);
    const auto button = scale(toolButton);
    const auto edge = canvasWidth_ - gap;
    const auto start = canvasTop() + gap;
    const auto bottom = canvasHeight_ - gap;
    if (rolled_ || rollStarted_ || edge < scale(100) || start >= bottom) return result;

    int left = edge - button;
    if (!settings_.paged && settings_.wrap && settings_.toolbar.position == ToolbarPosition::followWrapping) {
        const auto guide = wrapGuideEdge();
        if (guide >= scale(90) && guide < edge)
            left = guide + gap + button <= edge ? guide + gap :
                std::max(scale(7), guide - gap - button);
    }
    const auto width = std::min(scale(panelWidth), edge - scale(8));
    const auto outer = left + button + gap;
    const auto panelLeft = outer + width <= edge ? outer :
        std::clamp(left - gap - width, scale(7), std::max(scale(7), edge - width));

    auto iconY = start;
    for (const auto tool : settings_.toolbar.order) {
        if (!settings_.toolbar.visible[index(tool)]) continue;
        result.buttons[index(tool)] = {left, iconY, left + button, iconY + button};
        iconY += button + gap;
    }
    const auto findHeight = scale(replaceExpanded_ ? 136 : 85);
    const auto reserved = tools_[index(Tool::find)].open ? findHeight + gap : 0;
    const auto symbolHeight = std::min(scale(symbolFilterOpen_ ? 254 : 230), std::max(scale(36), bottom - start - reserved));
    int openHeight = 0;
    for (const auto tool : settings_.toolbar.order)
        if (tools_[index(tool)].open) openHeight += (tool == Tool::find ? findHeight : symbolHeight) + gap;
    if (openHeight > 0) openHeight -= gap;

    const bool twoOpen = tools_[index(Tool::find)].open && tools_[index(Tool::symbols)].open;
    const bool compact = twoOpen && bottom - start < findHeight + gap + scale(90);
    if (compact) {
        const auto leftSpace = left - gap - scale(7);
        const auto rightSpace = edge - outer;
        const bool split = std::min(leftSpace, rightSpace) >= scale(125) &&
            std::max(leftSpace, rightSpace) < 2 * scale(162) + gap;
        const bool onRight = rightSpace >= leftSpace;
        const auto sharedWidth = std::min(width, (std::max(leftSpace, rightSpace) - gap) / 2);
        for (std::size_t n = 0; n < toolCount; ++n) {
            const auto tool = settings_.toolbar.order[n];
            const bool right = split ? (n == 0 ? onRight : !onRight) : onRight;
            const auto paneWidth = split ? std::min(width, right ? rightSpace : leftSpace) : sharedWidth;
            const auto distance = split ? 0 : static_cast<int>(n) * (paneWidth + gap);
            const auto x = right ? outer + distance : left - gap - paneWidth - distance;
            const auto height = tool == Tool::find ? findHeight : std::min(scale(230), bottom - start);
            result.panels[index(tool)] = {x, start, x + paneWidth, std::min(bottom, start + height)};
        }
    } else {
        auto y = start;
        for (const auto tool : settings_.toolbar.order) {
            if (!tools_[index(tool)].open) continue;
            const auto& anchor = result.buttons[index(tool)];
            const auto height = tool == Tool::find ? findHeight : symbolHeight;
            y = std::max(y, std::min<int>(anchor.top, bottom - openHeight));
            result.panels[index(tool)] = {panelLeft, y, panelLeft + width, std::min(y + height, bottom)};
            y += height + gap;
            openHeight -= height + gap;
        }
    }
    const auto& find = result.panels[index(Tool::find)];
    if (!IsRectEmpty(&find)) {
        result.fields[static_cast<std::size_t>(ToolField::query)] =
            {find.left + scale(8), find.top + scale(22), find.right - scale(8), find.top + scale(44)};
        if (replaceExpanded_)
            result.fields[static_cast<std::size_t>(ToolField::replacement)] =
                {find.left + scale(8), find.top + scale(84), find.right - scale(8), find.top + scale(106)};
    }
    const auto& symbols = result.panels[index(Tool::symbols)];
    if (!IsRectEmpty(&symbols)) {
        const auto gridTop = symbols.top + scale(22);
        const auto footerTop = std::max<LONG>(gridTop, symbols.bottom - scale(22));
        const auto filterHeight = symbolFilterOpen_ && footerTop - gridTop >= scale(35) ? scale(23) : 0;
        result.symbolGrid = {symbols.left + scale(7), gridTop, symbols.right - scale(13), footerTop - filterHeight};
        result.symbolRail = {symbols.right - scale(12), gridTop, symbols.right - scale(5), footerTop - filterHeight};
        result.symbolFooter = {symbols.left + scale(5), footerTop, symbols.right - scale(5), symbols.bottom};
        if (filterHeight)
            result.fields[static_cast<std::size_t>(ToolField::symbolFilter)] =
                {symbols.left + scale(8), footerTop - filterHeight + scale(2), symbols.right - scale(8), footerTop - scale(1)};
    }
    return result;
}

RECT Editor::toolControl(const ToolLayout& layout, Tool tool, ToolPart part) const {
    const auto panel = layout.panels[index(tool)];
    if (IsRectEmpty(&panel)) return {};
    const auto at = [&](int x, int y, int width, int height) -> RECT {
        const auto slot = panel.right - panel.left;
        return {panel.left + MulDiv(slot, x, panelWidth), panel.top + scale(y),
            panel.left + MulDiv(slot, x + width, panelWidth), panel.top + scale(y + height)};
    };
    if (part == ToolPart::pin || part == ToolPart::retract) {
        const auto right = panel.right - scale(part == ToolPart::pin ? 21 : 4);
        return {right - scale(16), panel.top + scale(2), right, panel.top + scale(19)};
    }
    if (tool == Tool::symbols) {
        if (part == ToolPart::grid) return layout.symbolGrid;
        if (part == ToolPart::gridScroll) return layout.symbolRail;
        if (part == ToolPart::filterField) return layout.fields[static_cast<std::size_t>(ToolField::symbolFilter)];
        auto footer = layout.symbolFooter;
        if (part == ToolPart::filter) {
            footer.right = footer.left + scale(22);
            return footer;
        }
        return {};
    }
    switch (part) {
    case ToolPart::query: return layout.fields[static_cast<std::size_t>(ToolField::query)];
    case ToolPart::replacement: return layout.fields[static_cast<std::size_t>(ToolField::replacement)];
    case ToolPart::previous: return at(8, 47, 57, 21);
    case ToolPart::all: return at(69, 47, 57, 21);
    case ToolPart::next: return at(130, 47, 77, 21);
    case ToolPart::matchCase: return at(211, 47, 31, 21);
    case ToolPart::expandReplace: return at(220, 69, 22, 14);
    case ToolPart::replaceOne: return replaceExpanded_ ? at(8, 110, 113, 21) : RECT{};
    case ToolPart::replaceAll: return replaceExpanded_ ? at(125, 110, 117, 21) : RECT{};
    default: return {};
    }
}

Editor::ToolHit Editor::toolHit(POINT point) const {
    const auto layout = toolbarLayout();
    for (const auto tool : settings_.toolbar.order) {
        if (PtInRect(&layout.buttons[index(tool)], point)) return {tool, ToolPart::button};
    }
    for (const auto tool : settings_.toolbar.order) {
        if (!PtInRect(&layout.panels[index(tool)], point)) continue;
        constexpr ToolPart parts[]{ToolPart::pin, ToolPart::retract, ToolPart::previous, ToolPart::all, ToolPart::next,
            ToolPart::matchCase, ToolPart::expandReplace, ToolPart::replaceOne, ToolPart::replaceAll, ToolPart::filter,
            ToolPart::query, ToolPart::replacement, ToolPart::filterField, ToolPart::grid, ToolPart::gridScroll};
        for (const auto part : parts) {
            const auto box = toolControl(layout, tool, part);
            if (PtInRect(&box, point)) return {tool, part};
        }
        return {tool, ToolPart::panel};
    }
    return {};
}

void Editor::openTool(Tool tool, bool replace) {
    if (rolled_ || rollStarted_) return;
    captureSelection();
    tools_[index(tool)].open = true;
    tools_[index(tool)].revealStarted = GetTickCount64();
    if (tool == Tool::find) {
        if (replace) replaceExpanded_ = true;
        focusToolInput(ToolField::query);
        const auto input = toolInputs_[static_cast<std::size_t>(ToolField::query)];
        SendMessageW(input, EM_SETSEL, 0, -1);
    } else loadSymbols();
    repaintGutter();
    refreshToolbar();
}

void Editor::closeTool(Tool tool) {
    if (activeToolInput_ && ((*activeToolInput_ == ToolField::symbolFilter) == (tool == Tool::symbols)))
        releaseToolInput(true);
    tools_[index(tool)] = {};
    if (tool == Tool::symbols) symbolPreview_.reset();
    repaintGutter();
    refreshToolbar();
}

void Editor::refreshToolbar() {
    if (!workspace_) return;
    const auto layout = toolbarLayout();
    if (activeToolInput_) {
        const auto n = static_cast<std::size_t>(*activeToolInput_);
        const auto rect = inset(layout.fields[n], scale(2));
        if (IsRectEmpty(&rect)) releaseToolInput(true);
        else {
            const auto input = toolInputs_[n];
            RECT existing{};
            GetWindowRect(input, &existing);
            MapWindowPoints(nullptr, workspace_, reinterpret_cast<POINT*>(&existing), 2);
            if (!EqualRect(&rect, &existing))
                SetWindowPos(input, HWND_TOP, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_NOACTIVATE | SWP_NOCOPYBITS);
            SendMessageW(input, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), FALSE);
        }
    }
    symbolTop_ = std::clamp(symbolTop_, 0, symbolScrollLimit(layout));
    const bool initializeTips = !toolTips_;
    const auto tip = [&](UINT_PTR id, RECT rect, const wchar_t* text) {
        TOOLINFOW entry{};
        entry.cbSize = sizeof(entry);
        entry.hwnd = workspace_;
        entry.uId = id;
        entry.rect = rect;
        entry.uFlags = TTF_SUBCLASS;
        entry.lpszText = const_cast<wchar_t*>(text);
        SendMessageW(toolTips_, initializeTips ? TTM_ADDTOOLW : TTM_NEWTOOLRECTW, 0,
            reinterpret_cast<LPARAM>(&entry));
    };
    if (initializeTips)
        toolTips_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, workspace_, nullptr, instance_, nullptr);
    if (toolTips_) {
        for (const auto tool : settings_.toolbar.order) {
            const auto base = 1 + index(tool) * 20;
            tip(base, layout.buttons[index(tool)], toolNames[index(tool)]);
            tip(base + 1, toolControl(layout, tool, ToolPart::pin), L"Pin panel");
            tip(base + 2, toolControl(layout, tool, ToolPart::retract), L"Retract panel");
        }
        for (const auto& [id, part, title] : {
            std::tuple{4u, ToolPart::previous, L"Find previous"}, std::tuple{5u, ToolPart::next, L"Find next"},
            std::tuple{6u, ToolPart::matchCase, L"Match case"}, std::tuple{7u, ToolPart::expandReplace, L"Show or hide Replace"}})
            tip(id, toolControl(layout, Tool::find, part), title);
        tip(24, toolControl(layout, Tool::symbols, ToolPart::filter), L"Filter by character name");
    }
    for (const auto& bounds : layout.buttons)
        if (!IsRectEmpty(&bounds)) InvalidateRect(workspace_, &bounds, FALSE);
    for (const auto& bounds : layout.panels)
        if (!IsRectEmpty(&bounds)) InvalidateRect(workspace_, &bounds, FALSE);
}

void Editor::toolbarTick() {
    if (!workspace_ || !IsWindowVisible(workspace_)) return;
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    if (activeToolInput_ && GetFocus() != toolInputs_[static_cast<std::size_t>(*activeToolInput_)]) {
        releaseToolInput(false);
        refreshToolbar();
    }
    const auto layout = toolbarLayout();
    const auto now = GetTickCount64();
    for (const auto tool : settings_.toolbar.order) {
        auto& state = tools_[index(tool)];
        if (!state.revealStarted || now - state.revealStarted < revealHold) continue;
        InvalidateRect(workspace_, &layout.panels[index(tool)], FALSE);
        if (now - state.revealStarted >= revealHold + revealFade) state.revealStarted = 0;
    }
    if (toolbarPointer_ && toolbarPointer_->x == pointer.x && toolbarPointer_->y == pointer.y) return;
    const auto radius = interfaceFadeRadius();
    const auto affected = [&](RECT rect) {
        return !IsRectEmpty(&rect) && (proximity(rect, pointer, radius) > 0.0 ||
            (toolbarPointer_ && proximity(rect, *toolbarPointer_, radius) > 0.0));
    };
    for (const auto& rect : layout.buttons)
        if (affected(rect)) InvalidateRect(workspace_, &rect, FALSE);
    for (const auto& rect : layout.panels)
        if (affected(rect)) InvalidateRect(workspace_, &rect, FALSE);
    toolbarPointer_ = pointer;
}

void Editor::focusToolInput(ToolField field) {
    const auto n = static_cast<std::size_t>(field);
    const auto layout = toolbarLayout();
    const auto box = inset(layout.fields[n], scale(2));
    if (IsRectEmpty(&box)) return;
    if (activeToolInput_ && *activeToolInput_ != field) releaseToolInput(false);
    auto& input = toolInputs_[n];
    if (!input) {
        input = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP,
            0, 0, 0, 0, workspace_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(toolInputBase + n)), instance_, nullptr);
        if (!input) return;
        static constexpr const wchar_t* cues[]{L"Find text", L"Replace with", L"Filter by name"};
        SendMessageW(input, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cues[n]));
        SendMessageW(input, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(scale(3), scale(3)));
        SendMessageW(input, EM_SETLIMITTEXT, 32767, 0);
    }
    activeToolInput_ = field;
    SendMessageW(input, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), FALSE);
    SetWindowPos(input, HWND_TOP, box.left, box.top, box.right - box.left, box.bottom - box.top, SWP_SHOWWINDOW);
    SetFocus(input);
    refreshToolbar();
}

void Editor::releaseToolInput(bool returnFocus) {
    if (!activeToolInput_) return;
    const auto input = toolInputs_[static_cast<std::size_t>(*activeToolInput_)];
    activeToolInput_.reset();
    if (returnFocus && GetFocus() == input) SetFocus(edit_);
    ShowWindow(input, SW_HIDE);
}

bool Editor::toolInputMessage(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result) {
    if (message == WM_CTLCOLOREDIT) {
        const auto input = reinterpret_cast<HWND>(lParam);
        if (std::find(toolInputs_.begin(), toolInputs_.end(), input) == toolInputs_.end()) return false;
        const auto dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, palette().ink);
        SetBkColor(dc, palette().canvas);
        SetDCBrushColor(dc, palette().canvas);
        result = reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        return true;
    }
    if (message != WM_COMMAND || LOWORD(wParam) < toolInputBase || LOWORD(wParam) >= toolInputBase + toolInputs_.size())
        return false;
    const auto n = LOWORD(wParam) - toolInputBase;
    if (HIWORD(wParam) == EN_CHANGE) {
        const auto input = toolInputs_[n];
        auto text = std::wstring(static_cast<std::size_t>(GetWindowTextLengthW(input)) + 1, L'\0');
        text.resize(GetWindowTextW(input, text.data(), static_cast<int>(text.size())));
        toolText_[n] = std::move(text);
        if (n == static_cast<std::size_t>(ToolField::symbolFilter)) filterSymbols();
        if (n == static_cast<std::size_t>(ToolField::query)) findStatus_.clear();
        refreshToolbar();
    }
    result = 0;
    return true;
}

bool Editor::toolKey(HWND window, UINT key, unsigned modifiers) {
    if (!activeToolInput_) return false;
    const auto field = *activeToolInput_;
    if (window != toolInputs_[static_cast<std::size_t>(field)]) return false;
    if (key == VK_ESCAPE) {
        closeTool(field == ToolField::symbolFilter ? Tool::symbols : Tool::find);
        return true;
    }
    if (key == VK_TAB) {
        if (field == ToolField::symbolFilter || !replaceExpanded_) releaseToolInput(true);
        else focusToolInput(field == ToolField::query ? ToolField::replacement : ToolField::query);
        refreshToolbar();
        return true;
    }
    if (key == VK_RETURN && field != ToolField::symbolFilter) {
        findCommand(field == ToolField::replacement ? ToolPart::replaceOne :
            (modifiers & shift) ? ToolPart::previous : ToolPart::next, true);
        return true;
    }
    return key == VK_RETURN;
}

bool Editor::toolbarPress(POINT point) {
    const auto hit = toolHit(point);
    if (hit.part == ToolPart::none) {
        releaseToolInput(true);
        return false;
    }
    auto& panel = tools_[index(hit.tool)];
    switch (hit.part) {
    case ToolPart::button: panel.open ? closeTool(hit.tool) : openTool(hit.tool); break;
    case ToolPart::pin: panel.pinned = !panel.pinned; break;
    case ToolPart::retract: closeTool(hit.tool); break;
    case ToolPart::query: focusToolInput(ToolField::query); break;
    case ToolPart::replacement: focusToolInput(ToolField::replacement); break;
    case ToolPart::filterField: focusToolInput(ToolField::symbolFilter); break;
    case ToolPart::expandReplace:
        if (replaceExpanded_ && activeToolInput_ == ToolField::replacement) releaseToolInput(true);
        replaceExpanded_ = !replaceExpanded_;
        break;
    case ToolPart::matchCase: matchCase_ = !matchCase_; findStatus_.clear(); break;
    case ToolPart::previous: case ToolPart::all: case ToolPart::next: case ToolPart::replaceOne: case ToolPart::replaceAll:
        findCommand(hit.part);
        break;
    case ToolPart::filter:
        symbolFilterOpen_ = !symbolFilterOpen_;
        filterSymbols();
        if (symbolFilterOpen_) focusToolInput(ToolField::symbolFilter);
        else if (activeToolInput_ == ToolField::symbolFilter) releaseToolInput(true);
        break;
    case ToolPart::grid: {
        const auto item = symbolAt(toolbarLayout(), point, true);
        if (item && symbolPreview_ == item) insertSymbol(*item);
        else symbolPreview_ = item;
        break;
    }
    case ToolPart::gridScroll:
        symbolScrollGrab_ = true;
        SetCapture(workspace_);
        scrollSymbolsToPointer(point);
        break;
    default: break;
    }
    InvalidateRect(workspace_, nullptr, FALSE);
    refreshToolbar();
    return true;
}

void Editor::drawToolGlyph(HDC dc, RECT bounds, ToolPart part, Tool tool, COLORREF ink) const {
    const auto x = static_cast<int>((bounds.left + bounds.right) / 2);
    const auto y = static_cast<int>((bounds.top + bounds.bottom) / 2);
    const auto line = [&](int a, int b, int c, int d) { stroke(dc, ink, x + scale(a), y + scale(b), x + scale(c), y + scale(d)); };
    if (part == ToolPart::filter || (part == ToolPart::button && tool == Tool::find)) {
        const auto pen = CreatePen(PS_SOLID, std::max(1, scale(1)), ink);
        const auto oldPen = SelectObject(dc, pen);
        const auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, x - scale(6), y - scale(6), x + scale(3), y + scale(3));
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        line(1, 1, 6, 6);
    } else if (part == ToolPart::button) {
        label(dc, L"Ω", bounds, ink, DT_CENTER);
    } else if (part == ToolPart::pin) {
        line(-3, -4, 4, -4);
        line(-2, -4, -2, 0);
        line(2, -4, 2, 0);
        line(-4, 0, 5, 0);
        line(0, 0, 0, 5);
    } else if (part == ToolPart::retract) {
        line(-3, -3, 4, 4);
        line(-3, 3, 4, -4);
    } else if (part == ToolPart::expandReplace) {
        const int angle = replaceExpanded_ ? -1 : 1;
        line(-4, -2 * angle, 0, 2 * angle);
        line(0, 2 * angle, 5, -3 * angle);
    }
}

void Editor::drawToolbar(HDC dc) {
    const auto layout = toolbarLayout();
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    const auto colors = palette();
    const auto radius = interfaceFadeRadius();
    const auto draw = [&](RECT rect, double intensity, auto render) {
        if (IsRectEmpty(&rect) || intensity <= 0.0) return;
        const auto width = rect.right - rect.left;
        const auto height = rect.bottom - rect.top;
        if (!toolBuffer_.reserve(dc, width, height)) return;
        const auto buffer = toolBuffer_.dc;
        const auto saved = SaveDC(buffer);
        SetViewportOrgEx(buffer, -rect.left, -rect.top, nullptr);
        IntersectClipRect(buffer, rect.left, rect.top, rect.right, rect.bottom);
        SelectObject(buffer, uiFont_);
        SetBkMode(buffer, TRANSPARENT);
        render(buffer);
        RestoreDC(buffer, saved);
        const auto clip = SaveDC(dc);
        const auto shape = CreateRoundRectRgn(rect.left, rect.top, rect.right + 1, rect.bottom + 1, scale(9), scale(9));
        ExtSelectClipRgn(dc, shape, RGN_AND);
        DeleteObject(shape);
        AlphaBlend(dc, rect.left, rect.top, width, height, buffer, 0, 0, width, height,
            BLENDFUNCTION{AC_SRC_OVER, 0, static_cast<BYTE>(std::lround(255 * intensity)), 0});
        RestoreDC(dc, clip);
    };
    for (const auto tool : settings_.toolbar.order) {
        const auto panel = layout.panels[index(tool)];
        const auto& state = tools_[index(tool)];
        const bool active = activeToolInput_ && ((*activeToolInput_ == ToolField::symbolFilter) == (tool == Tool::symbols));
        const auto elapsed = state.revealStarted ? GetTickCount64() - state.revealStarted : revealHold + revealFade;
        const auto reveal = 1.0 - std::clamp((static_cast<double>(elapsed) - revealHold) / revealFade, 0.0, 1.0);
        draw(panel, state.pinned || active ? 1.0 : std::max(reveal, proximity(panel, pointer, radius)),
            [&](HDC buffer) { drawToolPanel(buffer, layout, tool, pointer); });
    }
    for (const auto tool : settings_.toolbar.order) {
        const auto rect = layout.buttons[index(tool)];
        const auto& state = tools_[index(tool)];
        const bool hot = PtInRect(&rect, pointer);
        draw(rect, state.pinned ? 1.0 : proximity(rect, pointer, radius), [&](HDC buffer) {
            fill(buffer, rect, colors.line);
            roundRect(buffer, inset(rect, scale(1)), scale(8), hot || state.open ? colors.hover : colors.chrome);
            drawToolGlyph(buffer, rect, ToolPart::button, tool, hot || state.open ? colors.accent : colors.muted);
        });
    }
}

void Editor::drawToolPanel(HDC dc, const ToolLayout& layout, Tool tool, POINT pointer) {
    const auto rect = layout.panels[index(tool)];
    const auto colors = palette();
    fill(dc, rect, colors.line);
    roundRect(dc, inset(rect, scale(1)), scale(8), colors.chrome);
    const RECT title{rect.left + scale(9), rect.top, rect.right - scale(43), rect.top + scale(20)};
    label(dc, toolNames[index(tool)], title, colors.ink);
    stroke(dc, colors.line, rect.left + scale(6), title.bottom, rect.right - scale(6), title.bottom);
    const auto button = [&](ToolPart part, std::wstring_view caption = {}, bool enabled = false) {
        const auto box = toolControl(layout, tool, part);
        if (IsRectEmpty(&box)) return;
        const bool hot = PtInRect(&box, pointer);
        if (hot || enabled || !caption.empty())
            roundRect(dc, box, scale(5), hot || enabled ? colors.selection : colors.canvas);
        if (caption.empty()) drawToolGlyph(dc, box, part, tool, hot || enabled ? colors.accent : colors.muted);
        else label(dc, caption, box, hot || enabled ? colors.accent : colors.ink, DT_CENTER);
    };
    button(ToolPart::pin, {}, tools_[index(tool)].pinned);
    button(ToolPart::retract);

    const auto field = [&](ToolField which, std::wstring_view cue) {
        auto box = layout.fields[static_cast<std::size_t>(which)];
        if (IsRectEmpty(&box)) return;
        const bool active = activeToolInput_ == which;
        roundRect(dc, box, scale(5), active ? colors.accent : colors.line);
        roundRect(dc, inset(box, scale(1)), scale(4), colors.canvas);
        const auto& text = toolText_[static_cast<std::size_t>(which)];
        if (!active) label(dc, text.empty() ? cue : text, inset(box, scale(5)), text.empty() ? colors.muted : colors.ink);
    };
    if (tool == Tool::find) {
        field(ToolField::query, L"Find text");
        button(ToolPart::previous, L"Previous");
        button(ToolPart::all, L"Find all");
        button(ToolPart::next, L"Next");
        button(ToolPart::matchCase, L"Aa", matchCase_);
        button(ToolPart::expandReplace);
        label(dc, findStatus_, {rect.left + scale(8), rect.top + scale(69), rect.right - scale(36), rect.top + scale(84)}, colors.muted);
        if (replaceExpanded_) {
            field(ToolField::replacement, L"Replace with");
            button(ToolPart::replaceOne, L"Replace current");
            button(ToolPart::replaceAll, L"Replace all");
        }
        return;
    }
    button(ToolPart::filter, {}, symbolFilterOpen_);
    field(ToolField::symbolFilter, L"Filter by name");
    drawSymbolGrid(dc, layout, pointer);
}
} // namespace slate
