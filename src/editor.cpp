#include "editor.hpp"
#include "resource.h"

#include <dwmapi.h>
#include <ole2.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <set>
#include <memory>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace slate {
namespace {
constexpr wchar_t windowClass[] = L"CleanSlate";
constexpr wchar_t surfaceClass[] = L"CleanSlateSurface";
constexpr int workspaceId = 101;
constexpr int headerId = 102;
constexpr int statusId = 103;
constexpr int editId = 104;

unsigned modifiers() {
    return ((GetKeyState(VK_CONTROL) & 0x8000) ? control : 0) |
        ((GetKeyState(VK_MENU) & 0x8000) ? alt : 0) |
        ((GetKeyState(VK_SHIFT) & 0x8000) ? shift : 0);
}

RECT dialogRect(HWND dialog, int x, int y, int width, int height) {
    RECT rect{x, y, x + width, y + height};
    MapDialogRect(dialog, &rect);
    return rect;
}

HWND addDialogControl(HWND dialog, const wchar_t* type, const wchar_t* value, DWORD style,
                      const RECT& rect, int id, DWORD exStyle = 0) {
    auto controlWindow = CreateWindowExW(exStyle, type, value, WS_CHILD | WS_VISIBLE | style,
        rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
        dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(dialog, GWLP_HINSTANCE)), nullptr);
    SendMessageW(controlWindow, WM_SETFONT, SendMessageW(dialog, WM_GETFONT, 0, 0), TRUE);
    return controlWindow;
}
} // namespace

Editor::Editor(HINSTANCE instance) : instance_(instance) {
    ini_ = programPath().parent_path() / L"CleanSlate.ini";
    icon_ = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_CLEANSLATE));
    grabbingCursor_ = LoadCursorW(instance_, MAKEINTRESOURCEW(IDC_GRABBING_CURSOR));
    if (!grabbingCursor_) grabbingCursor_ = LoadCursorW(nullptr, IDC_HAND);
}

bool Editor::create(int show) {
    WNDCLASSEXW main{};
    main.cbSize = sizeof(main);
    main.style = CS_DBLCLKS;
    main.lpfnWndProc = windowProc;
    main.hInstance = instance_;
    main.hIcon = main.hIconSm = icon_;
    main.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    main.lpszClassName = windowClass;
    if (!RegisterClassExW(&main)) return false;

    WNDCLASSEXW surface{};
    surface.cbSize = sizeof(surface);
    surface.style = CS_DBLCLKS;
    surface.lpfnWndProc = surfaceProc;
    surface.hInstance = instance_;
    surface.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    surface.lpszClassName = surfaceClass;
    if (!RegisterClassExW(&surface)) return false;

    const UINT systemDpi = GetDpiForSystem();
    window_ = CreateWindowExW(0, windowClass, L"CleanSlate",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(940, systemDpi, 96), MulDiv(710, systemDpi, 96),
        nullptr, nullptr, instance_, this);
    if (!window_) return false;
    ShowWindow(window_, show == SW_SHOWMAXIMIZED ? SW_SHOWNORMAL : show);
    if (show == SW_SHOWMAXIMIZED) toggleMaximize();
    SetFocus(edit_);
    // Layered child content rendered before the parent is visible can be discarded.
    positionChrome();
    paintChrome();
    return true;
}

