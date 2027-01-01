#include "editor.hpp"

#include <algorithm>

namespace slate {

void Editor::openSecondaryTextMenu(HWND input, POINT screen) {
    if (!input || popup_ != Popup::none) return;
    if (screen.x == -1 && screen.y == -1) {
        const auto location = SendMessageW(input, EM_POSFROMCHAR, LOWORD(SendMessageW(input, EM_GETSEL, 0, 0)), 0);
        screen = {std::max(0, GET_X_LPARAM(location)), std::max(0, GET_Y_LPARAM(location)) + scale(16)};
        ClientToScreen(input, &screen);
    }
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    const bool readOnly = (GetWindowLongPtrW(input, GWL_STYLE) & ES_READONLY) != 0;
    DWORD start{}, end{};
    SendMessageW(input, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    enum : UINT { cut = 1, copy, paste, selectAll };
    if (!readOnly) addMenuItem(menu, cut, L"Cut", start != end);
    addMenuItem(menu, copy, L"Copy", start != end);
    if (!readOnly) addMenuItem(menu, paste, L"Paste", IsClipboardFormatAvailable(CF_UNICODETEXT));
    addMenuItem(menu, selectAll, L"Select all", GetWindowTextLengthW(input) != 0);
    popup_ = Popup::input;
    const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen.x, screen.y, 0,
        GetAncestor(input, GA_ROOT), nullptr);
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    switch (selected) {
    case cut: SendMessageW(input, WM_CUT, 0, 0); break;
    case copy: SendMessageW(input, WM_COPY, 0, 0); break;
    case paste: SendMessageW(input, WM_PASTE, 0, 0); break;
    case selectAll: SendMessageW(input, EM_SETSEL, 0, -1); break;
    }
    InvalidateRect(input, nullptr, FALSE);
}

void Editor::paintSecondaryEdit(HDC dc, HWND input, RECT box) const {
    const auto& colors = palette();
    const auto saved = SaveDC(dc);
    if (!saved) return;
    IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
    fill(dc, box, colors.canvas);
    const auto focus = GetFocus() == input;
    SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(input, WM_GETFONT, 0, 0)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, IsWindowEnabled(input) ? colors.ink : colors.muted);
    RECT bounds{};
    SendMessageW(input, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&bounds));
    const auto textLength = GetWindowTextLengthW(input);
    if (!textLength) {
        wchar_t cue[80]{};
        if (SendMessageW(input, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(cue), std::size(cue))) {
            OffsetRect(&bounds, box.left, box.top);
            SetTextColor(dc, colors.muted);
            DrawTextW(dc, cue, -1, &bounds, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        }
        RestoreDC(dc, saved);
        return;
    }
    std::wstring text(static_cast<std::size_t>(textLength) + 1, L'\0');
    text.resize(GetWindowTextW(input, text.data(), static_cast<int>(text.size())));
    const auto multi = (GetWindowLongPtrW(input, GWL_STYLE) & ES_MULTILINE) != 0;
    const auto first = SendMessageW(input, EM_GETFIRSTVISIBLELINE, 0, 0);
    const auto rows = multi ? SendMessageW(input, EM_GETLINECOUNT, 0, 0) : 1;
    DWORD start{}, end{};
    if (focus || popup_ == Popup::input)
        SendMessageW(input, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const auto lineHeight = std::max<LONG>(1, metrics.tmHeight);
    auto y = box.top + bounds.top;
    for (auto line = multi ? first : 0; line < rows && y < box.bottom; ++line, y += lineHeight) {
        const auto begin = multi ? SendMessageW(input, EM_LINEINDEX, line, 0) : first;
        if (begin < 0 || static_cast<std::size_t>(begin) >= text.size()) break;
        const auto length = multi ? SendMessageW(input, EM_LINELENGTH, begin, 0) : text.size() - begin;
        if (!length) continue;
        const auto point = SendMessageW(input, EM_POSFROMCHAR, begin, 0);
        const auto x = box.left + (point == -1 ? bounds.left : GET_X_LPARAM(point));
        if (point != -1) y = box.top + GET_Y_LPARAM(point);
        const auto row = std::wstring_view(text).substr(static_cast<std::size_t>(begin), static_cast<std::size_t>(length));
        const auto from = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(start) - begin, 0, row.size());
        const auto to = std::clamp<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(end) - begin, from, row.size());
        if (to > from) {
            SIZE left{}, right{};
            GetTextExtentPoint32W(dc, row.data(), static_cast<int>(from), &left);
            GetTextExtentPoint32W(dc, row.data(), static_cast<int>(to), &right);
            fill(dc, {x + left.cx, y, x + right.cx, y + lineHeight}, colors.selection);
        }
        TextOutW(dc, x, y, row.data(), static_cast<int>(row.size()));
    }
    RestoreDC(dc, saved);
}

