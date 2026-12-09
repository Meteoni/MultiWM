---
status: accepted
---

# Placements are checked and held, not sent and forgotten

MultiWM places a workspace's window synchronously and keeps watching the result. Before a placement that resizes the window, it asks for the window's size limits (`WM_GETMINMAXINFO`, `PlacementResizes`). The reply also shows whether the app answers. The placement then gets a lease that retries it if it was refused and holds it if it landed (`PlaceUnderLease`). A window that didn't answer gets one `WM_NULL` through `SendMessageCallback` and is retried when it answers, however late (`WatchForAnswer`). The rules are numbered at the top of `placement/conformance.h`, and tiled and floating windows follow the same ones. The rule was set after WinRAR on a Floating workspace never got centered: its first placement went unanswered and nothing tried again. A lease is only safe if its target is one the app can accept and it ends only for a real reason, so every part of this is needed.

During a lease, only a drag counts as the user's move. Every other move is treated as the app's and is put back, even onto another monitor. Users move and resize windows with the mouse, so a keyboard move within the lease's few seconds is rare, and undoing it, each time until the lease ends, is accepted (see `docs/KNOWN_ISSUES.md`).

The one thing an app may change during a lease is the size of a window floated at its own size (a Floating Size of "App", or a floating rule without one). Such a window is held centered, not at a size: when the app resizes it, the new size stays and the window is centered again, and the deadline doesn't move. The companion's hold does the same. Modern Winver showed why: its window is a reused frame, sized by Windows only after the launch, so holding the size it had when placed kept the frame's leftover size. A window that should be left alone entirely is what Exclude is for.

Each window records whether its current size came from a tile, the app, or a user, rule or setting. Changing layouts or suspending a window leaves that origin intact, with one exception: a window that stays on its tile as its workspace enters the Floating layout keeps that size as its floating size. Float Focused and passive restores prefer a remembered floating size when replacing a tile's size, then a named size or the default. A rule that floats a window uses its named size first.

An App-size placement can use the app's latest meaningful dimensions even while the window shows a companion prediction or a tile. A pending placement stores its own target separately from the last floating frame the window actually showed. An unanswered Grow retries its fixed size. An unanswered center repair uses the app's size when it answers, at the original center. A retry after the hold's deadline can complete the placement, with the hold already ended.

## Considered Options

- **Fire and forget with `SWP_ASYNCWINDOWPOS`**, as komorebi and GlazeWM do, with no check afterwards. A queued frame can be out of date by the time the app applies it, including against limits the app raised meanwhile, and MultiWM needs the result at once to decide what to do next.
- **Trust cached size limits, and ask again only when a window drifts.** MultiWM's placements skip Windows' own clamp (`SWP_NOSENDCHANGING`), and an app can raise its minimum at any time. With stale limits, MultiWM would hold a window below its minimum.
- **Retry a busy app on a timer.** It polls while the app is busy and gives up on one that stays busy past the timer. The answer callback costs nothing while waiting and also catches apps Windows never marks as hung.
- **Center a floating window once without holding it.** Tried and reverted the same day: floating windows would again follow different rules from tiled ones.
- **Treat any user input since the lease began as the user's move.** Built and removed the same day: far too coarse, because mouse movement counts as input. Don't bring back input-based guesses for this.