LRESULT CALLBACK Editor::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        auto* editor = static_cast<Editor*>(reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams);
        editor->window_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(editor));
    }
    const auto editor = reinterpret_cast<Editor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    return editor ? editor->windowMessage(message, wParam, lParam) : DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK Editor::surfaceProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto editor = reinterpret_cast<CREATESTRUCTW*>(lParam)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(editor));
    }
    const auto editor = reinterpret_cast<Editor*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!editor) return DefWindowProcW(hwnd, message, wParam, lParam);
    if (message == WM_SETCURSOR && editor->busyCursor_) {
        SetCursor(editor->busyCursor_);
        return TRUE;
    }
    if (message == WM_NCHITTEST && editor->resizeHit({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}) != HTCLIENT) {
        return HTTRANSPARENT;
    }
    if (message == WM_LBUTTONDOWN) {
        POINT screen{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ClientToScreen(hwnd, &screen);
        const auto edge = editor->resizeHit(screen);
        if (edge != HTCLIENT) {
            editor->beginResize(edge, screen);
            return 0;
        }
    }
    if (hwnd == editor->workspace_) return editor->workspaceMessage(message, wParam, lParam);
    if (hwnd == editor->header_) return editor->headerMessage(message, wParam, lParam);
    if (hwnd == editor->status_) return editor->statusMessage(message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT Editor::resizeHit(POINT screen) const {
    if (maximized_ || rolled_ || rollStarted_) return HTCLIENT;
    RECT rect{};
    GetWindowRect(window_, &rect);
    const auto pad = scale(7);
    const bool left = screen.x < rect.left + pad;
    const bool right = screen.x >= rect.right - pad;
    const bool top = screen.y < rect.top + pad;
    const bool bottom = screen.y >= rect.bottom - pad;
    if (top) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
    if (bottom) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    return HTCLIENT;
}

void Editor::beginResize(LRESULT edge, POINT screen) {
    if (maximized_ || resize_) return;
    RECT rect{};
    GetWindowRect(window_, &rect);
    resize_ = Resize{rect, screen, edge};
    SetCapture(window_);
}

void Editor::resizeTo(POINT screen) {
    const auto& start = *resize_;
    const auto edge = start.edge;
    auto rect = start.bounds;
    const auto dx = screen.x - start.anchor.x;
    const auto dy = screen.y - start.anchor.y;
    const auto minimumWidth = static_cast<LONG>(scale(430));
    const auto minimumHeight = static_cast<LONG>(scale(270));
    if (edge == HTLEFT || edge == HTTOPLEFT || edge == HTBOTTOMLEFT)
        rect.left = std::min(rect.left + dx, rect.right - minimumWidth);
    if (edge == HTRIGHT || edge == HTTOPRIGHT || edge == HTBOTTOMRIGHT)
        rect.right = std::max(rect.right + dx, rect.left + minimumWidth);
    if (edge == HTTOP || edge == HTTOPLEFT || edge == HTTOPRIGHT)
        rect.top = std::min(rect.top + dy, rect.bottom - minimumHeight);
    if (edge == HTBOTTOM || edge == HTBOTTOMLEFT || edge == HTBOTTOMRIGHT)
        rect.bottom = std::max(rect.bottom + dy, rect.top + minimumHeight);

    RECT current{};
    GetWindowRect(window_, &current);
    if (EqualRect(&rect, &current)) return;
    SetWindowPos(window_, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
        SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW | RDW_NOERASE);
}

void Editor::endResize() {
    if (!resize_) return;
    resize_.reset();
    if (GetCapture() == window_) ReleaseCapture();
}

LRESULT Editor::windowMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_SETCURSOR && busyCursor_) {
        SetCursor(busyCursor_);
        return TRUE;
    }
    switch (message) {
    case WM_CREATE:
        try { initialize(); }
        catch (const std::exception& error) { showError(window_, L"CleanSlate", error); return -1; }
        return 0;
    case WM_NCCALCSIZE:
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window_, &paint);
        fill(dc, paint.rcPaint, settings_.paged ? palette().desk : palette().canvas);
        EndPaint(window_, &paint);
        return 0;
    }
    case WM_NCHITTEST:
        return resizeHit({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
    case WM_NCLBUTTONDOWN:
        if (wParam >= HTLEFT && wParam <= HTBOTTOMRIGHT) {
            beginResize(static_cast<LRESULT>(wParam), {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        }
        break;
    case WM_NCLBUTTONDBLCLK:
        if (wParam == HTCAPTION) {
            if (rolled_) toggleRoll();
            else toggleMaximize();
            return 0;
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT screen{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ClientToScreen(window_, &screen);
        const auto edge = resizeHit(screen);
        if (edge != HTCLIENT) {
            beginResize(edge, screen);
            return 0;
        }
        break;
    }
    case WM_MOUSEMOVE:
        if (resize_) {
            POINT screen{};
            GetCursorPos(&screen);
            resizeTo(screen);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
    case WM_NCLBUTTONUP:
        if (resize_) {
            POINT screen{};
            GetCursorPos(&screen);
            resizeTo(screen);
            endResize();
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (resize_) {
            endResize();
            return 0;
        }
        break;
    case WM_SETCURSOR:
        if (resize_) {
            DefWindowProcW(window_, message, reinterpret_cast<WPARAM>(window_),
                MAKELPARAM(resize_->edge, WM_MOUSEMOVE));
            return TRUE;
        }
        break;
    case WM_NCACTIVATE:
        return DefWindowProcW(window_, message, wParam, -1);
    case WM_GETMINMAXINFO: {
        auto* limits = reinterpret_cast<MINMAXINFO*>(lParam);
        limits->ptMinTrackSize = {scale(430), scale(rolled_ || rollStarted_ ? titleHeight : 270)};
        return 0;
    }
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            if (rollStarted_ || rolled_) positionChrome();
            else {
                if (!maximized_ && !changingWindowMode_ && workspaceWidth_ &&
                    settings_.cleanOnMaximize && !settings_.defaultClean &&
                    (LOWORD(lParam) != workspaceWidth_ ||
                     HIWORD(lParam) != workspaceHeight_))
                    setCleanMode(false);
                if (drag_) {
                    finishDrag(false);
                    if (drag_) completeDrag();
                }
                layout();
            }
        }
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        const auto rect = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window_, nullptr, rect->left, rect->top, rect->right - rect->left,
            rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        return 0;
    }
    case WM_SETFOCUS:
        if (edit_ && !rolled_) SetFocus(edit_);
        return 0;
    case WM_SETTINGCHANGE:
    case WM_THEMECHANGED:
    case WM_SYSCOLORCHANGE:
        if (settings_.systemTheme) updateTheme();
        break;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_MINIMIZE && settings_.pin) {
            minimize();
            return 0;
        }
        if ((wParam & 0xfff0) == SC_MAXIMIZE) {
            if (!maximized_) toggleMaximize();
            return 0;
        }
        if ((wParam & 0xfff0) == SC_RESTORE && !IsIconic(window_) && (maximized_ || rolled_)) {
            if (rolled_) toggleRoll();
            else toggleMaximize();
            return 0;
        }
        break;
    case WM_TIMER:
        if (wParam == headerTimer || wParam == statusTimer) animateBar(wParam == statusTimer);
        if (wParam == dragTimer) dragTick();
        if (wParam == autoscrollTimer) tickAutoscroll();
        if (wParam == toolbarTimer) toolbarTick();
        if (wParam == handleClickTimer) finishHandleClick(true);
        if (wParam == rollTimer) animateRoll();
        if (wParam == caretTimer) {
            caretOn_ = !caretOn_;
            if (!document_.selection().length() && !drag_) {
                auto area = caretBox();
                InflateRect(&area, 1, 0);
                InvalidateRect(workspace_, &area, FALSE);
            }
        }
        if (wParam == settingsTimer) saveSettings();
        if (wParam == selectionTimer) scrollSelection();
        if (wParam == themeTimer) updateTheme();
        if (wParam == textDragTimer) textDragTick();
        if (wParam == placementClipboardTimer) tryPlacementClipboard();
        return 0;
    case WM_MEASUREITEM:
        measureMenu(*reinterpret_cast<MEASUREITEMSTRUCT*>(lParam));
        return TRUE;
    case WM_DRAWITEM:
        drawMenu(*reinterpret_cast<DRAWITEMSTRUCT*>(lParam));
        return TRUE;
    case WM_CLOSE:
        if (busy() || !resolvePlacement()) return 0;
        if (confirmClose()) {
            if (settingsPending_) saveSettings();
            DestroyWindow(window_);
        }
        return 0;
    case WM_DESTROY:
        revokeTextDrops();
        if (uiFont_) DeleteObject(uiFont_);
        if (editFont_) DeleteObject(editFont_);
        if (foldFont_) DeleteObject(foldFont_);
        if (measureFont_) DeleteObject(measureFont_);
        if (symbolPreviewFont_) DeleteObject(symbolPreviewFont_);
        if (toolFont_) DeleteObject(toolFont_);
        if (symbolGridFont_) DeleteObject(symbolGridFont_);
        for (auto cursor : autoscrollCursors_) if (cursor) DestroyCursor(cursor);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

void Editor::initialize() {
    dpi_ = GetDpiForWindow(window_);
    try {
        settings_ = Settings::load(ini_);
    } catch (const std::exception& error) {
        showError(window_, L"Could not read settings", error);
    }

    document_.setStructureAnalysis(settings_.analysis);
    auto child = [&](int id, DWORD exStyle, DWORD clipStyle) {
        return CreateWindowExW(exStyle, surfaceClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | clipStyle,
            0, 0, 0, 0, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, this);
    };
    workspace_ = child(workspaceId, 0, 0);
    header_ = child(headerId, WS_EX_LAYERED, WS_CLIPSIBLINGS);
    status_ = child(statusId, WS_EX_LAYERED, WS_CLIPSIBLINGS);
    edit_ = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
        WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL | ES_NOHIDESEL | ES_WANTRETURN | ES_NOOLEDRAGDROP,
        0, 0, 0, 0, workspace_, reinterpret_cast<HMENU>(editId), instance_, nullptr);
    if (!workspace_ || !header_ || !status_ || !edit_ ||
        !SetWindowSubclass(edit_, editProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        throw std::runtime_error("Could not create the native editor controls.");
    }
    const auto region = CreateRectRgn(0, 0, 0, 0);
    if (!region || !SetWindowRgn(edit_, region, FALSE)) {
        if (region) DeleteObject(region);
        throw std::runtime_error("Could not initialize the keyboard input surface.");
    }
    SendMessageW(edit_, EM_EXLIMITTEXT, 0, 0x7ffffff0);
    SendMessageW(edit_, EM_SETUNDOLIMIT, 0, 0);
    SendMessageW(edit_, EM_SETEVENTMASK, 0, ENM_CHANGE | ENM_SELCHANGE);
    measureFont_ = editorFont(fontSize);
    const auto dc = GetDC(workspace_);
    const auto previous = SelectObject(dc, measureFont_);
    const auto space = measureGlyph(dc, L" ");
    asciiAdvance_ = space;
    for (wchar_t unit = L'!'; unit <= L'~'; ++unit) {
        if (measureGlyph(dc, std::wstring_view(&unit, 1)) != space) asciiAdvance_ = 0;
    }
    SelectObject(dc, previous);
    ReleaseDC(workspace_, dc);
    SetWindowPos(window_, settings_.pin ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    applyThemePreference();
    reset();
    setCleanMode(settings_.defaultClean);
    registerTextDrops();
    SetTimer(window_, toolbarTimer, 16, nullptr);
}

bool Editor::preTranslate(const MSG& message) {
    const bool down = message.message == WM_KEYDOWN || message.message == WM_SYSKEYDOWN;
    const bool up = message.message == WM_KEYUP || message.message == WM_SYSKEYUP;
    if (!down && !up) return false;
    if (busy()) return true;
    const auto key = static_cast<UINT>(message.wParam);
    if (placementPrompt_ && (message.hwnd == edit_ || message.hwnd == window_)) return true;
    if (std::find(toolInputs_.begin(), toolInputs_.end(), message.hwnd) != toolInputs_.end() && message.hwnd) {
        if (!down) return false;
        const auto mods = modifiers();
        for (const auto action : {Action::find, Action::replaceMatches, Action::insertSymbol})
            if (matches(settings_.keys[index(action)], key, mods)) return run(action);
        return toolKey(message.hwnd, key, mods);
    }
    if (key == placementKey_) {
        if (down && (message.lParam & (1L << 30))) return true;
        placementKey_ = 0;
    }
    if (!down && key == VK_RETURN && placementEnter_) {
        placementEnter_ = false;
        if (placement_) finishPlacement(true);
        return true;
    }
    if (resize_ && down && key == VK_ESCAPE) {
        const auto start = resize_->bounds;
        endResize();
        SetWindowPos(window_, nullptr, start.left, start.top, start.right - start.left, start.bottom - start.top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        return true;
    }
    if (autoscroll_ && down && key == VK_ESCAPE) {
        endAutoscroll();
        return true;
    }
    if (drag_) {
        if (key == VK_SHIFT) {
            drag_->shiftDown = down;
            if (drag_->moved && !drag_->settling && refreshDragModifiers()) dragTo(drag_->pointer);
        } else if (down && key == VK_ESCAPE) finishDrag(false);
        return true;
    }
    if (textDrag_) {
        if (key == VK_CONTROL) {
            textDrag_->copy = down;
            if (textDrag_->moving) moveTextDrag(dropPointer_);
        } else if (down && key == VK_ESCAPE) finishTextDrag({}, false);
        return true;
    }
    if (!down) {
        if ((key == VK_MENU || key == VK_LMENU || key == VK_RMENU) && keyboardRectangle_) {
            finishRectangle();
            return true;
        }
        return false;
    }
    const auto mods = modifiers();
    const bool modifierKey = (key >= VK_SHIFT && key <= VK_MENU) || (key >= VK_LSHIFT && key <= VK_RMENU);
    if (!modifierKey) finishHandleClick(true);
    if (placementClipboardDeadline_ && !modifierKey && !(key == 'V' && mods == (control | alt))) {
        cancelPlacementClipboard();
        if (key == VK_ESCAPE) return true;
    }
    if (placement_) {
        if (key == VK_RETURN && mods == 0) { placementEnter_ = true; return true; }
        if (key == VK_ESCAPE || key == VK_BACK || key == VK_DELETE || (mods == control && key == 'X')) {
            placementKey_ = key;
            if (key == VK_ESCAPE) finishPlacement(false);
            else abandonDestination(key == 'X');
            return true;
        }
        if (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN) {
            auto position = placement_->position;
            if (key == VK_LEFT) --position.column;
            if (key == VK_RIGHT) ++position.column;
            if (key == VK_UP) --position.line;
            if (key == VK_DOWN) ++position.line;
            movePlacement(position, true);
            return true;
        }
        if ((key == VK_RETURN || key == VK_INSERT) && !resolvePlacement()) return true;
    }
    if (!rolled_ && (mods & alt) && !(mods & control && (GetKeyState(VK_RMENU) & 0x8000)) && rectangleKey(key, mods)) return true;
    if ((mods == alt && key == VK_F9) ||
        (key == VK_DOWN && ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000))) {
        minimize();
        return true;
    }
    if (rolled_ && key != VK_F10) return false;
    if (keyboardRectangle_ && key == VK_ESCAPE) { finishRectangle(); return true; }
    if (key == VK_ESCAPE && (maximized_ || cleanMode_)) {
        if (maximized_) toggleMaximize();
        else setCleanMode(false);
        return true;
    }
    if ((mods & control) && !(mods & alt)) {
        if (key == VK_OEM_4 || key == VK_OEM_6 || key == '0') {
            if (key == '0') changeZoom(100);
            else stepZoom(key == VK_OEM_4 ? -1 : 1);
            return true;
        }
    }
    if (message.hwnd == edit_ && key == VK_RETURN && (mods == control || mods == shift || mods == 0) && !composing_) {
        captureSelection();
        const std::wstring_view soft[] = {L"\n\u00a0", L"\n\u200b", L"\n "};
        replaceSelected(mods == control ? L"\f" :
            mods == shift ? soft[static_cast<std::size_t>(settings_.softBreakSpace)] : L"\n");
        return true;
    }
    if ((mods == (control | alt)) && (key == 'V' || key == 'X') && (message.lParam & (1L << 30)) &&
        !(GetKeyState(VK_RMENU) & 0x8000)) return true;
    if (message.hwnd == edit_ && mods == alt && (key == VK_DELETE || key == VK_BACK)) {
        if (!(message.lParam & (1L << 30))) run(Action::eraseCells);
        return true;
    }
    if (shortcut(key)) return true;
    if ((key == VK_F10 && modifiers() == 0) || (key == VK_SPACE && modifiers() == alt)) {
        openMenu();
        return true;
    }
    if (message.hwnd != edit_) return false;
    // Rich Edit would otherwise convert the hex digits before the caret to Unicode.
    if (mods == alt && key == 'X' && (GetKeyState(VK_LMENU) & 0x8000)) return true;
    if (mods == control && (key == 'B' || key == 'I' || key == 'U')) return true;
    return pageKey(key, mods);
}

bool Editor::shortcut(UINT key) {
    const auto mods = modifiers();
    if (mods == (control | alt) && (GetKeyState(VK_RMENU) & 0x8000)) return false;
    for (std::size_t i = 0; i < settings_.keys.size(); ++i) {
        if (matches(settings_.keys[i], key, mods)) {
            run(static_cast<Action>(i));
            return true;
        }
    }
    if (mods == (control | shift) && key == 'Z' && settings_.keys[index(Action::redo)] == commands[index(Action::redo)].shortcut) {
        run(Action::redo);
        return true;
    }
    return false;
}

void Editor::saveSettings() {
    settingsPending_ = false;
    KillTimer(window_, settingsTimer);
    try {
        if (!settings_.save(ini_)) throw std::runtime_error("The settings file could not be updated.");
        settingWarning_ = false;
    } catch (const std::exception& error) {
        if (!settingWarning_) showError(window_, L"Could not save settings beside CleanSlate.exe", error);
        settingWarning_ = true;
    }
}

void Editor::updateTheme() {
    bool preference = settings_.dark;
    if (settings_.systemTheme) {
        DWORD lightTheme = 1;
        DWORD size = sizeof(lightTheme);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                         L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &lightTheme, &size) == ERROR_SUCCESS)
            preference = lightTheme == 0;
    }
    if (dark_ == preference) return;
    dark_ = preference;
    const BOOL enable = dark_;
    DwmSetWindowAttribute(window_, 20, &enable, sizeof(enable));
    if (!edit_) return;
    RedrawWindow(header_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
    InvalidateRect(status_, nullptr, FALSE);
    InvalidateRect(workspace_, nullptr, FALSE);
    InvalidateRect(window_, nullptr, FALSE);
}

void Editor::applyThemePreference() {
    if (settings_.systemTheme) SetTimer(window_, themeTimer, 2000, nullptr);
    else KillTimer(window_, themeTimer);
    updateTheme();
}

void Editor::updateTitle() {
    std::wstring name = path_.empty() ? L"Untitled.txt" : path_.filename().wstring();
    if (document_.dirty()) name += L"  •";
    name += L" — CleanSlate";
    SetWindowTextW(window_, name.c_str());
    InvalidateRect(header_, nullptr, FALSE);
}

void Editor::updateIndicators() {
    InvalidateRect(status_, nullptr, FALSE);
}

void Editor::reset(std::wstring text, std::filesystem::path file, TextFormat format, std::vector<Page> printed) {
    selectionGesture_.reset();
    finishHandleClick(false);
    clearMultipleSelection();
    document_.reset(std::move(text));
    if (!printed.empty()) {
        printed_ = std::move(printed);
        printRevision_ = document_.revision();
    }
    path_ = std::move(file);
    format_ = format;
    structureLevel_ = 1;
    typing_ = false;
    selectionBackward_ = false;
    endAutoscroll();
    folded_.clear();
    clearSectionCycle();
    viewportScroll_ = {};
    activePage_ = 0;
    layout();
    synchronize();
    updateTitle();
    if (IsWindowVisible(window_)) paintChrome();
}

void Editor::openFile(const std::filesystem::path& file) {
    LoadedFile loaded;
    std::vector<Page> printed;
    const bool paged = settings_.paged;
    runTask(L"Opening file", [&](const Progress& progress) {
        loaded = readFile(file, progress);
        if (paged) printed = preparePrint(loaded.text);
    });
    reset(std::move(loaded.text), file, loaded.format, std::move(printed));
}

void Editor::openInitial(const std::filesystem::path& file) {
    try { openFile(file); }
    catch (const std::exception& error) { showError(window_, L"Could not open file", error); }
}

bool Editor::save(bool chooseFile) {
    try {
        auto target = path_;
        if (target.empty() || chooseFile) {
            const auto selected = fileDialog(window_, true, target.empty() ? std::filesystem::path(L"Untitled.txt") : target);
            if (!selected) return false;
            target = *selected;
        }
        const auto text = std::wstring_view(document_.text());
        const auto format = format_;
        runTask(L"Saving file", [&](const Progress& progress) { writeFile(target, text, format, progress); });
        path_ = std::move(target);
        document_.markSaved();
        updateTitle();
        return true;
    } catch (const std::exception& error) {
        showError(window_, L"Could not save file", error);
        return false;
    }
}

bool Editor::confirmClose() {
    if (!document_.dirty()) return true;
    const auto name = path_.empty() ? L"Untitled.txt" : path_.filename().wstring();
    const auto prompt = L"Save changes to " + name + L"?";
    const auto choice = MessageBoxW(window_, prompt.c_str(), L"CleanSlate", MB_YESNOCANCEL | MB_ICONQUESTION);
    return choice == IDNO || (choice == IDYES && save(false));
}

void Editor::print(bool pdf) {
    const auto name = path_.empty() ? std::wstring(L"Untitled.txt") : path_.filename().wstring();
    const auto text = std::wstring_view(document_.text());
    if (pdf) {
        auto suggested = std::filesystem::path(name);
        suggested.replace_extension(L".pdf");
        const auto output = fileDialog(window_, true, suggested, true);
        if (!output) return;
        const auto prepared = printRevision_ == document_.revision() ? &printed_ : nullptr;
        runTask(L"Exporting PDF", [&](const Progress& progress) { exportPdf(name, text, prepared, *output, progress); });
        return;
    }
    if (printRevision_ != document_.revision()) {
        std::vector<Page> prepared;
        runTask(L"Preparing print", [&](const Progress&) { prepared = preparePrint(text); });
        printed_ = std::move(prepared);
        printRevision_ = document_.revision();
    }
    auto target = choosePrinter(window_, printed_.size());
    if (target.dc) {
        runTask(L"Printing", [&](const Progress& progress) { printPages(target, name, text, printed_, progress); });
    }
}

void Editor::switchView() {
    Offset source{};
    LONG anchor{};
    if (placement_) {
        anchor = placementScreen(placement_->position).y;
        placement_->grab.reset();
        if (GetCapture() == workspace_) ReleaseCapture();
    } else {
        captureSelection();
        const auto range = document_.selection();
        source = selectionBackward_ ? range.start : range.end;
        anchor = caretAt(source, activePage_).y;
        if (anchor < canvasTop() || anchor + plainLine_ > canvasHeight_) {
            if (settings_.paged) {
                for (auto page = firstVisiblePage(spread_); page < pages().size(); ++page) {
                    const auto body = pageBody(page);
                    if (body.top >= canvasHeight_) break;
                    if (body.bottom <= canvasTop() || body.right <= 0 || body.left >= canvasWidth_) continue;
                    source = offsetAt({body.left, std::max<LONG>(canvasTop(), body.top)}, page).offset;
                    anchor = caretAt(source, page).y;
                    break;
                }
            } else {
                const auto body = plainBody();
                source = offsetAt({body.left, canvasTop()}, 0).offset;
                anchor = caretAt(source).y;
            }
        }
    }

    virtualCaret_.reset();
    settings_.paged = !settings_.paged;
    InvalidateRect(window_, nullptr, FALSE);
    std::swap(projection_, otherProjection_);
    std::swap(projectionRevision_, otherProjectionRevision_);
    viewportScroll_ = {};
    layoutWorkspace();
    synchronize(false);
    if (placement_) {
        const auto target = placementScreen(placement_->position);
        const auto visible = std::clamp<LONG>(anchor, canvasTop(), std::max(canvasTop(), canvasHeight_ - plainLine_));
        scrollTo(false, target.y - visible);
        movePlacement(placement_->position, true);
        SetFocus(edit_);
    } else {
        scrollTo(false, caretAt(source).y - std::max<LONG>(canvasTop() + scale(6), anchor));
    }
    saveSettings();
}

void Editor::moveCurrent(int step, bool fromDialog) {
    captureSelection();
    const auto& structure = document_.structure();
    if (structure.paragraphs.empty()) return;
    const auto level = fromDialog ? structureLevel_ :
        sectionCycle_ ? sectionCycle_->level : keyboardMoveLevel_.value_or(1);
    const auto baseSlots = structure.groups(level);
    auto slots = baseSlots;
    std::vector<Range> collapsed;
    if (!folded_.empty()) {
        for (const auto& fold : projection_.folds) {
            if (fold.marker.length()) collapsed.push_back({fold.section, fold.sectionEnd});
        }
        // Folded sections can span several movement slots. Treat their visible
        // footprint as one unit, even if it is adjacent to a long blank run.
        if (!collapsed.empty()) {
            slots.clear();
            auto fold = collapsed.begin();
            for (std::size_t n = 0; n < baseSlots.size(); ++n) {
                auto slot = baseSlots[n];
                while (fold != collapsed.end() && fold->end <= slot.start) ++fold;
                while (fold != collapsed.end() && fold->start < slot.end) {
                    const auto end = fold++->end;
                    while (n + 1 < baseSlots.size() && baseSlots[n + 1].start < end)
                        slot.end = baseSlots[++n].end;
                }
                slots.push_back(slot);
            }
        }
    }
    auto pieces = workflowFragments();
    if (pieces.empty()) {
        const auto under = groupAt(slots, document_.selection().start);
        pieces.push_back({slots[under]});
    } else if (level > 1) {
        for (auto& piece : pieces) {
            auto first = groupAt(slots, piece.source.start);
            if (slots[first].end <= piece.source.start && first + 1 < slots.size()) ++first;
            const auto last = groupAt(slots, piece.source.end - 1);
            piece = {{slots[first].start, slots[last].end}};
        }
    }
    const auto coalesce = [](std::vector<ParagraphFragment> fragments, const std::vector<Range>& slots) {
        std::vector<ParagraphFragment> joined;
        for (auto part : fragments) {
            const auto first = groupAt(slots, part.source.start);
            const bool adjacent = !joined.empty() && first && part.source.start == slots[first].start &&
                joined.back().source.end == slots[first - 1].end;
            const bool overlaps = !joined.empty() && joined.back().source.end >= part.source.start;
            if ((adjacent || overlaps) && !part.rectangle && !joined.back().rectangle) {
                if (joined.back().source.end <= part.source.end) {
                    joined.back().source.end = part.source.end;
                    joined.back().endsInside = part.endsInside;
                }
            } else joined.push_back(part);
        }
        return joined;
    };
    pieces = coalesce(std::move(pieces), baseSlots);
    const auto index = step < 0 ? pieces.size() - 1 : 0;
    auto from = index;
    auto through = index + 1;
    if (pieces[index].rectangle) {
        while (from && pieces[from - 1].rectangle == pieces[index].rectangle) --from;
        while (through < pieces.size() && pieces[through].rectangle == pieces[index].rectangle) ++through;
    }
    std::size_t first, last;
    std::optional<std::size_t> neighbor;
    bool join = false;
    for (;;) {
        first = groupAt(slots, pieces[from].source.start);
        last = groupAt(slots, pieces[through - 1].source.end - 1);
        neighbor = step < 0 && from ? std::optional{from - 1} :
            step > 0 && through < pieces.size() ? std::optional{through} : std::nullopt;
        const bool touching = neighbor && (step < 0 ?
            groupAt(slots, pieces[*neighbor].source.end - 1) + 1 >= first :
            groupAt(slots, pieces[*neighbor].source.start) <= last + 1);
        if (!touching) break;
        const auto& left = step < 0 ? pieces[*neighbor] : pieces[through - 1];
        const auto& right = step < 0 ? pieces[from] : pieces[*neighbor];
        join = settings_.workflow.combinePartial && !left.rectangle && !right.rectangle &&
            left.endsInside && right.startsInside;
        if (join) break;
        const auto rectangle = pieces[*neighbor].rectangle;
        if (step < 0) {
            --from;
            while (rectangle && from && pieces[from - 1].rectangle == rectangle) --from;
        } else {
            ++through;
            while (rectangle && through < pieces.size() && pieces[through].rectangle == rectangle) ++through;
        }
    }
    const auto moving = std::span(pieces).subspan(from, through - from);
    std::optional<Offset> target;
    const auto crossesFold = [&](Range slot) {
        return std::any_of(collapsed.begin(), collapsed.end(), [&](Range fold) {
            return slot.start < fold.end && fold.start < slot.end;
        });
    };
    if (join) target = step < 0 ? pieces[*neighbor].source.end : pieces[*neighbor].source.start;
    else if (step < 0 && first && crossesFold(slots[first - 1])) {
        const auto paragraph = groupAt(structure.paragraphs, slots[first - 1].start);
        target = paragraph ? structure.paragraphs[paragraph - 1].end : 0;
    } else if (step > 0 && last + 1 < slots.size() && crossesFold(slots[last + 1])) {
        target = slots[last + 1].end;
    } else if (level == 1) {
        target = document_.paragraphStepTarget(groupAt(structure.paragraphs, slots[first].start),
            groupAt(structure.paragraphs, slots[last].end - 1), step);
    } else if (step < 0 && first) target = first > 1 ? slots[first - 2].end : slots[first - 1].start;
    else if (step > 0 && last + 1 < slots.size()) target = slots[last + 1].end;
    if (!target) return;

    auto move = document_.previewSplice(moving, *target, level > 1, settings_.workflow.combinePartial,
        settings_.workflow.smartMerge, join && step < 0, join && step > 0,
        settings_.workflow.mergeHyphenatedBreaks);
    if (!move) return;
    auto inserted = move->selectionRanges.front();
    std::vector<ParagraphFragment> retained;
    for (std::size_t n = 0; n < pieces.size(); ++n) {
        if (from <= n && n < through) continue;
        auto piece = pieces[n];
        const auto source = piece.source;
        piece.source.start = move->map(source.start);
        piece.source.end = piece.source.start + source.length();
        if (join && n == *neighbor) {
            if (step < 0) inserted.start = std::min(inserted.start, piece.source.start);
            else inserted.end = std::max(inserted.end, move->map(source.end - 1) + 1);
        } else retained.push_back(piece);
    }
    const bool startsInside = join && step < 0 ? pieces[*neighbor].startsInside : moving.front().startsInside;
    const bool endsInside = join && step > 0 ? pieces[*neighbor].endsInside : moving.back().endsInside;
    retained.push_back({inserted, startsInside, endsInside, moving.front().rectangle});
    std::sort(retained.begin(), retained.end(),
        [](const auto& a, const auto& b) { return a.source.start < b.source.start; });
    move->snapshot.selection = inserted;
    commitMove(std::move(*move), moving);
    clearMultipleSelection();
    const auto& updated = document_.structure();
    steppedFragments_ = coalesce(std::move(retained), level > 1 ? updated.groups(level) : updated.paragraphs);
    if (steppedFragments_.size() == 1) document_.select(steppedFragments_.front().source);
    else
        for (const auto& part : steppedFragments_) selectedRanges_.push_back(part.source);
    keyboardMoveLevel_ = level;
    selectionBackward_ = false;
    const bool disjoint = selectedRanges_.size() > 1;
    synchronize(!disjoint);
    if (disjoint) {
        const auto top = caretAt(inserted.start);
        const int room = scale(10);
        if (top.y < canvasTop() + room || top.y + plainLine_ > canvasHeight_ - room)
            scrollTo(false, viewportScroll_.y + top.y - canvasTop() - room);
        if (GetActiveWindow() == window_) SetFocus(edit_);
    }
    updateTitle();
}

void Editor::commitMove(MovePreview move, std::span<const ParagraphFragment> pieces) {
    document_.rememberView(historyView());
    const auto selection = document_.selection();
    if (move.map(selection.start) > move.map(selection.end)) selectionBackward_ = !selectionBackward_;
    for (auto& fold : folded_) {
        fold.end = move.map(fold.end - 1) + 1;
        fold.key.start = move.map(fold.key.start);
    }
    std::erase_if(folded_, [](const CollapsedSection& fold) { return fold.key.start >= fold.end; });
    clearSectionCycle();
    document_.applyMove(std::move(move.snapshot), move, pieces);
    typing_ = false;
}

void Editor::copy(bool cut, std::optional<Range> section) {
    if (!section) captureSelection();
    if (!section && !hasSelection()) return;
    auto ranges = section ? std::vector{*section} : selectionRanges();
    if (!writeSelectionClipboard(ranges, !section) || !cut) return;
    if (section) {
        clearMultipleSelection();
        replace(*section, {});
    } else replaceSelected({});
}

void Editor::paste(std::optional<Range> section, bool oneLine) {
    if (!section) captureSelection();
    if (!OpenClipboard(window_)) return;
    std::wstring value;
    if (const auto memory = GetClipboardData(CF_UNICODETEXT)) {
        if (const auto data = static_cast<const wchar_t*>(GlobalLock(memory))) {
            const auto units = GlobalSize(memory) / sizeof(wchar_t);
            value.assign(data, std::find(data, data + units, L'\0'));
            GlobalUnlock(memory);
        }
    }
    CloseClipboard();
    value = oneLine ? inlinePaste(value) : normalize(value);
    if (value.empty()) return;
    if (section) {
        clearMultipleSelection();
        replace(*section, value);
    } else replaceSelected(value);
}

bool Editor::run(Action action) {
    if (busy()) return false;
    try {
        if (action != Action::pastePlace) cancelPlacementClipboard();
        if (placement_ && (action == Action::cut || action == Action::erase)) {
            abandonDestination(action == Action::cut);
            return true;
        }
        if (action != Action::view && !resolvePlacement()) return true;
        switch (action) {
        case Action::newFile: if (confirmClose()) reset(); break;
        case Action::newWindow: {
            const auto program = programPath();
            if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", program.c_str(), nullptr,
                program.parent_path().c_str(), SW_SHOWNORMAL)) <= 32)
                throw std::runtime_error("Could not open a new CleanSlate window.");
            break;
        }
        case Action::revert:
            if (!path_.empty() && document_.dirty() &&
                MessageBoxW(window_, L"Revert this document to its last saved text?", L"CleanSlate",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES) {
                const auto offset = std::min(document_.selection().start, document_.savedText().size());
                auto before = historyView();
                clearMultipleSelection();
                applyGridEdit({document_.savedText(), {offset, offset}}, true, std::move(before));
            }
            break;
        case Action::open:
            if (const auto selected = fileDialog(window_, false, {})) {
                if (confirmClose()) openFile(*selected);
            }
            break;
        case Action::save: return save(false);
        case Action::saveAs: return save(true);
        case Action::print: print(false); break;
        case Action::pdf: print(true); break;
        case Action::undo:
        case Action::redo: {
            auto view = historyView();
            if (action == Action::undo ? document_.undo(&view) : document_.redo(&view)) restoreHistory(std::move(view));
            break;
        }
        case Action::cut: copy(true); break;
        case Action::copy: copy(false); break;
        case Action::paste: paste(); break;
        case Action::pasteInline: paste(std::nullopt, true); break;
        case Action::pastePlace: startPlacement(); break;
        case Action::cutPlace: startCutPlacement(); break;
        case Action::erase: pageKey(VK_DELETE, 0); break;
        case Action::eraseCells:
            captureSelection();
            eraseSelectionCells(mergeRanges(selectionRanges()));
            break;
        case Action::indent: indent(true); break;
        case Action::outdent: indent(false); break;
        case Action::liquify: case Action::liquifyParagraphs: case Action::liquifyAll:
        case Action::bakeWrapping: case Action::bakeAll: case Action::rewrapAll:
            transformText(action);
            break;
        case Action::properties:
            if (!path_.empty()) {
                SHELLEXECUTEINFOW properties{};
                properties.cbSize = sizeof(properties);
                properties.fMask = SEE_MASK_INVOKEIDLIST;
                properties.hwnd = window_;
                properties.lpVerb = L"properties";
                properties.lpFile = path_.c_str();
                properties.nShow = SW_SHOWNORMAL;
                if (!ShellExecuteExW(&properties)) throw std::runtime_error("Could not open file properties.");
            }
            break;
        case Action::selectAll: {
            auto before = historyView();
            select({0, document_.text().size()}, false);
            recordSelection(std::move(before));
            break;
        }
        case Action::view: switchView(); break;
        case Action::structure: {
            const auto answer = DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_STRUCTURE), window_,
                structureProc, reinterpret_cast<LPARAM>(this));
            if (answer == IDC_MOVE_UP || answer == IDC_MOVE_DOWN) moveCurrent(answer == IDC_MOVE_UP ? -1 : 1, true);
            break;
        }
        case Action::moveUp: moveCurrent(-1); break;
        case Action::moveDown: moveCurrent(1); break;
        case Action::emDash:
        case Action::enDash:
        case Action::nbsp:
            captureSelection();
            {
                const std::wstring_view text = action == Action::emDash ? L"—" : action == Action::enDash ? L"–" : L"\u00a0";
                if (selectedRanges_.empty()) replace(overtypeSpan(document_.selection(), text), text);
                else replaceSelected(text);
            }
            break;
        case Action::settings: {
            const auto priorDefault = settings_.defaultClean;
            const auto priorAuto = settings_.cleanOnMaximize;
            if (DialogBoxParamW(instance_, MAKEINTRESOURCEW(IDD_SETTINGS), window_, settingsProc,
                reinterpret_cast<LPARAM>(this)) == IDOK) {
                document_.setStructureAnalysis(settings_.analysis);
                invalidateFolds();
                if (priorDefault != settings_.defaultClean || (maximized_ && priorAuto != settings_.cleanOnMaximize))
                    cleanMode_ = settings_.defaultClean || (maximized_ && settings_.cleanOnMaximize);
                applyThemePreference();
                saveSettings();
                layout();
                refreshChrome();
                synchronize(false);
            }
            break;
        }
        case Action::find: openTool(Tool::find); break;
        case Action::replaceMatches: openTool(Tool::find, true); break;
        case Action::insertSymbol: openTool(Tool::symbols); break;
        case Action::close: SendMessageW(window_, WM_CLOSE, 0, 0); break;
        case Action::count: return false;
        }
    } catch (const std::exception& error) {
        showError(window_, L"CleanSlate", error);
        return false;
    }
    return true;
}

