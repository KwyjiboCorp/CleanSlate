#include "editor.hpp"
#include "resource.h"

#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cwchar>
#include <functional>
#include <memory>
#include <set>
#include <tuple>

namespace slate {
namespace {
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

enum class SettingsPage { appearance, workspace, structure, editing, toolbar, shortcuts, theme, count };

constexpr std::array pageNames{L"Appearance", L"Workspace", L"Structure", L"Editing", L"Toolbar", L"Shortcuts", L"Theme"};
static_assert(pageNames.size() == static_cast<std::size_t>(SettingsPage::count));

struct SettingsDraft {
    Editor* editor;
    std::vector<AnalysisPreset> presets;
    StructureAnalysis unsaved;
    bool filling{};
    ToolbarSettings toolbar;
    InterfaceStyle interfaceStyle;
    Palette dialogPalette{};
    const Palette* colors{&dialogPalette};
    std::array<ThemeSettings, 2> themes{};
    Palette swatches{};
    std::size_t themeIndex{};
    bool previewVisited{};
    SettingsPage page{SettingsPage::appearance};
    HBRUSH canvasBrush{}, chromeBrush{};
    Paint::Buffer buffer{};
    HFONT headingFont{}, sectionFont{};
    int toolDrag{-1};
    int toolOver{-1};

    ~SettingsDraft() {
        for (auto brush : {canvasBrush, chromeBrush}) if (brush) DeleteObject(brush);
        for (auto font : {headingFont, sectionFont}) if (font) DeleteObject(font);
    }
};

void settingsCheck(HDC dc, RECT box, LRESULT state, const Palette& colors, bool enabled);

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
    SendMessageW(placement, CB_RESETCONTENT, 0, 0);
    for (const auto text : {L"Follow wrapping line", L"Workspace edge"})
        SendMessageW(placement, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text));
    SendMessageW(placement, CB_SETCURSEL, static_cast<WPARAM>(draft.toolbar.position), 0);
    const auto list = GetDlgItem(dialog, IDC_TOOLBAR_LIST);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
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
    const auto& colors = *draft.colors;
    const bool hot = (item.itemState & ODS_SELECTED) != 0;
    fill(item.hDC, box, hot ? colors.selection : colors.canvas);
    const auto ink = hot ? colors.accent : colors.ink;
    const int mid = (box.top + box.bottom) / 2;
    for (int row = -1; row <= 1; ++row)
        for (int col = 0; col < 2; ++col) {
            const int x = box.left + unit(9 + col * 4);
            const int y = mid + unit(row * 4);
            fill(item.hDC, {x, y, x + unit(2), y + unit(2)}, ink);
        }
    RECT check{box.left + unit(30), mid - unit(7), box.left + unit(44), mid + unit(7)};
    settingsCheck(item.hDC, check, draft.toolbar.visible[index(tool)] ? BST_CHECKED : BST_UNCHECKED, colors, true);
    RECT label{box.left + unit(57), box.top, box.right - unit(8), box.bottom};
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, ink);
    DrawTextW(item.hDC, toolNames[index(tool)], -1, &label, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    if (draft.toolOver == static_cast<int>(item.itemID) && draft.toolOver != draft.toolDrag)
        stroke(item.hDC, colors.accent, box.left, box.top, box.right, box.top);
    if (item.itemState & ODS_FOCUS) DrawFocusRect(item.hDC, &item.rcItem);
}

struct PresetNameDraft { Editor* editor; const Palette* colors; std::wstring& name; };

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

void loadSettingsPage(HWND dialog, SettingsDraft& draft, SettingsPage page, const Settings& settings) {
    const auto set = [&](int id, bool enabled) { CheckDlgButton(dialog, id, enabled ? BST_CHECKED : BST_UNCHECKED); };
    const auto select = [&](int id, auto option) {
        SendDlgItemMessageW(dialog, id, CB_SETCURSEL, static_cast<WPARAM>(option), 0);
    };
    const auto decimal = [&](int id, double value) {
        auto text = std::to_wstring(value);
        text.erase(text.find_last_not_of(L'0') + 1);
        if (text.back() == L'.') text.pop_back();
        SetDlgItemTextW(dialog, id, text.c_str());
    };
    switch (page) {
    case SettingsPage::appearance:
        select(IDC_THEME, settings.systemTheme ? 2 : settings.dark ? 1 : 0);
        select(IDC_HEADER, settings.headerAnimation);
        SetDlgItemInt(dialog, IDC_FADE_RADIUS, settings.fadeRadius, FALSE);
        decimal(IDC_CHROME_DELAY, settings.chromeDelayMs / 1000.0);
        decimal(IDC_CHROME_FADE, settings.chromeFadeMs / 1000.0);
        SetDlgItemInt(dialog, IDC_BUSY_SIZE, settings.busyCursor.size, TRUE);
        decimal(IDC_BUSY_PERIOD, settings.busyCursor.periodMs / 1000.0);
        SetDlgItemInt(dialog, IDC_BUSY_X, settings.busyCursor.x, TRUE);
        SetDlgItemInt(dialog, IDC_BUSY_Y, settings.busyCursor.y, TRUE);
        set(IDC_HIDE_HEADER, settings.hideHeader);
        set(IDC_HIDE_STATUS, settings.hideStatus);
        set(IDC_CLEAN_MAXIMIZE, settings.cleanOnMaximize);
        set(IDC_DEFAULT_CLEAN, settings.defaultClean);
        break;
    case SettingsPage::workspace:
        set(IDC_WRAP, settings.wrap);
        set(IDC_SHOW_HANDLES, settings.showHandles);
        set(IDC_MIN_WINDOWED_MARGIN, settings.minimumWindowedMargin);
        set(IDC_HIDDEN_BLOCK, settings.workflow.hiddenBlock);
        set(IDC_HIDDEN_INFO, settings.workflow.hiddenInfo);
        set(IDC_EDITED_PARAGRAPHS, settings.workflow.changedParagraphs);
        set(IDC_PLAIN_PAGE_BREAKS, settings.plainPageBreaks);
        SetDlgItemInt(dialog, IDC_WRAP_PADDING, settings.wrapPadding, FALSE);
        SetDlgItemInt(dialog, IDC_PAGE_PADDING, settings.pagePadding, FALSE);
        CheckDlgButton(dialog, IDC_HIERARCHY_SCORE, static_cast<UINT>(settings.hierarchyScore));
        for (std::size_t i = 0; i < selectionCount; ++i)
            CheckDlgButton(dialog, IDC_COUNT_CHARACTERS + static_cast<int>(i), static_cast<UINT>(settings.selectionCounts[i]));
        break;
    case SettingsPage::structure: {
        const auto chosen = std::find_if(draft.presets.begin(), draft.presets.end(), [&](const AnalysisPreset& preset) {
            return preset.name == settings.analysisPreset && preset.rules == settings.analysis;
        });
        draft.filling = true;
        draft.unsaved = settings.analysis;
        fillPresets(dialog, draft, static_cast<std::size_t>(chosen - draft.presets.begin()));
        showAnalysis(dialog, settings.analysis);
        draft.filling = false;
        break;
    }
    case SettingsPage::editing:
        set(IDC_COMBINE_PARTIAL, settings.workflow.combinePartial);
        set(IDC_SMART_MERGE, settings.workflow.smartMerge);
        set(IDC_SELECT_PARENT, settings.workflow.selectParentOnDoubleClick);
        set(IDC_MERGE_HYPHENATED, settings.workflow.mergeHyphenatedBreaks);
        EnableWindow(GetDlgItem(dialog, IDC_MERGE_HYPHENATED), settings.workflow.smartMerge);
        set(IDC_PRESERVE_INLINE_TABS, settings.preserveInlineTabs);
        set(IDC_PRESERVE_NEWLINE_TABS, settings.preserveNewlineTabs);
        CheckDlgButton(dialog, IDC_FORMATTING_SIGNS, static_cast<UINT>(settings.formattingSigns));
        select(IDC_SOFT_BREAK_SPACE, settings.softBreakSpace);
        SetDlgItemInt(dialog, IDC_DRAG_COLLAPSE, settings.workflow.dragCollapsePercent, FALSE);
        break;
    case SettingsPage::toolbar:
        draft.toolbar = settings.toolbar;
        initializeToolbarSettings(dialog, draft);
        break;
    case SettingsPage::shortcuts:
        for (std::size_t i = 0; i < commands.size(); ++i)
            if (commands[i].configurable)
                SetDlgItemTextW(dialog, IDC_KEYS_FIRST + static_cast<int>(i), chordName(settings.keys[i]).c_str());
        break;
    case SettingsPage::theme: case SettingsPage::count: break;
    }
}

