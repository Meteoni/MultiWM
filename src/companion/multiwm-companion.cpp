// ==WindhawkMod==
// @id              multiwm-companion
// @name            MultiWM Companion
// @description     Opens new windows directly in the slot MultiWM will give them, so they don't appear elsewhere first and jump.
// @version         0.6.0
// @author          meteoni
// @github          https://github.com/Meteoni
// @license         MIT
// @include         *
// @exclude         windhawk.exe
// @exclude         windhawk-mod.exe
// @exclude         windhawk-mod-uiaccess.exe
// @exclude         ShellExperienceHost.exe
// @exclude         StartMenuExperienceHost.exe
// @exclude         SearchHost.exe
// @exclude         LockApp.exe
// @exclude         SystemSettings.exe
// @exclude         TextInputHost.exe
// @exclude         Widgets.exe
// @exclude         ctfmon.exe
// @exclude         GameBarPresenceWriter.exe
// @exclude         backgroundTaskHost.exe
// @exclude         SecurityHealthSystray.exe
// @compilerOptions -ldwmapi
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# MultiWM Companion

An optional add-on for [MultiWM](https://github.com/Meteoni/MultiWM). Without it,
a new window first appears where the app puts it, then jumps into its tile. With
it, the window opens in its tile directly.

## What it does
- New windows open in the tile MultiWM will give them, with your gap, insets and
  window rules applied.
- Windows restored from the taskbar or the tray reappear in their own tile.
- Windows that will float (by a rule, in the Floating layout, or because they
  don't fit) open where they'll float.
- If a guess turns out wrong (say the app resizes itself right after opening),
  MultiWM moves the window as usual.
- Optional **Disable Minimum Size for Windows** to let resizable windows shrink further
  (excluding Avalonia windows).
- While MultiWM's **Border Color** is on, apps can't set their own border colors,
  so VS Code and other Electron apps keep MultiWM's.

Placement leaves dialogs, tool windows, excluded windows, and windows that
open maximized or fullscreen alone.

## Requirements
- Placement needs MultiWM running in Automatic mode.
- A matching MultiWM release (see the version chart below). Try to update MultiWM
  and the companion together: mismatched versions may give no hints.

## Compatibility
Don't combine with other mods that move windows before they appear, such as
Window Centralizer or Center New Windows: both would move the same window.

## Troubleshooting
Enable logging for this mod in Windhawk to see each placement decision.

## Version chart 

| Companion | MultiWM        |
| --------- | -------------- |
| 0.6.0     | 1.18.3         |
| 0.5.1     | 1.18.1, 1.18.2 |
| 0.4.0     | 1.17.0         |
| 0.3.2     | 1.16.1         |
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- minimumSizeMode: opt_in
  $name: Disable Minimum Size for Windows
  $options:
    - opt_in: Opt-In
    - opt_out: Opt-Out
  $description: Opt-In overrides matching windows only. Opt-Out overrides eligible windows except matches.
- minimumSizeWindows:
    - - Match:
          - Process: ""
            $name: App File Name
            $description: Required. Enter an executable name, such as notepad.exe.
          - Class: ""
            $name: Window Class
            $description: Leave blank to match any class in the app.
        $name: Match
  $name: Window List
  $description: In Opt-In, leave empty to turn off the override.
*/
// ==/WindhawkModSettings==

// Like src/multiwm/multiwm.cpp, the headers below are chapters of this one file, pasted
// in order by WHAM into output/companion/multiwm-companion.wh.cpp. This mod runs inside
// every application, so it stays small: one decision as a window is shown or
// restored, then holding it there until MultiWM's lease ends.

#include <windows.h>
#include <dwmapi.h>
#include <windhawk_utils.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Shared with MultiWM (src/multiwm/multiwm.cpp): rule matching and the snapshot ABI.
#include "../shared/window_rules.h"
#include "../shared/split_geometry.h"
#include "../shared/companion_snapshot.h"
#include "../shared/geometry.h"
#include "../shared/app_frame.h"
#include "../shared/colorable_border.h"

#include "snapshot_reader.h"
#include "placement.h"
#include "minimum_size.h"
#include "window_guard.h"
#include "show_hooks.h"
#include "border_colors.h"

BOOL Wh_ModInit() {
  Companion::LoadMinimumSizeSettings();
  Companion::g_guardsStopped = false;  // Windhawk may load this DLL again while it is still in memory.
  if (!Companion::InstallProcedureHooks()) Wh_Log(L"Some window procedure hooks could not be installed");
  if (!Companion::InstallShowHooks()) Wh_Log(L"Some show hooks could not be installed");
  if (!WindhawkUtils::SetFunctionHook(DwmSetWindowAttribute, Companion::DwmSetWindowAttributeHook,
                                     &Companion::g_unhookedDwmSetWindowAttribute)) {
    Wh_Log(L"The border color hook could not be installed");
  }
  return TRUE;
}

void Wh_ModAfterInit() {
  EnumWindows(Companion::AttachExistingWindowGuard, 0);
}

BOOL Wh_ModSettingsChanged(BOOL* reload) {
  *reload = TRUE;
  return TRUE;
}

// The hooks are still on.
void Wh_ModBeforeUninit() {
  Companion::DetachWindowGuards();
}

void Wh_ModUninit() {
  Companion::CloseSnapshotReader();
}