namespace {
struct SettingsDraft {
    Editor* editor;
    std::vector<AnalysisPreset> presets;
    StructureAnalysis unsaved;
    bool filling{};
    ToolbarSettings toolbar;
    int toolDrag{-1};
    int toolOver{-1};
};

void reorderToolbar(HWND list, SettingsDraft& draft, int from, int to) {
    if (from == to) return;
    auto& order = draft.toolbar.order;
    const auto item = order[from];
    if (from < to) std::move(order.begin() + from + 1, order.begin() + to + 1, order.begin() + from);
    else if (from > to) std::move_backward(order.begin() + to, order.begin() + from, order.begin() + from + 1);
    order[to] = item;
    SendMessageW(list, LB_DELETESTRING, from, 0);
    SendMessageW(list, LB_INSERTSTRING, to, reinterpret_cast<LPARAM>(toolNames[index(item)]));
}

LRESULT CALLBACK toolbarListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    auto& draft = *reinterpret_cast<SettingsDraft*>(data);
    const auto rowAt = [&](LPARAM point) -> int {
        const auto hit = SendMessageW(list, LB_ITEMFROMPOINT, 0, point);
        const int row = LOWORD(hit);
        RECT bounds{};
        const POINT local{GET_X_LPARAM(point), GET_Y_LPARAM(point)};
        if (HIWORD(hit) || row >= static_cast<int>(toolCount) ||
            SendMessageW(list, LB_GETITEMRECT, row, reinterpret_cast<LPARAM>(&bounds)) == LB_ERR || !PtInRect(&bounds, local))
            return -1;
        return row;
    };
    if (message == WM_LBUTTONDOWN) {
        const auto row = rowAt(lParam);
        if (row >= 0) {
            SetFocus(list);
            SendMessageW(list, LB_SETCURSEL, row, 0);
            const int x = GET_X_LPARAM(lParam);
            const int pad = MulDiv(27, GetDpiForWindow(list), 96);
            if (x < pad) {
                draft.toolDrag = draft.toolOver = row;
                SetCapture(list);
            } else if (x < pad * 2) {
                auto& visible = draft.toolbar.visible[index(draft.toolbar.order[row])];
                visible = !visible;
            }
            InvalidateRect(list, nullptr, FALSE);
            return 0;
        }
    }
    if (draft.toolDrag >= 0 && message == WM_MOUSEMOVE) {
        const auto row = rowAt(lParam);
        if (draft.toolOver != row) {
            draft.toolOver = row;
            InvalidateRect(list, nullptr, FALSE);
        }
        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
        return 0;
    }
    if (draft.toolDrag >= 0 && message == WM_LBUTTONUP) {
        const auto row = rowAt(lParam);
        if (row >= 0) {
            reorderToolbar(list, draft, draft.toolDrag, row);
            SendMessageW(list, LB_SETCURSEL, row, 0);
        }
        draft.toolDrag = draft.toolOver = -1;
        ReleaseCapture();
        InvalidateRect(list, nullptr, FALSE);
        return 0;
    }
    if (message == WM_CAPTURECHANGED) {
        draft.toolDrag = draft.toolOver = -1;
        InvalidateRect(list, nullptr, FALSE);
    }
    if (message == WM_KEYDOWN) {
        const auto item = SendMessageW(list, LB_GETCURSEL, 0, 0);
        if (item >= 0 && item < static_cast<LRESULT>(toolCount)) {
            const auto row = static_cast<int>(item);
            if (wParam == VK_SPACE) {
                auto& visible = draft.toolbar.visible[index(draft.toolbar.order[row])];
                visible = !visible;
                InvalidateRect(list, nullptr, FALSE);
                return 0;
            }
            if ((wParam == VK_UP || wParam == VK_DOWN) && (GetKeyState(VK_CONTROL) & 0x8000)) {
                const auto next = std::clamp(row + (wParam == VK_UP ? -1 : 1), 0, static_cast<int>(toolCount) - 1);
                reorderToolbar(list, draft, row, next);
                SendMessageW(list, LB_SETCURSEL, next, 0);
                InvalidateRect(list, nullptr, FALSE);
                return 0;
            }
        }
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(list, toolbarListProc, id);
    return DefSubclassProc(list, message, wParam, lParam);
}

void initializeToolbarSettings(HWND dialog, SettingsDraft& draft) {
    const auto placement = GetDlgItem(dialog, IDC_TOOLBAR_POSITION);
    for (const auto text : {L"Follow wrapping line", L"Workspace edge"})
        SendMessageW(placement, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    SendMessageW(placement, CB_SETCURSEL, static_cast<WPARAM>(draft.toolbar.position), 0);
    CheckDlgButton(dialog, IDC_TOOLBAR_OUTLINES, draft.toolbar.outlined ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_TOOLBAR_HEADERS, draft.toolbar.headers ? BST_CHECKED : BST_UNCHECKED);
    const auto list = GetDlgItem(dialog, IDC_TOOLBAR_LIST);
    SendMessageW(list, LB_SETITEMHEIGHT, 0, MulDiv(34, GetDpiForWindow(dialog), 96));
    for (const auto tool : draft.toolbar.order)
        SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(toolNames[index(tool)]));
    SendMessageW(list, LB_SETCURSEL, 0, 0);
    SetWindowSubclass(list, toolbarListProc, 1, reinterpret_cast<DWORD_PTR>(&draft));
}

void drawToolbarSettings(const DRAWITEMSTRUCT& item, const SettingsDraft& draft) {
    if (item.itemID >= toolCount) return;
    const auto tool = draft.toolbar.order[item.itemID];
    const auto box = item.rcItem;
    const auto dpi = GetDpiForWindow(item.hwndItem);
    const auto unit = [&](int px) { return MulDiv(px, dpi, 96); };
    const bool hot = (item.itemState & ODS_SELECTED) != 0;
    fill(item.hDC, box, GetSysColor(hot ? COLOR_HIGHLIGHT : COLOR_WINDOW));
    const auto ink = GetSysColor(hot ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT);
    const int mid = (box.top + box.bottom) / 2;
    for (int row = -1; row <= 1; ++row)
        for (int col = 0; col < 2; ++col) {
            const int x = box.left + unit(9 + col * 4);
            const int y = mid + unit(row * 4);
            fill(item.hDC, {x, y, x + unit(2), y + unit(2)}, ink);
        }
    RECT check{box.left + unit(30), mid - unit(7), box.left + unit(44), mid + unit(7)};
    DrawFrameControl(item.hDC, &check, DFC_BUTTON, DFCS_BUTTONCHECK |
        (draft.toolbar.visible[index(tool)] ? DFCS_CHECKED : 0));
    RECT label{box.left + unit(57), box.top, box.right - unit(8), box.bottom};
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, ink);
    DrawTextW(item.hDC, toolNames[index(tool)], -1, &label, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    if (draft.toolOver == static_cast<int>(item.itemID) && draft.toolOver != draft.toolDrag)
        stroke(item.hDC, GetSysColor(COLOR_HOTLIGHT), box.left, box.top, box.right, box.top);
    if (item.itemState & ODS_FOCUS) DrawFocusRect(item.hDC, &item.rcItem);
}

INT_PTR CALLBACK presetNameProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto name = reinterpret_cast<std::wstring*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LPARAM>(name));
        SetDlgItemTextW(dialog, IDC_PRESET_NAME, name->c_str());
        SendDlgItemMessageW(dialog, IDC_PRESET_NAME, EM_SETLIMITTEXT, 80, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wParam) == IDCANCEL) EndDialog(dialog, IDCANCEL);
    else if (LOWORD(wParam) == IDOK) {
        wchar_t value[81]{};
        GetDlgItemTextW(dialog, IDC_PRESET_NAME, value, 81);
        std::wstring name(value);
        const auto first = name.find_first_not_of(L" \t");
        if (first == std::wstring::npos) return TRUE;
        name = name.substr(first, name.find_last_not_of(L" \t") - first + 1);
        if (CompareStringOrdinal(name.c_str(), -1, L"(custom)", -1, TRUE) == CSTR_EQUAL) {
            MessageBoxW(dialog, L"Choose a different name for the preset.", L"Preset name", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        *reinterpret_cast<std::wstring*>(GetWindowLongPtrW(dialog, DWLP_USER)) = std::move(name);
        EndDialog(dialog, IDOK);
    } else return FALSE;
    return TRUE;
}

void updatePresetButtons(HWND dialog, const SettingsDraft& draft) {
    const auto index = SendDlgItemMessageW(dialog, IDC_ANALYSIS_PRESET, CB_GETCURSEL, 0, 0);
    const bool saved = index > 0 && static_cast<std::size_t>(index) < draft.presets.size();
    EnableWindow(GetDlgItem(dialog, IDC_RENAME_PRESET), saved);
    EnableWindow(GetDlgItem(dialog, IDC_REMOVE_PRESET), saved);
}

void fillPresets(HWND dialog, const SettingsDraft& draft, std::size_t selected) {
    const auto field = GetDlgItem(dialog, IDC_ANALYSIS_PRESET);
    SendMessageW(field, CB_RESETCONTENT, 0, 0);
    for (const auto& preset : draft.presets)
        SendMessageW(field, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(preset.name.c_str()));
    SendMessageW(field, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"(custom)"));
    SendMessageW(field, CB_SETCURSEL, selected, 0);
    updatePresetButtons(dialog, draft);
}

