#pragma once

#include "grid.hpp"
#include "platform.hpp"

#include <commctrl.h>
#include <richedit.h>
#include <windowsx.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <optional>
#include <unordered_map>
#include <vector>

namespace slate {

inline constexpr int titleHeight = 42;
inline constexpr int statusHeight = 30;
inline constexpr int gutterWidth = 37;
inline constexpr int sectionGutterWidth = 30;
inline constexpr int scrollbarGutter = 20;
inline constexpr int firstPageTop = titleHeight * 3 / 2;
inline constexpr int pageGap = 24;
inline constexpr UINT headerTimer = 1;
inline constexpr UINT dragTimer = 2;
inline constexpr UINT rollTimer = 3;
inline constexpr UINT caretTimer = 4;
inline constexpr UINT settingsTimer = 5;
inline constexpr UINT selectionTimer = 6;
inline constexpr UINT themeTimer = 7;
inline constexpr UINT statusTimer = 9;
inline constexpr UINT textDragTimer = 10;
inline constexpr UINT placementClipboardTimer = 11;
inline constexpr UINT handleClickTimer = 12;
inline constexpr UINT autoscrollTimer = 13;
inline constexpr UINT toolbarTimer = 14;
inline constexpr int minimumZoom = 25;
inline constexpr int maximumZoom = 200;

double animationProgress(ULONGLONG started, double duration);

enum class HeaderPart { none, menu, theme, pin, minimize, maximize, close, caption };
enum SectionCommand : UINT { hideSection = 5000, showSection, copySection, cutSection, pasteSection, removeSection, liquifySection, cutPlaceSection };
enum WindowCommand : UINT { restoreWindow = 5100, moveWindow, sizeWindow, minimizeWindow,
    maximizeWindow, closeWindow, pinWindow, toggleTheme, followTheme, toggleCleanMode };
enum WrapCommand : UINT { wrapAdjust = 5300, wrapAlways, wrapNever, wrapPageWidth, wrapToggle, toolsSubmenu };
enum DisplayCommand : UINT { signsHidden = 5400, signsSelection, signsAlways, signsMenu };
enum PlacementCommand : UINT { placementFill = 5200, placementOverlap, placementObscure, placementApply, placementCancel };

class Paint {
public:
    struct Buffer {
        HDC dc{};
        HBITMAP image{};
        HGDIOBJ original{};
        int width{}, height{};
        ~Buffer();
        bool reserve(HDC target, int width, int height);
    };