SettingsPage settingsPage(int id) {
    if (id == IDC_TOOLBAR_OUTLINES || (id >= IDC_THEME_VARIANT && id <= IDC_THEME_TRANSPARENT) ||
        (id >= IDC_THEME_SWATCH_FIRST && id < IDC_THEME_SWATCH_FIRST + static_cast<int>(themeColors.size())))
        return SettingsPage::theme;
    if (id >= IDC_APPEARANCE_LABEL_FIRST && id < IDC_SHORTCUT_LABEL_FIRST + 20)
        return static_cast<SettingsPage>((id - IDC_APPEARANCE_LABEL_FIRST) / 20);
    if ((id >= IDC_KEYS_FIRST && id < IDC_KEYS_FIRST + static_cast<int>(actionCount)) ||
        (id >= IDC_KEY_LABEL_FIRST && id < IDC_KEY_LABEL_FIRST + static_cast<int>(actionCount)))
        return SettingsPage::shortcuts;
    if (id == IDC_TOOLBAR_POSITION || id == IDC_TOOLBAR_LIST) return SettingsPage::toolbar;
    if ((id >= IDC_ANALYSIS_PRESET && id <= IDC_CAP_ENABLED) ||
        (id >= IDC_FOLLOWING_EMPTY && id <= IDC_FOLLOWING_CAP))
        return SettingsPage::structure;
    switch (id) {
    case IDC_ADD_PRESET: case IDC_RENAME_PRESET: case IDC_REMOVE_PRESET:
    case IDC_OPENING_NUMBER: case IDC_NUMBER_MULTIPLIER: case IDC_NUMBER_CHARACTERS:
        return SettingsPage::structure;
    case IDC_COMBINE_PARTIAL: case IDC_SMART_MERGE: case IDC_MERGE_HYPHENATED:
    case IDC_PRESERVE_INLINE_TABS: case IDC_PRESERVE_NEWLINE_TABS:
    case IDC_SELECT_PARENT: case IDC_DRAG_COLLAPSE: case IDC_SOFT_BREAK_SPACE: case IDC_FORMATTING_SIGNS:
        return SettingsPage::editing;
    case IDC_SHOW_HANDLES: case IDC_HIDDEN_BLOCK: case IDC_HIDDEN_INFO:
    case IDC_PAGE_PADDING: case IDC_WRAP: case IDC_WRAP_PADDING: case IDC_MIN_WINDOWED_MARGIN:
    case IDC_COUNT_CHARACTERS: case IDC_COUNT_WORDS: case IDC_COUNT_LINES: case IDC_COUNT_PARAGRAPHS:
    case IDC_COUNT_PAGES: case IDC_EDITED_PARAGRAPHS: case IDC_HIERARCHY_SCORE: case IDC_PLAIN_PAGE_BREAKS:
        return SettingsPage::workspace;
    default:
        return SettingsPage::appearance;
    }
}

