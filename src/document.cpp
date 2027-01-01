#include "document.hpp"

#include <algorithm>
#include <locale>
#include <unordered_map>
#include <cstdlib>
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

bool joinsHyphenatedWord(std::wstring_view left, std::wstring_view right) {
    constexpr std::wstring_view hyphens = L"-\u00ad\u058a\u2010\u2011\u2012\u2013\ufe63\uff0d";
    if (left.size() < 2 || right.empty() || hyphens.find(left.back()) == hyphens.npos) return false;
    const auto& types = characterTypes();
    return types.is(std::ctype_base::alpha, left[left.size() - 2]) &&
        types.is(std::ctype_base::alpha, right.front());
}

std::optional<int> parseMultiplier(std::wstring_view value) {
    if (value.empty()) return std::nullopt;
    const bool negative = value.front() == L'-';
    if (negative || value.front() == L'+') value.remove_prefix(1);
    const auto decimal = value.find_first_of(L".,");
    const auto whole = value.substr(0, decimal);
    const auto fraction = decimal == std::wstring_view::npos ? std::wstring_view{} : value.substr(decimal + 1);
    const auto digit = [](wchar_t unit) { return L'0' <= unit && unit <= L'9'; };
    if ((whole.empty() && fraction.empty()) || !std::all_of(whole.begin(), whole.end(), digit) ||
        !std::all_of(fraction.begin(), fraction.end(), digit) ||
        (fraction.size() > 1 && fraction.substr(1).find_first_not_of(L'0') != std::wstring_view::npos))
        return std::nullopt;
    int units = 0;
    for (const auto ch : whole) {
        units = units * 10 + ch - L'0';
        if (units > maxMultiplierTenths / 10) return std::nullopt;
    }
    const auto tenths = units * 10 + (fraction.empty() ? 0 : fraction.front() - L'0');
    if (tenths > maxMultiplierTenths) return std::nullopt;
    return negative ? -tenths : tenths;
}

std::wstring formatTenths(std::int64_t value) {
    auto output = value < 0 && value > -10 ? std::wstring(L"-0") : std::to_wstring(value / 10);
    if (const auto fraction = value % 10) output += L"." + std::to_wstring(std::abs(fraction));
    return output;
}

Offset Structure::paragraphIndent(Offset start) const {
    return paragraphs.empty() ? 0 : scores[groupAt(paragraphs, start)].indentation;
}

std::vector<Range> Structure::groups(std::size_t level) const {
    if (level == 0) throw std::invalid_argument("Structure levels start at one");
    if (level == 1 || paragraphs.empty()) return paragraphs;
    std::vector<Range> result;
    Offset start = content.start;
    for (std::size_t n = 0; n < boundaries.size(); ++n) {
        const auto& boundary = boundaries[n];
        if (handleLevel(n + 1) < level) continue;
        result.push_back({start, boundary.span.start});
        start = boundary.span.end;
    }
    result.push_back({start, content.end});
    return result;
}

std::size_t Structure::levelCount() const {
    return collectionLevels_.empty() ? 1 : collectionLevels_.front();
}

std::size_t Structure::handleLevel(std::size_t paragraph) const { return scores.at(paragraph).order + 1; }

std::optional<SectionKey> Structure::sectionHandle(std::size_t paragraph) const {
    if (paragraph >= paragraphs.size() || paragraphs[paragraph] == content) return std::nullopt;
    for (auto candidate : collectionLevels_) {
        if (candidate > handleLevel(paragraph)) continue;
        const SectionKey key{paragraphs[paragraph].start, candidate};
        if (const auto group = sectionAt(key); group && *group != content) return key;
    }
    return std::nullopt;
}

std::optional<Range> Structure::sectionAt(SectionKey key) const {
    if (!key.level || paragraphs.empty()) return std::nullopt;
    const auto paragraph = groupAt(paragraphs, key.start);
    if (paragraphs[paragraph].start != key.start || key.level > handleLevel(paragraph)) return std::nullopt;
    if (key.level == 1) return paragraphs[paragraph];
    for (auto i = paragraph; i < boundaries.size(); ++i)
        if (handleLevel(i + 1) >= key.level) return Range{key.start, boundaries[i].span.start};
    return Range{key.start, content.end};
}

