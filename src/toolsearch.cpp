#include "editor.hpp"

#include <algorithm>
#include <limits>

namespace slate {
namespace {
Offset findAt(std::wstring_view text, std::wstring_view query, Range within, bool backward, bool sensitive) {
    if (query.empty() || within.length() < query.size()) return text.npos;
    const auto offset = FindStringOrdinal(backward ? FIND_FROMEND : FIND_FROMSTART,
        text.data() + within.start, static_cast<int>(within.length()), query.data(),
        static_cast<int>(query.size()), !sensitive);
    return offset < 0 ? text.npos : within.start + static_cast<Offset>(offset);
}
} // namespace

void Editor::findCommand(ToolPart command, bool keepFocus) {
    if (busy() || !resolvePlacement()) return;
    if (!keepFocus) releaseToolInput(true);
    captureSelection();
    const auto& query = toolText_[static_cast<std::size_t>(ToolField::query)];
    const auto& text = document_.text();
    const auto current = document_.selection();
    const auto& replacement = toolText_[static_cast<std::size_t>(ToolField::replacement)];
    findStatus_.clear();
    if (query.empty()) {
        findStatus_ = L"Enter text to find";
        refreshToolbar();
        return;
    }
    const auto matchesCurrent = [&] {
        return current.length() == query.size() &&
            CompareStringOrdinal(text.data() + current.start, static_cast<int>(query.size()),
                query.data(), static_cast<int>(query.size()), !matchCase_) == CSTR_EQUAL;
    };
    const auto selectMatch = [&](Range range) {
        auto before = historyView();
        expandForEdit(range);
        selectionBackward_ = command == ToolPart::previous;
        select(range);
        recordSelection(std::move(before));
    };
    if (command == ToolPart::all || command == ToolPart::replaceAll) {
        std::vector<Range> matches;
        for (Offset from = 0;;) {
            const auto at = findAt(text, query, {from, text.size()}, false, matchCase_);
            if (at == text.npos) break;
            matches.push_back({at, at + query.size()});
            from = at + query.size();
        }
        if (!matches.empty() && command == ToolPart::all) {
            auto before = historyView();
            clearMultipleSelection();
            clearSectionCycle();
            typing_ = selectionBackward_ = false;
            verticalGoal_.reset();
            document_.select(matches.front());
            if (matches.size() > 1) selectedRanges_ = matches;
            synchronize();
            recordSelection(std::move(before));
        } else if (!matches.empty()) {
            auto before = historyView();
            const auto value = normalize(replacement);
            std::wstring changed;
            const auto retained = text.size() - matches.size() * query.size();
            if (retained > INT_MAX || (!value.empty() && matches.size() > (INT_MAX - retained) / value.size())) {
                findStatus_ = L"Replacement is too large";
                refreshToolbar();
                return;
            }
            changed.reserve(retained + matches.size() * value.size());
            Offset copied = 0, first = 0;
            for (const auto match : matches) {
                changed.append(segment(text, {copied, match.start}));
                if (!copied) first = changed.size();
                changed += value;
                copied = match.end;
            }
            changed.append(text.substr(copied));
            if (changed != text) {
                // Leave folds between matches in place, translating both endpoints from the original offsets.
                std::erase_if(folded_, [&](CollapsedSection& fold) {
                    const auto range = fold.range();
                    const auto next = std::lower_bound(matches.begin(), matches.end(), range.start,
                        [](Range match, Offset start) { return match.end <= start; });
                    if (next != matches.end() && next->start < range.end) return true;
                    const auto prior = static_cast<Offset>(next - matches.begin());
                    fold.key.start = range.start - prior * query.size() + prior * value.size();
                    fold.end = range.end - prior * query.size() + prior * value.size();
                    return false;
                });
                clearMultipleSelection();
                applyGridEdit({std::move(changed), {first, first + value.size()}}, false, std::move(before));
            }
        }
        findStatus_ = matches.empty() ? L"No matches" : std::to_wstring(matches.size()) +
            (command == ToolPart::all ? L" found" : L" replaced");
    } else if (command == ToolPart::replaceOne && matchesCurrent()) {
        auto before = historyView();
        const auto value = normalize(replacement);
        auto changed = text;
        changed.replace(current.start, current.length(), value);
        clearMultipleSelection();
        const auto caret = current.start + value.size();
        applyGridEdit({std::move(changed), {caret, caret}}, true, std::move(before));
        findStatus_ = L"1 replaced";
    } else {
        const bool previous = command == ToolPart::previous;
        const auto boundary = previous ? current.start : current.end;
        auto at = findAt(text, query, previous ? Range{0, boundary} : Range{boundary, text.size()}, previous, matchCase_);
        const bool wrapped = at == text.npos;
        if (wrapped)
            at = findAt(text, query, {0, text.size()}, previous, matchCase_);
        if (at == text.npos) findStatus_ = L"No matches";
        else {
            selectMatch({at, at + query.size()});
            findStatus_ = wrapped ? L"Wrapped" : L"Match found";
        }
    }
    refreshToolbar();
}
} // namespace slate
