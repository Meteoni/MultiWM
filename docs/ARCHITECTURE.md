# MultiWM architecture

This page is the map. Read it before your first change; it should take ten
minutes. For coding rules, units, and the glossary, see
[CONTRIBUTING.md](../CONTRIBUTING.md).

## One source file, many chapters

Windhawk compiles a mod from a single `.cpp` file. MultiWM keeps that single
file readable by splitting it into headers under `src/multiwm/`, which
[`src/multiwm/multiwm.cpp`](../src/multiwm/multiwm.cpp) includes in a fixed order. WHAM pastes them
together into `output/multiwm/multiwm.wh.cpp` for publishing.

Consequences you will run into:

- **A header is a chapter, not a standalone header.** It can use anything
  defined in an earlier chapter, and it will not compile on its own. Build
  `src/multiwm/multiwm.cpp` (or run the tests) instead.
- **Order matters.** If you need a function from a later chapter, declare it in
  [`core/forward_declarations.h`](../src/multiwm/core/forward_declarations.h).
- **Namespaces show ownership, not privacy.** Everything can see everything.
  Call across owners with the full name (`Platform::Windows::…`) so native
  effects stay visible; inside an owner, short names are fine.

## Folders and owners

The roots `src/multiwm/`, `src/companion/`, `src/animations/`, and `src/shared/`
separate the three mods from their shared code. Chapter paths below are relative to `src/multiwm/`,
except the sibling `shared/`, `companion/` and `animations/` roots.

| Folder | Namespace | Owns |
| --- | --- | --- |
| `core/` | (global), `Diagnostics`, `RuntimeLifecycle` | Settings struct, message IDs, enums, the WM actor state `g_wm`, model invariants |
| `model/` | `Model` | `Workspace` (membership, order, saved ratios) and `WorkspaceRepository` (all workspaces, who owns which window) |
| `layout/` | `Layout` | Pure rectangle math, planning with minimum sizes, learning ratios from resize gestures. No Win32 calls. |
| `placement/` | `Placement` | Applying a plan to real windows, floating geometry, conformance leases, and committing or rolling back user layout mutations (`placement/user_layout_mutation.h`) |
| `reconcile/` | `Reconcile` | Turning observed OS state into model changes: discovery, moving windows between workspaces, monitors coming and going, rules' Move actions, overflow |
| `commands/` | `Commands`, `Gestures` | Hotkey/tray commands and interpreting user drags and resizes |
| `platform/` | `Platform::*` | The only code that talks to Windows: windows, monitors, WinEvent hooks, private virtual-desktop COM |
| `app/` | `Configuration`, `TrayUi`, `Diagnostics`, `RuntimeLifecycle`, `CompanionSnapshot`, `DragPreview`, `Overlay`, `WindowBorders` | Settings loading, tray icon and the toasts' text and theme, diagnostic reports, the WM thread and its message loop, publishing the companion snapshot, the drag session and what its preview shows (`DragPreview`, WM thread), drawing every overlay (`Overlay`, see below), and the focused and pinned windows' border colors (`WindowBorders`, WM thread) |
| `windhawk/` | — | Windhawk's stock tool-mod launcher. Not MultiWM logic. |
| `shared/` | `SharedRules`, `CompanionAbi`, `SharedGeometry`, `AnimationProtocol` | Code compiled by MultiWM and another of the mods, so both decide alike: window-rule matching, the window-shape checks and process-name read behind it, the companion snapshot layout, geometry/size-limit and frame-border arithmetic, and the split arithmetic both mods fit BSP minimum sizes with (`SharedSplits`). Windows and the standard library only. |
| `companion/` | `Companion` | The separate MultiWM Companion mod (`src/companion/multiwm-companion.cpp`). Never included by MultiWM. |
| `animations/` | (global) | The separate MultiWM Animations mod (`src/animations/multiwm-animations.cpp`), which works without MultiWM. The two meet only in `shared/animation_protocol.h`. |

