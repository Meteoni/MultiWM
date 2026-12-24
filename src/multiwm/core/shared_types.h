// Shared platform declarations, configuration values and message types.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

#include <aclapi.h>
#include <dwmapi.h>
#include <initguid.h>
#include <objbase.h>
#include <objectarray.h>
#include <sddl.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <windhawk_utils.h>
#include <windows.h>
#include <winver.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <climits>
#include <cassert>
#include <cstdarg>
#include <deque>
#include <functional>
#include <memory>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cwctype>
#include <cstring>
#include <new>
#include <optional>
#include <regex>
#include <array>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// src/shared/ (included first by src/multiwm/multiwm.cpp) is shared with the MultiWM
// Companion mod and defines WindowRuleTreatment and the companion snapshot ABI.

//
// Runtime ownership
// -----------------
// OS callbacks (WinEvent + private virtual-desktop COM) never mutate workspace
// state directly. They enqueue messages onto the STA WM thread. That thread owns
// command handling, lifecycle reconciliation, workspace mutation, placement, and
// UI refresh sequencing.
//
// Event flow
// ----------
// WinEvent / VD callback
//        -> WM thread message
//        -> reconcile observed OS state into the model
//        -> arrange only affected workspaces
//        -> refresh user feedback
//
// Logical ownership
// -----------------
// Model                    workspace values, membership and durable preferences
// Layout                   rectangle allocation, planning and resize learning
// Placement                floating/tiled placement, transactions and conformance
// Reconcile                observed ownership, discovery and window routing
// Platform::Windows        native window observations and checked native placement
// Platform::Monitors       monitor identity, DPI and physical work areas
// Platform::WindowEvents   WinEvent adapter and queueing
// Platform::VirtualDesktop private shell COM adapter and notification sink
// Configuration            settings parsing and loading
// RuntimeLifecycle         STA dispatch, hotkeys, startup and recovery
// TrayUi / Diagnostics     presentation and observability
//
// Each namespace lives in the matching src/ folder (Model -> model/, Platform ->
// platform/, and so on). Namespaces show who owns a function; because everything
// is one source file, they do not hide anything from other code.
// core/forward_declarations.h lists the calls needed before their definition.
//
// Model invariants
// ----------------
// 1. Workspace::records is the authoritative set of logically known HWNDs.
// 2. Each Tiled or Suspended record has exactly one slot, in layout order; a
//    Floating record has none.
// 3. Suspending a window leaves its slot, with its size, where it is; the
//    layout skips it until the window is restored, floated or forgotten.
// 4. A slot's size is a weight in Columns, Rows and the stack of Master + Stack,
//    and the ratio of the split after it in Dwindle (the last one's is dormant
//    until another window follows). Slots the layout doesn't size, the first of
//    Master + Stack included, keep the default.
// 5. BSP keeps a split tree with one leaf per tiled or maximized window; the
//    tiled order is the order of its active leaves, left to right.
// 6. A managed HWND has exactly one desktop+monitor workspace owner.
// 7. Visibility/cloak events are dirty signals; ownership comes from explicit
//    desktop/monitor queries, not from cloak state.
// 8. Management mode controls group membership policy, not the core WM pipeline:
//    Automatic admits unknown HWNDs and migrates managed HWNDs between workspaces;
//    Manual admits only through explicit commands, forgets minimized members, and
//    releases membership when a managed HWND moves to another virtual desktop.
//    Maximized/fullscreen tiled members are suspended and restore to their
//    slot when they return to a normal window state.
// 9. Floating geometry is remembered independently of tiled geometry. Tiling and
//    geometry adoption never overwrite the last meaningful floating rectangle.
//
// If a change cannot be explained in terms of those invariants, it probably
// belongs in the observation/reconciliation layer rather than layout code.

#define SAFE_RELEASE(p) \
  do {                  \
    if (p) {            \
      (p)->Release();   \
      (p) = nullptr;    \
    }                   \
  } while (0)

