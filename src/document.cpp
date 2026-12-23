#include "document.hpp"

#include <algorithm>
#include <locale>
#include <unordered_map>
#include <numeric>
#include <set>
#include <stdexcept>
#include <utility>

namespace slate {
namespace {
constexpr std::size_t historyLimit = 100;

bool highSurrogate(wchar_t unit) { return unit >= 0xd800 && unit <= 0xdbff; }
bool lowSurrogate(wchar_t unit) { return unit >= 0xdc00 && unit <= 0xdfff; }

void appendPrintedRow(std::vector<Page>& pages, std::wstring_view text, Range span) {
    if (pages.empty() || pages.back().rows.size() == linesPerPage) {
        pages.emplace_back();
        pages.back().number = pages.size();
    }
    auto& page = pages.back();
    if (!page.rows.empty()) page.display += L'\n';
    page.rows.push_back({span, page.display.size()});
    page.display.append(segment(text, span));
}

template<class T>
void pushHistory(std::vector<T>& history, T state) {
    if (history.size() == historyLimit) history.erase(history.begin());
    history.push_back(std::move(state));
}
} // namespace

std::wstring_view segment(std::wstring_view text, Range span) {
    return text.substr(span.start, span.length());
}

std::wstring normalize(std::wstring_view text) {
    std::wstring result;
    result.reserve(text.size());
    for (Offset index = 0; index < text.size(); ++index) {
        if (text[index] == L'\r') {
            if (index + 1 < text.size() && text[index + 1] == L'\n') ++index;
            result += L'\n';
        } else {
            result += text[index];
        }
    }
    return result;
}

bool trivialCharacter(wchar_t unit) {
    return unit <= L' ' || (unit >= L'\x007f' && unit <= L'\x00a0') ||
        unit == L'\u00ad' || unit == L'\u034f' || unit == L'\u061c' || unit == L'\u1680' || unit == L'\u180e' ||
        (unit >= L'\u2000' && unit <= L'\u200f') || (unit >= L'\u2028' && unit <= L'\u202f') ||
        (unit >= L'\u205f' && unit <= L'\u206f') || unit == L'\u3000' ||
        (unit >= L'\ufe00' && unit <= L'\ufe0f') || unit == L'\ufeff' ||
        unit == L'\u115f' || unit == L'\u1160' || unit == L'\u3164' || unit == L'\uffa0' ||
        (unit >= L'\ufff9' && unit <= L'\ufffb');
}

namespace {
bool indentationSpace(wchar_t unit) {
    return unit == L'\t' || unit == L' ' || unit == L'\u00a0' || unit == L'\u1680' ||
        (unit >= L'\u2000' && unit <= L'\u200a') || unit == L'\u202f' || unit == L'\u205f' || unit == L'\u3000';
}

const std::ctype<wchar_t>& characterTypes() {
    static const auto locale = [] {
        try { return std::locale(""); }
        catch (const std::runtime_error&) { return std::locale::classic(); }
    }();
    return std::use_facet<std::ctype<wchar_t>>(locale);
}
} // namespace

Offset Structure::paragraphIndent(Offset start) const {
    if (paragraphs.empty()) return 0;
    const auto index = groupAt(paragraphs, start);
    if (!scores.empty()) return scores[index].indentation;
    return sharedIndent(paragraphs[index]);
}

std::vector<Range> Structure::groups(std::size_t level) const {
    if (level == 0) throw std::invalid_argument("Structure levels start at one");
    if (level == 1 || paragraphs.empty()) return paragraphs;

    std::vector<Range> result;
    Offset start = content.start;
    for (std::size_t n = 0; n < boundaries.size(); ++n) {
        const auto& boundary = boundaries[n];
        if ((scores.empty() ? boundary.level() : scores[n + 1].order + 1) < level) continue;
        result.push_back({start, boundary.span.start});
        start = boundary.span.end;
    }
    result.push_back({start, content.end});
    return result;
}

std::size_t Structure::levelCount() const {
    return collectionLevels_.empty() ? 1 : collectionLevels_.front();
}

std::size_t Structure::handleLevel(std::size_t paragraph) const {
    if (!scores.empty()) return scores.at(paragraph).order + 1;
    // The root has no siblings. Use the strongest actual break at the first handle.
    return paragraph == 0 ? levelCount() : boundaries.at(paragraph - 1).level();
}

std::optional<SectionKey> Structure::sectionHandle(std::size_t paragraph) const {
    if (paragraph >= paragraphs.size()) return std::nullopt;
    const auto body = paragraphs[paragraph];
    if (body == content) return std::nullopt;
    const auto level = handleLevel(paragraph);
    if (!scores.empty()) {
        for (auto candidate : collectionLevels_) {
            if (candidate > level) continue;
            const auto group = sectionAt({body.start, candidate});
            if (group && *group != content) return SectionKey{body.start, candidate};
        }
        return std::nullopt;
    }
    if (level > 1 || sectionOrder({body.start, 1}) > 1) return SectionKey{body.start, level};
    return std::nullopt;
}

Range Structure::handleSection(std::size_t paragraph) const {
    return *sectionAt({paragraphs.at(paragraph).start, handleLevel(paragraph)});
}

std::optional<Range> Structure::sectionAt(SectionKey key) const {
    if (!key.level || paragraphs.empty()) return std::nullopt;
    const auto paragraph = groupAt(paragraphs, key.start);
    if (paragraphs[paragraph].start != key.start || key.level > handleLevel(paragraph)) return std::nullopt;
    if (key.level == 1) return paragraphs[paragraph];
    for (auto i = paragraph; i < boundaries.size(); ++i) {
        if ((scores.empty() ? boundaries[i].level() : scores[i + 1].order + 1) >= key.level) return Range{key.start, boundaries[i].span.start};
    }
    return Range{key.start, content.end};
}

std::vector<std::size_t> Structure::sectionLevels(std::size_t paragraph) const {
    const auto handle = sectionHandle(paragraph);
    std::vector<std::size_t> available;
    if (!handle) return available;
    const auto highest = handle->level;
    if (highest == 1) return {1};
    std::optional<Range> previous;
    const auto start = paragraphs[paragraph].start;
    for (const auto level : collectionLevels_) {
        if (level > highest) continue;
        const auto group = sectionAt({start, level});
        if (group && group != previous && *group != content) {
            available.push_back(level);
            previous = group;
        }
    }
    if (previous && *previous != paragraphs[paragraph]) available.push_back(1);
    return available;
}

std::size_t Structure::sharedIndent(Range section) const {
    auto first = groupAt(paragraphs, section.start) + paragraphs.size();
    auto last = groupAt(paragraphs, section.end) + 1 + paragraphs.size();
    auto indent = std::size_t(-1);
    while (first < last) {
        if (first % 2) indent = std::min(indent, indentTree_[first++]);
        if (last % 2) indent = std::min(indent, indentTree_[--last]);
        first /= 2;
        last /= 2;
    }
    return indent;
}

std::size_t Structure::sectionOrder(SectionKey key) const {
    if (!scores.empty()) return key.level > 1 ? key.level - 1 : scores[groupAt(paragraphs, key.start)].order;
    const auto section = sectionAt(key);
    return section ? key.level + sharedIndent(*section) : key.level;
}

std::size_t Structure::boundaryOrder(std::size_t boundary) const {
    if (!scores.empty()) return scores[boundary + 1].order;
    return boundaryOrders_.empty() ? boundaries[boundary].level() : boundaryOrders_[boundary];
}

void Structure::updateBoundaryOrders() {
    if (boundaries.empty()) return;
    boundaryOrders_.reserve(boundaries.size());
    for (const auto& boundary : boundaries) boundaryOrders_.push_back(boundary.level());

    // Split collections from the strongest blank lines down. Each new interval
    // has reached the highest separator level at which that exact scope exists.
    std::vector<std::size_t> split(boundaries.size());
    std::iota(split.begin(), split.end(), 1);
    std::sort(split.begin(), split.end(), [&](auto a, auto b) {
        return boundaries[a - 1].level() > boundaries[b - 1].level();
    });
    std::set<std::size_t> cuts{0, paragraphs.size()};
    const auto promote = [&](std::size_t first, std::size_t last, std::size_t base) {
        const auto score = base + sharedIndent({paragraphs[first].start, paragraphs[last - 1].end});
        if (first) boundaryOrders_[first - 1] = std::max(boundaryOrders_[first - 1], score);
        if (last < paragraphs.size()) boundaryOrders_[last - 1] = std::max(boundaryOrders_[last - 1], score);
    };
    for (auto first = split.begin(); first != split.end();) {
        const auto base = boundaries[*first - 1].level();
        auto last = first;
        while (last != split.end() && boundaries[*last - 1].level() == base) cuts.insert(*last++);
        for (auto splitPoint = first; splitPoint != last; ++splitPoint) {
            const auto cut = cuts.find(*splitPoint);
            promote(*std::prev(cut), *cut, base);
            promote(*cut, *std::next(cut), base);
        }
        first = last;
    }
}

std::vector<Range> Structure::dragGroups(SectionKey key, bool paragraphDrops) const {
    const auto held = sectionAt(key);
    if (!held) return {};
    if (!scores.empty() && key.level == 1) return paragraphs;
    if (scores.empty() && !paragraphDrops && boundaryOrders_.empty()) return groups(key.level);

    const auto score = paragraphDrops && !scores.empty() ? 0 : paragraphDrops ? 1 : sectionOrder(key);
    std::vector<Range> targets{paragraphs.front()};
    for (std::size_t n = 1; n < paragraphs.size(); ++n) {
        const auto row = paragraphs[n];
        const bool insideHeld = held->start < row.start && row.start < held->end;
        if (!insideHeld && boundaryOrder(n - 1) >= score) targets.push_back(row);
        else targets.back().end = row.end;
    }
    return targets;
}

std::size_t groupAt(const std::vector<Range>& groups, Offset offset) {
    if (groups.empty()) return 0;
    const auto next = std::upper_bound(groups.begin(), groups.end(), offset,
        [](Offset position, const Range& range) { return position < range.start; });
    return next == groups.begin() ? 0 : static_cast<std::size_t>(next - groups.begin() - 1);
}

Document::Document() { updateStructure(); }

void Document::reset(std::wstring text) {
    current_ = {normalize(text), {}};
    undo_.clear();
    redo_.clear();
    beforeEdit_.reset();
    updateStructure();
    markSaved();
}

void Document::select(Range range) {
    range.start = std::min(range.start, current_.text.size());
    range.end = std::clamp(range.end, range.start, current_.text.size());
    current_.selection = range;
}

void Document::markSaved() {
    ++savedGeneration_;
    movedParagraphs_.clear();
    saved_ = current_.text;
    savedParagraphs_ = structure_.paragraphs;
    dirty_ = false;
}

void Document::setStructureAnalysis(const StructureAnalysis& rules) {
    if (analysis_ == rules) return;
    if (dirty_) {
        Document saved;
        saved.analysis_ = rules;
        saved.reset(saved_);
        savedParagraphs_ = saved.structure_.paragraphs;
    }
    analysis_ = rules;
    updateStructure();
    if (!dirty_) savedParagraphs_ = structure_.paragraphs;
}

std::size_t Document::editedParagraphs() const {
    if (!dirty_) return 0;
    std::unordered_map<std::wstring_view, std::vector<Offset>> savedPositions;
    for (std::size_t n = savedParagraphs_.size(); n > 0; --n)
        savedPositions[segment(saved_, savedParagraphs_[n - 1])].push_back(n - 1);
    // Keep an increasing sequence of unchanged paragraphs. Explicitly moved
    // paragraphs never count as unchanged, even if they crossed a shorter block.
    std::vector<Offset> unchanged;
    for (const auto range : structure_.paragraphs) {
        if (std::binary_search(movedParagraphs_.begin(), movedParagraphs_.end(), range.start)) continue;
        const auto saved = savedPositions.find(segment(current_.text, range));
        if (saved == savedPositions.end() || saved->second.empty()) continue;
        const auto index = saved->second.back();
        saved->second.pop_back();
        const auto tail = std::lower_bound(unchanged.begin(), unchanged.end(), index);
        if (tail == unchanged.end()) unchanged.push_back(index);
        else *tail = index;
    }
    return std::max(savedParagraphs_.size(), structure_.paragraphs.size()) - unchanged.size();
}

Document::TextPosition Document::lineAt(Offset offset) const {
    const auto next = std::upper_bound(lines_.begin(), lines_.end(), offset,
        [](Offset value, Range line) { return value < line.start; });
    const auto line = std::prev(next);
    return {static_cast<Offset>(line - lines_.begin()), offset - line->start};
}

Document::SelectionStats Document::selectionStats() const {
    return stats(current_.selection);
}

Document::SelectionStats Document::stats(Range range) const {
    SelectionStats stats{};
    if (!range.length()) return stats;
    const auto chosen = segment(current_.text, range);
    bool inWord = false;
    for (Offset here = 0; here < chosen.size(); here = nextGlyph(chosen, here)) {
        ++stats.characters;
        const auto unit = chosen[here];
        const bool space = (unit >= L'\t' && unit <= L'\r') || unit == L' ' ||
            unit == L'\u0085' || unit == L'\u00a0' || unit == L'\u1680' ||
            (unit >= L'\u2000' && unit <= L'\u200a') || unit == L'\u2028' ||
            unit == L'\u2029' || unit == L'\u202f' || unit == L'\u205f' || unit == L'\u3000';
        if (!space && !inWord) ++stats.words;
        inWord = !space;
    }
    stats.lines = lineAt(range.end - 1).line - lineAt(range.start).line + 1;
    const auto first = std::lower_bound(structure_.paragraphs.begin(), structure_.paragraphs.end(), range.start,
        [](Range paragraph, Offset position) { return paragraph.end <= position; });
    const auto last = std::lower_bound(first, structure_.paragraphs.end(), range.end,
        [](Range paragraph, Offset position) { return paragraph.start < position; });
    stats.paragraphs = static_cast<std::size_t>(last - first);
    return stats;
}

void Document::apply(Snapshot next, bool mergeUndo) {
    const auto& text = current_.text;
    const auto prefix = std::mismatch(text.begin(), text.end(), next.text.begin(), next.text.end());
    const auto start = static_cast<Offset>(prefix.first - text.begin());
    auto oldEnd = text.size();
    auto newEnd = next.text.size();
    while (oldEnd > start && newEnd > start && text[oldEnd - 1] == next.text[newEnd - 1]) {
        --oldEnd;
        --newEnd;
    }
    replace({start, oldEnd}, segment(next.text, {start, newEnd}), next.selection, mergeUndo);
}

void Document::applyMove(Snapshot next, const MovePreview& move, std::span<const ParagraphFragment> pieces) {
    std::vector<Offset> moved;
    for (const auto offset : movedParagraphs_) moved.push_back(move.map(offset));
    for (const auto& piece : pieces) {
        auto paragraph = std::lower_bound(structure_.paragraphs.begin(), structure_.paragraphs.end(), piece.source.start,
            [](Range body, Offset offset) { return body.start < offset; });
        for (; paragraph != structure_.paragraphs.end() && paragraph->end <= piece.source.end; ++paragraph)
            moved.push_back(move.map(paragraph->start));
    }
    apply(std::move(next));
    std::sort(moved.begin(), moved.end());
    moved.erase(std::unique(moved.begin(), moved.end()), moved.end());
    movedParagraphs_ = std::move(moved);
}

void Document::replace(Range span, std::wstring_view inserted, Range selection, bool mergeUndo) {
    auto view = std::exchange(beforeEdit_, std::nullopt);
    const auto replaced = segment(current_.text, span);
    if (replaced == inserted) {
        select(selection);
        return;
    }
    Patch patch{span.start, inserted.size(), std::wstring(replaced)};
    current_.text.replace(span.start, span.length(), inserted);
    if (!mergeUndo || undo_.empty() || undo_.back().patches.empty())
        pushHistory(undo_, HistoryStep{{}, view ? std::move(*view) : HistoryView{current_.selection}, movedParagraphs_, savedGeneration_});
    std::erase_if(movedParagraphs_, [&](Offset offset) { return span.start < offset && offset < span.end; });
    for (auto& offset : movedParagraphs_)
        if (offset > span.start && offset >= span.end) offset = offset - span.length() + inserted.size();
    undo_.back().patches.push_back(std::move(patch));
    redo_.clear();
    select(selection);
    updateStructure();
}

void Document::rememberView(HistoryView before) { beforeEdit_ = std::move(before); }

void Document::recordView(HistoryView before) {
    pushHistory(undo_, HistoryStep{{}, std::move(before), {}, savedGeneration_});
    redo_.clear();
}

bool Document::restore(std::vector<HistoryStep>& from, std::vector<HistoryStep>& to, HistoryView* view) {
    if (from.empty()) return false;
    auto step = std::move(from.back());
    from.pop_back();
    for (auto i = step.patches.rbegin(); i != step.patches.rend(); ++i) {
        auto prior = current_.text.substr(i->start, i->length);
        current_.text.replace(i->start, i->length, i->text);
        i->length = i->text.size();
        i->text = std::move(prior);
    }
    std::reverse(step.patches.begin(), step.patches.end());
    const auto selection = step.view.selection;
    if (view) std::swap(step.view, *view);
    else step.view.selection = current_.selection;
    current_.selection = selection;
    const bool changed = !step.patches.empty();
    if (changed) {
        if (step.savedGeneration != savedGeneration_) step.moved.clear();
        step.savedGeneration = savedGeneration_;
        std::swap(step.moved, movedParagraphs_);
    }
    pushHistory(to, std::move(step));
    if (changed) updateStructure();
    return true;
}

bool Document::undo(HistoryView* view) { return restore(undo_, redo_, view); }

bool Document::redo(HistoryView* view) { return restore(redo_, undo_, view); }

void Document::updateStructure() {
    ++revision_;
    const auto& text = current_.text;
    dirty_ = text != saved_;
    lines_ = logicalRows(text);
    structure_ = {};
    structure_.content = {text.size(), text.size()};
    std::set<std::size_t, std::greater<>> collectionLevels;
    std::vector<std::size_t> indents;
    std::vector<bool> shortOpenings;
    std::optional<std::size_t> previous;
    for (std::size_t n = 0; n < lines_.size(); ++n) {
        const auto line = lines_[n];
        auto first = line.start;
        while (first < line.end && (analysis_ ? trivialCharacter(text[first]) : text[first] == L'\t')) ++first;
        if (first == line.end) continue;
        const auto indent = analysis_ ?
            static_cast<Offset>(std::count_if(text.begin() + line.start, text.begin() + first, indentationSpace)) :
            first - line.start;
        if (!previous) structure_.content.start = line.start;
        if (!previous || n > *previous + 1) {
            structure_.paragraphs.push_back(line);
            indents.push_back(indent);
            if (analysis_) {
                const auto& rules = *analysis_;
                Offset upper = 0, cased = 0, words = 0;
                bool inWord = false, number = false;
                const auto& characters = characterTypes();
                for (auto offset = first; offset < line.end; offset = nextGlyph(text, offset)) {
                    const auto unit = text[offset];
                    const bool upperCase = characters.is(std::ctype_base::upper, unit);
                    upper += upperCase;
                    cased += upperCase || characters.is(std::ctype_base::lower, unit);
                    const bool inText = !trivialCharacter(unit);
                    words += inText && !inWord;
                    inWord = inText;
                }
                for (auto offset = line.start, column = Offset{0}; column < 10 && offset < line.end;
                    ++column, offset = nextGlyph(text, offset)) {
                    if (characters.is(std::ctype_base::digit, text[offset])) {
                        number = true;
                        break;
                    }
                }
                shortOpenings.push_back(words <= rules.shortWords);
                const auto blanks = previous ? n - *previous - 2 : n ? n - 1 : 0;
                const auto weight = [&](std::size_t factor, Offset value) {
                    return rules.enabled[factor] ? value * rules.multipliers[factor] : 0;
                };
                const auto firstWeight = weight(0, blanks) + weight(2, cased && upper * 100 >= cased * rules.uppercasePercent) +
                    weight(4, !previous ? rules.firstBonus : 0) + weight(5, number);
                structure_.scores.push_back({firstWeight, 0, 0, indent});
            }
            if (previous) {
                const auto strength = n - *previous - 1;
                structure_.boundaries.push_back({{lines_[*previous].end, line.start}, strength});
                if (strength > 1) collectionLevels.insert(strength);
            }
        } else {
            structure_.paragraphs.back().end = line.end;
            indents.back() = std::min(indents.back(), indent);
            if (analysis_) shortOpenings.back() = false;
        }
        previous = n;
        structure_.content.end = line.end;
    }
    if (analysis_) {
        const auto& rules = *analysis_;
        collectionLevels.clear();
        for (std::size_t n = 0; n < structure_.scores.size(); ++n) {
            auto& score = structure_.scores[n];
            score.indentation = indents[n];
            if (rules.enabled[1]) score.weight += indents[n] * rules.multipliers[1];
            if (rules.enabled[3] && shortOpenings[n]) score.weight += rules.multipliers[3];
            score.rawOrder = score.weight / std::max(1u, rules.orderSize);
            score.order = rules.capEnabled ? std::min<Offset>(score.rawOrder, rules.cap) : score.rawOrder;
            if (score.order) collectionLevels.insert(score.order + 1);
        }
        structure_.collectionLevels_.assign(collectionLevels.begin(), collectionLevels.end());
        return;
    }
    structure_.collectionLevels_.assign(collectionLevels.begin(), collectionLevels.end());
    auto& tree = structure_.indentTree_;
    const auto count = indents.size();
    tree.resize(count * 2);
    std::copy(indents.begin(), indents.end(), tree.begin() + count);
    for (auto n = count; n > 1; --n)
        tree[n - 1] = std::min(tree[2 * (n - 1)], tree[2 * (n - 1) + 1]);
    if (std::any_of(indents.begin(), indents.end(), [](auto indent) { return indent != 0; }))
        structure_.updateBoundaryOrders();
}

Offset MovePreview::map(Offset source) const {
    const auto next = std::upper_bound(relocations.begin(), relocations.end(), source,
        [](Offset position, const Relocation& relocation) { return position < relocation.source.start; });
    if (next == relocations.begin()) return source;
    const auto& relocation = *std::prev(next);
    if (source > relocation.source.end) return source;
    return relocation.destination + source - relocation.source.start;
}

std::optional<Snapshot> moveText(std::wstring_view text, Range selection, Offset target, bool copy) {
    if (selection.start >= selection.end || selection.end > text.size() || target > text.size() ||
        (!copy && selection.start <= target && target <= selection.end)) return std::nullopt;
    const auto selected = segment(text, selection);
    auto result = std::wstring(text);
    auto destination = target;
    if (!copy) {
        result.erase(selection.start, selection.length());
        if (target > selection.end) destination -= selection.length();
    }
    result.insert(destination, selected);
    return Snapshot{std::move(result), {destination, destination + selection.length()}};
}

Offset MovePreview::mapSlot(Offset source) const {
    if (slots.empty()) return map(source);
    const auto next = std::upper_bound(relocations.begin(), relocations.end(), source,
        [](Offset position, const Relocation& relocation) { return position < relocation.source.start; });
    if (next != relocations.begin()) {
        const auto i = static_cast<std::size_t>(next - relocations.begin() - 1);
        if (i % 2 == 0) {
            if (source == relocations[i].source.start) return slots[i / 2].start;
            if (source == relocations[i].source.end) return slots[i / 2].end;
        }
    }
    return map(source);
}

std::optional<MovePreview> Document::previewMove(std::size_t level, std::size_t from, std::size_t insertion) const {
    const auto groups = structure_.groups(level);
    auto move = previewMove(groups, from, insertion);
    if (move) move->level = level;
    return move;
}

std::optional<MovePreview> Document::previewSectionMove(SectionKey key, std::span<const Range> groups,
                                                       std::size_t insertion) const {
    const auto group = std::lower_bound(groups.begin(), groups.end(), key.start,
        [](Range range, Offset start) { return range.start < start; });
    if (group == groups.end() || group->start != key.start) return std::nullopt;
    auto move = previewMove(groups, static_cast<std::size_t>(group - groups.begin()), insertion);
    if (move) {
        move->level = structure_.sectionOrder(key);
        move->keepStrongerBoundaries = true;
    }
    return move;
}

std::optional<MovePreview> Document::previewMove(std::span<const Range> groups, std::size_t from, std::size_t insertion) const {
    if (from >= groups.size() || insertion > groups.size() || insertion == from || insertion == from + 1) {
        return std::nullopt;
    }
    const auto destination = insertion > from ? insertion - 1 : insertion;
    std::vector<std::size_t> order(groups.size());
    std::iota(order.begin(), order.end(), 0);
    order.erase(order.begin() + static_cast<std::ptrdiff_t>(from));
    order.insert(order.begin() + static_cast<std::ptrdiff_t>(destination), from);
    return reorderGroups(groups, order);
}

std::optional<MovePreview> Document::previewStep(std::size_t level, std::span<const Range> selected, int direction) const {
    if (selected.empty() || !direction || structure_.paragraphs.empty()) return std::nullopt;
    const auto scopes = structure_.groups(level);
    std::vector<bool> chosen(scopes.size());
    std::size_t score = level;
    for (const auto span : selected) {
        auto first = groupAt(scopes, span.start);
        if (span.length() && scopes[first].end <= span.start && first + 1 < scopes.size()) ++first;
        const auto last = span.length() ? groupAt(scopes, span.end - 1) : first;
        for (auto n = first; n <= last && n < scopes.size(); ++n) {
            if (chosen[n]) continue;
            chosen[n] = true;
            score = std::max(score, structure_.sectionOrder({scopes[n].start, level}));
        }
    }

    std::vector<Range> units;
    std::vector<bool> moving;
    std::size_t scope = 0;
    for (std::size_t n = 0; n < structure_.paragraphs.size(); ++n) {
        const auto paragraph = structure_.paragraphs[n];
        if (scope + 1 < scopes.size() && paragraph.start == scopes[scope + 1].start) ++scope;
        const bool picked = chosen[scope];
        if (units.empty() || picked != moving.back() || (!picked && structure_.boundaryOrder(n - 1) >= score)) {
            units.push_back(paragraph);
            moving.push_back(picked);
        } else units.back().end = paragraph.end;
    }
    if (units.size() < 2) return std::nullopt;

    std::vector<std::size_t> order(units.size());
    std::iota(order.begin(), order.end(), 0);
    if (direction < 0) {
        for (std::size_t n = 1; n < order.size(); ++n)
            if (moving[order[n]] && !moving[order[n - 1]]) std::swap(order[n], order[n - 1]);
    } else {
        for (auto n = order.size() - 1; n > 0; --n)
            if (moving[order[n - 1]] && !moving[order[n]]) std::swap(order[n - 1], order[n]);
    }
    if (std::is_sorted(order.begin(), order.end())) return std::nullopt;
    auto move = reorderGroups(units, order);
    move.level = score;
    move.keepStrongerBoundaries = true;
    for (std::size_t n = 0; n < order.size(); ++n) {
        if (moving[order[n]]) move.selectionRanges.push_back(move.slots[n]);
    }
    move.snapshot.selection = move.selectionRanges.front();
    return move;
}

MovePreview Document::reorderGroups(std::span<const Range> groups, std::span<const std::size_t> order) const {
    const auto& text = current_.text;
    MovePreview result;
    auto& output = result.snapshot.text;
    result.relocations.resize(2 * groups.size() - 1);
    result.slots.resize(groups.size());
    output.reserve(text.size());
    output.append(text, 0, groups.front().start);
    for (std::size_t index = 0; index < order.size(); ++index) {
        const auto original = order[index];
        result.relocations[2 * original] = {groups[original], output.size()};
        result.slots[index].start = output.size();
        output.append(segment(text, groups[original]));
        result.slots[index].end = output.size();
        if (index + 1 < order.size()) {
            const Range separator{groups[index].end, groups[index + 1].start};
            // The caret at a group's end belongs to that group. Blank lines
            // strictly between groups stay with their separator slot.
            result.relocations[2 * index + 1] = {
                {separator.start + 1, separator.end - 1}, output.size() + 1};
            output.append(segment(text, separator));
        }
    }
    output.append(text, groups.back().end);
    const auto first = result.map(current_.selection.start);
    const auto last = result.map(current_.selection.end);
    result.snapshot.selection = {std::min(first, last), std::max(first, last)};
    return result;
}

std::vector<ParagraphFragment> Document::fragments(std::span<const Range> ranges,
                                                   std::span<const Range> rectangular) const {
    std::vector<ParagraphFragment> result;
    for (const auto range : ranges) {
        if (!range.length()) continue;
        const auto first = groupAt(structure_.paragraphs, range.start);
        const auto last = groupAt(structure_.paragraphs, range.end - 1);
        const bool insideStart = !structure_.paragraphs.empty() &&
            structure_.paragraphs[first].start < range.start && range.start < structure_.paragraphs[first].end;
        const bool insideEnd = !structure_.paragraphs.empty() &&
            structure_.paragraphs[last].start < range.end && range.end < structure_.paragraphs[last].end;
        const auto rect = std::find(rectangular.begin(), rectangular.end(), range);
        result.push_back({range, insideStart, insideEnd, rect != rectangular.end() ? 1u : 0u});
    }
    return result;
}

namespace {
struct FragmentText {
    std::wstring text;
    std::vector<MovePreview::Relocation> offsets;
};

FragmentText assembleFragments(std::wstring_view text, std::span<const ParagraphFragment> pieces,
                               bool combine, bool smart, std::span<const Range> prefixes = {}) {
    FragmentText assembled;
    auto& output = assembled.text;
    const auto space = trivialCharacter;
    const ParagraphFragment* previous = nullptr;
    for (const auto& piece : pieces) {
        auto body = piece.source;
        if (previous) {
            const auto n = static_cast<std::size_t>(&piece - pieces.data());
            if (!prefixes.empty() && prefixes[n].length()) {
                assembled.offsets.push_back({prefixes[n], output.size()});
                output.append(segment(text, prefixes[n]));
            } else if (piece.rectangle && piece.rectangle == previous->rectangle) output += L'\n';
            else if (!piece.rectangle && !previous->rectangle && combine && previous->endsInside && piece.startsInside) {
                if (smart) {
                    const auto end = output.size();
                    const auto previousStart = assembled.offsets.back().destination;
                    while (output.size() > previousStart && space(output.back())) output.pop_back();
                    if (end != output.size()) assembled.offsets.back().source.end -= end - output.size();
                    while (body.start < body.end && space(text[body.start])) ++body.start;
                    if (!output.empty() && body.length()) output += L' ';
                }
            } else {
                const bool naturalGap = !piece.rectangle && !previous->rectangle &&
                    !previous->endsInside && !piece.startsInside && previous->source.end < body.start &&
                    std::all_of(text.begin() + previous->source.end, text.begin() + body.start, trivialCharacter) &&
                    std::count(text.begin() + previous->source.end, text.begin() + body.start, L'\n') >= 2;
                if (naturalGap) output.append(segment(text, {previous->source.end, body.start}));
                else output += L"\n\n";
            }
        }
        assembled.offsets.push_back({body, output.size()});
        output.append(segment(text, body));
        previous = &piece;
    }
    return assembled;
}
} // namespace

std::wstring Document::fragmentText(std::span<const ParagraphFragment> pieces, bool combine, bool smart) const {
    return assembleFragments(current_.text, pieces, combine, smart).text;
}

std::optional<Offset> Document::paragraphStepTarget(std::size_t first, std::size_t last, int direction) const {
    const auto& paragraphs = structure_.paragraphs;
    if (paragraphs.empty()) return std::nullopt;
    if (direction < 0) {
        if (first) return structure_.boundaries[first - 1].strength > 1 ? paragraphs[first - 1].end : paragraphs[first - 1].start;
        if (lineAt(paragraphs.front().start).line >= 2) return 0;
    } else {
        if (last + 1 < paragraphs.size())
            return structure_.boundaries[last].strength > 1 ? paragraphs[last + 1].start : paragraphs[last + 1].end;
        const auto trailing = segment(current_.text, {paragraphs.back().end, current_.text.size()});
        if (std::count(trailing.begin(), trailing.end(), L'\n') >= 3) return current_.text.size();
    }
    return std::nullopt;
}

std::optional<MovePreview> Document::previewSplice(std::span<const ParagraphFragment> pieces,
        Offset target, bool carrySeparator, bool combine, bool smart, bool joinPrevious, bool joinNext) const {
    const auto& text = current_.text;
    if (pieces.empty() || target > text.size()) return std::nullopt;
    const auto& paragraphs = structure_.paragraphs;
    std::vector<Range> removed, prefixes(pieces.size());
    for (const auto& piece : pieces) {
        auto cut = piece.source;
        if (cut.start < target && target < cut.end) return std::nullopt;
        if (!piece.rectangle && !paragraphs.empty()) {
            const auto first = groupAt(paragraphs, cut.start);
            const auto last = groupAt(paragraphs, cut.end ? cut.end - 1 : cut.end);
            if (cut.start == paragraphs[first].start && cut.end == paragraphs[last].end) {
                if (carrySeparator) {
                    cut.start = first ? paragraphs[first - 1].end : 0;
                    prefixes[&piece - pieces.data()] = {cut.start, piece.source.start};
                } else if (first && structure_.boundaries[first - 1].strength == 1) {
                    cut.start = paragraphs[first - 1].end;
                } else if (last + 1 < paragraphs.size()) {
                    // A long gap belongs to its position. If both sides have
                    // one, delete the body's line break and keep both runs.
                    cut.end = structure_.boundaries[last].strength == 1 ? paragraphs[last + 1].start : cut.end + 1;
                }
            }
        }
        removed.push_back(cut);
    }
    auto payload = assembleFragments(text, pieces, combine, smart, prefixes);
    if (payload.text.empty()) return std::nullopt;
    const auto leading = prefixes.front();
    std::sort(removed.begin(), removed.end(), [](Range left, Range right) { return left.start < right.start; });
    std::vector<Range> deletions;
    for (auto cut : removed) {
        if (!deletions.empty() && deletions.back().end >= cut.start)
            deletions.back().end = std::max(deletions.back().end, cut.end);
        else deletions.push_back(cut);
    }
    MovePreview move;
    move.repaginate = true;
    auto& output = move.snapshot.text;
    output.reserve(text.size() + 8);
    bool inserted = false;
    bool padAfter = false, joinAfter = false;
    const auto horizontal = [](wchar_t unit) { return unit != L'\n' && trivialCharacter(unit); };
    const auto append = [&](Range range) {
        if (!range.length()) return;
        if (padAfter) {
            if (target == 0 && range.start == 0 && structure_.content.start > 0) output += L'\n';
            else if (text[range.start] != L'\n') output += L"\n\n";
            padAfter = false;
        } else if (joinAfter) {
            joinAfter = false;
            while (range.start < range.end && horizontal(text[range.start])) ++range.start;
            if (range.length() && text[range.start] != L'\n' && !output.empty() &&
                !horizontal(output.back()) && output.back() != L'\n') output += L' ';
        }
        move.relocations.push_back({range, output.size()});
        output.append(segment(text, range));
    };
    const auto insert = [&] {
        inserted = true;
        const auto start = output.size();
        std::size_t trimmed = 0;
        const bool joined = joinPrevious || joinNext;
        if (carrySeparator && leading.length()) {
            const auto prefix = segment(text, leading);
            if (!output.empty() && output.back() != L'\n' && std::count(prefix.begin(), prefix.end(), L'\n') < 2)
                output += L"\n\n";
            move.relocations.push_back({leading, output.size()});
            output.append(prefix);
        } else if (joined && smart) {
            while (!output.empty() && horizontal(output.back())) {
                output.pop_back();
                if (!move.relocations.empty()) --move.relocations.back().source.end;
            }
            while (trimmed < payload.text.size() && horizontal(payload.text[trimmed])) ++trimmed;
            if (!output.empty() && output.back() != L'\n' && trimmed < payload.text.size()) output += L' ';
        } else if (!joined && !output.empty() && output.back() != L'\n') output += L"\n\n";
        const auto destination = output.size();
        for (auto offset : payload.offsets) {
            const auto discarded = offset.destination < trimmed ? trimmed - offset.destination : 0;
            if (discarded >= offset.source.length()) continue;
            offset.source.start += discarded;
            offset.destination = destination + offset.destination + discarded - trimmed;
            move.relocations.push_back(offset);
        }
        output.append(payload.text, trimmed, std::wstring::npos);
        move.selectionRanges.push_back({carrySeparator ? start : destination, output.size()});
        padAfter = !joined;
        joinAfter = joined && smart;
    };
    const auto retain = [&](Range range) {
        if (!inserted && target <= range.end) {
            const auto at = std::max(target, range.start);
            append({range.start, at});
            insert();
            append({at, range.end});
        } else append(range);
    };
    Offset cursor = 0;
    for (const auto cut : deletions) {
        retain({cursor, cut.start});
        cursor = cut.end;
    }
    retain({cursor, text.size()});
    if (output == text) return std::nullopt;
    std::sort(move.relocations.begin(), move.relocations.end(), [](const auto& a, const auto& b) {
        return a.source.start < b.source.start;
    });
    move.snapshot.selection = move.selectionRanges.front();
    return move;
}

Change difference(std::wstring_view before, std::wstring_view after, Range oldSelection, Offset caret) {
    Offset start = 0;
    Offset oldEnd = before.size();
    Offset newEnd = after.size();
    const Offset prefixLimit = std::min({oldEnd, newEnd, oldSelection.start, caret});
    while (start < prefixLimit && before[start] == after[start]) ++start;
    while (oldEnd > std::max(start, oldSelection.end) && newEnd > start && before[oldEnd - 1] == after[newEnd - 1]) {
        --oldEnd;
        --newEnd;
    }
    return {{start, oldEnd}, after.substr(start, newEnd - start)};
}

Offset previousGlyph(std::wstring_view text, Offset offset) {
    if (offset == 0) return 0;
    --offset;
    if (offset > 0 && lowSurrogate(text[offset]) && highSurrogate(text[offset - 1])) --offset;
    return offset;
}

Offset nextGlyph(std::wstring_view text, Offset offset) {
    if (offset >= text.size()) return text.size();
    ++offset;
    if (offset < text.size() && highSurrogate(text[offset - 1]) && lowSurrogate(text[offset])) ++offset;
    return offset;
}

Range Page::source() const { return {rows.front().source.start, rows.back().source.end}; }

std::size_t pageIndexAt(std::span<const Page> pages, Offset offset) {
    const auto after = std::upper_bound(pages.begin(), pages.end(), offset,
        [](Offset position, const Page& page) { return position < page.source().start; });
    return after == pages.begin() ? 0 : static_cast<std::size_t>(after - pages.begin() - 1);
}

std::size_t pagesTouched(std::span<const Page> pages, Range selection) {
    if (pages.empty() || !selection.length()) return 0;
    return pageIndexAt(pages, selection.end - 1) - pageIndexAt(pages, selection.start) + 1;
}

std::vector<Range> logicalRows(std::wstring_view text) {
    std::vector<Range> rows;
    for (Offset start = 0;;) {
        const auto next = text.find(L'\n', start);
        rows.push_back({start, next == std::wstring_view::npos ? text.size() : next});
        if (next == std::wstring_view::npos) return rows;
        start = next + 1;
    }
}

Offset Projection::toSource(Offset display) const {
    const auto next = std::upper_bound(folds.begin(), folds.end(), display,
        [](Offset position, const Fold& fold) { return position < fold.display.start; });
    if (next == folds.begin()) return display;
    const auto& fold = *std::prev(next);
    if (display < fold.display.end) return fold.source.start;
    return fold.source.end + display - fold.display.end;
}

Offset Projection::toDisplay(Offset source) const {
    const auto next = std::upper_bound(folds.begin(), folds.end(), source,
        [](Offset position, const Fold& fold) { return position < fold.source.start; });
    if (next == folds.begin()) return source;
    const auto& fold = *std::prev(next);
    if (source < fold.source.end) return fold.display.start;
    return fold.display.end + source - fold.source.end;
}

Projection projectFolds(std::wstring_view text, std::vector<Range> sections, const std::vector<Range>& rows,
                        const std::function<Offset(Range)>& fitInline) {
    std::sort(sections.begin(), sections.end(), [](Range a, Range b) {
        return a.start == b.start ? a.end > b.end : a.start < b.start;
    });
    Projection projection;
    projection.text.reserve(text.size());
    Offset copied = 0;
    for (const auto section : sections) {
        if (section.start < copied) continue; // An enclosing fold takes precedence.
        const auto first = std::lower_bound(rows.begin(), rows.end(), section.start,
            [](Range row, Offset offset) { return row.start < offset; });
        if (first == rows.end() || first->end >= section.end) continue;
        const auto tail = std::lower_bound(std::next(first), rows.end(), section.end,
            [](Range row, Offset offset) { return row.start < offset; });
        const bool standalone = tail - first >= 3;
        const auto hiddenStart = !standalone && fitInline ? fitInline(*first) : first->end;
        projection.text.append(text.substr(copied, hiddenStart - copied));
        const auto start = projection.text.size();
        projection.text += standalone ? L'\n' : L' ';
        projection.text.append(foldMarker);
        projection.folds.push_back({{hiddenStart, section.end}, {start, projection.text.size()}, section.start});
        copied = section.end;
    }
    projection.text.append(text.substr(copied));
    return projection;
}

Projection projectCompactFolds(std::wstring_view text, std::vector<Range> sections,
                               const std::vector<Range>& rows, bool additionalInfo) {
    std::sort(sections.begin(), sections.end(), [](Range left, Range right) {
        return left.start == right.start ? left.end > right.end : left.start < right.start;
    });
    Projection result;
    result.text.reserve(text.size());
    Offset copied = 0, hiddenThrough = 0;
    for (const auto section : sections) {
        if (section.start < hiddenThrough) continue;
        const auto rowAt = [&](Offset offset) {
            return std::lower_bound(rows.begin(), rows.end(), offset,
                [](Range row, Offset start) { return row.start < start; });
        };
        const auto body = segment(text, section);
        const auto lines = logicalRows(body);
        std::vector<Range> paragraphs;
        bool inParagraph = false;
        for (auto line : lines) {
            const auto value = segment(body, line);
            const bool content = !std::all_of(value.begin(), value.end(), trivialCharacter);
            line.start += section.start;
            line.end += section.start;
            if (content && !inParagraph) paragraphs.push_back(line);
            else if (content) paragraphs.back().end = line.end;
            inParagraph = content;
        }
        if (paragraphs.empty()) continue;
        const auto first = rowAt(paragraphs.front().start);
        const auto through = paragraphs.back().end;
        const auto end = rowAt(through);
        if (end - first <= 3) continue;
        auto opening = first;
        const bool hasHeading = paragraphs.size() > 1 && rowAt(paragraphs.front().end) - first <= 2;
        if (hasHeading) {
            const auto headingEnd = paragraphs.front().end;
            const auto second = paragraphs[1].start;
            result.text.append(segment(text, {copied, headingEnd}));
            const auto gap = result.text.size();
            result.text += L"\n\n";
            Projection::Fold separator{{headingEnd, second}, {gap, gap + 2}, section.start,
                {gap + 2, gap + 2}, {}, {gap + 1, gap + 1}, {}, section.end};
            separator.anchorRow = std::prev(rowAt(headingEnd))->start;
            separator.visibleThrough = second;
            result.folds.push_back(separator);
            copied = second;
            opening = rowAt(second);
        }
        const auto lastParagraph = rowAt(paragraphs.back().start);
        const auto last = std::prev(end);
        const bool shareMarkerRow = end - std::max(lastParagraph, opening + 1) >= 2;
        const auto penultimate = shareMarkerRow ? std::prev(last) : last;
        const bool keepLast = opening < last;
        result.text.append(segment(text, {copied, opening->end}));
        const auto displayStart = result.text.size();
        result.text += L'\n';
        const auto markerStart = result.text.size();
        result.text += foldMarker;
        const Range marker{markerStart, result.text.size()};
        const auto infoStart = result.text.size();
        if (additionalInfo) {
            if (paragraphs.size() > 1) result.text += L" [" + std::to_wstring(paragraphs.size()) + L" paragraphs]";
            else result.text += L" [" + std::to_wstring(end - first - 3) + L" lines]";
        }
        const Range info{infoStart, result.text.size()};
        auto retained = opening->end;
        Range markerRow{markerStart, result.text.size()}, lastRow{};
        if (shareMarkerRow) {
            result.text += L' ';
            const auto prefix = result.text.size() - markerStart;
            Offset column = 0;
            retained = penultimate->start;
            while (retained < penultimate->end && column < prefix) {
                column += text[retained] == L'\t' ? 4 - column % 4 : 1;
                retained = nextGlyph(text, retained);
            }
            if (retained > penultimate->start && retained < penultimate->end &&
                !trivialCharacter(text[previousGlyph(text, retained)])) {
                while (retained < penultimate->end && !trivialCharacter(text[retained])) {
                    retained = nextGlyph(text, retained);
                    ++column;
                }
            }
            while (retained < penultimate->end && trivialCharacter(text[retained])) {
                column += text[retained] == L'\t' ? 4 - column % 4 : 1;
                retained = nextGlyph(text, retained);
            }
            if (retained < penultimate->end && column > prefix) result.text.append(column - prefix, L' ');
            markerRow.end = result.text.size() + penultimate->end - retained;
        } else if (keepLast) {
            result.text += L'\n';
            retained = last->start;
        }
        const auto displayEnd = result.text.size();
        if (keepLast) {
            const auto tail = [&](Offset source) { return displayEnd + source - retained; };
            lastRow = {tail(last->start), tail(last->end)};
        }
        result.folds.push_back({{opening->end, retained}, {displayStart, displayEnd}, section.start,
            marker, info, markerRow, lastRow, section.end, opening->start, through});
        copied = retained;
        hiddenThrough = section.end;
    }
    result.text.append(text.substr(copied));
    return result;
}

std::vector<Range> compactRows(std::span<const Range> rows, const Projection& projection) {
    std::vector<Range> visible;
    visible.reserve(rows.size());
    auto fold = projection.folds.begin();
    Offset hiddenThrough = 0;
    for (const auto row : rows) {
        if (row.start < hiddenThrough) continue;
        if (fold != projection.folds.end() && fold->sectionEnd && row.start == fold->anchorRow) {
            visible.push_back({projection.toDisplay(row.start), fold->display.start});
            visible.push_back(fold->secondRow);
            if (fold->lastRow.length()) visible.push_back(fold->lastRow);
            hiddenThrough = fold->visibleThrough;
            ++fold;
        } else visible.push_back({projection.toDisplay(row.start), projection.toDisplay(row.end)});
    }
    return visible;
}

Offset Page::toSource(Offset visual) const {
    const auto next = std::upper_bound(rows.begin(), rows.end(), visual,
        [](Offset offset, const Row& row) { return offset < row.visualStart; });
    const auto& row = next == rows.begin() ? rows.front() : *std::prev(next);
    return row.source.start + std::min(visual - row.visualStart, row.source.length());
}

std::size_t Page::rowAt(Offset offset, std::optional<std::size_t> preferred) const {
    if (preferred && *preferred < rows.size()) {
        const auto span = rows[*preferred].source;
        if (span.start <= offset && offset <= span.end) return *preferred;
    }
    const auto next = std::upper_bound(rows.begin(), rows.end(), offset,
        [](Offset source, const Row& row) { return source < row.source.start; });
    return next == rows.begin() ? 0 : static_cast<std::size_t>(next - rows.begin() - 1);
}

Offset Page::toVisual(Offset offset) const {
    const auto& row = rows[rowAt(offset)];
    if (offset <= row.source.start) return row.visualStart;
    return row.visualStart + std::min(offset - row.source.start, row.source.length());
}

std::vector<Page> projectPages(const std::vector<Page>& printed, const Projection& projection) {
    if (projection.folds.empty()) return printed;
    std::vector<Page> visible;
    auto next = projection.folds.begin();
    const Projection::Fold* covering = nullptr;
    Offset hiddenThrough = 0;
    for (const auto& page : printed) {
        Page sheet;
        sheet.number = page.number;
        const auto append = [&](Range range) {
            if (!sheet.rows.empty()) sheet.display += L'\n';
            sheet.rows.push_back({range, sheet.display.size()});
            sheet.display.append(segment(projection.text, range));
        };
        for (const auto& row : page.rows) {
            if (row.source.start < hiddenThrough) continue;
            if (next != projection.folds.end() && next->sectionEnd) {
                if (row.source.start == next->anchorRow) {
                    append({projection.toDisplay(row.source.start), next->display.start});
                    append(next->secondRow);
                    if (next->lastRow.length()) append(next->lastRow);
                    hiddenThrough = next->visibleThrough;
                    ++next;
                } else append({projection.toDisplay(row.source.start), projection.toDisplay(row.source.end)});
                continue;
            }
            if (covering && covering->source.end <= row.source.start) covering = nullptr;
            if (covering) continue;
            if (next != projection.folds.end() && next->source.start <= row.source.end) {
                const auto& fold = *next++;
                const auto start = projection.toDisplay(row.source.start);
                if (projection.text[fold.display.start] == L'\n') {
                    append({start, fold.display.start});
                    append({fold.display.start + 1, fold.display.end});
                } else {
                    append({start, fold.display.end});
                }
                covering = &fold;
            } else {
                append({projection.toDisplay(row.source.start), projection.toDisplay(row.source.end)});
            }
        }
        if (sheet.rows.empty()) continue;
        sheet.hiddenRows = static_cast<int>(page.rows.size()) - static_cast<int>(sheet.rows.size());
        visible.push_back(std::move(sheet));
    }
    return visible;
}

std::vector<Page> paginate(std::wstring_view text, const Measure& measure, int asciiAdvance) {
    std::vector<Page> pages;
    const int width = paperWidth - 2 * paperMargin;
    const int tab = 4 * std::max(1, measure(L" "));
    for (Offset line = 0;;) {
        const auto newline = text.find(L'\n', line);
        const auto lineEnd = newline == std::wstring_view::npos ? text.size() : newline;
        const auto body = text.substr(line, lineEnd - line);
        const bool fixed = asciiAdvance > 0 && std::all_of(body.begin(), body.end(),
            [](wchar_t unit) { return L' ' <= unit && unit <= L'~'; });
        Offset start = line;
        do {
            Offset end = start;
            if (fixed) {
                const auto capacity = static_cast<Offset>(std::max(1, width / asciiAdvance));
                end = std::min(start + capacity, lineEnd);
                if (end < lineEnd) {
                    const auto wordBreak = text.substr(start, end - start).find_last_of(L" -");
                    if (wordBreak != std::wstring_view::npos) end = start + wordBreak + 1;
                }
            } else {
                Offset wordBreak = start;
                int pixels = 0;
                while (end < lineEnd) {
                    const auto next = nextGlyph(text, end);
                    const auto glyph = text.substr(end, next - end);
                    const auto advance = glyph == L"\t" ? tab - (pixels % tab) : measure(glyph);
                    if (pixels + advance > width && end > start) {
                        if (wordBreak > start) end = wordBreak;
                        break;
                    }
                    pixels += advance;
                    if (glyph == L" " || glyph == L"-" || glyph == L"\t") wordBreak = next;
                    end = next;
                }
            }
            appendPrintedRow(pages, text, {start, end});
            start = end;
        } while (start < lineEnd);
        if (newline == std::wstring_view::npos) break;
        line = newline + 1;
    }
    return pages;
}

std::vector<Page> movePages(const std::vector<Page>& printed, const MovePreview& move) {
    // Every moved section starts at a hard line break. Its already-wrapped rows
    // can move with it, while the blank rows between sections stay in their slots.
    std::vector<Range> rows;
    rows.reserve(printed.size() * linesPerPage);
    auto relocation = move.relocations.begin();
    for (const auto& page : printed) {
        for (const auto& row : page.rows) {
            const auto span = row.source;
            while (relocation != move.relocations.end() && relocation->source.end < span.start) ++relocation;
            if (relocation == move.relocations.end() || span.start < relocation->source.start) rows.push_back(span);
            else {
                const auto start = relocation->destination + span.start - relocation->source.start;
                rows.push_back({start, start + span.length()});
            }
        }
    }
    std::sort(rows.begin(), rows.end(), [](Range a, Range b) { return a.start < b.start; });
    std::vector<Page> pages;
    pages.reserve(printed.size());
    for (const auto row : rows) appendPrintedRow(pages, move.snapshot.text, row);
    return pages;
}

void replacePrintedLines(std::vector<Page>& printed, const std::vector<Page>& replacement,
                         std::wstring_view text, Range oldLines, Offset replacementEnd) {
    const auto findRow = [&](Offset offset) {
        const auto next = std::upper_bound(printed.begin(), printed.end(), offset,
            [](Offset position, const Page& page) { return position < page.source().start; });
        const auto page = std::prev(next);
        return static_cast<std::size_t>(page - printed.begin()) * linesPerPage + page->rowAt(offset);
    };
    const auto first = findRow(oldLines.start);
    const auto last = findRow(oldLines.end) + 1;
    const auto inserted = (replacement.size() - 1) * linesPerPage + replacement.back().rows.size();
    const auto shift = [&](Range span) -> Range {
        return {span.start - oldLines.end + replacementEnd, span.end - oldLines.end + replacementEnd};
    };
    const auto source = [&](const Row& row) -> Range {
        return {row.source.start + oldLines.start, row.source.end + oldLines.start};
    };
    if (inserted == last - first) {
        // Most edits keep their wrapped row count. The following pages keep
        // their rendered text and only their offsets in the source change.
        auto index = first;
        for (const auto& page : replacement) {
            for (const auto& row : page.rows) {
                printed[index / linesPerPage].rows[index % linesPerPage].source = source(row);
                ++index;
            }
        }
        for (std::size_t i = first / linesPerPage; i < printed.size(); ++i) {
            auto& page = printed[i];
            const auto pageStart = i * linesPerPage;
            if (pageStart >= last) {
                if (oldLines.end == replacementEnd) break;
                for (auto& row : page.rows) row.source = shift(row.source);
                continue;
            }
            page.display.clear();
            for (std::size_t r = 0; r < page.rows.size(); ++r) {
                auto& row = page.rows[r];
                if (pageStart + r >= last) row.source = shift(row.source);
                if (r) page.display += L'\n';
                row.visualStart = page.display.size();
                page.display.append(segment(text, row.source));
            }
        }
        return;
    }

    const auto firstPage = first / linesPerPage;
    std::vector<Page> suffix;
    suffix.reserve(printed.size() - firstPage + replacement.size());
    for (std::size_t i = 0; i < first % linesPerPage; ++i)
        appendPrintedRow(suffix, text, printed[firstPage].rows[i].source);
    for (const auto& page : replacement) for (const auto& row : page.rows)
        appendPrintedRow(suffix, text, source(row));
    for (auto p = last / linesPerPage; p < printed.size(); ++p) {
        const auto& page = printed[p];
        const auto firstRow = p == last / linesPerPage ? last % linesPerPage : 0;
        for (auto r = firstRow; r < page.rows.size(); ++r)
            appendPrintedRow(suffix, text, shift(page.rows[r].source));
    }
    printed.resize(firstPage);
    for (auto& page : suffix) {
        page.number += firstPage;
        printed.push_back(std::move(page));
    }
}

} // namespace slate