## Overlays: drag preview and toasts

`app/overlay.h` (`Overlay`) draws everything MultiWM shows on screen besides the
tray icon: the drag preview's fill, outline and app-icon badges, and toasts. It
owns the overlay thread and everything that thread uses. Its two clients
call it from the WM thread and depend on it, never on each other:

- `DragPreview` (`app/drag_preview.h`) follows the drag and plans the drop, then
  calls `Overlay::ShowPreview` / `HidePreview`.
- `TrayUi` decides a toast's text, monitor, offsets and theme, then calls
  `Overlay::PublishToast`. A theme change calls `Overlay::RefreshAppearance`.
  A toast about apps (`Placement::AppToast`, through `TrayUi::ShowAppToast`)
  also names one window per app; the overlay shows it once a thread-pool worker
  has loaded their icons, which go before the text at the small-icon size.

Each monitor has one host window holding a retained Direct2D surface that
DirectComposition composes (`app/popup_surface.h` wraps the device and surface).
The preview and a toast on the same monitor share it. GDI layered windows were
tried and measured far slower for these overlays; the retained surface follows
PowerToys FancyZones and cut rendering delay noticeably. Keep this path.

The overlay thread steps fades at the compositor's refresh cadence. A newer
preview replaces one still queued, so a fast drag never builds a backlog. If the
thread can't start, the WM thread draws instead with window timers. Hosts are
raised above other topmost windows whenever they show something new. A host for
a monitor that disappears is freed on the next display change.

## Layout policy

Code outside `layout/` and `model/` asks `LayoutPolicyOf(layout)`
(`core/shared_types.h`) rather than naming a layout. For example: may overflow
create a desktop? Does a rejected arrival float in place? Are can't-fit floats
announced? Do drops have edge zones? Do companion hints follow settling recovery
to another tile? What do Set Master and Promote / Demote do?
A new layout states these once in `kLayoutPolicies`. The planner and the model
still branch by layout, because how a layout divides space is theirs.

## The companion mod

WHAM builds every `.cpp` under `src/` as its own mod, so `src/companion/multiwm-companion.cpp`
becomes `output/companion/multiwm-companion.wh.cpp`. That mod is loaded into every
application and predicts placement before a new window is shown or a known tiled
window is restored.

It can also lower a window's minimum size (`src/companion/minimum_size.h`, the
"Disable Minimum Size for Windows" setting), which only it can do: the minimum is
the app's own reply to `WM_GETMINMAXINFO`, so it is changed inside the app, by the
window guard on matching resizable windows, never in MultiWM's solver. MultiWM then
reads the lower minimum through its usual size-limit query. This works without
MultiWM and in either mode.

The two mods read a minimum differently on purpose. MultiWM places windows with
`SWP_NOSENDCHANGING`, which skips Windows' own size clamp, so it takes the app's
reply as it is (`SharedGeometry::TrackingLimitsToFrame`). The companion's hint
rewrites the app's own resize, which Windows clamps to the system minimum for a
window with a caption whatever the app replies, so it raises the reply to that
first (`SharedGeometry::WithSystemMinimumFloor`). Both were measured on Windows 11.

Layout and hold decisions flow from MultiWM to the companion. Between messages, the WM thread
(`CompanionSnapshot::PublishIfChanged`) checks repository revision, mode, desktop,
display changes, suspended windows' frame changes and effective overflow routing.
Changed inputs rebuild a snapshot;
changed contents are written with a seqlock. Unchanged contents skip the write.
There is no polling or request back to MultiWM. A named liveness event distinguishes
a running writer from a section kept alive only by readers.

