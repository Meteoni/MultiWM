// Which windows' borders MultiWM colors: MultiWM writes their colors, and the
// companion keeps apps from writing over them.
#ifndef MULTIWM_SHARED_COLORABLE_BORDER_H
#define MULTIWM_SHARED_COLORABLE_BORDER_H

namespace SharedBorders {

// True for a top-level window whose border MultiWM colors: one with a caption,
// a sizing frame, or no popup style, as the accent-border mod picks them with
// "Target special windows" on. Tool windows count (Flow Launcher's is one), and
// so do hidden ones, which then have their color when they show.
inline bool HasColorableBorder(HWND hwnd) {
  const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
  if (style & WS_CHILD) return false;
  return (style & WS_CAPTION) == WS_CAPTION || (style & WS_THICKFRAME) || !(style & WS_POPUP);
}

}  // namespace SharedBorders

#endif  // MULTIWM_SHARED_COLORABLE_BORDER_H