// Private virtual-desktop interface types are deliberately incomplete here.
// Their ABI definitions live in the Platform::VirtualDesktop section after the
// model/layout code, so maintainers encounter the WM model before shell internals.
namespace Platform::VirtualDesktop {
struct IVirtualDesktop;
struct IVirtualDesktopManagerInternal;
struct IVirtualDesktopNotificationService;
struct VirtualDesktopNotificationObject;

struct NotificationInterfaceConfig {
  IID iid{};
  int methodCount = 0;
  int currentChangedIndex = -1;
  bool currentChangedHasMonitors = false;
};

struct VirtualDesktopAbiProfile {
  IID managerInternal{};
  IID virtualDesktop{};
  bool usesHMonitor = false;
  int getDesktopsIndex = 7;
  int switchDesktopIndex = 9;
  int createDesktopIndex = 10;
  int moveDesktopIndex = -1;
  int removeDesktopIndex = 11;
  int animatedSwitchIndex = -1;
  int animationWaitIndex = -1;
  NotificationInterfaceConfig notification{};
};

bool InitializeVirtualDesktopAPI();
void CleanupVirtualDesktopAPI();
void AbandonVirtualDesktopAPIForShellRestart();
bool GetCurrentDesktopId(GUID* outGuid);
bool GetWindowDesktopIdSafe(HWND hwnd, GUID* outGuid);
// Shell markers for a pinned view or app, neither of which owns a desktop.
inline bool IsPinnedDesktopId(const GUID& desktopId) {
  constexpr GUID pinnedWindow = {0xC2DDEA68, 0x66F2, 0x4CF9, {0x82, 0x64, 0x1B, 0xFD, 0x00, 0xFB, 0xBB, 0xAC}};
  constexpr GUID pinnedApp = {0xBB64D5B7, 0x4DE3, 0x4AB2, {0xA8, 0x7C, 0xDB, 0x76, 0x01, 0xAE, 0xA7, 0xDC}};
  return IsEqualGUID(desktopId, pinnedWindow) || IsEqualGUID(desktopId, pinnedApp);
}
bool IsWindowOnCurrentDesktopSafe(HWND hwnd, BOOL* onCurrent);
bool RegisterVirtualDesktopNotifications();
bool GetDesktopIdsInOrder(std::vector<GUID>* desktopIds);
bool CreateDesktopAfter(const GUID& sourceDesktop, GUID* desktopId, int* desktopNumber);
bool IsDesktopEmptyExcept(const GUID& desktopId, HWND allowedWindow = nullptr);
bool RemoveEmptyOverflowDesktop(const GUID& desktopId, const GUID& fallbackDesktop);
// Moves `hwnd` from `sourceDesktop` to `desktopId`; true when it is seen there
// afterwards. `mayMove` says whether the caller still wants that. Shell calls can
// deliver events that change the answer, so it is asked again between them, the
// last time just before the move; a later change is the caller's to check.
bool MoveWindowToDesktop(HWND hwnd, DWORD processId, const GUID& sourceDesktop, const GUID& desktopId,
                         const std::function<bool()>& mayMove);
// Makes `desktopId` the current desktop. True when the shell accepted the
// switch, which can finish later. Asks `maySwitch` as MoveWindowToDesktop does.
bool SwitchToDesktop(const GUID& desktopId, const std::function<bool()>& maySwitch);

struct DesktopMetadata {
  std::wstring name;
  int number = 0;
};

DesktopMetadata ReadDesktopMetadata(const GUID& desktopId);

// True only when the shell answers and reports `desktopId` as the active desktop.
// A failed query counts as "no". Makes one COM call, which may deliver messages.
inline bool IsCurrentDesktop(const GUID& desktopId) {
  GUID current{};
  return GetCurrentDesktopId(&current) && IsEqualGUID(current, desktopId);
}

// True only when the shell answers and reports that `hwnd` lives on `desktopId`.
// A failed query counts as "no". Makes one COM call, which may deliver messages.
inline bool IsWindowOnDesktop(HWND hwnd, const GUID& desktopId) {
  GUID owner{};
  return GetWindowDesktopIdSafe(hwnd, &owner) && IsEqualGUID(owner, desktopId);
}

// True for a visible window pinned to all desktops, managed or not. Asked of
// visible windows only: each ask is a COM call into Explorer, and a window is
// checked again when it shows (border colors, Keep Pinned Windows on Top).
inline bool IsVisibleWindowPinned(HWND hwnd) {
  if (!IsWindowVisible(hwnd)) return false;
  GUID desktop{};
  return GetWindowDesktopIdSafe(hwnd, &desktop) && IsPinnedDesktopId(desktop);
}
}  // namespace Platform::VirtualDesktop