int factorControl(std::size_t factor, bool multiplier) {
    if (factor == static_cast<std::size_t>(StructureFactor::openingNumber))
        return multiplier ? IDC_NUMBER_MULTIPLIER : IDC_OPENING_NUMBER;
    if (factor == static_cast<std::size_t>(StructureFactor::followingBlanks))
        return multiplier ? IDC_FOLLOWING_MULTIPLIER : IDC_FOLLOWING_EMPTY;
    return (multiplier ? IDC_MULTIPLIER_FIRST : IDC_FACTOR_FIRST) + static_cast<int>(factor);
}

constexpr int blankCapControls[]{IDC_PRECEDING_CAP, IDC_FOLLOWING_CAP};
constexpr int blankCapToggles[]{IDC_PRECEDING_CAP_ENABLED, IDC_FOLLOWING_CAP_ENABLED};

int decimalControl(std::size_t field) {
    return field < structureFactorCount ? factorControl(field, true) : blankCapControls[field - structureFactorCount];
}

void showAnalysis(HWND page, const StructureAnalysis& rules) {
    for (std::size_t n = 0; n < structureFactorCount; ++n) {
        CheckDlgButton(page, factorControl(n, false), rules.enabled[n] ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextW(page, factorControl(n, true), formatTenths(rules.multipliers[n]).c_str());
    }
    for (std::size_t n = 0; n < rules.blankCaps.size(); ++n) {
        CheckDlgButton(page, blankCapToggles[n], rules.blankCapEnabled[n] ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemTextW(page, blankCapControls[n], formatTenths(rules.blankCaps[n]).c_str());
    }
    SetDlgItemInt(page, IDC_UPPERCASE_PERCENT, rules.uppercasePercent, FALSE);
    SetDlgItemInt(page, IDC_SHORT_WORDS, rules.shortWords, FALSE);
    SetDlgItemInt(page, IDC_NUMBER_CHARACTERS, rules.numberCharacters, FALSE);
    SetDlgItemInt(page, IDC_FIRST_BONUS, rules.firstBonus, FALSE);
    SetDlgItemInt(page, IDC_ORDER_SIZE, rules.orderSize, FALSE);
    SetDlgItemInt(page, IDC_ORDER_CAP, rules.cap, FALSE);
    CheckDlgButton(page, IDC_CAP_ENABLED, rules.capEnabled ? BST_CHECKED : BST_UNCHECKED);
}

std::optional<StructureAnalysis> readAnalysis(HWND page, int& invalid) {
    StructureAnalysis result;
    const auto number = [&](int id, unsigned low, unsigned high) {
        BOOL valid = FALSE;
        const auto value = GetDlgItemInt(page, id, &valid, FALSE);
        if (!invalid && (!valid || value < low || value > high)) invalid = id;
        return value;
    };
    const auto decimal = [&](int field, bool positive) {
        wchar_t value[32]{};
        GetDlgItemTextW(page, field, value, static_cast<int>(std::size(value)));
        const auto parsed = parseMultiplier(value);
        if (!invalid && (!parsed || (positive && *parsed <= 0))) invalid = field;
        return parsed.value_or(0);
    };
    for (std::size_t n = 0; n < structureFactorCount; ++n) {
        result.enabled[n] = IsDlgButtonChecked(page, factorControl(n, false)) == BST_CHECKED;
        result.multipliers[n] = decimal(factorControl(n, true), false);
    }
    for (std::size_t n = 0; n < result.blankCaps.size(); ++n) {
        result.blankCapEnabled[n] = IsDlgButtonChecked(page, blankCapToggles[n]) == BST_CHECKED;
        result.blankCaps[n] = decimal(blankCapControls[n], true);
    }
    result.uppercasePercent = number(IDC_UPPERCASE_PERCENT, 0, 100);
    result.shortWords = number(IDC_SHORT_WORDS, 1, 1000);
    result.numberCharacters = number(IDC_NUMBER_CHARACTERS, 1, 1000);
    result.firstBonus = number(IDC_FIRST_BONUS, 0, 1000);
    result.orderSize = number(IDC_ORDER_SIZE, 1, 1000);
    result.cap = number(IDC_ORDER_CAP, 1, 1000);
    result.capEnabled = IsDlgButtonChecked(page, IDC_CAP_ENABLED) == BST_CHECKED;
    return invalid ? std::nullopt : std::optional{result};
}

void initializeBehavior(HWND dialog, const Settings& settings, SettingsDraft& draft) {
    draft.filling = true;
    const auto chosen = std::find_if(draft.presets.begin(), draft.presets.end(), [&](const AnalysisPreset& preset) {
        return preset.name == settings.analysisPreset && preset.rules == settings.analysis;
    });
    fillPresets(dialog, draft, static_cast<std::size_t>(chosen - draft.presets.begin()));
    showAnalysis(dialog, settings.analysis);
    CheckDlgButton(dialog, IDC_COMBINE_PARTIAL, settings.workflow.combinePartial ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_SMART_MERGE, settings.workflow.smartMerge ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_MIN_WINDOWED_MARGIN, settings.minimumWindowedMargin ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_SELECT_PARENT, settings.workflow.selectParentOnDoubleClick ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_MERGE_HYPHENATED, settings.workflow.mergeHyphenatedBreaks ? BST_CHECKED : BST_UNCHECKED);
    EnableWindow(GetDlgItem(dialog, IDC_MERGE_HYPHENATED), settings.workflow.smartMerge);
    CheckDlgButton(dialog, IDC_HIDDEN_BLOCK, settings.workflow.hiddenBlock ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_HIDDEN_INFO, settings.workflow.hiddenInfo ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_EDITED_PARAGRAPHS, settings.workflow.changedParagraphs ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_HIERARCHY_SCORE, static_cast<UINT>(settings.hierarchyScore));
    CheckDlgButton(dialog, IDC_PLAIN_PAGE_BREAKS, settings.plainPageBreaks ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(dialog, IDC_FORMATTING_SIGNS, static_cast<UINT>(settings.formattingSigns));
    const auto space = GetDlgItem(dialog, IDC_SOFT_BREAK_SPACE);
    for (const auto label : {L"Non-breaking space", L"Zero-width space", L"Regular space"})
        SendMessageW(space, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
    SendMessageW(space, CB_SETCURSEL, static_cast<WPARAM>(settings.softBreakSpace), 0);
    SetDlgItemInt(dialog, IDC_DRAG_COLLAPSE, settings.workflow.dragCollapsePercent, FALSE);
    draft.filling = false;
}

void displaySettingsPage(HWND dialog, int page) {
    for (auto child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        const auto id = GetDlgCtrlID(child);
        if (id == IDC_SETTINGS_TAB || id == IDOK || id == IDCANCEL) continue;
        const bool behavior = (id >= IDC_ANALYSIS_PRESET && id <= IDC_MERGE_HYPHENATED) ||
            (id >= IDC_DOC_STATIC_FIRST && id <= IDC_DOC_STATIC_LAST) || (id >= IDC_DOC_SPIN_FIRST && id < IDC_DOC_SPIN_FIRST + 24);
        const auto firstToolKey = IDC_KEYS_FIRST + static_cast<int>(index(Action::find));
        const auto endToolKey = IDC_KEYS_FIRST + static_cast<int>(actionCount);
        const bool toolbar = (id >= IDC_TOOLBAR_POSITION && id <= IDC_TOOLBAR_HEADERS) ||
            (id >= IDC_TOOLBAR_KEY_LABEL_FIRST && id < IDC_TOOLBAR_KEY_LABEL_FIRST + endToolKey - firstToolKey) ||
            (id >= firstToolKey && id < endToolKey);
        ShowWindow(child, page == (toolbar ? 2 : behavior ? 1 : 0) ? SW_SHOWNA : SW_HIDE);
    }
}
} // namespace

INT_PTR CALLBACK Editor::settingsProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto editor = reinterpret_cast<Editor*>(lParam);
        auto draft = std::make_unique<SettingsDraft>(SettingsDraft{editor, editor->settings_.analysisPresets,
            editor->settings_.analysis, true, editor->settings_.toolbar});
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LPARAM>(draft.get()));
        const auto tab = GetDlgItem(dialog, IDC_SETTINGS_TAB);
        TCITEMW item{};
        item.mask = TCIF_TEXT;
        item.pszText = const_cast<wchar_t*>(L"General");
        TabCtrl_InsertItem(tab, 0, &item);
        item.pszText = const_cast<wchar_t*>(L"Document behavior");
        TabCtrl_InsertItem(tab, 1, &item);
        item.pszText = const_cast<wchar_t*>(L"Toolbar");
        TabCtrl_InsertItem(tab, 2, &item);
        initializeToolbarSettings(dialog, *draft);
        const auto chooser = GetDlgItem(dialog, IDC_HEADER);
        SendMessageW(chooser, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fade In (gradual)"));
        SendMessageW(chooser, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Fade"));
        SendMessageW(chooser, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Slide"));
        SendMessageW(chooser, CB_SETCURSEL, static_cast<WPARAM>(editor->settings_.headerAnimation), 0);
        const auto theme = GetDlgItem(dialog, IDC_THEME);
        for (const auto name : {L"Light", L"Dark", L"Use system theme"})
            SendMessageW(theme, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        SendMessageW(theme, CB_SETCURSEL, editor->settings_.systemTheme ? 2 : editor->settings_.dark ? 1 : 0, 0);
        CheckDlgButton(dialog, IDC_WRAP, editor->settings_.wrap ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_SHOW_HANDLES, editor->settings_.showHandles ? BST_CHECKED : BST_UNCHECKED);
        SetDlgItemInt(dialog, IDC_WRAP_PADDING, editor->settings_.wrapPadding, FALSE);
        SetDlgItemInt(dialog, IDC_PAGE_PADDING, editor->settings_.pagePadding, FALSE);
        SetDlgItemInt(dialog, IDC_FADE_RADIUS, editor->settings_.fadeRadius, FALSE);
        const auto decimal = [&](int field, double value) {
            auto text = std::to_wstring(value);
            text.erase(text.find_last_not_of(L'0') + 1);
            if (text.back() == L'.') text.pop_back();
            SetDlgItemTextW(dialog, field, text.c_str());
        };
        decimal(IDC_CHROME_DELAY, editor->settings_.chromeDelayMs / 1000.0);
        decimal(IDC_CHROME_FADE, editor->settings_.chromeFadeMs / 1000.0);
        decimal(IDC_CHROME_OPACITY, editor->settings_.chromeOpacityPercent / 100.0);
        const auto& busy = editor->settings_.busyCursor;
        SetDlgItemInt(dialog, IDC_BUSY_SIZE, busy.size, TRUE);
        decimal(IDC_BUSY_PERIOD, busy.periodMs / 1000.0);
        SetDlgItemInt(dialog, IDC_BUSY_X, busy.x, TRUE);
        SetDlgItemInt(dialog, IDC_BUSY_Y, busy.y, TRUE);
        CheckDlgButton(dialog, IDC_HIDE_HEADER, editor->settings_.hideHeader ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_HIDE_STATUS, editor->settings_.hideStatus ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_CLEAN_MAXIMIZE, editor->settings_.cleanOnMaximize ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_DEFAULT_CLEAN, editor->settings_.defaultClean ? BST_CHECKED : BST_UNCHECKED);
        for (std::size_t i = 0; i < selectionCount; ++i)
            CheckDlgButton(dialog, IDC_COUNT_CHARACTERS + static_cast<int>(i),
                static_cast<UINT>(editor->settings_.selectionCounts[i]));
        int row = 47;
        auto previous = GetDlgItem(dialog, IDC_COUNT_PAGES);
        for (std::size_t i = 0; i < commands.size(); ++i) {
            if (!commands[i].configurable) continue;
            const auto name = chordName(editor->settings_.keys[i]);
            const bool toolbar = i >= index(Action::find);
            const int toolRow = toolbar ? static_cast<int>(i - index(Action::find)) : 0;
            const auto y = toolbar ? 262 + 15 * toolRow : row;
            addDialogControl(dialog, L"STATIC", commands[i].label, SS_LEFT,
                dialogRect(dialog, toolbar ? 25 : 205, y + 2, 102, 11),
                toolbar ? IDC_TOOLBAR_KEY_LABEL_FIRST + toolRow : -1);
            const auto field = addDialogControl(dialog, L"EDIT", name.c_str(), WS_TABSTOP | ES_AUTOHSCROLL,
                dialogRect(dialog, toolbar ? 137 : 309, y, 70, 13), IDC_KEYS_FIRST + static_cast<int>(i), WS_EX_CLIENTEDGE);
            SendMessageW(field, EM_SETLIMITTEXT, 48, 0);
            SetWindowPos(field, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            previous = field;
            if (!toolbar) row += 13;
        }
        const auto offset = dialogRect(dialog, 0, 20, 1, 1).top;
        for (auto child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            const auto id = GetDlgCtrlID(child);
            if (id == IDC_SETTINGS_TAB || id == IDOK || id == IDCANCEL) continue;
            RECT rect{};
            GetWindowRect(child, &rect);
            POINT point{rect.left, rect.top};
            ScreenToClient(dialog, &point);
            SetWindowPos(child, nullptr, point.x, point.y + offset, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        auto addSpin = [&](int id, int field, int low, int high, bool decimal = false) {
            const auto buddy = GetDlgItem(dialog, field);
            const auto spin = CreateWindowExW(0, UPDOWN_CLASSW, nullptr, WS_CHILD | WS_VISIBLE |
                UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS | (decimal ? 0 : UDS_SETBUDDYINT),
                0, 0, 0, 0, dialog, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), editor->instance_, nullptr);
            if (!spin) return;
            const auto value = GetDlgItemInt(dialog, field, nullptr, TRUE);
            SendMessageW(spin, UDM_SETBUDDY, reinterpret_cast<WPARAM>(buddy), 0);
            SendMessageW(spin, UDM_SETRANGE32, low, high);
            SendMessageW(spin, UDM_SETPOS32, 0, value);
        };
        auto generalSpin = IDC_GENERAL_SPIN_FIRST;
        for (const auto& [field, low, high] : {std::tuple{IDC_WRAP_PADDING, 0, 96}, std::tuple{IDC_PAGE_PADDING, 4, 96},
            std::tuple{IDC_FADE_RADIUS, minFadeRadius, maxFadeRadius}, std::tuple{IDC_BUSY_SIZE, 8, 48},
            std::tuple{IDC_BUSY_X, -48, 72}, std::tuple{IDC_BUSY_Y, -48, 72}})
            addSpin(generalSpin++, field, low, high);
        initializeBehavior(dialog, editor->settings_, *draft);
        draft->filling = true;
        auto documentSpin = IDC_DOC_SPIN_FIRST;
        for (std::size_t factor = 0; factor < structureFactorCount; ++factor)
            addSpin(documentSpin++, factorControl(factor, true), -maxMultiplierTenths, maxMultiplierTenths, true);
        for (const auto field : blankCapControls)
            addSpin(documentSpin++, field, 1, maxMultiplierTenths, true);
        for (const auto& [field, low, high] : {std::tuple{IDC_UPPERCASE_PERCENT, 0, 100}, std::tuple{IDC_SHORT_WORDS, 1, 1000},
            std::tuple{IDC_FIRST_BONUS, 0, 1000}, std::tuple{IDC_ORDER_SIZE, 1, 1000},
            std::tuple{IDC_ORDER_CAP, 1, 1000}, std::tuple{IDC_DRAG_COLLAPSE, 1, 100},
            std::tuple{IDC_NUMBER_CHARACTERS, 1, 1000}})
            addSpin(documentSpin++, field, low, high);
        draft->filling = false;
        displaySettingsPage(dialog, 0);
        draft.release();
        return TRUE;
    }
    const auto draft = reinterpret_cast<SettingsDraft*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(dialog, DWLP_USER, 0);
        delete draft;
        return FALSE;
    }
    const auto editor = draft->editor;
    if (message == WM_DRAWITEM && wParam == IDC_TOOLBAR_LIST) {
        drawToolbarSettings(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam), *draft);
        return TRUE;
    }
    if (message == WM_NOTIFY && reinterpret_cast<const NMHDR*>(lParam)->code == TCN_SELCHANGE) {
        displaySettingsPage(dialog, TabCtrl_GetCurSel(GetDlgItem(dialog, IDC_SETTINGS_TAB)));
        return TRUE;
    }
    if (message == WM_NOTIFY) {
        const auto* notification = reinterpret_cast<const NMHDR*>(lParam);
        if (notification->code == UDN_DELTAPOS && notification->idFrom >= IDC_DOC_SPIN_FIRST &&
            notification->idFrom < IDC_DOC_SPIN_FIRST + structureFactorCount + std::size(blankCapControls)) {
            const auto index = notification->idFrom - IDC_DOC_SPIN_FIRST;
            const auto field = decimalControl(index);
            wchar_t value[32]{};
            GetDlgItemTextW(dialog, field, value, static_cast<int>(std::size(value)));
            const auto delta = reinterpret_cast<const NMUPDOWN*>(lParam)->iDelta;
            const auto low = index < structureFactorCount ? -maxMultiplierTenths : 1;
            const auto tenths = std::clamp(parseMultiplier(value).value_or(0) + delta, low, maxMultiplierTenths);
            SetDlgItemTextW(dialog, field, formatTenths(tenths).c_str());
            SetWindowLongPtrW(dialog, DWLP_MSGRESULT, 1);
            return TRUE;
        }
    }
    if (message != WM_COMMAND) return FALSE;
    const auto id = LOWORD(wParam);
    if (!draft->filling && id == IDC_ANALYSIS_PRESET && HIWORD(wParam) == CBN_SELCHANGE) {
        const auto index = static_cast<std::size_t>(SendDlgItemMessageW(dialog, id, CB_GETCURSEL, 0, 0));
        draft->filling = true;
        showAnalysis(dialog, index < draft->presets.size() ? draft->presets[index].rules : draft->unsaved);
        draft->filling = false;
        updatePresetButtons(dialog, *draft);
        return TRUE;
    }
    if (id == IDC_SMART_MERGE && HIWORD(wParam) == BN_CLICKED)
        EnableWindow(GetDlgItem(dialog, IDC_MERGE_HYPHENATED), IsDlgButtonChecked(dialog, IDC_SMART_MERGE) == BST_CHECKED);
    if (!draft->filling && ((id >= IDC_FACTOR_FIRST && id <= IDC_CAP_ENABLED) ||
        id == IDC_OPENING_NUMBER || id == IDC_NUMBER_MULTIPLIER || id == IDC_NUMBER_CHARACTERS ||
        (id >= IDC_FOLLOWING_EMPTY && id <= IDC_FOLLOWING_CAP)) &&
        (HIWORD(wParam) == BN_CLICKED || HIWORD(wParam) == EN_CHANGE)) {
        int invalid = 0;
        if (const auto current = readAnalysis(dialog, invalid)) draft->unsaved = *current;
        SendDlgItemMessageW(dialog, IDC_ANALYSIS_PRESET, CB_SETCURSEL, draft->presets.size(), 0);
        updatePresetButtons(dialog, *draft);
        return TRUE;
    }
    if (id >= IDC_ADD_PRESET && id <= IDC_REMOVE_PRESET && HIWORD(wParam) == BN_CLICKED) {
        const auto selected = static_cast<std::size_t>(SendDlgItemMessageW(dialog, IDC_ANALYSIS_PRESET, CB_GETCURSEL, 0, 0));
        const auto named = selected < draft->presets.size();
        if (id != IDC_ADD_PRESET && (!named || !selected)) return TRUE;
        if (id == IDC_REMOVE_PRESET) {
            draft->unsaved = draft->presets[selected].rules;
            draft->presets.erase(draft->presets.begin() + selected);
            fillPresets(dialog, *draft, draft->presets.size());
            return TRUE;
        }
        int invalid = 0;
        const auto rules = readAnalysis(dialog, invalid);
        if (!rules) {
            MessageBoxW(dialog, L"Check the number range. Multipliers accept signed tenths. Blank-line caps must be positive.", L"Structure analysis", MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(dialog, invalid));
            return TRUE;
        }
        auto name = id == IDC_RENAME_PRESET ? draft->presets[selected].name : std::wstring{};
        if (DialogBoxParamW(editor->instance_, MAKEINTRESOURCEW(IDD_PRESET_NAME), dialog, presetNameProc,
            reinterpret_cast<LPARAM>(&name)) != IDOK) return TRUE;
        for (std::size_t n = 0; n < draft->presets.size(); ++n) {
            if (id == IDC_RENAME_PRESET && n == selected) continue;
            if (CompareStringOrdinal(draft->presets[n].name.c_str(), -1, name.c_str(), -1, TRUE) == CSTR_EQUAL) {
                MessageBoxW(dialog, L"A preset already uses this name.", L"Preset name", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
        }
        if (id == IDC_ADD_PRESET) draft->presets.push_back({std::move(name), *rules});
        else draft->presets[selected].name = std::move(name);
        fillPresets(dialog, *draft, id == IDC_ADD_PRESET ? draft->presets.size() - 1 : selected);
        return TRUE;
    }
    switch (id) {
    case IDCANCEL:
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    case IDC_RESET_KEYS:
        for (std::size_t i = 0; i < commands.size(); ++i) {
            if (commands[i].configurable) SetDlgItemTextW(dialog, IDC_KEYS_FIRST + static_cast<int>(i), chordName(commands[i].shortcut).c_str());
        }
        return TRUE;
    case IDOK: {
        auto changes = editor->settings_;
        changes.headerAnimation = static_cast<HeaderAnimation>(SendDlgItemMessageW(dialog, IDC_HEADER, CB_GETCURSEL, 0, 0));
        const auto theme = SendDlgItemMessageW(dialog, IDC_THEME, CB_GETCURSEL, 0, 0);
        changes.systemTheme = theme == 2;
        if (!changes.systemTheme) changes.dark = theme == 1;
        changes.wrap = IsDlgButtonChecked(dialog, IDC_WRAP) == BST_CHECKED;
        BOOL validWrapPadding = FALSE;
        const auto wrapPadding = GetDlgItemInt(dialog, IDC_WRAP_PADDING, &validWrapPadding, FALSE);
        if (!validWrapPadding || wrapPadding > 96) {
            MessageBoxW(dialog, L"Enter a wrap guide padding from 0 to 96.", L"Wrap guide padding", MB_ICONWARNING | MB_OK);
            SetFocus(GetDlgItem(dialog, IDC_WRAP_PADDING));
            return TRUE;
        }
        changes.wrapPadding = static_cast<int>(wrapPadding);
        changes.showHandles = IsDlgButtonChecked(dialog, IDC_SHOW_HANDLES) == BST_CHECKED;
        changes.hideHeader = IsDlgButtonChecked(dialog, IDC_HIDE_HEADER) == BST_CHECKED;
        changes.hideStatus = IsDlgButtonChecked(dialog, IDC_HIDE_STATUS) == BST_CHECKED;
        changes.cleanOnMaximize = IsDlgButtonChecked(dialog, IDC_CLEAN_MAXIMIZE) == BST_CHECKED;
        changes.defaultClean = IsDlgButtonChecked(dialog, IDC_DEFAULT_CLEAN) == BST_CHECKED;
        for (std::size_t i = 0; i < selectionCount; ++i)
            changes.selectionCounts[i] = static_cast<CountVisibility>(IsDlgButtonChecked(dialog, IDC_COUNT_CHARACTERS + static_cast<int>(i)));
        BOOL validRadius = FALSE;
        const auto radius = GetDlgItemInt(dialog, IDC_FADE_RADIUS, &validRadius, FALSE);
        if (!validRadius || radius < minFadeRadius || radius > maxFadeRadius) {
            MessageBoxW(dialog, L"Enter an interface fade-in radius from 12 to 240.", L"Interface fade-in radius", MB_ICONWARNING | MB_OK);
            SetFocus(GetDlgItem(dialog, IDC_FADE_RADIUS));
            return TRUE;
        }
        changes.fadeRadius = static_cast<int>(radius);
        const auto decimal = [&](int field, double low, double high, const wchar_t* prompt) -> std::optional<double> {
            wchar_t buffer[32]{};
            const auto length = GetDlgItemTextW(dialog, field, buffer, 32);
            std::replace(buffer, buffer + length, L',', L'.');
            wchar_t* end{};
            const auto value = std::wcstod(buffer, &end);
            if (end != buffer && *end == 0 && value >= low && value <= high) return value;
            MessageBoxW(dialog, prompt, L"Clean mode settings", MB_ICONWARNING | MB_OK);
            SetFocus(GetDlgItem(dialog, field));
            return std::nullopt;
        };
        const auto delay = decimal(IDC_CHROME_DELAY, 0.0, 3600.0, L"Enter a hide delay from 0 to 3600 seconds.");
        if (!delay) return TRUE;
        changes.chromeDelayMs = static_cast<int>(std::lround(*delay * 1000.0));
        const auto fade = decimal(IDC_CHROME_FADE, 0.0, 10.0, L"Enter a fade duration from 0 to 10 seconds.");
        if (!fade) return TRUE;
        changes.chromeFadeMs = static_cast<int>(std::lround(*fade * 1000.0));
        const auto opacity = decimal(IDC_CHROME_OPACITY, 0.1, 1.0, L"Enter an opacity from 0.1 to 1.0.");
        if (!opacity) return TRUE;
        changes.chromeOpacityPercent = static_cast<int>(std::lround(*opacity * 100.0));
        for (const auto& [field, value, low, high] : {
            std::tuple{IDC_BUSY_SIZE, &changes.busyCursor.size, 8, 48},
            std::tuple{IDC_BUSY_X, &changes.busyCursor.x, -48, 72},
            std::tuple{IDC_BUSY_Y, &changes.busyCursor.y, -48, 72}}) {
            BOOL parsed = FALSE;
            const auto number = static_cast<int>(GetDlgItemInt(dialog, field, &parsed, TRUE));
            if (!parsed || number < low || number > high) {
                const auto prompt = L"Enter a whole number from " + std::to_wstring(low) + L" to " + std::to_wstring(high) + L".";
                MessageBoxW(dialog, prompt.c_str(), L"Busy pointer", MB_ICONWARNING | MB_OK);
                SetFocus(GetDlgItem(dialog, field));
                return TRUE;
            }
            *value = number;
        }
        const auto turn = decimal(IDC_BUSY_PERIOD, 0.25, 12.0, L"Enter a rotation period from 0.25 to 12 seconds.");
        if (!turn) return TRUE;
        changes.busyCursor.periodMs = static_cast<int>(std::lround(*turn * 1000.0));
        BOOL validPadding = FALSE;
        const auto padding = GetDlgItemInt(dialog, IDC_PAGE_PADDING, &validPadding, FALSE);
        if (!validPadding || padding < 4 || padding > 96) {
            MessageBoxW(dialog, L"Enter a side padding from 4 to 96.", L"Page spread", MB_ICONWARNING | MB_OK);
            SetFocus(GetDlgItem(dialog, IDC_PAGE_PADDING));
            return TRUE;
        }
        changes.pagePadding = static_cast<int>(padding);
        std::set<std::pair<unsigned, UINT>> used;
        for (const UINT key : {VK_OEM_4, VK_OEM_6, static_cast<int>('0')}) {
            used.emplace(control, key);
            used.emplace(control | shift, key);
        }
        for (std::size_t i = 0; i < commands.size(); ++i) {
            if (!commands[i].configurable && changes.keys[i].key) used.emplace(changes.keys[i].modifiers, changes.keys[i].key);
        }
        for (std::size_t i = 0; i < commands.size(); ++i) {
            if (!commands[i].configurable) continue;
            const int id = IDC_KEYS_FIRST + static_cast<int>(i);
            wchar_t buffer[49]{};
            GetDlgItemTextW(dialog, id, buffer, 49);
            const auto parsed = parseChord(buffer);
            if (!parsed || (parsed->key && !used.emplace(parsed->modifiers, parsed->key).second)) {
                const auto reason = parsed ? L"This shortcut is already in use." : L"Enter a valid shortcut, such as Ctrl+Shift+S.";
                MessageBoxW(dialog, reason, commands[i].label, MB_ICONWARNING | MB_OK);
                SetFocus(GetDlgItem(dialog, id));
                return TRUE;
            }
            changes.keys[i] = *parsed;
        }
        int invalid = 0;
        const auto rules = readAnalysis(dialog, invalid);
        if (!rules) {
            TabCtrl_SetCurSel(GetDlgItem(dialog, IDC_SETTINGS_TAB), 1);
            displaySettingsPage(dialog, 1);
            MessageBoxW(dialog, L"Check the number range. Multipliers accept signed tenths. Blank-line caps must be positive.", L"Structure analysis", MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(dialog, invalid));
            return TRUE;
        }
        changes.analysis = *rules;
        changes.toolbar = draft->toolbar;
        changes.toolbar.outlined = IsDlgButtonChecked(dialog, IDC_TOOLBAR_OUTLINES) == BST_CHECKED;
        changes.toolbar.headers = IsDlgButtonChecked(dialog, IDC_TOOLBAR_HEADERS) == BST_CHECKED;
        changes.toolbar.position = SendDlgItemMessageW(dialog, IDC_TOOLBAR_POSITION, CB_GETCURSEL, 0, 0) == 1 ?
            ToolbarPosition::workspaceEdge : ToolbarPosition::followWrapping;
        changes.plainPageBreaks = IsDlgButtonChecked(dialog, IDC_PLAIN_PAGE_BREAKS) == BST_CHECKED;
        changes.formattingSigns = static_cast<CountVisibility>(IsDlgButtonChecked(dialog, IDC_FORMATTING_SIGNS));
        changes.softBreakSpace = static_cast<SoftBreakSpace>(SendDlgItemMessageW(dialog, IDC_SOFT_BREAK_SPACE, CB_GETCURSEL, 0, 0));
        changes.hierarchyScore = static_cast<CountVisibility>(IsDlgButtonChecked(dialog, IDC_HIERARCHY_SCORE));
        const auto selected = static_cast<std::size_t>(SendDlgItemMessageW(dialog, IDC_ANALYSIS_PRESET, CB_GETCURSEL, 0, 0));
        changes.analysisPresets = draft->presets;
        changes.analysisPreset = selected < draft->presets.size() ? draft->presets[selected].name : L"";
        BOOL validCollapse = FALSE;
        const auto collapse = GetDlgItemInt(dialog, IDC_DRAG_COLLAPSE, &validCollapse, FALSE);
        if (!validCollapse || collapse < 1 || collapse > 100) {
            TabCtrl_SetCurSel(GetDlgItem(dialog, IDC_SETTINGS_TAB), 1);
            displaySettingsPage(dialog, 1);
            MessageBoxW(dialog, L"Enter a percentage from 1 to 100.", L"Workflow", MB_OK | MB_ICONWARNING);
            SetFocus(GetDlgItem(dialog, IDC_DRAG_COLLAPSE));
            return TRUE;
        }
        changes.minimumWindowedMargin = IsDlgButtonChecked(dialog, IDC_MIN_WINDOWED_MARGIN) == BST_CHECKED;
        changes.workflow = {IsDlgButtonChecked(dialog, IDC_COMBINE_PARTIAL) == BST_CHECKED,
            IsDlgButtonChecked(dialog, IDC_SMART_MERGE) == BST_CHECKED,
            IsDlgButtonChecked(dialog, IDC_HIDDEN_INFO) == BST_CHECKED,
            IsDlgButtonChecked(dialog, IDC_EDITED_PARAGRAPHS) == BST_CHECKED, static_cast<int>(collapse),
            IsDlgButtonChecked(dialog, IDC_HIDDEN_BLOCK) == BST_CHECKED,
            IsDlgButtonChecked(dialog, IDC_SELECT_PARENT) == BST_CHECKED,
            IsDlgButtonChecked(dialog, IDC_MERGE_HYPHENATED) == BST_CHECKED};
        editor->settings_ = changes;
        EndDialog(dialog, IDOK);
        return TRUE;
    }
    default:
        return FALSE;
    }
}

INT_PTR CALLBACK Editor::structureProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        const auto editor = reinterpret_cast<Editor*>(lParam);
        const auto combo = GetDlgItem(dialog, IDC_LEVEL);
        std::set<std::size_t> levels{1, editor->structureLevel_};
        for (const auto level : editor->document_.structure().levels()) levels.insert(level);
        for (const auto level : levels) {
            const auto label = level == 1 ? L"Paragraph" : L"Order " + std::to_wstring(level - 1) + L" section";
            const auto item = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            SendMessageW(combo, CB_SETITEMDATA, item, level);
            if (level == editor->structureLevel_) SendMessageW(combo, CB_SETCURSEL, item, 0);
        }
    }
    const auto editor = reinterpret_cast<Editor*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!editor) return FALSE;

    if (message == WM_INITDIALOG || (message == WM_COMMAND && LOWORD(wParam) == IDC_LEVEL && HIWORD(wParam) == CBN_SELCHANGE)) {
        const auto choice = SendDlgItemMessageW(dialog, IDC_LEVEL, CB_GETCURSEL, 0, 0);
        editor->structureLevel_ = static_cast<std::size_t>(SendDlgItemMessageW(dialog, IDC_LEVEL, CB_GETITEMDATA, choice, 0));
        const auto groups = editor->document_.structure().groups(editor->structureLevel_);
        const auto current = groupAt(groups, editor->document_.selection().start);
        auto info = groups.empty() ? std::wstring(L"This document has no paragraphs.") :
            L"Group " + std::to_wstring(current + 1) + L" of " + std::to_wstring(groups.size()) +
            L"   •   " + std::to_wstring(editor->structureLevel_ + 1) + L" line breaks";
        SetDlgItemTextW(dialog, IDC_STRUCTURE_INFO, info.c_str());
        EnableWindow(GetDlgItem(dialog, IDC_MOVE_UP), !groups.empty() && current > 0);
        EnableWindow(GetDlgItem(dialog, IDC_MOVE_DOWN), current + 1 < groups.size());
        return TRUE;
    }
    if (message == WM_COMMAND && (LOWORD(wParam) == IDCANCEL || LOWORD(wParam) == IDC_MOVE_UP || LOWORD(wParam) == IDC_MOVE_DOWN)) {
        EndDialog(dialog, LOWORD(wParam));
        return TRUE;
    }
    return FALSE;
}

} // namespace slate

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_TAB_CLASSES | ICC_UPDOWN_CLASS};
    InitCommonControlsEx(&controls);
    const auto richEdit = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!richEdit) {
        MessageBoxW(nullptr, L"Windows Rich Edit could not be loaded.", L"CleanSlate", MB_ICONERROR);
        return 1;
    }
    try {
        struct OleApartment {
            HRESULT result{OleInitialize(nullptr)};
            ~OleApartment() { if (SUCCEEDED(result)) OleUninitialize(); }
        } ole;
        if (FAILED(ole.result)) throw std::runtime_error("OLE could not be initialized for text drops.");
        slate::Editor editor(instance);
        if (!editor.create(show)) return 1;
        int count{};
        if (const auto arguments = CommandLineToArgvW(GetCommandLineW(), &count)) {
            if (count > 1) editor.openInitial(arguments[1]);
            LocalFree(arguments);
        }
        MSG message{};
        BOOL result{};
        while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
            if (editor.preTranslate(message)) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return result < 0 ? 1 : static_cast<int>(message.wParam);
    } catch (const std::exception& error) {
        slate::showError(nullptr, L"Could not start CleanSlate", error);
        return 1;
    }
}
