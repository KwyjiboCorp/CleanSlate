#include "editor.hpp"

namespace slate {
void Editor::refreshDebugLog(const ToolLayout& layout) {
    if (!tools_[index(Tool::debug)].open) return;
    const auto& structure = document_.structure();
    std::optional<SectionKey> key;
    if (!structure.paragraphs.empty()) {
        auto source = document_.selection().start;
        for (const auto range : selectedRanges_) source = std::min(source, range.start);
        auto n = groupAt(structure.paragraphs, source);
        if (hasSelection() && n + 1 < structure.paragraphs.size() && structure.paragraphs[n].end <= source) ++n;
        key = SectionKey{structure.paragraphs[n].start, 1};
        if (sectionCycle_ && sectionCycle_->start == key->start) key = sectionCycle_;
    }
    if (!debugLog_) {
        debugLog_ = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, 0, 0, workspace_, nullptr, instance_, nullptr);
        if (debugLog_) {
            SetWindowSubclass(debugLog_, secondaryEditProc, 1, reinterpret_cast<DWORD_PTR>(this));
            SetWindowSubclass(debugLog_, toolEditProc, 1, reinterpret_cast<DWORD_PTR>(this));
            SetWindowTextW(debugLog_, debugLogText_.c_str());
        }
    }
    if (key != debugSection_ || document_.revision() != debugRevision_ || debugLogText_.empty()) {
        debugRevision_ = document_.revision();
        debugSection_ = key;
        debugLogText_ = L"No paragraph at the current selection.";
        if (key) {
            const auto n = groupAt(structure.paragraphs, key->start);
            const auto& score = structure.scores[n];
            const auto& rules = settings_.analysis;
            const auto group = sectionRange(*key).value_or(structure.paragraphs[n]);
            debugLogText_ = key->level > 1 ? L"Section starting at paragraph " : L"Paragraph ";
            debugLogText_ += std::to_wstring(n + 1) + L" (line " +
                std::to_wstring(document_.lineAt(group.start).line + 1) + L")\r\n\r\n";
            constexpr std::array names{L"Preceding empty lines", L"Common indentation", L"Uppercase opening line",
                L"Short single-line paragraph", L"First paragraph bonus", L"Begins with a number", L"Following empty lines"};
            static_assert(names.size() == structureFactorCount);
            for (std::size_t i = 0; i < score.factors.size(); ++i) {
                debugLogText_ += names[i];
                debugLogText_ += L"  ";
                if (!rules.enabled[i]) debugLogText_ += L"off";
                else {
                    const auto factor = static_cast<StructureFactor>(i);
                    const auto raw = rules.contribution(factor, score.factors[i], false);
                    const auto applied = rules.contribution(factor, score.factors[i]);
                    debugLogText_ += std::to_wstring(score.factors[i]) + L" × " + formatTenths(rules.multipliers[i]) +
                        L" = " + formatTenths(raw);
                    if (raw != applied) debugLogText_ += L" → " + formatTenths(applied) + L" (cap)";
                }
                debugLogText_ += L"\r\n";
            }
            debugLogText_ += L"\r\nScore " + formatTenths(score.weight) + L" ÷ " + std::to_wstring(rules.orderSize) +
                L" (round down) = " + std::to_wstring(score.rawOrder) + L"\r\nFunctional order " +
                std::to_wstring(score.order);
            if (score.rawOrder < 0 || static_cast<Offset>(score.rawOrder) != score.order)
                debugLogText_ += score.rawOrder < 0 ? L" (minimum 0)" : L" (cap)";
            if (key->level > 1)
                debugLogText_ += L" · section order " + std::to_wstring(structure.sectionOrder(*key));
        }
        if (debugLog_) SetWindowTextW(debugLog_, debugLogText_.c_str());
        const auto visible = panelClip(layout, layout.debugLog);
        if (!IsRectEmpty(&visible)) InvalidateRect(workspace_, &visible, FALSE);
    }
    if (debugLog_ && !IsRectEmpty(&layout.debugLog)) {
        placeToolEdit(debugLog_, layout.debugLog, layout);
        if (SendMessageW(debugLog_, WM_GETFONT, 0, 0) != reinterpret_cast<LRESULT>(toolFont_))
            SendMessageW(debugLog_, WM_SETFONT, reinterpret_cast<WPARAM>(toolFont_), TRUE);
        const auto pad = layout.unit(4);
        const RECT desired{pad, pad, layout.debugLog.right - layout.debugLog.left - pad,
            layout.debugLog.bottom - layout.debugLog.top - pad};
        if (!EqualRect(&desired, &debugEditRect_)) {
            debugEditRect_ = desired;
            SendMessageW(debugLog_, EM_SETRECTNP, 0, reinterpret_cast<LPARAM>(&desired));
        }
    }
}

void Editor::debugOptions(RECT box) {
    if (popup_ != Popup::none) return;
    const auto brush = CreateSolidBrush(palette().chrome);
    const auto menu = createMenu(brush);
    addMenuItem(menu, 1, L"Paragraph scoring", true, true);
    POINT anchor{box.left, box.bottom};
    ClientToScreen(workspace_, &anchor);
    popup_ = Popup::debug;
    const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, anchor.x, anchor.y, 0, window_, nullptr);
    popup_ = Popup::none;
    DestroyMenu(menu);
    DeleteObject(brush);
    if (selected == 1) {
        debugLogText_.clear();
        refreshDebugLog(toolbarLayout());
    }
}

} // namespace slate