    explicit Paint(HWND window, Buffer& buffer);
    ~Paint();
    Paint(const Paint&) = delete;
    Paint& operator=(const Paint&) = delete;
    HDC dc{};
    RECT bounds{};

private:
    HWND window_{};
    PAINTSTRUCT state_{};
    HDC target_{};
    int saved_{};
};

void fill(HDC dc, const RECT& rect, COLORREF color);
void stroke(HDC dc, COLORREF color, int x1, int y1, int x2, int y2);
void roundRect(HDC dc, RECT bounds, int radius, COLORREF color);

class TextDropTarget;

class Editor {
public:
    explicit Editor(HINSTANCE instance);
    bool create(int show);
    void openInitial(const std::filesystem::path& path);
    bool preTranslate(const MSG& message);

private:
    friend class TextDropTarget;
    HINSTANCE instance_{};
    HWND window_{};
    HWND header_{};
    HWND workspace_{};
    HWND edit_{};
    HWND status_{};
    Paint::Buffer workspaceBuffer_, headerBuffer_, statusBuffer_;
    HICON icon_{};
    HCURSOR grabbingCursor_{};
    std::array<HCURSOR, 8> autoscrollCursors_{};
    HFONT uiFont_{};
    HFONT editFont_{};
    HFONT foldFont_{};
    HFONT measureFont_{};
    HFONT symbolPreviewFont_{}, symbolGridFont_{}, toolFont_{};
    int toolFontSize_{}, symbolGridSize_{}, symbolPreviewSize_{};
    unsigned dpi_{96};
    unsigned uiDpi_{};
    int fontHeight_{};
    int plainLine_{};
    int advance_{};
    double pageScale_{1.0};
    POINT viewportScroll_{};
    int workspaceWidth_{};
    int workspaceHeight_{};
    int canvasWidth_{};
    int canvasHeight_{};
    struct Spread {
        int left{}, width{}, height{}, columns{1};
        std::vector<RECT> sheets;
        std::vector<int> rowTops;
        std::vector<std::size_t> firstRows;
    } spread_;
    bool verticalBar_{}, horizontalBar_{};
    int asciiAdvance_{};
    mutable std::array<int, 128> asciiWidths_{};
    mutable std::unordered_map<std::wstring, int> glyphWidths_;
    std::optional<Offset> mouseSelection_;
    std::vector<Range> selectedRanges_;
    std::optional<std::vector<Range>> retainedSelection_;
    std::optional<GridPoint> rectangleAnchor_;
    GridPoint rectangleCaret_{};
    std::vector<Range> rectangleBase_;
    std::vector<Range> rectangleRows_;
    std::vector<Range> rectanglePieces_;
    std::vector<std::vector<Range>> retainedRectangles_;
    std::vector<ParagraphFragment> steppedFragments_;
    std::optional<SectionKey> handleAnchor_;
    bool handleAnchorHigher_{};
    std::vector<Range> handleSequence_;
    std::vector<Offset> retainedRectangleBreaks_;
    std::optional<GridPoint> virtualCaret_;
    bool rectangleGrab_{};
    bool rectangleAdditive_{};
    bool keyboardRectangle_{};
    bool movingRectangleAnchor_{};
    struct DoubleClick {
        POINT point;
        std::size_t paragraph;
        ULONGLONG time;
    };
    std::optional<DoubleClick> paragraphDoubleClick_;
    Offset editedCountRevision_{}, editedCount_{};
    bool wrapGrab_{};
    bool wrapGrabSnapped_{};
    LONG wrapAnchor_{};
    struct TextDrag {
        std::vector<Range> ranges;
        POINT press;
        bool moving{};
        bool copy{};
    };
    struct TextDrop {
        Offset offset{};
        std::size_t page{};
        std::size_t row{};
        bool operator==(const TextDrop&) const = default;
    };
    std::optional<TextDrag> textDrag_;
    std::optional<TextDrop> textDrop_;
    POINT dropPointer_{};
    bool externalDrop_{};
    bool dropRegistered_{};
    std::optional<int> verticalGoal_;
    bool caretOn_{true};
    bool overtyping_{};
    bool overtypeInput_{};
    std::optional<wchar_t> pendingSurrogate_;
    bool zoomGrab_{};
    int zoomWheelRemainder_{};
    bool marginGrab_{};
    std::optional<int> windowedMargin_;
    int marginAnchor_{};

    struct PlainLayout {
        std::vector<Range> rows;
        std::vector<bool> hyphens;
        int width{};
        int columns{};
    } plain_;
    struct PlacementAnchor {
        Offset source{};
        std::ptrdiff_t column{}, outside{};
        bool rowEnd{};
    };
    struct Placement {
        TextGrid grid;
        GridOrigin position;
        PlacementAnchor anchor;
        GridMode mode{GridMode::fill};
        std::vector<Range> cut;
        VisualGrid layout;
        GridPreview preview;
        bool paged{};
        int columns{};
        std::vector<Range> placed;
        Projection view;
        PlainLayout plain;
        std::vector<Page> pages;
        Spread spread;
        std::optional<GridOrigin> grab;
        bool outsidePress{};
        POINT grabPointer{}, sourceScroll{}, sourceCaret{};
        std::optional<std::size_t> sourceRow;
        std::optional<GridPoint> sourceVirtual;
        std::size_t sourcePage{};
        int sourceColumns{}, sourceZoom{};
        bool sourcePaged{};
    };
    std::optional<Placement> placement_;
    bool placementPrompt_{}, placementEnter_{};
    UINT placementKey_{};
    HCURSOR busyCursor_{};
    ULONGLONG placementClipboardDeadline_{};

    struct Scrollbar {
        RECT track{};
        RECT thumb{};
        int offset{};
        int limit{};
    };
    struct ScrollGrab {
        bool horizontal{};
        int anchor{};
    };
    std::optional<ScrollGrab> scrollGrab_;
    std::vector<CollapsedSection> folded_;
    std::optional<SectionKey> sectionCycle_;
    Projection projection_;
    std::size_t projectionRevision_{};
    Projection otherProjection_;
    std::size_t otherProjectionRevision_{};
    std::vector<Page> printed_;
    std::size_t printRevision_{};
    std::wstring inputText_;
    Range inputRange_;
    std::size_t inputPage_{};
    bool inputPaged_{};

