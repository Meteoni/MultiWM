# Using MultiWM

For the hotkeys, see the [readme](../README.md#hotkeys).

## Layouts

Each virtual desktop has its own layout on each monitor. Change it with Alt+L or from the tray menu.

- **BSP**: a new or restored window splits the focused or biggest tile. MultiWM tries both directions, then each other tile until one fits, before going to Overflow. Closing or minimizing a window gives its space to its neighbour.
- **Dwindle**: each new window takes half of the previous window's space.
- **Master + Stack**: one main window, the others stacked beside it (vertical) or below it (horizontal).
- **Columns / Rows**: windows side by side, or one above the other.
- **Monocle**: every window fills the screen.
- **Floating**: no tiling.

## Dragging windows

Drag a tiled window onto another to swap them. With no tile under the pointer, it returns to its own. To float every window you drag instead, set **Tiled Window Drag Action** under Window Behavior.

In BSP, drop near a tile's edge to split it in that direction, or in the center to swap. For two windows that share a divider, a perpendicular edge rotates their split and the rest of the tile swaps them. Each window carries its saved share. Adjust **BSP Split Edge Size** under Window Behavior, or set it to 0 to always swap. Adaptive dividers can make room as long as the dragged window overlaps the requested edge of the original tile.

The preview fills the destination of the dragged window and outlines the destination of the other one, each with its app icon. When a drop would snap the dragged window back, both shapes mark its original tile. Customize it under Appearance > **Drag Preview**.

## Floating and pausing

Alt+F floats the focused window. In Automatic mode it is centered. In Manual mode it goes back to where it was before Alt+T tiled it.

Alt+U pauses tiling on the current workspace, so you can move windows freely. The tray icon is dimmed, and in Automatic mode new windows are centered, as in the Floating layout. Alt+U again resumes tiling with the remembered order and sizes. The next pause puts each window back where you left it, so Alt+U switches between the tiles and your own arrangement. The first pause leaves windows where they are, or in Manual mode, puts them back where they were before Alt+T tiled them.

While paused or in the Floating layout, Alt+F leaves a window where it is and marks it to stay floating when tiling resumes.

## Manual mode

Automatic mode tiles windows as they appear. In Manual mode, only Alt+T does. Switch with Alt+R, or choose the mode MultiWM starts in under General.

Turn on **Tile Workspace Toggles** to make Alt+T a toggle: pressing it again puts the windows back where they were and dims the tray icon. The next Alt+T tiles them again in that layout. Changing the layout also tiles them, in the one you pick.

## When a window doesn't fit

In Automatic mode, a window over the limit, or one that can't fit, floats by default. Under Workspace > **Overflow**, you can send it to another monitor or to a new virtual desktop instead. New desktops stay after their windows close, and after MultiWM is removed. Close the ones you no longer need in Task View.

## Arrow keys and closing windows

With **Arrow Key Shortcuts** on, Alt+Shift+Arrow swaps a tiled window with its neighbor and moves a floating one by one step. With Alt+Shift+Win, Right and Down make the window bigger, and Left and Up make it smaller. **Leave Arrow Keys to App**, in a window rule, leaves these hotkeys to that app.

**Close Focused Window** does the same as Alt+F4. It has no key until you choose one. **Leave Close Key to App** leaves it to an app.

## Border colors

The focused window's border has your accent color. Windows pinned to all desktops have a second color, even while they have focus. If you leave the second color blank, it is the first with its hue turned 60 degrees, so blue gives purple. Other windows' borders are black, or Windows' inactive accent color if you set one (`AccentColorInactive` under `HKCU\Software\Microsoft\Windows\DWM`).

Choose the colors, or turn this off, under Appearance > **Border Color**. Turn off other mods that color borders, such as Windows 11 Accent Window Border, as both would write the same border. With MultiWM Companion on, apps can't replace these colors.

Windows may refuse to color the border of a window that runs as administrator, unless MultiWM does too.

## Tray icon

The tray icon shows the layout of the active workspace. It is dimmed while MultiWM isn't tiling it: when paused, or in Manual mode before Alt+T. Its menu changes the layout and the mode.

## Diagnostic reports

Choose a key for **Write Diagnostic Report** under Hotkeys, and press it when the problem shows. The report is saved in `Documents\MultiWMDiagnostics`, or the folder you set under Diagnostics.

Reports include window titles and app paths. Look through one before you share it.
