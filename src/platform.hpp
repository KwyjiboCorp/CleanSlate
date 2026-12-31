#pragma once

#include "document.hpp"

#include <windows.h>
#include <array>
#include <filesystem>
#include <optional>
#include <span>
#include <string>

namespace slate {

enum class Action {
    newFile, open, save, saveAs, print, pdf,
    undo, redo, cut, copy, paste, pasteInline, pastePlace, selectAll, erase, indent, outdent, properties,
    view, structure, moveUp, moveDown,
    emDash, enDash, nbsp, settings, close, liquify, liquifyAll, bakeWrapping, bakeAll, cutPlace, eraseCells, liquifyParagraphs, rewrapAll, newWindow, revert, find, replaceMatches, insertSymbol, count
};

struct Chord {
    unsigned modifiers{};
    UINT key{};
    friend bool operator==(const Chord&, const Chord&) = default;
};

inline constexpr unsigned control = 1;
inline constexpr unsigned alt = 2;
inline constexpr unsigned shift = 4;
inline constexpr auto actionCount = static_cast<std::size_t>(Action::count);
inline constexpr std::size_t index(Action action) { return static_cast<std::size_t>(action); }

struct Command {
    const wchar_t* name;
    const wchar_t* label;
    Chord shortcut;
    bool configurable;
};
extern const std::array<Command, actionCount> commands;

enum class WrapSnap { adjust, always, never, pageWidth };
inline constexpr int defaultWrapPadding = 12;

enum class HeaderAnimation { gradual, fade, slide };
enum class SelectionCount : std::size_t { characters, words, lines, paragraphs, pages, count };
inline constexpr auto selectionCount = static_cast<std::size_t>(SelectionCount::count);
inline constexpr int defaultFadeRadius = 160;
inline constexpr int minFadeRadius = 12;
inline constexpr int maxFadeRadius = 240;

struct BusyCursorSettings {
    int size{19};
    int periodMs{1500};
    int x{12};
    int y{12};
};

enum class CountVisibility { hidden, always, selection };
inline constexpr std::array<CountVisibility, selectionCount> defaultCounts{
    CountVisibility::selection, CountVisibility::selection, CountVisibility::selection,
    CountVisibility::always, CountVisibility::selection
};

struct WorkflowSettings {
    bool combinePartial{true};
    bool smartMerge{true};
    bool hiddenInfo{};
    bool changedParagraphs{};
    int dragCollapsePercent{60};
    bool hiddenBlock{true};
    bool selectParentOnDoubleClick{true};
    bool mergeHyphenatedBreaks{true};
};

struct AnalysisPreset {
    std::wstring name;
    StructureAnalysis rules;
    bool operator==(const AnalysisPreset&) const = default;
};

enum class Tool : std::size_t { find, symbols, debug, count };
inline constexpr auto toolCount = static_cast<std::size_t>(Tool::count);
inline constexpr std::size_t index(Tool tool) { return static_cast<std::size_t>(tool); }
inline constexpr std::array toolNames{L"Find/Replace", L"Insert symbol", L"Debug"};
inline constexpr std::array toolKeys{L"FindReplace", L"InsertSymbol", L"Debug"};
static_assert(toolNames.size() == toolCount && toolKeys.size() == toolCount);

enum class ToolbarPosition { followWrapping, workspaceEdge };
struct ToolbarSettings {
    ToolbarPosition position{ToolbarPosition::followWrapping};
    int offset{};
    bool outlined{true};
    std::array<Tool, toolCount> order = [] {
        std::array<Tool, toolCount> result{};
        for (std::size_t n = 0; n < result.size(); ++n) result[n] = static_cast<Tool>(n);
        return result;
    }();
    std::array<bool, toolCount> visible = [] {
        std::array<bool, toolCount> result{};
        result.fill(true);
        return result;
    }();
};

enum class SoftBreakSpace { nonBreaking, zeroWidth, regular };

struct Settings {
    bool dark{true};
    bool systemTheme{};
    bool paged{};
    bool wrap{true};
    bool plainPageBreaks{};
    bool preserveInlineTabs{};
    bool preserveNewlineTabs{true};
    SoftBreakSpace softBreakSpace{SoftBreakSpace::nonBreaking};
    CountVisibility formattingSigns{CountVisibility::hidden};
    int wrapColumns{};
    WrapSnap wrapSnap{WrapSnap::adjust};
    int wrapPadding{defaultWrapPadding};
    int wrapSnapOffset{};
    HeaderAnimation headerAnimation{HeaderAnimation::gradual};
    bool pin{};
    bool showHandles{};
    bool hideHeader{true};
    bool hideStatus{};
    bool cleanOnMaximize{true};
    bool defaultClean{};
    int zoom{100};
    int margin{};
    bool minimumWindowedMargin{true};
    int pagePadding{12};
    int fadeRadius{defaultFadeRadius};
    int chromeDelayMs{600};
    int chromeFadeMs{310};
    int chromeOpacityPercent{80};
    BusyCursorSettings busyCursor;
    std::array<CountVisibility, selectionCount> selectionCounts{defaultCounts};
    CountVisibility hierarchyScore{CountVisibility::selection};
    StructureAnalysis analysis;
    std::vector<AnalysisPreset> analysisPresets;
    std::wstring analysisPreset{L"Balanced"};
    WorkflowSettings workflow;
    ToolbarSettings toolbar;
    std::array<Chord, actionCount> keys{};
    Settings();
    static Settings load(const std::filesystem::path& path);
    bool save(const std::filesystem::path& path) const;
};

std::wstring chordName(Chord chord);
std::optional<Chord> parseChord(std::wstring text);
bool matches(Chord chord, UINT key, unsigned modifiers);

enum class Encoding { utf8, utf16LE, utf16BE };
enum class Newline { crlf, lf, cr };
struct TextFormat {
    Encoding encoding{Encoding::utf8};
    Newline newline{Newline::crlf};
    bool bom{};
};
struct LoadedFile {
    std::wstring text;
    TextFormat format;
};

std::filesystem::path programPath();
std::optional<std::filesystem::path> fileDialog(HWND owner, bool save, const std::filesystem::path& suggested, bool pdf = false);
using Progress = std::function<void(int)>;
LoadedFile readFile(const std::filesystem::path& path, const Progress& progress = {});
void writeFile(const std::filesystem::path& path, std::wstring_view text, TextFormat format, const Progress& progress = {});
std::wstring formatLabel(TextFormat format);
void showError(HWND owner, std::wstring_view title, const std::exception& error);
std::wstring lineEndings(std::wstring_view text, Newline newline);

HFONT editorFont(int height);
bool drawTextRow(HDC dc, std::wstring_view row, std::span<const int> positions, int x, int y);
std::vector<Page> preparePrint(std::wstring_view text);
struct PrintTarget {
    HDC dc{};
    Range pages{};
    PrintTarget() = default;
    ~PrintTarget();
    PrintTarget(const PrintTarget&) = delete;
    PrintTarget& operator=(const PrintTarget&) = delete;
    PrintTarget(PrintTarget&& other) noexcept;
};
PrintTarget choosePrinter(HWND owner, std::size_t pages);
void printPages(PrintTarget& target, std::wstring_view title, std::wstring_view text,
                const std::vector<Page>& pages, const Progress& progress);
void exportPdf(std::wstring_view title, std::wstring_view text, const std::vector<Page>* prepared,
               const std::filesystem::path& path, const Progress& progress);

} // namespace slate
