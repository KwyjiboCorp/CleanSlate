#include "editor.hpp"

#include <imm.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <cstring>
#include <utility>

namespace slate {
namespace {
constexpr int textPadding = 20;

int widthOf(HDC dc, std::wstring_view text) {
    SIZE extent{};
    GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &extent);
    return extent.cx;
}

DWORD CALLBACK streamText(DWORD_PTR cookie, LPBYTE buffer, LONG capacity, LONG* copied) {
    auto& input = *reinterpret_cast<std::wstring_view*>(cookie);
    const auto count = std::min(input.size(), static_cast<std::size_t>(capacity) / sizeof(wchar_t));
    const auto bytes = count * sizeof(wchar_t);
    if (bytes) std::memcpy(buffer, input.data(), bytes);
    input.remove_prefix(count);
    *copied = static_cast<LONG>(bytes);
    return 0;
}
} // namespace

int Editor::pageUnit(int pixels) const { return static_cast<int>(std::lround(pageScale_ * pixels)); }

void Editor::layout() {
    if (!workspace_ || rolled_ || rollStarted_) return;
    if (!uiFont_ || uiDpi_ != dpi_) {
        if (uiFont_) DeleteObject(uiFont_);
        uiFont_ = CreateFontW(-scale(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
        uiDpi_ = dpi_;
    }

    RECT rect{};
    GetClientRect(window_, &rect);
    MoveWindow(workspace_, 0, 0, rect.right, rect.bottom, FALSE);
    layoutWorkspace();
    positionChrome();
}

void Editor::updateFonts() {
    const auto desired = std::max(1, pageUnit(fontSize));
    const auto line = std::max(desired, pageUnit(paperLine));
    if (editFont_ && desired == fontHeight_ && line == plainLine_) return;
    const auto next = editorFont(desired);
    const auto dc = GetDC(workspace_);
    const auto previous = SelectObject(dc, next);
    advance_ = std::max(1, widthOf(dc, L" "));
    SelectObject(dc, previous);
    ReleaseDC(workspace_, dc);
    const auto old = editFont_;
    editFont_ = next;
    if (foldFont_) DeleteObject(foldFont_);
    LOGFONTW italics{};
    GetObjectW(next, sizeof(italics), &italics);
    italics.lfItalic = TRUE;
    foldFont_ = CreateFontIndirectW(&italics);
    fontHeight_ = desired;
    plainLine_ = line;
    configureEdit();
    if (old) DeleteObject(old);
}

void Editor::layoutWorkspace() {
    RECT rect{};
    GetClientRect(workspace_, &rect);
    const bool resizing = workspaceWidth_ != rect.right || workspaceHeight_ != rect.bottom;
    const auto anchor = resizing ? visibleCaretY() : std::nullopt;
    workspaceWidth_ = rect.right;
    workspaceHeight_ = rect.bottom;
    pageScale_ = (dpi_ / 96.0) * settings_.zoom / 100.0;
    const auto previousFoldCount = folded_.size();
    const auto previousColumns = plain_.columns;
    refreshProjection();
    updateFonts();
    layoutViewport();
    if (edit_ && (folded_.size() != previousFoldCount || (!folded_.empty() && plain_.columns != previousColumns)))
        synchronize(false);
    anchorCaretY(anchor);
    positionComposition();
    repaintGutter();
}

void Editor::layoutViewport() {
    const bool responsiveWrap = !settings_.paged && settings_.wrap && settings_.wrapSnap != WrapSnap::never;
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        if (!responsiveWrap) {
            verticalBar_ = (attempt & 1) != 0;
            horizontalBar_ = (attempt & 2) != 0;
        }
        canvasWidth_ = std::max(0, workspaceWidth_ - (verticalBar_ ? scale(scrollbarGutter) : 0));
        canvasHeight_ = std::max(canvasTop(), workspaceHeight_ - scale(statusHeight + (horizontalBar_ ? scrollbarGutter : 0)));
        if (settings_.paged) {
            spread_ = arrangePages(pages(), canvasWidth_);
        } else if (settings_.wrap && plain_.columns != wrapColumns()) {
            virtualCaret_.reset();
            activeRow_.reset();
            if (folded_.empty()) updatePlainLayout();
            else {
                invalidateFolds();
                refreshProjection();
            }
        }
        if (!settings_.paged && settings_.wrap) plain_.width = plainWrapWidth();
        if (placement_) {
            updatePlacementLayout();
            if (settings_.paged) placement_->spread = arrangePages(placement_->pages, canvasWidth_);
        }
        const bool horizontal = scrollbar(true).limit > 0;
        const bool vertical = scrollbar(false).limit > 0;
        if ((horizontal == horizontalBar_ && vertical == verticalBar_) || attempt == 3) break;
        horizontalBar_ = horizontal;
        verticalBar_ = vertical;
    }
    viewportScroll_.x = std::clamp<LONG>(viewportScroll_.x, 0, scrollbar(true).limit);
    viewportScroll_.y = std::clamp<LONG>(viewportScroll_.y, 0, scrollbar(false).limit);
    refreshToolbar();
}

void Editor::configureEdit() {
    if (!editFont_) return;
    const auto previous = std::exchange(synchronizing_, true);
    SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(editFont_), 0);
    synchronizing_ = previous;
}

int Editor::marginOffset() const {
    const auto margin = !maximized_ && settings_.minimumWindowedMargin ? windowedMargin_.value_or(0) : settings_.margin;
    return std::max(scale(sectionGutterWidth), MulDiv(canvasWidth_, margin, 1000));
}

int Editor::plainTextOrigin() const { return marginOffset() + scale(gutterWidth + 10); }

int Editor::plainTop() const { return canvasTop() + scale(textPadding); }

RECT Editor::plainBody() const {
    return {plainTextOrigin() - viewportScroll_.x,
        plainTop() - viewportScroll_.y, canvasWidth_ - scale(16), workspaceHeight_};
}

RECT Editor::marginGrip() const {
    const int x = marginOffset() + scale(7);
    return {x, canvasTop(), x + scale(7), canvasHeight_};
}

void Editor::positionComposition() {
    if (!composing_) return;
    if (const auto context = ImmGetContext(edit_)) {
        auto point = caretAt(document_.selection().start, activePage_);
        MapWindowPoints(workspace_, edit_, &point, 1);
        COMPOSITIONFORM position{CFS_POINT, point, {}};
        CANDIDATEFORM candidates{0, CFS_EXCLUDE, {point.x, point.y + plainLine_},
            {point.x, point.y, point.x + 1, point.y + plainLine_}};
        ImmSetCompositionWindow(context, &position);
        ImmSetCandidateWindow(context, &candidates);
        ImmReleaseContext(edit_, context);
    }
}

std::size_t Editor::pageAt(Offset offset) const {
    return pageIndexAt(pages(), offset);
}

Range Editor::editSelection() const {
    CHARRANGE range{};
    SendMessageW(edit_, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&range));
    return {static_cast<Offset>(std::max(0L, range.cpMin)), static_cast<Offset>(std::max(0L, range.cpMax))};
}

Offset Editor::inputToDisplay(Offset offset) const {
    return inputPaged_ ? pages()[inputPage_].toSource(offset) :
        inputRange_.start + std::min(offset, inputRange_.length());
}

void Editor::captureSelection() {
    if (synchronizing_ || editing_ || composing_ || extendedSelection_ || drag_ || placement_ ||
        retainedSelection_ || !selectedRanges_.empty()) return;
    const auto range = editSelection();
    const auto old = document_.selection();
    // An unchanged native selection may represent a caret inside a folded range.
    const auto nativeOf = [&](Offset source) {
        const auto display = projection_.toDisplay(source);
        return inputPaged_ ? pages()[inputPage_].toVisual(display) : display - inputRange_.start;
    };
    if (range == Range{nativeOf(old.start), nativeOf(old.end)}) return;
    selectText({projection_.toSource(inputToDisplay(range.start)), projection_.toSource(inputToDisplay(range.end))});
    activeRow_.reset();
    verticalGoal_.reset();
    if (!range.length()) selectionBackward_ = false;
    updateIndicators();
    resetCaretBlink();
}

std::wstring Editor::editText() const {
    GETTEXTLENGTHEX length{GTL_NUMCHARS | GTL_PRECISE, 1200};
    const auto count = SendMessageW(edit_, EM_GETTEXTLENGTHEX, reinterpret_cast<WPARAM>(&length), 0);
    if (count < 0) return {};
    std::wstring buffer(static_cast<Offset>(count) + 1, L'\0');
    GETTEXTEX request{};
    request.cb = static_cast<DWORD>(buffer.size() * sizeof(wchar_t));
    request.flags = GT_DEFAULT;
    request.codepage = 1200;
    const auto copied = SendMessageW(edit_, EM_GETTEXTEX, reinterpret_cast<WPARAM>(&request),
        reinterpret_cast<LPARAM>(buffer.data()));
    if (copied < 0) return {};
    buffer.resize(static_cast<Offset>(copied));
    return normalize(buffer);
}

void Editor::setEditText(std::wstring_view text) {
    const auto input = lineEndings(text, Newline::crlf);
    const auto previous = std::exchange(synchronizing_, true);
    // Stream as Unicode so literal RTF remains plain text.
    auto units = std::wstring_view(input);
    EDITSTREAM stream{reinterpret_cast<DWORD_PTR>(&units), 0, streamText};
    SendMessageW(edit_, EM_STREAMIN, SF_TEXT | SF_UNICODE, reinterpret_cast<LPARAM>(&stream));
    synchronizing_ = previous;
}

