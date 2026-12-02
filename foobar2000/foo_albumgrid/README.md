# Album Grid (`foo_albumgrid`)

A Media Library viewer for foobar2000 v2 that brings back the cover-grid view
Facets used to give you: every album **and** single in your library as a tile
with its cover, title, artist and date.

Built against the foobar2000 SDK 2026-10-01, targeting foobar2000 v2.0+.

## Install

The built component is already installed at:

```
%APPDATA%\foobar2000-v2\user-components-x64\foo_albumgrid\foo_albumgrid.dll
```

To install it on another machine, use **Preferences → Components → Install…**
and point it at `foo_albumgrid.dll` (or drag the DLL onto that page), then
restart foobar2000.

## Using it

Two ways to get the grid on screen:

* **As a window** — `Library → Album Grid` opens it as a standalone window.
* **As a panel** — `Preferences → Display → Default User Interface → Layout`,
  right-click the panel you want to replace → `Replace UI Element…` →
  *Media Library Viewers* → **Album Grid**.

### The bar at the top

| Control | What it does |
| --- | --- |
| **Filter** field | Narrows the grid as you type. Words are ANDed and matched against title, artist and date, so `wu 36` finds *Enter the Wu-Tang (36 Chambers)*. |
| **Sort: …** button | Opens the sort menu, including **Reverse order**. |
| Album count | How many tiles are showing, and out of how many when a filter is active. |

Hide the bar with right-click → `Album Grid` → `Show filter bar` (the setting
is per panel).

### The details drawer

The strip along the bottom shows whatever tile has the focus: its cover at a
higher resolution than the grid thumbnail, the album title, artist, track
count, running time, year and genre, and the full track list with numbers and
durations.

| Action | Result |
| --- | --- |
| Drag the splitter | Resize the drawer (height is saved per panel) |
| Wheel over the drawer | Scroll the track list |
| Click a track | Select it |
| Double-click a track | Play the album starting from that track |
| Right-click a track | The standard track context menu for that one track |
| Ctrl + D | Show or hide the drawer |

The grid and the drawer each have their own scrollbar, covering only their own
region.

### Controls

| Action | Result |
| --- | --- |
| Click | Select a tile (Ctrl / Shift extend the selection) |
| Double-click, middle-click, Enter | Send the album(s) to the target playlist and play |
| Right-click | Playback commands (the standard track context menu) plus view options |
| Arrows / Page / Home / End | Move around |
| Ctrl + A | Select all |
| Ctrl + F | Jump to the filter field |
| Tab | Toggle focus between the grid and the filter field |
| Esc | Clear the filter |
| Ctrl + mouse wheel | Zoom the thumbnails |
| Type letters | Jump to the first album starting with them |
| F5 | Rebuild the album list |

### View options (right-click → Album Grid)

* **Thumbnail size** — Tiny (80 px) through Huge (320 px)
* **Sort by** — artist then date, album title, date newest/oldest first, date
  added newest/oldest first, track count, random; plus **Reverse order**

#### A note on "date added"

foobar2000 has no built-in date-added field. `%added%` comes from the
**Playback Statistics** component, which is not part of a stock install. When
it is missing, Album Grid sorts by the file's own timestamp instead —
creation time where the filesystem has it, last-modified otherwise — and says
so once in the console. For most libraries that is close to the date added,
since it reflects when the file was written to disk. Install Playback
Statistics if you want true library-added times.
* **Show title / artist / date** — toggle each text line
* **Show filter bar**, **Clear filter**, **Show details drawer**, **Refresh now**

These are stored per panel, so two Album Grid panels can be configured
differently.

## Title formatting

The patterns live in **Preferences → Advanced → Display → Album Grid**:

| Entry | Default |
| --- | --- |
| Album grouping pattern | `$if2(%album artist%,%artist%)\|$if2(%album%,%title%)\|$if2(%date%,)` |
| Tile line 1 (title) | `$if2(%album%,%title%)` |
| Tile line 2 (artist) | `$if2(%album artist%,%artist%)` |
| Tile line 3 (date) | `$left(%date%,4)` |
| Target playlist for "Play" | `Album Grid` |