namespace RuntimeLifecycle {
void RequestMaintenance(bool resetAttempts = false);
void RunMaintenanceNow();
void NotifyShellRestarted();
void NotifyDisplayTopologyChanged();
}  // namespace RuntimeLifecycle

// Narrow platform surface used by the WM core. The private COM implementation
// lives with the other Windows adapters near the end of the source.

// Hotkey IDs are stable message identifiers, not user configuration.
enum HotkeyIds {
  HK_TILE = 1,
  HK_LAYOUT = 2,
  HK_SWAP_MASTER = 3,
  HK_MANAGEMENT_MODE_TOGGLE = 4,
  HK_FLOAT_FOCUSED = 5,
  HK_DIAGNOSTIC_DUMP = 6,
  HK_PROMOTE_WINDOW = 7,
  HK_DEMOTE_WINDOW = 8,
  HK_GROW_WINDOW = 9,
  HK_SHRINK_WINDOW = 10,
  HK_RESET_WINDOW_SIZE = 11,
  // Arrow keys: each action's four directions in Direction order.
  HK_FOCUS_LEFT = 12,
  HK_FOCUS_RIGHT = 13,
  HK_FOCUS_UP = 14,
  HK_FOCUS_DOWN = 15,
  HK_MOVE_LEFT = 16,
  HK_MOVE_RIGHT = 17,
  HK_MOVE_UP = 18,
  HK_MOVE_DOWN = 19,
  HK_RESIZE_LEFT = 20,
  HK_RESIZE_RIGHT = 21,
  HK_RESIZE_UP = 22,
  HK_RESIZE_DOWN = 23,
  HK_CLOSE_WINDOW = 24,
  HK_PAUSE_WORKSPACE = 25,
};

// An arrow key's direction on screen.
enum class Direction { Left, Right, Up, Down };

constexpr bool IsHorizontal(Direction direction) {
  return direction == Direction::Left || direction == Direction::Right;
}

// Right and Down: toward larger screen coordinates.
constexpr bool IsForward(Direction direction) {
  return direction == Direction::Right || direction == Direction::Down;
}

// Messages consumed by the serialized WM thread.
constexpr UINT WM_APP_MOVE_SIZE_END = WM_APP + 1;
constexpr UINT WM_APP_WINDOW_EVENT = WM_APP + 2;
constexpr UINT WM_APP_VIRTUAL_DESKTOP_CHANGED = WM_APP + 3;
constexpr UINT WM_APP_VIEW_VIRTUAL_DESKTOP_CHANGED = WM_APP + 4;
constexpr UINT WM_APP_LAYOUT_CYCLE = WM_APP + 5;
constexpr UINT WM_APP_RECONCILE_NOW = WM_APP + 6;
constexpr UINT WM_APP_LAYOUT_SET = WM_APP + 7;
constexpr UINT WM_APP_MANAGEMENT_MODE_SET = WM_APP + 8;
constexpr UINT WM_APP_TILE_WORKSPACE = WM_APP + 9;
constexpr UINT WM_APP_FOREGROUND_CHANGED = WM_APP + 10;
constexpr UINT WM_APP_MOVE_SIZE_START = WM_APP + 11;
constexpr UINT WM_APP_CONVERT_OLD_WINDOW_RULES = WM_APP + 12;  // Old rule format: remove in 1.19.
constexpr UINT WM_APP_PAUSE_WORKSPACE = WM_APP + 13;  // wParam: the HMONITOR.
// lParam: a window that answered after it didn't (Placement::WatchForAnswer).
constexpr UINT WM_APP_WINDOW_ANSWERED = WM_APP + 14;
// Windows' accent color changed: window borders are colored again.
constexpr UINT WM_APP_ACCENT_COLOR_CHANGED = WM_APP + 15;
// lParam: a window that answered after a focus change; wParam: asks left
// (WindowBorders::RewriteAfterAnswer).
constexpr UINT WM_APP_BORDER_ANSWERED = WM_APP + 16;
// lParam: a window that answered after MultiWM asked it to be ordinary, not
// on top; wParam: that ask's number (Reconcile::NotOnTopLanded).
constexpr UINT WM_APP_NOT_ON_TOP_ANSWERED = WM_APP + 17;
// The window in front hid, cloaked, minimized or was destroyed: focus follows
// the window in front now (RuntimeLifecycle::FollowForeground).
constexpr UINT WM_APP_FOCUSED_WINDOW_GONE = WM_APP + 18;
// A task switcher window cloaked or uncloaked: the hotkeys the focused window
// keeps are read again (RuntimeLifecycle::FollowForegroundKeys).
constexpr UINT WM_APP_TASK_SWITCHER_CHANGED = WM_APP + 19;
// wParam: the shell activation code; lParam: the HWND reported by the shell.
constexpr UINT WM_APP_SHELL_FOREGROUND_CHANGED = WM_APP + 20;
// A taskbar moved, resized, showed or uncloaked while Leave Room for
// Auto-hidden Taskbar is on: workspaces are laid out again if a dock changed
// (Platform::Monitors::ObserveTaskbarDocks).
constexpr UINT WM_APP_TASKBAR_CHANGED = WM_APP + 21;
// A suspended window's frame changed: wakes the loop so the companion snapshot
// is rebuilt (CompanionSnapshot::NotifySuspendedFrameChanged).
constexpr UINT WM_APP_SUSPENDED_FRAME_CHANGED = WM_APP + 22;
enum class WmMessageDisposition {
  Handled,
  DispatchToWindows,
};

