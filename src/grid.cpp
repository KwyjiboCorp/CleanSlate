#include "grid.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace slate {
namespace {
bool cuttableGlyph(wchar_t unit) {
    return unit != L' ' && unit != L'\t' && unit != L'\u00a0' && unit != L'\u200b';
}

Offset lineIndex(std::span<const Range> lines, Offset offset) {
    return static_cast<Offset>(std::upper_bound(lines.begin(), lines.end(), offset,
        [](Offset value, Range line) { return value < line.start; }) - lines.begin() - 1);
}

void addCells(std::vector<GridCell>& row, std::wstring_view part, Offset column, Offset origin) {
    for (Offset n = 0; n < part.size();) {
        const auto next = nextGlyph(part, n);
        const auto end = nextColumn(part[n], column);
        if (part[n] == L'\t') {
            for (; column < end; ++column) row.push_back({column - origin, L" "});
        } else if (end > column) {
            row.push_back({column - origin, std::wstring(part.substr(n, next - n))});
        }
        column = end;
        n = next;
    }
}
} // namespace

Offset gridColumns(std::wstring_view line) {
    Offset column = 0;
    for (Offset n = 0; n < line.size(); n = nextGlyph(line, n)) column = nextColumn(line[n], column);
    return column;
}

bool TextGrid::empty() const {
    return !width || std::none_of(rows.begin(), rows.end(), [](const auto& row) { return !row.empty(); });
}

std::wstring inlinePaste(std::wstring_view text, bool mergeHyphenated) {
    std::wstring result;
    result.reserve(text.size());
    const auto padding = [](wchar_t ch) { return ch == L' ' || ch == L'\t'; };
    Offset start = 0;
    bool previousHyphenMayJoin = false;
    while (start < text.size()) {
        const auto boundary = text.find_first_of(L"\r\n\f", start);
        auto end = std::min(boundary, text.size());
        while (start < end && padding(text[start])) ++start;
        while (end > start && padding(text[end - 1])) --end;
        const auto line = text.substr(start, end - start);
        if (!line.empty()) {
            if (previousHyphenMayJoin && joinsHyphenatedWord(result, line)) result.pop_back();
            else if (!result.empty()) result += L' ';
            result.append(line);
        }
        if (boundary == std::wstring_view::npos) break;
        previousHyphenMayJoin = mergeHyphenated && !line.empty() && end == boundary && text[boundary] != pageBreakCharacter;
        start = boundary + 1;
        if (text[boundary] == L'\r' && start < text.size() && text[start] == L'\n') ++start;
    }
    return result;
}

GridPoint gridPoint(std::wstring_view text, std::span<const Range> lines, Offset offset) {
    const auto index = lineIndex(lines, offset);
    const auto line = lines[index];
    return {index, gridColumns(segment(text, {line.start, std::min(offset, line.end)}))};
}

Offset columnOffset(std::wstring_view line, Offset target) {
    Offset column = 0;
    Offset n = 0;
    for (; n < line.size(); n = nextGlyph(line, n)) {
        const auto end = nextColumn(line[n], column);
        if (target < end) return target - column < end - target ? n : nextGlyph(line, n);
        column = end;
    }
    return n;
}

GridBox gridBox(GridPoint anchor, GridPoint current) {
    return {{std::min(anchor.line, current.line), std::min(anchor.column, current.column)},
            {std::max(anchor.line, current.line), std::max(anchor.column, current.column)}};
}

std::vector<Range> boxRanges(std::wstring_view text, std::span<const Range> lines, GridBox box) {
    std::vector<Range> result;
    for (auto line = box.first.line; line <= box.last.line && line < lines.size(); ++line) {
        const auto span = lines[line];
        const auto value = segment(text, span);
        result.push_back({span.start + columnOffset(value, box.first.column),
            span.start + columnOffset(value, box.last.column)});
    }
    return result;
}

std::vector<Range> mergeRanges(std::vector<Range> ranges) {
    std::erase_if(ranges, [](Range span) { return span.start >= span.end; });
    std::sort(ranges.begin(), ranges.end(), [](Range left, Range right) { return left.start < right.start; });
    std::vector<Range> merged;
    for (const auto range : ranges) {
        if (!merged.empty() && range.start <= merged.back().end) merged.back().end = std::max(merged.back().end, range.end);
        else merged.push_back(range);
    }
    return merged;
}

