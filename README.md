# CleanSlate

CleanSlate is a native Windows plain-text editor. The C++ application uses Win32 and the Rich Edit control included with Windows. The x64 release is a single executable for Windows 10 and 11.

## Run

Open `CleanSlate.exe` or pass it a text file on the command line.

```powershell
.\CleanSlate.exe "C:\Notes\draft.txt"
```

The title bar contains the app menu, theme toggle, pin, minimize, maximize, and close. Right-click it for window controls and **Use system theme**. That mode follows the Windows app theme until you choose a manual theme. Drag any window edge or corner to resize in windowed mode.

Double-click the title bar to maximize or restore the window. Maximizing enters **Clean mode** by default. You can also toggle it from the title-bar context menu at any window size. Settings controls which bars hide, whether maximizing enables Clean mode, and whether Clean mode starts on launch. The workspace keeps its alignment as the bars appear and disappear.

The default gradual fade reveals each auto-hidden bar as the pointer approaches it and reaches full configured opacity within the nearest third of the activation radius. Each bar starts its own hide delay when the pointer leaves its activation area. The delay defaults to 0.6 seconds and fades last 0.31 seconds. Settings also offers a slide animation and UI opacity. The document remains visible through translucent bars. **Interface fade-in radius** defaults to 160 and also controls how far from a handle the pointer makes it appear. Press **Esc** to restore a maximized window or leave Clean mode in a regular window. When pinned, minimize rolls the window up to its title bar. Minimize it again or click the pin to expand it. **Alt+F9** also works. **F10** and **Alt+Space** open the app menu.

CleanSlate saves modified preferences in `CleanSlate.ini` next to the executable. Keep it in a writable folder if you want to retain preferences between launches. Courier New is the preferred font, with Consolas, Lucida Console, Cascadia Mono, Liberation Mono, and Courier as fallbacks.

## Edit, arrange, and print

