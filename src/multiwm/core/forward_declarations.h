// Declarations of functions that earlier chapters call before the chapter that
// defines them (see the include order in src/multiwm/multiwm.cpp). For example, layout
// placement/arrangement.h starts conformance leases, but BeginConformanceLease is
// defined later, in placement/conformance.h.
//
// When you get "use of undeclared identifier" for a function defined in a later
// file, add its declaration here, next to its owner's namespace. Keep the
// signature (including default arguments) identical to the definition.
namespace Placement {
// Defined in placement/arrangement.h.
static void ArrangeWorkspace(const DesktopMonitorKey& key, HWND preferredTiledWindow = nullptr,
                             bool mayRebuildBspTree = false);
static bool RefreshWorkspaceNativeConstraints(Workspace& workspace, bool forceAll, const wchar_t* reason);
static std::wstring ProcessDisplayName(HWND hwnd);
static void ShowWindowConstraintConflict(
    const Workspace& workspace, const std::vector<RECT>& rects, HWND fallback, HMONITOR monitor);
// Defined in placement/conformance.h.
static void BeginConformanceLease(
    HWND hwnd, const RECT& expectedRect, bool scheduleRepair = false,
    HWND preferredTiledWindow = nullptr,
    ConformanceLeaseKind kind = ConformanceLeaseKind::Tiled);
static bool CancelConformanceLease(HWND hwnd, uint64_t generation = 0);
static void DiscardProofsOfDepartures(
    const Workspace& before, const Workspace& after, const WorkspaceRepository& repository);
static void ScheduleFloatingPlacementRetry(HWND hwnd, const RECT& target, PlacementResult result);
static bool MarkSettledWindows(const DesktopMonitorKey& key, Workspace& workspace);
static bool HasOutstandingConformanceLease(const Workspace& workspace);
}  // namespace Placement

namespace Platform::Windows {
// Defined in platform/native_windows.h.
static HMONITOR GetCurrentManagedWindowMonitor(HWND hwnd, const GUID* expectedDesktop = nullptr);
static HMONITOR GetWindowPhysicalMonitor(HWND hwnd);
static bool IsWindowTrackedInAnyState(HWND hwnd);
static bool WindowCanBeManaged(HWND hwnd, bool allowFixedSize = false);
}  // namespace Platform::Windows

namespace Platform::WindowEvents {
// Defined in platform/window_events.h.
static bool HasTrackedMonitorOwnershipMismatch(HWND hwnd);
}  // namespace Platform::WindowEvents

namespace Reconcile {
// Defined in reconcile/reconcile.h.
static void ScheduleLifecycleReconcile(HWND hwnd);
// Defined in reconcile/window_routing.h.
static void RouteNewWindows(std::vector<HMONITOR>& monitors);
static void FollowInitiallyPlacedWindow();
static void ProcessWindowOverflow();
// Defined in reconcile/reconcile.h.
static void EnumerateCurrentMonitors(std::vector<HMONITOR>& monitors);
}  // namespace Reconcile

namespace Commands {
// Defined in commands/commands.h.
static HWND SetMasterPartner(const Workspace& workspace, HWND focused, HMONITOR monitor);
}  // namespace Commands

namespace RuntimeLifecycle {
// Defined in app/wm_thread.h.
static WmMessageDisposition HandleWmThreadMessage(const MSG& msg);
}  // namespace RuntimeLifecycle

// Defined in app/companion_snapshot.h.
namespace CompanionSnapshot {
static void NotifyDisplayChanged();
}  // namespace CompanionSnapshot

// Defined in app/overlay.h.
namespace Overlay {
static bool IsOverlayThread(DWORD threadId);
}  // namespace Overlay

namespace DragPreview {
// Defined in app/drag_preview.h.
static void End(HWND source);
}  // namespace DragPreview

// Defined in app/tray_ui.h.
namespace TrayUi {
static void LoadSettings();
static bool Initialize();
static void Shutdown();
// Shows `text` on `monitor` (else the command monitor), after the icons of `apps`.
static void ShowStatusToast(const wchar_t* text, HMONITOR monitor = nullptr, const std::vector<HWND>& apps = {});
static void ShowLayoutToast(TileLayout layout, HMONITOR monitor = nullptr);
static void ShowCommandFailureToast(const wchar_t* text, HMONITOR monitor = nullptr);
static void ShowAppToast(const std::wstring& text, const std::vector<HWND>& apps, HMONITOR monitor = nullptr);
static void ShowManagementModeToast(bool automatic);
static void ShowDesktopSwitchToasts(const GUID& desktopId);
static void RefreshForMonitor(HMONITOR monitor);
static void RefreshDisplayedMonitor();
static void RefreshForCurrentWorkspace();
}  // namespace TrayUi