GridCopy copyGrid(std::wstring_view text, std::span<const Range> lines, std::span<const Range> ranges,
                  std::optional<GridBox> box) {
    GridCopy result;
    if (ranges.empty()) return result;
    if (box) {
        result.grid.width = box->last.column - box->first.column;
        result.grid.rows.resize(box->last.line - box->first.line + 1);
        for (Offset n = 0; n < ranges.size(); ++n) {
            const auto part = segment(text, ranges[n]);
            result.text.append(part);
            if (n + 1 < ranges.size() && (part.empty() || part.back() != L'\n')) result.text += L'\n';
            const auto view = segment(text, lines[box->first.line + n]);
            Offset column = 0;
            for (Offset i = 0; i < view.size() && column < box->last.column;) {
                const auto next = nextGlyph(view, i);
                const auto end = nextColumn(view[i], column);
                if (end > box->first.column) {
                    if (view[i] == L'\t') {
                        for (auto col = std::max(column, box->first.column); col < std::min(end, box->last.column); ++col)
                            result.grid.rows[n].push_back({col - box->first.column, L" "});
                    } else {
                        result.grid.rows[n].push_back({column - box->first.column, std::wstring(view.substr(i, next - i))});
                    }
                }
                column = end;
                i = next;
            }
        }
        return result;
    }
    struct Part { Offset line, column; std::wstring_view text; };
    std::vector<Part> parts;
    const auto first = gridPoint(text, lines, ranges.front().start).line;
    auto last = first;
    Offset left = std::numeric_limits<Offset>::max();
    Offset right = 0;
    for (const auto range : ranges) {
        result.text.append(segment(text, range));
        if (!range.length()) continue;
        const auto from = gridPoint(text, lines, range.start);
        const auto through = lineIndex(lines, range.end - 1);
        last = std::max(last, through);
        for (auto line = from.line; line <= through; ++line) {
            const auto span = Range{std::max(range.start, lines[line].start), std::min(range.end, lines[line].end)};
            const auto column = line == from.line ? from.column : 0;
            if (span.length()) {
                const auto part = segment(text, span);
                parts.push_back({line, column, part});
                left = std::min(left, column);
                auto endColumn = column;
                for (Offset n = 0; n < part.size(); n = nextGlyph(part, n)) endColumn = nextColumn(part[n], endColumn);
                right = std::max(right, endColumn);
            }
        }
    }
    result.grid.rows.resize(last - first + 1);
    result.grid.width = right ? right - left : 0;
    for (const auto& part : parts) addCells(result.grid.rows[part.line - first], part.text, part.column, left);
    return result;
}

GridCopy copyMixedGrid(std::wstring_view text, std::span<const Range> lines, std::span<const Range> ranges,
                       std::span<const GridBox> rectangles) {
    std::vector<Offset> breaks;
    for (const auto& box : rectangles) {
        for (auto line = box.first.line; line < box.last.line && line < lines.size(); ++line)
            breaks.push_back(lines[line].end);
    }
    return copyGridWithBreaks(text, lines, ranges, std::move(breaks));
}

GridCopy copyGridWithBreaks(std::wstring_view text, std::span<const Range> lines, std::span<const Range> ranges,
                           std::vector<Offset> breaks) {
    auto copied = copyGrid(text, lines, ranges);
    if (breaks.empty() || copied.text.empty()) return copied;
    std::sort(breaks.begin(), breaks.end());
    breaks.erase(std::unique(breaks.begin(), breaks.end()), breaks.end());
    copied.text.clear();
    auto nextBreak = breaks.begin();
    for (const auto range : ranges) {
        while (nextBreak != breaks.end() && *nextBreak < range.start) {
            if (!copied.text.empty() && copied.text.back() != L'\n') copied.text += L'\n';
            ++nextBreak;
        }
        auto start = range.start;
        while (nextBreak != breaks.end() && *nextBreak <= range.end) {
            copied.text.append(segment(text, {start, *nextBreak}));
            start = *nextBreak++;
            if (start == range.end || text[start] != L'\n') {
                if (!copied.text.empty() && copied.text.back() != L'\n') copied.text += L'\n';
            }
        }
        copied.text.append(segment(text, {start, range.end}));
    }
    return copied;
}

