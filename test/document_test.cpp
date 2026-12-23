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
    document.reset(L"\nOne\nline\n\nTwo\n\n\nThree\n\n\n\nFour\n\n");
    const auto& tree = document.structure();
    require(tree.paragraphs.size() == 4, "Expected four paragraphs");
    require(tree.groups(2).size() == 3, "Triple break ends the first implicit collection");
    require(tree.groups(3).size() == 2, "Quadruple break ends the first higher collection");
    require(tree.groups(4).size() == 1, "The whole document is one higher implicit collection");
    require(segment(document.text(), tree.groups(2).front()) == L"One\nline\n\nTwo", "Single newlines stay inside paragraphs");
    require(tree.handleSection(0) == tree.groups(3).front(), "The first handle grabs the largest movable collection");
    require(tree.handleSection(1) == tree.paragraphs[1], "A handle cannot grab a collection starting on an earlier paragraph");
    require(tree.handleLevel(2) == 2 && tree.handleSection(3) == tree.groups(3).back(), "Handle levels follow the preceding separator");
    const auto caret = tree.paragraphs[1].start + 2;
    document.select({caret, caret});
    auto move = document.previewMove(3, 0, 2);
    require(move && move->snapshot.text == L"\nFour\n\n\n\nOne\nline\n\nTwo\n\n\nThree\n\n",
        "Moves carry internal boundaries and preserve the outer blank lines");
    require(move->snapshot.selection == Range{caret + 8, caret + 8}, "The caret stays inside the moved text");
    require(move->map(tree.paragraphs[3].start + 2) == 3, "The caret can also follow another section displaced by the move");
    require(move->map(tree.groups(3).front().end + 1) == 6, "Blank-line offsets stay in the separator slot");
    require(!document.dirty(), "Drag preview must leave the document untouched");
    document.apply(std::move(move->snapshot));
    require(document.dirty() && document.undo() && document.selection() == Range{caret, caret} &&
        !document.dirty() && document.redo() && document.dirty(),
        "Committed moves participate in undo and saved state");
    require(!document.previewMove(1, 0, 1), "Dropping at the source should be a no-op");
}

