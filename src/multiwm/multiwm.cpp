// ==WindhawkMod==
// @id              multiwm
// @name            MultiWM
// @description     Lightweight, low-cortisol window manager with true per-virtual-desktop layouts. 
// @version         1.18.3
// @author          meteoni
// @github          https://github.com/Meteoni
// @license         MIT
// @include         windhawk.exe
// @include         windhawk-mod.exe
// @include         windhawk-mod-uiaccess.exe
// @compilerOptions -lole32 -loleaut32 -luuid -ldwmapi -lversion -lgdi32 -ladvapi32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
## Recommended Add-ons
- [Virtual Desktop Helper by u2x1](https://windhawk.net/mods/virtual-desktop-helper) for switching and moving windows between virtual desktops.
- [Virtual Desktop Indicators](https://windhawk.net/mods/virtual-desktop-indicators) for taskbar workspace markers. Original by Simon Benedict.
- [Custom Border Width](https://windhawk.net/mods/custom-border-width) to make focused and pinned window borders easier to see. 
- [MultiWM Companion](https://windhawk.net/mods/multiwm-companion) to let windows open in their tiles directly without a jump. 
- [MultiWM Animations](https://windhawk.net/mods/multiwm-animations) for Hyprland-style animations when windows open, close, minimize and move.

# MultiWM

A lightweight, low-cortisol window manager for Windows 11 with true per-virtual-desktop layouts (floating included). 

![GIF](https://raw.githubusercontent.com/Meteoni/meteoni-assets/596b5d573d6dbd396c3ebbe8cad669c80df98ed3/MultiWM/MultiWM.gif)

*Shown with the MultiWM Companion and MultiWM Animations add-ons. Alt+E is a [Virtual Desktop Helper](https://windhawk.net/mods/virtual-desktop-helper) hotkey, and Alt+Shift+Arrow needs **Arrow Key Shortcuts** turned on.*

MultiWM is a continuation of the original [Tiling Helper](https://windhawk.net/mods/tiling-helper) by [u2x1](https://github.com/u2x1).

## Notes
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

## Layouts
- **Floating**: no tiling. 
- **Master + Stack**: one main window, the others stacked beside it. 
- **Columns / Rows**: windows side by side. 
- **Monocle**: every window fills the screen.
- **Dwindle**: each new window takes half of the previous window's space.
- **BSP**: a new window splits a specified tile in half.
  - Drag a window onto a tile's edge to split, or onto its center to swap. For two windows sharing a divider, a perpendicular edge rotates their split and a parallel edge swaps them.

## Getting Started
Drag a tiled window onto another to **swap them**. The preview fills the destination of the dragged window and outlines the destination of the other window. With no tile under the pointer, it returns to its own. To float a window, press Alt+F, or set Window Behavior > **Tiled Window Drag Action** to float every window you drag.

Hotkeys tile, pause and float windows, change layouts, and move and resize the focused window. They are listed under **Hotkeys** at the end.

In Manual mode, turn on **Tile Workspace Toggles** to make Alt+T a toggle: pressing it again puts the windows back where they were and dims the tray icon until you tile again.

MultiWM colors the focused window's border, and the borders of windows pinned to all desktops in a second color. Choose the colors, or turn this off, under Appearance > **Border Color**. With the companion installed, apps can't replace these colors.

A small tray indicator shows the active workspace layout, dimmed while MultiWM isn't tiling it (paused, or in Manual mode before Alt+T), and provides quick access to layouts and management mode.

With **Overflow Action** set to **New desktop**, MultiWM creates virtual desktops. They stay after their windows close, and after MultiWM is removed. Close the ones you no longer need in Task View.

## Contributing
MultiWM has a dedicated [GitHub repository](https://github.com/Meteoni/MultiWM)! Pull requests are welcome!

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
| Alt+Shift+Arrow | Move the focused window |
| Alt+Shift+Win+Arrow | Resize the focused window |

The arrow-key hotkeys are off by default. Turn on **Arrow Key Shortcuts** under Hotkeys to use them.

If another program already uses one of these shortcuts, a toast names it.

*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- general:
  - DefaultWindowManagementMode: automatic
    $name: Default Window Management Mode
    $description: Automatic adds windows as they appear. Manual adds them when you choose Tile Workspace.
    $options:
      - manual: Manual
      - automatic: Automatic
  - AutomaticNewWindowPosition: after_focused
    $name: Automatic Window Insertion Position
    $options:
      - after_focused: After focused / Focused tile (BSP)
      - last_slot: Last slot / Biggest tile (BSP)
  - ShowTrayIcon: true
    $name: Show Tray Icon
  - TrayClickAction: context_menu
    $name: Tray Icon Click
    #! $showIf: {ShowTrayIcon: true}
    $options:
      - context_menu: Open context menu
      - cycle_layout: Switch layout
  $name: General

- windowBehavior:
  - MouseMoveBehavior: swap
    $name: Tiled Window Drag Action
    $options:
      - swap: Swap with tiled window under pointer
      - float: Float moved window
  - BspSplitEdgePercent: 25
    $name: BSP Split Edge Size
    #! $showIf: {MouseMoveBehavior: swap}
    #! $min: 0
    #! $max: 50
    #! $format: slider
    $description: How close to a tile's edge, as a percentage of the tile, a drop splits it instead of swapping. Set to 0 to always swap.
  - FloatingDefaultSize: "960, 640"
    $name: Floating Default Size (DPI-scaled pixels)
    $description: Size of a window the first time it floats. Enter width, height (100-4000).
  - KeepPinnedOnTop: true
    $name: Keep Pinned Windows on Top
    $description: Windows pinned to all desktops stay above other windows.
  $name: Window Behavior

- workspace:
  - DefaultLayout: bsp
    $name: Default Layout
    $description: The layout each desktop starts with on each monitor, unless an Initialization Rule gives it another. 
    $options:
      - master_stack: Master + Stack (Vertical)
      - master_stack_h: Master + Stack (Horizontal)
      - columns: Columns
      - rows: Rows
      - dwindle: Dwindle
      - bsp: BSP
      - monocle: Monocle (Fullscreen)
      - floating: Floating (No tiling)
  - LayoutCycle: [bsp, dwindle, master_stack, master_stack_h, columns, rows, monocle, floating]
    $name: Layout Cycle
    $options:
      - master_stack: Master + Stack (Vertical)
      - master_stack_h: Master + Stack (Horizontal)
      - columns: Columns
      - rows: Rows
      - dwindle: Dwindle
      - bsp: BSP
      - monocle: Monocle (Fullscreen)
      - floating: Floating (No tiling)
  - TileGap: 6
    $name: Window Gap (DPI-scaled pixels)
    #! $min: 0
    #! $max: 100
    $description: 0-100.
  - WorkspaceInsets: "6, 6, 6, 6"
    $name: Insets (DPI-scaled pixels)
    $description: Space at the left, top, right and bottom edges (0-500 each).
  - AutoHideTaskbarSpace: false
    $name: Also Leave Room for Auto-hidden Taskbar
  - MasterPercent: 50
    $name: Master Size (%)
    #! $min: 1
    #! $max: 99
    #! $format: slider
    $description: Starting screen share for the main window in Master + Stack layouts (1-99%).
  - ReverseDwindle: false
    $name: Reverse Dwindle
    $description: Grow the Dwindle layout from the top-left instead of the bottom-right. BSP ignores this setting.
  - AdaptiveDwindleSlots: 2
    $name: Adaptive Split Depth
    #! $min: 0
    #! $max: 64
    $description: How many split levels in Dwindle and BSP may move to fit windows (0-64). 0 keeps all splits fixed.
  - AdaptiveDwindlePercentage: 15
    $name: Adaptive Split Percentage
    #! $min: 0
    #! $max: 40
    #! $format: slider
    #! $hideIf: {AdaptiveDwindleSlots: 0}
    $description: How far an adaptive split may move from its saved position, in percentage points (0-40). 0 disables adjustment.
  - Overflow:
    - WindowLimit: 0
      $name: Auto-tiling Limit
      #! $min: 0
      $description: Maximum tiled windows per monitor on each desktop. 0 means unlimited.
    - Action: float
      $name: Overflow Action
      $description: What happens to a window over the limit or one that can't fit. New desktops stay after their windows close.
      $options:
        - float: Float window
        - new_desktop: New desktop
    - TryOtherMonitors: false
      $name: Try Other Monitors First
    - MonitorLimits:
      - - Monitor: disabled
          $name: Monitor
          $options:
            - disabled: Rule disabled
            - primary: Primary
            - non_primary: Non-primary
            - specific: Specific monitor
        - MonitorId: ""
          $name: Monitor ID
          #! $showIf: {Monitor: specific}
          $description: Paste a monitor ID from diagnostics. Blank disables this rule.
        - Limit: 0
          $name: Auto-tiling Limit
          #! $min: 0
          #! $hideIf: {Monitor: disabled}
          $description: Limit for each matching monitor per desktop. 0 means unlimited.
      $name: Per-Monitor Limits
      $description: First matching rule wins. Other monitors use the main limit.
    $name: Overflow
    $description: Automatic mode only. Minimized and hidden windows do not count. Maximized windows count.
  - InitializationRules:
      - - Layout: ""
          $name: Initial Layout
          $description: Choose a layout and at least one desktop or monitor condition. Disabled ignores this row.
          $options:
            - "": Disabled
            - master_stack: Master + Stack (Vertical)
            - master_stack_h: Master + Stack (Horizontal)
            - columns: Columns
            - rows: Rows
            - dwindle: Dwindle
            - bsp: BSP
            - monocle: Monocle (Fullscreen)
            - floating: Floating (No tiling)
        - DesktopNameContains: ""
          $name: Desktop Name Contains
          #! $hideIf: {Layout: ""}
          $description: Match part of a custom desktop name, ignoring case. Blank matches any desktop.
        - DesktopNumber: 0
          $name: Desktop Number
          #! $hideIf: {Layout: ""}
          #! $min: 0
          $description: Desktop position in Task View, starting at 1. 0 matches any desktop.
        - Monitor: any
          $name: Monitor
          #! $hideIf: {Layout: ""}
          $options:
            - any: Any
            - primary: Primary
            - non_primary: Non-primary
            - specific: Specific monitor
        - MonitorId: ""
          $name: Monitor ID
          #! $hideIf: {Layout: ""}
          #! $showIf: {Monitor: specific}
          $description: Paste a monitor ID from diagnostics. Blank disables this rule.
    $name: Initialization Rules
    $description: Start specific desktops or monitors in another layout than the Default Layout. The first matching rule applies.
  $name: Workspace

- rules:
  - WindowRules:
      - - Name: ""
          $name: Name
          $description: Optional. Shown in messages about this rule.
        - Enabled: true
          $name: Enabled
        - Match:
            - - Process: ""
                $name: App File Name
                $description: Enter an executable name like notepad. Leave blank to match any app. Outside regex, separate values with commas and use \, for a literal comma.
              - ProcessMatch: equals
                $name: App Comparison
                $options:
                  - equals: Is
                  - contains: Contains
                  - regex: Matches regular expression
                  - not_equals: Is not
                  - not_contains: Doesn't contain
                  - not_regex: Doesn't match regular expression
              - Class: ""
                $name: Window Class
                $description: Leave blank to match any class. Outside regex, separate values with commas and use \, for a literal comma.
              - ClassMatch: equals
                $name: Class Comparison
                $options:
                  - equals: Is
                  - contains: Contains
                  - regex: Matches regular expression
                  - not_equals: Is not
                  - not_contains: Doesn't contain
                  - not_regex: Doesn't match regular expression
              - Title: ""
                $name: Window Title
                $description: Leave blank to match any title. Outside regex, separate values with commas and use \, for a literal comma.
              - TitleMatch: contains
                $name: Title Comparison
                $options:
                  - equals: Is
                  - contains: Contains
                  - regex: Matches regular expression
                  - not_equals: Is not
                  - not_contains: Doesn't contain
                  - not_regex: Doesn't match regular expression
              - CaseSensitive: false
                $name: Case Sensitive
          $name: Match Groups
          $description: Windows this rule applies to. Use AutoHotkey’s Window Spy to find a window’s app file name, class, and title.
        - Properties:
            - Exclude: false
              $name: Exclude
            - AlwaysFloat: false
              $name: Always Float
            - DragMovesOwner: false
              $name: Drag Moves Its Owner
            - KeepOnTop: false
              $name: Keep on Top
            - LeaveArrowKeysToApp: false
              $name: Leave Arrow Keys to App
            - LeaveCloseKeyToApp: false
              $name: Leave Close Key to App
            - FloatingSize: ""
              $name: Floating Size
              $description: 'The size MultiWM uses when it centers the window as floating: width, height in DPI-scaled pixels, "App" for its own size, or "Workspace". Blank leaves it unset.'
          $name: Properties
          $description: Apply whenever the window matches.
        - Actions:
            - On:
                - Discovered: true
                  $name: When MultiWM Starts Managing the Window
                - TitleChange: true
                  $name: When the Window's Title Changes
                - Focus: false
                  $name: When the Window Is Focused
              $name: Run On
              $description: Move runs only on the first, for new windows. The first also covers windows already open when MultiWM starts or its settings change.
            - RunOnce: true
              $name: Run Once per Window
              $description: Editing the rule lets them run again.
            - Commands:
                - - Action: none
                    $name: Action
                    $options:
                      - none: None
                      - float: Float once
                      - tile: Tile
                      - move: Move to monitor / desktop
                      - make_master: Make master
                      - maximize: Maximize
                      - minimize: Minimize
                      - close: Close
                  - Monitor: any
                    $name: Monitor
                    #! $showIf: {Action: move}
                    $description: Any keeps the current monitor.
                    $options:
                      - any: Any
                      - primary: Primary
                      - non_primary: Non-primary
                      - specific: Specific monitor
                  - MonitorId: ""
                    $name: Monitor ID
                    #! $showIf: {Action: move, Monitor: specific}
                    $description: Paste a monitor ID from diagnostics.
                  - DesktopNumber: 0
                    $name: Desktop Number
                    #! $showIf: {Action: move}
                    #! $min: 0
                    $description: Position in Task View, starting at 1. 0 matches any number.
                  - DesktopName: ""
                    $name: Desktop Name Contains
                    #! $showIf: {Action: move}
                    $description: Match part of a name, ignoring case. Leave both desktop fields empty to stay.
                  - FollowWindow: false
                    $name: Follow Window
                    #! $showIf: {Action: move}
                    $description: Switch to the window's desktop after moving it.
              $name: Commands
          $name: Actions
    $name: Rules
  $name: Window Rules
  $description: For each property, and for Float or Tile, the first matching rule wins.

# Old rule format: remove in 1.19.
- windowRules:
  - Rules:
      - - Process: ""
          $name: App File Name
          $description: "Case-insensitive exact match. Leave blank to match any process. \n
            Separate multiple names with commas; escape a literal comma as \\,."
        - Class: ""
          $name: Window class
          $description: "Case-insensitive exact match. Leave blank to match any class. \n
            Separate multiple names with commas; escape a literal comma as \\,."
        - TitleContains: ""
          $name: Window title contains
          $description: "Case-insensitive substring match. Leave blank to match any title. \n
            Separate multiple fragments with commas; escape a literal comma as \\,."
        - Treatment: exclude
          $name: Treatment
          $options:
            - exclude: Exclude
            - default_to_floating: Default to floating
            - always_floating: Always floating
            - trace_to_owner: Trace to owner
            - open_on_monitor: Open on monitor / desktop
            - preserve_size_when_centering: Preserve size when centering
            - override_size_when_centering: Override size when centering
        - Monitor: any
          $name: Monitor
          #! $showIf: {Treatment: open_on_monitor}
          $description: Any keeps the current monitor.
          $options:
            - any: Any
            - primary: Primary
            - non_primary: Non-primary
            - specific: Specific monitor
        - MonitorId: ""
          $name: Monitor ID
          #! $showIf: {Treatment: open_on_monitor, Monitor: specific}
          $description: Paste a monitor ID from diagnostics. Blank disables this rule.
        - DesktopNumber: 0
          $name: Desktop Number
          #! $showIf: {Treatment: open_on_monitor}
          #! $min: 0
          $description: Position in Task View, starting at 1. Both desktop fields must match. 0 matches any number.
        - DesktopNameContains: ""
          $name: Desktop Name Contains
          #! $showIf: {Treatment: open_on_monitor}
          $description: Match part of a name, ignoring case. First match wins. Leave both desktop fields empty to stay.
        - FollowWindow: false
          $name: Follow Window
          #! $showIf: {Treatment: open_on_monitor}
          $description: Switch to the window's desktop after moving it.
        - Size: ""
          $name: Centering size override
          #! $showIf: {Treatment: override_size_when_centering}
          $description: 'Only effective when "Override size" is selected. Default-to-floating and Always-floating discovery always preserve the application''s size. Use Width, Height in DPI-scaled pixels, or "Workspace" to fill the current monitor''s usable workspace. Examples: 720, 480'
    $name: Rules
    $description:
        "Both floating treatments center without changing the application's size. \n
        Trace to owner retargets move/size to its root owner. \n
        Every non-blank match field in a rule must match; comma-separated values within one field are alternatives, e.g. Thunderbird.exe, Librewolf.exe."
  $name: Window Rules (old format)
  $description: Read until MultiWM 1.19. The tray menu's Convert Old Window Rules saves them in the new format to the diagnostics Output Directory.

- appearance:
  - BorderColor:
    - Enabled: true
      $name: Color Window Borders
    - Focused: ""
      $name: Focused Window
      #! $showIf: {Enabled: true}
      $description: A color such as #0078D4. Leave blank to use your accent color.
    - Pinned: ""
      $name: Pinned Windows
      #! $showIf: {Enabled: true}
      $description: A color such as #9654BD. Leave blank to use the focused window's color with its hue turned 60 degrees.
    $name: Border Color
    $description: Color the border of the focused window and of windows pinned to all desktops.
  - DragPreview:
    - FillOpacity: 25
      $name: Fill Opacity (%)
      #! $min: 0
      #! $max: 100
      #! $format: slider
      $description: Opacity of the filled destination for the dragged window. Set to 0 to hide the fill.
    - OutlineOpacity: 100
      $name: Outline Opacity (%)
      #! $min: 0
      #! $max: 100
      #! $format: slider
      $description: Opacity of the outline for the other window. Set to 0 to hide the outline.
    - OutlineWidth: 4
      $name: Outline Width (DPI-scaled pixels)
      #! $min: 1
      #! $max: 20
      $description: 1-20.
    - OutlineCornerRadius: 8
      $name: Outline Corner Radius (DPI-scaled pixels)
      #! $min: 0
      #! $max: 32
      $description: 0-32.
    - AppIconSize: 32
      $name: App Icon Size (DPI-scaled pixels)
      #! $min: 0
      #! $max: 64
      $description: Size of the app icons in the preview (0-64). Set to 0 to hide them.
    - FadeDurationMs: 96
      $name: Fade Duration (ms)
      #! $min: 0
      #! $max: 500
      $description: How long the preview takes to fade (0-500). Set to 0 for instant changes.
    $name: Drag Preview
    $description: Preview a tiled window drag when Tiled Window Drag Action is set to swap.
  - ShowToasts: true
    $name: Show Toasts
    $description: Show layout, mode and error toasts, and say why a hotkey did nothing.
  - FlyoutPosition: top
    $name: Toast Position
    #! $showIf: {ShowToasts: true}
    $options:
      - top: Top
      - bottom: Bottom
  - FlyoutOffsetX: 0
    $name: Toast Horizontal Offset (DPI-scaled pixels)
    #! $showIf: {ShowToasts: true}
    $description: Move messages left or right. Positive values move right.
  - FlyoutOffsetY: 0
    $name: Toast Vertical Offset (DPI-scaled pixels)
    #! $showIf: {ShowToasts: true}
    $description: Move messages up or down. Positive values move down.
  - CustomIcons:
      - - Layout: master_stack
          $name: Layout
          $options:
            - master_stack: Master + Stack (Vertical)
            - master_stack_h: Master + Stack (Horizontal)
            - columns: Columns
            - rows: Rows
            - dwindle: Dwindle
            - bsp: BSP
            - monocle: Monocle
            - floating: Floating
        - Path: ""
          $name: Icon File (.ico)
          #! $format: filePath
    $name: Custom Tray Layout Icons
    #! $showIf: {general.ShowTrayIcon: true}
    $description: Choose a .ico file for each layout. Blank or invalid files use the built-in icon.
  $name: Appearance

- hotkeys:
  - TilingModifier: alt
    $name: Modifier
    $description: Held with every shortcut below. Alt may conflict with app menus; choose another modifier if needed.
    $options:
      - alt: Alt
      - ctrl: Ctrl
      - alt+shift: Alt + Shift
      - ctrl+alt: Ctrl + Alt
      - ctrl+shift: Ctrl + Shift
  - TileKey: "T"
    $name: Tile Workspace
    $description: Arrange windows on the current monitor. Examples include T, Space, or F5.
  - TileToggles: false
    $name: Tile Workspace Toggles (Manual Mode Only)
    $description: Pressing it again puts the windows back where they were and dims the tray icon. The next press tiles them again.
  - PauseKey: "U"
    $name: Pause Tiling
    $description: Press again to resume.
  - LayoutKey: "L"
    $name: Cycle Layout
  - SwapMasterKey: "M"
    $name: Set Master Window
    $description: Make the focused window the main window. In BSP, swap it with the largest window.
  - PromoteWindowKey: ","
    $name: Promote Focused Window
    $description: Move the focused window one place earlier. In BSP, rotate its split counter-clockwise.
  - DemoteWindowKey: "."
    $name: Demote Focused Window
    $description: Move the focused window one place later. In BSP, rotate its split clockwise.
  - ManagementModeToggleKey: "R"
    $name: Toggle Window Management Mode
  - FloatFocusedKey: "F"
    $name: Float Focused Window
  - CloseWindowKey: ""
    $name: Close Focused Window
    $description: Close the focused window. Examples include Q or W.
  - WindowSize:
    - GrowKey: "="
      $name: Grow Focused Window
      $description: Hold to repeat.
    - ShrinkKey: "-"
      $name: Shrink Focused Window
      $description: Hold to repeat.
    - ResetKey: "0"
      $name: Reset Focused Window Size
      $description: Return the focused window to its default size. Floating windows are also centered.
    - StepPercent: 5
      $name: Step Size (%)
      #! $min: 1
      #! $max: 50
      $description: Size change per step, as a percentage of the work area.
    $name: Window Size
  - ArrowKeys:
    - Enabled: false
      $name: Arrow Key Shortcuts
      $description: Focus, move and resize windows.
    - FocusModifier: alt
      $name: Switch Focus
      #! $showIf: {Enabled: true}
      $options:
        - "off": "Off"
        - alt: Alt
        - ctrl: Ctrl
        - alt+shift: Alt + Shift
        - ctrl+alt: Ctrl + Alt
        - ctrl+shift: Ctrl + Shift
        - alt+win: Alt + Win
        - alt+shift+win: Alt + Shift + Win
        - ctrl+alt+shift: Ctrl + Alt + Shift
    - MoveModifier: alt+shift
      $name: Move
      #! $showIf: {Enabled: true}
      $description: Hold these keys and press an arrow to move the focused window. A tiled window swaps with the next window that way.
      $options:
        - "off": "Off"
        - alt: Alt
        - ctrl: Ctrl
        - alt+shift: Alt + Shift
        - ctrl+alt: Ctrl + Alt
        - ctrl+shift: Ctrl + Shift
        - alt+win: Alt + Win
        - alt+shift+win: Alt + Shift + Win
        - ctrl+alt+shift: Ctrl + Alt + Shift
    - ResizeModifier: alt+shift+win
      $name: Resize
      #! $showIf: {Enabled: true}
      $description: Hold these keys and press an arrow to resize the focused window. Right and Down make it bigger; Left and Up make it smaller.
      $options:
        - "off": "Off"
        - alt: Alt
        - ctrl: Ctrl
        - alt+shift: Alt + Shift
        - ctrl+alt: Ctrl + Alt
        - ctrl+shift: Ctrl + Shift
        - alt+win: Alt + Win
        - alt+shift+win: Alt + Shift + Win
        - ctrl+alt+shift: Ctrl + Alt + Shift
    $name: Arrow Keys
    $description: Moves and resizes use the Step Size under Window Size.
  - DiagnosticDumpKey: ""
    $name: Write Diagnostic Report
    $description: Saved to the Output Directory.
  $name: Hotkeys
  $description: Blank disables a shortcut.

- diagnostics:
  - DiagnosticsOutputPath: ""
    $name: Output Directory
    #! $format: folderPath
    $description: Folder for diagnostic reports. Blank uses Documents\MultiWMDiagnostics. Reports include window titles and app paths.
  $name: Diagnostics

- advanced:
  - ConformanceLeaseMs: 3000
    $name: Keep Windows in Place (ms)
    #! $min: 0
    #! $max: 10000
    $description: Keep windows in their tiles for this long after placement (0-10000 ms). Windows that resist will float. 0 disables this.
  - ConformanceRepairIntervalMs: 75
    $name: Position Repair Interval (ms)
    #! $min: 20
    #! $max: 2000
    #! $hideIf: {ConformanceLeaseMs: 0}
    $description: Time between attempts to keep windows in their tiles (20-2000 ms).
  - ReconcileDelayMs: 50
    $name: Window Change Delay (ms)
    #! $min: 20
    #! $max: 2000
    $description: 20-2000.
  - SlowApplicationDelayMs: 250
    $name: New Window Retry Delay (ms)
    #! $min: 0
    #! $max: 2000
    $description: Wait this long before checking a new window again (0-2000 ms). 0 disables retries.
  $name: Advanced
*/
// ==/WindhawkModSettings==

// Windhawk compiles a mod as ONE source file, so the headers below are not
// independent headers: they are chapters of this file, pasted in this order by
// the compiler (and by WHAM when it generates output/multiwm/multiwm.wh.cpp). A chapter
// may use anything from an earlier chapter. core/forward_declarations.h declares
// the few functions that are needed before their chapter.
//
// Read docs/ARCHITECTURE.md for what each folder owns and how an event flows.

// Shared with the MultiWM Companion mod (src/companion/multiwm-companion.cpp): rule
// matching, the snapshot ABI and geometry. Self-contained; no MultiWM chapter
// needed.
#include "../shared/window_rules.h"
#include "../shared/split_geometry.h"
#include "../shared/companion_snapshot.h"
#include "../shared/geometry.h"
#include "../shared/app_frame.h"
#include "../shared/colorable_border.h"
#include "../shared/animation_protocol.h"

// Shared vocabulary: platform declarations, settings, messages, model types, actor state.
#include "core/shared_types.h"
#include "model/bsp_tree.h"
#include "model/workspace.h"
#include "core/runtime_state.h"
#include "core/forward_declarations.h"

// Pure geometry and the observation/model layer.
#include "layout/algorithms.h"
#include "layout/bsp_layout.h"
#include "commands/gestures.h"
#include "app/configuration.h"
#include "platform/monitors.h"
#include "model/workspace_impl.h"
#include "platform/native_windows.h"
#include "placement/leased_placement.h"
#include "placement/floating.h"
#include "model/repository.h"

// Planning and placing tiled windows.
#include "layout/planning.h"
#include "layout/resize_learning.h"
#include "layout/resize_steps.h"
#include "placement/user_layout_mutation.h"
#include "placement/arrangement.h"
#include "placement/conformance.h"
#include "placement/admission_prediction.h"

// Turning observed OS state into model changes, and user commands.
#include "reconcile/window_rule_commands.h"
#include "reconcile/reconcile.h"
#include "reconcile/display_change.h"
#include "reconcile/window_routing.h"
#include "commands/commands.h"

// Windows integration: WinEvent hooks and the private virtual-desktop COM API.
#include "platform/window_events.h"
#include "platform/virtual_desktop.h"

// Process lifetime, presentation and the WM thread's message loop.
#include "app/window_borders.h"
#include "app/popup_surface.h"
#include "app/overlay.h"
#include "app/runtime_lifecycle.h"
#include "app/tray_ui.h"
#include "app/diagnostics.h"
#include "app/legacy_window_rules.h"  // Old rule format: remove in 1.19.
#include "app/companion_snapshot.h"
#include "app/drag_preview.h"
#include "app/wm_thread.h"

//=============================================================================
// Windhawk Tool Mod Entry Points
//=============================================================================

BOOL WhTool_ModInit() {
  const std::scoped_lock lock(RuntimeLifecycle::g_lifecycle.mutex);
  Diagnostics::InitializeProcessRuntime();
  Wh_Log(L"MultiWM mod initializing...");
  Configuration::LoadSettings();
  g_wm.managementMode = g_settings.defaultManagementMode;
  // Optional: without it the companion mod gives no hints; MultiWM is unaffected.
  CompanionSnapshot::Open();
  if (!RuntimeLifecycle::StartHotkeyThread()) {
    Wh_Log(L"Failed to start hotkey thread");
    return FALSE;
  }
  Wh_Log(L"MultiWM mod initialized successfully");
  return TRUE;
}

void WhTool_ModUninit() {
  Wh_Log(L"MultiWM mod uninitializing...");
  // A settings reload still waiting for the old worker must not start a new one.
  RuntimeLifecycle::CancelDeferredRestart();
  const std::scoped_lock lock(RuntimeLifecycle::g_lifecycle.mutex);
  if (!RuntimeLifecycle::StopHotkeyThread()) {
    // The standard tool-mod wrapper exits this dedicated process immediately
    // after WhTool_ModUninit returns, so never create a second owner here.
    // The live worker may still write the snapshot, so leave it mapped; process
    // exit releases it and companions see MultiWM's liveness event disappear.
    Wh_Log(L"WM worker did not join before tool-process shutdown");
  } else {
    CompanionSnapshot::Close();
    // Undo the "on top" Keep on Top gave windows; a settings reload keeps it.
    for (auto& [hwnd, window] : g_wm.windows) {
      if (!std::exchange(window.onTop, false)) continue;
      SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }
    // Give back Windows' own borders; a settings reload recolors instead.
    WindowBorders::RestoreAll();
  }
  Wh_Log(L"MultiWM mod uninitialized");
}

// The rest of a settings reload, once the old worker has exited: loads the
// current settings and starts a new worker. The caller holds
// RuntimeLifecycle::g_lifecycle.mutex. A deferred reload runs this on a
// thread-pool thread: Windhawk's setting getters read storage afresh on each
// call with no thread affinity, and Windhawk itself doesn't promise one thread
// for this callback either.
static void FinishSettingsReload() {
  ++Diagnostics::g_runtime.counters.settingsReloads;
  Diagnostics::RecordEvent(L"settings reload requested");

  // Settings reload changes defaults/policies but does not destroy per-desktop
  // workspace identity, layout mode, ordering, or learned ratios. The current
  // management mode is kept too, unless its default setting is what changed.
  const ManagementMode previousDefaultMode = g_settings.defaultManagementMode;
  Configuration::LoadSettings();
  if (g_settings.defaultManagementMode != previousDefaultMode) {
    g_wm.managementMode = g_settings.defaultManagementMode;
  }
  if (!RuntimeLifecycle::StartHotkeyThread()) {
    Wh_Log(L"Failed to restart WM worker after settings change");
  }
}

void WhTool_ModSettingsChanged() {
  Wh_Log(L"Settings changed, reloading...");
  const std::scoped_lock lock(RuntimeLifecycle::g_lifecycle.mutex);
  if (RuntimeLifecycle::g_lifecycle.deferredWait) {
    Wh_Log(L"A reload is already waiting for the previous WM worker; it will read these settings");
    return;
  }

  // Join the old diagnostics/model owner before touching lifetime telemetry. Two
  // WM actors must never overlap inside the dedicated tool-mod process, so if it
  // is still busy, finish the reload once it exits: it already has WM_QUIT.
  if (!RuntimeLifecycle::StopHotkeyThread()) {
    if (RuntimeLifecycle::DeferUntilWorkerExits(FinishSettingsReload)) {
      Wh_Log(L"Settings reload deferred until the previous WM worker exits");
    } else {
      Wh_Log(L"Settings reload abandoned; MultiWM restarts at the next settings change");
    }
    return;
  }
  FinishSettingsReload();
}

#include "windhawk/tool_mod_launcher.h"