The grouping pattern is what makes singles work: a track with no `%album%`
falls back to `%title%`, so loose singles each get their own tile instead of
being lumped together. Change line 3 to `%date%` if you want the full date
rather than just the year.

"Play" reuses one playlist (named by the last entry above) instead of
clobbering whatever playlist you had active.

## Building

```powershell
msbuild foo_albumgrid.sln /p:Configuration=Release /p:Platform=x64
```

The solution pulls in `foobar2000_SDK`, `pfc` and
`foobar2000_component_client` from this SDK tree and links
`shared-x64.lib`. Win32 and x64, Debug and Release are configured.

**No ATL or WTL needed.** The SDK's sample components use ATL/WTL (via
`helpers/` and `libPPUI/`), which require the Visual Studio ATL workload plus a
separate WTL download. This component deliberately uses plain Win32 window
code instead, so it builds with nothing but "Desktop development with C++".

## How it works

* `collect.cpp` — snapshots the Media Library on the main thread, then groups,
  formats, widens and sorts it on a worker thread (`fb2k::inWorkerThread`) so a
  large library doesn't freeze the UI. Results come back via
  `fb2k::inMainThread`.
* `grid.cpp` — the grid window. Plain Win32, double-buffered GDI.
* Covers are loaded through `fb2k::imageLoader`, the core's async,
  already-cached, already-resized image service — so artwork appears
  progressively while scrolling and the component adds no decoding of its own.
  Retained thumbnails are capped at roughly 160 MB, with the core's own cache
  behind that.
* `element.cpp` — the `ui_element_v2` registration and per-instance config
  serialization (version 3; version 1 and 2 layouts still load and take
  defaults for the newer fields).
* The drawer's cover is a second, higher-resolution `imageLoader` request made
  120 ms after the focus settles, so arrow-keying through the grid doesn't
  queue a full-size decode per tile. Until it arrives the grid thumbnail's
  source image is used.
* Each tile's running time and genre are computed on the worker thread during
  grouping, so opening the drawer costs only the track-list formatting.

### What makes scrolling cheap

The first version re-resampled every visible cover with GDI+ bicubic on every
single frame and repainted the whole panel for every scroll step, every cover
that finished loading and every change of the hovered tile. Four changes fixed
that:

1. **Pre-scaled thumbnails.** Each cover is resampled once, into a GDI DIB
   sized exactly as it will be drawn (`ensureThumb`). Painting a cell is then a
   `BitBlt`, and GDI+ is out of the scroll path entirely. Thumbnails are
   dropped and rebuilt when the tile size, DPI or colour scheme changes.
2. **Scroll by blitting.** `setScrollPos` shifts the back buffer and the window
   together (`BitBlt` + `ScrollWindowEx`), so only the strip that came into
   view is painted. `onPaint` honours `ps.rcPaint` and draws just the rows that
   intersect it, instead of all visible rows.
3. **Targeted invalidation.** Hover changes, focus changes, plain-click
   selection changes and each arriving cover invalidate only the cells
   involved. A library of 3000 albums loading its art used to force 3000
   full-panel repaints.
4. **No load floods mid-fling.** While the view is moving, the grid takes
   covers the core already has decoded but queues no new loads; it catches up
   110 ms after scrolling stops.

Text is also pre-widened to UTF-16 on the worker thread and every brush the
paint path needs is created once per colour change, so drawing a cell allocates
nothing.

## Files

| File | Contents |
| --- | --- |
| `main.cpp` | Component version, Advanced Preferences entries, GDI+ startup |
| `grid.h` | Data model, config, window and element declarations |
| `collect.cpp` | Library → album list, grouping and sorting |
| `grid.cpp` | The grid window: paint, layout, scrolling, filter bar, input, context menu |
| `element.cpp` | `ui_element` / `ui_element_instance` implementation |