The companion can leave the latest app-requested visible frame on its window.
The property uses a revision so MultiWM can detect a partial write, and carries
the source DPI. A spare UWP frame or system-minimum launch placeholder can be
marked as overridden while the app's useful dimensions are still unknown.
MultiWM imports a new revision when it records the window or needs its app size.
Without the companion, it records useful native observations of app geometry.
The app frame is separate from remembered floating geometry and an unanswered
placement target. While a companion prediction is still provisional, an
exclusion gives the window back its last app-requested frame. Both mods size and centre a
floating window by the same rule: `SharedGeometry::PlanFloatingPlacement`, then
`SharedGeometry::FitFloatingPlacementToLimits`, which fits the window's size limits
around the planned centre and inside the work area. A window floated at the app's own
size is only centred, never resized, even past the work area, and centred again when
the app resizes it while either mod holds it. The rule is shared; its inputs
are not quite. MultiWM uses its cached size-limit report rescaled to the target DPI,
where the companion queries the window, so on a monitor of another DPI the two can
differ by a pixel. And where the limits can't be read, the companion gives no hint
while MultiWM places the window without them.

The snapshot holds each current-desktop workspace's next-admission tile and default
floating frame, definite overflow-float predictions, known window ownership/treatment, rules and per-window
restore frames. A workspace nothing has used yet is published as its first window will create it
(`Reconcile::UnusedWorkspace`), without creating it. A BSP workspace adds the tiles an arrival tries, in arrangement's order:
the split tile, that split turned, then each other tile in its fallback order (ADR 0004) both ways, each with the splits above
it and the other sides' minimums. The companion fits the window's live minimum to them with the
planner's own arithmetic (`shared/split_geometry.h`), so its tile and rectangle are MultiWM's. Prediction uses MultiWM's layout planner with the monitor's physical
work area, DPI-scaled insets and gap. The companion starts from the application's
proposed geometry, queries its live size limits, and changes where the window goes.
The call that shows or moves it keeps its command, flags, batching and return value. An
unavailable hint passes through; MultiWM remains responsible for final placement.

All companion placement hints, including restoration, require Automatic mode.
In Manual mode shows and restores pass through unchanged;
MultiWM itself continues managing its existing groups under Manual policy.

The decision is made in the window guard (`src/companion/window_guard.h`), a
subclass in front of the app's own window procedure. Whichever call shows, restores
or moves a window, and whichever thread or program makes it, Windows first sends the
window `WM_WINDOWPOSCHANGING`, on the window's own thread. The guard rewrites that
message after the app has handled it, so one place covers every call, and nothing
has to be known about the caller. `tests/guard_tests.cpp` checks this for 26 ways
to show, restore or move a window, each called by the window's thread, another
thread of the app, and another program, with the app's procedure installed with its
class or on the window. Three things send no usable message and are
left to MultiWM: a move with `SWP_NOSENDCHANGING` (how MultiWM itself places
windows, so its placements are never steered), a `WS_VISIBLE` bit set directly or by
`WM_SETREDRAW`, and `UpdateLayeredWindow`.

The guard is a comctl32 subclass, which Windows keeps safe to remove when the mod
unloads, but which stays below any procedure the app installs later. Firefox installs
its own just after creating its window and answers `WM_WINDOWPOSCHANGING` itself, so a
guard put on at creation hears nothing. The show hooks (`src/companion/show_hooks.h`)
therefore put it on just before the first show, by when the app's is in place. For a
first show by another thread or program, a message hook on the window's thread does the
same (`WaitForFirstShow`). Such a hook makes every message the thread sends itself
several microseconds slower, so it is only there while a window waits.

The app's procedure can still end up in front: when Firefox shows its startup
placeholder before installing it, or when another mod subclassed the window first. The
hook on `SetWindowPos` then keeps a held window where it is (`SteerOwnMove`), with the
same decision as the guard, so both may run. A restore of such a window is left to
MultiWM.

`ShowWindow` also places a hidden window ahead of the call, and visible
creation places it as creation returns. That last one is best effort: the app may
paint before then. A window from before the mod loaded is guarded at load if it is
visible and resizable, otherwise when it is next shown.

