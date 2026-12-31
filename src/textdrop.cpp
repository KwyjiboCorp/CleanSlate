#include "editor.hpp"

#include <ole2.h>
#include <shlobj.h>

#include <cstring>

#include <algorithm>
#include <limits>
#include <stdexcept>
#include <utility>

namespace slate {
namespace {
FORMATETC textFormat(CLIPFORMAT format) { return {format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL}; }

struct TextStorage {
    STGMEDIUM medium{};
    ~TextStorage() { if (medium.tymed != TYMED_NULL) ReleaseStgMedium(&medium); }
};

struct LockedText {
    HGLOBAL memory;
    const void* value;
    ~LockedText() { if (value) GlobalUnlock(memory); }
};

std::wstring readTextDrop(IDataObject& data, CLIPFORMAT format) {
    auto options = textFormat(format);
    TextStorage storage;
    if (FAILED(data.GetData(&options, &storage.medium)) || storage.medium.tymed != TYMED_HGLOBAL) return {};
    const auto memory = storage.medium.hGlobal;
    const auto bytes = GlobalSize(memory);
    const LockedText lock{memory, GlobalLock(memory)};
    if (!lock.value) return {};
    if (format == CF_UNICODETEXT) {
        const auto start = static_cast<const wchar_t*>(lock.value);
        return normalize({start, static_cast<std::size_t>(std::find(start, start + bytes / sizeof(wchar_t), L'\0') - start)});
    }
    const auto start = static_cast<const char*>(lock.value);
    const auto length = std::find(start, start + bytes, '\0') - start;
    if (length == 0 || length > std::numeric_limits<int>::max()) return {};
    const auto count = MultiByteToWideChar(CP_ACP, 0, start, static_cast<int>(length), nullptr, 0);
    std::wstring result(count, L'\0');
    if (count) MultiByteToWideChar(CP_ACP, 0, start, static_cast<int>(length), result.data(), count);
    return normalize(result);
}
class UnicodeDrag final : public IDataObject, public IDropSource {
public:
    explicit UnicodeDrag(std::wstring text) : text_(std::move(text)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (id == IID_IUnknown || id == IID_IDataObject) *object = static_cast<IDataObject*>(this);
        else if (id == IID_IDropSource) *object = static_cast<IDropSource*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references_;
        if (!count) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (!format) return E_POINTER;
        if (format->cfFormat != CF_UNICODETEXT) return DV_E_FORMATETC;
        if (!(format->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
        if (format->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        return format->lindex == -1 ? S_OK : DV_E_LINDEX;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* data) override {
        if (!data) return E_POINTER;
        *data = {};
        const auto result = QueryGetData(format);
        if (FAILED(result)) return result;
        const auto bytes = (text_.size() + 1) * sizeof(wchar_t);
        const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!memory) return E_OUTOFMEMORY;
        const auto destination = GlobalLock(memory);
        if (!destination) {
            GlobalFree(memory);
            return E_OUTOFMEMORY;
        }
        std::memcpy(destination, text_.c_str(), bytes);
        GlobalUnlock(memory);
        data->tymed = TYMED_HGLOBAL;
        data->hGlobal = memory;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** formats) override {
        if (direction != DATADIR_GET) return E_NOTIMPL;
        auto format = textFormat(CF_UNICODETEXT);
        return SHCreateStdEnumFmtEtc(1, &format, formats);
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* canonical) override {
        if (!canonical) return E_POINTER;
        canonical->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape || (keys & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
        return keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    std::wstring text_;
    ULONG references_{1};
};
} // namespace

class TextDropTarget final : public IDropTarget {
public:
    explicit TextDropTarget(Editor& editor) : editor_(editor) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (id != IID_IUnknown && id != IID_IDropTarget) return E_NOINTERFACE;
        *object = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references_;
        if (!count) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) override {
        format_ = 0;
        for (const CLIPFORMAT candidate : {CF_UNICODETEXT, CF_TEXT}) {
            auto options = textFormat(candidate);
            if (data && data->QueryGetData(&options) == S_OK) {
                format_ = candidate;
                break;
            }
        }
        editor_.externalDrop_ = format_ != 0;
        if (editor_.externalDrop_) SetTimer(editor_.window_, textDragTimer, 30, nullptr);
        return DragOver(keys, point, effect);
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL point, DWORD* effect) override {
        if (!effect) return E_POINTER;
        const auto supported = std::exchange(*effect, DROPEFFECT_NONE);
        DWORD operation = DROPEFFECT_NONE;
        if ((keys & MK_SHIFT) && (supported & DROPEFFECT_MOVE)) operation = DROPEFFECT_MOVE;
        else if (supported & DROPEFFECT_COPY) operation = DROPEFFECT_COPY;
        else if (!(keys & MK_CONTROL) && (supported & DROPEFFECT_MOVE)) operation = DROPEFFECT_MOVE;
        try {
            POINT local{point.x, point.y};
            ScreenToClient(editor_.workspace_, &local);
            field_.reset();
            const auto bar = WindowFromPoint({point.x, point.y});
            if (!format_ || !operation || editor_.busy() || editor_.drag_ || editor_.textDrag_ || editor_.rolled_ ||
                bar == editor_.header_ || bar == editor_.status_) {
                editor_.dropPointer_ = {-1, -1};
                if (editor_.textDrop_) {
                    editor_.textDrop_.reset();
                    editor_.repaintGutter();
                }
            } else if (editor_.placement_) {
                if (editor_.textUnder(local)) *effect = operation;
            } else if (editor_.toolHit(local).part != Editor::ToolPart::none) {
                field_ = editor_.toolFieldAt(local);
                if (field_) *effect = operation;
                editor_.dropPointer_ = {-1, -1};
                if (editor_.textDrop_) {
                    editor_.textDrop_.reset();
                    editor_.repaintGutter();
                }
            } else if (editor_.previewTextDrop(local)) {
                *effect = operation;
            }
        } catch (...) {
            editor_.clearTextDrop();
            return E_FAIL;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override {
        editor_.clearTextDrop();
        format_ = 0;
        field_.reset();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keys, POINTL point, DWORD* effect) override {
        if (editor_.placement_ && !editor_.resolvePlacement()) {
            if (effect) *effect = DROPEFFECT_NONE;
            DragLeave();
            return S_OK;
        }
        const auto over = DragOver(keys, point, effect);
        const auto target = editor_.textDrop_;
        const auto field = std::exchange(field_, std::nullopt);
        const auto format = std::exchange(format_, 0);
        editor_.clearTextDrop();
        if (FAILED(over)) return over;
        if (!effect) return E_POINTER;
        if ((!target && !field) || !data || *effect == DROPEFFECT_NONE) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        try {
            const auto inserted = readTextDrop(*data, format);
            if (inserted.empty()) {
                *effect = DROPEFFECT_NONE;
            } else if (field) {
                POINT local{point.x, point.y};
                ScreenToClient(editor_.workspace_, &local);
                editor_.insertIntoToolField(*field, inserted, local);
            } else {
                editor_.releaseToolInput(true);
                SetFocus(editor_.edit_);
                editor_.clearMultipleSelection();
                editor_.replace({target->offset, target->offset}, inserted, false, target->page);
            }
        } catch (...) {
            *effect = DROPEFFECT_NONE;
            return E_FAIL;
        }
        return S_OK;
    }

private:
    Editor& editor_;
    ULONG references_{1};
    CLIPFORMAT format_{};
    std::optional<Editor::ToolField> field_;
};

void Editor::dragUnicodeText(std::wstring text) {
    auto* drag = new UnicodeDrag(std::move(text));
    DWORD effect{};
    DoDragDrop(drag, drag, DROPEFFECT_COPY, &effect);
    drag->Release();
    refreshWorkspaceCursor();
}

void Editor::registerTextDrops() {
    const auto target = new TextDropTarget(*this);
    const auto result = RegisterDragDrop(workspace_, target);
    target->Release();
    if (FAILED(result)) throw std::runtime_error("Could not register the text drop target.");
    dropRegistered_ = true;
}

void Editor::revokeTextDrops() {
    if (std::exchange(dropRegistered_, false)) RevokeDragDrop(workspace_);
}

bool Editor::beginTextDrag(POINT point) {
    if (!hasSelection() || (GetKeyState(VK_SHIFT) & 0x8000)) return false;
    const auto target = textUnder(point);
    if (!target) return false;
    const auto hit = offsetAt(point, *target);
    const auto body = settings_.paged ? pageBody(*target) : plainBody();
    const auto row = settings_.paged ? pages()[*target].rows[hit.row].source : plain_.rows[hit.row];
    const auto positions = textPositions(segment(projection_.text, row));
    const auto y = body.top + pageUnit(static_cast<int>(hit.row) * paperLine);
    const auto bottom = body.top + pageUnit(static_cast<int>(hit.row + 1) * paperLine);
    auto ranges = selectionRanges();
    const auto isHit = [&](Range chosen) {
        const Range displayed{projection_.toDisplay(chosen.start), projection_.toDisplay(chosen.end)};
        if (!displayed.length() || displayed.start > row.end || displayed.end <= row.start) return false;
        const auto from = std::max(displayed.start, row.start) - row.start;
        const auto to = std::min(displayed.end, row.end) - row.start;
        const auto tail = displayed.end > row.end && row.end < projection_.text.size() && projection_.text[row.end] == L'\n'
            ? std::max(1, advance_ / 2) : 0;
        const RECT painted{body.left + positions[from], y, body.left + positions[to] + tail, bottom};
        return PtInRect(&painted, point) != FALSE;
    };
    if (std::none_of(ranges.begin(), ranges.end(), isHit)) return false;
    textDrag_ = TextDrag{std::move(ranges), point, false, (GetKeyState(VK_CONTROL) & 0x8000) != 0};
    SetCapture(workspace_);
    return true;
}

void Editor::moveTextDrag(POINT point) {
    auto& drag = *textDrag_;
    if (!drag.moving) {
        if (std::abs(point.x - drag.press.x) < GetSystemMetricsForDpi(SM_CXDRAG, dpi_) &&
            std::abs(point.y - drag.press.y) < GetSystemMetricsForDpi(SM_CYDRAG, dpi_)) return;
        drag.moving = true;
        if (rectangleAnchor_ || drag.ranges.size() > 1) writeSelectionClipboard(drag.ranges);
        SetTimer(window_, textDragTimer, 30, nullptr);
    }
    const bool valid = previewTextDrop(point, drag.ranges, drag.copy);
    SetCursor(valid ? grabbingCursor_ : LoadCursorW(nullptr, IDC_NO));
}

void Editor::finishTextDrag(POINT point, bool drop) {
    auto drag = std::move(*textDrag_);
    if (drop && drag.moving) previewTextDrop(point, drag.ranges, drag.copy);
    const auto target = textDrop_;
    textDrag_.reset();
    clearTextDrop();
    if (GetCapture() == workspace_) ReleaseCapture();
    if (!drop) return;
    if (!drag.moving) {
        auto before = historyView();
        clickPage(point);
        recordSelection(std::move(before));
        mouseSelection_.reset();
        KillTimer(window_, selectionTimer);
        if (GetCapture() == workspace_) ReleaseCapture();
        return;
    }
    if (!target) return;
    const auto copied = copySelection(drag.ranges);
    if (copied.text.empty()) return;
    auto ranges = mergeRanges(std::move(drag.ranges));
    auto text = drag.copy ? document_.text() : removeRanges(document_.text(), ranges);
    const auto at = drag.copy ? target->offset : offsetAfterRemoval(target->offset, ranges);
    text.insert(at, copied.text);
    auto before = historyView();
    const bool linear = !rectangleAnchor_ && retainedRectangleBreaks_.empty() && ranges.size() == 1;
    if (linear && text != document_.text()) {
        const auto source = ranges.front();
        std::erase_if(folded_, [&](const CollapsedSection& fold) {
            const auto body = fold.range();
            const bool movesEntireFold = source.start <= body.start && body.end <= source.end;
            const bool partialMove = !drag.copy && source.start < body.end && body.start < source.end && !movesEntireFold;
            const auto destination = target->offset;
            return partialMove || (body.start < destination && destination < body.end);
        });
        if (!drag.copy) {
            for (auto& fold : folded_) {
                if (source.start <= fold.key.start && fold.end <= source.end) {
                    const auto length = fold.range().length();
                    fold.key.start = at + fold.key.start - source.start;
                    fold.end = fold.key.start + length;
                } else {
                    if (fold.key.start >= source.end) {
                        fold.key.start -= source.length();
                        fold.end -= source.length();
                    }
                    if (fold.key.start >= at) {
                        fold.key.start += copied.text.size();
                        fold.end += copied.text.size();
                    }
                }
            }
        } else shiftFolds({at, at}, copied.text.size());
    }
    clearMultipleSelection();
    applyGridEdit({std::move(text), {at, at + copied.text.size()}}, !linear, std::move(before));
}

bool Editor::previewTextDrop(POINT point, std::span<const Range> source, bool copy) {
    dropPointer_ = point;
    const auto previous = std::exchange(textDrop_, std::nullopt);
    if (const auto page = textUnder(point)) {
        const auto hit = offsetAt(point, *page);
        if (copy || std::none_of(source.begin(), source.end(),
            [&](Range range) { return range.start <= hit.offset && hit.offset <= range.end && range.length(); }))
            textDrop_ = TextDrop{hit.offset, *page, hit.row};
    }
    if (previous != textDrop_) repaintGutter();
    return textDrop_.has_value();
}

void Editor::clearTextDrop() {
    externalDrop_ = false;
    textDrop_.reset();
    KillTimer(window_, textDragTimer);
    repaintGutter();
}

void Editor::textDragTick() {
    if (!externalDrop_ && (!textDrag_ || !textDrag_->moving)) return;
    if (dropPointer_.x < 0 || dropPointer_.x >= canvasWidth_ || dropPointer_.y < 0 || dropPointer_.y >= workspaceHeight_) return;
    const int top = canvasTop() + scale(18);
    const int bottom = canvasHeight_ - scale(18);
    const auto y = dropPointer_.y;
    const auto delta = y < top ? y - top : y > bottom ? y - bottom : 0;
    if (!delta) return;
    const auto before = viewportScroll_.y;
    scrollTo(false, before + std::clamp<LONG>(delta, -plainLine_, plainLine_));
    if (before == viewportScroll_.y) return;
    if (textDrag_) moveTextDrag(dropPointer_);
    else previewTextDrop(dropPointer_);
}

void Editor::drawTextDrop(HDC dc) const {
    if (!textDrop_) return;
    const auto drop = *textDrop_;
    if (settings_.paged && drop.page >= pages().size()) return;
    if (drop.row >= (settings_.paged ? pages()[drop.page].rows.size() : plain_.rows.size())) return;
    const auto display = projection_.toDisplay(drop.offset);
    const auto body = settings_.paged ? pageBody(drop.page) : plainBody();
    const auto row = settings_.paged ? pages()[drop.page].rows[drop.row].source : plain_.rows[drop.row];
    const auto positions = textPositions(segment(projection_.text, {row.start, std::clamp(display, row.start, row.end)}), dc);
    auto x = body.left + positions.back();
    if (!settings_.paged && settings_.wrap) x = std::min<LONG>(x, wrapTextEdge() - scale(2));
    const auto y = body.top + pageUnit(static_cast<int>(drop.row) * paperLine);
    fill(dc, {x, y + 1, x + scale(2), y + plainLine_ - 1}, palette().accent);
}

} // namespace slate
