<p align="right">
  <a href="README-zh-CN.md">简体中文</a> | <b>English</b>
</p>

# foo_modernplaylist

<p align="center">
  <!-- 徽章组：版本 | 下载 | 支持 -->
  <a href="https://github.com/jame25/foo_modernplaylist/releases"><img src="https://img.shields.io/github/v/release/jame25/foo_modernplaylist?style=flat-square&label=Release&color=blue" alt="Latest Version"></a>
  <a href="https://github.com/jame25/foo_modernplaylist/releases"><img src="https://img.shields.io/github/downloads/jame25/foo_modernplaylist/total?style=flat-square&label=Downloads&color=success" alt="Total Downloads"></a>
  <a href="https://ko-fi.com/Jame25"><img src="https://img.shields.io/badge/Support%20me%20on-Ko--fi-FF5E5B?style=flat-square&logo=kofi&logoColor=white" alt="Support me on Ko-fi"></a>
</p>

**Modern Playlist** is a high-performance, native Windows playlist component for foobar2000 featuring smooth Direct2D/DirectWrite rendering, configurable columns with independent grouped/ungrouped views and width locking, album grouping with configurable two- or three-line headers, asynchronous artwork with persistent disk caching, interactive rating and mood tags, customizable cover backgrounds, instant search with click-to-search mode and history, full drag-and-drop, Square/Rounded corner styles, a docked or thin overlay scrollbar, and an integrated Excel-style playlist manager with playlist locking and a status bar.

The same DLL provides a native **Default User Interface (DUI)** element and a **Columns UI (CUI)** panel; no JavaScript panel host is required. foobar2000 continues to own playlists, metadata, playback, the queue, locks, and undo history.

---

## Contents