For restoration, the publisher calls `Workspace::Restore(hwnd)` on a copy and
plans the result separately for each suspended member. This accounts for saved
order, weights, Dwindle ratios, master status and cached minimum/maximum sizes.
An unsatisfiable plan has no restore frame. The guard changes the restore itself as
it happens; nothing is prepared while a minimized window waits for restoration.

Other desktops' suspended members get restore frames too, each with a short entry
for the workspace it returns to. Windows restores a minimized window on its own
desktop while the shell still cloaks it, and switches there only afterwards, so a
frame published after the switch would be late. The companion reads that cloak
(`DWM_CLOAKED_SHELL`) to tell such a restore from a window arriving on the current
desktop. A window hidden on another desktop and shown again does arrive here, but can
still be cloaked when the app restores it, so the guard remembers that it was shown
while cloaked (`GuardedWindow::shownCloaked`).

A known window hidden without minimizing uses the same published restore frame
and measured borders when it is shown again. Known
windows returning to their workspace without a usable restore hint stay untouched.

Tracked entries identify HWND, PID, owning desktop/monitor and tiled/floating
treatment. The reader selects admission for unknown windows, restore for members
returning to their workspace, and arrival for tiled owners elsewhere. Borders
belong to the tracked entry, so inactive-desktop owners retain measurements too.
PID mismatch and retained floating treatment pass through.

Tiled migration uses the same `AdmitTiled` insertion as fresh admission.
Suspended arrivals reserve that position; hidden members therefore honour After
focused rather than silently appending. Once restored,
they share the destination's published admission tile, without an additional
layout plan for each inactive window or destination. Arrival prediction keeps the
record's treatment and does not rerun opening rules. On a Floating-layout
destination the companion works out the arrival's floating frame from the
window's tracked entry (its remembered frame), again without a plan per window;
destinations without a tiled hint pass through. Constraint fitting remains best
effort, and the published active desktop is assumed to be the destination; an
app/shell desktop switch during showing can still require later correction.

Resize borders come from measurements taken while each window was tiled and
restored. Their cached window DPI and frame styles must still match; the hint
must also match the workspace DPI. Missing measurements cause a skipped hint.
Visibility, min/max, enabled and topmost state do not invalidate saved restored
borders. Fresh measurements still require unchanged DPI and full styles throughout.
The shared geometry header converts reported limits from window-DPI units to
physical frame pixels. Both mods centre capped windows inside their tiles. The
companion's growth for a minimum larger than its predicted tile remains approximate;
MultiWM's constrained solver can subsequently choose another slot or float it.

A Floating-layout restore uses its published floating frame; one at the app's size
is centred at that size. Restore-to-maximized, a restore caused by dragging a
maximized window loose, unsupported DPI contexts and unavailable hints pass through.

Local overflow-float hints cover definite capacity overflow and a minimum larger
than the work area when the window will float in place. A BSP arrival that fits
none of the published tiles goes to overflow like any other; when more tiles
exist than fit in the snapshot, the companion gives no hint instead.
General routed-overflow destinations and full geometry-based admission prediction
remain deferred (see [the plan](VFX_COMPANION_PLAN.md)).