TextGrid textGrid(std::wstring_view text) {
    TextGrid grid;
    for (const auto span : logicalRows(text)) {
        const auto line = segment(text, span);
        grid.width = std::max(grid.width, gridColumns(line));
        addCells(grid.rows.emplace_back(), line, 0, 0);
    }
    return grid;
}

std::wstring gridClipboardText(const TextGrid& grid) {
    std::wstring text;
    for (Offset line = 0; line < grid.rows.size(); ++line) {
        if (line) text += L'\n';
        Offset column = 0;
        for (const auto& cell : grid.rows[line]) {
            text.append(cell.column - column, L' ');
            text.append(cell.glyph);
            column = cell.column + 1;
        }
    }
    return text;
}

GridEdit placeGrid(std::wstring_view text, std::span<const Range> lines, const TextGrid& grid,
                   GridOrigin origin, GridMode mode, std::optional<Offset> right) {
    using Coordinate = std::ptrdiff_t;
    const auto left = std::max<Coordinate>(0, origin.column);
    const auto end = origin.column + static_cast<Coordinate>(grid.width);
    const auto limit = right ? std::min(end, static_cast<Coordinate>(*right)) : end;
    const auto first = std::max<Coordinate>(0, origin.line);
    const auto last = origin.line + static_cast<Coordinate>(grid.rows.size());
    GridEdit result;
    result.snapshot.text.reserve(text.size());
    auto& output = result.snapshot.text;
    if (left >= limit || first >= last) {
        output.assign(text);
        return result;
    }

    const auto appendGlyph = [&](std::wstring_view glyph) {
        const auto start = output.size();
        output.append(glyph);
        if (!result.placed.empty() && result.placed.back().end == start) result.placed.back().end = output.size();
        else result.placed.push_back({start, output.size()});
    };
    // Preserve unmodified lines, including a final empty line, verbatim.
    const auto prefix = std::min(static_cast<Offset>(first), lines.size());
    output.append(text.substr(0, prefix < lines.size() ? lines[prefix].start : text.size()));
    auto outputRows = prefix;
    for (auto line = first; line < last; ++line) {
        const auto& cells = grid.rows[static_cast<Offset>(line - origin.line)];
        const auto from = static_cast<Offset>(left - origin.column);
        const auto to = static_cast<Offset>(limit - origin.column);
        auto cell = std::lower_bound(cells.begin(), cells.end(), from,
            [](const GridCell& entry, Offset value) { return entry.column < value; });
        const auto physical = static_cast<Offset>(line);
        const bool present = physical < lines.size();
        const auto existing = present ? segment(text, lines[physical]) : std::wstring_view{};
        if (mode != GridMode::fill && (cell == cells.end() || cell->column >= to)) {
            if (present) {
                output.append(existing);
                if (physical + 1 < lines.size()) output += text[lines[physical].end];
                outputRows = physical + 1;
            }
            continue;
        }

        if (!present) output.append(physical + 1 - outputRows, L'\n');
        const auto before = result.placed.empty() ? 0 : result.placed.back().end;
        const auto sourceGlyph = [&](Coordinate column) -> std::wstring_view {
            if (column < left || column >= limit) return {};
            if (cell != cells.end() && origin.column + static_cast<Coordinate>(cell->column) == column)
                return (cell++)->glyph;
            return mode == GridMode::fill ? std::wstring_view(L"\u00a0") : std::wstring_view{};
        };
        Coordinate column = 0;
        for (Offset pos = 0; pos < existing.size();) {
            const auto next = nextGlyph(existing, pos);
            const auto stop = static_cast<Coordinate>(nextColumn(existing[pos], static_cast<Offset>(column)));
            if (stop == column) {
                output.append(existing.substr(pos, next - pos));
                pos = next;
                continue;
            }
            const bool tab = existing[pos] == L'\t';
            const bool viable = mode != GridMode::obscure || tab || existing[pos] == L' ' || existing[pos] == L'\u00a0';
            if (tab && column < limit && stop > left) {
                // Expand a destination tab only when at least one of its columns is pasted over.
                std::wstring_view replacements[4];
                bool replaced = false;
                for (auto c = column; c < stop; ++c) {
                    auto& glyph = replacements[c - column];
                    glyph = sourceGlyph(c);
                    replaced |= !glyph.empty();
                }
                if (!replaced) output += L'\t';
                else for (auto c = column; c < stop; ++c) {
                    const auto glyph = replacements[c - column];
                    if (glyph.empty()) output += L' ';
                    else appendGlyph(glyph);
                }
            } else {
                const auto glyph = sourceGlyph(column);
                if (viable && !glyph.empty()) appendGlyph(glyph);
                else output.append(existing.substr(pos, next - pos));
            }
            column = stop;
            pos = next;
        }
        if (mode == GridMode::fill) {
            if (column < left && column < limit) {
                output.append(static_cast<Offset>(left - column), L' ');
                column = left;
            }
            for (; column < limit; ++column) appendGlyph(sourceGlyph(column));
        } else {
            for (; cell != cells.end() && cell->column < to; ++cell) {
                const auto target = origin.column + static_cast<Coordinate>(cell->column);
                output.append(static_cast<Offset>(target - column), L' ');
                appendGlyph(cell->glyph);
                column = target + 1;
            }
        }
        if (!result.placed.empty() && result.placed.back().end != before) {
            if (!result.rows.end) result.rows.start = physical;
            result.rows.end = physical + 1;
        }
        if (physical + 1 < lines.size()) output += text[lines[physical].end];
        outputRows = physical + 1;
    }

    if (last < static_cast<Coordinate>(lines.size()))
        output.append(text.substr(lines[static_cast<Offset>(last)].start));
    if (!result.placed.empty()) result.snapshot.selection = result.placed.front();
    return result;
}