// Bsp is last so the earlier values, which settings digests and diagnostics
// record, keep their numbers.
enum class TileLayout { MasterStack, Columns, Rows, MasterStackH, Dwindle, Monocle, Floating, Bsp, COUNT };

// Every name a layout goes by, in TileLayout order.
struct LayoutNames {
  const wchar_t* setting;     // Settings value, e.g. "master_stack".
  const wchar_t* display;     // Tray menu and single-monitor tooltip.
  const wchar_t* toast;       // Toasts and the per-monitor tooltip rows.
  const wchar_t* trayIcon;    // Two-letter text of the built-in tray icon.
  const wchar_t* diagnostic;  // Diagnostic reports.
};

inline constexpr LayoutNames kLayoutNames[] = {
    {L"master_stack", L"Master + Stack (Vertical)", L"Master + Stack V", L"MV", L"MasterStack"},
    {L"columns", L"Columns", L"Columns", L"CL", L"Columns"},
    {L"rows", L"Rows", L"Rows", L"RW", L"Rows"},
    {L"master_stack_h", L"Master + Stack (Horizontal)", L"Master + Stack H", L"MH", L"MasterStackH"},
    {L"dwindle", L"Dwindle", L"Dwindle", L"DW", L"Dwindle"},
    {L"monocle", L"Monocle", L"Monocle", L"MN", L"Monocle"},
    {L"floating", L"Floating", L"Floating", L"FL", L"Floating"},
    {L"bsp", L"BSP", L"BSP", L"BS", L"Bsp"},
};
static_assert(std::size(kLayoutNames) == static_cast<size_t>(TileLayout::COUNT),
              "kLayoutNames needs one entry per TileLayout");

// The names of `layout`, or nullptr for COUNT and out-of-range values.
inline const LayoutNames* FindLayoutNames(TileLayout layout) {
  const auto index = static_cast<size_t>(layout);
  return index < std::size(kLayoutNames) ? &kLayoutNames[index] : nullptr;
}

// What Set Master (Alt+M by default) and Promote / Demote (Alt+, / .) do in a
// layout: nothing; move the window through the slots; or, in a split tree,
// trade places with the largest window and rotate the focused split.
enum class OrderKeys { None, Slots, SplitTree };

