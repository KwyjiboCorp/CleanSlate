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
    filterSymbols();
}

void Editor::filterSymbols() {
    const auto& query = toolText_[static_cast<std::size_t>(ToolField::symbolFilter)];
    const std::wstring_view filter = symbolFilterOpen_ ? std::wstring_view(query) : std::wstring_view{};
    symbolMatches_.clear();
    for (std::size_t n = 0; n < symbols_.size(); ++n) {
        const auto& symbol = symbols_[n];
        if (filter.empty() || FindStringOrdinal(FIND_FROMSTART, symbol.name.data(),
            static_cast<int>(symbol.name.size()), filter.data(), static_cast<int>(filter.size()), TRUE) >= 0) {
            symbolMatches_.push_back(n);
        }
    }
    symbolTop_ = symbolWheel_ = 0;
    symbolPreview_.reset();
}

int Editor::symbolColumns(const ToolLayout& layout) const {
    return std::clamp(static_cast<int>((layout.symbolGrid.right - layout.symbolGrid.left) / scale(24)), 3, 8);
}

int Editor::symbolScrollLimit(const ToolLayout& layout) const {
    if (IsRectEmpty(&layout.symbolGrid)) return 0;
    const auto columns = symbolColumns(layout);
    const auto rows = static_cast<int>((symbolMatches_.size() + columns - 1) / columns);
    const auto shown = std::max(1L, (layout.symbolGrid.bottom - layout.symbolGrid.top) / scale(cellHeight));
    return std::max(0, rows - static_cast<int>(shown));
}

RECT Editor::symbolCell(const ToolLayout& layout, std::size_t item, bool enlarged) const {
    const auto& grid = layout.symbolGrid;
    const auto columns = symbolColumns(layout);
    const auto first = static_cast<std::size_t>(symbolTop_) * columns;
    if (item < first || IsRectEmpty(&grid)) return {};
    const auto column = static_cast<int>((item - first) % columns);
    const auto row = static_cast<int>((item - first) / columns);
    const auto width = static_cast<int>(grid.right - grid.left);
    const auto y = grid.top + row * scale(cellHeight);
    if (y >= grid.bottom) return {};
    RECT cell{grid.left + MulDiv(width, column, columns), y,
        grid.left + MulDiv(width, column + 1, columns), y + scale(cellHeight)};
    if (enlarged) InflateRect(&cell, scale(7), scale(6));
    IntersectRect(&cell, &cell, &grid);
    return cell;
}

std::optional<std::size_t> Editor::symbolAt(const ToolLayout& layout, POINT point, bool enlarged) const {
    if (!PtInRect(&layout.symbolGrid, point)) return {};
    if (enlarged && symbolPreview_) {
        const auto preview = symbolCell(layout, *symbolPreview_, true);
        if (PtInRect(&preview, point)) return symbolPreview_;
    }
    const auto& grid = layout.symbolGrid;
    const auto columns = symbolColumns(layout);
    const auto width = grid.right - grid.left;
    const auto column = std::clamp(static_cast<int>((point.x - grid.left) * columns / width), 0, columns - 1);
    const auto row = symbolTop_ + (point.y - grid.top) / scale(cellHeight);
    const auto item = static_cast<std::size_t>(row) * columns + column;
    return item < symbolMatches_.size() ? std::optional{item} : std::nullopt;
}

void Editor::scrollSymbolsToPointer(POINT point) {
    const auto layout = toolbarLayout();
    const auto rail = layout.symbolRail;
    const auto height = rail.bottom - rail.top;
    const auto limit = symbolScrollLimit(layout);
    if (height <= 0 || !limit) return;
    symbolTop_ = std::clamp(MulDiv(point.y - rail.top, limit, height), 0, limit);
    symbolPreview_.reset();
    refreshToolbar();
}