std::size_t Structure::sectionOrder(SectionKey key) const {
    return key.level > 1 ? key.level - 1 : paragraphs.empty() ? 0 : scores[groupAt(paragraphs, key.start)].order;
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
            unit == L'\u2029' || unit == L'\u200b' || unit == L'\u202f' || unit == L'\u205f' || unit == L'\u3000';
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

std::int64_t StructureAnalysis::contribution(StructureFactor factor, Offset units, bool capped) const {
    const auto index = static_cast<std::size_t>(factor);
    if (!enabled[index]) return 0;
    const auto weight = static_cast<std::int64_t>(units) * multipliers[index];
    if (capped && (factor == StructureFactor::blanks || factor == StructureFactor::followingBlanks)) {
        const auto capIndex = factor == StructureFactor::blanks ? 0u : 1u;
        const auto limit = static_cast<std::int64_t>(blankCaps[capIndex]);
        if (blankCapEnabled[capIndex]) return std::clamp(weight, -limit, limit);
    }
    return weight;
}

static bool structureBlank(std::wstring_view line) {
    return line.find_first_not_of(L'\t') == line.npos;
}

void Document::updateStructure() {
    ++revision_;
    dirty_ = current_.text != saved_;
    lines_ = logicalRows(current_.text);
    pageBreaks_.clear();
    structure_ = {};
    auto& tree = structure_;
    const auto& text = current_.text;
    tree.content = {text.size(), text.size()};
    const auto& rules = analysis_;
    const auto& characters = characterTypes();
    std::set<std::size_t, std::greater<>> collectionLevels;
    Offset blanks = 0, longest = 0;
    bool shortOpening = false, hardBoundary = false;
    const auto blankUnits = [&] { return longest ? longest - 1 : 0; };
    const auto finishParagraph = [&] {
        auto& score = tree.scores.back();
        score.factors[static_cast<std::size_t>(StructureFactor::indentation)] = score.indentation;
        score.factors[static_cast<std::size_t>(StructureFactor::shortLine)] = shortOpening;
        score.factors[static_cast<std::size_t>(StructureFactor::followingBlanks)] = blankUnits();
        for (std::size_t i = 0; i < score.factors.size(); ++i)
            score.weight += rules.contribution(static_cast<StructureFactor>(i), score.factors[i]);
        const auto size = static_cast<std::int64_t>(std::max(1u, rules.orderSize)) * 10;
        score.rawOrder = score.weight / size - (score.weight % size < 0);
        const auto order = static_cast<Offset>(std::max<std::int64_t>(0, score.rawOrder));
        score.order = rules.capEnabled ? std::min<Offset>(order, rules.cap) : order;
        if (score.order) collectionLevels.insert(score.order + 1);
    };
    for (const auto line : lines_) {
        const bool pageEnds = line.end < text.size() && text[line.end] == pageBreakCharacter;
        if (pageEnds) pageBreaks_.push_back(line.end);
        if (structureBlank(segment(text, line))) {
            if (pageEnds) {
                hardBoundary = true;
                blanks = 0;
            } else if (line.start && text[line.start - 1] == pageBreakCharacter && line.start == text.size()) {
                // A trailing manual break opens a page without adding an empty-line point.
            } else longest = std::max(longest, ++blanks);
            continue;
        }
        blanks = 0;
        auto first = line.start;
        while (first < line.end && trivialCharacter(text[first])) ++first;
        if (first == line.end) {
            hardBoundary |= pageEnds;
            continue;
        }
        const auto indent = static_cast<Offset>(std::count_if(text.begin() + line.start, text.begin() + first, indentationSpace));
        const auto opening = tree.paragraphs.empty();
        if (opening || longest || hardBoundary) {
            if (opening) tree.content.start = line.start;
            else {
                finishParagraph();
                tree.boundaries.push_back({{tree.paragraphs.back().end, line.start}, longest});
            }
            tree.paragraphs.push_back(line);
            Offset upper = 0, cased = 0, words = 0;
            bool inWord = false, number = false;
            for (auto offset = first; offset < line.end; offset = nextGlyph(text, offset)) {
                const auto unit = text[offset];
                const bool upperCase = characters.is(std::ctype_base::upper, unit);
                upper += upperCase;
                cased += upperCase || characters.is(std::ctype_base::lower, unit);
                const bool inText = !trivialCharacter(unit);
                words += inText && !inWord;
                inWord = inText;
            }
            for (auto offset = line.start, column = Offset{0}; column < rules.numberCharacters && offset < line.end;
                 ++column, offset = nextGlyph(text, offset)) {
                if (characters.is(std::ctype_base::digit, text[offset])) {
                    number = true;
                    break;
                }
            }
            shortOpening = words <= rules.shortWords;
            auto& score = tree.scores.emplace_back();
            score.indentation = indent;
            score.factors[static_cast<std::size_t>(StructureFactor::blanks)] = blankUnits();
            score.factors[static_cast<std::size_t>(StructureFactor::uppercase)] =
                cased && upper * 100 >= cased * rules.uppercasePercent;
            score.factors[static_cast<std::size_t>(StructureFactor::firstParagraph)] = opening ? rules.firstBonus : 0;
            score.factors[static_cast<std::size_t>(StructureFactor::openingNumber)] = number;
        } else {
            tree.paragraphs.back().end = line.end;
            tree.scores.back().indentation = std::min(tree.scores.back().indentation, indent);
            shortOpening = false;
        }
        longest = 0;
        hardBoundary = pageEnds;
        tree.content.end = line.end;
    }
    if (!tree.paragraphs.empty()) finishParagraph();
    tree.collectionLevels_.assign(collectionLevels.begin(), collectionLevels.end());
}

Offset MovePreview::map(Offset source) const {
    const auto next = std::upper_bound(relocations.begin(), relocations.end(), source,
        [](Offset position, const Relocation& relocation) { return position < relocation.source.start; });
    if (next == relocations.begin()) return source;
    const auto& relocation = *std::prev(next);
    if (source > relocation.source.end) return source;
    return relocation.destination + source - relocation.source.start;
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
void separateParagraphs(std::wstring& left, std::wstring_view right) {
    if ((!left.empty() && left.back() == pageBreakCharacter) ||
        (!right.empty() && right.front() == pageBreakCharacter)) return;
    const auto trailing = left.find_last_not_of(L'\n');
    const auto leading = right.find_first_not_of(L'\n');
    const auto before = trailing == std::wstring::npos ? left.size() : left.size() - trailing - 1;
    const auto after = leading == std::wstring_view::npos ? right.size() : leading;
    if (before + after < 2) left.append(2 - before - after, L'\n');
}

struct FragmentText {
    std::wstring text;
    std::vector<MovePreview::Relocation> offsets;
};

FragmentText assembleFragments(std::wstring_view text, std::span<const ParagraphFragment> pieces,
                               bool combine, bool smart, bool mergeHyphenated, std::span<const Range> prefixes = {}) {
    FragmentText assembled;
    auto& output = assembled.text;
    const auto space = [](wchar_t unit) { return unit != pageBreakCharacter && trivialCharacter(unit); };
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
                    while (body.start < body.end && space(text[body.start])) ++body.start;
                    const auto followsBreak = [&](Offset leftEnd) {
                        if (leftEnd >= body.start || text[leftEnd] != L'\n') return false;
                        const auto gap = segment(text, {leftEnd + 1, body.start});
                        return std::all_of(gap.begin(), gap.end(), [](wchar_t unit) {
                            return unit == L' ' || unit == L'\t';
                        });
                    };
                    const auto leftEnd = assembled.offsets.back().source.end - (end - output.size());
                    const bool joinWord = mergeHyphenated && output.size() > previousStart && followsBreak(leftEnd) &&
                        joinsHyphenatedWord(output, segment(text, body));
                    if (joinWord) output.pop_back();
                    assembled.offsets.back().source.end -= end - output.size();
                    if (!joinWord && !output.empty() && body.length()) output += L' ';
                }
            } else {
                const bool naturalGap = !piece.rectangle && !previous->rectangle &&
                    !previous->endsInside && !piece.startsInside && previous->source.end < body.start &&
                    std::all_of(text.begin() + previous->source.end, text.begin() + body.start, space) &&
                    std::count(text.begin() + previous->source.end, text.begin() + body.start, L'\n') >= 2;
                if (naturalGap) output.append(segment(text, {previous->source.end, body.start}));
                else separateParagraphs(output, segment(text, body));
            }
        }
        assembled.offsets.push_back({body, output.size()});
        output.append(segment(text, body));
        previous = &piece;
    }
    return assembled;
}
} // namespace