// How layouts differ in admission, overflow and commands: the choices code
// outside layout/ and model/ would otherwise make by naming a layout. A new
// layout states them here once. In TileLayout order (kLayoutPolicies).
struct LayoutPolicy {
  // A burst of new windows inserted after the focused one chains: each goes
  // after the previous arrival, preserving enumeration order. Otherwise every
  // arrival splits the same anchor (BSP keeps splitting the focused leaf).
  bool burstChainsArrivals = true;
  // Automatic overflow's can't-fit floats are toasted even outside a user
  // command. The auto-tiling limit's floats stay quiet in every layout.
  bool announcesSpaceFloats = false;
  // Drops near a tile's edge (BSP Split Edge Size) split it instead of swapping.
  bool edgeDropZones = false;
  // Companion hints for a new or restored window whose first slot can't fit
  // use the slot settling recovery moves it to. Otherwise they give no tile.
  bool predictsRecoveredTile = false;
  OrderKeys orderKeys = OrderKeys::Slots;
  // Arrow-key focus and move step through the tiled windows in order (Left and
  // Up: back) instead of by position, because every window shares one tile.
  bool arrowKeysFollowOrder = false;
};

inline constexpr LayoutPolicy kLayoutPolicies[] = {
    {},  // MasterStack
    {},  // Columns
    {},  // Rows
    {},  // MasterStackH
    {},  // Dwindle
    {.arrowKeysFollowOrder = true},  // Monocle
    {.orderKeys = OrderKeys::None},  // Floating
    {.burstChainsArrivals = false, .announcesSpaceFloats = true, .edgeDropZones = true,
     .predictsRecoveredTile = true, .orderKeys = OrderKeys::SplitTree},  // Bsp
};
static_assert(std::size(kLayoutPolicies) == static_cast<size_t>(TileLayout::COUNT),
              "kLayoutPolicies needs one entry per TileLayout");

// `layout`'s policy; the defaults for COUNT and out-of-range values.
inline const LayoutPolicy& LayoutPolicyOf(TileLayout layout) {
  static constexpr LayoutPolicy kDefault{};
  const auto index = static_cast<size_t>(layout);
  return index < std::size(kLayoutPolicies) ? kLayoutPolicies[index] : kDefault;
}

// Master + Stack in either orientation: one master window plus a weighted stack.
constexpr bool IsMasterStackLayout(TileLayout layout) {
  return layout == TileLayout::MasterStack || layout == TileLayout::MasterStackH;
}

// Columns or Rows: every window is a peer with one weight each.
constexpr bool IsGridLayout(TileLayout layout) {
  return layout == TileLayout::Columns || layout == TileLayout::Rows;
}
enum class MouseMoveBehavior { Float, Swap };
// WindowRuleTreatment is defined in shared/window_rules.h.
enum class ManagementMode { Manual, Automatic };
enum class AutomaticNewWindowPosition { LastSlot, AfterFocused };

static std::vector<TileLayout> MakeBuiltInLayoutCycle() {
  return {
      TileLayout::MasterStack,
      TileLayout::MasterStackH,
      TileLayout::Dwindle,
      TileLayout::Columns,
      TileLayout::Rows,
      TileLayout::Monocle,
      TileLayout::Floating,
      TileLayout::Bsp};
}

struct WorkspaceInsets {
  LONG left = 6;
  LONG top = 6;
  LONG right = 6;
  LONG bottom = 6;
};

struct FloatingDefaultSize {
  LONG width = 960;
  LONG height = 640;
};

namespace Placement {
// Where Placement::PlaceFloatingWindowByHint (placement/floating.h) should put a
// window that becomes floating. Here rather than in placement/, because a window
// record can hold one it waits for (WindowRecord::pendingFloatingPlacement).
enum class FloatingPlacementIntent {
  PassiveRestore,          // Reuse the remembered floating frame when it is on this monitor.
  PreserveAnchor,          // Keep the window centered on `anchor` (where the user dropped it).
  CenterWithFloatingSize,  // Center on the workspace at the remembered/default floating size.
  NewWindowCenter,         // Center at the size a new floating window gets (rules apply).
                           // Also what Reset Window Size does to a floating window.
  RuleFloatedCenter,       // A window a floating rule admitted: centered at its own size, or
                           // at the size its override_size rule names (Automatic mode).
                           // Does nothing if the frame is unknown.
  FailureCenter,           // Fallback after a failed tile: back to the remembered floating
                           // frame, as PassiveRestore; without one (a new window), like
                           // NewWindowCenter, but rules that preserve the app's size are ignored.
  RestoreWorkspaceFrame,   // Restore the remembered frame exactly, if reachable.
  RetryFrame,               // Retry a resolved placement, even after its hold expires.
};
struct FloatingPlacementHint {
  FloatingPlacementIntent intent = FloatingPlacementIntent::PassiveRestore;
  POINT anchor{};  // Physical screen pixels; used only by PreserveAnchor.
  RECT retryFrame{};
  bool followAppSize = false;
  bool alreadyAttempted = false;
};
}  // namespace Placement