bool Editor::toolbarWheel(WPARAM wParam, LPARAM lParam) {
    POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
    ScreenToClient(workspace_, &point);
    const auto layout = toolbarLayout();
    const auto panel = layout.panels[index(Tool::symbols)];
    if (!PtInRect(&panel, point)) return false;
    symbolWheel_ += GET_WHEEL_DELTA_WPARAM(wParam);
    const auto delta = symbolWheel_ / WHEEL_DELTA;
    symbolWheel_ %= WHEEL_DELTA;
    if (delta) {
        symbolTop_ = std::clamp(symbolTop_ - 3 * delta, 0, symbolScrollLimit(layout));
        symbolPreview_.reset();
        refreshToolbar();
    }
    return true;
}

void Editor::drawSymbolGrid(HDC dc, const ToolLayout& layout, POINT pointer) {
    const auto& grid = layout.symbolGrid;
    const auto columns = symbolColumns(layout);
    const auto colors = palette();
    const auto hovered = symbolAt(layout, pointer, true);
    const auto visible = std::max(0L, (grid.bottom - grid.top + scale(cellHeight) - 1) / scale(cellHeight));
    const auto from = static_cast<std::size_t>(symbolTop_) * columns;
    const auto to = std::min(symbolMatches_.size(), from + static_cast<std::size_t>(visible) * columns);
    const auto draw = [&](std::size_t item, bool expanded) {
        auto box = symbolCell(layout, item, expanded);
        if (IsRectEmpty(&box)) return;
        InflateRect(&box, -scale(1), -scale(1));
        roundRect(dc, box, scale(5), expanded ? colors.selection : hovered == item ? colors.hover : colors.canvas);
        const auto previous = SelectObject(dc, expanded ? symbolPreviewFont_ : measureFont_);
        const auto code = symbols_[symbolMatches_[item]].code;
        const auto text = glyphText(code);
        SetTextColor(dc, expanded ? colors.accent : colors.ink);
        DrawTextW(dc, text.data(), static_cast<int>(text.size()), &box, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, previous);
    };
    for (auto item = from; item < to; ++item)
        if (symbolPreview_ != item) draw(item, false);
    if (symbolPreview_ && *symbolPreview_ >= from && *symbolPreview_ < to)
        draw(*symbolPreview_, true);

    const auto limit = symbolScrollLimit(layout);
    if (limit) {
        const auto& rail = layout.symbolRail;
        roundRect(dc, rail, scale(4), colors.line);
        const auto height = static_cast<int>(rail.bottom - rail.top);
        const auto thumb = std::min(height, std::max(scale(9), MulDiv(height, static_cast<int>(visible), limit + static_cast<int>(visible))));
        const auto y = rail.top + MulDiv(height - thumb, symbolTop_, limit);
        roundRect(dc, {rail.left, y, rail.right, y + thumb}, scale(4), colors.muted);
    }
    auto footer = layout.symbolFooter;
    footer.left += scale(25);
    std::wstring summary;
    if (const auto item = hovered ? hovered : symbolPreview_; item && *item < symbolMatches_.size()) {
        const auto& symbol = symbols_[symbolMatches_[*item]];
        summary = symbol.name;
        const auto shortcut = symbolShortcut(symbol.code, settings_);
        if (!shortcut.empty()) {
            SIZE extent{};
            const auto hotkey = L"[" + shortcut + L"]";
            GetTextExtentPoint32W(dc, hotkey.c_str(), static_cast<int>(hotkey.size()), &extent);
            auto keyBounds = footer;
            keyBounds.left = std::max(footer.left, footer.right - extent.cx);
            SetTextColor(dc, colors.muted);
            DrawTextW(dc, hotkey.c_str(), static_cast<int>(hotkey.size()), &keyBounds, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
            footer.right = keyBounds.left - scale(5);
        }
    } else summary = symbolMatches_.empty() ? L"No matching symbols" : L"Click to preview";
    SetTextColor(dc, colors.muted);
    DrawTextW(dc, summary.c_str(), static_cast<int>(summary.size()), &footer,
        DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
}

void Editor::insertSymbol(std::size_t item) {
    if (item >= symbolMatches_.size() || busy() || !resolvePlacement()) return;
    const auto text = glyphText(symbols_[symbolMatches_[item]].code);
    releaseToolInput(true);
    SetFocus(edit_);
    captureSelection();
    replaceSelected(text);
    refreshToolbar();
}
} // namespace slate