- **Plain** shows the text as typed. **Paged** shows editable Letter pages with one-inch margins. Switch views in the status bar or press **Ctrl+Shift+P**. Scrollbar thumbs match the active theme and appear when the document extends beyond the view. Print and Export PDF use the same pagination. PDF export uses the **Microsoft Print to PDF** printer included with Windows when that feature is enabled. The status bar shows progress while opening, saving, printing, or exporting. The busy symbol is part of the Windows pointer. Its size, rotation period, and offsets are configurable in Settings. A PDF replaces the destination once the printer finishes writing it.
- Blank lines separate paragraphs. Whitespace-only lines count as blank. Open **Settings → Document behavior → Structure analysis** to choose **Balanced**, **Blank lines**, or **Headings**. Use **Add** to save the active rules under a new name. You can rename or remove any preset. Editing a factor switches to **(custom)**, and the active rules are saved independently of the preset list. Each enabled factor contributes its value times its multiplier. The score is divided by **Hierarchy order size** and rounded down. The optional cap limits the functional order used by section handles.
- By default the score uses preceding blank lines, the minimum number of indentation characters shared by the paragraph's nonblank lines, and the first nonblank line's uppercase ratio and word count. The uppercase ratio uses cased letters. The defaults are 66% uppercase, eight words, and a three-point first-paragraph bonus. A section extends to the next paragraph of equal or higher order.
- Triple-click text or click its paragraph handle to select it. Repeated single clicks add following paragraphs. **Alt+click** removes the most recently added paragraph, **Ctrl+click** toggles a paragraph, and **Shift+click** extends the selection. Higher-order handles select sections and include their leading separators. Hovering over a handle previews an off-screen scope on the vertical scrollbar.
- Double-click a handle to fold a scope with more than three displayed lines. Click the dots to expand it. The fold keeps the opening line and the tail of the last paragraph. Enable **Additional info for hidden sections** in **Workflow** to see a count. Resizing the wrap width reopens folds that no longer qualify. Short section headings stay visible with the first line of the body. Typing in a fold opens it first. Print and PDF use the full text.
- Drag any handle in a selection to move its paragraphs together. Paragraph drops before or after a longer separator inherit the destination's blank lines. Section drags carry the source separator and drop after a preceding paragraph. **Shift** temporarily compacts groups during a drag. Sections also compact when they exceed 60% of the workspace height by default. Change that threshold in **Workflow**. **Esc** cancels the drag. **Ctrl+Shift+Up/Down** moves the last or first selected section toward its neighbor. Once adjacent, selected paragraphs move together.
- **Combine partial paragraphs** joins compatible partial selection pieces during paragraph moves, Cut, and Copy. **Smart in-line merger** cleans the whitespace at the join. Rectangular selections stay separate paragraph blocks in a mixed selection.
- **Tab** adds a tab at the selection start on each touched line, including partially selected lines. **Shift+Tab** removes one tab immediately before or at that position. Drag a selection with **Ctrl** held to add a separate range. Hold **Alt** and use the arrows, **Home**, **End**, **PgUp**, or **PgDn** to draw a rectangle across displayed rows, including wrapped continuations. Hold **Shift** as well to move the starting corner. The box caret can cross empty cells while you hold Alt. Use **Ctrl+Alt** to add the rectangle to an existing selection. **Alt+drag** also draws a rectangle, with the box caret hidden during the drag.
- Copy and Cut put the selected characters on the Windows clipboard. Rectangular selections preserve line breaks. CleanSlate also stores the positions of partially selected and disjoint text in the same clipboard item, so a second running instance can place it with the original spacing.
- **Paste inline** (**Ctrl+Shift+V**) joins clipboard lines with single spaces and trims whitespace at the joins and ends.
- **Paste & Place** (**Ctrl+Alt+V**) previews the clipboard grid at the caret. The grid follows displayed rows in both views, with four-column tab stops. Right-click inside the outline to choose **Fill** (writes nonbreaking spaces into grid gaps), **Overlap** (leaves gaps transparent), or **Obscure** (places content into empty cells and spaces). Drag the outline or use the arrow keys to move it. Cells before the first row or column, or past the wrap limit, are clipped and appear faint. The preview temporarily extends past the end of the document when needed.
- Soft-wrapped targets have a distinct tint. If applying would affect a wrap, **Yes** preserves the preview's line breaks, **No** applies the grid and lets the text reflow, and **Cancel** keeps the grid open. Switch between **Plain** and **Paged** while the grid is open to keep working without applying it.
- **Place** (**Ctrl+Alt+X**) lifts selected characters into an **Overlap** grid at their displayed position. Tabs, spaces, and gaps stay in place. Press **Enter**, click outside, or choose **Apply** to commit. The placed cells stay selected. **Esc** restores the original text and selection.
- While placing, **Ctrl+X** copies the grid to the Windows text clipboard and CleanSlate's grid format, then discards the destination. **Delete** and **Backspace** discard the destination without copying. A lifted selection leaves nonbreaking spaces in its original cells. **Alt+Delete** and **Alt+Backspace** clear selected cells the same way without opening a preview.
- Drag selected text to any text position. Press **Ctrl** after the drag starts to copy it. CleanSlate also accepts plain text dragged from other programs. Press **Insert** to toggle overtype mode, which shows an outlined caret over the next character. Move past the end of a row in overtype mode to type into an empty cell. CleanSlate fills in the spaces and line breaks when you edit there.
- Enable **Wrap lines in Plain view** in Settings to show a draggable, grid-aligned wrap guide. The guide sits one paragraph-gutter width past the line-break position, which starts at the Paged view’s text width. Right-click it to pick **Adjust to workspace**, **Always snap**, or **Never snap**. The default **Adjust to workspace** uses the saved width whenever it fits. Drag a snapped guide to change its right offset, subject to **Wrap guide right padding** in Settings. Wrapping prefers spaces and can display a hyphen when splitting a word.
- **Liquify** joins selected text or a paragraph into one line using the same spacing rules as **Paste inline**. **Bake in wrapping** inserts the displayed soft breaks and hyphens into a selection. **Liquify paragraphs** flattens each selected paragraph separately and appears when the selection includes a paragraph break. The app menu’s **Tools** submenu offers **Liquify all paragraphs**, **Bake in all wrapping**, and **Rewrap all paragraphs**, which does both in one undoable edit. Liquifying by paragraph keeps the separators and shared indentation.
- Drag the vertical grip near the left edge in Plain view to add a margin of up to one third of the window. **Ctrl+wheel**, the status-bar zoom controls, and **Ctrl+] / Ctrl+[** keep the caret in place when the scroll bounds allow. Zoom preserves the active wrap column. Zoom steps snap at 100%. Click the percentage or press **Ctrl+0** to reset to 100%. Paged view shows two columns when two full sheets fit, or four at 25% when space allows. Adjust **Page spread side padding** in Settings.
- **Shift+Enter** inserts a newline followed by one space. **Ctrl+Alt+-** inserts an em dash, **Ctrl+Alt+Shift+-** inserts an en dash, and **Ctrl+Shift+Space** inserts a nonbreaking space. Modify editing shortcuts through Settings.
- The status bar can show character, word, line, paragraph, and page counts. Checked counters are always visible, shaded counters show for selections, and unchecked counters are hidden. The optional edited-paragraph count includes moved paragraphs and disappears at zero.
- **Open new window** starts a separate editor window. **Revert to last save** restores the last saved text after confirmation. Undo and redo cover selection changes and folding as well as text edits.
- New files use UTF-8 and CRLF. Existing UTF-8 and BOM-marked UTF-16 files retain their encoding and first newline style. Saving a file with mixed line endings standardizes them to that style.

## Build and test

On Windows, install CMake and Visual Studio 2022 with the Desktop development with C++ workload. Run the following in a terminal from the project directory.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The standalone executable is `build\Release\CleanSlate.exe`. CMake also supports MinGW-w64. On other platforms, CMake builds the document model and its tests without Windows SDK dependencies.

`src/document.hpp` exposes the live document model. `Document::structure()` returns the ordered paragraph and boundary ranges and `Structure::groups(level)` returns collections by separator level. `Structure::scores` exposes the weight, raw order, and functional order for each paragraph when analysis is configured. Ranges use UTF-16 offsets on Windows with exclusive ends. `Document::revision()` changes on edits, including undo and redo. A move preview leaves the document and its revision untouched until drop.

## GitHub releases

Download the Windows x64 ZIP from [the latest GitHub release](https://github.com/KwyjiboCorp/CleanSlate/releases/latest). Extract it and open `CleanSlate.exe`.

GitHub Actions builds and tests the Windows executable for pull requests and pushes to `main`. To publish a release, push a tag matching the version in `CMakeLists.txt`, such as `v0.5.2`. A successful tagged build publishes the ZIP and its SHA-256 checksum on the Releases page.