void Editor::syncInput(Range display, Offset caret) {
    std::wstring nativePlainText;
    std::wstring_view text;
    if (settings_.paged) {
        const auto& page = pages()[activePage_];
        inputRange_ = page.source();
        text = page.display;
    } else {
        // Rich Edit receives a small context window for typing and IME. It never
        // lays out or paints the document, even for very long logical lines.
        constexpr Offset radius = 2048;
        const auto& projected = projection_.text;
        const auto block = caret / radius * radius;
        const auto start = block > 0 ? previousGlyph(projected, block) : 0;
        const auto end = std::min(projected.size(), block + 2 * radius);
        inputRange_ = {start, nextGlyph(projected, end)};
        text = segment(projected, inputRange_);
        if (text.find(pageBreakCharacter) != text.npos) {
            // Rich Edit sees a line boundary at the same offset. CleanSlate
            // keeps the form feed in its document and pagination models.
            nativePlainText.assign(text);
            std::replace(nativePlainText.begin(), nativePlainText.end(), pageBreakCharacter, L'\n');
            text = nativePlainText;
        }
    }
    inputPaged_ = settings_.paged;
    inputPage_ = activePage_;
    extendedSelection_ = display.start < inputRange_.start || display.end > inputRange_.end;
    if (inputText_ != text) {
        inputText_.assign(text);
        setEditText(inputText_);
    }
    const auto nativeOf = [&](Offset offset) {
        return inputPaged_ ? pages()[inputPage_].toVisual(offset) : std::clamp(offset, inputRange_.start, inputRange_.end) - inputRange_.start;
    };
    const auto first = nativeOf(display.start);
    const auto last = nativeOf(display.end);
    SendMessageW(edit_, EM_SETSEL, selectionBackward_ ? last : first, selectionBackward_ ? first : last);
}

void Editor::synchronize(bool showCaret, std::optional<std::size_t> preferredPage,
                         std::optional<std::size_t> preferredRow) {
    const auto previous = std::exchange(synchronizing_, true);
    const auto oldRevision = projectionRevision_;
    refreshProjection();
    if (oldRevision != projectionRevision_) layoutViewport();
    const auto selection = document_.selection();
    const Range range{projection_.toDisplay(selection.start), projection_.toDisplay(selection.end)};
    const auto sourceCaret = selectionBackward_ ? selection.start : selection.end;
    const auto caret = projection_.toDisplay(sourceCaret);
    activePage_ = settings_.paged ? pageAt(caret) : 0;
    if (settings_.paged && preferredPage && *preferredPage < pages().size()) {
        const auto source = pages()[*preferredPage].source();
        if (source.start <= caret && caret <= source.end) activePage_ = *preferredPage;
    }
    activeRow_ = preferredPage == activePage_ ? preferredRow : std::nullopt;
    syncInput(range, caret);
    if (showCaret) {
        const auto position = caretAt(sourceCaret, activePage_);
        const int pad = scale(12);
        const int top = canvasTop() + pad;
        const int left = settings_.paged ? pad : marginOffset() + scale(gutterWidth + 10);
        auto scroll = viewportScroll_;
        if (position.x < left) scroll.x += position.x - left;
        else if (position.x >= canvasWidth_ - pad) scroll.x += position.x - canvasWidth_ + pad;
        if (position.y < top) scroll.y += position.y - top;
        else if (position.y + plainLine_ > canvasHeight_ - pad) scroll.y += position.y + plainLine_ - canvasHeight_ + pad;
        scrollTo(scroll);
    }
    if (showCaret && GetActiveWindow() == window_) SetFocus(edit_);
    structureLevel_ = std::min(structureLevel_, document_.structure().levelCount());
    synchronizing_ = previous;
    positionComposition();
    resetCaretBlink();
    updateIndicators();
}

HistoryView Editor::historyView() const {
    auto rectangles = retainedRectangles_;
    if (!rectanglePieces_.empty()) rectangles.push_back(rectanglePieces_);
    return {document_.selection(), selectionBackward_, selectedRanges_, folded_, std::move(rectangles),
        steppedFragments_, handleAnchor_, sectionCycle_, handleSequence_, keyboardMoveLevel_, handleAnchorHigher_};
}

void Editor::recordSelection(HistoryView before) {
    const auto now = document_.selection();
    if ((before.selection.length() || now.length() || !before.ranges.empty() || !selectedRanges_.empty()) &&
        (before.selection != now || before.ranges != selectedRanges_ || before.backward != selectionBackward_)) {
        document_.recordView(std::move(before));
        typing_ = false;
    }
}

void Editor::finishSelectionGesture() {
    if (auto before = std::exchange(selectionGesture_, std::nullopt)) recordSelection(std::move(*before));
}

void Editor::restoreHistory(HistoryView view) {
    typing_ = false;
    clearMultipleSelection();
    selectionBackward_ = view.backward;
    selectedRanges_ = std::move(view.ranges);
    folded_ = std::move(view.folds);
    retainedRectangles_ = std::move(view.rectangles);
    steppedFragments_ = std::move(view.fragments);
    handleAnchor_ = view.handle;
    handleAnchorHigher_ = view.higher;
    sectionCycle_ = view.section;
    handleSequence_ = std::move(view.sequence);
    keyboardMoveLevel_ = view.moveLevel;
    invalidateFolds();
    synchronize(false);
    updateTitle();
}

void Editor::selectText(Range range) {
    clearMultipleSelection();
    if (range != document_.selection()) clearSectionCycle();
    document_.select(range);
}

void Editor::select(Range range, bool showCaret) {
    typing_ = false;
    verticalGoal_.reset();
    selectText(range);
    synchronize(showCaret);
}

void Editor::replace(Range span, std::wstring_view inserted, bool consecutive, std::optional<std::size_t> preferredPage) {
    const auto beforeView = historyView();
    std::wstring padded;
    std::size_t trailingBreak = 0;
    if (const auto point = std::exchange(virtualCaret_, std::nullopt);
        point && !span.length() && span.start == gridOffset(*point) && !inserted.empty()) {
        const auto count = gridRowCount();
        const auto row = gridRow(point->line).text;
        const auto columns = point->line < count ? gridColumns(segment(projection_.text, row)) : 0;
        if (point->line >= count) padded.append(point->line - count + 1, L'\n');
        if (point->column > columns) padded.append(point->column - columns, L' ');
        padded.append(inserted);
        // Keep the following visual row after the padded text at a soft-wrap boundary.
        if (point->line + 1 < count && row.end == gridRow(point->line + 1).text.start && !hardLineBreak(padded.back())) {
            padded += L'\n';
            trailingBreak = 1;
        }
        inserted = padded;
    }
    const bool changed = segment(document_.text(), span) != inserted;
    const auto careted = span.start + inserted.size() - trailingBreak;
    const auto now = GetTickCount64();
    const auto merge = consecutive && typing_ && now - lastEdit_ < 650 &&
        (span.start == lastCaret_ || span.end == lastCaret_);
    typing_ = consecutive && changed;
    verticalGoal_.reset();
    lastEdit_ = now;
    lastCaret_ = careted;
    selectionBackward_ = false;
    if (changed || document_.selection() != Range{careted, careted}) clearSectionCycle();
    if (changed) {
        expandForEdit(span);
        shiftFolds(span, inserted.size());
    }
    std::optional<Range> oldLines;
    if (changed && printRevision_ == document_.revision() && document_.pageBreaks().empty() &&
        inserted.find(pageBreakCharacter) == inserted.npos) {
        const auto& lines = document_.lines();
        oldLines = {lines[document_.lineAt(span.start).line].start, lines[document_.lineAt(span.end).line].end};
    }
    document_.rememberView(beforeView);
    document_.replace(span, inserted, {careted, careted}, merge);
    if (oldLines) {
        const auto end = oldLines->end - span.length() + inserted.size();
        const auto replacement = makePages(segment(document_.text(), {oldLines->start, end}));
        replacePrintedLines(printed_, replacement, document_.text(), *oldLines, end);
        printRevision_ = document_.revision();
    }
    synchronize(true, preferredPage);
    updateTitle();
}

void Editor::applyEdit(bool fromComposition) {
    if (busy()) return;
    if (synchronizing_ || composing_ || drag_) return;
    const auto current = editText();
    const auto previous = std::wstring_view(inputText_);
    if (current == previous) return;
    const auto caret = editSelection().start;
    const auto before = hasBefore_ ? before_ : Range{previous.size(), previous.size()};
    const auto change = difference(previous, current, before, caret);
    hasBefore_ = false;
    auto span = change.replaced;
    span = {inputToDisplay(span.start), inputToDisplay(span.end)};
    if (!extendedSelection_) {
        span = {projection_.toSource(span.start), projection_.toSource(span.end)};
    } else span = document_.selection();
    inputText_ = current;
    if (overtypeInput_) span = overtypeSpan(span, change.inserted);
    if (fromComposition) span = preserveInlineTab(span, change.inserted);
    replace(span, change.inserted, before.length() == 0, activePage_);
}

Range Editor::overtypeSpan(Range span, std::wstring_view inserted) const {
    if (!overtyping_ || virtualCaret_ || span.length()) return span;
    const auto& text = document_.text();
    for (Offset n = 0; n < inserted.size() && span.end < text.size() &&
         !hardLineBreak(inserted[n]) && !hardLineBreak(text[span.end]); n = nextGlyph(inserted, n)) {
        if (settings_.preserveInlineTabs && text[span.end] == L'\t' && inserted[n] != L'\t') break;
        const auto next = nextGlyph(text, span.end);
        if (std::any_of(projection_.folds.begin(), projection_.folds.end(), [&](const Projection::Fold& fold) {
            return span.end < fold.source.end && fold.source.start < next;
        })) break;
        span.end = next;
    }
    return span;
}