std::wstring removeRanges(std::wstring_view text, std::span<const Range> ranges) {
    std::wstring result;
    result.reserve(text.size());
    Offset next = 0;
    for (const auto span : ranges) {
        result.append(segment(text, {next, span.start}));
        next = span.end;
    }
    result.append(text.substr(next));
    return result;
}

Offset offsetAfterRemoval(Offset offset, std::span<const Range> ranges) {
    Offset removed = 0;
    for (const auto range : ranges) {
        if (range.start >= offset) break;
        removed += std::min(range.end, offset) - range.start;
    }
    return offset - removed;
}

IndentEdit indentLines(std::wstring_view text, std::span<const Range> lines,
                       std::span<const Range> ranges, bool increase) {
    struct Edit { Offset offset, removed; };
    std::vector<Edit> edits;
    Offset previous = lines.size();
    for (const auto span : ranges) {
        const auto first = lineIndex(lines, span.start);
        const auto last = lineIndex(lines, span.length() ? span.end - 1 : span.end);
        for (auto row = first; row <= last; ++row) {
            if (row == previous) continue;
            previous = row;
            const auto start = row == first ? span.start : lines[row].start;
            if (increase) edits.push_back({start, 0});
            else if (start > lines[row].start && text[start - 1] == L'\t') edits.push_back({start - 1, 1});
            else if (start < lines[row].end && text[start] == L'\t') edits.push_back({start, 1});
        }
    }
    IndentEdit result{{}, {ranges.begin(), ranges.end()}};
    result.text.reserve(increase ? text.size() + edits.size() : text.size() - edits.size());
    Offset cursor = 0;
    for (const auto edit : edits) {
        result.text.append(segment(text, {cursor, edit.offset}));
        if (increase) result.text += L'\t';
        cursor = edit.offset + edit.removed;
    }
    result.text.append(text.substr(cursor));
    const auto map = [&](Offset offset, bool after) {
        const auto count = static_cast<Offset>(std::lower_bound(edits.begin(), edits.end(), offset,
            [&](Edit edit, Offset value) {
                return edit.offset < value || (increase && after && edit.offset == value);
            }) - edits.begin());
        return increase ? offset + count : offset - count;
    };
    for (auto& range : result.ranges) {
        const bool caret = range.start == range.end;
        range = {map(range.start, caret), map(range.end, true)};
    }
    return result;
}

