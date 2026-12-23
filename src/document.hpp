#pragma once

#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace slate {

using Offset = std::size_t;

struct Range {
    Offset start{};
    Offset end{};

    [[nodiscard]] Offset length() const { return end - start; }
    friend bool operator==(const Range&, const Range&) = default;
};

struct Boundary {
    Range span;
    std::size_t strength{};
    [[nodiscard]] std::size_t level() const { return strength ? strength : span.length() - 1; }
};

struct SectionKey {
    Offset start{};
    std::size_t level{1};
    friend bool operator==(const SectionKey&, const SectionKey&) = default;
};

enum class StructureFactor { blanks, indentation, uppercase, shortLine, firstParagraph, openingNumber, count };
inline constexpr auto structureFactorCount = static_cast<std::size_t>(StructureFactor::count);

struct StructureAnalysis {
    std::array<bool, structureFactorCount> enabled{true, true, true, true, true, true};
    std::array<unsigned, structureFactorCount> multipliers{1, 1, 1, 1, 1, 1};
    unsigned uppercasePercent{66};
    unsigned shortWords{8};
    unsigned firstBonus{3};
    unsigned orderSize{1};
    unsigned cap{5};
    bool capEnabled{};
    friend bool operator==(const StructureAnalysis&, const StructureAnalysis&) = default;
};

struct ParagraphScore {
    Offset weight{}, rawOrder{}, order{}, indentation{};
};

struct ParagraphFragment {
    Range source;
    bool startsInside{}, endsInside{};
    std::size_t rectangle{};
};

struct Structure {
    Range content;
    std::vector<Range> paragraphs;
    std::vector<Boundary> boundaries;
    std::vector<ParagraphScore> scores;
    [[nodiscard]] Offset paragraphIndent(Offset start) const;
    [[nodiscard]] const std::vector<Offset>& levels() const { return collectionLevels_; }

    // Level 1 contains paragraphs. Stronger breaks end every lower level.
    [[nodiscard]] std::vector<Range> groups(std::size_t level) const;
    [[nodiscard]] std::size_t levelCount() const;
    [[nodiscard]] std::size_t handleLevel(std::size_t paragraph) const;
    [[nodiscard]] std::optional<SectionKey> sectionHandle(std::size_t paragraph) const;
    [[nodiscard]] std::size_t sectionOrder(SectionKey key) const;
    [[nodiscard]] Range handleSection(std::size_t paragraph) const;
    [[nodiscard]] std::optional<Range> sectionAt(SectionKey key) const;
    [[nodiscard]] std::vector<std::size_t> sectionLevels(std::size_t paragraph) const;
    [[nodiscard]] std::vector<Range> dragGroups(SectionKey key, bool paragraphDrops) const;

private:
    friend class Document;
    std::vector<std::size_t> collectionLevels_;
    std::vector<std::size_t> indentTree_;
    std::vector<std::size_t> boundaryOrders_;
    void updateBoundaryOrders();
    [[nodiscard]] std::size_t boundaryOrder(std::size_t boundary) const;
    [[nodiscard]] std::size_t sharedIndent(Range section) const;
};

struct Snapshot {
    std::wstring text;
    Range selection;
};
[[nodiscard]] std::optional<Snapshot> moveText(std::wstring_view text, Range selection, Offset target, bool copy);

struct MovePreview {
    Snapshot snapshot;
    struct Relocation {
        Range source;
        Offset destination;
    };
    std::vector<Relocation> relocations;
    std::size_t level{};
    bool keepStrongerBoundaries{};
    bool repaginate{};
    std::vector<Range> slots;
    std::vector<Range> selectionRanges;
    [[nodiscard]] Offset map(Offset source) const;
    [[nodiscard]] Offset mapSlot(Offset source) const;
};

struct HistoryView {
    Range selection;
    bool backward{};
    std::vector<Range> ranges;
    std::vector<SectionKey> folds;
    std::vector<std::vector<Range>> rectangles;
    std::vector<ParagraphFragment> fragments;
    std::optional<SectionKey> handle, section;
    std::vector<Range> sequence;
    std::optional<std::size_t> moveLevel;
    bool higher{};
};

class Document {
public:
    Document();
    [[nodiscard]] const std::wstring& text() const { return current_.text; }
    [[nodiscard]] const Structure& structure() const { return structure_; }
    [[nodiscard]] Range selection() const { return current_.selection; }
    [[nodiscard]] std::size_t revision() const { return revision_; }
    [[nodiscard]] bool dirty() const { return dirty_; }
    struct TextPosition { std::size_t line; Offset column; };
    [[nodiscard]] TextPosition lineAt(Offset offset) const;
    struct SelectionStats { std::size_t characters, words, lines, paragraphs; };
    [[nodiscard]] SelectionStats selectionStats() const;
    [[nodiscard]] const std::vector<Range>& lines() const { return lines_; }
    [[nodiscard]] bool canUndo() const { return !undo_.empty(); }
    [[nodiscard]] bool canRedo() const { return !redo_.empty(); }

