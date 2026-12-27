# MultiWM

MultiWM is a continuation of the original [Tiling Helper](https://windhawk.net/mods/tiling-helper) by [U2X1](https://github.com/u2x1).

MultiWM is a Windhawk mod instead of a standalone app. To run it, download Windhawk [here](https://github.com/ramensoftware/windhawk).

A lightweight, low-cortisol window manager for Windows 11 with true per-virtual-desktop layouts - 
including floating - and simple, predictable controls. 

![GIF](https://raw.githubusercontent.com/Meteoni/meteoni-assets/main/MultiWM/MultiWM.gif)

*Shown with the [MultiWM Companion](#optional-multiwm-companion) and [MultiWM Animations](#optional-multiwm-animations) add-ons. Alt+E is a [Virtual Desktop Helper](https://windhawk.net/mods/virtual-desktop-helper) hotkey, and Alt+Shift+Arrow needs **Arrow Key Shortcuts** turned on.*

## Notes
- *This repository is used to store the source code of MultiWM only. Contributions are welcome.*
- *Source amalgamation in this project is done automatically through [WHAM](https://github.com/Meteoni/WHAM-VSCode). Download [WHAM on VSCode Marketplace.](https://marketplace.visualstudio.com/items?itemName=meteoni.windhawk-amalgamation)*
- *MultiWM's virtual-desktop notification integration is based on [Taskbar Desktop Indicator by Simon Benedict](https://github.com/ramensoftware/windhawk-mods/blob/main/mods/taskbar-desktop-indicator.wh.cpp) (MIT).*

## Features
- **First-class floating** - use Floating as a whole-workspace layout 
or float individual windows while retaining useful geometry.
- **Automatic or Manual management** - let MultiWM continuously discover 
and migrate windows, or keep explicitly tiled groups under your control.
- **True virtual-desktop layouts** - uses Windows' existing virtual desktops 
instead of implementing a separate desktop system.
- **Event-driven** - changes are signaled through native events rather than 
continuous polling.

## Source layout

Windhawk builds a mod from one source file. `src/multiwm/multiwm.cpp` holds the mod's
metadata and settings, and includes the headers below in a fixed order; WHAM
combines them into `output/multiwm/multiwm.wh.cpp`. Each header is a chapter of that one
file, so build `src/multiwm/multiwm.cpp` rather than a header on its own.

```
src/
  multiwm/
    multiwm.cpp   Windhawk metadata, settings schema, entry points, include order
    core/         shared types, settings, messages, WM thread state
    model/        Workspace and WorkspaceRepository
    layout/       rectangle math, constraint planning, resize learning
    placement/    floating geometry, applying layouts, conformance leases
    reconcile/    discovery, moving windows between workspaces, window routing and overflow
    commands/     hotkey/tray commands and drag/resize gestures
    platform/     Windows APIs: windows, monitors, WinEvents, virtual desktops
    app/          settings loading, tray UI, overlays (drag preview, toasts),
                  diagnostics, WM thread lifecycle
    windhawk/     Windhawk's standard tool-mod launcher
  companion/      MultiWM Companion entry point, snapshot reader and show hooks
  animations/     MultiWM Animations, a separate mod that also works without MultiWM
  shared/         rule matching, companion snapshot layout, geometry and size limits
tests/            regression suites (run with tests/run.ps1)
```

Start with [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for how the pieces fit
together, then [CONTRIBUTING.md](CONTRIBUTING.md) for coding rules, units, the
glossary, and testing.

## Layouts
- Floating
- Master + Stack (vertical or horizontal)
- Dwindle
- BSP (new and restored windows split the focused or biggest tile, trying both directions, then each other tile until one fits, before going to Overflow; closing or minimizing a window gives its space to its neighbour)
- Columns / Rows
- Monocle

## Getting Started
Drag a tiled window onto another to **swap them**. With no tile under the pointer, it returns to its own. To float a window, press Alt+F, or set **Tiled Window Drag Action** under Window Behavior to float every window you drag. In BSP, drop near an edge to split the target tile in that direction, or in the center to swap. Adaptive dividers can make room as long as the dragged pane overlaps the requested edge of the original tile. The preview fills the destination of the dragged window and outlines the destination of the other window. App icons identify each destination, and App Icon Size controls their size. When a drop would snap the dragged window back, both shapes mark its original tile. Adjust **BSP Split Edge Size** under Window Behavior and customize the hint under **Appearance > Drag Preview** in Windhawk. With edge zones enabled, windows sharing a divider rotate the split on perpendicular edge drops. The rest of the tile swaps them. Each window carries its saved share.

Hotkeys tile, pause and float windows, change layouts, and move and resize the focused window. See [Hotkeys](#hotkeys) for the full list.

Alt+U pauses tiling on the current workspace. You can move windows freely, and in Automatic mode new windows are centered as in the Floating layout. The tray icon shows the layout dimmed. Alt+U again resumes tiling with the remembered order and sizes. The next pause puts each window back where you left it, so Alt+U switches between the tiles and your own arrangement. The first pause leaves windows where they are. In Manual mode, it restores their positions from before Alt+T tiled them. While paused or in the Floating layout, Alt+F leaves a window where it is and marks it to stay floating when tiling resumes. On a tiled window, Alt+F in Manual mode puts it back where it was before Alt+T tiled it; in Automatic mode it centers the window.

In Manual mode, turn on **Tile Workspace Toggles** to make Alt+T a toggle: pressing it again puts the windows back where they were, and the tray icon shows the layout dimmed. The next Alt+T tiles them again in that layout; changing layout (Alt+L or the tray menu) also tiles them, in the layout you pick.

MultiWM colors window borders: the focused window's in your accent color, and windows pinned to all desktops in a
second color, even while they have focus. Other windows' borders are black, or Windows' inactive accent color
(`AccentColorInactive` under `HKCU\Software\Microsoft\Windows\DWM`) if you set one, as the Windows 11 Accent Window
Border mod does. Choose the colors, or turn this off, under Appearance > **Border Color**.
Leave a color blank and MultiWM picks it: the second is the first with its hue turned 60 degrees, as Material Design
derives a second accent, so the two look related yet differ (blue gives purple). Windows draws these borders, so a color moves and closes with
its window. Turn off other mods that color borders, such as Windows 11 Accent Window Border, as both would write the
same border. Windows may refuse an elevated window's border unless MultiWM runs in `windhawk-mod-uiaccess.exe`.
With the companion installed, apps can't replace these colors.

A small tray indicator shows the active workspace layout, dimmed while MultiWM isn't tiling it (paused, or in Manual mode before Alt+T), and provides quick access to layouts and management mode.

## Optional MultiWM Animations

[MultiWM Animations](src/animations/multiwm-animations.cpp) is a separate mod with
Hyprland-style animations for opening, closing, minimizing and moving windows. It
doesn't need MultiWM; with it, tiles glide together and new windows animate
straight into their tile.

## Optional MultiWM Companion

[MultiWM Companion](src/companion/multiwm-companion.cpp) is a separate mod that
reduces opening and restoration jumps in Automatic mode. It reads MultiWM's
published rectangles, including your gap and insets, and prepares a window
before supported show/restore operations. In Manual mode it passes calls through.

Restore hints use the window's saved slot and weights, cached size limits, and
measured resize borders. New windows also respect live minimum/maximum sizes
and DPI scaling. Definite local overflow floats can be centred early; general
geometry-based overflow and routing to another monitor can still need correction.
Known tiled windows shown on another desktop or monitor can use that workspace's
insertion tile; explicitly floated windows retain their treatment. A window minimized
on another desktop restores into its own tile there. Hidden arrivals
follow the configured destination insertion position, including after focus.
Both mods must use snapshot ABI major 12. Update MultiWM to 1.18.3 and Companion to
0.6.0 together. Older major versions give no companion hints.

Build the companion separately; WHAM produces
`output/companion/multiwm-companion.wh.cpp`. The companion requires a running
MultiWM and does not replace its membership, layout or conformance handling.

For runtime measurements, configure **Write Diagnostic Report** in the hotkey
settings and use the shortcut. Reports include companion ABI/liveness state and
rebuild costs. See [the plan](docs/VFX_COMPANION_PLAN.md) for known limitations
and the remaining live-check checklist.


## Also check out
- [Virtual Desktop Helper by u2x1](https://windhawk.net/mods/virtual-desktop-helper)
- [Taskbar Desktop Indicator by Simon Benedict](https://windhawk.net/mods/taskbar-desktop-indicator)
- [GNOME-like dynamic virtual desktops by Giggig](https://windhawk.net/mods/gnome-dynamic-desktops)

## Hotkeys

| Hotkey | Action |
|---|---|
| Alt+T | Tile the workspace |
| Alt+U | Pause or resume tiling on this workspace |
| Alt+L | Change layout |
| Alt+M | Make the focused window the master |
| Alt+, / Alt+. | Move the focused window back / forward in the order (BSP: rotate its split counter-clockwise / clockwise) |
| Alt+= / Alt+- | Grow / shrink the focused window |
| Alt+0 | Reset its size |
| Alt+F | Float the focused window |
| Alt+R | Switch between Automatic and Manual mode |
| Alt+Arrow | Move focus |
| Alt+Shift+Arrow | Move the focused window: a tiled window swaps with its neighbor; a floating one moves by one step |
| Alt+Shift+Win+Arrow | Resize the focused window: Right and Down make it bigger; Left and Up make it smaller |

The arrow-key hotkeys are off by default. Turn on **Arrow Key Shortcuts** under Hotkeys to use them. A window rule with **Leave Arrow Keys to App** leaves them to that app.

If another program already uses one of these shortcuts, a toast names it.

**Close Focused Window** (as Alt+F4) has no key until you choose one. **Leave Close Key to App** leaves it to an app.