std::vector<WrappedLine> wrapLines(std::wstring_view text, std::span<const Range> lines, Offset columns) {
    std::vector<WrappedLine> result;
    columns = std::max<Offset>(1, columns);
    for (const auto line : lines) {
        if (!line.length()) result.push_back({line});
        for (auto start = line.start; start < line.end;) {
            Offset cursor = start, col = 0, lastSpace = start, fitHyphen = start;
            while (cursor < line.end) {
                const auto width = nextColumn(text[cursor], col);
                if (width > columns) {
                    if (text[cursor] == L' ') lastSpace = ++cursor;
                    break;
                }
                col = width;
                const bool space = text[cursor] == L' ' || text[cursor] == L'\u200b';
                cursor = nextGlyph(text, cursor);
                if (space) lastSpace = cursor;
                if (width < columns) fitHyphen = cursor;
            }
            if (cursor == line.end) {
                result.push_back({{start, cursor}});
                break;
            }
            const bool hyphen = lastSpace == start;
            const auto end = !hyphen ? lastSpace : fitHyphen > start ? fitHyphen : nextGlyph(text, start);
            result.push_back({{start, end}, hyphen});
            start = end;
        }
    }
    return result;
}
bool VisualGrid::continued(Offset row) const {
    return row > 0 && row < source.size() && source[row - 1].source.end == source[row].source.start;
}

namespace {
void appendBlankedCells(std::wstring& output, std::wstring_view text, Range row, std::span<const Range>& selection,
                        std::vector<Range>* blanked = nullptr) {
    while (!selection.empty() && selection.front().end <= row.start) selection = selection.subspan(1);
    auto cursor = row.start;
    while (!selection.empty() && selection.front().start < row.end) {
        const auto range = selection.front();
        const auto start = std::max(cursor, range.start);
        output.append(segment(text, {cursor, start}));
        const auto stop = std::min(row.end, range.end);
        for (cursor = start; cursor < stop;) {
            const auto next = nextGlyph(text, cursor);
            const auto unit = text[cursor];
            if (!hardLineBreak(unit) && cuttableGlyph(unit)) {
                if (blanked) {
                    const auto destination = output.size();
                    if (!blanked->empty() && blanked->back().end == destination) ++blanked->back().end;
                    else blanked->push_back({destination, destination + 1});
                }
                output += L'\u00a0';
            } else output.append(segment(text, {cursor, next}));
            cursor = next;
        }
        if (range.end <= row.end) selection = selection.subspan(1);
        else break;
    }
    output.append(segment(text, {cursor, row.end}));
}
} // namespace

GridEdit blankGridCells(std::wstring_view text, std::span<const Range> cut) {
    GridEdit edit;
    edit.snapshot.text.reserve(text.size());
    appendBlankedCells(edit.snapshot.text, text, {0, text.size()}, cut, &edit.placed);
    if (!edit.placed.empty()) edit.snapshot.selection = edit.placed.front();
    return edit;
}

VisualGrid stageVisualGrid(std::wstring_view text, std::vector<WrappedLine> rows, std::span<const Range> cut) {
    VisualGrid layout{std::move(rows), {}, {}};
    layout.text.reserve(text.size());
    layout.rows.reserve(layout.source.size());
    for (const auto& visual : layout.source) {
        if (!layout.rows.empty()) {
            const auto prior = layout.source[layout.rows.size() - 1].source.end;
            layout.text += prior < visual.source.start && text[prior] == pageBreakCharacter ? pageBreakCharacter : L'\n';
        }
        const auto start = layout.text.size();
        appendBlankedCells(layout.text, text, visual.source, cut);
        layout.rows.push_back({start, layout.text.size()});
    }
    return layout;
}

LiftedGrid liftGrid(std::wstring_view text, std::span<const WrappedLine> rows, std::span<const Range> ranges) {
    LiftedGrid lift;
    if (ranges.empty()) return lift;
    const auto first = std::lower_bound(rows.begin(), rows.end(), ranges.front().start,
        [](const WrappedLine& row, Offset offset) { return row.source.end <= offset; });
    Offset left = std::numeric_limits<Offset>::max();
    Offset right = 0, top = 0;
    auto selection = ranges.begin();
    for (auto row = first; row != rows.end() && selection != ranges.end(); ++row) {
        while (selection != ranges.end() && selection->end <= row->source.start) ++selection;
        if (selection == ranges.end()) break;
        if (selection->start >= row->source.end) continue;
        Offset column = 0;
        for (auto pos = row->source.start; pos < row->source.end && selection != ranges.end();) {
            const auto next = nextGlyph(text, pos);
            while (selection != ranges.end() && selection->end <= pos) ++selection;
            const auto unit = text[pos];
            if (selection != ranges.end() && selection->start < next && cuttableGlyph(unit)) {
                const auto line = static_cast<Offset>(row - rows.begin());
                if (lift.grid.rows.empty()) top = line;
                if (lift.grid.rows.size() <= line - top) lift.grid.rows.resize(line - top + 1);
                lift.grid.rows[line - top].push_back({column, std::wstring(segment(text, {pos, next}))});
                left = std::min(left, column);
                right = std::max(right, column + 1);
            }
            column = nextColumn(unit, column);
            pos = next;
        }
    }
    if (lift.grid.rows.empty()) return lift;
    lift.origin = {static_cast<std::ptrdiff_t>(top), static_cast<std::ptrdiff_t>(left)};
    lift.grid.width = right - left;
    for (auto& row : lift.grid.rows)
        for (auto& cell : row) cell.column -= left;
    return lift;
}