enum class RuleMonitor { Any, Primary, NonPrimary, Specific };

// One command of a configured window rule. A rule with several commands becomes
// one WindowRule per command, in order, each with the rule's match groups.
struct WindowRule {
  WindowRuleTreatment treatment = WindowRuleTreatment::Exclude;
  std::vector<RuleMatchGroup> matchGroups;
  uint8_t events = kRuleOnDiscovered;  // WindowRuleEvent bits; actions only.
  bool runOnce = true;
  int ruleNumber = 0;  // The rule it came from, counting from 1, for messages.
  // The rule's content (matching, events, actions), as GlazeWM keys Run once:
  // the same for every command of a rule, and unchanged across settings
  // reloads unless the rule itself is edited.
  uint64_t runKey = 0;
  bool preserveFloatingSize = true;
  bool useWorkspaceSize = false;
  FloatingDefaultSize floatingSizeDip{};
  RuleMonitor monitor = RuleMonitor::Any;
  std::wstring monitorId;
  int desktopNumber = 0;
  std::wstring desktopNameContains;
  bool followWindow = false;
};

struct WorkspaceInitializationRule {
  std::wstring desktopNameContains;
  int desktopNumber = 0;
  RuleMonitor monitor = RuleMonitor::Any;
  std::wstring monitorId;
  TileLayout layout = TileLayout::MasterStack;
  int settingsIndex = 0;
};

// Used when the diagnostics Output Directory setting is blank.
inline constexpr wchar_t kDefaultDiagnosticsOutputPath[] = L"%USERPROFILE%\\Documents\\MultiWMDiagnostics";

// Windhawk settings and immutable-at-runtime policy values. Settings reloads
// replace these fields; transient WM state lives in WmRuntime instead.
struct SettingsState {
  UINT reconcileDelayMs = 50;
  UINT slowApplicationDelayMs = 250;
  UINT conformanceLeaseMs = 3000;
  UINT conformanceRepairIntervalMs = 75;

  UINT tilingModifiers = MOD_ALT;
  UINT tileKey = 'T';
  UINT pauseWorkspaceKey = 'U';
  UINT layoutKey = 'L';
  UINT swapMasterKey = 'M';
  UINT promoteWindowKey = VK_OEM_COMMA;
  UINT demoteWindowKey = VK_OEM_PERIOD;
  UINT managementModeToggleKey = 'R';
  UINT floatFocusedKey = 'F';
  UINT closeWindowKey = 0;
  UINT growWindowKey = VK_OEM_PLUS;
  UINT shrinkWindowKey = VK_OEM_MINUS;
  UINT resetWindowSizeKey = '0';
  LONG resizeStepPercent = 5;  // Of the work area's span, per grow/shrink step.
  UINT diagnosticDumpKey = 0;
  // In Manual mode, Tile Workspace on a tiled workspace pauses it and puts its
  // windows back where they were (Commands::ToggleTilingOff).
  bool tileWorkspaceToggles = false;
  // Held with an arrow key for each arrow action (ArrowHotkeyBinding); 0 is off.
  UINT arrowFocusModifiers = 0;
  UINT arrowMoveModifiers = 0;
  UINT arrowResizeModifiers = 0;

  // User-facing pixel values are logical pixels at 96 DPI; scale only at a
  // concrete monitor/window boundary so stored screen geometry remains physical.
  WorkspaceInsets insetsDip{};
  // Also keep tiles clear of auto-hidden taskbars (Platform::Monitors::TaskbarDockCuts).
  bool autoHideTaskbarSpace = false;
  LONG gapDip = 6;
  FloatingDefaultSize floatingDefaultSizeDip{};
  LONG masterPercent = 50;
  bool reverseDwindle = false;
  size_t adaptiveDwindleSlots = 2;
  LONG adaptiveDwindlePercentage = 40;

