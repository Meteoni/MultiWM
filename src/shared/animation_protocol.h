// How MultiWM and MultiWM Animations work together. Both mods compile this file.
#ifndef MULTIWM_SHARED_ANIMATION_PROTOCOL_H
#define MULTIWM_SHARED_ANIMATION_PROTOCOL_H

#include <windows.h>

namespace AnimationProtocol {

// On a window the animations cloak while it opens, restores or moves: for layout
// it is already shown, so MultiWM tiles it at once and the animation, which
// follows the window's frame, ends in its tile. The value is GetTickCount() when
// the mark was set, never 0. An older mark is ignored, in case it outlived its
// animation, so no animation may wait longer than this for an app.
inline constexpr wchar_t kCloakProperty[] = L"MultiWM.AnimationCloak";
inline constexpr DWORD kCloakMaxAgeMs = 10000;

// The animations' message-only window, one in each process they run in, and the
// message that asks it to get `wParam`, a window of that process, ready to move.
// Covering a window takes a frame or so; asked for a whole layout first, all
// apps do that at the same time. Only a hint: a window that then doesn't move is
// given back within a moment.
inline constexpr wchar_t kAnimatorClass[] = L"WhCompositorWindowAnimationsAnimator";
inline constexpr UINT kPrepareMoveMsg = WM_APP + 2;

}  // namespace AnimationProtocol

#endif  // MULTIWM_SHARED_ANIMATION_PROTOCOL_H