LRESULT CALLBACK Editor::secondaryEditProc(HWND input, UINT message, WPARAM wParam, LPARAM lParam,
                                           UINT_PTR id, DWORD_PTR data) {
    const auto editor = reinterpret_cast<Editor*>(data);
    const bool framed = GetParent(input) != editor->workspace_;
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(input, secondaryEditProc, id);
        return DefSubclassProc(input, message, wParam, lParam);
    }
    if (framed && message == WM_NCCALCSIZE) {
        const auto result = DefSubclassProc(input, message, wParam, lParam);
        auto& client = wParam ? reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0] : *reinterpret_cast<RECT*>(lParam);
        const auto dc = GetDC(input);
        if (!dc) return result;
        const auto font = reinterpret_cast<HFONT>(SendMessageW(input, WM_GETFONT, 0, 0));
        const auto previous = font ? SelectObject(dc, font) : nullptr;
        TEXTMETRICW metrics{};
        GetTextMetricsW(dc, &metrics);
        if (previous) SelectObject(dc, previous);
        ReleaseDC(input, dc);
        const auto padding = std::max<LONG>(2, client.bottom - client.top - metrics.tmHeight);
        client.top += padding / 2;
        client.bottom -= padding - padding / 2;
        ++client.left;
        --client.right;
        return result;
    }
    if (framed && message == WM_NCPAINT) {
        RECT whole{}, client{};
        GetWindowRect(input, &whole);
        GetClientRect(input, &client);
        MapWindowPoints(input, nullptr, reinterpret_cast<POINT*>(&client), 2);
        OffsetRect(&client, -whole.left, -whole.top);
        OffsetRect(&whole, -whole.left, -whole.top);
        const auto dc = GetWindowDC(input);
        if (dc) {
            ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
            const auto& colors = editor->palette();
            fill(dc, whole, colors.canvas);
            SetDCBrushColor(dc, GetFocus() == input ? colors.accent : colors.line);
            FrameRect(dc, &whole, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            ReleaseDC(input, dc);
        }
        return 0;
    }
    if (message == WM_CONTEXTMENU) {
        editor->openSecondaryTextMenu(input, {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;
    }
    if (message == WM_KEYDOWN && wParam == 'A' && (GetKeyState(VK_CONTROL) & 0x8000)) {
        SendMessageW(input, EM_SETSEL, 0, -1);
        return 0;
    }
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_PAINT || message == WM_PRINTCLIENT) {
        PAINTSTRUCT ps{};
        const auto dc = message == WM_PAINT ? BeginPaint(input, &ps) : reinterpret_cast<HDC>(wParam);
        RECT bounds{};
        GetClientRect(input, &bounds);
        editor->paintSecondaryEdit(dc, input, bounds);
        if (message == WM_PAINT) EndPaint(input, &ps);
        return 0;
    }
    const auto result = DefSubclassProc(input, message, wParam, lParam);
    switch (message) {
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE:
        RedrawWindow(input, nullptr, nullptr, RDW_INVALIDATE | (framed ? RDW_FRAME : 0));
        break;
    case WM_SETFONT:
        if (framed) SetWindowPos(input, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        break;
    case WM_SIZE: case WM_SETTEXT:
    case WM_KEYDOWN: case WM_CHAR: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
    case WM_HSCROLL: case WM_VSCROLL: case EM_SETSEL: case EM_SETRECTNP: case EM_REPLACESEL: case EM_SCROLL:
    case WM_CUT: case WM_PASTE: case WM_CLEAR: case WM_UNDO:
        InvalidateRect(input, nullptr, FALSE);
        break;
    case WM_MOUSEMOVE:
        if (wParam & MK_LBUTTON) InvalidateRect(input, nullptr, FALSE);
        break;
    }
    return result;
}

} // namespace slate