  // The mode MultiWM starts in. The current mode lives in WmRuntime: the
  // management-mode hotkey and tray menu change it, and a settings reload keeps
  // it unless this default itself changed.
  ManagementMode defaultManagementMode = ManagementMode::Automatic;
  MouseMoveBehavior mouseMoveBehavior = MouseMoveBehavior::Float;
  LONG bspSplitEdgePercent = 25;
  LONG dragPreviewFillOpacity = 25;
  LONG dragPreviewOutlineOpacity = 100;
  LONG dragPreviewOutlineWidthDip = 4;
  LONG dragPreviewOutlineRadiusDip = 8;
  LONG dragPreviewIconSizeDip = 32;
  UINT dragPreviewFadeMs = 96;
  // Window border colors (WindowBorders). No color chosen means the accent
  // color for the focused window and one derived from it for pinned windows.
  bool borderColorsEnabled = false;
  std::optional<COLORREF> focusedBorderColor;
  std::optional<COLORREF> pinnedBorderColor;
  AutomaticNewWindowPosition automaticNewWindowPosition =
      AutomaticNewWindowPosition::LastSlot;
  TileLayout defaultLayout = TileLayout::MasterStack;
  std::vector<TileLayout> layoutCycle = MakeBuiltInLayoutCycle();
  std::vector<WorkspaceInitializationRule> workspaceInitializationRules;
  std::vector<WindowRule> windowRules;
  // Rules read from the old windowRules.Rules format (converted, after the
  // rest, one each). Old rule format: remove in 1.19.
  size_t legacyWindowRuleCount = 0;
  // Some rule matches a title or runs on title changes, so MultiWM watches them.
  bool windowRulesWatchTitles = false;
  bool windowRulesWatchFocus = false;  // Some rule runs when a window is focused.
  bool windowRulesKeepOnTop = false;   // Some rule has the Keep on Top property.
  bool keepPinnedOnTop = true;         // Windows pinned to all desktops stay on top.
  bool windowRulesLeaveKeysByTitle = false;  // Some Leave ... to App property matches a title.
  size_t automaticWindowLimit = 0;
  bool overflowCreateDesktop = false;
  bool overflowTryOtherMonitors = false;
  struct MonitorWindowLimit {
    RuleMonitor monitor = RuleMonitor::Specific;
    std::wstring monitorId;
    size_t limit = 0;
  };
  std::vector<MonitorWindowLimit> monitorWindowLimits;
  std::wstring diagnosticsOutputPath = kDefaultDiagnosticsOutputPath;

  // Settings the last load couldn't use, each as a short toast line ("Window
  // rule 3 ignored: invalid size"). The WM thread shows them once it starts.
  std::vector<std::wstring> problems;

  bool DragPreviewEnabled() const {
    return mouseMoveBehavior == MouseMoveBehavior::Swap && (dragPreviewFillOpacity > 0 || dragPreviewOutlineOpacity > 0);
  }
};

// One configurable hotkey: its message ID, the Windhawk setting naming its key,
// where the parsed key is kept, its name as the settings show it (for logs and
// the "unavailable" toast), and whether holding the key repeats it. Every hotkey
// uses SettingsState::tilingModifiers. Listed, and registered, in the settings'
// order, so when two hotkeys share a key the one listed first gets it. The
// command each ID runs is chosen in HandleWmThreadMessage.
struct HotkeyBinding {
  HotkeyIds id;
  PCWSTR setting;
  UINT SettingsState::*key;
  const wchar_t* name;
  bool allowRepeat;
};

