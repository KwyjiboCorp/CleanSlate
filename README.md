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
- Two consecutive newlines start another paragraph. Three start a collection of paragraphs, four start a higher collection, and longer runs continue the hierarchy. A stronger boundary also ends each lower level. The text before the first separator belongs to the first group at that level. Tab-only lines count as blank. The minimum number of leading tabs shared by every nonempty line raises the paragraph or collection’s order. A second-order collection with one shared tab can move at third-order boundaries. Leading and trailing blank lines remain at the document edges.
- Triple-click text to select its paragraph. The handle nearest the text also selects a paragraph. A second handle appears to its left for a higher-level section, including paragraphs promoted by shared indentation. Clicking the section handle selects the highest available level first. Further single clicks step through the distinct local collections and paragraph scope, then return to the highest. The current level appears in the status bar and resets when you use a different handle or change the text selection.
- Handles appear beside the first unobstructed line of their paragraph on each visible sheet. At small zoom levels you can grab the highlighted gutter as well as the handle. In Plain view, section handles sit left of the adjustable margin line. Enable **Always show paragraph and section handles** in Settings to keep them visible.
- Double-click either handle to collapse or expand its current paragraph or section. Its right-click menu offers **Hide** or **Show**, **Copy**, **Cut**, **Paste**, and **Delete** for that scope. A collapsed section keeps its opening line and an italic marker. In Paged view, affected sheets get shorter or disappear while the unfolded text keeps its original printed page. Print and PDF include the full document.
- Drag a handle to select and move its paragraph or section across the document. Drops keep lower-order collections together. Hold **Ctrl** to drop at any paragraph boundary, or **Shift** to temporarily collapse groups for easier navigation. The dragged section floats over the canvas while a gap shows the drop location. Paged view also shows the sheet heights at the proposed destination. Release to drop or right-click or press **Esc** to snap back. **Ctrl+Shift+Up/Down** moves the selected paragraphs or sections, including partially selected ones. **Move Structure** lets you choose a level explicitly. Moves preserve the lengths of the separators between destination slots and retain all internal boundaries in the moved group.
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
- Drag the vertical grip near the left edge in Plain view to add a margin of up to one third of the window. **Ctrl+wheel** zooms around the pointer. The status-bar slider, **+** and **−** buttons, and **Ctrl+] / Ctrl+[** zoom around the caret. Zoom steps snap at 100%. Click the percentage or press **Ctrl+0** to reset to 100%. Paged view shows two columns when two full sheets fit, or four at 25% when space allows. Adjust **Page spread side padding** in Settings.
- **Shift+Enter** inserts a newline followed by one space, which keeps the blank-looking line from becoming a structural separator. **Ctrl+Alt+-** inserts an em dash, **Ctrl+Alt+Shift+-** inserts an en dash, and **Ctrl+Shift+Space** inserts a nonbreaking space. Modify editing shortcuts through Settings.
- The vertical scrollbar marks the selected range. The status bar counts selected characters, whitespace-separated words, logical lines, paragraphs, and printed pages touched. Each count can be turned off in Settings.
- New files use UTF-8 and CRLF. Existing UTF-8 and BOM-marked UTF-16 files retain their encoding and first newline style. Saving a file with mixed line endings standardizes them to that style.

## Build and test

On Windows, install CMake and Visual Studio 2022 with the Desktop development with C++ workload. Run the following in a terminal from the project directory.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

The standalone executable is `build\Release\CleanSlate.exe`. CMake also supports MinGW-w64. On other platforms, CMake builds the document model and its tests without Windows SDK dependencies.

`src/document.hpp` exposes the live document model. `Document::structure()` returns the ordered paragraph and boundary ranges and `Structure::groups(level)` returns collections by separator level. `Structure::sectionOrder(key)` includes shared indentation. Ranges use UTF-16 offsets on Windows with exclusive ends. `Document::revision()` changes on edits, including undo and redo. A move preview leaves the document and its revision untouched until drop.

## GitHub releases

Download the Windows x64 ZIP from [the latest GitHub release](https://github.com/KwyjiboCorp/CleanSlate/releases/latest). Extract it and open `CleanSlate.exe`.

GitHub Actions builds and tests the Windows executable for pull requests and pushes to `main`. To publish a release, push a tag matching the version in `CMakeLists.txt`, such as `v0.5.2`. A successful tagged build publishes the ZIP and its SHA-256 checksum on the Releases page.
