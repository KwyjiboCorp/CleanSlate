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
    static const auto taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (taskbarCreated && message == taskbarCreated && maximized_ && !IsIconic(window_)) {
        fitMaximizedWindow();
        return 0;
    }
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
    case WM_NCMOUSEMOVE:
        updateToolbarPointer();
        break;
    case WM_MOUSEMOVE:
        updateToolbarPointer();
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
        if (maximized_) fitMaximizedWindow();
        else {
            const auto rect = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(window_, nullptr, rect->left, rect->top, rect->right - rect->left,
                rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        layout();
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE && maximized_ && !IsIconic(window_)) fitMaximizedWindow();
        break;
    case WM_SETFOCUS:
        if (edit_ && !rolled_) SetFocus(edit_);
        return 0;
    case WM_DISPLAYCHANGE:
        if (maximized_ && !IsIconic(window_)) fitMaximizedWindow();
        break;
    case WM_SETTINGCHANGE:
        if (maximized_ && !IsIconic(window_)) fitMaximizedWindow();
        [[fallthrough]];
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
    applyPalettes();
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
    if (message.hwnd && (message.hwnd == debugLog_ ||
        std::find(toolInputs_.begin(), toolInputs_.end(), message.hwnd) != toolInputs_.end())) {
        if (!down) return false;
        const auto mods = modifiers();
        for (const auto action : {Action::find, Action::replaceMatches, Action::insertSymbol, Action::newWindow})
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
        if (matches(settings_.keys[index(Action::undo)], key, mods)) {
            placementKey_ = key;
            return run(Action::undo);
        }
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
        if (mods == control) replaceSelected(L"\f");
        else insertLineBreak(mods == shift);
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

void Editor::applyPalettes() {
    for (std::size_t n = 0; n < settings_.themes.size(); ++n) appliedPalettes_[n] = settings_.themes[n].adjusted();
}

void Editor::repaintThemePreview(HWND dialog) {
    constexpr UINT repaint = RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE | RDW_UPDATENOW;
    positionChrome();
    InvalidateRect(window_, nullptr, FALSE);
    paintChrome();
    if (dialog) RedrawWindow(dialog, nullptr, nullptr, repaint | RDW_FRAME);
}

void Editor::applyThemePreference() {
    if (settings_.systemTheme) SetTimer(window_, themeTimer, 2000, nullptr);
    else KillTimer(window_, themeTimer);
    updateTheme();
}

std::wstring Editor::filenameLabel() const {
    auto title = path_.empty() ? std::wstring(L"Untitled.txt") : path_.filename().wstring();
    if (document_.dirty()) title += L"  •";
    return title;
}

void Editor::updateTitle() {
    const auto title = filenameLabel() + L" — CleanSlate";
    SetWindowTextW(window_, title.c_str());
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
        if (placement_ && action == Action::undo) return finishPlacement(false);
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
                typeText(text, false);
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
                applyPalettes();
                applyThemePreference();
                saveSettings();
                layout();
                refreshChrome();
                synchronize(false);
            }
            repaintThemePreview(nullptr);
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
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_TAB_CLASSES | ICC_UPDOWN_CLASS | ICC_BAR_CLASSES};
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
