---
status: accepted
---

# Pinned windows leave the layout

When Windows pins a tiled window to all virtual desktops, MultiWM suspends it in its owning workspace and saves its slot. The remaining tiles close the gap. The pin leaves its tile as Float would leave it: centered at its remembered or default floating size, through the waiting floating placement of ADR 0005. That is the only time MultiWM automatically places a pin; the user moves it freely after that, and desktop switches never move it. Grow, Shrink, and Reset Size act directly on a resizable pin and preserve its saved slot. A floating window stays floating and isn't moved. Unpinning at home restores the saved slot, and the pin's last frame becomes the window's remembered floating frame. Unpinning on another desktop follows the usual ownership rules. Automatic migrates the window and Manual forgets it.

On Explorer 10.0.26100, pinning or unpinning a window or an app fired no WinEvent. Each change fired `ViewVirtualDesktopChanged` at slot 9 in the Current notification ABI. The callback queues a settled pass over known windows. The desktop ownership pass reads `GetWindowDesktopId`, which reports a marker GUID for a pinned window or pinned app and a real desktop GUID after unpinning.

## Considered Options

- **A tiled copy on every desktop**. Duplicate records can linger, repositioning the pin on every switch can flicker, and pins can join Manual groups without an explicit command.
- **Floating**. Floating discards the saved slot the window needs on unpin.
- **Leaving the pin where its tile was**. It covers the tiles that close the gap, at the tile's size.
- **Centering it at its current size**. A large tile stays large and covers the middle of the screen; no other path in MultiWM floats a window that way.
- **Detecting pins from WinEvents or foreground changes**. Pin changes fire no WinEvent and can happen while the foreground window stays the same.
