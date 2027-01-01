#include "grid.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

using namespace slate;

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void structure() {
    Document document;
    StructureAnalysis rules;
    rules.enabled = {true, false, false, false, false, false};
    document.setStructureAnalysis(rules);
    document.reset(L"\nOne\nline\n\nTwo\n\n\nThree\n\n\n\nFour\n\n");
    const auto& tree = document.structure();
    require(tree.paragraphs.size() == 4 && tree.groups(2).size() == 3 && tree.groups(3).size() == 2,
        "Groups use the weighted order at each paragraph");
    require(segment(document.text(), tree.groups(2).front()) == L"One\nline\n\nTwo",
        "Single newlines stay inside paragraphs");
    const auto four = tree.paragraphs.back();
    const auto handle = tree.sectionHandle(3);
    require(handle && tree.sectionAt(*handle) == four && tree.sectionOrder(*handle) == 2,
        "A higher handle uses the same weighted model as grouping");
}

void breakRuns() {
    Document document;
    StructureAnalysis rules;
    rules.enabled = {true, false, false, false, false, false};
    document.setStructureAnalysis(rules);
    rules.blankCapEnabled.fill(false);
    document.setStructureAnalysis(rules);
    document.reset(L"One" + std::wstring(50'000, L'\n') + L"Two");
    require(document.structure().levelCount() == 49'999, "Long separator runs retain their exact levels");
    const auto& blocks = document.structure().paragraphs;
    const auto move = document.previewSplice(document.fragments(std::array{blocks.back()}), blocks.front().end, false, true, true);
    require(move && move->snapshot.text == L"One\n\nTwo" + std::wstring(50'000, L'\n'),
        "The real splice keeps an arbitrary-length separator when a paragraph steps across it");
    document.reset(L"\n\n\n");
    require(document.structure().paragraphs.empty(), "A blank document has no movable paragraphs");
}

void pagination() {
    const auto measure = [](std::wstring_view) { return 10; };
    const auto pages = paginate(std::wstring(linesPerPage, L'\n') + L"next", measure);
    require(pages.size() == 2 && pages[0].rows.size() == linesPerPage, "Letter pages have a fixed number of rows");
    require(pages[0].source().end + 1 == pages[1].source().start, "Physical newline remains a source position at page edge");
    require(pages[1].display == L"next", "Second page maps to the remaining text");

    const auto wrapped = paginate(std::wstring(124, L'a'), measure);
    const auto& page = wrapped.front();
    require(page.rows.size() == 2, "A long word should wrap without modifying the source");
    const auto soft = page.rows.front().source.end;
    require(page.toSource(soft) == page.toSource(soft + 1), "A soft wrap represents one source position");
    require(page.toVisual(soft) == soft + 1, "The source cursor maps to the continuation row");
    require(page.rowAt(soft, 0) == 0 && page.rowAt(soft) == 1,
        "A caret on a soft wrap can stay at the end of the clicked row");

    const auto wideSurrogate = std::wstring{static_cast<wchar_t>(0xd83d), static_cast<wchar_t>(0xdc4b)};
    const auto wrappedUnicode = paginate(std::wstring(62, L'a') + wideSurrogate, measure);
    require(segment(wrappedUnicode[0].display, {63, 65}) == wideSurrogate, "A soft wrap keeps surrogate pairs intact");
}

void edits() {
    require(normalize(L"One\r\nTwo\rThree\n") == L"One\nTwo\nThree\n", "All supported newline forms normalize");
    const auto removed = difference(L"aaa", L"aa", {2, 2}, 1);
    require(removed.replaced == Range{1, 2} && removed.inserted.empty(), "Backspace respects the caret next to repeated characters");
    const auto inserted = difference(L"alpha", L"alp-ha", {3, 3}, 4);
    require(inserted.replaced == Range{3, 3} && inserted.inserted == L"-", "An insertion keeps surrounding text intact");

    Document document;
    document.apply({L"a", {1, 1}});
    document.apply({L"ab", {2, 2}}, true);
    require(document.undo() && document.text().empty(), "Consecutive typing is one undo step");
    require(document.redo() && document.text() == L"ab", "Redo restores the grouped typing");
}

void folds() {
    const std::wstring source = L"One\nTwo\nThree\nFour\nFive\n\nLater\nMore\nThird\nFourth\nFifth";
    const auto rows = logicalRows(source);
    const auto start = source.find(L"Later");
    const auto view = projectCompactFolds(source, {{0, start - 2}, {start, source.size()}}, rows, false);
    require(view.folds.size() == 2, "Both folds are represented");
    const auto later = start + 2;
    require(view.toSource(view.toDisplay(later)) == later, "Visible caret offsets round trip across folds");
    const auto nested = projectCompactFolds(source, {{0, source.size()}, {start, source.size()}}, rows, false);
    require(nested.folds.size() == 1, "A parent fold hides nested markers");
}

void foldedPrintLayout() {
    std::wstring source = L"Opening";
    for (int line = 1; line < 90; ++line) source += L"\nFolded row";
    const auto sectionEnd = source.size();
    source += L"\n\nLater section";
    for (int line = 1; line < 50; ++line) source += L"\nLater row";
    const auto measure = [](std::wstring_view) { return 10; };
    const auto print = paginate(source, measure);
    std::vector<Range> rows;
    for (const auto& page : print) for (const auto row : page.rows) rows.push_back(row.source);
    const auto projection = projectCompactFolds(source, {{0, sectionEnd}}, rows, false);
    const auto display = projectPages(print, projection);
    require(display.size() == print.size() - 1, "The completely folded second page is omitted");
    require(display.front().display.starts_with(L"Opening\n( . . . )") && display.front().hiddenRows == linesPerPage - 3,
        "A partially folded page keeps its opening row and shrinks");
    require(display[1].number == 3 && display[1].display.find(L"Later section") != std::wstring::npos,
        "Visible text stays on its original printed page");
    require(display.back().display == print.back().display && display.back().number == print.back().number,
        "An unaffected final page retains its composition and number");
    const auto restored = projectPages(print, projectCompactFolds(source, {}, rows, false));
    require(restored.size() == print.size() && restored[1].display == print[1].display,
        "Expansion can recover the exact paper composition");
}

void reusePrintedRows() {
    Document document;
    std::wstring source = L"\n\n";
    for (int line = 0; line < 105; ++line) {
        source += std::to_wstring(line) + L" A line that should wrap over two printed rows, with word breaks and punctuation.";
        if (line % 3 == 0) source += L"\tΩ\n";
        else if (line % 3 == 1) source += L"\n\n";
        else source += L"\n\n\n";
    }
    document.reset(std::move(source));
    const auto measure = [](std::wstring_view glyph) { return glyph == L"Ω" ? 11 : 10; };
    const auto printed = paginate(document.text(), measure);
    const auto fast = paginate(document.text(), measure, 10);
    const auto samePages = [](const auto& a, const auto& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t p = 0; p < a.size(); ++p) {
            if (a[p].display != b[p].display || a[p].source() != b[p].source() || a[p].rows.size() != b[p].rows.size()) return false;
            for (std::size_t r = 0; r < a[p].rows.size(); ++r) {
                if (a[p].rows[r].source != b[p].rows[r].source || a[p].rows[r].visualStart != b[p].rows[r].visualStart) return false;
            }
        }
        return true;
    };
    require(samePages(printed, fast), "Fixed-pitch and measured wrapping must agree");
    auto cache = printed;
    const auto patch = [&](Range span, std::wstring_view inserted) {
        const auto first = document.lines()[document.lineAt(span.start).line].start;
        const auto last = document.lines()[document.lineAt(span.end).line].end;
        auto selection = Range{span.start + inserted.size(), span.start + inserted.size()};
        document.replace(span, inserted, selection);
        const auto end = last - span.length() + inserted.size();
        const auto changed = paginate(segment(document.text(), {first, end}), measure);
        replacePrintedLines(cache, changed, document.text(), {first, last}, end);
        require(samePages(cache, paginate(document.text(), measure)), "Incremental pagination must match a fresh layout");
    };
    const auto boundary = document.lines()[linesPerPage].start;
    patch({boundary, boundary}, L"X");
    patch({boundary, boundary}, L"An inserted line\n");
    patch({boundary - 2, boundary + 20}, L"Tabs\tand a break\n");
    patch({0, 3}, L"");
    const auto end = document.text().size();
    patch({end - 20, end}, L"Last soft-wrap with enough text to reach the next display line as well.\n");
    patch({0, document.text().size()}, L"");
}

void sectionHandlesAndCounts() {
    Document document;
    document.reset(L"One first\ncontinued\n\nTwo\n\n\nThree\n\n\n\nFour\n\nFive");
    const auto& tree = document.structure();
    require(tree.sectionAt({0, 1}) == tree.paragraphs.front(), "The paragraph handle selects one paragraph");
    require(!tree.sectionAt({tree.paragraphs[0].start + 1, 1}), "A handle must start with its paragraph");
    document.select({0, tree.paragraphs[1].start});
    const auto counts = document.selectionStats();
    require(counts.characters == tree.paragraphs[1].start && counts.words == 3 && counts.lines == 3 && counts.paragraphs == 1,
        "Selection counts include touched logical lines and intersecting paragraphs");
    document.select(tree.boundaries.front().span);
    const auto blanks = document.selectionStats();
    require(blanks.words == 0 && blanks.paragraphs == 0, "Separators contain no words or paragraphs");
    const std::wstring pair{static_cast<wchar_t>(0xd83d), static_cast<wchar_t>(0xde42)};
    document.reset(pair + L"\u00a0word");
    document.select({0, document.text().size()});
    require(document.selectionStats().characters == 6 && document.selectionStats().words == 2,
        "Surrogate pairs count once and Unicode spaces separate words");
}

void pageCounts() {
    const auto measure = [](std::wstring_view) { return 10; };
    const auto printed = paginate(std::wstring(linesPerPage, L'\n') + L"Next page", measure);
    const auto boundary = printed.back().source().start;
    require(pagesTouched(printed, {0, boundary}) == 1 && pagesTouched(printed, {0, boundary + 1}) == 2 &&
        pagesTouched(printed, {boundary, boundary + 1}) == 1 && pagesTouched(printed, {boundary, boundary}) == 0,
        "Page counts use the selected text and exclude the endpoint on a following page");
}
void indentationAndSeparators() {
    Document document;
    StructureAnalysis rules;
    rules.enabled = {true, true, false, false, false, false};
    rules.multipliers[1] = 10;
    document.setStructureAnalysis(rules);
    document.reset(L"\t\n\t\tFirst\n\tLine\n\u00a0\n\tContinued\n\n\n\u200b\n\nSecond");
    const auto& tree = document.structure();
    require(tree.paragraphs.size() == 2 && tree.paragraphIndent(tree.paragraphs.front().start) == 1,
        "A spacer line inside a paragraph leaves shared indentation intact");
    require(tree.boundaries.front().strength == 2 && tree.scores.back().order == 1,
        "Spacer lines split true blank runs and only the longest run counts");
    document.reset(L"Alpha\n \nBeta\n\u200b\nGamma");
    require(document.structure().paragraphs.size() == 1, "Regular and zero-width spaces both taint a blank line");

    const std::wstring sample = L"ab\ncd\nef";
    const auto lines = logicalRows(sample);
    const std::vector<Range> chosen{{1, 7}, {7, 7}};
    const auto indented = indentLines(sample, lines, chosen, true);
    require(indented.text == L"a\tb\n\tcd\n\tef" && indented.ranges.front() == Range{1, 10},
        "Indent inserts at the selected column and includes both endpoint rows");
    require(indentLines(indented.text, logicalRows(indented.text), indented.ranges, false).text == sample,
        "Outdent removes a tab just before or at the first selection column");
    require(indentLines(sample, lines, std::vector<Range>{{0, 3}}, true).text == L"\tab\ncd\nef",
        "An exclusive endpoint at the next line start leaves that line alone");
}

GridEdit compose(std::wstring_view text, const TextGrid& grid, GridOrigin origin,
                 GridMode mode = GridMode::overlap, std::optional<Offset> right = {}) {
    return placeGrid(text, logicalRows(text), grid, origin, mode, right);
}

void selectionGridAndWrapping() {
    const std::wstring text = L"abcde\nq\nXYZ!!";
    const auto lines = logicalRows(text);
    const auto box = gridBox({0, 1}, {2, 4});
    const auto rect = copyGrid(text, lines, boxRanges(text, lines, box), box);
    require(rect.text == L"bcd\n\nYZ!" && rect.grid.width == 3 && rect.grid.rows[1].empty(),
        "Rectangle preserves blank rows in text and transparent cells in its grid");
    const auto disjoint = copyGrid(text, lines, std::vector<Range>{{1, 2}, {9, 10}, {12, 13}});
    require(disjoint.text == L"bY!" && disjoint.grid.width == 4 && disjoint.grid.rows[1].empty(),
        "Disjoint selections concatenate text and keep their positions in the smallest grid");
    const auto pasted = compose(L"012345\nabcdef\nuvwxyz", rect.grid, {0, 2});
    require(pasted.snapshot.text == L"01bcd5\nabcdef\nuvYZ!z", "Grid overlays replace only their occupied cells");
    require(compose(L"one", textGrid(L"M\nN"), {0, 5}).snapshot.text == L"one  M\n     N",
        "Grid placement pads short rows and extends the document");
    require(compose(L"\tZ", textGrid(L"x"), {0, 2}).snapshot.text == L"  x Z",
        "Replacing part of a tab preserves its untouched visual columns");

    const auto soft = wrapLines(L"abc defgh", logicalRows(L"abc defgh"), 3);
    require(soft.size() == 3 && soft[0].source == Range{0, 4} && !soft[0].hyphen &&
        soft[1].source == Range{4, 6} && soft[1].hyphen, "Wrapping uses a space before breaking a word");
    constexpr std::wstring_view wrappedText = L"abc defgh";
    const std::vector<Range> visual{soft[0].source, soft[1].source, soft[2].source};
    const auto acrossWrap = copyGrid(wrappedText, visual, boxRanges(wrappedText, visual, box), box);
    require(acrossWrap.text == L"bc \ne\ngh" && acrossWrap.grid.rows.size() == 3,
        "An Alt rectangle keeps its columns on soft-wrapped continuation rows");
    const auto mixed = copyGridWithBreaks(wrappedText, logicalRows(wrappedText),
        std::vector<Range>{{1, 2}, {4, 5}, {7, 8}}, {visual[0].end, visual[1].end});
    require(mixed.text == L"b\nd\ng", "Additive selection copies visual row breaks");
    const auto hard = wrapLines(L"ab\u00a0cd", logicalRows(L"ab\u00a0cd"), 3);
    require(hard.front().hyphen && hard.front().source == Range{0, 2}, "Nonbreaking space is not a wrap opportunity");
}
void visualGridPlacement() {
    constexpr std::wstring_view text = L"abcd efgh ijkl\nother\n123456789";
    const auto layout = stageVisualGrid(text, wrapLines(text, logicalRows(text), 6));
    require(!layout.continued(0) && layout.continued(1) && layout.continued(2) &&
        !layout.continued(3), "Only continuation rows have dynamic targets");

    auto previewing = placeGrid(layout.text, layout.rows, textGrid(L"XY"), {1, 1}, GridMode::overlap, 6);
    const auto preview = previewGrid(layout, previewing, 8);
    require(preview.touchesWrap && segment(previewing.snapshot.text, preview.rows[1]) == L"eXYh " &&
        preview.rows.size() == 8 && preview.keptRows == layout.rows.size(),
        "Visual paste edits a wrapped continuation and extends preview-only rows");
    auto applied = commitVisualGrid(layout, preview, previewing, false);
    require(applied.snapshot.text == L"abcd eXYh ijkl\nother\n123456789" &&
        applied.snapshot.selection == Range{6, 8}, "Declining bake preserves the physical line breaks and selection");
    applied = commitVisualGrid(layout, preview, previewing, true);
    require(applied.snapshot.text == L"abcd \neXYh \nijkl\nother\n123456789" &&
        applied.snapshot.selection == Range{7, 9}, "Baking preserves only the affected logical line's visual breaks");

    auto head = placeGrid(layout.text, layout.rows, textGrid(L"X"), {}, GridMode::overlap, 6);
    require(!previewGrid(layout, head, 0).touchesWrap, "The first segment of a wrapped line is a regular target");
    auto end = placeGrid(layout.text, layout.rows, textGrid(L"X"), {5, 1}, GridMode::overlap, 6);
    const auto endPreview = previewGrid(layout, end, 0);
    require(commitVisualGrid(layout, endPreview, end, true).snapshot.text ==
        L"abcd efgh ijkl\nother\n12345-\n6X89", "Baking materializes a displayed hyphen on an affected line");

    constexpr Range chosen[]{{1, 2}, {6, 8}, {9, 10}};
    const auto lifted = liftGrid(text, layout.source, chosen);
    auto cut = stageVisualGrid(text, layout.source, chosen);
    require(lifted.origin == GridOrigin{0, 1} && lifted.grid.width == 2 &&
        lifted.grid.rows[0].size() == 1 && lifted.grid.rows[1].size() == 2 && cut.text.starts_with(L"a\u00a0cd \ne\u00a0\u00a0h "),
        "Alt-cut lifts visual cells, replaces only ink with nonbreaking spaces and preserves gaps");
    auto original = placeGrid(cut.text, cut.rows, lifted.grid, lifted.origin, GridMode::overlap, 6);
    const auto originalPreview = previewGrid(cut, original, 0);
    require(commitVisualGrid(cut, originalPreview, original, false).snapshot.text == text,
        "An unmoved Alt-cut restores its source cells exactly");
    auto moved = placeGrid(cut.text, cut.rows, lifted.grid, {6, 1}, GridMode::overlap, 6);
    const auto movedPreview = previewGrid(cut, moved, 9);
    require(commitVisualGrid(cut, movedPreview, moved, false).snapshot.text ==
        L"a\u00a0cd e\u00a0\u00a0h ijkl\nother\n123456789\n b\n fg", "Alt-cut moves below EOF without committing preview-only rows");
}

void gridClipboardAndStableWraps() {
    constexpr std::wstring_view text = L"abcd efgh ijkl\nother";
    const auto wrap = [](std::wstring_view input) { return wrapLines(input, logicalRows(input), 6); };
    const auto wrapped = wrap(text);
    std::vector<Range> rows;
    for (const auto& visual : wrapped) rows.push_back(visual.source);
    constexpr Range chosen[]{{2, 5}, {5, 6}, {11, 12}};
    const auto copy = copyGrid(text, rows, chosen);
    require(copy.grid.width == 5 && copy.grid.rows.size() == 3 &&
        copy.grid.rows[0].size() == 3 && copy.grid.rows[0].back().column == 4 &&
        copy.grid.rows[1].front().column == 0 && copy.grid.rows[2].front().column == 1,
        "Grid clipboard keeps disjoint columns and counts cells at an exclusive soft-wrap seam");
    require(gridClipboardText(copy.grid) == L"  cd \ne\n j", "Exported grids retain their positions in plain text");

    const auto staged = stageVisualGrid(text, wrapped);
    auto edit = placeGrid(staged.text, staged.rows, textGrid(L"XY"), {0, 4}, GridMode::overlap, 6);
    const auto preview = previewGrid(staged, edit, 0, wrap);
    require(preview.touchesWrap, "Editing a wrap-producing space on the first row offers to preserve the layout");
    const auto baked = commitVisualGrid(staged, preview, edit, true);
    require(baked.snapshot.text == L"abcdXY\nefgh \nijkl\nother" &&
        baked.snapshot.selection == Range{4, 6}, "Baking preserves the preview's rows and selected payload");
    const auto dynamic = commitVisualGrid(staged, preview, edit, false);
    require(dynamic.snapshot.text == L"abcdXYefgh ijkl\nother",
        "Keeping soft wraps preserves the written text and permits normal reflow");

    constexpr Range deleteRanges[]{{0, 2}, {3, 5}, {6, 8}};
    const auto blanked = blankGridCells(L"ab c\n \td", deleteRanges);
    require(blanked.snapshot.text == L"\u00a0\u00a0 \u00a0\n \t\u00a0" &&
        blanked.placed == std::vector<Range>{{0, 2}, {3, 4}, {7, 8}},
        "Clearing grid cells leaves separators, indentation and gaps intact");
}

void pasteCompositing() {
    const TextGrid sparse{3, {{{0, L"A"}, {2, L"C"}}, {}, {{1, L"X"}}, {}}};
    const auto fill = compose(L"12345\nxy zq\nuvwxy", sparse, {0, 1}, GridMode::fill);
    require(fill.snapshot.text == L"1A\u00a0C5\nx\u00a0\u00a0\u00a0q\nu\u00a0X\u00a0y\n \u00a0\u00a0\u00a0" &&
        fill.placed.size() == 4 && fill.snapshot.selection == fill.placed.front() && fill.rows == Range{0, 4},
        "Fill writes nonbreaking spaces into sparse and empty source rows and selects the composite");
    const auto overlap = compose(L"12345\nxy zq\nuvwxy", sparse, {0, 1});
    require(overlap.snapshot.text == L"1A3C5\nxy zq\nuvXxy" && overlap.placed.size() == 3,
        "Overlap preserves gaps in the destination and leaves trailing transparent rows alone");
    const auto obscure = compose(L". .\nX \u00a0", textGrid(L"ABC\nDEF"), {0, 0}, GridMode::obscure);
    require(obscure.snapshot.text == L".B.\nXEF" && obscure.placed == std::vector<Range>{{1, 2}, {5, 7}},
        "Obscure targets regular spaces, nonbreaking spaces and empty cells");
    require(compose(L"\tZ", textGrid(L"x"), {0, 2}, GridMode::obscure).snapshot.text == L"  x Z",
        "Tabs occupy empty visual columns and keep every untouched column");

    const auto clipped = compose(L"xyz\nuvw", textGrid(L"ABC\nDEF\nGHI"), {-1, -1}, GridMode::fill, 1);
    require(clipped.snapshot.text == L"Eyz\nHvw" && clipped.placed == std::vector<Range>{{0, 1}, {4, 5}},
        "A pasted grid clips at the top, left, and wrap threshold without shifting its cells");
    const auto fullyClipped = compose(L"xyz\n", textGrid(L"ABC"), {6, 9}, GridMode::fill, 5);
    require(fullyClipped.snapshot.text == L"xyz\n" && fullyClipped.placed.empty(),
        "A completely clipped grid keeps existing text and trailing newlines");
    const auto appended = compose(L"keep", TextGrid{1, {{{0, L"A"}}, {}, {{0, L"Z"}}, {}}}, {2, 0});
    require(appended.snapshot.text == L"keep\n\nA\n\nZ" && appended.rows == Range{2, 5},
        "Positive placement extends the document only to the last written cell");


}

void inlineClipboard() {
    require(inlinePaste(L" \t Alpha  middle \t\r\n \r\n\t Beta \r Gamma \t") ==
        L"Alpha  middle Beta Gamma", "Inline paste cleans seams and edges");
    require(inlinePaste(L"\t\r\n  \n").empty(), "Whitespace-only clipboard inserts nothing");
    require(inlinePaste(L"inter-\r\n\tnational pre\u2010\nview", true) == L"international preview",
        "Smart flattening joins word continuations with ASCII and Unicode hyphens");
    require(inlinePaste(L"anti-\nwar") == L"anti- war", "Plain inline paste keeps hyphens");
    require(inlinePaste(L"end- \nnext end-\n\nnext 13-\n14 page-\fbreak", true) ==
        L"end- next end- next 13- 14 page- break",
        "Hyphen merging respects literal spacing, paragraph gaps, nonletters and page breaks");

    const std::wstring mixed = L"abcd\nxyzz\nend";
    const auto copied = copyMixedGrid(mixed, logicalRows(mixed), std::vector<Range>{{0, 1}, {2, 4}, {7, 9}, {10, 11}},
        std::vector<GridBox>{{{0, 2}, {1, 4}}});
    require(copied.text == L"acd\nzze" && copied.grid.rows[0][1].column == 2,
        "Adding a rectangle preserves its line break and the disjoint clipboard columns");
}

} // namespace

void configurableHierarchyAndSplices() {
    Document document;
    StructureAnalysis rules;
    rules.enabled[6] = false;
    rules.multipliers = {10, 10, 10, 10, 10, 10, 3};
    document.setStructureAnalysis(rules);
    document.reset(L"\n\n  TITLE\n    body\n \u00a0\t\n\nnext words\n\n\nLAST");
    const auto& structure = document.structure();
    require(structure.paragraphs.size() == 3, "Unicode whitespace-only lines delimit paragraphs");
    const auto first = structure.scores.front();
    require(first.weight == 70 && first.rawOrder == 7 && first.order == 7 && first.indentation == 2,
        "Scoring combines adjusted blanks, shared indentation, heading factors and the first bonus");
    require(structure.scores[1].order == 1 && structure.scores[2].order == 3,
        "Ordinary and heading paragraphs have independent scores");
    rules.capEnabled = true;
    rules.cap = 3;
    rules.orderSize = 2;
    rules.multipliers[2] = 40;
    document.setStructureAnalysis(rules);
    require(structure.scores.front().rawOrder == 5 && structure.scores.front().order == 3,
        "Raw order is divided before applying the optional functional cap");
    require(!document.dirty(), "Changing analysis never edits the document");

    document.reset(L"Alpha\n\n\nBeta\n\nGamma\n\nDelta");
    const auto& blocks = document.structure().paragraphs;
    const auto payload = document.fragments(std::vector{blocks[2]});
    const auto before = document.previewSplice(payload, blocks[0].end, false, true, true);
    const auto after = document.previewSplice(payload, blocks[1].start, false, true, true);
    require(before && before->snapshot.text == L"Alpha\n\nGamma\n\n\nBeta\n\nDelta",
        "Dropping before a strong separator leaves it with the following paragraph");
    require(after && after->snapshot.text == L"Alpha\n\n\nGamma\n\nBeta\n\nDelta",
        "Dropping after a strong separator assigns it to the moved paragraph");
    const auto section = document.previewSplice(document.fragments(std::vector{blocks[1]}), blocks[3].end, true, true, true);
    require(section && section->snapshot.text == L"Alpha\n\nGamma\n\nDelta\n\n\nBeta",
        "A section carries its own preceding separator");
    document.apply(before->snapshot);
    require(document.editedParagraphs() == 1, "Reordering intact paragraphs marks the moved paragraph");
    document.replace({0, 1}, L"a", {});
    require(document.editedParagraphs() == 2, "The count includes edits and moved paragraphs");

    document.reset(L"prefix one  tail\n\nother  two suffix\n\nrectangle");
    const auto one = document.text().find(L"one");
    const auto two = document.text().find(L"two");
    const auto rect = document.text().find(L"rectangle");
    const std::vector<ParagraphFragment> fragments{{{one, one + 5}, true, true},
        {{two - 2, two + 3}, true, true}, {{rect, rect + 4}, false, false, 1}};
    require(document.fragmentText(fragments, true, true) == L"one two\n\nrect",
        "Partial fragments can merge with cleaned whitespace while rectangle groups stay separate");
    require(document.fragmentText(fragments, false, true) == L"one  \n\n  two\n\nrect",
        "Disabling combination keeps fragments separated");
    Document hyphenated;
    hyphenated.reset(L"An inter-\n\tnational example");
    const auto pieces = hyphenated.fragments(std::array{Range{3, 9}, Range{11, 19}});
    require(hyphenated.fragmentText(pieces, true, true, true) == L"international",
        "Smart partial selection merging removes a hyphen across its original line break");
}

void compactFoldLayout() {
    const std::wstring source = L"one two three four five six seven eight nine ten";
    const auto wrapped = wrapLines(source, logicalRows(source), 10);
    std::vector<Range> rows;
    for (const auto& row : wrapped) rows.push_back(row.source);
    const auto compact = projectCompactFolds(source, {{0, source.size()}}, rows, true);
    require(compact.folds.size() == 1, "Wrapping creates enough apparent rows for a fold");
    const auto displayed = compactRows(rows, compact);
    const auto& fold = compact.folds.front();
    require(displayed.size() == 3 && segment(compact.text, fold.marker) == foldMarker &&
        segment(compact.text, fold.info).find(L"lines") != std::wstring::npos,
        "A fold preserves the opening and tail rows and tracks the clickable and informational text separately");
    const auto last = rows.back().start;
    require(compact.toSource(compact.toDisplay(last)) == last, "The visible last row maps back to the source");
    require(projectCompactFolds(source, {{0, source.size()}}, logicalRows(source), true).folds.empty(),
        "A fold stops qualifying once its apparent lines shrink to three or fewer");
}

void viewHistoryAndMovedParagraphs() {
    Document document;
    document.setStructureAnalysis({});
    document.reset(L"Alpha\n\nBeta\n\nGamma");
    HistoryView before;
    before.selection = {0, 0};
    document.recordView(before);
    document.select({0, 5});
    HistoryView current;
    current.selection = document.selection();
    const auto revision = document.revision();
    require(document.undo(&current) && document.selection() == Range{0, 0} && !document.dirty(),
        "Undo restores selection without touching document text");
    current.selection = document.selection();
    require(document.redo(&current) && document.selection() == Range{0, 5} && document.revision() == revision,
        "Redo restores selection without rebuilding the structure");

    const auto selected = document.fragments(std::array{Range{0, 5}});
    auto move = document.previewSplice(selected, document.text().size(), false, true, true);
    require(move.has_value(), "A move to the end is valid");
    document.applyMove(std::move(move->snapshot), *move, selected);
    require(document.editedParagraphs() == 1, "The moved paragraph counts as edited");
    require(document.undo() && document.editedParagraphs() == 0, "Undo removes the move from the edited count");
    require(document.redo() && document.editedParagraphs() == 1, "Redo restores the moved paragraph count");
    document.markSaved();
    require(document.editedParagraphs() == 0, "Saving resets the edited count");
}

void compactHeadingFold() {
    const std::wstring source = L" \nTitle\nSubtitle\n\n\nFirst body line\nHidden body line\nLast visible words in the tail\nFinal row\n  \n";
    const auto scope = Range{0, source.size()};
    const auto rows = logicalRows(source);
    const auto projection = projectCompactFolds(source, {scope}, rows, false);
    const auto visible = compactRows(rows, projection);
    require(visible.size() == 9, "Folding preserves the surrounding blank rows and keeps one blank below a heading");
    require(projection.text.starts_with(L" \nTitle\nSubtitle\n\nFirst body line\n( . . . )"),
        "A short heading remains in full before the body opening and fold indicator");
    require(projection.text.ends_with(L"Final row\n  \n"), "Trailing trivial lines stay in the document view");
    const auto first = source.find(L"First body");
    require(projection.toSource(projection.toDisplay(first)) == first, "A compressed heading gap preserves body offsets");
}

void openingRulesAndGapSteps() {
    Document document;
    StructureAnalysis analysis;
    analysis.enabled = {false, false, false, true, false, true};
    analysis.multipliers[3] = analysis.multipliers[5] = 10;
    document.setStructureAnalysis(analysis);
    document.reset(L"Short\nprintable continuation\n\n123 note\n\n 12345678X9 a long line with many words here in total and several more separate words added afterwards\n\nabcdefghij1");
    const auto& scores = document.structure().scores;
    require(scores.size() == 4 && scores[0].weight == 0 && scores[1].weight == 20 &&
        scores[2].weight == 10 && scores[3].weight == 10,
        "Short applies only to one logical line and a digit must be in the first ten characters");

    require(StructureAnalysis{}.shortWords == 15, "The default short-paragraph limit is fifteen words");
    document.reset(L"one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen\n\n"
        L"one two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen");
    require(document.structure().scores[0].weight == 10 && document.structure().scores[1].weight == 0,
        "Only paragraphs of at most fifteen words earn the short-line score");

    document.reset(L"A\n\n\nB\n\nC");
    const auto step = [&](std::size_t paragraph, int direction, std::wstring_view expected) {
        const auto target = document.paragraphStepTarget(paragraph, paragraph, direction);
        require(target.has_value(), "A long gap is an available keyboard step");
        const auto piece = document.fragments(std::array{document.structure().paragraphs[paragraph]});
        const auto move = document.previewSplice(piece, *target, false, true, true);
        require(move && move->snapshot.text == expected, "Stepping across a gap retains its original blank lines");
        document.apply(move->snapshot);
    };
    step(1, -1, L"A\n\nB\n\n\nC");
    step(1, 1, L"A\n\n\nB\n\nC");
    step(1, 1, L"A\n\n\nC\n\nB");

    document.reset(L"A\n\n\nB");
    step(1, -1, L"A\n\nB\n\n\n");
    step(1, 1, L"A\n\n\nB");

    document.reset(L"A\n\n\nB");
    step(0, 1, L"\n\nA\n\nB");
    step(0, -1, L"A\n\n\nB");
}

void headingFoldKeepsShortLastParagraph() {
    const std::wstring text = L"\u200b\n\t\nHEADER\n\n\nopening row\nhidden row\n\nfinal row\n\u00a0\n\t";
    const auto rows = logicalRows(text);
    const auto projected = projectCompactFolds(text, {{0, text.size()}}, rows, false);
    require(projected.text == L"\u200b\n\t\nHEADER\n\nopening row\n( . . . )\nfinal row\n\u00a0\n\t",
        "Retain the heading, body opening, short tail and all exterior trivial lines");
    const auto final = text.find(L"final row");
    require(projected.toSource(projected.toDisplay(final)) == final, "The retained tail preserves its source offset");
}

void signedScoresAndShortBody() {
    require(parseMultiplier(L"-2.3") == -23 && parseMultiplier(L"0,1") == 1 &&
        !parseMultiplier(L"0.15") && formatTenths(-1) == L"-0.1", "Multiplier tenths round-trip exactly");
    Document document;
    StructureAnalysis rules;
    rules.enabled = {false, false, false, true, false, true};
    rules.multipliers[3] = -12;
    rules.multipliers[5] = 7;
    rules.numberCharacters = 2;
    document.setStructureAnalysis(rules);
    document.reset(L"A2\n\nAB2");
    const auto& scores = document.structure().scores;
    require(scores[0].weight == -5 && scores[0].rawOrder == -1 && scores[0].order == 0 &&
        scores[1].weight == -12 && scores[1].rawOrder == -2 && scores[1].order == 0,
        "The configured number window and negative tenths affect weight while functional order clamps at zero");
    const std::wstring source = L"Heading\n\nFirst body line\nPenultimate body line\nLast body line";
    const auto rows = logicalRows(source);
    const auto display = projectCompactFolds(source, {{0, source.size()}}, rows, false);
    require(display.text.starts_with(L"Heading\n\n( . . . )") &&
        display.text.find(L"First body line") == std::wstring::npos &&
        display.text.ends_with(L"Last body line") && compactRows(rows, display).size() == 4,
        "The short last body paragraph does not expose its opening row");
    document.reset(L"One\nX\n\nTwo");
    const auto fragments = document.fragments(std::array{Range{0, 4}, Range{7, 10}});
    require(document.fragmentText(fragments, true, true) == L"One\n\nTwo",
        "A merge seam reuses the line break already carried by a fragment");
    require(gridColumns(L"a\u200bb") == 2 && columnOffset(L"a\u200bb", 1) == 2,
        "Zero-width spaces leave grid geometry unchanged");
}

void manualPageBreaksAndEmptyLineScores() {
    const auto measure = [](std::wstring_view) { return 10; };
    const std::wstring text = L"Title\fNext\nrow\f\f";
    const auto sheets = paginate(text, measure, 10);
    require(sheets.size() == 4 && sheets[0].display == L"Title" && sheets[1].display == L"Next\nrow" &&
        sheets[2].display.empty() && sheets[3].display.empty() && sheets[1].source().start == 6,
        "Form feeds create pages at their source offsets, including trailing blank pages");
    const auto exact = paginate(std::wstring(linesPerPage - 1, L'\n') + L"Last\fNext", measure);
    require(exact.size() == 2 && exact[0].rows.size() == linesPerPage && exact[1].display == L"Next",
        "A manual break at an automatic page edge does not create an extra page");
    require(compose(L"Alpha\fBeta", textGrid(L"X"), {0, 0}).snapshot.text == L"Xlpha\fBeta",
        "Placement preserves explicit breaks");
    Document document;
    document.reset(L"Alpha\fBeta");
    require(document.pageBreaks() == std::vector<Offset>{5} && document.structure().paragraphs.size() == 2 &&
        document.structure().boundaries[0].strength == 0,
        "A form feed separates paragraphs without a blank-line score");

    StructureAnalysis rules;
    rules.enabled = {true, false, false, false, false, false, true};
    rules.blankCaps = {25, 5};
    document.setStructureAnalysis(rules);
    document.reset(L"First\n\n\n\n\nSecond\n\n\n\n\n");
    require(document.structure().scores[0].weight == 5 && document.structure().scores[1].weight == 30,
        "The preceding and following rules skip the first blank and apply independent score caps");
    rules.blankCapEnabled.fill(false);
    document.setStructureAnalysis(rules);
    require(document.structure().scores[0].weight == 9 && document.structure().scores[1].weight == 42,
        "Turning both caps off exposes the full signed-tenths score");

    document.reset(L"Before\n\n\nHeld\n\n\nAfter");
    const auto held = document.structure().paragraphs[1];
    const auto pieces = document.fragments(std::array{held});
    require(!document.previewSplice(pieces, held.start, false, true, true) &&
        !document.previewSplice(pieces, held.end, false, true, true),
        "Dropping a grabbed paragraph at its own position retains both blank-line runs");
    const auto moved = document.previewSplice(pieces, document.text().size(), false, true, true);
    require(moved && moved->snapshot.text == L"Before\n\n\n\n\nAfter\n\nHeld",
        "Moving the paragraph elsewhere retains the blank lines on both sides of the source");

    const auto section = document.previewSplice(pieces, document.text().size(), true, true, true);
    require(section && section->selectionRanges.front().start < section->insertedContent.start &&
        segment(section->snapshot.text, section->insertedContent) == L"Held",
        "A section drop preview starts at the moved text below its carried separator");

    document.reset(L"A\n\t\n\t\t\nB\n\t \t\nC");
    const auto& structure = document.structure();
    require(structure.paragraphs.size() == 2 && structure.boundaries[0].strength == 2,
        "Tab-only lines count as blank, while a tab and space on the same line break the blank run");
    require(structure.scores[0].weight == 3 && structure.scores[1].weight == 10,
        "Both blank-line rules count tabs-only rows and subtract the separator");
    require(structure.scores[0].factors[static_cast<std::size_t>(StructureFactor::followingBlanks)] == 1 &&
        structure.scores[1].factors[static_cast<std::size_t>(StructureFactor::blanks)] == 1,
        "The score records the factor inputs used by the paragraph log");
}

int main() {
    try {
        structure();
        breakRuns();
        pagination();
        edits();
        configurableHierarchyAndSplices();
        compactFoldLayout();
        viewHistoryAndMovedParagraphs();
        compactHeadingFold();
        openingRulesAndGapSteps();
        headingFoldKeepsShortLastParagraph();
        signedScoresAndShortBody();
        manualPageBreaksAndEmptyLineScores();
        folds();
        foldedPrintLayout();
        reusePrintedRows();
        sectionHandlesAndCounts();
        pageCounts();
        indentationAndSeparators();
        selectionGridAndWrapping();
        pasteCompositing();
        visualGridPlacement();
        gridClipboardAndStableWraps();
        inlineClipboard();
        std::cout << "Passed structure, move, pagination and edit-history checks.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