ABI 12.0 uses fixed-width structures with layout assertions for x86 and x64. Bounds
are 16 workspaces, 32 workspaces of other desktops, 2048 tracked HWNDs, 128 restore
hints (the current desktop's first) and 32 KiB of encoded rules.
Encoded rules carry their match groups and events.
The reader caches the body by generation and writer PID and decodes rules only
when their bytes change. ABI 12 uses 120-byte tracked entries with MultiWM's hold
target, deadline and size policy, whether queued rule actions can change
the restored slot, and what a floating arrival needs. It uses 64-byte restore
entries (a tile or floating frame, an Always Float frame and the rule outcomes
they were planned with), 92-byte workspace entries (with the Make master
tile), 56-byte entries for other desktops' workspaces, and each workspace's BSP
arrival tiles (up to 16 tiles of up to 16
splits, 6552 bytes per workspace); its fixed snapshot section is 394896 bytes. Ownership publication walks
repository metadata and validates cached borders. Inactive workspaces are planned
only for their restores, never for arrivals. The larger body is copied only on generation/writer changes.
A major-version mismatch gives no hint; both mods must be updated together.

Diagnostics expose ABI, section/liveness state, published contents, rebuild/write
counts, burst and unchanged rebuilds, and average/slowest rebuild time. The measured
workload did not justify queue-drain coalescing; event-driven scheduling remains.

Comparable projects use the same split. i3 has `handlers.c` (events),
`commands.c`, `workspace.c` (model), `render.c` (layout) and `x.c` (pushing to
the display server). GlazeWM has `events/`, `commands/` and `models/`.

## How an event becomes window movement

Everything below runs on **one thread**, the WM thread. Windows callbacks
never change the model directly; they post a message and return. Only what can't
wait happens in the callback itself: a destroyed window is forgotten, and a
window the user starts to drag is freed from automatic work (its queued moves and
its lease).

```
Windows                       platform/window_events.h   WinEventProc filters, QueueWindowEvent posts
  │ WinEvent / VD notification / hotkey
  ▼
WM thread message loop        app/wm_thread.h            HandleWmThreadMessage dispatches by message
  │
  ├─ window event ──► reconcile/reconcile.h   ProcessWindowLifecycleEvent marks the HWND dirty,
  │                                           ScheduleLifecycleReconcile waits ReconcileDelayMs,
  │                                           then ReconcileDeferredLifecycle handles the burst
  ├─ desktop switch ► reconcile/reconcile.h   HandleVirtualDesktopChanged
  ├─ drag/resize ───► commands/commands.h     ApplyUserMoveSize (swap, float, or learn ratios)
  └─ hotkey ────────► commands/commands.h     TileWindows, CycleCurrentWorkspaceLayout, …
          │
          ▼  model changed: save the Workspace, then
placement/arrangement.h       ArrangeWorkspace, MarkArrangeDue, ArrangeDueWorkspaces
  │  Layout::BuildWorkspaceLayoutPlan    rectangles from saved ratios + minimum sizes
  │  AnnounceTileMoves  tells the animation mod, if any, which windows are about to move
  ▼
placement/leased_placement.h  PlaceUnderLease  place each window (PlaceWindowChecked: SetWindowPos,
  │                                            then observe), record the result, start its lease
  ▼
placement/conformance.h       the lease keeps the window on its tile for a while
```

The rule that keeps this safe: **observe, decide, re-check, commit.** Native
calls (especially COM and `WM_GETMINMAXINFO`) can run other code and deliver
events, so a window can close or move desktop while you wait. Code re-checks
with helpers such as `Platform::Windows::IsSameLiveWindow` and
`Platform::VirtualDesktop::IsWindowOnDesktop` before it saves or places
anything. When you see a check repeated after a native call, that is why.

## Working with the model

- `g_workspaces.Load(key, &workspace)` returns a **copy**. Change the copy, then
  `g_workspaces.Save(key, workspace)` to commit it. Nothing changes until you save.
  Saving also ends the conformance lease and settling recovery of a window that
  left its tile or floating place (`Placement::DiscardProofsOfDepartures`), so
  code that floats, suspends or forgets a window doesn't end them itself.
- A workspace is keyed by `DesktopMonitorKey` (virtual desktop GUID + monitor ID).
- Change membership only through `Workspace` methods (`AdmitTiled`, `Float`,
  `Suspend`, `Restore`, `Forget`, …). They maintain the invariants listed at the
  top of [`core/shared_types.h`](../src/multiwm/core/shared_types.h). If a change can't
  be explained by those invariants, it probably belongs in `reconcile/`.

### What a workspace remembers

Several memories survive changes, each with its own rule for when it goes:

| Memory | Kept by | Used | Dropped |
| --- | --- | --- | --- |
| A window's floating frame | `WindowRecord::floatingRect` | Floating it, entering or pausing the Floating layout, a restore while floating | Replaced when the window is next seen untiled: leaving or entering the Floating layout, a drag, Manual Tile Workspace, first discovery as a pause ends. Never cleared. |
| Each layout's sizes | `LayoutState::remembered…`, one per family | Switching back to that layout | Fitted to windows that left or arrived (`RestoreRememberedSizes`, `SyncBspTree`); dropped when the windows both have were reordered |
| A suspended window's slot | `LayoutState::slots`, in place among the tiled windows' | `Restore` | Its size resets on a layout change |
| An overflow desktop's slot sizes | `LayoutState::inheritedSizes` | New slots there | Any layout change |
| Pushed Dwindle dividers | `LayoutState::dwindlePushes` | Springing back after a size step | Lapses once the divider's window leaves its slot |
| A lost monitor's workspaces | `WmRuntime::displays` | Returning them when it is back (`reconcile/display_change.h`) | A window's place in them, once it is closed or moved elsewhere; all of a workspace's, once it has returned |
| The layout a pause came from | `LayoutState::pausedLayout` | Resuming, tiling again, the dimmed tray icon | Any `SetLayout`, including choosing Floating |

## Where to start for common changes

| You want to… | Start in |
| --- | --- |
| Add a layout or change how one divides space | `layout/algorithms.h`, then `layout/planning.h` (`BuildWorkspaceLayoutPlan`); a new layout also adds its `kLayoutNames` and `kLayoutPolicies` entries in `core/shared_types.h` |
| Change the drag preview or toasts | `app/drag_preview.h` (what to show during a drag), `app/tray_ui.h` (toast text and theme), `app/overlay.h` (drawing, fades, the overlay thread) |
| Change the BSP layout | `model/bsp_tree.h` (the stored split tree: insertion, removal), `layout/bsp_layout.h` (its rectangles), `Workspace::SyncBspTree` (keeping it in step with membership, and the tiled windows in its order) |
| Change what happens when a window appears | `reconcile/reconcile.h` (admission helpers near the top) |
| Change what happens when a monitor is connected or lost | `reconcile/display_change.h`; its rules are at the top, and the model suite checks them without monitors |
| Change a window rule's effect | `shared/window_rules.h` (commands, events and matching, shared with the companion), `app/configuration.h` (`LoadWindowRules`), `platform/native_windows.h` (`FindMatchingWindowRule`, for properties) and `reconcile/window_rule_commands.h` (actions on their events) |
| Add a hotkey or tray command | `core/shared_types.h` (the `HK_` ID, the key in `SettingsState`, its `kHotkeyBindings` entry; a `WM_APP_` message for a tray command), `src/multiwm/multiwm.cpp` (the setting), `commands/commands.h` (the command), `app/wm_thread.h` (dispatch; a tray message also goes in `IsUserCommandMessage`), `app/tray_ui.h` (a menu item), and a `Counters` field in `core/runtime_state.h` with its row in `app/diagnostics.h` (update the report shape digest in `tests/reconciliation_tests.cpp`) |
| Investigate a bug report | `app/diagnostics.h`: the report lists counters, workspaces and recent events |

## Tests

`tests/run.ps1 -CompilerRoot <Windhawk Compiler>` builds layout, model, reconciliation,
companion, restore and guard suites. The first three include `src/multiwm/multiwm.cpp` directly;
the others include `src/companion/multiwm-companion.cpp`. They use real code with
fake desktop COM objects, test-owned hidden windows, and recorded placement
calls. They never move other applications' windows. Run them before every commit.
The restore and guard suites use test windows on a private Win32 desktop and
never switch the input desktop.
The runner starts every test with Microsoft's signed-DLL-only process policy
and verifies it before resuming execution. This blocks installed Windhawk mods
without changing their configuration. Test executables must remain statically
linked; run them through `tests/run.ps1` rather than directly.
