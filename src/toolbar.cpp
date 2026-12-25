#include "editor.hpp"

#include <algorithm>
#include <cmath>
#include <tuple>

namespace slate {
namespace {
constexpr int toolButton = 24;
constexpr int toolGap = 7;
constexpr UINT toolInputBase = 201;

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

int Editor::ToolLayout::unit(int size) const {
    return size ? std::max(1, static_cast<int>(std::lround(size * scale))) : 0;
}

Editor::ToolLayout Editor::toolbarLayout() const {
    ToolLayout result;
    const auto gap = scale(toolGap);
    const auto button = scale(toolButton);
    const auto edge = canvasWidth_ - gap;
    const auto start = canvasTop() + gap;
    const auto bottom = canvasHeight_ - gap;
    if (rolled_ || rollStarted_ || edge < scale(100) || start >= bottom) return result;

    const int guide = !settings_.paged && settings_.wrap &&
        settings_.toolbar.position == ToolbarPosition::followWrapping ? wrapGuideEdge() : 0;
    const bool follows = guide >= scale(85) && guide < edge;
    int left = edge - button;
    if (follows)
        left = guide + gap + button <= edge ? guide + gap : guide - gap - button;
    const auto leftEnd = left - gap * (follows && left > guide ? 2 : 1);
    const auto rightStart = left + button + gap * (follows && left < guide ? 2 : 1);
    const auto leftSpace = std::max(0, leftEnd - gap);
    const auto rightSpace = std::max(0, edge - rightStart);
    const auto height = bottom - start;

    const auto visible = static_cast<int>(std::count(settings_.toolbar.visible.begin(), settings_.toolbar.visible.end(), true));
    result.railStart = start;
    result.railTravel = std::max(0, height - (visible + 1) * button - visible * gap);
    auto iconY = start + MulDiv(result.railTravel, settings_.toolbar.offset, 1000);
    if (visible) result.handle = {left, iconY, left + button, iconY + button};
    iconY += button + gap;
    for (const auto tool : settings_.toolbar.order) {
        if (!settings_.toolbar.visible[index(tool)]) continue;
        result.buttons[index(tool)] = {left, iconY, left + button, iconY + button};
        iconY += button + gap;
    }

    const bool findOpen = tools_[index(Tool::find)].open;
    const bool symbolsOpen = tools_[index(Tool::symbols)].open;
    const auto header = settings_.toolbar.headers ? 30 : 0;
    const auto findHeight = (replaceExpanded_ ? 184 : 113) + header;
    const auto minHeight = std::max(findOpen ? findHeight : 0, symbolsOpen ? 157 + header : 0);
    // Keep controls usable at distant workspace zooms and fit them in a short window.
    const auto minimumScale = dpi_ / 96.0 * 0.65;
    const auto heightScale = static_cast<double>(height) / std::max(1, minHeight);
    result.scale = std::min(std::max(pageScale_, minimumScale), heightScale);
    const auto u = [&](int size) { return result.unit(size); };
    const auto desiredWidth = u(310);
    const bool preferRight = rightSpace >= desiredWidth || rightSpace > leftSpace;
    const bool sideBySide = findOpen && symbolsOpen && height < u(findHeight + 177 + header) + gap;
    const bool split = sideBySide && std::min(leftSpace, rightSpace) >= u(146) &&
        std::max(leftSpace, rightSpace) < 2 * u(184) + gap;
    const auto preferredSpace = preferRight ? rightSpace : leftSpace;
    const auto sharedWidth = std::min(desiredWidth, sideBySide && !split ? (preferredSpace - gap) / 2 : preferredSpace);
    const auto findPixels = u(findHeight);
    const auto symbolPixels = std::min(u(342 + header),
        height - (findOpen && !sideBySide ? findPixels + gap : 0));

    auto remaining = (findOpen ? findPixels : 0) + (symbolsOpen ? symbolPixels : 0) +
        (findOpen && symbolsOpen && !sideBySide ? gap : 0);
    auto y = start;
    int shown = 0;
    for (const auto tool : settings_.toolbar.order) {
        if (!tools_[index(tool)].open) continue;
        const bool right = split && shown ? !preferRight : preferRight;
        const auto width = split ? std::min(desiredWidth, right ? rightSpace : leftSpace) : sharedWidth;
        const auto distance = sideBySide && !split ? shown * (width + gap) : 0;
        const auto x = right ? rightStart + distance : leftEnd - width - distance;
        const auto panelHeight = tool == Tool::find ? findPixels : symbolPixels;
        const auto anchor = result.buttons[index(tool)];
        if (sideBySide)
            y = std::clamp(anchor.top ? static_cast<int>(anchor.top) : result.railStart, start, std::max(start, bottom - panelHeight));
        else
            y = std::max(y, std::min(static_cast<int>(anchor.top), bottom - remaining));
        if (width > 0 && panelHeight > 0)
            result.panels[index(tool)] = {x, y, x + width, std::min(bottom, y + panelHeight)};
        ++shown;
        remaining -= panelHeight + gap;
        if (!sideBySide) y += panelHeight + gap;
    }

    const auto place = [&](Tool tool, ToolPart part, RECT rect) {
        if (!IsRectEmpty(&rect)) result.controls[index(tool)][static_cast<std::size_t>(part)] = rect;
    };
    const auto row = [&](Tool tool, RECT rect, std::initializer_list<ToolPart> parts) {
        int n = 0;
        const auto count = static_cast<int>(parts.size());
        const auto width = rect.right - rect.left - (count - 1) * u(7);
        for (const auto part : parts) {
            const LONG x = rect.left + n * u(7);
            place(tool, part, {x + MulDiv(width, n, count), rect.top, x + MulDiv(width, n + 1, count), rect.bottom});
            ++n;
        }
    };
    for (const auto tool : settings_.toolbar.order) {
        const auto panel = result.panels[index(tool)];
        if (IsRectEmpty(&panel)) continue;
        const auto l = panel.left + u(12), r = panel.right - u(12);
        const auto top = panel.top + u(12 + header);
        const auto footer = tool == Tool::find ? top + u(70) : panel.bottom - u(26);
        const auto action = settings_.toolbar.headers ? panel.top + u(6) : footer;
        place(tool, ToolPart::pin, {r - u(42), action, r - u(23), action + u(19)});
        place(tool, ToolPart::retract, {r - u(18), action, r, action + u(19)});
        if (tool == Tool::find) {
            auto& query = result.fields[static_cast<std::size_t>(ToolField::query)];
            query = {l, top, r, top + u(26)};
            place(tool, ToolPart::query, query);
            const auto caseLeft = r - u(30);
            row(tool, {l, top + u(36), caseLeft - u(7), top + u(61)},
                {ToolPart::previous, ToolPart::all, ToolPart::next});
            place(tool, ToolPart::matchCase, {caseLeft, top + u(36), r, top + u(61)});
            const auto arrowRight = settings_.toolbar.headers ? r : r - u(48);
            place(tool, ToolPart::expandReplace, {arrowRight - u(24), footer, arrowRight, footer + u(19)});
            result.findStatus = {l, footer, arrowRight - u(30), footer + u(19)};
            if (replaceExpanded_) {
                auto& field = result.fields[static_cast<std::size_t>(ToolField::replacement)];
                field = {l, top + u(100), r, top + u(126)};
                place(tool, ToolPart::replacement, field);
                row(tool, {l, top + u(136), r, top + u(161)}, {ToolPart::replaceOne, ToolPart::replaceAll});
            }
        } else {
            const auto keyWidth = std::min<LONG>(u(56), std::max<LONG>(u(27), (r - l) / 3));
            place(tool, ToolPart::symbolPreview, {l, top, l + keyWidth, top + u(55)});
            const auto text = l + keyWidth + u(10);
            result.symbolName = {text, top, r, top + u(22)};
            auto& filter = result.fields[static_cast<std::size_t>(ToolField::symbolFilter)];
            filter = {text, top + u(30), r - u(22), top + u(55)};
            place(tool, ToolPart::filterField, filter);
            place(tool, ToolPart::clearFilter, {r - u(22), top + u(30), r, top + u(55)});
            const auto gridBottom = settings_.toolbar.headers ? panel.bottom - u(10) : footer - u(5);
            place(tool, ToolPart::grid, {l, top + u(67), r - u(10), gridBottom});
            place(tool, ToolPart::gridScroll, {r - u(6), top + u(67), r, gridBottom});
        }
    }
    return result;
}

RECT Editor::toolControl(const ToolLayout& layout, Tool tool, ToolPart part) const {
    return layout.controls[index(tool)][static_cast<std::size_t>(part)];
}

Editor::ToolHit Editor::toolHit(POINT point) const {
    const auto layout = toolbarLayout();
    if (PtInRect(&layout.handle, point)) return {Tool::find, ToolPart::handle};
    for (const auto tool : settings_.toolbar.order) {
        if (PtInRect(&layout.buttons[index(tool)], point)) return {tool, ToolPart::button};
    }
    for (const auto tool : settings_.toolbar.order) {
        if (!PtInRect(&layout.panels[index(tool)], point)) continue;
        for (auto part = static_cast<std::size_t>(ToolPart::pin); part < static_cast<std::size_t>(ToolPart::count); ++part) {
            const auto box = layout.controls[index(tool)][part];
            if (PtInRect(&box, point)) return {tool, static_cast<ToolPart>(part)};
        }
        return {tool, ToolPart::panel};
    }
    return {};
}

void Editor::openTool(Tool tool, bool replace) {
    if (rolled_ || rollStarted_) return;
    captureSelection();
    tools_[index(tool)].open = true;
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
    if (tool == Tool::find) symbolInsertionTarget_ = nullptr;
    repaintGutter();
    refreshToolbar();
}

void Editor::refreshToolbar() {
    if (!workspace_) return;
    const auto layout = toolbarLayout();
    updateToolFonts(layout);
    if (activeToolInput_) {
        const auto n = static_cast<std::size_t>(*activeToolInput_);
        const auto rect = inset(layout.fields[n], layout.unit(2));
        if (IsRectEmpty(&rect)) releaseToolInput(true);
        else {
            const auto input = toolInputs_[n];
            RECT existing{};
            GetWindowRect(input, &existing);
            MapWindowPoints(nullptr, workspace_, reinterpret_cast<POINT*>(&existing), 2);
            if (!EqualRect(&rect, &existing))
                SetWindowPos(input, HWND_TOP, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                    SWP_NOACTIVATE | SWP_NOCOPYBITS);
            if (SendMessageW(input, WM_GETFONT, 0, 0) != reinterpret_cast<LRESULT>(toolFont_))
                SendMessageW(input, WM_SETFONT, reinterpret_cast<WPARAM>(toolFont_), TRUE);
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
        tip(24, toolControl(layout, Tool::symbols, ToolPart::clearFilter), L"Clear symbol filter");
        tip(25, toolControl(layout, Tool::symbols, ToolPart::symbolPreview), L"Insert selected symbol");
        tip(41, layout.handle, L"Drag to move toolbar");
    }
    if (!IsRectEmpty(&layout.handle)) InvalidateRect(workspace_, &layout.handle, FALSE);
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
    if (toolbarPointer_ && toolbarPointer_->x == pointer.x && toolbarPointer_->y == pointer.y) return;
    const auto layout = toolbarLayout();
    const auto radius = interfaceFadeRadius();
    const auto affected = [&](RECT rect) {
        return !IsRectEmpty(&rect) && (proximity(rect, pointer, radius) > 0.0 ||
            (toolbarPointer_ && proximity(rect, *toolbarPointer_, radius) > 0.0));
    };
    if (affected(layout.handle)) InvalidateRect(workspace_, &layout.handle, FALSE);
    for (const auto tool : settings_.toolbar.order) {
        const auto& rect = layout.panels[index(tool)];
        const auto& button = layout.buttons[index(tool)];
        if (affected(rect)) InvalidateRect(workspace_, &rect, FALSE);
        if (!IsRectEmpty(&button) && (affected(button) || affected(rect))) InvalidateRect(workspace_, &button, FALSE);
    }
    toolbarPointer_ = pointer;
}

void Editor::focusToolInput(ToolField field) {
    const auto n = static_cast<std::size_t>(field);
    const auto layout = toolbarLayout();
    const auto box = inset(layout.fields[n], layout.unit(2));
    updateToolFonts(layout);
    if (IsRectEmpty(&box)) return;
    const auto previousTarget = symbolInsertionTarget_;
    if (activeToolInput_ && *activeToolInput_ != field) releaseToolInput(false);
    auto& input = toolInputs_[n];
    if (!input) {
        input = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP,
            0, 0, 0, 0, workspace_, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(toolInputBase + n)), instance_, nullptr);
        if (!input) return;
        static constexpr const wchar_t* cues[]{L"Find text", L"Replace with", L"Filter by name"};
        SendMessageW(input, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cues[n]));
        SendMessageW(input, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(layout.unit(3), layout.unit(3)));
        SendMessageW(input, EM_SETLIMITTEXT, 32767, 0);
    }
    activeToolInput_ = field;
    if (field != ToolField::symbolFilter) symbolInsertionTarget_ = input;
    SendMessageW(input, WM_SETFONT, reinterpret_cast<WPARAM>(toolFont_), FALSE);
    SetWindowPos(input, HWND_TOP, box.left, box.top, box.right - box.left, box.bottom - box.top, SWP_SHOWWINDOW);
    SetFocus(input);
    if (field == ToolField::symbolFilter) symbolInsertionTarget_ = previousTarget;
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
    if ((modifiers & control) && !(modifiers & alt) && (key == VK_OEM_4 || key == VK_OEM_6 || key == '0')) {
        if (key == '0') changeZoom(100);
        else stepZoom(key == VK_OEM_4 ? -1 : 1);
        return true;
    }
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
    case ToolPart::handle: {
        const auto layout = toolbarLayout();
        toolbarGrab_ = point.y - layout.handle.top;
        SetCapture(workspace_);
        break;
    }
    case ToolPart::clearFilter: {
        focusToolInput(ToolField::symbolFilter);
        const auto input = toolInputs_[static_cast<std::size_t>(ToolField::symbolFilter)];
        if (input) SetWindowTextW(input, L"");
        break;
    }
    case ToolPart::symbolPreview:
    case ToolPart::grid: {
        const bool preview = hit.part == ToolPart::symbolPreview;
        const auto item = preview ? symbolPreview_ : symbolAt(toolbarLayout(), point);
        if (item) {
            symbolPreview_ = item;
            symbolPress_ = SymbolPress{*item, point, preview};
            SetCapture(workspace_);
        }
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

void Editor::updateToolFonts(const ToolLayout& layout) {
    const auto set = [](HFONT& font, int& oldSize, int size, auto create) {
        if (font && oldSize == size) return;
        const auto next = create(size);
        if (!next) return;
        if (font) DeleteObject(font);
        font = next;
        oldSize = size;
    };
    set(toolFont_, toolFontSize_, layout.unit(13), [](int size) {
        return CreateFontW(-size, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    });
    const auto make = [&](int size) { return editorFont(size); };
    set(symbolGridFont_, symbolGridSize_, layout.unit(17), make);
    set(symbolPreviewFont_, symbolPreviewSize_, layout.unit(34), make);
}

bool Editor::toolbarMove(POINT point) {
    if (toolbarGrab_) {
        const auto layout = toolbarLayout();
        if (layout.railTravel)
            settings_.toolbar.offset = std::clamp(MulDiv(point.y - *toolbarGrab_ - layout.railStart, 1000, layout.railTravel), 0, 1000);
        repaintGutter();
        refreshToolbar();
        return true;
    }
    if (symbolPress_) {
        if (std::abs(point.x - symbolPress_->origin.x) >= GetSystemMetricsForDpi(SM_CXDRAG, dpi_) ||
            std::abs(point.y - symbolPress_->origin.y) >= GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) {
            const auto item = symbolPress_->item;
            symbolPress_.reset();
            if (GetCapture() == workspace_) ReleaseCapture();
            dragSymbol(item);
        }
        return true;
    }
    return false;
}

bool Editor::toolbarRelease(POINT point) {
    if (toolbarGrab_) {
        toolbarMove(point);
        toolbarGrab_.reset();
        if (GetCapture() == workspace_) ReleaseCapture();
        saveSettings();
        return true;
    }
    if (!symbolPress_) return false;
    const auto press = *symbolPress_;
    symbolPress_.reset();
    if (GetCapture() == workspace_) ReleaseCapture();
    const auto hit = toolHit(point);
    if (press.preview && hit.part == ToolPart::symbolPreview) insertSymbol(press.item);
    return true;
}

bool Editor::toolbarDoubleClick(POINT point) {
    const auto hit = toolHit(point);
    if (hit.part == ToolPart::grid) {
        if (const auto item = symbolAt(toolbarLayout(), point)) insertSymbol(*item);
    } else if (hit.part == ToolPart::symbolPreview) {
        // The second down event of a double-click is also a preview click.
        toolbarPress(point);
    }
    return hit.part != ToolPart::none;
}

std::optional<Editor::ToolField> Editor::toolFieldAt(POINT point) const {
    const auto layout = toolbarLayout();
    for (std::size_t n = 0; n < layout.fields.size(); ++n)
        if (PtInRect(&layout.fields[n], point)) return static_cast<ToolField>(n);
    return {};
}

double Editor::panelFade(Tool tool, RECT bounds, POINT pointer) const {
    const auto active = activeToolInput_ && ((*activeToolInput_ == ToolField::symbolFilter) == (tool == Tool::symbols));
    return tools_[index(tool)].pinned || active ? 1.0 : proximity(bounds, pointer, interfaceFadeRadius());
}

void Editor::drawToolGlyph(HDC dc, RECT bounds, ToolPart part, Tool tool, COLORREF ink) const {
    const auto x = (bounds.left + bounds.right) / 2;
    const auto y = (bounds.top + bounds.bottom) / 2;
    const auto size = std::max(1.0, std::min(bounds.right - bounds.left, bounds.bottom - bounds.top) / 22.0);
    const auto d = [&](int unit) { return static_cast<LONG>(std::lround(unit * size)); };
    if (part == ToolPart::handle) {
        for (int row = -1; row <= 1; ++row)
            for (int col : {-1, 1})
                fill(dc, {x + d(col * 3 - 1), y + d(row * 4 - 1),
                    x + d(col * 3 + 1), y + d(row * 4 + 1)}, ink);
        return;
    }
    const auto pen = CreatePen(PS_SOLID, std::max(1L, d(part == ToolPart::button ? 2 : 1)), ink);
    const auto oldPen = SelectObject(dc, pen);
    const auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
    const auto line = [&](int a, int b, int c, int e) {
        MoveToEx(dc, x + d(a), y + d(b), nullptr);
        LineTo(dc, x + d(c), y + d(e));
    };
    if (part == ToolPart::button && tool == Tool::find) {
        Ellipse(dc, x + d(-6), y + d(-6), x + d(4), y + d(4));
        line(2, 2, 7, 7);
    } else if (part == ToolPart::button) {
        constexpr POINT omega[]{{-7, 5}, {-3, 5}, {-3, 3}, {-6, 0}, {-6, -2}, {-4, -5}, {-1, -6},
            {1, -6}, {4, -5}, {6, -2}, {6, 0}, {3, 3}, {3, 5}, {7, 5}};
        POINT shape[std::size(omega)]{};
        for (std::size_t n = 0; n < std::size(omega); ++n)
            shape[n] = {x + d(omega[n].x), y + d(omega[n].y)};
        Polyline(dc, shape, static_cast<int>(std::size(shape)));
    } else if (part == ToolPart::pin) {
        line(-3, -4, 4, -4);
        line(-2, -4, -2, 0);
        line(2, -4, 2, 0);
        line(-4, 0, 5, 0);
        line(0, 0, 0, 5);
    } else if (part == ToolPart::retract || part == ToolPart::clearFilter) {
        line(-3, -3, 4, 4);
        line(-3, 3, 4, -4);
    } else if (part == ToolPart::expandReplace) {
        const int angle = replaceExpanded_ ? -1 : 1;
        line(-4, -2 * angle, 0, 2 * angle);
        line(0, 2 * angle, 5, -3 * angle);
    }
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(pen);
}

void Editor::drawToolbar(HDC dc) {
    const auto layout = toolbarLayout();
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    const auto colors = palette();
    const auto radius = interfaceFadeRadius();
    const auto draw = [&](RECT rect, double intensity, auto render) {
        const auto opacity = static_cast<BYTE>(std::lround(255 * intensity));
        if (IsRectEmpty(&rect) || !opacity) return;
        if (opacity == 255) {
            const auto saved = SaveDC(dc);
            IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
            SelectObject(dc, toolFont_);
            SetBkMode(dc, TRANSPARENT);
            render(dc);
            RestoreDC(dc, saved);
            return;
        }
        const auto width = rect.right - rect.left, height = rect.bottom - rect.top;
        if (!toolBuffer_.reserve(dc, width, height)) return;
        const auto buffer = toolBuffer_.dc;
        BitBlt(buffer, 0, 0, width, height, dc, rect.left, rect.top, SRCCOPY);
        const auto saved = SaveDC(buffer);
        SetViewportOrgEx(buffer, -rect.left, -rect.top, nullptr);
        IntersectClipRect(buffer, rect.left, rect.top, rect.right, rect.bottom);
        SelectObject(buffer, toolFont_);
        SetBkMode(buffer, TRANSPARENT);
        render(buffer);
        RestoreDC(buffer, saved);
        AlphaBlend(dc, rect.left, rect.top, width, height, buffer, 0, 0, width, height,
            BLENDFUNCTION{AC_SRC_OVER, 0, opacity, 0});
    };
    for (const auto tool : settings_.toolbar.order) {
        const auto panel = layout.panels[index(tool)];
        if (IsRectEmpty(&panel)) continue;
        const auto fade = panelFade(tool, panel, pointer);
        draw(panel, fade * settings_.chromeOpacityPercent / 100.0,
            [&](HDC surface) { fill(surface, panel, colors.chrome); });
        draw(panel, fade, [&](HDC surface) { drawToolPanel(surface, layout, tool, pointer); });
    }
    const auto handle = layout.handle;
    draw(handle, toolbarGrab_ ? 1.0 : proximity(handle, pointer, radius), [&](HDC surface) {
        drawToolGlyph(surface, handle, ToolPart::handle, Tool::find,
            toolbarGrab_ || PtInRect(&handle, pointer) ? colors.accent : colors.muted);
    });
    for (const auto tool : settings_.toolbar.order) {
        const auto rect = layout.buttons[index(tool)];
        const auto panel = layout.panels[index(tool)];
        const auto open = tools_[index(tool)].open && !IsRectEmpty(&panel);
        const bool hot = PtInRect(&rect, pointer);
        draw(rect, open ? panelFade(tool, panel, pointer) : proximity(rect, pointer, radius), [&](HDC surface) {
            drawToolGlyph(surface, rect, ToolPart::button, tool, hot || open ? colors.accent : colors.muted);
        });
    }
}

void Editor::drawToolPanel(HDC dc, const ToolLayout& layout, Tool tool, POINT pointer) {
    const auto rect = layout.panels[index(tool)];
    const auto colors = palette();
    const auto u = [&](int size) { return layout.unit(size); };
    if (settings_.toolbar.outlined) {
        const auto brush = CreateSolidBrush(colors.line);
        FrameRect(dc, &rect, brush);
        DeleteObject(brush);
    }
    if (settings_.toolbar.headers) {
        label(dc, toolNames[index(tool)], {rect.left + u(12), rect.top + u(3), rect.right - u(58), rect.top + u(28)}, colors.ink);
        stroke(dc, colors.line, rect.left + u(12), rect.top + u(30), rect.right - u(12), rect.top + u(30));
    }
    const auto button = [&](ToolPart part, std::wstring_view caption = {}, bool enabled = false) {
        const auto box = toolControl(layout, tool, part);
        if (IsRectEmpty(&box)) return;
        const bool hot = PtInRect(&box, pointer);
        if (hot || enabled || !caption.empty())
            fill(dc, box, hot || enabled ? colors.selection : colors.canvas);
        if (caption.empty()) drawToolGlyph(dc, box, part, tool, hot || enabled ? colors.accent : colors.muted);
        else label(dc, caption, box, hot || enabled ? colors.accent : colors.ink, DT_CENTER);
    };
    button(ToolPart::pin, {}, tools_[index(tool)].pinned);
    button(ToolPart::retract);

    const auto field = [&](ToolField which, std::wstring_view cue) {
        const auto box = layout.fields[static_cast<std::size_t>(which)];
        if (IsRectEmpty(&box)) return;
        const bool active = activeToolInput_ == which;
        fill(dc, box, colors.canvas);
        if (active) stroke(dc, colors.accent, box.left, box.bottom - 1, box.right, box.bottom - 1);
        const auto& text = toolText_[static_cast<std::size_t>(which)];
        if (!active) label(dc, text.empty() ? cue : text, inset(box, u(4)), text.empty() ? colors.muted : colors.ink);
    };
    if (tool == Tool::find) {
        field(ToolField::query, L"Find text");
        button(ToolPart::previous, L"Previous");
        button(ToolPart::all, L"Find all");
        button(ToolPart::next, L"Next");
        button(ToolPart::matchCase, L"Aa", matchCase_);
        button(ToolPart::expandReplace);
        label(dc, findStatus_, layout.findStatus, colors.muted);
        if (replaceExpanded_) {
            field(ToolField::replacement, L"Replace with");
            button(ToolPart::replaceOne, L"Replace current");
            button(ToolPart::replaceAll, L"Replace all");
        }
    } else {
        const auto clear = toolControl(layout, tool, ToolPart::clearFilter);
        if (!IsRectEmpty(&clear)) fill(dc, clear, colors.canvas);
        field(ToolField::symbolFilter, L"Filter by name");
        button(ToolPart::clearFilter);
        drawSymbolGrid(dc, layout, pointer);
    }
}
} // namespace slate
