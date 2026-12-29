# Known issues

Behavior that is understood but not yet resolved.

## A keyboard or tool move right after a placement is undone

For a few seconds after MultiWM places a window (Keep Windows in Place, 3 s by
default), it puts the window back if the window moves, because many apps restore
their own saved position just after they appear. Only a drag counts as the
user's: Windows announces it (EVENT_SYSTEM_MOVESIZESTART and MOVESIZEEND), and
AltSnap announces its Alt+drag the same way. Nothing tells MultiWM who made any
other move, so it looks exactly like the app snapping back: Win+Arrow and
Win+Shift+Arrow (measured: Win+Left raises only location changes), probably the
Snap Layouts flyout, and the hotkeys of snapping tools and scripts (FancyZones'
keyboard snapping, AltSnap's keyboard step, an AutoHotkey WinMove). Inside
that time such a move is undone however often it is repeated; once the time is
up, it works.

In practice this affects floating windows, just after they are centered, reset
or stepped, and a tiled window sent to another monitor in that time. MultiWM
puts a tiled window back on its tile after any move but a drag at any time. The
companion holds the windows it places by the same rule, from the moment they show.

A possible refinement: take a move as Windows' own keyboard move when the Win key
is held as it arrives. That is a heuristic: events are handled a moment after
the move, when the key may already be up, and it covers no other tool.

## What a monitor change can still mix up

MultiWM moves whole workspaces when a monitor is lost or connected
(reconcile/display_change.h), but Windows documents no order for what it does
meanwhile, and names monitors by their connection:

- Windows minimizes a lost monitor's windows (a Display setting, on by default). If
  it does so before the monitor leaves the list MultiWM reads, or restores them only
  after MultiWM has arranged the returned monitor, BSP places them again one by one.
- With several monitors left, a floating window or, once its hold ended, a tiled one
  that Windows moves late can end up in another monitor's workspace.
- Floating windows keep the position Windows gives them, unless that is on another
  monitor than their workspace's.
- A monitor plugged into another port gets another ID, and is known by its model. It
  counts as new when two missing monitors share that model, when it had no windows as
  it went, or when Windows gives no model. Settings that name a MonitorId always need
  the exact one.

## A window that gets its resize border late can jump once

The companion guards a resizable window as it is first shown, whoever shows it. One
created without a resize border is guarded only when its own thread shows it. If
another program or thread shows it first, that show isn't placed, and MultiWM moves the
window afterwards.

## A new window can jump when its minimum size exceeds the predicted tile

This applies to the layouts other than BSP. BSP publishes every tile an arrival
tries with the splits above it, and both mods fit the window's minimum to them
with the same code (shared/split_geometry.h), so the companion's tile is MultiWM's. MultiWM publishes one predicted admission tile
per workspace before it knows the new window's size limits. The companion reads the window's live minimum when
the app shows it. In Dwindle, if that minimum exceeds the predicted tile but
fits the work area, the companion can grow the rectangle toward neighboring
tiles. MultiWM then checks the existing windows' constraints and may adjust
dividers, choose another insertion point, or float the new window. The
correction can be visible.

A possible fix is to share Dwindle's fitting code and publish the existing
windows' minimum sizes in tile order, the preferred insertion index, and the
divider ratios and settings for admission. When the live minimum exceeds the
published tile, the companion could use those inputs to try the same insertion
points in the same order as MultiWM.

## BSP: windows restored together can jump

Each published BSP restore frame assumes that window is the only one returning.
When several return at once (Win+Shift+M, or several taskbar clicks in quick
succession), the second and later ones use frames computed before the first was
placed, so MultiWM moves them after they appear. With "After focused" they also
all split the same focused window, halving it each time. Minimizing gives up a
window's place, so restoring them never rebuilds the earlier layout either.

A possible fix: treat restores that arrive within one reconcile burst as one
arrival group, splitting the largest tiles in turn, and publish restore frames
for that case.

## BSP: an arrival on a crowded monitor may get no hint

The snapshot holds 16 of the tiles a BSP arrival tries, two per tile, so about 8
tiles. A window that fits none of those on a monitor with more tiles gets no
hint: it shows where the app puts it, then MultiWM moves it to a later tile or
sends it to overflow.

## BSP: an arrival right after another may get no hint

Until a window holds its tile, arrangement may still turn its new split to fit a
later arrival, which the published tiles don't model. While another arrival is
settling, the companion therefore uses only the first published tile, which needs
no turn; a window that doesn't fit that one gets no hint and shows where the app
puts it, then MultiWM moves it.

## An elevated app can lose its custom border color

With Border Color enabled and the companion running inside an elevated app,
Windows can refuse MultiWM's border color write. The companion still blocks
the app's own `DWMWA_BORDER_COLOR` writes because it checks the global setting.
The window can keep its default or previous border color.

A possible fix is to have the companion block an app's writes only for windows
where MultiWM has successfully set and still owns the border color.

## Foreground tracking can lag a handoff Windows doesn't announce

An app can activate a window while Start, Search or Quick Settings still holds
the foreground (traced on 26320). MultiWM checks the live foreground on WinEvents,
shell activation messages, and when the current window minimizes, hides, cloaks
or closes. One check 50 ms later picks up handoffs that were still settling.
Borders and Leave … to App properties follow the same window. A handoff after
that check with no further signal can still leave both stale until another
foreground check.

## A paused hotkey can fail to resume

Another program can claim a key combination while MultiWM temporarily leaves it to
the task switcher or a matching app. If re-registering fails, MultiWM logs the
failure and the hotkey may stay unavailable until a settings reload.

## Arrow keys aren't paused for the first moment of Alt+Tab

The task switcher takes the front while still cloaked, and Windows can report it
in front after it closed and cloaked again (both traced on 26320; after an Esc
the hidden switcher really keeps the focus). So it keeps the arrow keys only
while uncloaked, re-read when it cloaks or uncloaks. In the 30–240 ms between
the switcher taking the front and uncloaking, an Alt+arrow goes to MultiWM
instead of the switcher.

The classic switcher (`TaskSwitcherWnd`, selected through the registry) still
needs a trace.

## Does Alt 0 Have Stricter Limits than Alt - and +?