- [Requirements and Installation](#requirements-and-installation)
- [Adding the Panel](#adding-the-panel)
  - [Default UI](#default-ui)
  - [Columns UI](#columns-ui)
  - [Enabling and Placing Built-in Tabs](#enabling-and-placing-built-in-tabs)
- [Features Overview](#features-overview)
- [Panel Settings](#panel-settings)
  - [Apply, Reset, Import and Export](#apply-reset-import-and-export)
  - [General](#general)
  - [Playlist Manager Settings](#playlist-manager-settings)
  - [Search Settings](#search-settings)
  - [Advanced & Help](#advanced--help)
- [Playlist Manager and Status Bar](#playlist-manager-and-status-bar)
  - [Tab Appearance](#tab-appearance)
  - [Tab Navigation and Management](#tab-navigation-and-management)
  - [Locking Playlists](#locking-playlists)
  - [Status Bar and Playlist Sorting](#status-bar-and-playlist-sorting)
  - [Autoplaylists](#autoplaylists)
  - [Special Playlists](#special-playlists)
- [Columns and Appearance](#columns-and-appearance)
  - [Built-in Column Catalog](#built-in-column-catalog)
  - [Column Editor and Title Formatting](#column-editor-and-title-formatting)
  - [Sorting, Column Locking, and Resizing](#sorting-column-locking-and-resizing)
  - [Coloring, Emoji, and Display Variables](#coloring-emoji-and-display-variables)
- [Interactive Special Columns](#interactive-special-columns)
  - [Playback and Queue State](#playback-and-queue-state)
  - [Mood Tagging](#mood-tagging)
  - [Star Ratings](#star-ratings)
- [Album Groups and Artwork](#album-groups-and-artwork)
  - [Grouping Patterns and Display](#grouping-patterns-and-display)
  - [Artwork Thumbnails and Placeholders](#artwork-thumbnails-and-placeholders)
  - [Auto-Collapse and Playlist Filters](#auto-collapse-and-playlist-filters)
- [Cover Background and Transparency](#cover-background-and-transparency)
  - [Background Sources](#background-sources)
  - [Appearance and Blending](#appearance-and-blending)
- [Search and Quick Locating](#search-and-quick-locating)
  - [Search Bar, Compact Mode, and Scopes](#search-bar-compact-mode-and-scopes)
  - [Search History](#search-history)
  - [View and Sort Buttons](#view-and-sort-buttons)
  - [Search Mode (Click-to-Search)](#search-mode-click-to-search)
  - [Text Highlighting](#text-highlighting)
  - [Prefix Typing Search (Type-to-Locate)](#prefix-typing-search-type-to-locate)
- [Drag and Drop](#drag-and-drop)
- [Custom Vertical Scrollbar and Scroll Memory](#custom-vertical-scrollbar-and-scroll-memory)
  - [Default and Thin Overlay Styles](#default-and-thin-overlay-styles)
  - [Interaction and Shortcuts](#interaction-and-shortcuts)
  - [Remembered Scroll Positions](#remembered-scroll-positions)
- [Hover Tooltips and Row Appearance](#hover-tooltips-and-row-appearance)
  - [Hover Tooltips](#hover-tooltips)
  - [Row Appearance and Corner Style](#row-appearance-and-corner-style)
- [Track Operations and Context Menus](#track-operations-and-context-menus)
- [Keyboard Shortcuts and Gestures](#keyboard-shortcuts-and-gestures)
- [Building and Validation](#building-and-validation)
- [Credits](#credits)

---

## Requirements and Installation

- **foobar2000 2.0 or newer for Windows.** The component relies on playlist GUIDs for persistent playlist tracking across reorders, renames, and restarts.
- **x64 or Win32**, matching your foobar2000 installation architecture.
- **Default UI or Columns UI.** Columns UI is optional; Default UI requires no additional components.

### Installation

1. Download the `foo_modernplaylist.fb2k-component` package.
2. In foobar2000, navigate to **File → Preferences → Components**.
3. Click **Install…**, select the `.fb2k-component` file, click **Apply**, and restart foobar2000.
4. Verify that **Modern Playlist** appears in your installed components list.

The component adds no page to foobar2000's Preferences, though its track context-menu entries (`Modern Playlist: View`, `Show playback queue`, `Play`, `Selection`, `Sort`, `Copy`, `Cut`, and `Paste`) are registered natively in **Preferences → Display → Context Menu** so individual items can be shown or hidden (unchecked items remain accessible via `Shift`+right-click). Every panel's settings live in its own **[Panel Settings](#panel-settings)** dialog.

---

## Adding the Panel

### Default UI

1. Select **View → Layout → Enable layout editing mode**.
2. Right-click the element you wish to replace (or add a new container) and choose **Playlist renderers → Modern Playlist**.
3. Click **View → Layout → Enable layout editing mode** again to exit editing mode.

> [!NOTE]
> **Layout Editing Mode & Scratchbox Integration:** While Default UI's layout editing mode is active (including inside Default UI's **Scratchbox**), right-clicking anywhere within Modern Playlist opens Default UI's standard UI-element editing menu (`Replace / Cut / Copy / Paste UI Element`) with Modern Playlist's own context menu appended below a separator—matching the area under the pointer (the playlist tab menu on the tab strip, or the column/panel configuration menu elsewhere)—so you can configure columns, groups, view options, and **Panel Settings** directly while designing layouts. Right-clicking a track in this mode leaves its selection unchanged. Keyboard context-menu requests open the same combined menu. Exiting layout editing mode immediately restores Modern Playlist's standalone menus and the search box's native text-editing menu.

The panel inherits Default UI's playlist fonts, tab fonts, and colors, and follows light and dark mode changes immediately.

### Columns UI

1. Open **File → Preferences → Display → Columns UI → Layout**.
2. Insert **Playlist views → Modern Playlist** into your desired splitter container.
3. Click **Apply**.

The Columns UI panel uses Segoe UI typography and the component's own light/dark palette with the host accent color. While focused, `Tab` toggles the built-in playlist manager (or moves focus inside the search row), panel shortcuts (`Ctrl+F`, `F3`, `Ctrl+T`, `Ctrl+N`, `F2`, `F5`) keep their panel actions, and other keys (such as `Ctrl+P` for Preferences) pass through to foobar2000's keyboard shortcut manager without interfering with typing in the search or rename boxes. Both hosts share the same implementation; each panel saves its own configuration, including Columns UI layout export/import.

While keyboard focus is anywhere inside a Modern Playlist panel, it holds foobar2000's UI selection and registers the active playlist edit context, so components displaying selection (such as `foo_nowbar` or Properties), selection shortcuts, and foobar2000's **Edit** main menu follow the panel even when it is the only playlist view in the layout.

### Enabling and Placing Built-in Tabs

The built-in playlist tabs are **disabled by default** (including in old layouts) to avoid duplicating host-managed tabs:

- **Toggle Tabs:** Press `Tab` while the playlist, header, or manager has focus, or right-click any column header and select **Header Bar → Show playlist tabs**.
- **Bottom Tabs:** Select **Header Bar → Playlist manager below playlist** (also in **Panel Settings → Playlist Manager**) for a bottom tab bar. Search stays positioned above the track list.
- **Replacing Host Tabs:**
  - *Default UI:* Enable layout editing mode, copy the Modern Playlist element, and paste it over the outer Playlist Tabs element. Replacing that container with Modern Playlist also works, but creates fresh panel settings.
  - *Columns UI:* In Columns UI Layout preferences, change the outer Playlist tabs container to a **Vertical splitter**, retaining its child panel, then apply.

---

## Features Overview

- **Direct2D / DirectWrite Viewport:** Smooth pixel scrolling, hardware-accelerated rendering, color emoji in track text and group headers, partial invalidation, touch panning/inertia, remembered scroll positions across playlist switches and restarts, MSAA accessibility, and a buffered GDI fallback.
- **15 Built-in Columns & Flexible Layouts:** One shared column catalog per panel with **independent visibility, order, widths, and weights for Grouped vs. Ungrouped views**, **globally shared user-created custom columns**, fixed/locked column widths with force-transmission resizing, double-click content auto-fit, DUI-style relative colors, `$rgb(r,g,b)` colors, live countdown time, and radio stream artist detection.
- **Interactive Ratings & Mood:** Click and drag Material stars to set ratings (1–5) via Playback Statistics or file tags with live hover previews; click the heart to toggle loved tracks (`MOOD`).
- **Album Grouping:** Two- or three-row headers with up to six configurable text fields (each with independent font size/bold settings), `%mp_group_track_count%` and `%mp_group_length%` variables, `null` blank-line placeholders, live radio stream metadata updates, header artwork, **globally shared custom templates**, playlist-specific filters (assignable right from the tab menu), a **No grouping** template, and auto-collapse of non-playing groups.
- **Artwork & Cover Backgrounds:** Concurrent background artwork decoding with quantized RAM caching and a **persistent 256 MiB disk thumbnail cache**, optional foobar2000 stub image fallback, soft downsampling for small ungrouped covers, and customizable track/artist/custom-path (`~` profile paths & wildcards) or pseudo-transparent panel backgrounds with blur, opacity, dimming, and crop modes.
- **Search, History & Click-to-Search:** Unified browser-style search capsule (or **Compact search bar**), 8 search fields, automatic query-syntax evaluation, **Search History** popup with per-entry deletion and syntax help, **Search mode** for one-click searching from track cells and group headers, inline RichEdit 4.1 IME composition, **Sort** (`⇅`) menu button, field-scoped highlighting, and configurable prefix typing search.
- **Complete Drag & Drop:** Move or Ctrl-copy tracks and entire **group headers**, drop onto playlist tabs or `+`, drag files from Windows Explorer, and view a floating **track-count and drop-action badge** beside the cursor.
- **Square / Rounded & Scrollbar Styles:** Configurable **Square** or **Rounded** corner style, **Normal** or **Thick** icon stroke weight, and a choice between a **Default** docked scrollbar or a Windows 11-style **Thin** auto-expanding overlay scrollbar.
- **Excel-Style Playlist Manager & Status Bar:** Antialiased sheet tabs, colored emoji, mouse-wheel playlist switching, in-place renaming, always-available **◎** reveal-playing button, a **custom themed overflow playlist panel** (with Material playlist-kind icons, item counts, filter indicators, and drag-and-drop reordering), **Lock** protection, optional Chinese **Tags T→S / S→T** conversion, fraction item counts, and one-click `↑ / ↓` playlist sorting.
- **Panel Settings Dialog:** Seven tabs with inline 9-column editing, **Apply**, **Reset**, and `.mpsettings` **Import…** / **Export…**, following foobar2000's light/dark mode.

---

## Panel Settings

Open **Panel Settings** from any of these places:

- **Panel Settings…** in the column-header menu, or **View → Panel Settings…** in the track menu (opens on **General**).
- **Panel Settings...** in the playlist-tab menu (opens on **Playlist Manager**).
- **Columns → More...** in the column-header menu (opens on **Columns**, with the column under the pointer selected).
- **Groups → More...** in either menu (opens on **Groups**).

The dialog has seven tabs: **General**, **Columns**, **Groups**, **Playlist Manager**, **Search**, **Cover Background**, and **Advanced & Help**. The window and every page follow foobar2000's light/dark mode, including changes while the dialog is open. **Columns** fits cleanly on one non-scrolling page; **Groups** and **Advanced & Help** scroll vertically with their scrollbar or the mouse wheel (the wheel never changes a closed dropdown's value, and clicking controls never jumps the page back to the top).

### Apply, Reset, Import and Export

- **Apply** (`Alt+A`) validates every tab and applies the settings while keeping the dialog open, so you can adjust, apply, inspect, and continue. `Alt+A`, `Alt+R` (**Reset**), `Alt+I` (**Import…**), and `Alt+X` (**Export…**) work from anywhere in the dialog.
- **OK** applies and closes. **Cancel**, `Escape`, or closing the window discards only edits made since the last Apply.
- Invalid values keep the dialog open on the relevant tab (focusing the offending field or inline cell on Columns and Groups) and prevent every tab's changes from being applied.
- **Reset** asks for confirmation, then loads a new panel's defaults into every tab while keeping globally shared custom columns hidden and globally shared custom grouping templates available with empty playlist filters so other panels remain unaffected.
- **Import…** loads a `.mpsettings` file (up to 1 MiB, configuration versions 1–44), migrating it as a saved layout would be.
- **Export…** validates the tabs and saves exactly what the dialog shows, including edits not yet applied: an 8-byte `MPLSETS1` tag followed by the configuration record.

Reset and Import are staged like any other edit and take effect only on **Apply** or **OK**. When applied, they also replace the settings that have no tab: search row visibility, field, and scope; column-header visibility and alignment; playlist tab visibility; scrollbar and status-bar visibility; and panel zoom. Global special-playlist options, playlist locks, and saved scroll positions are not changed by Panel Settings.

### General

- **Double-click action:** **Play** or **Add to playback queue**. `Enter` always plays.
- **Selection opacity** (0–255, default **60**): a light selection tint that keeps the normal text colors. At 255, selected rows use an opaque selection with the selected-text color. Over a background image or pseudo transparency, selection opacity is capped at 192 so the image shows through.
- **Focus outline opacity** (0–255, default **75** for new/reset panels; saved layouts keep their value; 0 hides it): draws a 1px outline around the focused track that remains visible even when keyboard focus moves elsewhere.
- **Alternate row colors** and **Show Row Extra-Line Infos**:
  - **Center single-line text when Extra-line TF is empty** (off by default): vertically centers columns whose evaluated extra-line text is empty.
  - **Use full font size for extra line** (off by default): renders extra-line text at 100% of the main font size instead of 90% (helpful for CJK legibility).
- **Show column lock indicator** (on by default): shows a subtle muted dot (`·`) in the header of columns with a locked width.
- **Corner style:** **Square** (default) or **Rounded** (see [Row Appearance and Corner Style](#row-appearance-and-corner-style)).
- **Icon stroke weight:** **Normal** (default) or **Thick** — controls the unified smooth stroke weight shared by `+`, `◎`, `↑ / ↓`, `⇅`, view buttons, dropdown and overflow chevrons, and scrollbar arrows.
- **Rating style** (**Style 1 - Stars** or **Style 2 - Dots**) and Rating **Spacing** (**Default** or **Compact**).
- **Minimum row height:** independent **Ungrouped** and **Grouped** checkboxes and pixel values (1–300 logical pixels) that replace the roomy automatic track-row height (30 px minimum, or 36 px with extra lines) so compact classic rows are possible while keeping text legible. Group headers always keep the automatic height of a one-line row.
- **Tooltips** (grouped at the bottom of the page):
  - **Show tooltips for truncated text** (off by default, mutually exclusive with track info hover tooltips).
  - **Enable track info hover tooltips** paired with a target dropdown (**Hovered track** or **Selected track**), **Dwell (ms)**, **Tooltip opacity** (0–255), and **Tooltip title format** (see [Hover Tooltips](#hover-tooltips)).

### Playlist Manager Settings

| Option | Default | Description |
| --- | --- | --- |
| **Playlist manager below playlist** | Off | Places the manager below the playlist instead of above the search row. Same setting as **Header Bar → Playlist manager below playlist**. |
| **Hide close buttons on playlist tabs** | On | Leaves name-only tabs. Available only on this page. The playing playlist keeps its speaker and a locked playlist its padlock. |
| **Show colored emoji in tab names** | On | Renders supported emoji in the font's own colors, including in the dragged tab's preview. Uncheck for monochrome emoji in the tab text color. |
| **Highlight active tab text** | Off | Highlights the active tab's text, and also highlights the currently playing playlist's tab text and speaker icon whenever playback is running. |
| **Show active tab underline** | On | Underlines the active tab's name and any padlock, speaker, or close button beside it. Drop targets keep their underline either way. |
| **Show separators between inactive tabs** | On | Thin separators between inactive tabs (translucent over background artwork). |
| **Use custom highlight color** / **Choose color...** | Off | Replaces the host highlight color for highlighted text, tab underlines, and active view icons. |

All of these are saved per panel, including settings files and Columns UI layout export/import. Changing the underline never shifts the text or icons.

### Search Settings

- **Typing search field:** selects what prefix typing in the focused playlist locates (**Artist** default, **Title**, **Album**, **Genre**, **Album Artist**, **Comment**, **Path**, or **Group key**).
- **Compact search bar (hide right-side controls)** (off by default): hides the five right-hand search controls (field, scope, ungrouped view, grouped view, and sort) and adds a `∨` chevron beside the search icon so scope, field, query syntax help, and search history remain accessible from one popup while giving the search box the full row width.
- **Highlight color…** and **Reset highlight color**: chooses the background highlight color for matching search text (contrasting text is chosen automatically) or restores the default warm yellow.

### Advanced & Help

- **Mouse and touchpad:** **Zoom with Ctrl+mouse wheel and touchpad pinch** (off by default) allows zooming the panel from 50% to 250% in 10% steps while focused (when off, `Ctrl`+wheel and pinch neither zoom nor scroll). Shows the current **Panel zoom** and a **Reset zoom to 100%** button.
- **Appearance:**
  - **Always show vertical column header separators** (off by default): keeps vertical dividers between column headers visible at all times instead of revealing them on hover/drag.
  - **Scrollbar style:** **Default** (docked) or **Thin** (Windows 11-style auto-expanding overlay scrollbar).
- **Chinese tag conversion:** **Show Tags T->S / S->T in Selection menu** (off by default) adds Traditional ↔ Simplified Chinese conversion commands to the track context menu's **Selection…** submenu, with a configurable comma-separated **Fields to convert** list (defaulting to `title,artist,album,album artist,genre,copyright`).
- **Group header fields:** read-only, copyable reference showing `%mp_group_track_count%`, `%mp_group_length%`, and the built-in Bottom right format (`[%codec% | ]%mp_group_track_count% tracks | %mp_group_length%`).

**Columns**, **Groups**, and **Cover Background** are described in their own sections below.

---

## Playlist Manager and Status Bar

### Tab Appearance

The strip follows Microsoft Excel's sheet tabs, in the panel's own colors:

- **Active sheet:** joins the edge next to the playlist with concave flares and a small gap along its free edge. Free corners and flares share a 3-pixel radius, with 4×4 antialiasing and no shadow.
- **Hovered tabs** use the same attached contour with a distinct fill; the active sheet is painted above adjacent hover flares.
- **Tabs directly above the column header:** with the manager on top, the search row hidden, and column headers shown, the strip takes the playlist background and the active sheet takes the header color, so the active tab flows into the header instead of floating on it as an island.
- **End padding:** the strip keeps 3 pixels of padding before the first tab and after the last, so both end tabs show complete flares, including next to the overflow list button and `+`.
- **Artwork backgrounds:** with a **Whole panel** background image, inactive tabs and action buttons receive a subtle tint, and the active sheet reveals the original artwork so it stays joined to the playlist image.
- **Tab names** use DirectWrite with Direct2D color-font rendering, so supported emoji keep their colors over solid fills and artwork, with a monochrome GDI fallback.
- **Close button (`×`):** vector-rendered at the shared stroke weight in the muted text color; hovering adds a compact rounded square face while keeping the `×` muted.
- **Aligned Action Icons:** the three right-hand tab-strip icons (`⌄`, `+`, `◎`) share the exact width, spacing, and right-edge alignment of the three right-hand search-row buttons (**Ungrouped view**, **Grouped view**, **Sort**). Their hover/pressed faces (and those of the status-bar buttons) are inset vertically to match the Excel tab height. All stroked button icons use the configurable **Icon stroke weight** (**Normal** / **Thick**) with 4×4 antialiasing and blend 65% of the text color into their background (30% when disabled).

### Tab Navigation and Management

- **Switch Playlists:** Click any tab to activate its playlist, or scroll the **mouse wheel** over the tab strip (or its buttons) to switch to the previous/next playlist (as in Microsoft Edge). Hold **Shift+wheel** (or use a horizontal wheel/trackpad swipe) to scroll the tab strip without switching playlists. The playing playlist shows a speaker indicator instead of a close button.
- **Create Playlists:** Click **+** or press `Ctrl+N` to create and activate a new automatically named playlist without prompting for a name.
- **Reveal Playing Playlist (`◎`):** Always shown at the strip's far right end regardless of tab count. It activates the playing playlist, scrolls its tab into view (even while paused), and—when no search query is active in that playlist—centers the playing track vertically and expands its group if needed. When stopped, it reveals the selected tab.
- **Custom Themed Playlist Overflow Panel (`⌄` / `∧`):** When tabs overflow, a single chevron button (`⌄` on top, `∧` on bottom) appears before `+` and `◎` (replacing scroll arrows). Clicking it—or **middle-clicking** anywhere on the tab strip, status bar, column header, or track list (even when few tabs fit or tabs are hidden)—opens a custom themed popup listing every playlist in tab order:
  - Filled Material glyphs identify each playlist's kind: normal playlists, autoplaylists (with star/heart/clock icons for rating, loved/mood, and recently played queries), **Media Library**, **Historic**, and **Queue Content**.
  - Displays active checkmarks, speaker/padlock indicators, a pushpin for the pinned **Media Library**, colored emoji, right-aligned item counts, and—when **Enable Playlist Filter** is on—compact bottom-right corner squares (solid for explicit template matches, hollow for `*` default matches).
  - Supports **hover-scroll** `▲`/`▼` arrows when taller than the screen, mouse wheel, keyboard navigation (`Up`/`Down`/`Home`/`End`/`Page Up`/`Page Down`/`Enter`/`Space`/`Escape`), and **drag-and-drop playlist reordering** right inside the popup (with auto-scroll and pinned Media Library protection).
  - Selecting a playlist activates it and centers its tab in the tab bar.
- **Reorder Tabs:** Drag tabs horizontally on the strip (or vertically inside the overflow panel). An opaque tab preview, an insertion line, and edge scrolling show the destination. Press `Escape` to cancel. The optional Media Library playlist stays first.
- **Close Playlists:** Choose **Remove** from the tab menu, or enable close buttons in **Panel Settings → Playlist Manager** and click `×`. Removal uses foobar2000's confirmation UI.
- **Rename in Place:** Double-click a tab, press `F2`, or choose **Rename** in the tab menu to edit the name in a box over the tab, with the whole name selected. `Enter` or `Tab` saves, `Escape` cancels, and clicking elsewhere saves. While renaming, every key goes to the edit box, so foobar2000 shortcuts do not act on the playlist. When the manager is hidden, `F2` opens the rename dialog instead.
- **Keyboard Navigation:** With the manager focused, use `Left`, `Right`, `Home`, and `End` to switch playlists. Press `F2` to rename the active playlist.

Right-click any tab or manager button to open the manager menu:

| Command | Description |
| --- | --- |
| **Insert… / Add…** | Create a normal playlist, a new autoplaylist, or a pre-defined autoplaylist before the clicked tab or at the end. Also contains the Media Library, Historic, and Queue Content toggles. |
| **Load a Playlist…** | Open the host's playlist file loading dialog. |
| **Add files… / Add folder…** | Activate the clicked playlist and open the host file/folder browser. |
| **Rename / Remove** | Rename the clicked playlist in place, or delete it (subject to locks and special playlist rules). |
| **Lock** | Lock or unlock the clicked playlist (see [Locking Playlists](#locking-playlists)). |
| **Duplicate** | Create a normal playlist containing all tracks from the clicked playlist. Duplicating an autoplaylist creates a static snapshot. |
| **Save this Playlist…** | Activate and save the clicked playlist using the host dialog. |
| **Autoplaylist properties…** | Open foobar2000's native autoplaylist dialog for an autoplaylist. |
| **Set Group Playlist Filter** | *(When **Enable Playlist Filter** is enabled)* Assign a grouping template directly to the clicked playlist—or choose **Remove Playlist Filter**—taking effect immediately without switching tabs. |
| **Move left / Move right** | Shift the tab's position (the pinned Media Library remains first). |
| **Sort playlists by name (ascending / descending)** | Sort all playlist tabs by name, as the status-bar buttons do. |
| **Panel Settings...** | Open Panel Settings on the Playlist Manager tab. |

Commands target the clicked playlist by GUID, so they stay correct even if playlists are reordered while a menu or dialog is open.

### Locking Playlists

**Lock** in the tab menu (checked while locked) protects the clicked playlist with a single Modern Playlist lock:

- **Blocks:** adding, removing, reordering, and replacing items, renaming the playlist, and removing it.
- **Still allowed:** double-click playback, tag edits, copying tracks out of the playlist, and moving its tab.
- **Indicator:** the tab shows a padlock beside its name, placed like the playing playlist's speaker. Locked playlists never show a close button.
- **Persistence:** locked playlists are remembered by GUID and locked again when foobar2000 starts.
- **Unavailable** (grayed out) for autoplaylists, the special playlists, and playlists already locked by foobar2000 or another component.

Choose **Lock** again to unlock.

### Status Bar and Playlist Sorting

The bottom status row is enabled by default (**Show status bar** in the header menu or the track menu's **View** submenu), stays at the bottom regardless of the manager's position, and displays a subtle 1px top separator:

- **Item Count:** Shows `<total> item(s)` normally (e.g. `1,420 items`, `0 items`, or `No active playlist`), `<selected>/<total> items` when items are selected, and `<shown>/<total> items` when a search filter is active with no selection (always keeping the active playlist's total as the denominator). Double-click the count to show the playing track.
- **Timed Status Notices:** Temporarily displays **Zoom: N%** (for 1.5 s while zooming or resetting zoom), padlock + **Autoplaylist (forced sorting)** (for 2.5 s when clicking a column header on a forced-sort autoplaylist), padlock + **Column width locked** (when a column width is locked and vertical column header dividers are visible), and reorder-lock / clipboard paste notices without shifting the viewport.
- **Search Mode Toggle Button:** Placed to the left of `↑ / ↓`; enables or disables click-to-search links on track cells and group headers (see [Search Mode](#search-mode-click-to-search)).
- **↑ / ↓ Sort Buttons:** Sort all playlist tabs by name in ascending or descending Windows Explorer order: Windows' case-insensitive Unicode comparison handles Chinese and other languages, accents, symbols, and embedded numbers (`Playlist 2` before `Playlist 10`), and honors Explorer's numerical-sorting policy. Equal names keep their order, the active playlist stays active, and the pinned Media Library stays first. Buttons are disabled when fewer than two playlists can be sorted.
- **Styling:** Right-clicking the status row does nothing during normal use, preventing accidental menu popups (middle-clicking opens the playlist overflow list).

### Autoplaylists

- **New Autoplaylist…** opens a themed dialog for a playlist name, foobar2000 query, sort title format, and a **Keep sorted** checkbox. Invalid queries and formats are rejected before anything is created, and time-relative queries (such as `%last_played% DURING LAST 5 DAYS`) are fully supported. foobar2000 owns and saves the autoplaylist definition.
- **Pre-defined Autoplaylist** provides presets for common library queries:
  - *Tracks never played:* `%play_count% MISSING OR %play_count% IS 0`
  - *Tracks played in the last 5 days:* `%last_played% DURING LAST 5 DAYS` (sorted by `%last_played%`)
  - *Tracks unrated:* `%rating% MISSING OR %rating% IS 0`
  - *Tracks rated 3 to 5:* `%rating% GREATER 2 AND %rating% LESS 6`
  - *Tracks rated 4 / Tracks rated 5:* `%rating% IS 4`, `%rating% IS 5`
  - *Loved Tracks:* `%mood% GREATER 0`

Results depend on the tags and statistics in your library; this component does not write playback statistics itself.

### Special Playlists

The manager's **Insert… / Add…** submenu includes three checkable special-playlist toggles below **Pre-defined Autoplaylist**. They are initially off and saved globally across panel instances and restarts:

| Special Playlist | Behavior |
| --- | --- |
| **Media Library** | A fixed `ALL` autoplaylist containing your entire library, kept sorted and pinned at index 0. |
| **Historic** | Logs each newly started track in order, including repeated plays. Logging runs once globally, even with multiple or no visible panels. |
| **Queue Content** | A read-only mirror of the playback queue, including duplicate entries, with each row's queue position in the State column. Closing its tab or choosing **Remove** disables the mirror without clearing the actual queue. |

Special playlists are tracked by GUID, so existing playlists with the same names are never taken over. Turning a toggle off removes its playlist through the host's confirmation (even if it is the last remaining playlist); cancelling keeps it enabled.

---

## Columns and Appearance

### Built-in Column Catalog

Modern Playlist includes 15 built-in columns. All playlists in a panel share one column catalog, while **Grouped** and **Ungrouped** views maintain **independent column visibility, display order, widths, and width weights**—automatically swapping when toggling between views (for example, showing **Album** in ungrouped view while hiding it in grouped view where the group header already displays the album). Column definitions (title, alignment, and custom formats) remain shared across both views. Older saved layouts gain newly added built-ins as hidden entries.

| Column | Default Ref | Default Alignment | Default Visible | Primary Format / Behavior |
| --- | --- | --- | --- | --- |
| **Cover** | `Cover` | Left | No | Album front cover artwork thumbnail. |
| **State** | `State` | Center | **Yes** | Play/pause indicator, queue numbers, selection mark. |
| **Index** | `Index` | Right | No | Underlying 1-based playlist index (`%list_index%`). |
| **#** | `Tracknumber` | Right | **Yes** | `$if2(%tracknumber%,-)` |
| **Title** | `Title` | Left | **Yes** | `$if2(%title%,%filename_ext%)` (Extra line: `$if(%length%,%artist%,)`) |
| **Year** | `Date` | Right | No | `$if(%date%,$year(%date%),'-')` |
| **Artist** | `Artist` | Left | **Yes** | `$if(%isplaying%,%artist%,$if(%length%,%artist%,Stream))` |
| **Album** | `Album` | Left | **Yes** | `$if2(%album%,$if(%length%,'Single','Web radios'))` |
| **Genre** | `Genre` | Left | No | `$if2(%genre%,'Other')` |
| **Mood** | `Mood` | Center | No | `$rgb(255,120,170)$if(%mood%,1,0)` (Interactive heart icon). |
| **Rating** | `Rating` | Center | No | `$rgb(255,255,50)$if2(%rating%,0)` (Interactive 5-star rating). |
| **Plays** | `Playcount` | Right | No | `$if2(%play_count%,0)` |
| **Bitrate** | `Bitrate` | Right | No | `%bitrate% kbps` |
| **Time** | `Duration` | Right | **Yes** | `$if(%isplaying%,$if(%length%,-%playback_time_remaining%,'0:00'),$if2(%length%,'00:00'))` (live countdown while playing; Extra line: `%bitrate% kbps`) |
| **Artist Art** | `ArtistArt` | Left | No | Artist artwork thumbnail. |

Right-click any column header and open **Columns** to toggle visibility for the current view. Entries are listed in natural name order (`Column 2` before `Column 10`) and keep that order when checked or dragged. At least one column must remain visible in each view. **More...** at the end opens **Panel Settings → Columns** with the right-clicked column selected.

### Column Editor and Title Formatting

**Panel Settings → Columns** displays every column in a full-width, inline-editable **9-column table** (`Title`, `Ungrouped`, `Grouped`, `Sort`, `Semantic ref`, `Alignment`, `Width weight (%)`, `Lock column width`, and `Column width (px)`) that fits on one non-scrolling page:

- **Inline Editing:** Single-click checkbox cells (`Ungrouped`, `Grouped`, `Sort`, `Lock column width`) to toggle immediately; click **Alignment** for an inline dropdown; click **Semantic ref**, **Width weight (%)**, or **Column width (px)** (or double-click / `F2` on **Title**) to edit in place (`Enter` commits, `Escape` cancels, `Tab`/`Shift+Tab` cycles across the row's text cells).
- **Table Column Auto-Fit:** Hover any table column header for a descriptive tooltip, drag dividers to resize, or double-click any table header divider to auto-fit that column strictly to its cell content (user-adjusted widths persist globally).
- **Sort Menu Toggle:** The **Sort** checkbox controls whether a sortable column appears in the search-row **Sort** (`⇅`) menu (disabled for `State`, `Index`, `Cover`, and `Artist Art`).
- **Selected Column Formats & Preview:** Below the table, edit **Title format**, **Extra-line TF**, and **Sort format** with a live **Preview (focused track)** including playing-track information, plus a **Title formatting help** link.
- **Actions & Global Custom Column Sharing:** **New column** adds a `%title%` column; **Copy column** duplicates the selected column (including its formats, ref, alignment, and width settings); **Delete column** removes custom columns and extra copies of a built-in; **Reset columns** restores the default layout for this panel. User-created custom columns are **shared globally across all Modern Playlist panels** (syncing definitions and explicit deletions live), while visibility, display order, widths, and locks remain configured independently per panel (newly created columns arrive hidden in other panels).

Invalid input keeps the column selected and focuses the offending field or inline cell.

### Sorting, Column Locking, and Resizing

- **Header & Search-Row Sorting:** Click a column header to sort the current playlist ascending or descending by its sort expression (a separate smooth chevron shows the direction without shifting the header label). Or use the **Sort** (`⇅`) button at the right end of the search row to run **Apply Group Sorting**, sort by any column enabled in the sort menu (including hidden columns), **Sort by File Path**, **Randomize**, or **Reverse**—even when column headers are hidden. Filtered sorting preserves hidden tracks' slots, and locks prevent prohibited sorting.
- **Column Width Locking & Force-Transmission Resizing:** Enable **Lock column width** in **Panel Settings → Columns** to keep a column at a fixed logical pixel width (scaled with DPI and zoom) when the panel resizes, while unlocked columns share the remaining width proportionally. Locked columns can still be dragged to reorder and optionally display a muted `·` header indicator (**Show column lock indicator**). Dragging or double-clicking the right divider of an unlocked column transfers width strictly between it and the nearest unlocked column to its right—rigidly shifting any intermediate locked columns without altering their widths. Non-resizable dividers keep the normal arrow cursor.
- **Double-Click Content Auto-Fit:** Double-clicking any internal header divider automatically fits the left column strictly to its visible content (text, extra lines, badges, icons, or artwork—ignoring header text), transferring width with its unlocked right neighbor.
- **Minimum Widths & Automatic Fitting:** Ordinary columns have a 32-pixel scaled minimum; Rating reserves room for all five slots; with **Show Row Extra-Line Infos**, **Cover** and **Artist Art** stay at least as wide as a track row is tall. Columns always fit the panel width using their saved ratios (excess minimums clip at the right edge; there is no horizontal scrollbar). The outer right edge cannot be dragged; `Escape` or losing capture cancels a resize.
- **Header Styling & Dividers:** **Header Bar → Headers follow content alignment** is **on by default** for new/reset panels (uncheck to center headers). **Header Bar → Bold column headers** (off by default) renders headers in bold, preferring a genuine Semi-bold face via DirectWrite when available. Vertical column dividers appear on header hover (after the system hover delay) or immediately while dragging a divider/header—or stay visible permanently with **Panel Settings → Advanced & Help → Always show vertical column header separators**. Press `Ctrl+T` to toggle the header row.

### Coloring, Emoji, and Display Variables

- **DUI-Style Relative Colors:** `<text>`, `<<text>>`, and `<<<text>>>` dim text toward the row/header background by 25%, 50%, or 75%; `>text<`, `>>text<<`, and `>>>text<<<` blend toward the highlight color. Supported in column primary/extra-line formats and group header formats, following theme, selection, and playing-row changes in both hosts:
  ```text
  [%title% <<$ifequal(%itunesadvisory%,1,🅴,)>>]
  ```
- **Inline Colors (`$rgb(r,g,b)`):** Color the following text until the next color code or the end of the line (values 0–255). For Mood and Rating columns, the first `$rgb()` sets the icon's accent color (omitting `$rgb(...)` falls back to the host highlight color):
  ```text
  $if(%title%,$rgb(80,170,240)%title%,)
  $rgb(255,120,170)$if(%mood%,1,0)
  $rgb(255,255,50)$if2(%rating%,0)
  ```
  Put color markup in result branches, never in conditions or comparisons, and use a separate sort format for colored columns.
- **Color Emoji:** Emoji and color-font symbols (such as `🔴`) render in their own colors in track cells, extra lines, and group headers under Direct2D (monochrome in GDI fallback).
- **Context Variables:**
  - `%isplaying%`: `1` only for the playing track occurrence (including when paused); empty otherwise.
  - `%list_index%`: 1-based index of the track in the playlist before search filtering.
  - `%list_total%`: total track count in the playlist before search filtering.
- **Radio Stream Artist Formatting:** The default Artist format switches between track metadata and live stream titles.
- **Playing Track Highlight:** The playing occurrence's text and State indicator use the host's highlight color, including while paused or selected.

---

## Interactive Special Columns

Mood and Rating work in both hosts and both renderers. They act on the **clicked track** without changing the selection, never start playback or a drag, and write tags asynchronously through foobar2000. Tag edits are not part of playlist undo, and playlist locks do not prevent them.

### Playback and Queue State

The **State** column (`ref="State"`) provides compact indicators:
- **Idle Rows:** a small, faint square box that stays square as the column narrows. Queued tracks show compact, bold queue numbers (`01`, `02`, …) in a faint badge of the same height; repeated queue entries list every position (`01, 03`).
- **Selection:** selected, non-queued, non-playing tracks show a thin, antialiased vector checkmark (nominal 18 px, centered on its visible ink) that scales with DPI and zoom.
- **Playback Animation:** while playing, alternates once per second between a solid triangle (Wingdings 3 `U+0075`) and an outline triangle (`U+0077`) at one fixed position. Paused playback holds the outline triangle. Segoe UI Symbol is used if Wingdings 3 is unavailable.
- **Queue Content:** shows each row's own queue position.

### Mood Tagging

The **Mood** column (`ref="Mood"`) displays a solid Material heart (nominal 15 px):
- Loved hearts default to pink (`RGB(255,120,170)`) via `$rgb(255,120,170)$if(%mood%,1,0)` (removing `$rgb(...)` falls back to the host highlight color); inactive hearts are a faint version of the row text color.
- **Hover Preview:** hovering enlarges the heart (`1.15×`) while keeping the normal arrow cursor; an unmarked heart also previews the highlight color at translucent opacity, while an already-marked heart enlarges without changing color.
- **Toggle:** click the heart to set `MOOD=1` or remove the `MOOD` tag. Empty output, `0`, and `?` count as inactive.

### Star Ratings

The **Rating** column (`ref="Rating"`) displays five solid Material stars (nominal 14 px):
- Filled stars default to yellow (`RGB(255,255,50)`) via `$rgb(255,255,50)$if2(%rating%,0)` (removing `$rgb(...)` falls back to the host highlight color) with a subtle shadow; empty positions show faint stars (**Style 1 - Stars**, default) or small dots (**Style 2 - Dots**). **Spacing** offers **Default** or **Compact**.
- **Hover Preview:** hovering previews the exact resulting rating after clicking in one unified highlight color (stars up to the pointer highlight, while previously rated stars above it clear to unfilled stars or dots), keeping the normal arrow cursor.
- **Click to Rate:** click any star (1–5) to set that rating. Clicking the current rating clears it.
- **Drag to Preview:** drag across stars to preview; the rating commits once on release. `Escape` or leaving the row cancels.
- **Storage Backend:** uses foobar2000's **Playback Statistics** rating command when `foo_playcount` is installed, finding it even when its menu entries are hidden or translated; otherwise writes or clears the file's `RATING` tag.

---

## Album Groups and Artwork

### Grouping Patterns and Display

Enable grouping via **Groups → Enable Groups** in the header or track context menu:

- **Templates:** New panels offer two built-in templates: **Album** (grouped by Album Artist, falling back to Artist, then Album and Disc Number) and **No grouping** (a flat list). **Change Group Pattern** selects a template; **Apply Group Sorting** sorts the playlist by the current template.
- **Template Editor & Global Sharing:** **Groups → More...** opens **Panel Settings → Groups**, where up to 64 templates can be added (**New pattern**), duplicated (**Copy pattern**), edited, and deleted: **Label**, **Group key**, six header lines (**Top left/right**, **Bottom left/right**, and **Line 3 left/right**), **Sort order**, **Playlist filter**, and **Show group headers**. User-created custom grouping templates are **shared globally across all Modern Playlist panels**, syncing definitions and deletions live while keeping each panel's **Playlist filter** assignments, active template, and header appearance separate.
- **Header Height, Line 3 & `null` Placeholders:** **Header appearance** sets **Group header height** to **Default** (two rows tall, two lines) or **Larger** (three rows tall: three lines, or two centered lines when both Line 3 formats are empty). Setting a header line format to `null` acts as a blank placeholder that preserves spacing (used by default on Line 3 of the built-in Album template). All six header fields have independent font size offsets (−2 to +4 pt) and **Bold** toggles. Header lines always keep the automatic height of a one-line track row regardless of extra-line or minimum row-height settings.
- **Group Summary Variables & Live Metadata:** Group headers support `%mp_group_track_count%` (shown tracks in the group) and `%mp_group_length%` (total duration, e.g. `45:07`) in any line; the built-in Bottom right format is `[%codec% | ]%mp_group_track_count% tracks | %mp_group_length%`. Header lines support `>highlight<` / `<dim>` relative colors, and the playing group's headers evaluate live playback metadata (updating in place for online radio streams and dynamic providers such as `foo_tftags`).
- **Styling & Scrolling:** Every group header has a full-width 1 px top divider (omitted when flush at the top edge of the list), and the playing group's header text uses the host highlight color (preserved seamlessly across track transitions within the same album). Alternating row shading restarts at the first track of each group. Header fields, artwork, and dividers scroll together on one physical-pixel grid so mixed font sizes never shimmer.

### Artwork Thumbnails and Placeholders

- **Group Header Artwork:** With **Groups → Display artwork in group headers** (on by default), visible **Cover** and **Artist Art** columns leave the header row and draw their artwork as squares at the left of each group header, cover first.
- **Artwork Beneath Headers:** With that option off, the columns stay in place and draw their artwork beneath each group header at the column's width; short groups gain padding rows.
- **Row Covers:** Without grouping, visible **Cover** and **Artist Art** columns draw compact thumbnails inside each row. For compact ungrouped rows (under 60 logical px tall), real cover thumbnails use a gentle wide-tent downsampling filter to eliminate aliasing.
- **Cover Options & Placeholders:** **Panel Settings → Cover Background** offers **Keep cover aspect ratio** (otherwise stretch), **Use foobar2000 stub image for missing covers** (off by default), and a 0–24 logical-pixel **Cover margin**. When no stub image is used, missing covers show a faint theme-adapted disc ring on a translucent square, and missing artist images show a head-and-shoulders silhouette. In **Rounded** corner style, cover artwork and placeholders render with smooth antialiased rounded corners.
- **Concurrent Engine & Persistent Disk Cache:** Up to 4 background workers decode visible covers concurrently with quantized `64` / `128` / `256` px buckets (256 MiB / 32,768-entry LRU RAM cache + 64 MiB Direct2D bitmap cache) and full 32bpp premultiplied alpha transparency for PNGs. A bounded **256 MiB persistent disk thumbnail cache** (`<profile>\foo_modernplaylist\cover_cache`, validated by file timestamps) accelerates large playlist switches and restarts. Press `F5` or select **Refresh artwork** to clear both RAM and disk caches and reload all visible artwork.

### Auto-Collapse and Playlist Filters

- **Select / Collapse / Expand:** Click a group header to select its tracks (including tracks hidden in a collapsed group); double-click it to collapse or expand the group. The **Groups** menu also offers **Collapse All**, **Expand All**, and **Collapse groups by default**.
- **Auto-collapse non-playing groups:** Collapses all groups except the currently playing group. Manual expanding or collapsing is kept until the playing track changes, and track advances within the same album keep the group open without flickering.
- **Playlist Filters:** With **Groups → Enable Playlist Filter**, each template's semicolon-separated **Playlist filter** assigns it to playlists by name; `*` marks a default template. Explicit names take precedence over `*`. You can also right-click any playlist tab and use **Set Group Playlist Filter** (or **Remove Playlist Filter**) to assign templates immediately without opening Panel Settings. Overriding a playlist to **No grouping** affects only that playlist while preserving the panel's base pattern and **Grouped view** state. Filters affect grouping only; all playlists keep the panel's shared column catalog.

For example, assign **No grouping** to `Radio;Queue Content;Historic` and give **Album** the `*` filter to group music while leaving radio, queue, and history playlists flat.

---

## Cover Background and Transparency

Open **Panel Settings → Cover Background**. Backgrounds start disabled; check **Enable cover background** to turn them on (also available in the column-header menu and the track menu's **View** submenu, keeping the chosen source). Settings are saved per panel.

### Background Sources

- **Track front cover:** the playing track's album art, falling back to the focused track when stopped.
- **Track Artist Image:** the playing (or focused) track's artist artwork.
- **Custom image:** an image file from a static Windows path, a foobar2000 profile-relative path starting with `~` (e.g. `~\default.jpg` or `~/art/*.jpg`), or a title-format expression (e.g. `C:\Music\Art\%artist%\*.jpg`). `*` and `?` match the filename only; the first match in case-insensitive alphabetical order wins. Images are decoded through Windows Imaging Component (JPEG, PNG, BMP, and other installed WIC formats).
- **Pseudo transparency:** makes the panel appear see-through to the container that hosts it. The panel asks its parent window (for example a Columns UI splitter) to paint its background into an off-screen copy, then blurs and blends that copy. It never reads screen pixels, so the desktop, desktop icons, and other windows do not show through. The copy is reused across repaints, recaptured automatically when the panel or an ancestor moves/resizes or parent content changes, and discarded immediately on color/setting changes or `F5`. It behaves the same on Windows 10 and Windows 11.

### Appearance and Blending

- **Placement Modes:** *Center Crop* scales to fill the panel, cropping evenly; *Top Crop* fills the panel while keeping the image's top edge.
- **Regions:** **Whole panel** places one image behind the track list, scrollbar, column headers, playlist tabs, status row, and search row; **Playlist** covers the track area, its scrollbar, and the status row.
- **Opacity, Blur & Dimming:** opacity (0–255), box blur radius (0–32 pixels), and **Image dimming** (0–255, default 192), which blends the image toward the panel background. Dimming and placement do not apply to Pseudo transparency.
- **Translucent Controls:** selection (capped at opacity 192) and the hovered/pressed/open faces of the view buttons, Sort button, and search selectors are translucent, so the image shows through them.
- **Smooth Transition:** switching tracks keeps the current background until the new artwork has finished decoding, avoiding blank flashes. Backgrounds stay fixed while tracks scroll.

---

## Search and Quick Locating

### Search Bar, Compact Mode, and Scopes

Press `Ctrl+F` to show and focus the search box (selecting any existing query), press `F3` to toggle showing/hiding the search row, or use **Show search row** in the column-header menu or track **View** submenu:

- **Unified Search Capsule:** Pairs the magnifying-glass/clear button, text input, inline match count (`1 item` / `N items`) or syntax error / non-foobar2000 paste notice, a subtle vertical divider, and dynamically content-fitted **field** and **scope** selectors. In **Rounded** corner style, these merge into a single seamless browser-style stadium capsule.
- **Compact Search Bar:** Enable **Panel Settings → Search → Compact search bar** to hide the five right-hand controls (field, scope, view buttons, and Sort) and add a `∨` chevron beside the search icon so scope, field, syntax help, and search history open from one unified themed popup while giving the input box the full width.
- **Search / Clear Button:** Shows a magnifying glass when empty (clicking opens **Search History**) and changes to **×** as soon as the box has text (clicking clears immediately and keeps focus in the box).
- **Field Selector:**
  - `All fields`: full foobar2000 query syntax (`artist HAS radiohead`, `%rating% GREATER 3`, time-relative queries such as `%added% DURING LAST 2 WEEKS`, Boolean `AND`/`OR`/`NOT`).
  - `Artist`, `Title`, `Album`, `Genre`, `Album Artist`, `Comment`, `Path`: fast, case-insensitive literal substring matches in that field (`Path` searches the full location or stream URL). Explicit foobar2000 query-syntax expressions (such as `%artist% IS "Miles Davis"` or `$meta(...)`) are automatically evaluated through the query engine even when a specific field is selected.
- **Scope Selector:**
  - `Current playlist` (placeholder `Filter...`): filters visible tracks after a 500 ms pause in typing (or immediately on `Enter`).
  - `Media library` (placeholder `Search...`): searches the entire library and writes the results into a reusable snapshot playlist named `Media Library Search`, sorted in the active group template's sort order so albums stay grouped. Press `Enter` anytime to refresh results; switching away from `Media Library Search` clears the box and stale highlights.
- **Escape & IME Support:** `Escape` clears the box; hiding the row keeps the query and filter. The input uses RichEdit 4.1 for smooth inline TSF IME composition (underlined preedit text inside the box for CJK input).

### Search History

Click the magnifying-glass button when the search box is empty (or the `∨` chevron in Compact mode) to open the themed **Search History** popup:

- **Query syntax help:** opens foobar2000's built-in query syntax reference.
- **Recent Queries:** stores up to 16 deduplicated queries across restarts (recorded after remaining unchanged for 3 seconds, or immediately on `Enter`/selection, ignoring multiline or >80-character pastes). Clicking an entry fills and runs it immediately.
- **Per-Entry Deletion & Clear:** hover any entry and click its right-hand `×` button (or press `Delete` while highlighted) to remove it in place without closing the popup, or choose **Clear history**.

### View and Sort Buttons

Three separate icon buttons at the right end of the search row (aligned vertically with the tab strip's `⌄`, `+`, and `◎` buttons):
- **Ungrouped view** turns grouping off while keeping the current base pattern and collapse preferences.
- **Grouped view** enables grouping (restoring a header-bearing base pattern if needed and re-applying any active playlist filter). The active view icon is highlighted cleanly in the accent color with no idle background box; toggling views preserves a visible playing track in view without sorting or clearing search.
- **Sort (`⇅`)** opens the whole-playlist sort menu (**Apply Group Sorting**, sortable columns enabled in **Panel Settings → Columns**, **Sort by File Path**, **Randomize**, and **Reverse**).

### Search Mode (Click-to-Search)

Toggle **Search mode** from the status-bar icon, the column-header context menu, or the track menu's **View** submenu:
- Turns single-tag text cells (such as Artist, Album, Title, Genre, Date, Album Artist, or single-tag custom columns) and searchable group header fields into clickable quick-search links.
- Hovering underlines the field text and shows a hand cursor; clicking automatically fills the search box with the corresponding query (e.g. `%artist% IS "Miles Davis"`), switches to **All fields**, and executes the search immediately.

### Text Highlighting

Matching literal text is highlighted in track cells, extra lines, and group headers (including Line 3):
- Field-specific searches only highlight formats drawn from that field (an Album search does not highlight a matching Artist).
- In multi-word free-text queries, standalone punctuation tokens (like `-`) are not matched against unrelated hyphens, single ASCII letters/digits match whole words only, and contiguous multi-word phrases highlight continuously.
- Configure or reset the highlight color in **Panel Settings → Search**; contrasting text is chosen automatically.

### Prefix Typing Search (Type-to-Locate)

Jump to tracks by typing while the track list has focus:
- **Prefix Matching:** matches the beginning of the configured field (e.g. typing `AB` jumps to **ABBA**, not Black Sabbath).
- **Typing Search Field:** **Panel Settings → Search** selects **Artist** (default), **Title**, **Album**, **Genre**, **Album Artist**, **Comment**, **Path**, or the current **Group key**.
- **Overlay & Positioning:** a large centered overlay shows your typed string and match status, and the matched track scrolls to just above the overlay so it is never obscured.
- **Timeout:** clears after **1 second** of inactivity or when focus leaves the list. Press `Backspace` to remove the last character or `Escape` to dismiss it. Typing search never changes the search-box query or filter.

---

## Drag and Drop

Modern Playlist provides full OLE drag-and-drop integration:

- **Reorder Tracks & Groups:** after moving past the Windows drag threshold and holding for 150 ms, drag selected tracks—or drag a **group header** to carry the entire group's visible tracks (including collapsed groups)—to reposition them. An insertion line marks the destination, including before or after a group.
- **Floating Drag Badge:** while dragging tracks or a group, a translucent label beside the pointer shows the track count (`1 track`, `12 tracks`) and a second line describing the drop action: **→ Move here**, **+ Copy here**, **+ Add to \<playlist\>**, or **+ Add to new playlist** (falling back to OLE drop effects such as **+ Copy here** over external targets like Windows Explorer).
- **Copy Tracks (`Ctrl`-Drag):** hold `Ctrl` while dropping within the playlist to insert copies.
- **Drop onto Playlist Tabs & `+`:** drop tracks onto any tab to append copies to that playlist, or drop onto **+** to create, populate, and activate a new playlist.
- **File Explorer Drops:** drag audio files, folders, or supported playlist files from Windows Explorer into the track list, onto tabs, or onto **+**.
- **External Drag:** drag tracks to other foobar2000 components or external applications (advertises `DROPEFFECT_COPY` so dropping into Windows Explorer copies files rather than moving them out of your library).
- **Lock Protection:** autoplaylists without **Keep sorted** allow internal reordering when permitted; keep-sorted autoplaylists, special playlists, and locked playlists reject prohibited operations with a compact DPI-scaled vector not-allowed cursor.

---

## Custom Vertical Scrollbar and Scroll Memory

### Default and Thin Overlay Styles

Choose between two scrollbar styles in **Panel Settings → Advanced & Help → Appearance → Scrollbar style**:

- **Default (docked):** native-width themed vertical scrollbar with a subtle distinct track shade, a 1 px left vertical separator from the track list, symmetric antialiased chevrons, and proportional thumb sizing—composited cleanly over cover backgrounds when enabled.
- **Thin (overlay):** Windows 11-style auto-expanding overlay scrollbar rendered directly over the viewport in both Direct2D and GDI:
  - Collapses when idle into a sleek **3 logical px** rounded pill thumb (no track or arrows).
  - Smoothly expands on pointer hover/drag into a **12 logical px** semi-transparent rounded overlay track with an **8 logical px** thumb and symmetric antialiased arrows.
  - Rows, selections, group headers, and separators extend full width behind the bar, while rightmost column text and right-aligned group header text stay anchored left of the 12 px zone so text never shifts or gets covered.

### Interaction and Shortcuts

- **Smooth Eased Scrolling:** dragging the thumb, clicking arrows (line scroll), clicking the track (page scroll), and the mouse wheel all ease toward the target.
- **Shift+Click Jump:** `Shift`+click anywhere on the track or thumb to move the thumb straight to the pointer; keep holding to continue as a normal thumb drag.
- **Double-Click Shortcuts:** double-click the thumb to show the playing track; double-click an arrow to jump to the top or bottom.
- **Auto-Hide & Toggle:** hides automatically when all tracks fit. **Show scrollbar** in the context menus hides it permanently while keeping wheel, keyboard, and touch scrolling.

### Remembered Scroll Positions

- **Across Playlist Switches:** each panel remembers the top track/group and fractional scroll offset for every playlist it has shown (by GUID), restoring your exact place when switching back regardless of row height, font, DPI, or zoom.
- **Across Restarts:** each panel saves and restores the active playlist's track-list scroll position and the playlist tab strip's scroll position with the host layout.

---

## Hover Tooltips and Row Appearance

### Hover Tooltips

Tooltips are **disabled by default** and configured at the bottom of **Panel Settings → General**, offering two mutually exclusive modes (checking one switches directly from the other):

- **Enable track info hover tooltips:**
  - *Selected track (default target):* hovering any track shows the first selected track in playlist order, including off-screen tracks.
  - *Hovered track:* shows the track beneath the mouse cursor.
  - Supports live playback/stream metadata updates without flickering, monitor work-area clamping, multiline formats (`Enter` or `$char(10)`), configurable dwell time (100–5,000 ms), and **Tooltip opacity** (0–255).
- **Show tooltips for truncated text:**
  - Hovering over any truncated track cell (primary or extra line), truncated group header field, or truncated column header displays a compact single-line hover box anchored to the truncated text's starting X position with a vertical gap below (flipping above near the bottom edge).
  - Uses the regular panel font with DirectWrite rendering (matching symbols and CJK glyphs in playlist rows) and respects **Tooltip opacity**.

### Row Appearance and Corner Style

- **Two-Line Rows:** **Show Row Extra-Line Infos** displays each column's extra-line format directly below the primary line (centered on the row cover at automatic height, or set at a clean page margin in taller rows). Optional settings center single-line cells when their extra-line output is empty and render extra lines at full (100%) font size instead of 90%.
- **Minimum Row Height:** independent **Ungrouped** and **Grouped** overrides (1–300 px) let you dial in compact classic rows or roomy modern rows per view without changing group header heights.
- **Alternating Rows, Selection & Focus Outline:** alternating shading restarts within each group; selected rows default to a light selection tint (**Selection opacity** 60, up to 255 for opaque selection); the focused track shows a subtle 1 px outline (**Focus outline opacity** default 75) that stays visible when focus is elsewhere and closes cleanly beside leading/trailing artwork columns.
- **Corner Style (`Square` / `Rounded`):** **Panel Settings → General → Corner style** switches between the classic **Square** look and **Rounded** corners across the unified stadium search capsule, dropdown popups, Search History / Compact search / playlist overflow popups, search/tab/status button hover faces, cover artwork and placeholders, drag badges/previews, and hover tooltips.

---

## Track Operations and Context Menus

Right-clicking tracks opens the track menu, starting with **View**, **Show playback queue**, and a separator, followed by **Play**, **Selection…**, **Sort**, **Copy**, **Cut**, **Paste**, and native foobar2000 commands (Tagging, Convert, ReplayGain, Properties, Add to playback queue) with their shortcut labels. All eight Modern Playlist entries can be individually shown or hidden in **Preferences → Display → Context Menu**:

- **Selection… Submenu:**
  - *Crop:* keeps selected visible tracks and removes the other visible tracks.
  - *Remove:* removes selected visible tracks from the playlist (does not delete files).
  - *Add to…:* appends selected tracks to an existing playlist or a new one.
  - *Send to…:* replaces the destination playlist's contents with the selected tracks and activates it.
  - *Tags T→S / Tags S→T:* *(optional; enable in **Panel Settings → Advanced & Help → Chinese tag conversion**)* asynchronously converts configured tag fields of selected tracks between Traditional and Simplified Chinese via Win32 `LCMapStringEx`, automatically skipping non-Chinese text, Japanese Kana, Korean Hangul, and unchanged values.
- **Sort:** mirrors foobar2000's **Edit → Selection → Sort** submenu to sort only the selected tracks (grayed out when one track is selected or reordering is locked).
- **Show playback queue:** activates the read-only **Queue Content** special playlist.
- **View Submenu:** Panel Settings, Show Row Extra-Line Infos, Show scrollbar, Show status bar, Show search row, Search mode, Enable cover background, Show column headers, and Groups.

Right-clicking a column header opens the header menu: **Panel Settings**, **Show Row Extra-Line Infos**, **Show scrollbar**, **Show status bar**, **Show search row**, **Search mode**, and **Enable cover background**; then **Show NOW Playing** and **Refresh artwork**; then the **Header Bar**, **Groups**, and **Columns** submenus.

---

## Keyboard Shortcuts and Gestures

| Shortcut / Gesture | Target / Context | Action |
| --- | --- | --- |
| `Ctrl+F` | Anywhere in panel | Show and focus the search box, selecting its query. |
| `F3` | Anywhere in panel | Show or hide the search row. |
| `Ctrl+N` | Panel | Create and activate a new playlist. |
| `Ctrl+T` | Panel | Toggle column headers. |
| `Tab` | Playlist / header / manager | Toggle playlist tabs (moves focus inside the search row). |
| `F2` | Playlist / header / manager | Rename the active playlist in place (opens rename dialog when manager is hidden). |
| `F5` | Panel | Refresh artwork (clears RAM & disk caches) and cover backgrounds. |
| `Ctrl+Wheel` / Pinch | Panel | Zoom the panel 50%–250% in 10% steps *(when enabled in **Advanced & Help**)*. |
| `Middle-Click` | Tabs, status bar, header, or track list | Open the themed playlist overflow list. |
| `Mouse Wheel` | Playlist tab bar | Switch to the previous / next playlist. |
| `Shift+Wheel` | Playlist tab bar | Scroll overflowing playlist tabs without switching. |
| `Double-Click` | Column header divider | Auto-fit the left column strictly to its content. |
| `Double-Click` | Status count or scrollbar thumb | Show the playing track. |
| `Double-Click` | Scrollbar arrow | Jump to the top / bottom. |
| `Shift+Click` | Scrollbar track or thumb | Move the thumb straight to the pointer. |
| `Double-Click` | Playlist tab | Rename the playlist in place. |
| `Double-Click` | Group header | Collapse / expand the group. |
| `Enter` | Track list | Play the focused track. |
| `Enter` | Search box | Execute or refresh the current search immediately. |
| `Delete` | Track list | Remove selected visible tracks from the playlist. |
| `Delete` | Search History popup | Delete the highlighted history entry. |
| `Ctrl+A` | Track list | Select all visible tracks. |
| `Ctrl+C` / `Ctrl+X` | Track list | Copy / cut selected tracks. |
| `Ctrl+V` | Track list | Append tracks from the clipboard. |
| `Ctrl+Z` / `Ctrl+Y` | Track list | Undo / redo playlist edits. |
| `Alt+Up` / `Alt+Down` | Track list | Nudge selected tracks up / down. |
| `Left` / `Right` | Tab bar | Switch to the adjacent playlist. |
| `Home` / `End` | Tab bar | Jump to the first / last playlist. |
| `Escape` | Track list | Cancel typing search, a column drag, or a track drag. |
| `Escape` | Search box | Clear the search text. |
| `Alt+A` / `Alt+R` / `Alt+I` / `Alt+X` | Panel Settings | Apply / Reset / Import… / Export… from anywhere in the dialog. |

---

## Building and Validation

### Windows: MSBuild (Recommended)

Requires Microsoft C++ build tools with the **MSVC v145** toolset, MSBuild, and a Windows SDK. From a Visual Studio Developer Command Prompt or PowerShell:

```powershell
msbuild foo_modernplaylist.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /v:minimal
```

Output: `build/x64/Release/foo_modernplaylist.dll`. Win32 and Debug configurations are also available; match foobar2000's architecture.

---

## Credits

- Built with the foobar2000 SDK, PFC, Columns UI SDK, and Windows APIs. This component is provided as-is for educational and personal use.