    std::wstring taskLabel_;
    std::atomic<int> taskProgress_{-1};
    bool busy() const { return !taskLabel_.empty(); }
    void runTask(std::wstring label, const std::function<void(const Progress&)>& work);

    HistoryView historyView() const;
    void recordSelection(HistoryView before);
    void finishSelectionGesture();
    void restoreHistory(HistoryView view);
    void expandForEdit(Range span);
    std::optional<HistoryView> selectionGesture_;

    Document document_;
    TextFormat format_;
    std::filesystem::path path_;
    std::filesystem::path ini_;
    Settings settings_;
    bool dark_{};
    Range countedSelection_;
    std::size_t countedRevision_{};
    Document::SelectionStats selectionStats_{};
    std::vector<Page> foldedPages_;
    const std::vector<Page>& pages() const { return projection_.folds.empty() ? printed_ : foldedPages_; }
    std::size_t activePage_{};
    std::optional<std::size_t> activeRow_;
    std::size_t structureLevel_{1};
    std::optional<std::size_t> keyboardMoveLevel_;
    bool synchronizing_{};
    bool editing_{};
    bool composing_{};
    std::wstring composition_;
    bool extendedSelection_{};
    bool selectionBackward_{};
    bool settingWarning_{};
    bool settingsPending_{};
    Range before_{};
    bool hasBefore_{};
    ULONGLONG lastEdit_{};
    Offset lastCaret_{};
    bool typing_{};

    bool maximized_{};
    bool cleanMode_{};
    bool changingWindowMode_{};
    enum class Popup { none, app, window, section, workspace, placement, symbol, windows, debug, input };
    Popup popup_{Popup::none};
    struct BarAnimation {
        double progress{1.0};
        double from{1.0};
        double goal{1.0};
        ULONGLONG transition{};
        ULONGLONG lastHover{};
        bool locked{true};
    } headerAnimation_, statusAnimation_;
    WINDOWPLACEMENT savedWindow_{};
    HeaderPart hotPart_{HeaderPart::none};
    HeaderPart pressedPart_{HeaderPart::none};
    std::optional<POINT> captionPress_;
    struct Resize {
        RECT bounds;
        POINT anchor;
        LRESULT edge;
    };
    std::optional<Resize> resize_;
    bool rolled_{};
    int expandedHeight_{};
    int rollFrom_{};
    ULONGLONG rollStarted_{};

    struct CanvasRow { Range text; POINT origin; bool hyphen{}; };
    struct Drag {
        struct RowMotion {
            Range text;
            bool marker{};
            int originX{};
            double fromX{};
            int targetX{};
            int origin{};
            double from{};
            int target{};
            bool hyphen{};
        };
        bool moved{};
        bool higherHandle{};
        bool altDown{};
        WPARAM clickModifiers{};
        SectionKey section;
        Range originalSelection;
        bool originalBackward{};
        std::vector<Range> originalRanges;
        std::vector<ParagraphFragment> pieces;
        std::vector<Offset> dropOffsets;
        std::size_t destination{};
        std::size_t pendingDestination{};
        POINT origin{};
        POINT pointer{};
        Offset grabbedSource{};
        std::vector<Page> pages;
        Spread spread;
        std::vector<Page> targetPages;
        Spread targetSpread;
        std::size_t rowCount{};
        ULONGLONG lastTick{};
        double scrollRemainder{};
        bool compact{};
        bool autoCompact{};
        bool shiftDown{};
        bool settling{};
        bool dropped{};
        POINT snapFrom{};
        POINT snapTo{};
        POINT heldOrigin{};
        POINT grabOffset{};
        int placeholderHeight{};
        int floatingWidth{};
        std::vector<RECT> placeholders;
        std::vector<RECT> foldBlocks, targetFoldBlocks;
        std::vector<Range> groups;
        std::vector<POINT> targets;
        std::vector<RowMotion> rows;
        std::vector<std::size_t> paintOrder;
        struct FloatingRow { int y; Range text; bool hyphen; };
        std::vector<FloatingRow> floatingRows, sourceFloatingRows;
        int sourceFloatingHeight{}, sourceFloatingWidth{};
        std::optional<MovePreview> preview;
        Projection view;
        std::optional<Projection> floatingView;
        std::vector<CanvasRow> settledRows;
        ULONGLONG transition{};
        ULONGLONG snapStarted{};
    };
    std::optional<Drag> drag_;

    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK surfaceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK editProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR subclass, DWORD_PTR data);
    static INT_PTR CALLBACK settingsProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static INT_PTR CALLBACK settingsPresetProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static INT_PTR CALLBACK settingsColorProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static INT_PTR CALLBACK structureProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