    void reset(std::wstring text = {});
    void select(Range range);
    [[nodiscard]] const std::wstring& savedText() const { return saved_; }
    void markSaved();
    void setStructureAnalysis(const StructureAnalysis& rules);
    [[nodiscard]] std::size_t editedParagraphs() const;
    [[nodiscard]] SelectionStats stats(Range range) const;
    [[nodiscard]] std::vector<ParagraphFragment> fragments(std::span<const Range> ranges,
        std::span<const Range> rectangular = {}) const;
    [[nodiscard]] std::wstring fragmentText(std::span<const ParagraphFragment> pieces, bool combine, bool smart) const;
    [[nodiscard]] std::optional<Offset> paragraphStepTarget(std::size_t first, std::size_t last, int direction) const;
    [[nodiscard]] std::optional<MovePreview> previewSplice(std::span<const ParagraphFragment> pieces,
        Offset target, bool carrySeparator, bool combine, bool smart, bool joinPrevious = false,
        bool joinNext = false) const;
    void replace(Range span, std::wstring_view inserted, Range selection, bool mergeUndo = false);
    void apply(Snapshot next, bool mergeUndo = false);
    void applyMove(Snapshot next, const MovePreview& move, std::span<const ParagraphFragment> pieces);
    void rememberView(HistoryView before);
    void recordView(HistoryView before);
    bool undo(HistoryView* view = nullptr);
    bool redo(HistoryView* view = nullptr);

    [[nodiscard]] std::optional<MovePreview> previewMove(std::size_t level, std::size_t from, std::size_t insertion) const;
    [[nodiscard]] std::optional<MovePreview> previewStep(std::size_t level, std::span<const Range> selected, int direction) const;
    [[nodiscard]] std::optional<MovePreview> previewSectionMove(SectionKey key, std::span<const Range> groups,
                                                               std::size_t insertion) const;

private:
    Snapshot current_;
    std::wstring saved_;
    std::vector<Range> savedParagraphs_;
    std::optional<StructureAnalysis> analysis_;
    Structure structure_;
    std::vector<Range> lines_;
    std::size_t revision_{};
    bool dirty_{};
    struct Patch { Offset start, length; std::wstring text; };
    struct HistoryStep {
        std::vector<Patch> patches;
        HistoryView view;
        std::vector<Offset> moved;
        std::size_t savedGeneration{};
    };
    std::vector<Offset> movedParagraphs_;
    std::size_t savedGeneration_{};
    std::optional<HistoryView> beforeEdit_;
    std::vector<HistoryStep> undo_;
    std::vector<HistoryStep> redo_;
    bool restore(std::vector<HistoryStep>& from, std::vector<HistoryStep>& to, HistoryView* view);
    std::optional<MovePreview> previewMove(std::span<const Range> groups, std::size_t from, std::size_t insertion) const;
    MovePreview reorderGroups(std::span<const Range> groups, std::span<const std::size_t> order) const;
    void updateStructure();
};

[[nodiscard]] std::size_t groupAt(const std::vector<Range>& groups, Offset offset);
[[nodiscard]] bool trivialCharacter(wchar_t unit);
[[nodiscard]] std::wstring normalize(std::wstring_view text);
[[nodiscard]] std::wstring_view segment(std::wstring_view text, Range span);

struct Change {
    Range replaced;
    std::wstring_view inserted;
};
[[nodiscard]] Change difference(std::wstring_view before, std::wstring_view after, Range oldSelection, Offset caret);

inline constexpr int paperWidth = 816;
inline constexpr int paperHeight = 1056;
inline constexpr int paperMargin = 96;
inline constexpr int paperLine = 24;
inline constexpr int fontSize = 16;
inline constexpr int linesPerPage = (paperHeight - 2 * paperMargin) / paperLine;

struct Row {
    Range source;
    Offset visualStart{};
};
[[nodiscard]] std::vector<Range> logicalRows(std::wstring_view text);
inline constexpr std::wstring_view foldMarker = L"( . . . )";

struct Projection {
    struct Fold {
        Range source;
        Range display;
        Offset section;
        Range marker, info, secondRow, lastRow;
        Offset sectionEnd{}, anchorRow{}, visibleThrough{};
    };
    std::wstring text;
    std::vector<Fold> folds;
    [[nodiscard]] Offset toSource(Offset display) const;
    [[nodiscard]] Offset toDisplay(Offset source) const;
};

[[nodiscard]] Projection projectFolds(std::wstring_view text, std::vector<Range> sections,
                                      const std::vector<Range>& rows,
                                      const std::function<Offset(Range)>& fitInline = {});
[[nodiscard]] Projection projectCompactFolds(std::wstring_view text, std::vector<Range> sections,
                                             const std::vector<Range>& rows, bool additionalInfo);
[[nodiscard]] std::vector<Range> compactRows(std::span<const Range> rows, const Projection& projection);
struct Page {
    std::vector<Row> rows;
    std::wstring display;
    std::size_t number{};
    int hiddenRows{};
    [[nodiscard]] Range source() const;
    [[nodiscard]] std::size_t rowAt(Offset source, std::optional<std::size_t> preferred = std::nullopt) const;
    [[nodiscard]] Offset toSource(Offset visual) const;
    [[nodiscard]] Offset toVisual(Offset source) const;
};

[[nodiscard]] std::vector<Page> projectPages(const std::vector<Page>& printed, const Projection& projection);
[[nodiscard]] std::size_t pageIndexAt(std::span<const Page> pages, Offset offset);
[[nodiscard]] std::size_t pagesTouched(std::span<const Page> pages, Range selection);

using Measure = std::function<int(std::wstring_view)>;
[[nodiscard]] std::vector<Page> paginate(std::wstring_view text, const Measure& measure, int asciiAdvance = 0);
[[nodiscard]] std::vector<Page> movePages(const std::vector<Page>& printed, const MovePreview& move);
void replacePrintedLines(std::vector<Page>& printed, const std::vector<Page>& replacement,
                         std::wstring_view text, Range oldLines, Offset replacementEnd);
[[nodiscard]] Offset previousGlyph(std::wstring_view text, Offset offset);
[[nodiscard]] Offset nextGlyph(std::wstring_view text, Offset offset);

} // namespace slate