LRESULT CALLBACK Editor::editProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                 UINT_PTR subclass, DWORD_PTR data) {
    const auto editor = reinterpret_cast<Editor*>(data);
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, editProc, subclass);
        return DefSubclassProc(hwnd, message, wParam, lParam);
    }
    const auto result = editor->editMessage(message, wParam, lParam);
    switch (message) {
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_CHAR: case WM_KEYDOWN: case WM_KEYUP: case WM_TIMER:
    case WM_SETTEXT: case WM_SETFONT: case EM_SETSEL: case EM_EXSETSEL: case EM_STREAMIN: case EM_REPLACESEL:
    case WM_IME_STARTCOMPOSITION: case WM_IME_COMPOSITION: case WM_IME_ENDCOMPOSITION: {
        GUITHREADINFO info{};
        info.cbSize = sizeof(info);
        if (GetGUIThreadInfo(GetCurrentThreadId(), &info) && info.hwndCaret == hwnd) DestroyCaret();
        break;
    }
    }
    return result;
}

LRESULT Editor::editMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (busy() && (message == WM_CHAR || message == WM_CLEAR || message == WM_IME_STARTCOMPOSITION)) return 0;
    if ((GetKeyState(VK_LMENU) & 0x8000) &&
        !((GetKeyState(VK_CONTROL) | GetKeyState(VK_SHIFT)) & 0x8000) &&
        ((message == WM_SYSKEYDOWN && wParam == 'X') ||
         (message == WM_SYSCHAR && (wParam == L'x' || wParam == L'X')))) return 0;
    switch (message) {
    case WM_WINDOWPOSCHANGING: {
        auto& position = *reinterpret_cast<WINDOWPOS*>(lParam);
        position.flags &= ~SWP_SHOWWINDOW;
        position.cx = position.cy = 0;
        return 0;
    }
    case WM_STYLECHANGING:
        if (wParam == static_cast<WPARAM>(GWL_STYLE)) {
            reinterpret_cast<STYLESTRUCT*>(lParam)->styleNew &= ~WS_VISIBLE;
            return 0;
        }
        break;
    case WM_PAINT: ValidateRect(edit_, nullptr); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PRINT: case WM_PRINTCLIENT: return 0;
    case WM_NCHITTEST: return HTTRANSPARENT;
    }
    if (message == WM_SETFOCUS) {
        symbolInsertionTarget_ = nullptr;
        resetCaretBlink();
    }
    if (message == WM_KILLFOCUS) {
        KillTimer(window_, caretTimer);
        repaintGutter();
    }
    if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) return wheel(message, wParam, lParam);
    if (!synchronizing_ && !drag_) {
        if (((message == WM_CHAR && wParam >= 32) || message == WM_IME_STARTCOMPOSITION) && !resolvePlacement()) return 0;
        if (message == WM_CHAR && !composing_ && (wParam >= 32 || wParam == L'\t')) {
            const auto code = static_cast<wchar_t>(wParam);
            if (code >= 0xd800 && code <= 0xdbff) {
                pendingSurrogate_ = code;
                return 0;
            }
            std::wstring inserted;
            if (pendingSurrogate_ && code >= 0xdc00 && code <= 0xdfff) inserted += *pendingSurrogate_;
            pendingSurrogate_.reset();
            if (inserted.empty() && code >= 0xdc00 && code <= 0xdfff) return 0;
            inserted += code;
            captureSelection();
            typeText(inserted, true);
            return 0;
        }
        if (message == WM_CHAR && wParam == L'\r' && !composing_) {
            captureSelection();
            insertLineBreak(false);
            return 0;
        }
        if (message == WM_COPY || message == WM_CUT) { run(message == WM_CUT ? Action::cut : Action::copy); return 0; }
        if (message == WM_PASTE) { run(Action::paste); return 0; }
        if (message == WM_UNDO || message == EM_UNDO || message == EM_REDO) {
            return run(message == EM_REDO ? Action::redo : Action::undo);
        }
        if (message == WM_IME_STARTCOMPOSITION) {
            captureSelection();
            if (!folded_.empty()) {
                auto before = historyView();
                expandForEdit(document_.selection());
                if (before.folds != folded_) document_.recordView(std::move(before));
            }
            before_ = editSelection();
            hasBefore_ = true;
            composing_ = true;
            positionComposition();
        }
        if (message == WM_IME_COMPOSITION && (lParam & (GCS_COMPSTR | GCS_RESULTSTR))) {
            composition_.clear();
            if (lParam & GCS_COMPSTR) {
                if (const auto context = ImmGetContext(edit_)) {
                    const auto bytes = ImmGetCompositionStringW(context, GCS_COMPSTR, nullptr, 0);
                    if (bytes > 0) {
                        composition_.resize(bytes / sizeof(wchar_t));
                        ImmGetCompositionStringW(context, GCS_COMPSTR, composition_.data(), bytes);
                    }
                    ImmReleaseContext(edit_, context);
                }
            }
            repaintGutter();
        }
        if (message == WM_IME_ENDCOMPOSITION) {
            const auto result = DefSubclassProc(edit_, message, wParam, lParam);
            composing_ = false;
            composition_.clear();
            overtypeInput_ = overtyping_;
            applyEdit(true);
            overtypeInput_ = false;
            positionComposition();
            repaintGutter();
            return result;
        }
        if (!composing_ && (message == WM_CHAR || (message == WM_KEYDOWN && wParam == VK_DELETE) || message == WM_CLEAR)) {
            captureSelection();
            before_ = editSelection();
            hasBefore_ = true;
            const auto previous = std::exchange(editing_, true);
            const auto result = DefSubclassProc(edit_, message, wParam, lParam);
            editing_ = previous;
            hasBefore_ = false;
            captureSelection();
            return result;
        }
    }
    const auto result = DefSubclassProc(edit_, message, wParam, lParam);
    if (message == WM_IME_STARTCOMPOSITION || message == WM_IME_COMPOSITION) positionComposition();
    return result;
}

bool Editor::pageKey(UINT key, unsigned mods) {
    if (composing_ || (mods & alt)) return false;
    if (!selectedRanges_.empty() && !(mods & shift) && (key == VK_BACK || key == VK_DELETE)) {
        replaceSelected({});
        return true;
    }
    const auto before = historyView();
    if (!selectedRanges_.empty() && (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN ||
        key == VK_HOME || key == VK_END || key == VK_PRIOR || key == VK_NEXT)) clearMultipleSelection();
    if (key == VK_INSERT && mods == 0) {
        overtyping_ = !overtyping_;
        virtualCaret_.reset();
        layoutViewport();
        pendingSurrogate_.reset();
        typing_ = false;
        resetCaretBlink();
        return true;
    }
    const auto range = document_.selection();
    const auto& text = document_.text();
    const auto caret = selectionBackward_ ? range.start : range.end;
    const auto anchor = selectionBackward_ ? range.end : range.start;
    if (overtyping_ && !range.length() && !(mods & shift) && gridNavigationKey(key)) {
        const auto current = virtualCaret_ ? *virtualCaret_ : gridAt(caret);
        auto target = navigateGrid(current, key, (mods & control) != 0);
        if (!virtualCaret_ && !(mods & control) && (key == VK_LEFT || key == VK_RIGHT)) {
            // A tab occupies several cells but has a single source position.
            const auto view = segment(projection_.text, gridRow(current.line).text);
            if (key == VK_RIGHT && current.column < gridColumns(view))
                target.column = nextColumn(view[columnOffset(view, current.column)], current.column);
            else if (key == VK_LEFT && caret && current.column)
                target = gridAt(previousGlyph(text, caret));
        }
        if (!(mods & control) && key == VK_LEFT && !current.column && current.line) {
            const auto previous = current.line - 1;
            target = {previous, previous < gridRowCount() ?
                gridColumns(segment(projection_.text, gridRow(previous).text)) : 0};
        }
        if (!(mods & control) && key == VK_RIGHT && (settings_.paged || settings_.wrap)) {
            const auto limit = settings_.paged ? (paperWidth - 2 * paperMargin) / std::max(1, asciiAdvance_) : wrapColumns();
            if (current.column >= static_cast<Offset>(std::max(1, limit)) && current.line < gridRowCount() + 999)
                target = {current.line + 1, 0};
        }
        moveOverwriteCaret(target);
        recordSelection(before);
        return true;
    }
    if (virtualCaret_ && !(mods & shift) && (key == VK_BACK || key == VK_DELETE)) {
        if (key == VK_BACK) moveOverwriteCaret(navigateGrid(*virtualCaret_, VK_LEFT, false));
        return true;
    }
    const auto display = projection_.toDisplay(caret);
    auto row = settings_.paged ? pages()[activePage_].rowAt(display, activeRow_) : plainLineAt(display);
    if (!settings_.paged && activeRow_ && *activeRow_ < plain_.rows.size()) {
        const auto preferred = plain_.rows[*activeRow_];
        if (preferred.start <= display && display <= preferred.end) row = *activeRow_;
    }
    const auto here = settings_.paged ? pages()[activePage_].rows[row].source : plain_.rows[row];
    const auto wordTarget = [&](bool left) {
        auto position = caret;
        const auto word = [](wchar_t unit) { return std::iswalnum(unit) || unit == L'_'; };
        if (left) {
            while (position && !word(text[position - 1])) position = previousGlyph(text, position);
            while (position && word(text[position - 1])) position = previousGlyph(text, position);
        } else {
            while (position < text.size() && word(text[position])) position = nextGlyph(text, position);
            while (position < text.size() && !word(text[position])) position = nextGlyph(text, position);
        }
        return position;
    };
    const bool extend = (mods & shift) != 0;
    std::optional<Offset> target;
    std::optional<std::size_t> destination;
    std::optional<std::size_t> destinationRow;
    bool vertical = false;

    if (key == VK_HOME || key == VK_END) {
        if (mods & control) target = key == VK_HOME ? 0 : text.size();
        else {
            target = projection_.toSource(key == VK_HOME ? here.start : here.end);
            destination = activePage_;
            destinationRow = row;
        }
    } else if ((mods & control) && (key == VK_UP || key == VK_DOWN)) {
        const auto line = document_.lineAt(caret).line;
        const auto& lines = document_.lines();
        if (key == VK_UP) target = caret == lines[line].start && line ? lines[line - 1].start : lines[line].start;
        else target = line + 1 < lines.size() ? lines[line + 1].start : text.size();
        target = projection_.toSource(projection_.toDisplay(*target));
    } else {
        if (key == VK_LEFT || key == VK_RIGHT) {
            const bool left = key == VK_LEFT;
            if (!extend && range.length()) target = left ? range.start : range.end;
            else {
                target = mods & control ? wordTarget(left) : left ? previousGlyph(text, caret) : nextGlyph(text, caret);
                for (const auto& fold : projection_.folds) {
                    if (fold.source.start <= *target && *target <= fold.source.end &&
                        (left ? caret > fold.source.start && caret <= fold.source.end
                              : caret >= fold.source.start && caret < fold.source.end)) {
                        target = left ? fold.source.start : fold.source.end;
                        break;
                    }
                }
            }
        } else if (key == VK_UP || key == VK_DOWN || key == VK_PRIOR || key == VK_NEXT) {
            vertical = true;
            const bool up = key == VK_UP || key == VK_PRIOR;
            auto nextPage = activePage_;
            auto line = row;
            int steps = key == VK_UP || key == VK_DOWN ? 1 : std::max(1, (canvasHeight_ - canvasTop()) / plainLine_ - 1);
            if (mods & control) return false;
            if (!settings_.paged) {
                line = up ? line - std::min<std::size_t>(line, steps) :
                    std::min(plain_.rows.size() - 1, line + steps);
            } else while (steps--) {
                if (up) {
                    if (line > 0) --line;
                    else if (nextPage > 0) line = pages()[--nextPage].rows.size() - 1;
                    else break;
                } else {
                    if (line + 1 < pages()[nextPage].rows.size()) ++line;
                    else if (nextPage + 1 < pages().size()) { ++nextPage; line = 0; }
                    else break;
                }
            }
            const auto body = settings_.paged ? pageBody(nextPage) : plainBody();
            const auto left = settings_.paged ? pageBody(activePage_).left : body.left;
            if (!verticalGoal_) verticalGoal_ = caretAt(caret, activePage_).x - left;
            const auto hit = offsetAt({body.left + *verticalGoal_, body.top + pageUnit(static_cast<int>(line) * paperLine) + 1}, nextPage);
            target = hit.offset;
            destination = nextPage;
            destinationRow = hit.row;
        } else if (!extend && (key == VK_BACK || key == VK_DELETE)) {
            const bool back = key == VK_BACK;
            const auto bound = mods & control ? wordTarget(back) : back ? previousGlyph(text, caret) : nextGlyph(text, caret);
            const Range deleted = range.length() ? range : Range{std::min(bound, caret), std::max(bound, caret)};
            if (deleted.length()) replace(deleted, {}, !range.length(), activePage_);
            return true;
        }
    }

    if (!target) return false;
    if (!vertical) verticalGoal_.reset();
    selectionBackward_ = extend && *target < anchor;
    const auto next = extend ? Range{std::min(anchor, *target), std::max(anchor, *target)} : Range{*target, *target};
    typing_ = false;
    selectText(next);
    synchronize(true, destination, destinationRow);
    recordSelection(before);
    return true;
}

