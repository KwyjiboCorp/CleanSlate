#include "editor.hpp"
#include "resource.h"

#include <dwrite_1.h>

#include <algorithm>
#include <cwchar>
#include <iterator>

namespace slate {
namespace {
constexpr int cellHeight = 24;

std::wstring codeLabel(char32_t code) {
    wchar_t result[12]{};
    swprintf(result, std::size(result), L"U+%04X", static_cast<unsigned>(code));
    return result;
}

std::wstring glyphText(char32_t code) {
    if (code <= 0xffff) return std::wstring(1, static_cast<wchar_t>(code));
    code -= 0x10000;
    return {static_cast<wchar_t>(0xd800 + (code >> 10)), static_cast<wchar_t>(0xdc00 + (code & 0x3ff))};
}

std::vector<DWRITE_UNICODE_RANGE> fontRanges(HDC dc) {
    std::vector<DWRITE_UNICODE_RANGE> ranges;
    IDWriteFactory* factory{};
    if (SUCCEEDED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                     reinterpret_cast<IUnknown**>(&factory)))) {
        IDWriteGdiInterop* gdi{};
        if (SUCCEEDED(factory->GetGdiInterop(&gdi))) {
            IDWriteFontFace* font{};
            if (SUCCEEDED(gdi->CreateFontFaceFromHdc(dc, &font))) {
                IDWriteFontFace1* face{};
                if (SUCCEEDED(font->QueryInterface(__uuidof(IDWriteFontFace1), reinterpret_cast<void**>(&face)))) {
                    UINT32 needed{};
                    face->GetUnicodeRanges(0, nullptr, &needed);
                    if (needed) {
                        ranges.resize(needed);
                        if (FAILED(face->GetUnicodeRanges(needed, ranges.data(), &needed))) ranges.clear();
                    }
                    face->Release();
                }
                font->Release();
            }
            gdi->Release();
        }
        factory->Release();
    }
    if (!ranges.empty()) return ranges;
    const auto bytes = GetFontUnicodeRanges(dc, nullptr);
    if (!bytes) return {};
    std::vector<DWORD> data((bytes + sizeof(DWORD) - 1) / sizeof(DWORD));
    const auto set = reinterpret_cast<GLYPHSET*>(data.data());
    if (GetFontUnicodeRanges(dc, set)) {
        for (DWORD i = 0; i < set->cRanges; ++i) {
            const auto part = set->ranges[i];
            if (part.cGlyphs) ranges.push_back({part.wcLow, static_cast<UINT32>(part.wcLow + part.cGlyphs - 1)});
        }
    }
    return ranges;
}

std::vector<char32_t> fontCharacters(HDC dc) {
    std::vector<char32_t> chars;
    for (const auto range : fontRanges(dc)) {
        const auto last = std::min<UINT32>(range.last, 0x10ffff);
        for (auto code = range.first; code <= last; ++code)
            if (code >= 0x20 && !(code >= 0x7f && code <= 0x9f) && !(code >= 0xd800 && code <= 0xdfff))
                chars.push_back(code);
    }
    std::sort(chars.begin(), chars.end());
    chars.erase(std::unique(chars.begin(), chars.end()), chars.end());
    return chars;
}

std::wstring symbolShortcut(char32_t code, const Settings& settings) {
    switch (code) {
    case U'—': return chordName(settings.keys[index(Action::emDash)]);
    case U'–': return chordName(settings.keys[index(Action::enDash)]);
    case U'\u00a0': return chordName(settings.keys[index(Action::nbsp)]);
    default: return {};
    }
}
} // namespace