void displaySettingsPage(HWND dialog, SettingsDraft& draft, SettingsPage page) {
    draft.page = page;
    SendDlgItemMessageW(dialog, IDC_SETTINGS_TAB, LB_SETCURSEL, static_cast<WPARAM>(page), 0);
    std::vector<std::pair<HWND, UINT>> changes;
    for (auto child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        auto id = GetDlgCtrlID(child);
        if (id == IDC_SETTINGS_TAB || id == IDOK || id == IDCANCEL || id == IDC_RESTORE_PAGE) continue;
        if (id >= IDC_GENERAL_SPIN_FIRST && id < IDC_DOC_SPIN_FIRST + 24) {
            const auto buddy = reinterpret_cast<HWND>(SendMessageW(child, UDM_GETBUDDY, 0, 0));
            if (buddy) id = GetDlgCtrlID(buddy);
        }
        const bool show = page == settingsPage(id);
        const bool visible = (GetWindowLongPtrW(child, GWL_STYLE) & WS_VISIBLE) != 0;
        if (show == visible) continue;
        constexpr UINT preserve = SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW;
        changes.emplace_back(child, preserve | (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
    if (!changes.empty()) {
        auto batch = BeginDeferWindowPos(static_cast<int>(changes.size()));
        for (const auto& [child, flags] : changes)
            if (batch) batch = DeferWindowPos(batch, child, nullptr, 0, 0, 0, 0, flags);
        if (!batch || !EndDeferWindowPos(batch))
            for (const auto& [child, flags] : changes) SetWindowPos(child, nullptr, 0, 0, 0, 0, flags);
    }
    RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void settingsLabel(HDC dc, const wchar_t* text, RECT rect, COLORREF ink, UINT flags = DT_LEFT) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, ink);
    DrawTextW(dc, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX | flags);
}

void settingsCheck(HDC dc, RECT box, LRESULT state, const Palette& colors, bool enabled) {
    const auto brush = CreateSolidBrush(enabled && state ? colors.accent : colors.muted);
    if (state) fill(dc, box, colors.selection);
    FrameRect(dc, &box, brush);
    DeleteObject(brush);
    const auto x = (box.left + box.right) / 2;
    const auto y = (box.top + box.bottom) / 2;
    const auto d = std::max(2L, (box.right - box.left) / 4);
    if (state == BST_INDETERMINATE) stroke(dc, colors.accent, x - d, y, x + d + 1, y);
    else if (state == BST_CHECKED) {
        stroke(dc, colors.accent, x - d, y, x - 1, y + d);
        stroke(dc, colors.accent, x - 1, y + d, x + d + 2, y - d);
    }
}

LRESULT CALLBACK settingsButtonProc(HWND button, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    const auto& colors = *reinterpret_cast<const Palette*>(data);
    const auto kind = GetWindowLongPtrW(button, GWL_STYLE) & BS_TYPEMASK;
    if (message == WM_PAINT && kind != BS_OWNERDRAW) {
        PAINTSTRUCT ps{};
        const auto dc = BeginPaint(button, &ps);
        RECT box{};
        GetClientRect(button, &box);
        const auto dpi = GetDpiForWindow(button);
        const auto unit = [&](int px) { return MulDiv(px, dpi, 96); };
        const auto check = kind == BS_CHECKBOX || kind == BS_AUTOCHECKBOX || kind == BS_3STATE || kind == BS_AUTO3STATE;
        const auto enabled = IsWindowEnabled(button) != FALSE;
        const auto pressed = (SendMessageW(button, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
        const auto focused = GetFocus() == button;
        POINT pointer{};
        GetCursorPos(&pointer);
        ScreenToClient(button, &pointer);
        const bool hot = enabled && PtInRect(&box, pointer);
        fill(dc, box, colors.chrome);
        RECT caption = box;
        auto ink = enabled ? colors.ink : colors.muted;
        if (check) {
            if (hot) roundRect(dc, box, unit(4), colors.hover);
            const auto size = unit(12);
            const auto middle = box.bottom / 2;
            settingsCheck(dc, {unit(1), middle - size / 2, unit(1) + size, middle - size / 2 + size},
                SendMessageW(button, BM_GETCHECK, 0, 0), colors, enabled);
            caption.left += unit(18);
        } else {
            const bool primary = GetDlgCtrlID(button) == IDOK;
            const auto background = pressed ? colors.line : primary ? colors.selection : hot ? colors.hover : colors.canvas;
            roundRect(dc, box, unit(5), background);
            if (primary && enabled) ink = colors.accent;
        }
        const auto previous = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(button, WM_GETFONT, 0, 0)));
        wchar_t text[150]{};
        GetWindowTextW(button, text, static_cast<int>(std::size(text)));
        settingsLabel(dc, text, caption, ink, check ? DT_LEFT : DT_CENTER);
        SelectObject(dc, previous);
        if (focused && enabled) {
            const auto y = box.bottom - unit(2);
            stroke(dc, colors.accent, check ? unit(18) : unit(7), y, box.right - unit(5), y);
        }
        EndPaint(button, &ps);
        return 0;
    }
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, button, 0};
        TrackMouseEvent(&track);
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(button, settingsButtonProc, id);
    const auto result = DefSubclassProc(button, message, wParam, lParam);
    switch (message) {
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_ENABLE: case WM_SETFOCUS: case WM_KILLFOCUS:
    case BM_SETCHECK: case BM_SETSTATE: case BM_SETSTYLE: case WM_LBUTTONUP: case WM_LBUTTONDOWN:
    case WM_KEYUP: case WM_KEYDOWN: case WM_CAPTURECHANGED:
        InvalidateRect(button, nullptr, FALSE);
        break;
    }
    return result;
}

void settingsIcon(HDC dc, SettingsPage page, int x, int y, int size, COLORREF ink) {
    const auto unit = [&](int value) { return MulDiv(value, size, 16); };
    const auto line = [&](int a, int b, int c, int e) {
        stroke(dc, ink, x + unit(a), y + unit(b), x + unit(c), y + unit(e));
    };
    const auto box = [&](int a, int b, int c, int e) {
        line(a, b, c, b);
        line(c, b, c, e);
        line(c, e, a, e);
        line(a, e, a, b);
    };
    switch (page) {
    case SettingsPage::appearance: {
        const auto pen = CreatePen(PS_SOLID, 1, ink);
        const auto oldPen = SelectObject(dc, pen);
        const auto oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Ellipse(dc, x + unit(4), y + unit(4), x + unit(12), y + unit(12));
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        for (const auto offset : {0, 13}) {
            line(8, offset, 8, offset + 3);
            line(offset, 8, offset + 3, 8);
        }
        line(2, 2, 4, 4);
        line(12, 12, 14, 14);
        line(2, 14, 4, 12);
        line(12, 4, 14, 2);
        break;
    }
    case SettingsPage::workspace:
        box(1, 2, 15, 13);
        line(1, 5, 15, 5);
        line(5, 5, 5, 13);
        break;
    case SettingsPage::structure:
        line(2, 2, 2, 14);
        line(2, 4, 6, 4);
        line(2, 9, 6, 9);
        line(2, 14, 6, 14);
        line(7, 4, 15, 4);
        line(7, 9, 13, 9);
        line(7, 14, 11, 14);
        break;
    case SettingsPage::editing:
        line(3, 10, 11, 2);
        line(11, 2, 14, 5);
        line(14, 5, 6, 13);
        line(6, 13, 2, 14);
        line(2, 14, 3, 10);
        line(9, 4, 12, 7);
        break;
    case SettingsPage::toolbar:
        box(3, 1, 13, 15);
        for (int row = 4; row <= 12; row += 4) line(6, row, 11, row);
        break;
    case SettingsPage::shortcuts:
        box(1, 3, 15, 13);
        for (int col = 4; col <= 12; col += 4) {
            line(col, 6, col + 2, 6);
            line(col, 8, col + 2, 8);
        }
        line(5, 11, 12, 11);
        break;
    case SettingsPage::theme:
        line(1, 8, 8, 1);
        line(8, 1, 15, 8);
        line(15, 8, 8, 15);
        line(8, 15, 1, 8);
        line(1, 8, 15, 8);
        line(8, 1, 8, 15);
        break;
    case SettingsPage::count:
        break;
    }
}

LRESULT CALLBACK settingsTabsProc(HWND tabs, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR) {
    if (message == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, tabs, 0};
        TrackMouseEvent(&track);
    }
    if (message == WM_MOUSEMOVE || message == WM_MOUSELEAVE) InvalidateRect(tabs, nullptr, FALSE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(tabs, settingsTabsProc, id);
    return DefSubclassProc(tabs, message, wParam, lParam);
}

void drawSettingsTab(const DRAWITEMSTRUCT& item, const SettingsDraft& draft) {
    if (item.itemID >= pageNames.size()) return;
    const auto& colors = *draft.colors;
    const auto& box = item.rcItem;
    const auto unit = [&](int px) { return MulDiv(px, GetDpiForWindow(item.hwndItem), 96); };
    const bool selected = (item.itemState & ODS_SELECTED) != 0;
    POINT pointer{};
    GetCursorPos(&pointer);
    const bool overTabs = WindowFromPoint(pointer) == item.hwndItem;
    ScreenToClient(item.hwndItem, &pointer);
    const bool hot = overTabs && PtInRect(&box, pointer);
    fill(item.hDC, box, colors.chrome);
    if (selected || hot)
        roundRect(item.hDC, {box.left + unit(1), box.top + unit(2), box.right - unit(3), box.bottom - unit(2)},
            unit(7), selected ? colors.selection : colors.hover);
    if (selected) fill(item.hDC, {box.left + unit(1), box.top + unit(9), box.left + unit(3), box.bottom - unit(9)}, colors.accent);
    const auto ink = selected ? colors.accent : hot ? colors.ink : colors.muted;
    settingsIcon(item.hDC, static_cast<SettingsPage>(item.itemID), box.left + unit(11),
        (box.top + box.bottom - unit(16)) / 2, unit(16), ink);
    const auto previous = SelectObject(item.hDC, draft.sectionFont);
    settingsLabel(item.hDC, pageNames[item.itemID], {box.left + unit(36), box.top, box.right - unit(5), box.bottom}, ink);
    SelectObject(item.hDC, previous);
}

void paintSettings(HWND dialog, SettingsDraft& draft) {
    Paint paint(dialog, draft.buffer);
    const auto dc = paint.dc;
    const auto client = paint.bounds;
    const auto& colors = *draft.colors;
    fill(dc, client, colors.canvas);
    const auto rail = dialogRect(dialog, 0, 0, 104, 277);
    fill(dc, rail, colors.chrome);
    stroke(dc, colors.line, rail.right, 0, rail.right, rail.bottom);
    const auto footer = dialogRect(dialog, 0, 277, 478, 27);
    fill(dc, footer, colors.chrome);
    stroke(dc, colors.line, 0, footer.top, client.right, footer.top);
    const auto previous = SelectObject(dc, draft.headingFont);
    settingsLabel(dc, pageNames[static_cast<std::size_t>(draft.page)], dialogRect(dialog, 116, 10, 348, 25), colors.ink);
    SelectObject(dc, draft.sectionFont);
    const auto card = [&](int x, int y, int width, int height, const wchar_t* title) {
        auto rect = dialogRect(dialog, x, y, width, height);
        roundRect(dc, rect, MulDiv(9, GetDpiForWindow(dialog), 96), colors.chrome);
        settingsLabel(dc, title, dialogRect(dialog, x + 11, y + 4, width - 22, 14), colors.accent);
    };
    switch (draft.page) {
    case SettingsPage::appearance:
        card(114, 44, 175, 76, L"Appearance");
        card(296, 44, 173, 174, L"Clean mode");
        card(114, 166, 175, 106, L"Busy pointer");
        break;
    case SettingsPage::workspace:
        card(114, 44, 175, 106, L"Plain view");
        card(296, 44, 173, 41, L"Paged view");
        card(296, 91, 173, 78, L"Structure markers");
        card(114, 179, 355, 93, L"Status bar");
        break;
    case SettingsPage::structure:
        card(114, 44, 355, 229, L"Structure analysis");
        break;
    case SettingsPage::editing:
        card(114, 44, 355, 133, L"Selection and folding");
        card(114, 192, 355, 80, L"Text entry");
        break;
    case SettingsPage::toolbar:
        card(114, 44, 355, 48, L"Placement");
        card(114, 122, 355, 150, L"Visible tools");
        break;
    case SettingsPage::shortcuts:
        card(114, 56, 175, 216, L"Document");
        card(296, 56, 173, 216, L"Navigation and tools");
        break;
    case SettingsPage::theme:
        card(114, 44, 355, 168, L"Interface colors");
        card(114, 219, 355, 53, L"");
        break;
    case SettingsPage::count:
        break;
    }
    SelectObject(dc, previous);
}

void drawSettingsCombo(const DRAWITEMSTRUCT& item, const SettingsDraft& draft) {
    const auto& colors = *draft.colors;
    const bool hot = (item.itemState & ODS_SELECTED) && !(item.itemState & ODS_COMBOBOXEDIT);
    fill(item.hDC, item.rcItem, hot ? colors.selection : colors.canvas);
    if (item.itemID == static_cast<UINT>(-1)) return;
    const auto length = SendMessageW(item.hwndItem, CB_GETLBTEXTLEN, item.itemID, 0);
    if (length < 0) return;
    auto text = std::wstring(static_cast<std::size_t>(length) + 1, L'\0');
    SendMessageW(item.hwndItem, CB_GETLBTEXT, item.itemID, reinterpret_cast<LPARAM>(text.data()));
    auto box = item.rcItem;
    box.left += MulDiv(5, GetDpiForWindow(item.hwndItem), 96);
    settingsLabel(item.hDC, text.c_str(), box, hot ? colors.accent : colors.ink);
}
LRESULT CALLBACK settingsComboListProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(list, settingsComboListProc, id);
    const auto result = DefSubclassProc(list, message, wParam, lParam);
    if (message == WM_NCPAINT) {
        const auto& colors = *reinterpret_cast<const Palette*>(data);
        RECT bounds{};
        GetWindowRect(list, &bounds);
        OffsetRect(&bounds, -bounds.left, -bounds.top);
        const auto dc = GetWindowDC(list);
        if (dc) {
            SetDCBrushColor(dc, colors.line);
            FrameRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            ReleaseDC(list, dc);
        }
    }
    return result;
}