std::wstring Document::fragmentText(std::span<const ParagraphFragment> pieces, bool combine, bool smart,
                                    bool mergeHyphenated) const {
    return assembleFragments(current_.text, pieces, combine, smart, mergeHyphenated).text;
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
        Offset target, bool carrySeparator, bool combine, bool smart, bool joinPrevious, bool joinNext, bool mergeHyphenated) const {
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
                } else if (first && segment(text, structure_.boundaries[first - 1].span) == L"\n\n") {
                    cut.start = paragraphs[first - 1].end;
                } else if (last + 1 < paragraphs.size()) {
                    // A long gap belongs to its position. If both sides have
                    // one, delete the body's line break and keep both runs.
                    const auto gap = segment(text, structure_.boundaries[last].span);
                    if (gap == L"\n\n") cut.end = paragraphs[last + 1].start;
                    else if (!gap.empty() && gap.front() == L'\n') ++cut.end;
                }
            }
        }
        // A drop back into a single piece's vacated slot is a no-op. Reassembling
        // a paragraph there would apply the removal rules to its own separator.
        if (pieces.size() == 1 && !joinPrevious && !joinNext && cut.start <= target && target <= cut.end)
            return std::nullopt;
        removed.push_back(cut);
    }
    auto payload = assembleFragments(text, pieces, combine, smart, mergeHyphenated, prefixes);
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
    auto& output = move.snapshot.text;
    output.reserve(text.size() + 8);
    bool inserted = false;
    bool padAfter = false, joinAfter = false;
    const auto horizontal = [](wchar_t unit) { return !hardLineBreak(unit) && trivialCharacter(unit); };
    const auto append = [&](Range range) {
        if (!range.length()) return;
        if (padAfter) {
            if (target == 0 && range.start == 0 && structure_.content.start > 0) output += L'\n';
            else if (!hardLineBreak(text[range.start])) separateParagraphs(output, segment(text, range));
            padAfter = false;
        } else if (joinAfter) {
            joinAfter = false;
            while (range.start < range.end && horizontal(text[range.start])) ++range.start;
            if (range.length() && !hardLineBreak(text[range.start]) && !output.empty() &&
                !horizontal(output.back()) && !hardLineBreak(output.back())) output += L' ';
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
            if (!output.empty() && !hardLineBreak(output.back()) && std::count(prefix.begin(), prefix.end(), L'\n') < 2 && prefix.find(pageBreakCharacter) == prefix.npos)
                output += L"\n\n";
            move.relocations.push_back({leading, output.size()});
            output.append(prefix);
        } else if (joined && smart) {
            while (!output.empty() && horizontal(output.back())) {
                const auto end = output.size();
                output.pop_back();
                if (!move.relocations.empty()) {
                    auto& tail = move.relocations.back();
                    if (tail.destination + tail.source.length() == end) {
                        if (tail.source.length() == 1) move.relocations.pop_back();
                        else --tail.source.end;
                    }
                }
            }
            while (trimmed < payload.text.size() && horizontal(payload.text[trimmed])) ++trimmed;
            if (!output.empty() && !hardLineBreak(output.back()) && trimmed < payload.text.size()) output += L' ';
        } else if (!joined && !output.empty() && !hardLineBreak(output.back())) separateParagraphs(output, payload.text);
        const auto destination = output.size();
        for (auto offset : payload.offsets) {
            const auto discarded = offset.destination < trimmed ? trimmed - offset.destination : 0;
            if (discarded >= offset.source.length()) continue;
            offset.source.start += discarded;
            offset.destination = destination + offset.destination + discarded - trimmed;
            move.relocations.push_back(offset);
        }
        output.append(payload.text, trimmed, std::wstring::npos);
        move.insertedContent = {destination, output.size()};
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
        const auto next = text.find_first_of(hardLineBreaks, start);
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

const Projection::Fold* Projection::foldCovering(Offset source) const {
    const auto next = std::upper_bound(folds.begin(), folds.end(), source,
        [](Offset position, const Fold& fold) { return position < fold.section; });
    if (next == folds.begin()) return nullptr;
    const auto& fold = *std::prev(next);
    return fold.marker.length() && source < fold.sectionEnd ? &fold : nullptr;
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
        bool startParagraph = true;
        for (auto line : lines) {
            const auto value = segment(body, line);
            const bool content = !std::all_of(value.begin(), value.end(), trivialCharacter);
            line.start += section.start;
            line.end += section.start;
            if (content) {
                if (startParagraph) paragraphs.push_back(line);
                else paragraphs.back().end = line.end;
                startParagraph = false;
            } else if (structureBlank(value)) startParagraph = true;
            if (line.end < section.end && text[line.end] == pageBreakCharacter) startParagraph = true;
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
        const bool hideBodyOpening = hasHeading && paragraphs.size() == 2 &&
            std::count_if(opening, end, [&](Range row) {
                const auto line = segment(text, row);
                return std::any_of(line.begin(), line.end(), [](wchar_t unit) { return !trivialCharacter(unit); });
            }) <= 3;
        const auto lastParagraph = rowAt(paragraphs.back().start);
        const auto last = std::prev(end);
        const bool shareMarkerRow = end - std::max(lastParagraph, opening + 1) >= 2;
        const auto penultimate = shareMarkerRow ? std::prev(last) : last;
        const bool keepLast = opening < last;
        if (!hideBodyOpening) result.text.append(segment(text, {copied, opening->end}));
        const auto displayStart = result.text.size();
        if (!hideBodyOpening) result.text += L'\n';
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
                column += text[retained] == L'\t' ? 4 - column % 4 : text[retained] != L'\u200b';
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
                column += text[retained] == L'\t' ? 4 - column % 4 : text[retained] != L'\u200b';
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
        result.folds.push_back({{hideBodyOpening ? opening->start : opening->end, retained}, {displayStart, displayEnd}, section.start,
            marker, info, markerRow, lastRow, section.end, opening->start, through, !hideBodyOpening});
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
        if (fold != projection.folds.end() && row.start == fold->anchorRow) {
            if (fold->keepAnchor) visible.push_back({projection.toDisplay(row.start), fold->display.start});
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
            if (next != projection.folds.end() && row.source.start == next->anchorRow) {
                if (next->keepAnchor) append({projection.toDisplay(row.source.start), next->display.start});
                append(next->secondRow);
                if (next->lastRow.length()) append(next->lastRow);
                hiddenThrough = next->visibleThrough;
                ++next;
            } else append({projection.toDisplay(row.source.start), projection.toDisplay(row.source.end)});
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
        const auto newline = text.find_first_of(hardLineBreaks, line);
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
                    const auto advance = glyph == L"\t" ? tab - (pixels % tab) : glyph == L"\u200b" ? 0 : measure(glyph);
                    if (pixels + advance > width && end > start) {
                        if (wordBreak > start) end = wordBreak;
                        break;
                    }
                    pixels += advance;
                    if (glyph == L" " || glyph == L"-" || glyph == L"\t" || glyph == L"\u200b") wordBreak = next;
                    end = next;
                }
            }
            appendPrintedRow(pages, text, {start, end});
            start = end;
        } while (start < lineEnd);
        if (newline == std::wstring_view::npos) break;
        if (text[newline] == pageBreakCharacter) {
            pages.emplace_back();
            pages.back().number = pages.size();
        }
        line = newline + 1;
    }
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