void Editor::loadSymbols() {
    if (symbolsLoaded_) return;
    symbolsLoaded_ = true;
    const auto dc = GetDC(workspace_);
    const auto old = SelectObject(dc, measureFont_);
    const auto chars = fontCharacters(dc);
    SelectObject(dc, old);
    ReleaseDC(workspace_, dc);
    for (const auto code : chars) symbols_.push_back({code, codeLabel(code)});

    const auto file = FindResourceW(instance_, MAKEINTRESOURCEW(IDR_UNICODE_NAMES), RT_RCDATA);
    const auto bytes = file ? SizeofResource(instance_, file) : 0;
    const auto data = file ? static_cast<const unsigned char*>(LockResource(LoadResource(instance_, file))) : nullptr;
    if (data && bytes) {
        const auto last = data + bytes;
        auto at = data;
        auto name = std::wstring{};
        char32_t first = 0;
        auto symbol = symbols_.begin();
        const auto number = [&]() {
            unsigned result = 0;
            for (unsigned shift = 0; at != last && shift <= 21; shift += 7) {
                const auto part = *at++;
                result |= (part & 127u) << shift;
                if (part < 128) break;
            }
            return result;
        };
        while (at < last && symbol != symbols_.end()) {
            first += number();
            const auto end = first + number();
            if (last - at < 2) break;
            const auto prefix = *at++, suffix = *at++;
            if (prefix > name.size() || last - at < suffix) break;
            name.resize(prefix);
            name.append(at, at + suffix);
            at += suffix;
            while (symbol != symbols_.end() && symbol->code < first) ++symbol;
            while (symbol != symbols_.end() && symbol->code <= end) {
                symbol->name = name;
                if (!name.empty() && name.back() == L'*') {
                    symbol->name.pop_back();
                    symbol->name += codeLabel(symbol->code).substr(2);
                }
                ++symbol;
            }
        }
    }
    constexpr std::u32string_view writing = U"‘’“”«»‐‑–—…•·§¶©®™°×− ";
    for (const auto code : writing) {
        const auto item = std::lower_bound(symbols_.begin(), symbols_.end(), code,
            [](const Symbol& symbol, char32_t value) { return symbol.code < value; });
        if (item != symbols_.end() && item->code == code)
            favoriteSymbols_.push_back(static_cast<std::size_t>(item - symbols_.begin()));
    }
    filterSymbols();
}

namespace {
struct SymbolTag { std::wstring_view name; char32_t from{}, through{}; };
constexpr std::array symbolTagList{
    SymbolTag{L"arabic", 0x0600, 0x06ff}, SymbolTag{L"armenian", 0x0530, 0x058f},
    SymbolTag{L"arrows", 0x2190, 0x21ff}, SymbolTag{L"box drawings", 0x2500, 0x257f},
    SymbolTag{L"capital"}, SymbolTag{L"cyrillic", 0x0400, 0x052f}, SymbolTag{L"digit"},
    SymbolTag{L"dingbats", 0x2700, 0x27bf}, SymbolTag{L"fraction"}, SymbolTag{L"geometric shapes", 0x25a0, 0x25ff},
    SymbolTag{L"greek", 0x0370, 0x03ff}, SymbolTag{L"hebrew", 0x0590, 0x05ff},
    SymbolTag{L"latin"}, SymbolTag{L"letter"}, SymbolTag{L"ligature"},
    SymbolTag{L"mathematical operators", 0x2200, 0x22ff}, SymbolTag{L"punctuation", 0x2000, 0x206f},
    SymbolTag{L"small"}
};

bool matchesName(std::wstring_view name, std::wstring_view filter, DWORD mode = FIND_FROMSTART) {
    return filter.empty() || FindStringOrdinal(mode, name.data(), static_cast<int>(name.size()),
        filter.data(), static_cast<int>(filter.size()), TRUE) >= 0;
}
} // namespace

void Editor::filterSymbols() {
    const auto& filter = toolText_[static_cast<std::size_t>(ToolField::symbolFilter)];
    const auto tag = std::find_if(symbolTagList.begin(), symbolTagList.end(), [&](const SymbolTag& tag) {
        return tag.name.size() == filter.size() && matchesName(tag.name, filter);
    });
    const auto matches = [&](std::size_t n) {
        const auto& symbol = symbols_[n];
        return matchesName(symbol.name, filter) ||
            (tag != symbolTagList.end() && tag->from && symbol.code >= tag->from && symbol.code <= tag->through);
    };
    favoriteMatches_.clear();
    std::copy_if(favoriteSymbols_.begin(), favoriteSymbols_.end(), std::back_inserter(favoriteMatches_), matches);
    symbolMatches_.clear();
    for (std::size_t n = 0; n < symbols_.size(); ++n)
        if (std::find(favoriteSymbols_.begin(), favoriteSymbols_.end(), n) == favoriteSymbols_.end() && matches(n))
            symbolMatches_.push_back(n);
    symbolTop_ = symbolWheel_ = 0;
    if (symbolPreview_ && matches(*symbolPreview_)) return;
    if (!favoriteMatches_.empty()) symbolPreview_ = favoriteMatches_.front();
    else if (!symbolMatches_.empty()) symbolPreview_ = symbolMatches_.front();
    else symbolPreview_.reset();
}