void themeComboList(HWND combo, DWORD_PTR colors) {
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    if (!GetComboBoxInfo(combo, &info) || !info.hwndList) return;
    if (SetWindowSubclass(info.hwndList, settingsComboListProc, 1, colors)) {
        const auto ex = GetWindowLongPtrW(info.hwndList, GWL_EXSTYLE);
        const auto thin = ex & ~static_cast<LONG_PTR>(WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
        if (thin != ex) {
            SetWindowLongPtrW(info.hwndList, GWL_EXSTYLE, thin);
            SetWindowPos(info.hwndList, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        }
        RedrawWindow(info.hwndList, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
    }
}

enum class SettingsForm : UINT_PTR { combo = 1, stepper, slider };

LRESULT CALLBACK settingsFormProc(HWND input, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR data) {
    const auto kind = static_cast<SettingsForm>(id);
    const auto& colors = *reinterpret_cast<const Palette*>(data);
    if (kind == SettingsForm::slider && (message == WM_LBUTTONDOWN ||
        ((message == WM_MOUSEMOVE || message == WM_LBUTTONUP) && GetCapture() == input))) {
        if (message == WM_LBUTTONDOWN) {
            SetFocus(input);
            SetCapture(input);
        }
        RECT channel{};
        SendMessageW(input, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
        const auto min = static_cast<int>(SendMessageW(input, TBM_GETRANGEMIN, 0, 0));
        const auto max = static_cast<int>(SendMessageW(input, TBM_GETRANGEMAX, 0, 0));
        const auto width = channel.right - channel.left;
        if (width > 0) {
            const auto x = std::clamp<LONG>(GET_X_LPARAM(lParam), channel.left, channel.right);
            const auto value = min + MulDiv(x - channel.left, max - min, width);
            if (value != SendMessageW(input, TBM_GETPOS, 0, 0)) {
                SendMessageW(input, TBM_SETPOS, TRUE, value);
                SendMessageW(GetParent(input), WM_HSCROLL, MAKEWPARAM(TB_THUMBTRACK, value),
                    reinterpret_cast<LPARAM>(input));
            }
        }
        if (message == WM_LBUTTONUP) ReleaseCapture();
        return 0;
    }
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(input, &paint);
        RECT box{};
        GetClientRect(input, &box);
        const auto unit = [&](int px) { return MulDiv(px, GetDpiForWindow(input), 96); };
        const auto y = box.bottom / 2;
        const bool active = GetFocus() == input;
        const bool enabled = IsWindowEnabled(input) != FALSE;
        const auto ink = enabled ? colors.ink : colors.muted;
        POINT pointer{};
        GetCursorPos(&pointer);
        ScreenToClient(input, &pointer);
        const bool hot = enabled && PtInRect(&box, pointer);
        fill(dc, box, colors.chrome);
        if (kind == SettingsForm::combo) {
            const bool dropped = SendMessageW(input, CB_GETDROPPEDSTATE, 0, 0) != FALSE;
            roundRect(dc, box, unit(5), dropped ? colors.selection : hot ? colors.hover : colors.canvas);
            auto caption = box;
            caption.left += unit(8);
            caption.right -= unit(21);
            const auto selection = SendMessageW(input, CB_GETCURSEL, 0, 0);
            if (selection != CB_ERR) {
                const auto length = SendMessageW(input, CB_GETLBTEXTLEN, selection, 0);
                if (length >= 0) {
                    std::wstring name(static_cast<std::size_t>(length) + 1, L'\0');
                    SendMessageW(input, CB_GETLBTEXT, selection, reinterpret_cast<LPARAM>(name.data()));
                    const auto previous = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(input, WM_GETFONT, 0, 0)));
                    settingsLabel(dc, name.c_str(), caption, ink);
                    SelectObject(dc, previous);
                }
            }
            const auto x = box.right - unit(11);
            const auto sign = dropped ? -1 : 1;
            stroke(dc, ink, x - unit(4), y - sign * unit(2), x, y + sign * unit(2));
            stroke(dc, ink, x, y + sign * unit(2), x + unit(5), y - sign * unit(3));
        } else if (kind == SettingsForm::stepper) {
            fill(dc, box, hot ? colors.hover : colors.canvas);
            stroke(dc, colors.line, 0, y, box.right, y);
            const auto center = box.right / 2;
            for (const int sign : {-1, 1}) {
                const auto middle = sign < 0 ? y / 2 : (y + box.bottom) / 2;
                stroke(dc, ink, center - unit(3), middle - sign, center, middle + sign * unit(2));
                stroke(dc, ink, center, middle + sign * unit(2), center + unit(4), middle - sign);
            }
        } else {
            RECT channel{};
            SendMessageW(input, TBM_GETCHANNELRECT, 0, reinterpret_cast<LPARAM>(&channel));
            const auto min = static_cast<int>(SendMessageW(input, TBM_GETRANGEMIN, 0, 0));
            const auto max = static_cast<int>(SendMessageW(input, TBM_GETRANGEMAX, 0, 0));
            const auto value = static_cast<int>(SendMessageW(input, TBM_GETPOS, 0, 0));
            const auto x = channel.left + MulDiv(value - min, channel.right - channel.left, std::max(1, max - min));
            roundRect(dc, {channel.left, y - unit(2), channel.right, y + unit(2)}, unit(4), colors.line);
            if (x > channel.left)
                roundRect(dc, {channel.left, y - unit(2), x, y + unit(2)}, unit(4), colors.selection);
            roundRect(dc, {x - unit(5), y - unit(5), x + unit(5), y + unit(5)}, unit(10),
                hot || active ? colors.accent : colors.muted);
        }
        if (active && kind != SettingsForm::stepper)
            stroke(dc, colors.accent, unit(5), box.bottom - 1, box.right - unit(5), box.bottom - 1);
        EndPaint(input, &paint);
        return 0;
    }
    if (message == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, input, 0};
        TrackMouseEvent(&track);
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(input, settingsFormProc, id);
    const auto result = DefSubclassProc(input, message, wParam, lParam);
    switch (message) {
    case WM_MOUSEMOVE: case WM_MOUSELEAVE: case WM_ENABLE: case WM_SETFOCUS: case WM_KILLFOCUS:
    case WM_LBUTTONUP: case WM_LBUTTONDOWN: case WM_KEYUP: case WM_KEYDOWN: case WM_CAPTURECHANGED:
    case WM_MOUSEWHEEL: case CB_SETCURSEL: case CB_SHOWDROPDOWN: case TBM_SETPOS:
        InvalidateRect(input, nullptr, FALSE);
        break;
    }
    return result;
}

void setupSettingsEdit(HWND field) {
    const auto style = GetWindowLongPtrW(field, GWL_STYLE);
    const auto extended = GetWindowLongPtrW(field, GWL_EXSTYLE);
    SetWindowLongPtrW(field, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_BORDER));
    SetWindowLongPtrW(field, GWL_EXSTYLE, extended & ~static_cast<LONG_PTR>(WS_EX_CLIENTEDGE));
    SetWindowPos(field, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    const auto pad = MulDiv(5, GetDpiForWindow(field), 96);
    SendMessageW(field, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(pad, pad));
}

void showThemeAdjustments(HWND dialog, const SettingsDraft& draft, bool position) {
    const auto hue = draft.themes[draft.themeIndex].hue;
    const auto opacity = draft.interfaceStyle.opacity;
    const auto label = std::wstring(L"Hue shift  ") + (hue > 0 ? L"+" : L"") + std::to_wstring(hue) + L"°";
    SetDlgItemTextW(dialog, IDC_THEME_HUE_VALUE, label.c_str());
    SetDlgItemTextW(dialog, IDC_THEME_OPACITY_VALUE, (L"UI opacity  " + std::to_wstring(opacity) + L"%").c_str());
    if (position) {
        SendDlgItemMessageW(dialog, IDC_THEME_HUE, TBM_SETPOS, TRUE, hue);
        SendDlgItemMessageW(dialog, IDC_THEME_OPACITY, TBM_SETPOS, TRUE, opacity);
        CheckDlgButton(dialog, IDC_TOOLBAR_OUTLINES, draft.interfaceStyle.panelOutlines ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(dialog, IDC_THEME_TRANSPARENT, draft.interfaceStyle.transparentPanels ? BST_CHECKED : BST_UNCHECKED);
    }
}

void drawThemeSwatch(const DRAWITEMSTRUCT& item, const SettingsDraft& draft) {
    const auto& colors = *draft.colors;
    const auto& field = themeColors[item.CtlID - IDC_THEME_SWATCH_FIRST];
    auto box = item.rcItem;
    const auto unit = [&](int px) { return MulDiv(px, GetDpiForWindow(item.hwndItem), 96); };
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(item.hwndItem, &pointer);
    const bool hot = PtInRect(&box, pointer) || (item.itemState & (ODS_SELECTED | ODS_FOCUS)) != 0;
    roundRect(item.hDC, box, unit(5), hot ? colors.hover : colors.chrome);
    const RECT chip{box.right - unit(32), box.top + unit(2), box.right - unit(2), box.bottom - unit(2)};
    roundRect(item.hDC, chip, unit(5), draft.swatches.*field.value);
    SetDCBrushColor(item.hDC, hot ? colors.accent : colors.line);
    FrameRect(item.hDC, &chip, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    box.right = chip.left - unit(5);
    box.left += unit(3);
    const auto previous = SelectObject(item.hDC, reinterpret_cast<HFONT>(SendMessageW(item.hwndItem, WM_GETFONT, 0, 0)));
    settingsLabel(item.hDC, field.name, box, colors.ink);
    SelectObject(item.hDC, previous);
}

struct ColorDraft {
    Editor* editor;
    const Palette* colors;
    const wchar_t* name;
    COLORREF value;
    std::function<void(COLORREF)> change;
    bool filling{};
};

void positionColorSliders(HWND dialog, COLORREF color) {
    const std::array channels{GetRValue(color), GetGValue(color), GetBValue(color)};
    for (std::size_t i = 0; i < channels.size(); ++i)
        SendDlgItemMessageW(dialog, IDC_COLOR_SLIDER_FIRST + static_cast<int>(i), TBM_SETPOS, TRUE, channels[i]);
}
} // namespace

INT_PTR CALLBACK Editor::settingsProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_MEASUREITEM) {
        auto& item = *reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (item.CtlType == ODT_COMBOBOX) {
            item.itemHeight = MulDiv(21, GetDpiForWindow(dialog), 96);
            return TRUE;
        }
    }
    if (message == WM_INITDIALOG) {
        const auto editor = reinterpret_cast<Editor*>(lParam);
        auto draft = std::unique_ptr<SettingsDraft>(new SettingsDraft{editor, editor->settings_.analysisPresets,
            editor->settings_.analysis, true, editor->settings_.toolbar, editor->settings_.interfaceStyle});
        draft->dialogPalette = editor->palette();
        draft->themes = editor->settings_.themes;
        draft->themeIndex = editor->dark_ ? 1 : 0;
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LPARAM>(draft.get()));
        draft->canvasBrush = CreateSolidBrush(draft->colors->canvas);
        draft->chromeBrush = CreateSolidBrush(draft->colors->chrome);
        const auto font = reinterpret_cast<HFONT>(SendMessageW(dialog, WM_GETFONT, 0, 0));
        LOGFONTW spec{};
        if (GetObjectW(font, sizeof(spec), &spec)) {
            spec.lfWeight = FW_SEMIBOLD;
            draft->sectionFont = CreateFontIndirectW(&spec);
            spec.lfHeight = MulDiv(spec.lfHeight, 5, 3);
            draft->headingFont = CreateFontIndirectW(&spec);
        }
        const BOOL darkCaption = editor->dark_;
        DwmSetWindowAttribute(dialog, 20, &darkCaption, sizeof(darkCaption));
        const auto tab = GetDlgItem(dialog, IDC_SETTINGS_TAB);
        SetWindowSubclass(tab, settingsTabsProc, 1, 0);
        SendMessageW(tab, LB_SETITEMHEIGHT, 0, MulDiv(37, GetDpiForWindow(dialog), 96));
        for (const auto name : pageNames) SendMessageW(tab, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        const auto options = [&](int id, std::initializer_list<const wchar_t*> labels) {
            for (const auto label : labels) SendDlgItemMessageW(dialog, id, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label));
        };
        options(IDC_HEADER, {L"Fade In (gradual)", L"Fade", L"Slide"});
        options(IDC_THEME, {L"Light", L"Dark", L"Use system theme"});
        options(IDC_SOFT_BREAK_SPACE, {L"Non-breaking space", L"Zero-width space", L"Regular space"});
        options(IDC_THEME_VARIANT, {L"Light theme", L"Dark theme"});
        SendDlgItemMessageW(dialog, IDC_THEME_VARIANT, CB_SETCURSEL, draft->themeIndex, 0);
        CheckDlgButton(dialog, IDC_THEME_PREVIEW, editor->settings_.previewTheme ? BST_CHECKED : BST_UNCHECKED);
        for (std::size_t i = 0; i < themeColors.size(); ++i) {
            const auto group = i / 9;
            const auto row = i % 9;
            addDialogControl(dialog, L"BUTTON", themeColors[i].name, BS_OWNERDRAW | WS_TABSTOP,
                dialogRect(dialog, group ? 300 : 125, 83 + static_cast<int>(row) * 14, 156, 13),
                IDC_THEME_SWATCH_FIRST + static_cast<int>(i));
        }
        int documentRow = 80, toolRow = 80;
        auto previous = GetDlgItem(dialog, IDC_SETTINGS_TAB);
        std::vector<std::size_t> shortcutOrder{index(Action::newFile), index(Action::newWindow)};
        for (std::size_t i = 1; i < commands.size(); ++i)
            if (commands[i].configurable && i != index(Action::newWindow)) shortcutOrder.push_back(i);
        for (const auto i : shortcutOrder) {
            const auto document = i <= index(Action::view) || i == index(Action::newWindow);
            const auto x = document ? 125 : 307;
            auto& y = document ? documentRow : toolRow;
            addDialogControl(dialog, L"STATIC", commands[i].label, SS_LEFT,
                dialogRect(dialog, x, y + 2, 82, 11), IDC_KEY_LABEL_FIRST + static_cast<int>(i));
            const auto field = addDialogControl(dialog, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
                dialogRect(dialog, x + 84, y, 65, 15), IDC_KEYS_FIRST + static_cast<int>(i));
            SendMessageW(field, EM_SETLIMITTEXT, 48, 0);
            SetWindowPos(field, previous, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            previous = field;
            y += 18;
        }
        for (auto child = GetWindow(dialog, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            wchar_t name[24]{};
            GetClassNameW(child, name, static_cast<int>(std::size(name)));
            const auto type = std::wstring_view(name);
            const auto id = GetDlgCtrlID(child);
            const auto colors = reinterpret_cast<DWORD_PTR>(draft->colors);
            if (type == L"Button")
                SetWindowSubclass(child, settingsButtonProc, 1, colors);
            else if (type == L"Edit") {
                SetWindowSubclass(child, secondaryEditProc, 1, reinterpret_cast<DWORD_PTR>(editor));
                setupSettingsEdit(child);
            } else if (type == L"ComboBox") {
                SetWindowSubclass(child, settingsFormProc, static_cast<UINT_PTR>(SettingsForm::combo), colors);
                themeComboList(child, colors);
            } else if (id == IDC_THEME_HUE || id == IDC_THEME_OPACITY) {
                const bool hue = id == IDC_THEME_HUE;
                SendMessageW(child, TBM_SETRANGEMIN, FALSE, hue ? -180 : 10);
                SendMessageW(child, TBM_SETRANGEMAX, FALSE, hue ? 180 : 100);
                SetWindowSubclass(child, settingsFormProc, static_cast<UINT_PTR>(SettingsForm::slider), colors);
            }
        }
        for (std::size_t n = 0; n < pageNames.size(); ++n)
            loadSettingsPage(dialog, *draft, static_cast<SettingsPage>(n), editor->settings_);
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
            SetWindowSubclass(spin, settingsFormProc, static_cast<UINT_PTR>(SettingsForm::stepper),
                reinterpret_cast<DWORD_PTR>(draft->colors));
        };
        auto generalSpin = IDC_GENERAL_SPIN_FIRST;
        for (const auto& [field, low, high] : {std::tuple{IDC_WRAP_PADDING, 0, 96}, std::tuple{IDC_PAGE_PADDING, 4, 96},
            std::tuple{IDC_FADE_RADIUS, minFadeRadius, maxFadeRadius}, std::tuple{IDC_BUSY_SIZE, 8, 48},
            std::tuple{IDC_BUSY_X, -48, 72}, std::tuple{IDC_BUSY_Y, -48, 72}})
            addSpin(generalSpin++, field, low, high);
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
        showThemeAdjustments(dialog, *draft, true);
        draft->swatches = draft->themes[draft->themeIndex].adjusted();
        displaySettingsPage(dialog, *draft, SettingsPage::appearance);
        SetFocus(tab);
        draft.release();
        return FALSE;
    }
    const auto draft = reinterpret_cast<SettingsDraft*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    const auto editor = draft->editor;
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(dialog, DWLP_USER, 0);
        editor->themePreview_.reset();
        editor->interfacePreview_.reset();
        delete draft;
        return FALSE;
    }
    const auto preview = [&] {
        draft->swatches = draft->themes[draft->themeIndex].adjusted();
        const auto enabled = draft->previewVisited && IsDlgButtonChecked(dialog, IDC_THEME_PREVIEW) == BST_CHECKED;
        editor->themePreview_ = enabled ? std::optional{draft->swatches} : std::nullopt;
        editor->interfacePreview_ = enabled ? std::optional{draft->interfaceStyle} : std::nullopt;
        const auto palette = editor->palette();
        if (draft->dialogPalette != palette) {
            draft->dialogPalette = palette;
            DeleteObject(draft->canvasBrush);
            DeleteObject(draft->chromeBrush);
            draft->canvasBrush = CreateSolidBrush(palette.canvas);
            draft->chromeBrush = CreateSolidBrush(palette.chrome);
        }
        const BOOL darkCaption = enabled ? draft->themeIndex == 1 : editor->dark_;
        DwmSetWindowAttribute(dialog, 20, &darkCaption, sizeof(darkCaption));
        editor->repaintThemePreview(dialog);
    };
    if (message == WM_HSCROLL && lParam) {
        const auto id = GetDlgCtrlID(reinterpret_cast<HWND>(lParam));
        if (id == IDC_THEME_HUE || id == IDC_THEME_OPACITY) {
            const auto value = static_cast<int>(SendDlgItemMessageW(dialog, id, TBM_GETPOS, 0, 0));
            if (id == IDC_THEME_HUE) draft->themes[draft->themeIndex].hue = value;
            else draft->interfaceStyle.opacity = value;
            showThemeAdjustments(dialog, *draft, false);
            preview();
            return TRUE;
        }
    }
    if (message == WM_MEASUREITEM && reinterpret_cast<const MEASUREITEMSTRUCT*>(lParam)->CtlType == ODT_MENU) {
        editor->measureMenu(*reinterpret_cast<MEASUREITEMSTRUCT*>(lParam));
        return TRUE;
    }
    if (message == WM_PAINT) {
        paintSettings(dialog, *draft);
        return TRUE;
    }
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_CTLCOLORDLG || message == WM_CTLCOLORSTATIC ||
        message == WM_CTLCOLOREDIT || message == WM_CTLCOLORLISTBOX) {
        const auto dc = reinterpret_cast<HDC>(wParam);
        const auto id = GetDlgCtrlID(reinterpret_cast<HWND>(lParam));
        const bool onCanvas = message == WM_CTLCOLOREDIT ||
            (message == WM_CTLCOLORLISTBOX && id != IDC_SETTINGS_TAB) || id == IDC_SHORTCUT_LABEL_FIRST;
        SetBkColor(dc, onCanvas ? draft->colors->canvas : draft->colors->chrome);
        SetTextColor(dc, draft->colors->ink);
        return reinterpret_cast<INT_PTR>(onCanvas ? draft->canvasBrush : draft->chromeBrush);
    }
    if (message == WM_DRAWITEM) {
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (item.CtlType == ODT_MENU) editor->drawMenu(item);
        else if (item.CtlID >= IDC_THEME_SWATCH_FIRST && item.CtlID < IDC_THEME_SWATCH_FIRST + themeColors.size()) drawThemeSwatch(item, *draft);
        else if (item.CtlID == IDC_SETTINGS_TAB) drawSettingsTab(item, *draft);
        else if (item.CtlID == IDC_TOOLBAR_LIST) drawToolbarSettings(item, *draft);
        else if (item.CtlType == ODT_COMBOBOX) drawSettingsCombo(item, *draft);
        else return FALSE;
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
    if (HIWORD(wParam) == CBN_DROPDOWN && lParam) {
        themeComboList(reinterpret_cast<HWND>(lParam), reinterpret_cast<DWORD_PTR>(draft->colors));
        return TRUE;
    }
    if (id == IDC_SETTINGS_TAB && HIWORD(wParam) == LBN_SELCHANGE) {
        const auto page = SendDlgItemMessageW(dialog, IDC_SETTINGS_TAB, LB_GETCURSEL, 0, 0);
        if (page >= 0 && page < static_cast<LRESULT>(SettingsPage::count)) {
            displaySettingsPage(dialog, *draft, static_cast<SettingsPage>(page));
            if (draft->page == SettingsPage::theme) {
                draft->previewVisited = true;
                preview();
            }
        }
        return TRUE;
    }
    if (id == IDC_THEME_VARIANT && HIWORD(wParam) == CBN_SELCHANGE) {
        draft->themeIndex = SendDlgItemMessageW(dialog, IDC_THEME_VARIANT, CB_GETCURSEL, 0, 0) == 1 ? 1 : 0;
        showThemeAdjustments(dialog, *draft, true);
        preview();
        return TRUE;
    }
    if ((id == IDC_THEME_PREVIEW || id == IDC_TOOLBAR_OUTLINES || id == IDC_THEME_TRANSPARENT) && HIWORD(wParam) == BN_CLICKED) {
        draft->interfaceStyle.panelOutlines = IsDlgButtonChecked(dialog, IDC_TOOLBAR_OUTLINES) == BST_CHECKED;
        draft->interfaceStyle.transparentPanels = IsDlgButtonChecked(dialog, IDC_THEME_TRANSPARENT) == BST_CHECKED;
        preview();
        return TRUE;
    }
    if (id >= IDC_THEME_SWATCH_FIRST && id < IDC_THEME_SWATCH_FIRST + themeColors.size() && HIWORD(wParam) == BN_CLICKED) {
        const auto& field = themeColors[id - IDC_THEME_SWATCH_FIRST];
        auto& value = draft->themes[draft->themeIndex].base.*field.value;
        const auto original = value;
        ColorDraft color{editor, draft->colors, field.name, value, [&](COLORREF updated) {
            value = updated;
            preview();
        }};
        if (DialogBoxParamW(editor->instance_, MAKEINTRESOURCEW(IDD_THEME_COLOR), dialog, settingsColorProc,
            reinterpret_cast<LPARAM>(&color)) != IDOK) color.change(original);
        return TRUE;
    }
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
        PresetNameDraft rename{editor, draft->colors, name};
        if (DialogBoxParamW(editor->instance_, MAKEINTRESOURCEW(IDD_PRESET_NAME), dialog, settingsPresetProc,
            reinterpret_cast<LPARAM>(&rename)) != IDOK) return TRUE;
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
    case IDC_RESTORE_PAGE: {
        const Settings defaults;
        if (draft->page == SettingsPage::theme) {
            draft->themes[draft->themeIndex] = defaults.themes[draft->themeIndex];
            draft->interfaceStyle = defaults.interfaceStyle;
            CheckDlgButton(dialog, IDC_THEME_PREVIEW, BST_CHECKED);
            showThemeAdjustments(dialog, *draft, true);
            preview();
        } else {
            loadSettingsPage(dialog, *draft, draft->page, defaults);
            RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
        }
        return TRUE;
    }
    case IDOK: {
        const auto focusField = [&](int field) {
            displaySettingsPage(dialog, *draft, settingsPage(field));
            SetFocus(GetDlgItem(dialog, field));
        };
        auto changes = editor->settings_;
        changes.themes = draft->themes;
        changes.interfaceStyle = draft->interfaceStyle;
        changes.previewTheme = IsDlgButtonChecked(dialog, IDC_THEME_PREVIEW) == BST_CHECKED;
        changes.headerAnimation = static_cast<HeaderAnimation>(SendDlgItemMessageW(dialog, IDC_HEADER, CB_GETCURSEL, 0, 0));
        const auto theme = SendDlgItemMessageW(dialog, IDC_THEME, CB_GETCURSEL, 0, 0);
        changes.systemTheme = theme == 2;
        if (!changes.systemTheme) changes.dark = theme == 1;
        changes.wrap = IsDlgButtonChecked(dialog, IDC_WRAP) == BST_CHECKED;
        BOOL validWrapPadding = FALSE;
        const auto wrapPadding = GetDlgItemInt(dialog, IDC_WRAP_PADDING, &validWrapPadding, FALSE);
        if (!validWrapPadding || wrapPadding > 96) {
            MessageBoxW(dialog, L"Enter a wrap guide padding from 0 to 96.", L"Wrap guide padding", MB_ICONWARNING | MB_OK);
            focusField(IDC_WRAP_PADDING);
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
            focusField(IDC_FADE_RADIUS);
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
            focusField(field);
            return std::nullopt;
        };
        const auto delay = decimal(IDC_CHROME_DELAY, 0.0, 3600.0, L"Enter a hide delay from 0 to 3600 seconds.");
        if (!delay) return TRUE;
        changes.chromeDelayMs = static_cast<int>(std::lround(*delay * 1000.0));
        const auto fade = decimal(IDC_CHROME_FADE, 0.0, 10.0, L"Enter a fade duration from 0 to 10 seconds.");
        if (!fade) return TRUE;
        changes.chromeFadeMs = static_cast<int>(std::lround(*fade * 1000.0));
        for (const auto& [field, value, low, high] : {
            std::tuple{IDC_BUSY_SIZE, &changes.busyCursor.size, 8, 48},
            std::tuple{IDC_BUSY_X, &changes.busyCursor.x, -48, 72},
            std::tuple{IDC_BUSY_Y, &changes.busyCursor.y, -48, 72}}) {
            BOOL parsed = FALSE;
            const auto number = static_cast<int>(GetDlgItemInt(dialog, field, &parsed, TRUE));
            if (!parsed || number < low || number > high) {
                const auto prompt = L"Enter a whole number from " + std::to_wstring(low) + L" to " + std::to_wstring(high) + L".";
                MessageBoxW(dialog, prompt.c_str(), L"Busy pointer", MB_ICONWARNING | MB_OK);
                focusField(field);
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
            focusField(IDC_PAGE_PADDING);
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
                focusField(id);
                return TRUE;
            }
            changes.keys[i] = *parsed;
        }
        int invalid = 0;
        const auto rules = readAnalysis(dialog, invalid);
        if (!rules) {
            MessageBoxW(dialog, L"Check the number range. Multipliers accept signed tenths. Blank-line caps must be positive.", L"Structure analysis", MB_OK | MB_ICONWARNING);
            focusField(invalid);
            return TRUE;
        }
        changes.analysis = *rules;
        changes.toolbar = draft->toolbar;
        changes.toolbar.position = SendDlgItemMessageW(dialog, IDC_TOOLBAR_POSITION, CB_GETCURSEL, 0, 0) == 1 ?
            ToolbarPosition::workspaceEdge : ToolbarPosition::followWrapping;
        changes.preserveInlineTabs = IsDlgButtonChecked(dialog, IDC_PRESERVE_INLINE_TABS) == BST_CHECKED;
        changes.preserveNewlineTabs = IsDlgButtonChecked(dialog, IDC_PRESERVE_NEWLINE_TABS) == BST_CHECKED;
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
            MessageBoxW(dialog, L"Enter a percentage from 1 to 100.", L"Workflow", MB_OK | MB_ICONWARNING);
            focusField(IDC_DRAG_COLLAPSE);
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

INT_PTR CALLBACK Editor::settingsPresetProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto draft = reinterpret_cast<PresetNameDraft*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        const auto field = GetDlgItem(dialog, IDC_PRESET_NAME);
        SetWindowSubclass(field, secondaryEditProc, 1, reinterpret_cast<DWORD_PTR>(draft->editor));
        setupSettingsEdit(field);
        for (const auto id : {IDOK, IDCANCEL})
            SetWindowSubclass(GetDlgItem(dialog, id), settingsButtonProc, 1, reinterpret_cast<DWORD_PTR>(draft->colors));
        SetWindowTextW(field, draft->name.c_str());
        SendMessageW(field, EM_SETLIMITTEXT, 80, 0);
        return TRUE;
    }
    const auto draft = reinterpret_cast<PresetNameDraft*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORDLG) {
        const auto dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, draft->colors->ink);
        SetBkColor(dc, draft->colors->chrome);
        SetDCBrushColor(dc, draft->colors->chrome);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    if (message == WM_MEASUREITEM && reinterpret_cast<const MEASUREITEMSTRUCT*>(lParam)->CtlType == ODT_MENU) {
        draft->editor->measureMenu(*reinterpret_cast<MEASUREITEMSTRUCT*>(lParam));
        return TRUE;
    }
    if (message == WM_DRAWITEM && reinterpret_cast<const DRAWITEMSTRUCT*>(lParam)->CtlType == ODT_MENU) {
        draft->editor->drawMenu(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    if (LOWORD(wParam) == IDCANCEL) EndDialog(dialog, IDCANCEL);
    else if (LOWORD(wParam) == IDOK) {
        wchar_t value[81]{};
        GetDlgItemTextW(dialog, IDC_PRESET_NAME, value, static_cast<int>(std::size(value)));
        std::wstring name(value);
        const auto first = name.find_first_not_of(L" \t");
        if (first == std::wstring::npos) return TRUE;
        name = name.substr(first, name.find_last_not_of(L" \t") - first + 1);
        if (CompareStringOrdinal(name.c_str(), -1, L"(custom)", -1, TRUE) == CSTR_EQUAL) {
            MessageBoxW(dialog, L"Choose a different name for the preset.", L"Preset name", MB_OK | MB_ICONWARNING);
            return TRUE;
        }
        draft->name = std::move(name);
        EndDialog(dialog, IDOK);
    } else return FALSE;
    return TRUE;
}

INT_PTR CALLBACK Editor::settingsColorProc(HWND dialog, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_INITDIALOG) {
        const auto draft = reinterpret_cast<ColorDraft*>(lParam);
        SetWindowLongPtrW(dialog, DWLP_USER, lParam);
        SetWindowTextW(dialog, draft->name);
        const auto hex = GetDlgItem(dialog, IDC_COLOR_HEX);
        SetWindowSubclass(hex, secondaryEditProc, 1, reinterpret_cast<DWORD_PTR>(draft->editor));
        setupSettingsEdit(hex);
        SendMessageW(hex, EM_SETLIMITTEXT, 7, 0);
        for (int n = 0; n < 3; ++n) {
            const auto slider = GetDlgItem(dialog, IDC_COLOR_SLIDER_FIRST + n);
            SendMessageW(slider, TBM_SETRANGEMAX, FALSE, 255);
            SetWindowSubclass(slider, settingsFormProc, static_cast<UINT_PTR>(SettingsForm::slider),
                reinterpret_cast<DWORD_PTR>(draft->colors));
        }
        for (const auto id : {IDOK, IDCANCEL})
            SetWindowSubclass(GetDlgItem(dialog, id), settingsButtonProc, 1, reinterpret_cast<DWORD_PTR>(draft->colors));
        draft->filling = true;
        SetWindowTextW(hex, colorHex(draft->value).c_str());
        positionColorSliders(dialog, draft->value);
        draft->filling = false;
        return TRUE;
    }
    const auto draft = reinterpret_cast<ColorDraft*>(GetWindowLongPtrW(dialog, DWLP_USER));
    if (!draft) return FALSE;
    const auto& colors = *draft->colors;
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(dialog, &paint);
        RECT bounds{};
        GetClientRect(dialog, &bounds);
        fill(dc, bounds, colors.chrome);
        const auto chip = dialogRect(dialog, 133, 14, 94, 17);
        roundRect(dc, chip, MulDiv(7, GetDpiForWindow(dialog), 96), draft->value);
        SetDCBrushColor(dc, colors.line);
        FrameRect(dc, &chip, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(dialog, &paint);
        return TRUE;
    }
    if (message == WM_ERASEBKGND) return TRUE;
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORDLG) {
        const auto dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, colors.ink);
        SetBkColor(dc, colors.chrome);
        SetDCBrushColor(dc, colors.chrome);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    if (message == WM_MEASUREITEM && reinterpret_cast<const MEASUREITEMSTRUCT*>(lParam)->CtlType == ODT_MENU) {
        draft->editor->measureMenu(*reinterpret_cast<MEASUREITEMSTRUCT*>(lParam));
        return TRUE;
    }
    if (message == WM_DRAWITEM && reinterpret_cast<const DRAWITEMSTRUCT*>(lParam)->CtlType == ODT_MENU) {
        draft->editor->drawMenu(*reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
        return TRUE;
    }
    const auto update = [&] {
        draft->change(draft->value);
        RedrawWindow(dialog, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    };
    if (message == WM_HSCROLL && lParam) {
        const auto red = SendDlgItemMessageW(dialog, IDC_COLOR_SLIDER_FIRST, TBM_GETPOS, 0, 0);
        const auto green = SendDlgItemMessageW(dialog, IDC_COLOR_SLIDER_FIRST + 1, TBM_GETPOS, 0, 0);
        const auto blue = SendDlgItemMessageW(dialog, IDC_COLOR_SLIDER_FIRST + 2, TBM_GETPOS, 0, 0);
        draft->value = RGB(red, green, blue);
        draft->filling = true;
        SetDlgItemTextW(dialog, IDC_COLOR_HEX, colorHex(draft->value).c_str());
        draft->filling = false;
        EnableWindow(GetDlgItem(dialog, IDOK), TRUE);
        update();
        return TRUE;
    }
    if (message == WM_COMMAND) {
        switch (LOWORD(wParam)) {
        case IDC_COLOR_HEX:
            if (HIWORD(wParam) == EN_CHANGE && !draft->filling) {
                wchar_t hex[8]{};
                GetDlgItemTextW(dialog, IDC_COLOR_HEX, hex, static_cast<int>(std::size(hex)));
                const auto color = parseColor(hex);
                EnableWindow(GetDlgItem(dialog, IDOK), color.has_value());
                if (color) {
                    draft->value = *color;
                    positionColorSliders(dialog, *color);
                    update();
                }
            }
            return TRUE;
        case IDOK:
            if (!IsWindowEnabled(GetDlgItem(dialog, IDOK))) return TRUE;
            [[fallthrough]];
        case IDCANCEL:
            EndDialog(dialog, LOWORD(wParam));
            return TRUE;
        }
    }
    return FALSE;
}

} // namespace slate
