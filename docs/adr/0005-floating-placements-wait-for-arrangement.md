# A floating placement waits on the record until arrangement can apply it

When a window needs a floating frame MultiWM chooses, MultiWM records the placement on the window's record (`WindowRecord::pendingFloatingPlacement`), and `ArrangeWorkspace` applies it once the window can be placed (`Placement::PlaceWindowsAwaitingFloatingPlacement`). That happens when a floating rule admits it, or when it becomes a member of the Floating layout: admitted there, moved in from a tiled layout, restored there, or its workspace switched to Floating. The change itself never places the window.

Placing it right then failed whenever the window couldn't be placed yet, and nothing tried again, because arranging a Floating-layout workspace places no window. A desktop move is reconciled before the switch that follows it whenever that switch takes longer than the settle delay (Explorer's animated switch takes about 60 ms to commit). The window, still cloaked on its old desktop, kept the tile from that desktop. Tiled layouts never had this problem because arrangement recomputes every tile each time it runs; this gives floating windows the same footing. A placement that still can't be applied (the window is minimized, cloaked or hung) waits for the next arrangement. The window's own next event triggers that arrangement in the settled pass, so nothing polls.

## Considered Options

- **Place at the change, and retry only when the placement is refused**: keeps a second path for the same intent, and every change that makes a window floating would need its own retry. Rule-floated admission had one such path (`pendingDefaultFloatingCenter`, retried by discovery); it is now this one.
- **Have arrangement of the Floating layout restore every member's remembered frame**: would undo every frame the user or the app chose since, so the layout would no longer float.