bool Editor::selectParagraphOnThirdClick(POINT point) {
    const auto click = std::exchange(paragraphDoubleClick_, std::nullopt);
    if (!click || GetTickCount64() - click->time > GetDoubleClickTime() ||
        std::abs(point.x - click->point.x) * 2 > GetSystemMetricsForDpi(SM_CXDOUBLECLK, dpi_) ||
        std::abs(point.y - click->point.y) * 2 > GetSystemMetricsForDpi(SM_CYDOUBLECLK, dpi_)) return false;
    const auto target = textUnder(point);
    const auto& paragraphs = document_.structure().paragraphs;
    if (!target || click->paragraph >= paragraphs.size()) return false;
    const auto paragraph = paragraphs[click->paragraph];
    const auto offset = offsetAt(point, *target).offset;
    if (offset < paragraph.start || offset > paragraph.end) return false;
    if (GetKeyState(VK_CONTROL) & 0x8000) {
        retainSelectionForClick();
        setMultipleSelection(paragraph);
        retainedSelection_.reset();
        synchronize();
    } else select(paragraph);
    return true;
}

LRESULT Editor::workspaceMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    if (busy() && (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK ||
        message == WM_MBUTTONDOWN || message == WM_MBUTTONDBLCLK || message == WM_RBUTTONUP)) return 0;
    LRESULT toolResult{};
    if (toolInputMessage(message, wParam, lParam, toolResult)) return toolResult;
    switch (message) {
    case WM_PAINT: renderWorkspace(); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lParam) == edit_ && HIWORD(wParam) == EN_CHANGE) applyEdit();
        return 0;
    case WM_NOTIFY:
        if (const auto* notification = reinterpret_cast<NMHDR*>(lParam);
            notification->hwndFrom == edit_ && notification->code == EN_SELCHANGE) captureSelection();
        return 0;
    case WM_LBUTTONDOWN: {
        if (autoscroll_) {
            endAutoscroll();
            return 0;
        }
        finishHandleClick(true);
        cancelPlacementClipboard();
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (!placement_ && toolbarPress(point)) return 0;
        if (placementPress(point)) return 0;
        if (const auto fold = foldMarkerAt(point)) {
            toggleFoldAt(*fold);
            return 0;
        }
        const auto wrap = wrapGrip();
        if (PtInRect(&wrap, point)) {
            if (settings_.wrapSnap == WrapSnap::pageWidth) return 0;
            wrapGrab_ = true;
            wrapGrabSnapped_ = wrapSnapped();
            wrapAnchor_ = point.x - (wrap.left + wrap.right) / 2;
            SetCapture(workspace_);
            return 0;
        }
        const auto grip = marginGrip();
        if (!settings_.paged && PtInRect(&grip, point)) {
            marginGrab_ = true;
            marginAnchor_ = point.x - marginOffset();
            SetCapture(workspace_);
            return 0;
        }
        if (scrollPress(point)) return 0;
        const auto handle = handleAt(point);
        const auto fold = foldBlockAt(point);
        if (handle && (!fold || PtInRect(&handle->icon, point))) {
            beginDrag(*handle, point, wParam);
        } else if (fold) {
            const auto paragraph = groupAt(document_.structure().paragraphs, fold->start);
            beginDrag({paragraph, pageUnder(point).value_or(0), false, {}}, point, wParam);
        } else {
            selectionGesture_ = historyView();
            if ((GetKeyState(VK_MENU) & 0x8000) || !selectParagraphOnThirdClick(point)) {
                if ((wParam & MK_CONTROL) || (GetKeyState(VK_CONTROL) & 0x8000) ||
                    (GetKeyState(VK_MENU) & 0x8000) || !beginTextDrag(point)) clickPage(point, wParam);
                else selectionGesture_.reset();
            }
            if (!mouseSelection_ && !rectangleGrab_) finishSelectionGesture();
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (!placement_ && toolbarDoubleClick(point)) return 0;
        if (placementPress(point)) return 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        const auto handle = handleAt(point);
        const auto fold = foldBlockAt(point);
        if (fold && (!handle || !PtInRect(&handle->icon, point))) return 0;
        if (handle) {
            finishHandleClick(false);
            if (drag_) finishDrag(false);
            const bool selecting = alt || (wParam & (MK_CONTROL | MK_SHIFT)) ||
                (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_SHIFT) & 0x8000);
            if (!selecting) {
                if (handle->higher) toggleFoldAt(handleKey(*handle));
                else if (settings_.workflow.selectParentOnDoubleClick) {
                    if (const auto parent = parentSection(handle->paragraph))
                        selectHandle(*parent, false);
                }
            }
        } else {
            selectionGesture_ = historyView();
            if (alt) { clickPage(point, wParam); return 0; }
            if (const auto page = textUnder(point)) {
                const auto& text = document_.text();
                const auto offset = offsetAt(point, *page).offset;
                const auto& paragraphs = document_.structure().paragraphs;
                if (!paragraphs.empty())
                    paragraphDoubleClick_ = DoubleClick{point, groupAt(paragraphs, offset), GetTickCount64()};
                auto start = offset;
                auto end = offset;
                const auto word = [](wchar_t character) { return std::iswalnum(character) || character == L'_'; };
                while (start && word(text[start - 1])) --start;
                while (end < text.size() && word(text[end])) ++end;
                if (start == end && end < text.size()) end = nextGlyph(text, end);
                if ((wParam & MK_CONTROL) || (GetKeyState(VK_CONTROL) & 0x8000)) {
                    if (!retainedSelection_) retainSelectionForClick();
                    setMultipleSelection({start, end});
                    retainedSelection_.reset();
                    synchronize();
                } else select({start, end});
            }
            finishSelectionGesture();
        }
        return 0;
    }
    case WM_MBUTTONDOWN:
    case WM_MBUTTONDBLCLK: {
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (autoscroll_) endAutoscroll();
        else if (!drag_ && toolHit(point).part != ToolPart::none) return 0;
        else if (!drag_ && !placement_ && !textDrag_ && !mouseSelection_ && !rectangleGrab_ &&
                 !marginGrab_ && !wrapGrab_ && !scrollGrab_) {
            if (const auto handle = handleAt(point)) {
                finishHandleClick(false);
                toggleFoldAt(handleKey(*handle));
            } else if (const auto fold = foldBlockAt(point)) toggleFoldAt(*fold);
            else beginAutoscroll(point);
        } else if (drag_ && drag_->moved && !drag_->settling) beginAutoscroll(point);
        return 0;
    }
    case WM_MBUTTONUP:
        return 0;
    case WM_MOUSEMOVE: {
        updateToolbarPointer();
        const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (toolbarMove(point)) return 0;
        if (symbolScrollGrab_) scrollSymbolsToPointer(point);
        else if (placement_ && placement_->grab) placementDrag(point);
        else if (wrapGrab_) moveWrapGrip(point);
        else if (marginGrab_) {
            const auto anchor = visibleCaretY();
            const auto oldFoldCount = folded_.size();
            const auto oldColumns = plain_.columns;
            const auto margin = std::clamp(MulDiv(point.x - marginAnchor_, 1000, std::max(1, canvasWidth_)), 0, 333);
            if (!maximized_ && settings_.minimumWindowedMargin) windowedMargin_ = margin;
            else settings_.margin = margin;
            layoutViewport();
            if (oldFoldCount && (oldFoldCount != folded_.size() || oldColumns != plain_.columns))
                synchronize(false);
            anchorCaretY(anchor);
            positionComposition();
            repaintGutter();
        } else if (scrollGrab_) scrollDrag(point);
        else if (drag_) dragTo(point);
        else if (textDrag_) moveTextDrag(point);
        else if (mouseSelection_ || rectangleGrab_) extendPageSelection(point);
        else {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, workspace_, 0};
            TrackMouseEvent(&track);
            repaintHandles();
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        updateToolbarPointer();
        repaintHandles();
        return 0;
    case WM_LBUTTONUP:
        if (toolbarRelease({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)})) return 0;
        if (symbolScrollGrab_) {
            symbolScrollGrab_ = false;
            ReleaseCapture();
            return 0;
        }
        if (placementRelease({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)})) return 0;
        if (wrapGrab_) {
            moveWrapGrip({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            wrapGrab_ = false;
            ReleaseCapture();
            saveSettings();
            repaintGutter();
        } else if (mouseSelection_ || rectangleGrab_) {
            if (rectangleGrab_) extendPageSelection({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            finishRectangle();
            retainedSelection_.reset();
            mouseSelection_.reset();
            finishSelectionGesture();
            KillTimer(window_, selectionTimer);
            if (GetCapture() == workspace_) ReleaseCapture();
        } else if (marginGrab_) {
            marginGrab_ = false;
            ReleaseCapture();
            positionComposition();
            saveSettings();
        } else if (drag_) {
            dragTo({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            finishDrag(true);
        } else if (textDrag_) finishTextDrag({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}, true);
        else if (scrollGrab_) {
            scrollGrab_.reset();
            ReleaseCapture();
            repaintGutter();
        }
        return 0;
    case WM_RBUTTONDOWN:
        endAutoscroll();
        if (drag_) finishDrag(false);
        if (textDrag_) finishTextDrag({}, false);
        return 0;
    case WM_RBUTTONUP:
        finishHandleClick(true);
        if (!drag_) {
            const POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (placement_) {
                if (placementContains(point)) openPlacementMenu(point);
                else finishPlacement(false);
            } else {
                if (toolbarContextMenu(point)) return 0;
                const auto wrap = wrapGrip();
                if (PtInRect(&wrap, point)) openWrapMenu(point);
                else if (handleAt(point)) openFoldMenu(point);
                else openWorkspaceMenu(point);
            }
        }
        return 0;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        symbolScrollGrab_ = false;
        if (symbolPress_ && symbolPress_->preview) repaintGutter();
        symbolPress_.reset();
        panelScrollGrab_.reset();
        if (toolbarGrab_) {
            const bool moved = toolbarGrab_->moved;
            toolbarGrab_.reset();
            if (moved) saveSettings();
        }
        endAutoscroll();
        if (placement_) {
            placement_->grab.reset();
            placement_->outsidePress = false;
        }
        if (wrapGrab_) {
            wrapGrab_ = false;
            saveSettings();
            repaintGutter();
        }
        if (rectangleGrab_) finishRectangle();
        finishSelectionGesture();
        retainedSelection_.reset();
        mouseSelection_.reset();
        KillTimer(window_, selectionTimer);
        if (drag_ && !drag_->settling) finishDrag(false);
        if (textDrag_) finishTextDrag({}, false);
        if (marginGrab_) { marginGrab_ = false; positionComposition(); saveSettings(); }
        if (scrollGrab_) {
            scrollGrab_.reset();
            if (GetCapture() == workspace_) ReleaseCapture();
            repaintGutter();
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            POINT point{};
            GetCursorPos(&point);
            ScreenToClient(workspace_, &point);
            const auto grip = marginGrip();
            if (placement_) {
                SetCursor(placement_->grab ? grabbingCursor_ : LoadCursorW(nullptr, placementContains(point) ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            if ((drag_ && drag_->moved) || (textDrag_ && textDrag_->moving) || autoscroll_) {
                SetCursor(autoscroll_ ? autoscrollCursor(point) : grabbingCursor_);
                return TRUE;
            }
            const auto tool = toolHit(point);
            if ((toolbarGrab_ && toolbarGrab_->moved) || panelScrollGrab_) {
                SetCursor(grabbingCursor_);
                return TRUE;
            }
            if (tool.part != ToolPart::none && !marginGrab_ && !wrapGrab_) {
                const bool field = tool.part == ToolPart::query || tool.part == ToolPart::replacement ||
                    tool.part == ToolPart::filterField || tool.part == ToolPart::debugLog;
                SetCursor(LoadCursorW(nullptr, field ? IDC_IBEAM : tool.part == ToolPart::panel ? IDC_ARROW : IDC_HAND));
                return TRUE;
            }
            const auto wrap = wrapGrip();
            if (marginGrab_ || (!settings_.paged && !drag_ && PtInRect(&grip, point))) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                return TRUE;
            }
            if (wrapGrab_ || PtInRect(&wrap, point)) {
                SetCursor(LoadCursorW(nullptr, settings_.wrapSnap == WrapSnap::pageWidth ? IDC_ARROW : IDC_SIZEWE));
                return TRUE;
            }
            bool textArea = false;
            if (const auto page = textUnder(point)) {
                const auto body = settings_.paged ? pageBody(*page) : plainBody();
                textArea = PtInRect(&body, point);
            }
            const auto handle = handleAt(point);
            if (drag_ || (handle && PtInRect(&handle->icon, point)) || foldMarkerAt(point))
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
            else if (foldBlockAt(point)) SetCursor(grabbingCursor_);
            else SetCursor(LoadCursorW(nullptr, handle ? IDC_HAND : textArea ? IDC_IBEAM : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
        return wheel(message, wParam, lParam);
    }
    return DefWindowProcW(workspace_, message, wParam, lParam);
}

void Editor::repaintGutter() { InvalidateRect(workspace_, nullptr, FALSE); }

SectionKey Editor::handleKey(const Handle& handle) const {
    const auto start = document_.structure().paragraphs[handle.paragraph].start;
    if (const auto outer = outerFoldAt(start)) return *outer;
    if (!handle.higher) return {start, 1};
    if (sectionCycle_ && sectionCycle_->start == start) return *sectionCycle_;
    return document_.structure().sectionHandle(handle.paragraph).value_or(SectionKey{start, 1});
}

std::optional<SectionKey> Editor::parentSection(std::size_t paragraph) const {
    const auto& tree = document_.structure();
    const auto body = tree.paragraphs[paragraph];
    if (const auto fold = outerFoldAt(body.start); fold && fold->level > 1) return fold;
    std::size_t level = 2;
    for (auto index = paragraph + 1; index > 0;) {
        --index;
        const SectionKey key{tree.paragraphs[index].start, level};
        if (const auto group = tree.sectionAt(key); group && *group != tree.content &&
            group->start <= body.start && group->end >= body.end && *group != body) return key;
        level = std::max(level, tree.handleLevel(index) + 1);
    }
    return {};
}

void Editor::clearSectionCycle() {
    if (sectionCycle_) {
        sectionCycle_.reset();
        InvalidateRect(status_, nullptr, FALSE);
    }
}

void Editor::finishHandleClick(bool select) {
    if (!pendingHandleClick_) return;
    KillTimer(window_, handleClickTimer);
    const auto click = *std::exchange(pendingHandleClick_, std::nullopt);
    if (select) selectHandle(click.key, click.higher, click.ctrl, click.shift, click.alt);
}

void Editor::selectHandle(SectionKey key, bool higher, bool ctrl, bool shift, bool alt) {
    const auto& structure = document_.structure();
    const auto scope = [&](SectionKey selected, bool includingBlanks) {
        auto body = sectionRange(selected);
        if (body && includingBlanks) {
            const auto first = groupAt(structure.paragraphs, body->start);
            body->start = first ? structure.paragraphs[first - 1].end : 0;
        }
        return body;
    };
    const auto section = scope(key, higher);
    if (!section) return;
    auto before = historyView();
    auto ranges = selectionRanges();
    const auto previousAnchor = handleAnchor_;
    const bool repeat = !higher && key.level == 1 && !foldedKey(*section) && previousAnchor == key && !ctrl && !shift && !handleSequence_.empty();
    if (shift && previousAnchor) {
        const auto anchor = scope(*previousAnchor, handleAnchorHigher_).value_or(*section);
        ranges = {{std::min(anchor.start, section->start), std::max(anchor.end, section->end)}};
        handleSequence_.clear();
    } else if (ctrl) {
        const bool remove = std::any_of(ranges.begin(), ranges.end(), [&](Range range) {
            return range.start <= section->start && section->end <= range.end;
        });
        std::vector<Range> next;
        for (const auto range : ranges) {
            if (!remove || range.end <= section->start || section->end <= range.start) next.push_back(range);
            else {
                if (range.start < section->start) next.push_back({range.start, section->start});
                if (section->end < range.end) next.push_back({section->end, range.end});
            }
        }
        if (!remove) next.push_back(*section);
        ranges = mergeRanges(std::move(next));
        handleSequence_.clear();
    } else if (repeat) {
        if (alt) handleSequence_.pop_back();
        else {
            const auto next = groupAt(structure.paragraphs, handleSequence_.back().end - 1) + 1;
            if (next < structure.paragraphs.size())
                if (auto part = scope({structure.paragraphs[next].start, key.level}, higher)) handleSequence_.push_back(*part);
        }
        ranges = handleSequence_;
    } else {
        handleSequence_ = alt ? std::vector<Range>{} : std::vector{*section};
        ranges = handleSequence_;
    }
    auto sequence = std::move(handleSequence_);
    auto savedRectangles = ctrl ? std::move(retainedRectangles_) : std::vector<std::vector<Range>>{};
    if (ctrl && !rectanglePieces_.empty()) savedRectangles.push_back(std::move(rectanglePieces_));
    const bool anchorHigher = shift && previousAnchor ? handleAnchorHigher_ : higher;
    clearMultipleSelection();
    retainedRectangles_ = std::move(savedRectangles);
    handleAnchor_ = shift && previousAnchor ? previousAnchor : std::optional{key};
    handleAnchorHigher_ = anchorHigher;
    handleSequence_ = std::move(sequence);
    if (higher || key.level > 1) sectionCycle_ = key;
    else clearSectionCycle();
    if (ranges.size() > 1) selectedRanges_ = ranges;
    document_.select(ranges.empty() ? Range{key.start, key.start} : ranges.back());
    typing_ = false;
    verticalGoal_.reset();
    selectionBackward_ = false;
    synchronize(false);
    recordSelection(std::move(before));
    SetFocus(edit_);
}

RECT Editor::gutter(std::size_t page, bool higher) const {
    if (!settings_.paged) {
        const auto margin = marginOffset();
        if (higher) return {margin - scale(24), 0, margin + scale(4), canvasHeight_};
        return {margin + scale(14), 0, margin + scale(gutterWidth), canvasHeight_};
    }
    const auto rect = pageBody(page);
    const auto sheet = pageRect(page);
    const auto left = std::max({rect.left - scale(48), sheet.left + scale(2), static_cast<LONG>(scale(2))});
    const auto right = std::max(rect.left - scale(4), left + scale(18));
    const auto split = std::max(left + scale(9), right - scale(22));
    return higher ? RECT{std::max(left, split - scale(22)), rect.top, split - scale(1), rect.bottom}
                  : RECT{split, rect.top, right, rect.bottom};
}

std::vector<Editor::Handle> Editor::visibleHandles() const {
    std::vector<Handle> handles;
    const auto& structure = document_.structure();
    const auto& paragraphs = structure.paragraphs;
    if (paragraphs.empty() || (drag_ && drag_->moved)) return handles;
    const auto collect = [&](std::size_t index, const RECT& body, std::size_t count) {
        if (body.right <= 0 || body.left >= canvasWidth_) return;
        const auto rail = gutter(index, false);
        const auto higherRail = gutter(index, true);
        if (rail.right <= 0 || rail.left >= canvasWidth_ || rail.bottom <= canvasTop() || IsRectEmpty(&rail)) return;
        auto previous = paragraphs.size();
        for (auto line = lineAtY(canvasTop(), body.top, count); line < count; ++line) {
            const auto y = body.top + pageUnit(static_cast<int>(line) * paperLine);
            const auto bottom = body.top + pageUnit(static_cast<int>(line + 1) * paperLine);
            if (y < canvasTop()) continue;
            if (bottom > canvasHeight_) break;
            const auto span = settings_.paged ? pages()[index].rows[line].source : plain_.rows[line];
            const auto source = projection_.toSource(span.start);
            const auto paragraph = groupAt(paragraphs, source);
            if (paragraph == previous || source < paragraphs[paragraph].start || source > paragraphs[paragraph].end) continue;
            const auto* fold = projection_.foldCovering(source);
            if (fold && paragraphs[paragraph].start != fold->section) continue;
            previous = paragraph;
            handles.push_back({paragraph, index, false, {std::max(rail.left, rail.right - scale(22)), y, rail.right, bottom}});
            if (!IsRectEmpty(&higherRail) && structure.sectionHandle(paragraph)) {
                handles.push_back({paragraph, index, true,
                    {std::max(higherRail.left, higherRail.right - scale(22)), y, higherRail.right, bottom}});
            }
        }
    };
    if (settings_.paged) {
        for (auto i = firstVisiblePage(spread_); i < pages().size() && pageRect(i).top < canvasHeight_; ++i)
            collect(i, pageBody(i), pages()[i].rows.size());
    } else if (!plain_.rows.empty()) {
        collect(0, plainBody(), plain_.rows.size());
    }
    return handles;
}

RECT Editor::handleHighlight(Range section, std::size_t index, bool higher) const {
    const auto first = projection_.toDisplay(section.start);
    const auto last = projection_.toDisplay(section.end);
    const auto rail = gutter(index, higher);
    const auto body = settings_.paged ? pageBody(index) : plainBody();
    std::size_t from{}, through{};
    if (settings_.paged) {
        const auto& sheet = pages()[index];
        if (sheet.source().end < first || sheet.source().start > last) return {};
        from = sheet.rowAt(first);
        through = sheet.rowAt(last);
    } else {
        from = plainLineAt(first);
        through = plainLineAt(last);
    }
    return {rail.left, std::max<LONG>(canvasTop(), body.top + pageUnit(static_cast<int>(from) * paperLine)),
        rail.right, std::min<LONG>({canvasHeight_, rail.bottom, body.top + pageUnit(static_cast<int>(through + 1) * paperLine)})};
}

std::optional<Editor::Handle> Editor::handleAt(POINT point, const std::vector<Handle>& handles) const {
    for (const auto& handle : handles) {
        if (PtInRect(&handle.icon, point)) return handle;
    }
    if (plainLine_ >= scale(15)) return std::nullopt;
    for (auto i = handles.rbegin(); i != handles.rend(); ++i) {
        const auto area = handleHighlight(*sectionRange(handleKey(*i)), i->page, i->higher);
        if (PtInRect(&area, point)) return *i;
    }
    return std::nullopt;
}

std::optional<Editor::Handle> Editor::handleAt(POINT point) const {
    if (point.y < canvasTop() || point.y >= canvasHeight_) return std::nullopt;
    const auto page = settings_.paged ? pageUnder(point) : std::optional<std::size_t>{0};
    if (!page) return std::nullopt;
    const auto paragraph = gutter(*page, false);
    const auto section = gutter(*page, true);
    if (!PtInRect(&paragraph, point) && !PtInRect(&section, point)) return std::nullopt;
    return handleAt(point, visibleHandles());
}

void Editor::repaintHandles() {
    if (settings_.hierarchyScore != CountVisibility::hidden) updateIndicators();
    const auto invalidate = [&](std::size_t index) {
        for (const bool higher : {false, true}) {
            auto area = gutter(index, higher);
            area.top = std::max<LONG>(area.top, canvasTop());
            area.bottom = std::min<LONG>(area.bottom, canvasHeight_);
            if (!IsRectEmpty(&area)) InvalidateRect(workspace_, &area, FALSE);
        }
    };
    if (settings_.paged) {
        for (auto i = firstVisiblePage(spread_); i < pages().size() && pageRect(i).top < canvasHeight_; ++i) invalidate(i);
    } else invalidate(0);
    for (const auto horizontal : {false, true}) {
        auto track = scrollbar(horizontal).track;
        if (IsRectEmpty(&track)) continue;
        if (!horizontal) track.left -= scale(2);
        InvalidateRect(workspace_, &track, FALSE);
    }
}

void Editor::drawProjectedRow(HDC dc, const Projection& view, Range row, int x, int y, int pitch,
                              std::span<const Range> selected, bool hyphen,
                              std::optional<COLORREF> selectionColor) const {
    const auto value = segment(view.text, row);
    RECT clip{};
    if (GetClipBox(dc, &clip) == NULLREGION || y >= clip.bottom || y + pitch <= clip.top || x >= clip.right) return;
    const auto positions = textPositions(value, dc);
    for (auto span = std::lower_bound(selected.begin(), selected.end(), row.start,
        [](Range choice, Offset start) { return choice.end <= start; });
        span != selected.end() && span->start <= row.end; ++span) {
        if (!span->length()) continue;
        const auto from = std::max(span->start, row.start) - row.start;
        const auto to = std::min(span->end, row.end) - row.start;
        const auto newline = span->end > row.end && row.end < view.text.size() && hardLineBreak(view.text[row.end])
            ? std::max(1, advance_ / 2) : 0;
        fill(dc, {x + positions[from], y, x + positions[to] + newline, y + pitch}, selectionColor.value_or(palette().selection));
    }
    if (hyphen) {
        const auto old = SetTextColor(dc, palette().muted);
        const auto mark = positions.back();
        TextOutW(dc, x + mark, y, L"-", 1);
        SetTextColor(dc, old);
    }
    auto marker = std::lower_bound(view.folds.begin(), view.folds.end(), row.start,
        [](const Projection::Fold& fold, Offset offset) { return fold.display.end <= offset; });
    for (Offset start = row.start; start < row.end;) {
        const auto relative = start - row.start;
        while (marker != view.folds.end() && marker->display.end <= start) ++marker;
        const auto markerStart = marker == view.folds.end() ? row.end : marker->marker.start;
        const bool inkMarker = marker != view.folds.end() && marker->marker.start <= start && start < marker->marker.end;
        const bool inkInfo = marker != view.folds.end() && marker->info.start <= start && start < marker->info.end;
        const auto boundary = inkMarker ? marker->marker.end : inkInfo ? marker->info.end :
            marker != view.folds.end() && start >= markerStart ? marker->display.end : markerStart;
        const auto end = std::min(row.end, boundary);
        const int left = x + positions[relative];
        HGDIOBJ font = nullptr;
        COLORREF ink{};
        if (inkMarker || inkInfo) {
            if (inkMarker) fill(dc, {left, y, x + positions[end - row.start], y + pitch}, palette().hover);
            font = SelectObject(dc, foldFont_);
            ink = SetTextColor(dc, palette().muted);
        }
        auto first = relative;
        auto last = end - row.start;
        if (positions[last] + x >= clip.left && positions[first] + x < clip.right) {
            if (positions[first] + x < clip.left) {
                const auto edge = static_cast<Offset>(std::upper_bound(positions.begin() + first,
                    positions.begin() + last, clip.left - x) - positions.begin());
                if (edge > first) first = std::max(first, previousGlyph(value, edge - 1));
            }
            if (positions[last] + x > clip.right) {
                const auto edge = static_cast<Offset>(std::lower_bound(positions.begin() + first,
                    positions.begin() + last, clip.right - x) - positions.begin());
                last = std::min(last, nextGlyph(value, edge));
            }
            const auto count = last - first;
            drawTextRow(dc, value.substr(first, count), std::span<const int>(positions).subspan(first, count + 1), x, y);
        }
        if (inkMarker || inkInfo) {
            SetTextColor(dc, ink);
            SelectObject(dc, font);
        }
        start = end;
    }
    if (settings_.formattingSigns == CountVisibility::hidden) return;
    const auto inSelection = [&](Offset offset) {
        return settings_.formattingSigns == CountVisibility::always || std::any_of(selected.begin(), selected.end(),
            [&](Range span) { return span.start <= offset && offset < span.end; });
    };
    const auto ink = SetTextColor(dc, palette().muted);
    auto fold = std::lower_bound(view.folds.begin(), view.folds.end(), row.start,
        [](const Projection::Fold& entry, Offset offset) { return entry.display.end <= offset; });
    const auto original = [&](Offset offset) {
        while (fold != view.folds.end() && fold->display.end <= offset) ++fold;
        return fold == view.folds.end() || offset < fold->display.start;
    };
    for (Offset n = 0; n < value.size(); ++n) {
        const auto unit = value[n];
        if (unit != L' ' && unit != L'\u00a0' && unit != L'\t' && unit != L'\u200b') continue;
        const int from = x + positions[n], to = x + positions[n + 1];
        if (to < clip.left || from >= clip.right || !inSelection(row.start + n) || !original(row.start + n)) continue;
        const int mid = y + pitch / 2;
        if (unit == L'\u200b') {
            stroke(dc, palette().muted, from, mid + scale(2), from, mid + scale(6));
        } else if (unit == L'\t') {
            const int tip = to - scale(3);
            stroke(dc, palette().muted, from + scale(2), mid, tip, mid);
            stroke(dc, palette().muted, tip - scale(3), mid - scale(3), tip, mid);
            stroke(dc, palette().muted, tip, mid, tip - scale(3), mid + scale(3));
        } else {
            const int center = (from + to) / 2;
            if (unit == L' ') SetPixelV(dc, center, mid, palette().muted);
            else {
                const int radius = std::max(1, scale(2));
                const auto pen = GetStockObject(DC_PEN);
                const auto previousPen = SelectObject(dc, pen);
                const auto previousBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
                const auto previousColor = SetDCPenColor(dc, palette().muted);
                Ellipse(dc, center - radius, mid - radius, center + radius + 1, mid + radius + 1);
                SetDCPenColor(dc, previousColor);
                SelectObject(dc, previousBrush);
                SelectObject(dc, previousPen);
            }
        }
    }
    if (row.end < view.text.size() && hardLineBreak(view.text[row.end]) && inSelection(row.end) && original(row.end))
        TextOutW(dc, x + positions.back(), y, view.text[row.end] == pageBreakCharacter ? L"\u21a1" : L"\u00b6", 1);
    SetTextColor(dc, ink);
}

void Editor::drawPlainPageBreaks(HDC dc, std::vector<FoldPageCount>& counts) {
    if (plain_.rows.empty() || (!settings_.plainPageBreaks && document_.pageBreaks().empty())) return;
    const auto body = plainBody();
    const auto first = lineAtY(canvasTop(), body.top, plain_.rows.size());
    const auto source = projection_.toSource(plain_.rows[first].start);
    const auto margin = marginGrip();
    const int marginLine = (margin.left + margin.right) / 2;
    const int edge = settings_.wrap ? wrapGuideEdge() : canvasWidth_;
    // Extend from the two painted guides by the same amount.
    const int extension = scale(sectionGutterWidth);
    const int left = marginLine - extension;
    const int right = edge + (settings_.wrap ? extension : 0);
    if (left >= right) return;
    const auto saved = SaveDC(dc);
    IntersectClipRect(dc, left, canvasTop(), std::min(right, canvasWidth_), canvasHeight_);
    int lastY = -1;
    const auto draw = [&](Offset displayed, COLORREF ink, Offset additional = 0) {
        const auto y = body.top + pageUnit(static_cast<int>(plainLineAt(displayed)) * paperLine);
        if (y >= canvasHeight_) return false;
        if (y + (additional ? plainLine_ : 0) < canvasTop() || y == lastY) return true;
        lastY = y;
        const int length = right - left;
        const int dashes = std::max(1, (length + scale(8)) / scale(25));
        const int width = dashes == 1 ? length : scale(17);
        for (int n = 0; n < dashes; ++n) {
            const int x = left + (dashes == 1 ? 0 : MulDiv(n, length - width, dashes - 1));
            if (x >= canvasWidth_) break;
            stroke(dc, ink, x, y, x + width, y);
        }
        if (additional) {
            const auto prior = SelectObject(dc, editFont_);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, ink);
            const auto cell = std::max(1, advance_);
            const auto remainder = ((left - body.left) % cell + cell) % cell;
            const auto& count = counts.emplace_back(POINT{left + (cell - remainder) % cell, y + scale(1)},
                L"+" + std::to_wstring(additional));
            TextOutW(dc, count.origin.x, count.origin.y, count.text.c_str(), static_cast<int>(count.text.size()));
            SelectObject(dc, prior);
        }
        return true;
    };
    const auto& manual = document_.pageBreaks();
    const auto firstPrinted = [](const std::vector<Page>& pages, Offset offset) {
        return std::lower_bound(std::next(pages.begin()), pages.end(), offset,
            [](const Page& page, Offset start) { return page.source().start < start; });
    };
    const auto* sheets = settings_.plainPageBreaks ? &printedPages() : nullptr;
    if (sheets && !sheets->empty()) {
        for (auto page = firstPrinted(*sheets, source); page != sheets->end();) {
            const auto start = page->source().start;
            const auto* fold = projection_.foldCovering(start);
            if (fold && start > fold->section) {
                page = firstPrinted(*sheets, fold->sectionEnd);
                continue;
            }
            if (!draw(projection_.toDisplay(start), palette().line)) break;
            ++page;
        }
    }
    lastY = -1;
    for (auto mark = std::lower_bound(manual.begin(), manual.end(), source ? source - 1 : 0); mark != manual.end();) {
        if (const auto* fold = projection_.foldCovering(*mark)) {
            mark = std::lower_bound(mark, manual.end(), fold->sectionEnd);
            continue;
        }
        if (!draw(projection_.toDisplay(*mark + 1), palette().muted)) break;
        ++mark;
    }
    lastY = -1;
    const auto* covering = projection_.foldCovering(source);
    const auto start = covering ? covering->section : source;
    auto fold = std::lower_bound(projection_.folds.begin(), projection_.folds.end(), start,
        [](const Projection::Fold& hidden, Offset position) { return hidden.section < position; });
    for (; fold != projection_.folds.end(); ++fold) {
        if (!fold->marker.length()) continue;
        const auto y = body.top + pageUnit(static_cast<int>(plainLineAt(fold->marker.start)) * paperLine);
        if (y >= canvasHeight_) break;
        if (y + plainLine_ < canvasTop()) continue;
        const auto firstManual = std::lower_bound(manual.begin(), manual.end(), fold->section);
        const auto lastManual = std::lower_bound(firstManual, manual.end(), fold->sectionEnd);
        auto count = static_cast<Offset>(lastManual - firstManual);
        if (sheets && !sheets->empty()) {
            const auto first = firstPrinted(*sheets, fold->section + 1);
            const auto last = firstPrinted(*sheets, fold->sectionEnd);
            count += static_cast<Offset>(last - first);
            for (auto mark = firstManual; mark != lastManual; ++mark) {
                const auto page = std::lower_bound(first, last, *mark + 1,
                    [](const Page& candidate, Offset offset) { return candidate.source().start < offset; });
                if (page != last && page->source().start == *mark + 1) --count;
            }
        }
        if (count) draw(fold->marker.start, firstManual == lastManual ? palette().line : palette().muted, count - 1);
    }
    RestoreDC(dc, saved);
}

COLORREF Editor::foldBlockColor() const {
    const auto base = settings_.paged ? palette().paper : palette().canvas;
    const auto hover = palette().hover;
    return RGB((2 * GetRValue(base) + GetRValue(hover)) / 3,
        (2 * GetGValue(base) + GetGValue(hover)) / 3, (2 * GetBValue(base) + GetBValue(hover)) / 3);
}

std::optional<SectionKey> Editor::drawFoldBlocks(HDC dc, const RECT& body, const Page* page,
                                                 std::optional<POINT> hit) const {
    if (!settings_.workflow.hiddenBlock || projection_.folds.empty() || placement_ || (drag_ && drag_->moved)) return {};
    const auto visible = page ? page->source() : Range{projection_.text.size(), projection_.text.size()};
    const auto count = page ? page->rows.size() : plain_.rows.size();
    if (!count) return {};
    const auto firstVisible = lineAtY(canvasTop(), body.top, count);
    const auto displayStart = page ? page->rows[firstVisible].source.start : plain_.rows[firstVisible].start;
    const auto source = projection_.toSource(displayStart);
    const auto first = std::lower_bound(projection_.folds.begin(), projection_.folds.end(), source,
        [](const Projection::Fold& fold, Offset offset) { return fold.sectionEnd <= offset; });
    const auto pageNumber = page ? static_cast<std::size_t>(page - pages().data()) : 0;
    const auto topMargin = page ? body.top : canvasTop();
    const auto bottomMargin = page ? body.bottom : static_cast<LONG>(canvasHeight_);
    const auto margin = marginGrip();
    const auto left = page ? gutter(pageNumber, true).left : (margin.left + margin.right) / 2;
    const auto right = page ? body.right : settings_.wrap ? wrapGuideEdge() : canvasWidth_;
    for (auto i = first; i != projection_.folds.end(); ++i) {
        if (!i->marker.length()) continue;
        const auto from = projection_.toDisplay(i->section);
        const auto through = std::max(i->secondRow.end, i->lastRow.end) - 1;
        if (page && from > visible.end) break;
        if (through < displayStart) continue;
        const auto row = page ? page->rowAt(from) : plainLineAt(from);
        const auto tail = page ? page->rowAt(through) : plainLineAt(through);
        const LONG y = body.top + pageUnit(static_cast<int>(row) * paperLine);
        if (y >= canvasHeight_) break;
        const RECT block{std::max<LONG>(0, left), std::max<LONG>({y, topMargin, canvasTop()}),
            std::min<LONG>(right, canvasWidth_), std::min<LONG>({body.top + pageUnit(static_cast<int>(tail + 1) * paperLine),
                bottomMargin, canvasHeight_})};
        if (hit && PtInRect(&block, *hit)) return foldedKey(*i);
        if (dc && !IsRectEmpty(&block)) fill(dc, block, foldBlockColor());
    }
    return {};
}

std::optional<SectionKey> Editor::foldBlockAt(POINT point) const {
    if (!settings_.workflow.hiddenBlock || projection_.folds.empty() || drag_ || placement_) return {};
    if (!settings_.paged) return drawFoldBlocks(nullptr, plainBody(), nullptr, point);
    const auto sheet = pageUnder(point);
    return sheet ? drawFoldBlocks(nullptr, pageBody(*sheet), &pages()[*sheet], point) : std::nullopt;
}

void Editor::drawHandles(HDC dc, std::span<const FoldPageCount> counts) {
    const auto handles = visibleHandles();
    if (handles.empty()) return;
    POINT pointer{};
    GetCursorPos(&pointer);
    ScreenToClient(workspace_, &pointer);
    const auto hovered = handleAt(pointer, handles);
    const auto& colors = palette();
    if (hovered) {
        const auto section = *sectionRange(handleKey(*hovered));
        if (settings_.paged) {
            for (auto i = firstVisiblePage(spread_); i < pages().size() && pageRect(i).top < canvasHeight_; ++i) {
                const auto area = handleHighlight(section, i, hovered->higher);
                if (!IsRectEmpty(&area)) roundRect(dc, area, scale(7), colors.hover);
            }
        } else {
            const auto area = handleHighlight(section, 0, hovered->higher);
            roundRect(dc, area, scale(7), colors.hover);
            if (hovered->higher && !counts.empty() && !IsRectEmpty(&area)) {
                if (const auto rounded = CreateRoundRectRgn(area.left, area.top, area.right, area.bottom, scale(7), scale(7))) {
                    const auto saved = SaveDC(dc);
                    if (saved) {
                        ExtSelectClipRgn(dc, rounded, RGN_AND);
                        SelectObject(dc, editFont_);
                        SetTextColor(dc, colors.canvas);
                        SetBkMode(dc, TRANSPARENT);
                        for (const auto& count : counts)
                            TextOutW(dc, count.origin.x, count.origin.y, count.text.c_str(), static_cast<int>(count.text.size()));
                        RestoreDC(dc, saved);
                    }
                    DeleteObject(rounded);
                }
            }
        }
    }
    const auto fade = [](COLORREF from, COLORREF to, double ratio) {
        const auto blend = [&](int a, int b) { return static_cast<int>(std::lround(a + (b - a) * ratio)); };
        return RGB(blend(GetRValue(from), GetRValue(to)), blend(GetGValue(from), GetGValue(to)), blend(GetBValue(from), GetBValue(to)));
    };
    for (const auto& handle : handles) {
        const auto& rect = handle.icon;
        const auto x = (rect.left + rect.right) / 2;
        const auto y = (rect.top + rect.bottom) / 2;
        const auto distance = std::hypot(static_cast<double>(pointer.x - x), static_cast<double>(pointer.y - y));
        const bool hot = hovered && hovered->paragraph == handle.paragraph && hovered->higher == handle.higher;
        const auto intensity = hot || settings_.showHandles ? 1.0 : std::clamp(1.0 - distance / interfaceFadeRadius(), 0.0, 1.0);
        if (intensity <= 0) continue;
        const auto ink = fade(settings_.paged ? colors.paper : colors.canvas, hot ? colors.accent : colors.muted, intensity);
        if (handle.higher) {
            const int half = std::min(scale(4), static_cast<int>(rect.bottom - rect.top) / 2 - 1);
            stroke(dc, ink, x - half, y - half, x + half + 1, y - half);
            stroke(dc, ink, x - half, y, x + half + 1, y);
            stroke(dc, ink, x - half, y + half, x + half + 1, y + half);
            continue;
        }
        const int rows = rect.bottom - rect.top >= scale(12) ? 3 : 1;
        const int dot = std::max(1, scale(2));
        for (int line = 0; line < rows; ++line) {
            for (int col = 0; col < 2; ++col) {
                const auto left = x - scale(3) + col * scale(4);
                const auto top = y - dot / 2 + (line - rows / 2) * scale(4);
                fill(dc, {left, top, left + dot, top + dot}, ink);
            }
        }
    }
}

void Editor::renderWorkspace() {
    Paint paint(workspace_, workspaceBuffer_);
    const bool interpolate = autoscroll_ && (autoscroll_->x != 0.0 || autoscroll_->y != 0.0) &&
        autoscrollBuffer_.reserve(paint.dc, workspaceWidth_, workspaceHeight_);
    auto dc = interpolate ? autoscrollBuffer_.dc : paint.dc;
    const auto scene = interpolate ? SaveDC(dc) : 0;
    const auto color = palette();
    std::vector<FoldPageCount> counts;
    const auto drawGuides = [&](HDC target) {
        const auto grip = marginGrip();
        const auto x = (grip.left + grip.right) / 2;
        stroke(target, marginGrab_ ? color.accent : color.line, x, canvasTop(), x, canvasHeight_);
        const auto wrap = wrapGrip();
        if (!IsRectEmpty(&wrap)) {
            const auto edge = (wrap.left + wrap.right) / 2;
            stroke(target, wrapGrab_ ? color.accent : color.line, edge, canvasTop(), edge, canvasHeight_);
        }
    };
    fill(dc, paint.bounds, settings_.paged ? color.desk : color.canvas);
    if (settings_.paged) {
        const auto clip = SaveDC(dc);
        IntersectClipRect(dc, 0, 0, canvasWidth_, workspaceHeight_);
        const auto& sheets = drag_ && drag_->moved ? (drag_->preview ? drag_->targetPages : drag_->pages) : visiblePages();
        const auto first = firstVisiblePage(visibleSpread());
        for (auto i = first; i < sheets.size() && pageRect(i).top < workspaceHeight_; ++i) {
            const auto sheet = pageRect(i);
            if (sheet.right > 0 && sheet.left < canvasWidth_ && sheet.bottom > 0) drawPage(dc, i, sheets[i]);
        }
        RestoreDC(dc, clip);
        drawDragBlocks(dc);
    } else {
        if (drag_ && drag_->moved) drawDragBlocks(dc);
        else drawFoldBlocks(dc, plainBody(), nullptr);
        if (!interpolate) drawGuides(dc);
        if (!drag_ || !drag_->moved) {
            const auto body = plainBody();
            if (!placement_) drawPlainPageBreaks(dc, counts);
            drawRows(dc, body, visiblePlain().rows.size(), nullptr);
        }
    }
    if (!placement_ && !composition_.empty()) {
        const auto point = caretAt(document_.selection().start);
        const auto saved = SaveDC(dc);
        const int right = settings_.paged ? pageBody(activePage_).right : canvasWidth_;
        IntersectClipRect(dc, 0, 0, right, canvasHeight_);
        const auto positions = textPositions(composition_, dc);
        fill(dc, {point.x, point.y, point.x + positions.back(), point.y + plainLine_},
            settings_.paged ? color.paper : color.canvas);
        SelectObject(dc, editFont_);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, color.ink);
        drawTextRow(dc, composition_, positions, point.x, point.y);
        stroke(dc, color.accent, point.x, point.y + plainLine_ - 2, point.x + positions.back(), point.y + plainLine_ - 2);
        RestoreDC(dc, saved);
    }
    if (!placement_) {
        drawVirtualRectangle(dc);
        if (keyboardRectangle_ || (virtualCaret_ && caretOn_ && GetFocus() == edit_ && !textDrop_)) {
            const auto saved = SaveDC(dc);
            IntersectClipRect(dc, 0, canvasTop(), canvasWidth_, canvasHeight_);
            const auto caret = caretBox();
            const auto brush = CreateSolidBrush(color.accent);
            FrameRect(dc, &caret, brush);
            DeleteObject(brush);
            RestoreDC(dc, saved);
        }
        drawHandles(dc, counts);
    }
    drawDrag(dc, false);
    if (interpolate) {
        RestoreDC(dc, scene);
        compositeAutoscroll(paint.dc, dc);
        dc = paint.dc;
        if (!settings_.paged) drawGuides(dc);
    }
    drawScrollbars(dc);
    drawTextDrop(dc);
    drawPlacement(dc);
    drawDrag(dc, true);
    if (!placement_) drawToolbar(dc);
    drawAutoscroll(dc);
}

} // namespace slate