inline constexpr HotkeyBinding kHotkeyBindings[] = {
    {HK_TILE, L"hotkeys.TileKey", &SettingsState::tileKey, L"Tile Workspace", false},
    {HK_PAUSE_WORKSPACE, L"hotkeys.PauseKey", &SettingsState::pauseWorkspaceKey, L"Pause Tiling", false},
    {HK_LAYOUT, L"hotkeys.LayoutKey", &SettingsState::layoutKey, L"Cycle Layout", false},
    {HK_SWAP_MASTER, L"hotkeys.SwapMasterKey", &SettingsState::swapMasterKey, L"Set Master Window", false},
    {HK_PROMOTE_WINDOW, L"hotkeys.PromoteWindowKey", &SettingsState::promoteWindowKey, L"Promote Focused Window",
     true},
    {HK_DEMOTE_WINDOW, L"hotkeys.DemoteWindowKey", &SettingsState::demoteWindowKey, L"Demote Focused Window", true},
    {HK_MANAGEMENT_MODE_TOGGLE, L"hotkeys.ManagementModeToggleKey", &SettingsState::managementModeToggleKey,
     L"Toggle Window Management Mode", false},
    {HK_FLOAT_FOCUSED, L"hotkeys.FloatFocusedKey", &SettingsState::floatFocusedKey, L"Float Focused Window", false},
    {HK_CLOSE_WINDOW, L"hotkeys.CloseWindowKey", &SettingsState::closeWindowKey, L"Close Focused Window", false},
    {HK_GROW_WINDOW, L"hotkeys.WindowSize.GrowKey", &SettingsState::growWindowKey, L"Grow Focused Window", true},
    {HK_SHRINK_WINDOW, L"hotkeys.WindowSize.ShrinkKey", &SettingsState::shrinkWindowKey, L"Shrink Focused Window",
     true},
    {HK_RESET_WINDOW_SIZE, L"hotkeys.WindowSize.ResetKey", &SettingsState::resetWindowSizeKey,
     L"Reset Focused Window Size", false},
    {HK_DIAGNOSTIC_DUMP, L"hotkeys.DiagnosticDumpKey", &SettingsState::diagnosticDumpKey, L"Write Diagnostic Report",
     false},
};

// What an arrow-key hotkey does to the focused window.
enum class ArrowAction { Focus, Move, Resize };

// One arrow-key hotkey: an action toward a direction, using the action's
// modifiers (none: off). Registered after kHotkeyBindings; holding it repeats.
struct ArrowHotkeyBinding {
  HotkeyIds id;
  ArrowAction action;
  Direction direction;
  UINT SettingsState::*modifiers;
  const wchar_t* name;  // The action, as the settings show it.
};

inline constexpr ArrowHotkeyBinding kArrowHotkeyBindings[] = {
    {HK_FOCUS_LEFT, ArrowAction::Focus, Direction::Left, &SettingsState::arrowFocusModifiers, L"Arrow Key Focus"},
    {HK_FOCUS_RIGHT, ArrowAction::Focus, Direction::Right, &SettingsState::arrowFocusModifiers, L"Arrow Key Focus"},
    {HK_FOCUS_UP, ArrowAction::Focus, Direction::Up, &SettingsState::arrowFocusModifiers, L"Arrow Key Focus"},
    {HK_FOCUS_DOWN, ArrowAction::Focus, Direction::Down, &SettingsState::arrowFocusModifiers, L"Arrow Key Focus"},
    {HK_MOVE_LEFT, ArrowAction::Move, Direction::Left, &SettingsState::arrowMoveModifiers, L"Arrow Key Move"},
    {HK_MOVE_RIGHT, ArrowAction::Move, Direction::Right, &SettingsState::arrowMoveModifiers, L"Arrow Key Move"},
    {HK_MOVE_UP, ArrowAction::Move, Direction::Up, &SettingsState::arrowMoveModifiers, L"Arrow Key Move"},
    {HK_MOVE_DOWN, ArrowAction::Move, Direction::Down, &SettingsState::arrowMoveModifiers, L"Arrow Key Move"},
    {HK_RESIZE_LEFT, ArrowAction::Resize, Direction::Left, &SettingsState::arrowResizeModifiers, L"Arrow Key Resize"},
    {HK_RESIZE_RIGHT, ArrowAction::Resize, Direction::Right, &SettingsState::arrowResizeModifiers,
     L"Arrow Key Resize"},
    {HK_RESIZE_UP, ArrowAction::Resize, Direction::Up, &SettingsState::arrowResizeModifiers, L"Arrow Key Resize"},
    {HK_RESIZE_DOWN, ArrowAction::Resize, Direction::Down, &SettingsState::arrowResizeModifiers,
     L"Arrow Key Resize"},
};

constexpr UINT DirectionKey(Direction direction) {
  switch (direction) {
    case Direction::Left: return VK_LEFT;
    case Direction::Right: return VK_RIGHT;
    case Direction::Up: return VK_UP;
    case Direction::Down: return VK_DOWN;
  }
  return 0;
}

struct MoveSizeGesture;
