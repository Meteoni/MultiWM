# <img src="docs/branding/MultiWM-two-band-asterisk-24px.svg" width="40" align="absmiddle" alt=""> MultiWM

A tiling window manager for Windows 11 that works with Windows' own virtual desktops. Every desktop has its own layout on every monitor.

![Windows tiling, swapping places and moving between virtual desktops](https://raw.githubusercontent.com/Meteoni/meteoni-assets/main/MultiWM/MultiWM.gif)

## Download

Download the ZIP from [the latest release](https://github.com/Meteoni/MultiWM/releases/latest), extract it, and run `MultiWM.exe`. There is nothing else to install.

Keep the `app` folder beside `MultiWM.exe`. Your settings are in the `data` folder, so keep that too when you update.

### Already using Windhawk?

MultiWM is also a [Windhawk](https://windhawk.net/) mod. Install [MultiWM](https://windhawk.net/mods/multiwm) from the catalog, and any of the [other mods](#whats-included) you want. Don't run the same mod in both Windhawk and the MultiWM app.

## Features

* Eight layouts: BSP, Dwindle, Master + Stack (vertical or horizontal), Columns, Rows, Monocle and Floating.
* New windows are tiled as they open, or only when you ask in Manual mode.
* Drag a window to swap it with another or split a tile, with a preview of where it will land.
* Float a single window or a whole desktop, and pause tiling at any time.
* Layouts return when you reconnect a monitor.
* Window rules for apps that should float, stay out of tiling, or open on a certain desktop or monitor.
* A settings page for every option, with no configuration file to write.

[Using MultiWM](docs/USAGE.md) explains layouts, dragging, pausing and Manual mode.

## Hotkeys

| Hotkey | Action |
|---|---|
| Alt+T | Tile the workspace |
| Alt+U | Pause or resume tiling on this workspace |
| Alt+L | Change layout |
| Alt+F | Float the focused window |
| Alt+M | Make the focused window the master |
| Alt+, / Alt+. | Move the focused window back / forward in the order (in BSP, rotate its split) |
| Alt+= / Alt+- | Grow / shrink the focused window |
| Alt+0 | Reset its size |
| Alt+R | Switch between Automatic and Manual mode |
| Alt+Arrow | Move focus * |
| Alt+Shift+Arrow | Move the focused window * |
| Alt+Shift+Win+Arrow | Resize the focused window * |

\* Off by default. Turn on **Arrow Key Shortcuts** under Hotkeys in the settings.

All of them can be changed. If another program already uses one, MultiWM tells you which.

## What's included

The MultiWM app is a set of mods that work well together. Turn each one on or off on its Home page.

| Mod | What it does |
|---|---|
| [MultiWM](https://windhawk.net/mods/multiwm) | Tiles your windows. |
| [MultiWM Companion](https://windhawk.net/mods/multiwm-companion) | Opens windows directly in their tile, without a jump. |
| [MultiWM Animations](https://windhawk.net/mods/multiwm-animations) | Animates windows as they open, close, minimize and move, in the style of Hyprland or niri. |
| [Virtual Desktop Helper](https://windhawk.net/mods/virtual-desktop-helper) by [u2x1](https://github.com/u2x1) | Adds hotkeys to switch virtual desktops and move windows between them. |
| [Virtual Desktop Indicators](https://windhawk.net/mods/virtual-desktop-indicators) | Shows the current virtual desktop on the taskbar. |
| [Custom Border Width](https://windhawk.net/mods/custom-border-width) | Sets how thick window borders are, so the focused window is easier to see. |

## Troubleshooting

* **A window that runs as administrator isn't tiled:** turn on **Administrator** under **Startup** in the MultiWM app.
* **Something else:** see the [known issues](docs/KNOWN_ISSUES.md), then [report it](https://github.com/Meteoni/MultiWM/issues). A [diagnostic report](docs/USAGE.md#diagnostic-reports) helps.

## Contributing

Pull requests are welcome. Start with [the architecture](docs/ARCHITECTURE.md), then [the contributing guide](CONTRIBUTING.md). [WHAM](https://marketplace.visualstudio.com/items?itemName=meteoni.windhawk-amalgamation) combines the source files into the mods, and [Windstrap](https://github.com/Meteoni/Windstrap) builds the app from them.

## Credits

* MultiWM continues [Tiling Helper](https://windhawk.net/mods/tiling-helper) by [u2x1](https://github.com/u2x1).
* Virtual desktop notifications, and the original Virtual Desktop Indicators, are based on [Taskbar Desktop Indicator](https://windhawk.net/mods/taskbar-desktop-indicator) by Simon Benedict.
* The app runs on the engine of [Windhawk](https://github.com/ramensoftware/windhawk) by Ramen Software.

## License

The source code in this repository is under the [MIT license](LICENSE). The MultiWM app also includes Windhawk's engine and Windstrap, which are under GPL-3.0. Their licenses are in its `app/licenses` folder.
