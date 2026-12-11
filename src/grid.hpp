#pragma once

#include "document.hpp"

namespace slate {

struct GridPoint {
    Offset line{}, column{};
};

struct GridBox {
    GridPoint first, last; // Last line is inclusive and last column is exclusive.
};

struct GridCell {
    Offset column{};
    std::wstring glyph;
};

struct TextGrid {
    Offset width{};
    std::vector<std::vector<GridCell>> rows;
    bool empty() const;
};

struct GridCopy {
    std::wstring text;
    TextGrid grid;
};

constexpr Offset nextColumn(wchar_t unit, Offset column) {
    return unit == L'\t' ? column + 4 - column % 4 : column + 1;
}

std::wstring inlinePaste(std::wstring_view text);
Offset gridColumns(std::wstring_view line);
GridPoint gridPoint(std::wstring_view text, std::span<const Range> lines, Offset offset);
Offset columnOffset(std::wstring_view line, Offset column);
GridBox gridBox(GridPoint anchor, GridPoint current);
std::vector<Range> boxRanges(std::wstring_view text, std::span<const Range> lines, GridBox box);
std::vector<Range> mergeRanges(std::vector<Range> ranges);
GridCopy copyGrid(std::wstring_view text, std::span<const Range> lines, std::span<const Range> ranges,
                  std::optional<GridBox> box = {});
GridCopy copyMixedGrid(std::wstring_view text, std::span<const Range> lines, std::span<const Range> ranges,
                       std::span<const GridBox> rectangles);
GridCopy copyGridWithBreaks(std::wstring_view text, std::span<const Range> lines, std::span<const Range> ranges,
                           std::vector<Offset> breaks);
TextGrid textGrid(std::wstring_view text);
enum class GridMode { fill, overlap, obscure };

struct GridOrigin {
    std::ptrdiff_t line{}, column{};
    friend bool operator==(const GridOrigin&, const GridOrigin&) = default;
};

struct GridEdit {
    Snapshot snapshot;
    std::vector<Range> placed;
    // The logical lines touched by the composite. The end is exclusive.
    Range rows;
};

GridEdit placeGrid(std::wstring_view text, std::span<const Range> lines, const TextGrid& grid,
                   GridOrigin origin, GridMode mode, std::optional<Offset> right = {});
std::wstring removeRanges(std::wstring_view text, std::span<const Range> ranges);
Offset offsetAfterRemoval(Offset offset, std::span<const Range> ranges);

struct IndentEdit {
    std::wstring text;
    std::vector<Range> ranges;
};

IndentEdit indentLines(std::wstring_view text, std::span<const Range> lines,
                       std::span<const Range> ranges, bool increase);

struct WrappedLine {
    Range source;
    bool hyphen{};
};

std::vector<WrappedLine> wrapLines(std::wstring_view text, std::span<const Range> lines, Offset columns);

} // namespace slate
