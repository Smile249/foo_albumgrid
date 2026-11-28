# Album Grid

A foobar2000 v2 component that brings back browsing your library by album
cover, the way Facets used to — a grid of every album **and** single, each tile
showing its cover, title, artist and date, with a details drawer for the
selected album.

foobar2000 v2 has no built-in cover grid and no surviving Facets-style
component, so this fills that gap.

<!-- Add a screenshot here once you have one:
![Album Grid](docs/screenshot.png)
-->

## Features

- **Every album and single as a tile** — loose tracks with no `%album%` tag
  fall back to their title, so singles get their own tile instead of being
  lumped into one nameless pile.
- **Filter as you type** — words are ANDed and matched against title, artist
  and date, so `wu 36` finds *Enter the Wu-Tang (36 Chambers)*.
- **Eight sort orders** plus a reverse toggle: artist, album title, date,
  date added, track count, random.
- **Details drawer** — the focused album's cover at higher resolution, its
  running time, year and genre, and the full track list. Double-click a track
  to play from there; right-click one for the standard foobar2000 menu.
- **Follows your theme**, dark mode included, using the Default UI's own
  colours and fonts.
- **Built for large libraries** — grouping and sorting happen off the main
  thread, covers come from the core's own async image cache, thumbnails are
  pre-scaled once, and scrolling blits instead of re-rendering.
- **Configurable per panel**, so two Album Grid panels can show different
  things.

## Install

Download `foo_albumgrid.dll` from the
[Releases](../../releases) page, then in foobar2000 go to
**Preferences → Components → Install…** and point it at the DLL (or just drag
the DLL onto that page). Restart when prompted.

The build is **x64**, for foobar2000 2.0 or newer.

Then either:

- **`Library → Album Grid`** to open it as a window, or
- **`Preferences → Display → Default User Interface → Layout`**, right-click
  the panel you want to replace → `Replace UI Element…` → *Media Library
  Viewers* → **Album Grid**.

## Building

Needs Visual Studio 2022 with the **"Desktop development with C++"** workload.
No ATL, no WTL, no extra downloads — see below.

```powershell
git clone https://github.com/Smile249/foo_albumgrid.git
cd foo_albumgrid\foobar2000\foo_albumgrid
msbuild foo_albumgrid.sln /p:Configuration=Release /p:Platform=x64
```

The output lands in `foobar2000\foo_albumgrid\x64\Release\foo_albumgrid.dll`.
Win32 and Debug configurations are set up too.

The foobar2000 SDK is vendored in this repository, so the clone builds as-is
with nothing else to fetch.

### Why no ATL or WTL

The SDK's own sample components build on ATL and WTL through `helpers/` and
`libPPUI/`. ATL needs a separate Visual Studio workload and WTL is a separate
download, which is a lot of setup for one panel. Album Grid implements its
`ui_element_v2` and its window in plain Win32 instead, and uses Advanced
Preferences rather than a preferences dialog so it needs no dialog resource.

## Documentation

[**foobar2000/foo_albumgrid/README.md**](foobar2000/foo_albumgrid/README.md)
has the full keyboard and mouse reference, the view options, the title
formatting patterns and their defaults, and notes on how the painting and
artwork pipeline work.

## Repository layout

| Path | What it is |
| --- | --- |
| `foobar2000/foo_albumgrid/` | **This component.** The only code that is mine. |
| `foobar2000/SDK/`, `pfc/`, `foobar2000/shared/`, `foobar2000/foobar2000_component_client/` | foobar2000 SDK — required to build |
| `foobar2000/helpers/`, `libPPUI/`, `helpers-mac/`, `foo_sample/`, `foo_input_validator/` | rest of the SDK drop, unused here but left intact |

## License

The Album Grid component — everything under `foobar2000/foo_albumgrid/` — is
MIT licensed. See [LICENSE](LICENSE).

The rest of the repository is the foobar2000 SDK by Peter Pawlowski,
redistributed under its own terms: [sdk-license.txt](sdk-license.txt),
[pfc/pfc-license.txt](pfc/pfc-license.txt),
[libPPUI/libPPUI-license.txt](libPPUI/libPPUI-license.txt).

Not affiliated with or endorsed by the foobar2000 project.