int Editor::symbolColumns(const ToolLayout& layout) const {
    const auto grid = toolControl(layout, Tool::symbols, ToolPart::grid);
    return std::clamp(static_cast<int>((grid.right - grid.left) / layout.unit(29)), 2, 10);
}

int Editor::symbolRowCount(int columns) const {
    const auto rows = [columns](const auto& items) {
        return items.empty() ? 0 : 1 + static_cast<int>((items.size() + columns - 1) / columns);
    };
    return rows(favoriteMatches_) + rows(symbolMatches_);
}

std::optional<std::size_t> Editor::symbolGridItem(int row, int column, int columns) const {
    const auto favorites = favoriteMatches_.empty() ? 0 : 1 + static_cast<int>((favoriteMatches_.size() + columns - 1) / columns);
    const auto& items = row < favorites ? favoriteMatches_ : symbolMatches_;
    if (row >= favorites) row -= favorites;
    if (row < 1) return {};
    const auto offset = static_cast<std::size_t>((row - 1) * columns + column);
    return offset < items.size() ? std::optional{items[offset]} : std::nullopt;
}

int Editor::symbolScrollLimit(const ToolLayout& layout) const {
    const auto grid = toolControl(layout, Tool::symbols, ToolPart::grid);
    if (IsRectEmpty(&grid)) return 0;
    const auto shown = std::max(1L, (grid.bottom - grid.top) / layout.unit(cellHeight));
    return std::max(0, symbolRowCount(symbolColumns(layout)) - static_cast<int>(shown));
}

std::optional<std::size_t> Editor::symbolAt(const ToolLayout& layout, POINT point) const {
    const auto grid = toolControl(layout, Tool::symbols, ToolPart::grid);
    if (!PtInRect(&grid, point)) return {};
    const auto columns = symbolColumns(layout);
    const auto column = std::clamp(static_cast<int>((point.x - grid.left) * columns / (grid.right - grid.left)), 0, columns - 1);
    const auto row = symbolTop_ + (point.y - grid.top) / layout.unit(cellHeight);
    return symbolGridItem(row, column, columns);
}

void Editor::scrollSymbolsToPointer(POINT point) {
    const auto layout = toolbarLayout();
    const auto rail = toolControl(layout, Tool::symbols, ToolPart::gridScroll);
    const auto height = rail.bottom - rail.top;
    const auto limit = symbolScrollLimit(layout);
    if (height <= 0 || !limit) return;
    symbolTop_ = std::clamp(MulDiv(point.y - rail.top, limit, height), 0, limit);
    refreshToolbar();
}

bool Editor::toolbarWheel(WPARAM wParam, LPARAM lParam) {
    if (GET_KEYSTATE_WPARAM(wParam) & MK_CONTROL) return false;
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    ScreenToClient(workspace_, &point);
    const auto layout = toolbarLayout();
    const auto delta = GET_WHEEL_DELTA_WPARAM(wParam);
    const auto tags = symbolTagBounds(layout);
    if (PtInRect(&tags, point)) {
        const auto rows = (tags.bottom - tags.top) / layout.unit(23);
        const auto limit = std::max(0, static_cast<int>(symbolTags_->matches.size()) - static_cast<int>(rows));
        symbolTags_->first = std::clamp(symbolTags_->first + (delta < 0 ? 1 : -1), 0, limit);
        repaintGutter();
        return true;
    }
    const auto grid = panelClip(layout, toolControl(layout, Tool::symbols, ToolPart::grid));
    const auto panel = panelClip(layout, layout.panels[index(Tool::symbols)]);
    const auto symbolLimit = symbolScrollLimit(layout);
    const bool overSymbols = PtInRect(layout.columnScroll.limit ? &grid : &panel, point);
    if (overSymbols && !(GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) &&
        (!layout.columnScroll.limit || (delta > 0 ? symbolTop_ > 0 : symbolTop_ < symbolLimit))) {
        symbolWheel_ += delta;
        const auto steps = symbolWheel_ / WHEEL_DELTA;
        symbolWheel_ %= WHEEL_DELTA;
        if (steps) {
            symbolTop_ = std::clamp(symbolTop_ - 3 * steps, 0, symbolLimit);
            refreshToolbar();
        }
        return true;
    }
    auto viewport = layout.panelViewport;
    if (!IsRectEmpty(&viewport)) viewport.right = layout.columnScroll.track.right + scale(3);
    if (!PtInRect(&viewport, point)) return false;
    setPanelScroll(layout.columnScroll.offset - MulDiv(delta, layout.unit(48), WHEEL_DELTA));
    return true;
}