void breakRuns() {
    Document document;
    document.reset(L"One" + std::wstring(50'000, L'\n') + L"Two");
    require(document.structure().levelCount() == 49'999, "Long separator runs retain their exact levels");
    const auto after = document.previewMove(49'999, 1, 0);
    require(after && after->snapshot.text == L"Two" + std::wstring(50'000, L'\n') + L"One", "Arbitrary hierarchy levels can move");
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
    const std::wstring source = L"One\nTwo\n\nThree\nFour\nFive\n\nSix";
    const auto start = source.find(L"Three");
    const auto end = source.find(L"\n\nSix");
    const auto view = projectFolds(source, {{0, 7}, {start, end}}, logicalRows(source));
    require(view.text == L"One ( . . . )\n\nThree\n( . . . )\n\nSix",
        "One hidden row gets an inline marker and multiple hidden rows get their own line");
    require(view.folds.size() == 2, "Both folds are represented");
    const auto six = source.find(L"Six");
    require(view.toSource(view.toDisplay(six + 2)) == six + 2, "Visible caret offsets round trip across both folds");
    require(view.toDisplay(6) == view.folds.front().display.start, "A caret in hidden text maps to the marker");
    require(view.toSource(view.folds.front().display.end) == 7, "The end of the marker maps to the end of hidden text");
    const auto nested = projectFolds(source, {{0, end}, {start, end}}, logicalRows(source));
    require(nested.folds.size() == 1, "A parent fold hides nested markers");

    Document document;
    document.reset(L"One\n \nTwo\n\nThree");
    require(document.structure().paragraphs.size() == 2, "Space on a blank-looking line prevents it from forming a boundary");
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
    const auto projection = projectFolds(source, {{0, sectionEnd}}, rows);
    const auto display = projectPages(print, projection);
    require(display.size() == print.size() - 1, "The completely folded second page is omitted");
    require(display.front().display == L"Opening\n( . . . )" && display.front().hiddenRows == linesPerPage - 2,
        "A partially folded page keeps its opening row and shrinks");
    require(display[1].number == 3 && display[1].display.find(L"Later section") != std::wstring::npos,
        "Visible text stays on its original printed page");
    require(display.back().display == print.back().display && display.back().number == print.back().number,
        "An unaffected final page retains its composition and number");
    const auto restored = projectPages(print, projectFolds(source, {}, rows));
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
    for (const auto level : {1u, 2u}) {
        const auto count = document.structure().groups(level).size();
        for (const auto from : {Offset{0}, count / 2, count - 1}) {
            for (const auto to : {Offset{0}, count / 3, count}) {
                if (const auto move = document.previewMove(level, from, to)) {
                    require(samePages(movePages(printed, *move), paginate(move->snapshot.text, measure)),
                        "A moved preview must retain the exact page geometry and text of fresh pagination");
                }
            }
        }
    }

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
    const auto first = tree.sectionLevels(0);
    require(first == std::vector<std::size_t>{3, 2, 1}, "A section handle cycles down to paragraph scope");
    require(tree.sectionLevels(1).empty(), "An ordinary paragraph has no higher handle");
    const auto last = tree.sectionLevels(3);
    require(last == std::vector<std::size_t>{3, 1}, "A section handle skips duplicate local collection ranges");
    require(tree.sectionLevels(2) == std::vector<std::size_t>{2}, "A singleton skips a duplicate paragraph selection");
    require(tree.sectionAt({0, 1}) == tree.paragraphs.front(), "The paragraph handle selects one paragraph");
    require(tree.sectionAt({0, 2}) == tree.groups(2).front() && tree.sectionAt({0, 3}) == tree.groups(3).front(),
        "Each section starts at its paragraph and uses the matching break strength");
    require(!tree.sectionAt({0, 4}) && !tree.sectionAt({tree.paragraphs[1].start, 2}),
        "The complete document and groups that start earlier have no handle");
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

void sectionDropsAndPageCounts() {
    Document document;
    document.reset(L"Before\n\n\n\nAlpha\n\nBeta\n\n\nGamma\n\nDelta\n\n\n\nAfter");
    const auto& tree = document.structure();
    const auto alpha = document.text().find(L"Alpha");
    const auto gamma = document.text().find(L"Gamma");
    const auto delta = document.text().find(L"Delta");
    const auto normal = tree.dragGroups({alpha, 2}, false);
    require(normal.size() == 4 && normal[2].start == gamma &&
        std::none_of(normal.begin(), normal.end(), [&](Range section) { return section.start == delta; }),
        "Normal section drops cannot split the paragraphs of a lower order");
    const auto section = document.previewSectionMove({alpha, 2}, normal, normal.size());
    require(section && section->snapshot.text == L"Before\n\n\n\nGamma\n\nDelta\n\n\nAfter\n\n\n\nAlpha\n\nBeta",
        "Sections can move across parents while preserving boundary strengths");
    require(section->snapshot.text.substr(section->mapSlot(alpha), 5) == L"Gamma",
        "Enclosing folded sections map to their structural slots");
    const auto unlocked = tree.dragGroups({alpha, 2}, true);
    require(unlocked.size() == 5 && unlocked[3].start == delta && unlocked[1] == normal[1],
        "Ctrl permits paragraph drops without splitting the held section");
    const auto override = document.previewSectionMove({alpha, 2}, unlocked, 3);
    const auto measure = [](std::wstring_view) { return 64; };
    require(override && override->snapshot.text == L"Before\n\n\n\nGamma\n\n\nAlpha\n\nBeta\n\nDelta\n\n\n\nAfter",
        "A Ctrl drop uses the chosen paragraph slot");
    const auto movedPages = movePages(paginate(document.text(), measure), *override);
    const auto expected = paginate(override->snapshot.text, measure);
    require(movedPages.size() == expected.size() && movedPages.front().display == expected.front().display,
        "Override previews preserve print layout");
    require(tree.dragGroups({alpha, 1}, false).size() == tree.paragraphs.size(),
        "Paragraphs can move among all paragraph positions");

    const auto moved = moveText(L"abc DEF ghi", {4, 7}, 11, false);
    require(moved && moved->text == L"abc  ghiDEF" && moved->selection == Range{8, 11},
        "Text moves retain the exact selected characters at an arbitrary insertion point");
    const auto copied = moveText(L"abc DEF ghi", {4, 7}, 1, true);
    require(copied && copied->text == L"aDEFbc DEF ghi" && copied->selection == Range{1, 4},
        "Ctrl copies selected text to the exact insertion point");
    require(!moveText(L"abc DEF ghi", {4, 7}, 5, false), "Dropping text inside itself leaves it untouched");

    const auto printed = paginate(std::wstring(linesPerPage, L'\n') + L"Next page", measure);
    const auto boundary = printed.back().source().start;
    require(pagesTouched(printed, {0, boundary}) == 1 && pagesTouched(printed, {0, boundary + 1}) == 2 &&
        pagesTouched(printed, {boundary, boundary + 1}) == 1 && pagesTouched(printed, {boundary, boundary}) == 0,
        "Page counts use the selected text and exclude the endpoint on a following page");
}
void indentationAndSeparators() {
    Document document;
    document.reset(L"\t\n\t\tFirst\n\tLine\n\t\t\n\tSecond\n\t\n\nTail\n\t");
    const auto& tree = document.structure();
    require(tree.paragraphs.size() == 3, "Tab-only lines count as blank");
    require(tree.boundaries[0].level() == 1 && tree.boundaries[1].level() == 2,
        "Whitespace bytes do not increase the separator's base level");
    require(tree.sectionOrder({tree.paragraphs[0].start, 1}) == 2 &&
            tree.sectionOrder({tree.paragraphs[0].start, 2}) == 3 &&
            tree.sectionOrder({tree.paragraphs[1].start, 1}) == 2 &&
            tree.sectionOrder({tree.paragraphs[2].start, 1}) == 1,
        "Every scope uses its minimum shared leading tab count");
    require(tree.content.start == 2 && tree.content.end == document.text().find(L"Tail") + 4,
        "Leading and trailing tab-only lines remain outside the structure");
    Document peers;
    peers.reset(L"\t\tOne\n\nTwo\n\nThree\n\n\t\tFour");
    const auto& levels = peers.structure();
    require(levels.dragGroups({0, 1}, false).size() == 3 && levels.dragGroups({0, 1}, true).size() == 4,
        "Indented paragraphs cannot split consecutive lower-scoring groups without Ctrl");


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

void pasteCompositingAndHandles() {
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

    Document document;
    document.reset(L"Before\r\n\t\r\n\tIndented\r\n\tContinues\r\n\r\nAfter");
    const auto& tree = document.structure();
    const auto handle = tree.sectionHandle(1);
    require(handle && handle->level == 1 && tree.sectionOrder(*handle) == 2 &&
            tree.sectionLevels(1) == std::vector<std::size_t>{1} && tree.sectionAt(*handle) == tree.paragraphs[1],
        "A paragraph promoted by indentation exposes its section handle after an ordinary separator");
    require(!tree.sectionHandle(0) && !tree.sectionHandle(2), "Unpromoted paragraphs have a paragraph handle only");
    document.reset(L"\tOne and only");
    require(!document.structure().sectionHandle(0), "The document root never exposes a separate section handle");
}

void inlineClipboardAndMultiMove() {
    require(inlinePaste(L" \t Alpha  middle \t\r\n \r\n\t Beta \r Gamma \t") ==
        L"Alpha  middle Beta Gamma", "Inline paste cleans seams and edges");
    require(inlinePaste(L"\t\r\n  \n").empty(), "Whitespace-only clipboard inserts nothing");

    Document document;
    document.reset(L"one\n\nTwo\n\nThree\n\nLast");
    const auto& groups = document.structure().paragraphs;
    const auto combined = document.previewStep(1, std::vector<Range>{{groups[1].start + 1, groups[2].start + 1}}, 1);
    require(combined && combined->snapshot.text == L"one\n\nLast\n\nTwo\n\nThree" &&
        combined->selectionRanges.size() == 1 &&
        segment(combined->snapshot.text, combined->selectionRanges.front()) == L"Two\n\nThree",
        "Contiguous partial selections move as whole paragraphs in one block");
    const auto separated = document.previewStep(1, std::vector<Range>{{groups[1].start, groups[1].end},
        {groups[3].start + 1, groups[3].end}}, -1);
    require(separated && separated->snapshot.text == L"Two\n\none\n\nLast\n\nThree" &&
        separated->selectionRanges.size() == 2, "Disjoint selected paragraphs move one slot each");
    const auto edge = document.previewStep(1, std::vector<Range>{{groups[0].start, groups[1].start}}, -1);
    require(!edge, "An exclusive endpoint at the next paragraph and the first boundary are respected");

    Document sections;
    sections.reset(L"A\n\nA2\n\n\nB\n\nB2\n\n\nC\n\nC2\n\n\n\n"
                   L"\tD\n\n\tD2\n\n\nE\n\nE2\n\n\nF\n\nF2\n\n\n\nG");
    const auto& tree = sections.structure();
    const auto indent = sections.text().find(L"\tD");
    const auto next = sections.text().find(L"E\n");
    const auto tail = sections.text().find(L"G");
    require(tree.sectionOrder({indent, 2}) == 3, "A shared tab raises a second-order section to third order");
    const auto promoted = tree.dragGroups({indent, 2}, false);
    const auto third = tree.dragGroups({tail, 3}, false);
    require(promoted == third && promoted.size() == 4 && promoted[1].start == indent && promoted[2].start == next,
        "Promoted and native third-order sections share drop boundaries");
    const auto walked = sections.previewStep(2, std::vector<Range>{{indent, indent}}, 1);
    require(walked && walked->selectionRanges.size() == 1 &&
        segment(walked->snapshot.text, walked->selectionRanges.front()) == L"\tD\n\n\tD2" &&
        walked->snapshot.text.find(L"F2") < walked->snapshot.text.find(L"\tD"),
        "Keyboard movement steps over adjacent lower-order sections");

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
    document.setStructureAnalysis(rules);
    document.reset(L"\n\n  TITLE\n    body\n \u00a0\t\nnext words\n\n\nLAST");
    const auto& structure = document.structure();
    require(structure.paragraphs.size() == 3, "Unicode whitespace-only lines delimit paragraphs");
    const auto first = structure.scores.front();
    require(first.weight == 7 && first.rawOrder == 7 && first.order == 7 && first.indentation == 2,
        "Scoring combines adjusted blanks, shared indentation, heading factors and the first bonus");
    require(structure.scores[1].order == 1 && structure.scores[2].order == 3,
        "Ordinary and heading paragraphs have independent scores");
    rules.capEnabled = true;
    rules.cap = 3;
    rules.orderSize = 2;
    rules.multipliers[2] = 4;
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
    document.setStructureAnalysis(analysis);
    document.reset(L"Short\nprintable continuation\n\n123 note\n\n 12345678X9 quite a long line with many words here\n\nabcdefghij1");
    const auto& scores = document.structure().scores;
    require(scores.size() == 4 && scores[0].weight == 0 && scores[1].weight == 2 &&
        scores[2].weight == 1 && scores[3].weight == 1,
        "Short applies only to one logical line and a digit must be in the first ten characters");

    document.reset(L"A\n \n\nB\n\nC");
    const auto step = [&](std::size_t paragraph, int direction, std::wstring_view expected) {
        const auto target = document.paragraphStepTarget(paragraph, paragraph, direction);
        require(target.has_value(), "A long gap is an available keyboard step");
        const auto piece = document.fragments(std::array{document.structure().paragraphs[paragraph]});
        const auto move = document.previewSplice(piece, *target, false, true, true);
        require(move && move->snapshot.text == expected, "Stepping across a gap retains its original blank lines");
        document.apply(move->snapshot);
    };
    step(1, -1, L"A\n\nB\n \n\nC");
    step(1, 1, L"A\n \n\nB\n\nC");
    step(1, 1, L"A\n \n\nC\n\nB");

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
        folds();
        foldedPrintLayout();
        reusePrintedRows();
        sectionHandlesAndCounts();
        sectionDropsAndPageCounts();
        indentationAndSeparators();
        selectionGridAndWrapping();
        pasteCompositingAndHandles();
        visualGridPlacement();
        gridClipboardAndStableWraps();
        inlineClipboardAndMultiMove();
        std::cout << "Passed structure, move, pagination and edit-history checks.\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