GridPreview previewGrid(const VisualGrid& layout, GridEdit& edit, Offset previewRows, const GridWrap& reflow) {
    auto& text = edit.snapshot.text;
    GridPreview preview;
    preview.rows = logicalRows(text);
    preview.keptRows = preview.rows.size();
    preview.bakeAfter.resize(layout.rows.size());
    preview.hyphens.resize(layout.source.size());
    for (Offset i = 0; i < layout.source.size(); ++i) {
        if (!layout.source[i].hyphen) continue;
        const auto original = segment(layout.text, layout.rows[i]);
        const auto current = segment(text, preview.rows[i]);
        preview.hyphens[i] = gridColumns(current) <= gridColumns(original);
    }
    auto placement = edit.placed.begin();
    for (Offset head = 0; head < layout.rows.size();) {
        auto after = head + 1;
        while (layout.continued(after)) ++after;
        const auto target = preview.rows[head];
        while (placement != edit.placed.end() && placement->end <= target.start) ++placement;
        const bool changedHead = placement != edit.placed.end() && placement->start < target.end;
        auto continuation = placement;
        while (continuation != edit.placed.end() && continuation->end <= target.end) ++continuation;
        bool bake = after > head + 1 && continuation != edit.placed.end() &&
            continuation->start < preview.rows[after - 1].end;

        // A first-row edit can also move the following rows, for example by
        // overwriting the space where the paragraph originally wrapped.
        if (!bake && changedHead && after > head + 1 && reflow) {
            std::wstring joined;
            for (auto row = head; row < after; ++row) joined.append(segment(text, preview.rows[row]));
            const auto actual = reflow(joined);
            bake = actual.size() != after - head;
            for (Offset row = 0; !bake && row < actual.size(); ++row)
                bake = actual[row].source.length() != preview.rows[head + row].length() ||
                    actual[row].hyphen != preview.hyphens[head + row];
        }
        if (bake) {
            std::fill(preview.bakeAfter.begin() + head, preview.bakeAfter.begin() + after - 1, true);
            preview.touchesWrap = true;
        }
        head = after;
    }
    preview.rows.reserve(std::max(previewRows, preview.rows.size()));
    while (preview.rows.size() < previewRows) {
        text += L'\n';
        preview.rows.push_back({text.size(), text.size()});
    }
    preview.hyphens.resize(preview.rows.size());
    return preview;
}

GridEdit commitVisualGrid(const VisualGrid& layout, const GridPreview& preview, const GridEdit& edit, bool bake) {
    GridEdit result;
    auto& text = result.snapshot.text;
    text.reserve(edit.snapshot.text.size());
    auto placed = edit.placed.begin();
    for (Offset row = 0; row < preview.keptRows; ++row) {
        const auto line = preview.rows[row];
        for (; placed != edit.placed.end() && placed->start < line.end; ++placed) {
            result.placed.push_back({text.size() + placed->start - line.start, text.size() + placed->end - line.start});
        }
        text.append(segment(edit.snapshot.text, line));
        if (bake && row < preview.bakeAfter.size() && preview.bakeAfter[row] && preview.hyphens[row]) text += L'-';
        if (row + 1 < preview.keptRows &&
            (!layout.continued(row + 1) || (bake && preview.bakeAfter[row]))) text += edit.snapshot.text[line.end];
    }
    if (!result.placed.empty()) result.snapshot.selection = result.placed.front();
    return result;
}
} // namespace slate