void Editor::drawSymbolGrid(HDC dc, const ToolLayout& layout, POINT pointer) {
    const auto u = [&](int size) { return layout.unit(size); };
    const auto grid = toolControl(layout, Tool::symbols, ToolPart::grid);
    const auto key = toolControl(layout, Tool::symbols, ToolPart::symbolPreview);
    const auto colors = palette();
    const auto hovered = symbolAt(layout, pointer);
    const auto glyph = [&](std::size_t item, RECT box, HFONT font, COLORREF ink) {
        const auto previous = SelectObject(dc, font);
        const auto code = symbols_[item].code;
        const auto text = code == U' ' || code == U' ' ? L"␣" : glyphText(code);
        SetTextColor(dc, ink);
        DrawTextW(dc, text.data(), static_cast<int>(text.size()), &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, previous);
    };

    if (!IsRectEmpty(&key)) {
        auto bottom = key;
        bottom.top += u(3);
        roundRect(dc, bottom, u(6), colors.line);
        auto cap = key;
        cap.bottom -= u(3);
        const bool hot = PtInRect(&key, pointer);
        const bool pressed = hot && symbolPress_ && symbolPress_->preview;
        if (pressed) OffsetRect(&cap, 0, u(2));
        roundRect(dc, cap, u(6), pressed ? colors.hover : hot ? colors.selection : colors.canvas);
        if (symbolPreview_) glyph(*symbolPreview_, cap, symbolPreviewFont_, colors.ink);
    }
    auto name = layout.symbolName;
    const auto description = symbolDescription(layout, pointer);
    SetTextColor(dc, colors.muted);
    DrawTextW(dc, description.c_str(), static_cast<int>(description.size()), &name,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

    if (IsRectEmpty(&grid)) return;
    const auto columns = symbolColumns(layout);
    const auto pitch = u(cellHeight);
    const auto visible = std::max(0L, (grid.bottom - grid.top + pitch - 1) / pitch);
    const auto rows = symbolRowCount(columns);
    const auto favorites = favoriteMatches_.empty() ? 0 : 1 + static_cast<int>((favoriteMatches_.size() + columns - 1) / columns);
    const auto saved = SaveDC(dc);
    IntersectClipRect(dc, grid.left, grid.top, grid.right, grid.bottom);
    for (int row = symbolTop_; row < rows && row < symbolTop_ + visible; ++row) {
        const auto y = grid.top + (row - symbolTop_) * pitch;
        if ((row == 0 && favorites) || row == favorites) {
            RECT heading{grid.left, y, grid.right, y + pitch};
            SetTextColor(dc, colors.muted);
            DrawTextW(dc, row < favorites ? L"Writing" : L"Font characters", -1, &heading,
                DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            continue;
        }
        for (int col = 0; col < columns; ++col) {
            const auto item = symbolGridItem(row, col, columns);
            if (!item) break;
            const auto width = grid.right - grid.left;
            RECT box{grid.left + MulDiv(width, col, columns), y,
                grid.left + MulDiv(width, col + 1, columns), y + pitch};
            InflateRect(&box, -u(2), -u(2));
            if (symbolPreview_ == item || hovered == item)
                fill(dc, box, symbolPreview_ == item ? colors.selection : colors.hover);
            glyph(*item, box, symbolGridFont_, symbolPreview_ == item ? colors.accent : colors.ink);
        }
    }
    RestoreDC(dc, saved);

    if (const auto limit = symbolScrollLimit(layout)) {
        const auto rail = toolControl(layout, Tool::symbols, ToolPart::gridScroll);
        fill(dc, rail, colors.line);
        const auto height = static_cast<int>(rail.bottom - rail.top);
        const auto thumb = std::min(height, std::max(u(9), MulDiv(height, static_cast<int>(visible), rows)));
        const auto y = rail.top + MulDiv(height - thumb, symbolTop_, limit);
        fill(dc, {rail.left, y, rail.right, y + thumb}, colors.muted);
    }
}

void Editor::insertIntoToolField(ToolField field, std::wstring_view text, std::optional<POINT> drop) {
    focusToolInput(field);
    if (activeToolInput_ != field) return;
    const auto input = toolInputs_[static_cast<std::size_t>(field)];
    if (drop) {
        MapWindowPoints(workspace_, input, &*drop, 1);
        const auto at = LOWORD(SendMessageW(input, EM_CHARFROMPOS, 0, MAKELPARAM(drop->x, drop->y)));
        SendMessageW(input, EM_SETSEL, at, at);
    }
    const std::wstring value(text);
    SendMessageW(input, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(value.c_str()));
}

void Editor::insertSymbol(std::size_t item) {
    if (item >= symbols_.size() || busy() || !resolvePlacement()) return;
    const auto text = glyphText(symbols_[item].code);
    const auto layout = toolbarLayout();
    for (const auto field : {ToolField::query, ToolField::replacement}) {
        const auto n = static_cast<std::size_t>(field);
        if (symbolInsertionTarget_ && symbolInsertionTarget_ == toolInputs_[n] && !IsRectEmpty(&layout.fields[n])) {
            insertIntoToolField(field, text);
            return;
        }
    }
    releaseToolInput(true);
    SetFocus(edit_);
    captureSelection();
    replaceSelected(text);
    refreshToolbar();
}

void Editor::dragSymbol(std::size_t item) {
    if (item < symbols_.size()) dragUnicodeText(glyphText(symbols_[item].code));
}

bool Editor::toolbarContextMenu(POINT point) {
    const auto hit = toolHit(point);
    if (hit.part == ToolPart::none) return false;
    if (hit.part == ToolPart::debugLog) {
        toolbarPress(point);
        ClientToScreen(workspace_, &point);
        openSecondaryTextMenu(debugLog_, point);
        return true;
    }
    auto chosen = symbols_.size();
    if (hit.part == ToolPart::symbolPreview && symbolPreview_) chosen = *symbolPreview_;
    if (hit.part == ToolPart::grid) {
        if (const auto item = symbolAt(toolbarLayout(), point)) chosen = *item;
    }
    if (chosen >= symbols_.size() || popup_ != Popup::none) return true;
    const auto text = glyphText(symbols_[chosen].code);
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    constexpr UINT copyCharacter = 1;
    addMenuItem(menu, copyCharacter, L"Copy character");
    ClientToScreen(workspace_, &point);
    popup_ = Popup::symbol;
    const auto choice = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, point.x, point.y, 0, window_, nullptr);
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    if (choice == copyCharacter) writeGridClipboard({text, {}});
    return true;
}
void Editor::suggestSymbolTags(bool all) {
    const auto& filter = toolText_[static_cast<std::size_t>(ToolField::symbolFilter)];
    symbolTags_.reset();
    if (!all && (activeToolInput_ != ToolField::symbolFilter || filter.empty())) return;
    SymbolTags suggestions;
    for (std::size_t n = 0; n < symbolTagList.size(); ++n) {
        if (all || (filter.size() < symbolTagList[n].name.size() && matchesName(symbolTagList[n].name, filter, FIND_STARTSWITH)))
            suggestions.matches.push_back(n);
    }
    if (!suggestions.matches.empty()) symbolTags_ = std::move(suggestions);
    repaintGutter();
}

void Editor::acceptSymbolTag(std::size_t tag) {
    const auto input = toolInputs_[static_cast<std::size_t>(ToolField::symbolFilter)];
    if (!input || tag >= symbolTagList.size()) return;
    SetWindowTextW(input, symbolTagList[tag].name.data());
    SendMessageW(input, EM_SETSEL, symbolTagList[tag].name.size(), -1);
    symbolTags_.reset();
    repaintGutter();
}

RECT Editor::symbolTagBounds(const ToolLayout& layout) const {
    if (!symbolTags_) return {};
    const auto field = panelClip(layout, toolControl(layout, Tool::symbols, ToolPart::filterField));
    const auto panel = panelClip(layout, layout.panels[index(Tool::symbols)]);
    if (IsRectEmpty(&field) || IsRectEmpty(&panel)) return {};
    const auto row = layout.unit(23);
    const auto count = std::min<LONG>({8, static_cast<LONG>(symbolTags_->matches.size()), (panel.bottom - field.bottom) / row});
    if (count <= 0) return {};
    return {field.left, field.bottom, panel.right - layout.unit(12), field.bottom + count * row};
}

bool Editor::symbolTagKey(UINT key, unsigned modifiers) {
    if (!symbolTags_ && key == VK_DOWN && modifiers == alt) suggestSymbolTags(true);
    if (!symbolTags_) return false;
    auto& tags = *symbolTags_;
    if (key == VK_ESCAPE) {
        symbolTags_.reset();
        repaintGutter();
        return true;
    }
    if (key == VK_RETURN && !modifiers) {
        acceptSymbolTag(tags.matches[tags.active]);
        return true;
    }
    if ((key == VK_DOWN || key == VK_UP) && !modifiers) {
        tags.active = std::clamp(tags.active + (key == VK_DOWN ? 1 : -1), 0, static_cast<int>(tags.matches.size()) - 1);
        const auto layout = toolbarLayout();
        const auto rect = symbolTagBounds(layout);
        const auto rows = std::max(1L, (rect.bottom - rect.top) / layout.unit(23));
        tags.first = std::clamp(tags.first, std::max(0, tags.active - static_cast<int>(rows) + 1), tags.active);
        repaintGutter();
        return true;
    }
    return key == VK_DOWN && modifiers == alt;
}

void Editor::drawSymbolTags(HDC dc, const ToolLayout& layout, POINT pointer) {
    const auto box = symbolTagBounds(layout);
    if (IsRectEmpty(&box)) return;
    const auto saved = SaveDC(dc);
    IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
    const auto& colors = palette();
    const auto pitch = layout.unit(23);
    fill(dc, box, colors.chrome);
    SelectObject(dc, toolFont_);
    SetBkMode(dc, TRANSPARENT);
    const auto* tags = &*symbolTags_;
    const auto hovered = PtInRect(&box, pointer) ? tags->first + (pointer.y - box.top) / pitch : tags->active;
    auto y = box.top;
    for (int n = tags->first; n < static_cast<int>(tags->matches.size()) && y < box.bottom; ++n, y += pitch) {
        RECT row{box.left + 1, y + 1, box.right - 1, y + pitch};
        if (n == hovered) fill(dc, row, colors.selection);
        row.left += layout.unit(7);
        SetTextColor(dc, n == hovered ? colors.accent : colors.ink);
        const auto name = symbolTagList[tags->matches[n]].name;
        DrawTextW(dc, name.data(), static_cast<int>(name.size()), &row, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    }
    SetDCBrushColor(dc, colors.line);
    FrameRect(dc, &box, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    RestoreDC(dc, saved);
}

std::wstring Editor::symbolDescription(const ToolLayout& layout, POINT point) const {
    const auto describe = symbolPreview_ ? symbolPreview_ : symbolAt(layout, point);
    if (!describe) return L"No matching symbols";
    const auto& symbol = symbols_[*describe];
    const auto shortcut = symbolShortcut(symbol.code, settings_);
    return shortcut.empty() ? symbol.name : symbol.name + L" [" + shortcut + L"]";
}

void Editor::refreshSymbolTooltip(const ToolLayout& layout) {
    if (!toolTips_) return;
    auto bounds = panelClip(layout, layout.symbolName);
    TOOLINFOW entry{};
    entry.cbSize = sizeof(entry);
    entry.hwnd = workspace_;
    entry.uId = 62;
    std::wstring description;
    if (!IsRectEmpty(&bounds)) {
        const auto dc = GetDC(workspace_);
        if (dc) {
            POINT pointer{};
            GetCursorPos(&pointer);
            ScreenToClient(workspace_, &pointer);
            auto text = symbolDescription(layout, pointer);
            const auto previous = SelectObject(dc, toolFont_);
            SIZE extent{};
            GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
            SelectObject(dc, previous);
            ReleaseDC(workspace_, dc);
            if (extent.cx > bounds.right - bounds.left) description = std::move(text);
        }
    }
    if (description.empty()) bounds = {};
    entry.rect = bounds;
    SendMessageW(toolTips_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&entry));
    if (description != symbolTooltip_) {
        symbolTooltip_ = std::move(description);
        entry.lpszText = symbolTooltip_.data();
        SendMessageW(toolTips_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&entry));
    }
}

} // namespace slate