    LRESULT windowMessage(UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT workspaceMessage(UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT headerMessage(UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT statusMessage(UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT editMessage(UINT message, WPARAM wParam, LPARAM lParam);

    int scale(int pixels) const { return MulDiv(pixels, static_cast<int>(dpi_), 96); }
    int canvasTop() const { return scale(titleHeight); }
    int pageUnit(int pixels) const;
    LRESULT resizeHit(POINT screen) const;
    void beginResize(LRESULT edge, POINT screen);
    void resizeTo(POINT screen);
    void endResize();
    void minimize();
    void toggleRoll();
    void animateRoll();
    std::array<Palette, 2> appliedPalettes_{light, dark};
    std::optional<Palette> themePreview_;
    std::optional<InterfaceStyle> interfacePreview_;
    const InterfaceStyle& interfaceStyle() const { return interfacePreview_ ? *interfacePreview_ : settings_.interfaceStyle; }
    const Palette& palette() const { return themePreview_ ? *themePreview_ : appliedPalettes_[dark_ ? 1 : 0]; }
    void applyPalettes();
    void repaintThemePreview(HWND dialog);
    void openSecondaryTextMenu(HWND input, POINT screen);
    static LRESULT CALLBACK secondaryEditProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void paintSecondaryEdit(HDC, HWND, RECT) const;
    int interfaceFadeRadius() const { return scale(settings_.fadeRadius); }
    void initialize();
    void updateFonts();
    void layout();
    void layoutWorkspace();
    void layoutViewport();
    Spread arrangePages(const std::vector<Page>& pages, int available) const;
    const Spread& visibleSpread() const;
    std::size_t firstVisiblePage(const Spread& spread) const;
    void updateTitle();
    void updateIndicators();
    void updateTheme();
    void applyThemePreference();
    void saveSettings();
    void configureEdit();
    void updatePlainLayout();
    POINT scrollPosition() const;
    struct Autoscroll {
        POINT origin;
        std::chrono::steady_clock::time_point updated;
        double x{}, y{};
    };
    std::optional<Autoscroll> autoscroll_;
    Paint::Buffer autoscrollBuffer_;
    void compositeAutoscroll(HDC target, HDC scene) const;
    void beginAutoscroll(POINT point);
    void endAutoscroll();
    void tickAutoscroll();
    void drawAutoscroll(HDC dc) const;
    HCURSOR autoscrollCursor(POINT pointer);
    std::optional<LONG> visibleCaretY() const;
    void anchorCaretY(std::optional<LONG> y);
    Scrollbar scrollbar(bool horizontal) const;
    void scrollTo(bool horizontal, int offset);
    void scrollTo(POINT position);
    bool scrollPress(POINT point);
    void scrollDrag(POINT point);
    void drawScrollbars(HDC dc);
    void drawScrollSelection(HDC dc, const Scrollbar& bar) const;
    void registerTextDrops();
    void revokeTextDrops();
    bool beginTextDrag(POINT point);
    void moveTextDrag(POINT point);
    void finishTextDrag(POINT point, bool drop);
    bool previewTextDrop(POINT point, std::span<const Range> source = {}, bool copy = false);
    void clearTextDrop();
    void textDragTick();
    void drawTextDrop(HDC dc) const;
    LRESULT wheel(UINT message, WPARAM wParam, LPARAM lParam);
    RECT pageRect(std::size_t index) const;
    RECT pageBody(std::size_t index) const;
    RECT paperBody(RECT sheet) const;
    std::optional<std::size_t> pageUnder(POINT point) const;
    std::optional<std::size_t> textUnder(POINT point) const;
    RECT statusButton() const;
    RECT zoomTrack() const;
    RECT zoomReset() const;
    RECT zoomStep(bool increase) const;
    void changeZoom(int zoom, bool persist = true, std::optional<POINT> pointer = std::nullopt);
    void stepZoom(int steps, std::optional<POINT> pointer = std::nullopt);
    POINT caretAt(Offset source, std::optional<std::size_t> affinity = std::nullopt) const;
    void resetCaretBlink();
    void scrollSelection();
    struct PageHit { Offset offset; std::size_t row; };
    PageHit offsetAt(POINT point, std::size_t page) const;
    void extendPageSelection(POINT point);
    int measureGlyph(HDC dc, std::wstring_view glyph) const;
    std::vector<int> textPositions(std::wstring_view line, HDC target = nullptr) const;
    std::vector<int> textPositions(std::wstring_view line, HDC target, double zoom) const;
    int marginOffset() const;
    int plainTextOrigin() const;
    int plainTop() const;
    RECT plainBody() const;
    std::size_t plainLineAt(Offset display) const;
    std::size_t lineAtY(int y, int top, std::size_t count) const;
    RECT marginGrip() const;
    RECT wrapGrip() const;
    int wrapCell() const;
    int wrapColumns() const;
    int storedWrapColumns() const;
    int storedWrapWidth() const;
    int plainWrapWidth() const;
    int wrapGuideEdge() const;
    int wrapTextEdge() const;
    std::vector<WrappedLine> plainWrappedRows(std::wstring_view text, std::span<const Range> lines) const;
    bool wrapSnapped() const;
    void openWrapMenu(POINT point);
    void applyWrapCommand(UINT command);
    void transformText(Action action, std::optional<Range> section = {});
    bool selectionContainsParagraphBreak() const;
    void moveWrapGrip(POINT point);
    PlainLayout makePlainLayout(std::wstring_view text, std::span<const Range> lines) const;
    const PlainLayout& visiblePlain() const;
    const std::vector<Page>& visiblePages() const;
    struct VisualRow {
        Range text;
        std::size_t page, row;
    };
    std::size_t gridRowCount() const;
    std::size_t gridRowNumber(std::size_t page, std::size_t row) const;
    VisualRow gridRow(std::size_t line) const;
    GridPoint gridAt(Offset source, bool affinity = true) const;
    GridPoint gridHit(POINT point) const;
    GridPoint navigateGrid(GridPoint point, UINT key, bool structural) const;
    void revealGrid(GridPoint point);
    void moveOverwriteCaret(GridPoint point);
    static bool gridNavigationKey(UINT key);
    Offset gridOffset(GridPoint point) const;
    std::vector<Range> selectionRanges() const;
    std::vector<ParagraphFragment> workflowFragments() const;
    bool hasSelection() const;
    void clearMultipleSelection();
    void setMultipleSelection(Range active);
    void beginRectangle(GridPoint point, bool additive);
    void setRectangle(GridPoint point, bool moveAnchor = false);
    bool rectangleKey(UINT key, unsigned modifiers);
    void finishRectangle();
    bool rectangleActive() const;
    std::optional<GridBox> selectedBox() const;
    std::vector<Offset> rectangleBreaks() const;
    void retainSelectionForClick();
    POINT gridScreen(GridPoint point) const;
    void drawRectangleShade(HDC dc, std::size_t row, int x, int y, int height) const;
    void drawVirtualRectangle(HDC dc) const;
    bool selectParagraphOnThirdClick(POINT point);
    void indent(bool increase);
    enum class TextEntry { literal, typed, newline };
    void replaceSelected(std::wstring_view text, TextEntry entry = TextEntry::literal);
    void insertLineBreak(bool soft);
    void typeText(std::wstring_view inserted, bool consecutive);
    Range preserveInlineTab(Range range, std::wstring_view inserted) const;
    GridCopy copySelection(std::span<const Range> ranges, bool includeRectangles = true) const;
    bool writeGridClipboard(const GridCopy& copy, bool requireGrid = false);
    bool writeSelectionClipboard(std::span<const Range> ranges, bool includeRectangles = true);
    void applyGridEdit(Snapshot snapshot, bool remapFolds = true, std::optional<HistoryView> before = {}, bool showCaret = true);
    void startPlacement();
    void tryPlacementClipboard();
    void cancelPlacementClipboard();
    void startCutPlacement(std::optional<Range> section = {});
    void beginPlacement();
    void releasePlacementInput();
    void refreshWorkspaceCursor();
    void abandonDestination(bool copy);
    void eraseSelectionCells(std::vector<Range> ranges);
    std::vector<WrappedLine> placementRows();
    PlacementAnchor placementAnchor(GridOrigin point) const;
    GridOrigin placementOrigin(PlacementAnchor anchor) const;
    void updatePlacementLayout(bool refresh = false);
    void composePlacement();
    int placementColumnLimit() const;
    void refreshPlacement();
    void movePlacement(GridOrigin position, bool reveal = false);
    GridOrigin placementHit(POINT point) const;
    POINT placementScreen(GridOrigin point) const;
    void openPlacementMenu(POINT point);
    bool placementPress(POINT point);
    bool placementRelease(POINT point);
    void placementDrag(POINT point);
    struct PlacementSlice {
        RECT bounds, solid;
        Offset gridRow{};
        LONG textLeft{};
    };
    std::vector<PlacementSlice> placementSlices() const;
    bool placementContains(POINT point) const;
    void drawPlacement(HDC dc) const;
    bool resolvePlacement();
    bool finishPlacement(bool apply);
    void openWorkspaceMenu(POINT point);
    std::size_t pageAt(Offset offset) const;
    std::vector<Page> makePages(std::wstring_view text) const;
    const std::vector<Page>& printedPages();

    enum class ToolField : std::size_t { query, replacement, symbolFilter, count };
    enum class ToolPart { none, button, handle, panel, pin, retract, previous, all, next, matchCase,
                          expandReplace, replaceOne, replaceAll, clearFilter, grid, gridScroll, query,
                          replacement, filterField, symbolTags, symbolTagList, symbolPreview, debugOptions, debugLog, columnScroll, count };
    struct ToolBox { bool open{}, pinned{true}; };
    struct ToolLayout {
        double scale{1.0};
        int unit(int size) const;
        int railStart{}, railTravel{};
        RECT handle{}, handleHit{}, panelViewport{}, debugLog{};
        Scrollbar columnScroll{};
        std::array<RECT, toolCount> buttons{}, buttonHits{}, panels{};
        std::array<std::array<RECT, static_cast<std::size_t>(ToolPart::count)>, toolCount> controls{};
        std::array<RECT, static_cast<std::size_t>(ToolField::count)> fields{};
        RECT findStatus{}, symbolName{};
    };
    struct ToolHit { Tool tool{Tool::find}; ToolPart part{ToolPart::none}; };
    struct Symbol { char32_t code; std::wstring name; };
    std::array<ToolBox, toolCount> tools_{};
    std::array<HWND, static_cast<std::size_t>(ToolField::count)> toolInputs_{};
    HWND toolTips_{}, debugLog_{};
    std::wstring debugLogText_;
    RECT debugEditRect_{};
    std::optional<SectionKey> debugSection_;
    std::size_t debugRevision_{};
    void refreshDebugLog(const ToolLayout& layout);
    void debugOptions(RECT box);
    static LRESULT CALLBACK toolEditProc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    std::array<std::wstring, static_cast<std::size_t>(ToolField::count)> toolText_{};
    std::optional<ToolField> activeToolInput_;
    Paint::Buffer toolBuffer_;
    std::optional<POINT> toolbarPointer_;
    bool replaceExpanded_{}, matchCase_{}, symbolsLoaded_{};
    std::wstring findStatus_;
    std::vector<Symbol> symbols_;
    std::vector<std::size_t> favoriteSymbols_, favoriteMatches_, symbolMatches_;
    std::optional<std::size_t> symbolPreview_;
    int symbolTop_{}, symbolWheel_{};
    bool symbolScrollGrab_{};
    struct ToolbarGrab { POINT origin; int anchor{}; bool moved{}; };
    std::optional<ToolbarGrab> toolbarGrab_;
    std::optional<int> panelScrollGrab_;
    int panelScroll_{};
    RECT panelClip(const ToolLayout& layout, RECT box) const;
    void setPanelScroll(int value);
    void movePanelScroll(POINT point);
    void placeToolEdit(HWND input, RECT box, const ToolLayout& layout) const;
    struct SymbolPress { std::size_t item; POINT origin; bool preview; };
    std::optional<SymbolPress> symbolPress_;
    HWND symbolInsertionTarget_{};
    void updateToolFonts(const ToolLayout& layout);
    bool toolbarMove(POINT point);
    bool toolbarRelease(POINT point);
    bool toolbarDoubleClick(POINT point);
    bool toolbarContextMenu(POINT point);
    std::optional<ToolField> toolFieldAt(POINT point) const;
    void insertIntoToolField(ToolField field, std::wstring_view text, std::optional<POINT> drop = {});
    void dragSymbol(std::size_t item);
    void dragUnicodeText(std::wstring text);
    double panelFade(Tool tool, RECT bounds, POINT pointer) const;

    ToolLayout toolbarLayout() const;
    RECT toolControl(const ToolLayout& layout, Tool tool, ToolPart part) const;
    ToolHit toolHit(POINT point) const;
    void openTool(Tool tool, bool replace = false);
    void closeTool(Tool tool);
    void drawToolbar(HDC dc);
    void drawToolPanel(HDC dc, const ToolLayout& layout, Tool tool, POINT pointer);
    void drawToolGlyph(HDC dc, RECT bounds, ToolPart part, Tool tool, COLORREF ink) const;
    void refreshToolbar();
    void toolbarTick();
    void updateToolbarPointer();
    std::optional<POINT> toolbarPointer() const;
    bool toolbarPress(POINT point);
    bool toolbarWheel(WPARAM wParam, LPARAM lParam);
    void focusToolInput(ToolField field);
    void releaseToolInput(bool returnFocus);
    bool toolInputMessage(UINT message, WPARAM wParam, LPARAM lParam, LRESULT& result);
    bool toolKey(HWND window, UINT key, unsigned modifiers);
    void findCommand(ToolPart command, bool keepFocus = false);
    void drawSymbolGrid(HDC dc, const ToolLayout& layout, POINT pointer);
    void loadSymbols();
    void filterSymbols();
    struct SymbolTags { std::vector<std::size_t> matches; int active{}, first{}; };
    std::optional<SymbolTags> symbolTags_;
    std::wstring symbolTooltip_;
    void suggestSymbolTags(bool all);
    void acceptSymbolTag(std::size_t tag);
    bool symbolTagKey(UINT key, unsigned modifiers);
    RECT symbolTagBounds(const ToolLayout& layout) const;
    void drawSymbolTags(HDC dc, const ToolLayout& layout, POINT pointer);
    void refreshSymbolTooltip(const ToolLayout& layout);
    std::wstring symbolDescription(const ToolLayout& layout, POINT point) const;
    std::optional<std::size_t> symbolAt(const ToolLayout& layout, POINT point) const;
    std::optional<std::size_t> symbolGridItem(int row, int column, int columns) const;
    int symbolRowCount(int columns) const;
    int symbolColumns(const ToolLayout& layout) const;
    int symbolScrollLimit(const ToolLayout& layout) const;
    void scrollSymbolsToPointer(POINT point);
    void insertSymbol(std::size_t item);

    void renderHeader();
    void renderStatus();
    void renderWorkspace();
    void drawPage(HDC dc, std::size_t index, const Page& page);
    struct FoldPageCount { POINT origin; std::wstring text; };
    void drawPlainPageBreaks(HDC dc, std::vector<FoldPageCount>& counts);
    std::optional<SectionKey> drawFoldBlocks(HDC dc, const RECT& body, const Page* page,
                                            std::optional<POINT> hit = {}) const;
    COLORREF foldBlockColor() const;
    std::optional<SectionKey> foldBlockAt(POINT point) const;
    void drawDragBlocks(HDC dc);
    std::vector<RECT> dragBlockBounds(const Projection& view, const std::vector<CanvasRow>& rows,
                                     const std::vector<Page>& pages, const Spread& spread, std::span<const Range> held) const;
    void drawRows(HDC dc, const RECT& body, std::size_t count, const Page* page);
    RECT caretBox() const;
    void drawProjectedRow(HDC dc, const Projection& view, Range row, int x, int y, int pitch,
                          std::span<const Range> selected = {}, bool hyphen = false,
                          std::optional<COLORREF> selectionColor = {}) const;
    void repaintGutter();
    void drawHandles(HDC dc, std::span<const FoldPageCount> counts);
    void drawDrag(HDC dc, bool floating);
    void repaintHandles();
    void refreshProjection();
    void invalidateFolds();
    Projection makeProjection(std::wstring_view text, const std::vector<Range>& folds,
                              const std::vector<Page>* printed = nullptr) const;
    std::vector<Range> apparentRows(std::wstring_view text, const std::vector<Page>* printed = nullptr) const;
    std::optional<SectionKey> foldMarkerAt(POINT point) const;
    std::vector<Range> foldedSections() const;
    std::optional<Range> sectionRange(SectionKey key) const;
    void shiftFolds(Range replaced, Offset inserted);
    std::optional<SectionKey> foldedKey(const Projection::Fold& fold) const;
    std::optional<SectionKey> foldedKey(Range section) const;
    void openFoldMenu(POINT point);
    std::optional<SectionKey> outerFoldAt(Offset source) const;
    void toggleFoldAt(SectionKey key);
    bool canFold(Range section) const;
    struct Handle { std::size_t paragraph, page; bool higher; RECT icon; };
    SectionKey handleKey(const Handle& handle) const;
    void clearSectionCycle();
    std::optional<SectionKey> parentSection(std::size_t paragraph) const;
    struct HandleClick { SectionKey key; bool higher, ctrl, shift, alt; };
    std::optional<HandleClick> pendingHandleClick_;
    void finishHandleClick(bool select);
    void selectHandle(SectionKey key, bool higher, bool ctrl = false, bool shift = false, bool alt = false);
    std::vector<Handle> visibleHandles() const;
    RECT handleHighlight(Range section, std::size_t page, bool higher) const;
    HeaderPart headerPart(POINT point) const;
    RECT headerButton(HeaderPart part) const;
    void openMenu();
    void openWindowMenu(POINT point);
    void openWindowsMenu();
    RECT headerFilename() const;
    std::wstring filenameLabel() const;
    HMENU createMenu(HBRUSH brush) const;
    void addMenuItem(HMENU menu, UINT id, const wchar_t* name, bool enabled = true, bool checked = false, HMENU child = nullptr) const;
    void measureMenu(MEASUREITEMSTRUCT& item) const;
    void drawMenu(const DRAWITEMSTRUCT& item) const;
    void headerCommand(HeaderPart part);
    void animateBar(bool bottom);
    void positionChrome();
    void paintChrome();
    void positionBar(HWND bar, int height, bool bottom, bool autoHide, const BarAnimation& animation);
    void updateBar(BarAnimation& animation, bool active, bool heldOpen, double proximity, ULONGLONG now);
    void setCleanMode(bool enabled);
    void refreshChrome();
    void toggleMaximize();
    void fitMaximizedWindow(bool raise = false);

    void reset(std::wstring text = {}, std::filesystem::path file = {}, TextFormat format = {}, std::vector<Page> printed = {});
    void openFile(const std::filesystem::path& file);
    bool save(bool chooseFile);
    bool confirmClose();
    bool run(Action action);
    bool shortcut(UINT key);
    void switchView();
    void moveCurrent(int step, bool fromDialog = false);
    void commitMove(MovePreview move, std::span<const ParagraphFragment> pieces = {});
    void print(bool exportPdf);
    void copy(bool cut, std::optional<Range> section = std::nullopt);
    void paste(std::optional<Range> section = std::nullopt, bool oneLine = false);

    Range editSelection() const;
    void captureSelection();
    void applyEdit(bool fromComposition = false);
    std::wstring editText() const;
    Offset inputToDisplay(Offset offset) const;
    void syncInput(Range display, Offset caret);
    void setEditText(std::wstring_view text);
    void synchronize(bool showCaret = true, std::optional<std::size_t> preferredPage = std::nullopt,
                     std::optional<std::size_t> preferredRow = std::nullopt);
    void positionComposition();
    void select(Range range, bool showCaret = true);
    void selectText(Range range);
    void replace(Range span, std::wstring_view text, bool consecutive = false, std::optional<std::size_t> preferredPage = std::nullopt);
    Range overtypeSpan(Range span, std::wstring_view inserted) const;
    bool pageKey(UINT key, unsigned modifiers);
    void clickPage(POINT point, WPARAM buttons = 0);

    RECT gutter(std::size_t page, bool higher) const;
    std::optional<Handle> handleAt(POINT point, const std::vector<Handle>& handles) const;
    std::optional<Handle> handleAt(POINT point) const;
    void beginDrag(const Handle& handle, POINT point, WPARAM buttons);
    void dragTo(POINT point);
    void startDragAnimation();
    void retargetDrag(std::size_t destination);
    void rebuildDrag(bool compact);
    bool refreshDragModifiers();
    void completeDrag();
    std::vector<CanvasRow> canvasRows(std::wstring_view source, const Projection& projection,
                                     const std::vector<Page>& pages, const Spread& spread) const;
    POINT rowPoint(const std::vector<CanvasRow>& rows, Offset offset) const;
    std::vector<Range> dragSections(const MovePreview* move) const;
    double dragProgress() const;
    void dragTick();
    void finishDrag(bool commit);
};

} // namespace slate
