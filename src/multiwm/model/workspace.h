// Workspace model interface and invariants.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

// Defined in layout/algorithms.h; named here by the window-size step helpers.
namespace Layout {
struct DwindleSplit;
}  // namespace Layout

namespace Model {

// Canonicalizes stored identity text without querying native displays.
static void NormalizeMonitorIdentityToken(std::wstring* value);

// Per-desktop + monitor state
struct GuidHash {
  size_t operator()(const GUID& guid) const {
    const uint32_t* data = reinterpret_cast<const uint32_t*>(&guid);
    size_t hash = 0;
    for (int i = 0; i < 4; ++i) {
      hash ^= std::hash<uint32_t>{}(data[i]) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    }
    return hash;
  }
};

struct GuidEqual {
  bool operator()(const GUID& a, const GUID& b) const { return IsEqualGUID(a, b); }
};

// Stable monitor identity used by workspace keys. HMONITOR remains a live
// routing token only and is resolved on demand at Win32 boundaries. Physical
// monitor device-interface IDs are preferred; the GDI device name is retained
// only as a compatibility fallback on systems where the interface ID query fails.
struct MonitorId {
  std::wstring deviceId;

  bool Empty() const { return deviceId.empty(); }
  explicit operator bool() const { return !Empty(); }

  bool operator==(const MonitorId& other) const {
    return deviceId == other.deviceId;
  }
  bool operator!=(const MonitorId& other) const {
    return !(*this == other);
  }

  static bool FromHMonitor(HMONITOR monitor, MonitorId* out);
  HMONITOR Resolve() const;
};

struct MonitorIdHash {
  size_t operator()(const MonitorId& monitor) const {
    return std::hash<std::wstring>{}(monitor.deviceId);
  }
};

struct DesktopMonitorKey {
  GUID desktopId{};
  MonitorId monitor;

  static bool FromHMonitor(
      const GUID& desktopId, HMONITOR hmonitor, DesktopMonitorKey* out) {
    if (!out || Platform::VirtualDesktop::IsPinnedDesktopId(desktopId)) return false;
    MonitorId monitorId;
    if (!MonitorId::FromHMonitor(hmonitor, &monitorId)) return false;
    out->desktopId = desktopId;
    out->monitor = std::move(monitorId);
    return true;
  }

  HMONITOR ResolveMonitor() const { return monitor.Resolve(); }

  bool operator==(const DesktopMonitorKey& other) const {
    return IsEqualGUID(desktopId, other.desktopId) && monitor == other.monitor;
  }
};

struct DesktopMonitorKeyHash {
  size_t operator()(const DesktopMonitorKey& key) const {
    size_t hash = GuidHash{}(key.desktopId);
    hash ^= MonitorIdHash{}(key.monitor) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
    return hash;
  }
};

struct DesktopMonitorKeyEqual {
  bool operator()(const DesktopMonitorKey& a, const DesktopMonitorKey& b) const { return a == b; }
};

// A place in a workspace's layout: a tiled window's, or the one a suspended
// window returns to.
struct LayoutSlot {
  HWND window = nullptr;
  // The saved preference that sizes it: its weight in a grid or stack, or its
  // Dwindle split's ratio (the last slot's is dormant until another follows).
  // The default in layouts without one, and for the first slot of Master +
  // Stack, which the master ratio sizes.
  double size = 1.0;
  bool operator==(const LayoutSlot&) const = default;
};

// How a known window participates in its workspace. See the glossary in CONTRIBUTING.md.
enum class ManageState {
  // A member of the layout (listed in TiledWindows()). It occupies a slot,
  // except in the Floating layout, whose members have none and float freely.
  Tiled,
  Floating,   // Known, but placed freely; never occupies a slot.
  Suspended,  // Tiled member temporarily out of the layout; keeps its slot.
};

// Why a logically managed tiled window is temporarily absent from the active
// layout. Hidden is retained for close-to-tray behavior; maximize and fullscreen
// share the same save-slot/restore semantics.
enum class SuspensionReason {
  None,
  Hidden,
  Minimized,
  Maximized,
  Pinned,
};

enum class PlacementResult {
  Success,
  SuppressedByPhysicalState,
  AdjustedByWindow,
  AccessDenied,
  Refused,
  Dead,
  Unresponsive,
};

// Native minimum tracking constraints converted to the DWM extended-frame
// geometry used by the layout engine. A successful WM_GETMINMAXINFO report is
// authoritative solver policy. If a later probe fails, callers retain the last
// valid report rather than inventing a weaker constraint.
// Width/height are physical frame pixels at the recorded DPI, not settings DIP.
struct WindowConstraints {
  LONG minWidth = 1;
  LONG minHeight = 1;
  UINT dpi = 96;
  bool valid = false;
  DWORD lastProbeError = ERROR_SUCCESS;
  // The app's maximum tracking size, in the same frame geometry as the
  // minimums. 0 means the app left the system default (no practical maximum).
  // A window can't grow past it, so the planner centres it inside a larger cell
  // instead of asking for a size Windows will refuse (see CenterWithinMaximumSizes).
  // Last, so positional initializers of the fields above keep their meaning.
  LONG maxWidth = 0;
  LONG maxHeight = 0;
};

static uint64_t NextTilingGeneration() {
  static uint64_t nextGeneration = 1;
  uint64_t generation = nextGeneration++;
  if (generation == 0) generation = nextGeneration++;
  return generation;
}

enum class SizeOrigin { Tile, App, Chosen };

struct WindowRecord {
  HWND hwnd = nullptr;
  DWORD pid = 0;
  ManageState state = ManageState::Tiled;
  bool pinned = false;

  // Capabilities are observations, not hard policy yet. They give later rule/
  // constraint work somewhere stable to live without re-querying every branch.
  bool canMove = true;
  bool canResize = true;
  bool topmost = false;

  // Order of focus observations in this workspace. Zero means never focused.
  uint64_t lastFocusSequence = 0;
  // Monotonic admission generation provides stable ordering for constraint
  // recovery candidates. Reordering never changes this value.
  uint64_t tilingGeneration = 0;
  // Generation (same counter as tilingGeneration) of the last time this window
  // raised its native minimum at the same DPI. Constraint recovery treats the
  // newest demand, admission or growth, as the likeliest cause of a conflict.
  uint64_t minimumGrowthGeneration = 0;
  // True for a settling window (see the Vocabulary in CONTRIBUTING.md): newly
  // admitted or restored, and not yet settled in its slot. While true,
  // arrangement may move it to a nearby slot that fits its minimum size instead
  // of floating it. Cleared once its placement holds.
  bool settling = false;
  // True when a rule's Move action chose this window's monitor, so overflow
  // must not move it to another monitor.
  bool automaticOverflowMonitorFixed = false;
  // A floating placement this window is waiting for: a floating rule admitted
  // it, or it became a member of the Floating layout (admitted, moved in from a
  // tiled layout, restored, or its workspace switched to Floating or paused
  // while it had a remembered frame: Placement::AwaitRememberedFloatingFrames),
  // and it still
  // holds a frame that isn't its own. Arrangement applies it once the window can
  // be placed, so a window still minimized, cloaked or on an inactive desktop
  // gets it later.
  std::optional<Placement::FloatingPlacementHint> pendingFloatingPlacement;
  // Set while an Always Float rule matches.
  bool alwaysFloating = false;
  WindowConstraints constraints{};
  // The visible ghost's fixed frame size in physical pixels while it stands in
  // for this window. Zero when there is no restored ghost.
  SIZE ghostSize{};

  PlacementResult lastPlacementResult = PlacementResult::Success;
  RECT lastRequestedRect{};
  RECT lastObservedRect{};  // Last accepted frame, also used to detect an app resize.
  SizeOrigin sizeOrigin = SizeOrigin::App;
  std::optional<AppFrame::Sample> appFrame;
  DWORD companionAppFrameRevision = 0;

  // Last meaningful floating frame in physical screen pixels. Its monitor is
  // the one holding the rectangle; the capture DPI lets migration restore its
  // size sensibly across per-monitor scaling.
  RECT floatingRect{};
  UINT floatingDpi = 96;
  bool hasFloatingRect = false;

  // Only meaningful while state == Suspended.
  SuspensionReason suspensionReason = SuspensionReason::None;
};

// Most recent event that added this window's demands to the layout: admission
// or a raised minimum. Larger is newer.
static uint64_t LayoutDemandRecency(const WindowRecord& record) {
  return std::max(record.tilingGeneration, record.minimumGrowthGeneration);
}

// True when the window's newest demand is a raised minimum, not its admission.
static bool MinimumGrewSinceAdmission(const WindowRecord& record) {
  return record.minimumGrowthGeneration > record.tilingGeneration;
}

// A valid same-DPI report that raises either minimum. DPI rescaling and a first
// valid report are not growth: they describe the same application contract.
static bool IsSameDpiMinimumGrowth(
    const WindowConstraints& before, const WindowConstraints& after) {
  return before.valid && after.valid && before.dpi == after.dpi &&
         (after.minWidth > before.minWidth || after.minHeight > before.minHeight);
}

struct PlacementObservation {
  PlacementResult result = PlacementResult::Success;
  RECT requested{}; // Both frames use physical screen pixels.
  RECT observed{};
  // True only when PlaceWindowChecked actually issued SetWindowPos. A successful
  // no-op does not create/extend a conformance lease.
  bool placementIssued = false;
  RECT before{};  // The frame immediately before placement, when known.
};

// The logical state of one workspace: one virtual desktop on one monitor.
//
// A Workspace is a plain value. Copying it is cheap enough, and it never talks
// to Windows. Typical use:
//
//   Workspace ws;
//   if (!g_workspaces.Load(key, &ws)) return;   // a copy
//   if (ws.Float(hwnd)) {                       // change the copy
//     g_workspaces.Save(key, ws);               // commit
//     Placement::ArrangeWorkspace(key);         // move real windows
//   }
//
// Conventions for every mutating method below, unless its comment says otherwise:
//  - Returns true when this workspace changed, false for a no-op (unknown HWND,
//    already in the requested state, request not applicable).
//  - Returns false without changing anything.
//  - WM thread only (asserted in debug builds).
//  - Changes only this object; callers must Save() it to the repository.
// Pointers from Find() point into this object. Do not keep them across another
// mutating call.
class Workspace {
 public:
  // What the caller should do after a placement attempt (ApplyPlacementObservation).
  enum class PlacementAction { None, Float, Forget };

  // Returned by TiledIndex() and LogicalIndex() when the window has no position.
  static constexpr size_t kNotFound = static_cast<size_t>(-1);

  Workspace() = default;

  // --- Reading state ---------------------------------------------------------

  TileLayout Layout() const { return state_.layout; }
  double MasterRatio() const { return state_.masterRatio; }
  // Tiled windows in layout order; index 0 is the master in Master + Stack.
  std::vector<HWND> TiledWindows() const;
  // Every slot in order: the tiled windows', with the suspended windows' among them.
  const std::vector<LayoutSlot>& Slots() const { return state_.slots; }
  // Every known window (tiled, floating and suspended), keyed by HWND.
  const std::unordered_map<HWND, WindowRecord>& Records() const { return records_; }
  // The tiled windows' saved sizes, by the layout that keeps them; empty in others.
  std::vector<double> StackWeights() const;
  std::vector<double> GridWeights() const;
  std::vector<double> DwindleRatios() const;  // One per split: none for the last window.
  // The BSP layout's split tree: one leaf per tiled or maximized window. Empty
  // in other layouts.
  const BspTree& Bsp() const { return state_.bsp; }
  void SetBspSplitDirection(size_t node, std::optional<Layout::Axis> direction);
  size_t ActiveCount() const;
  // Unpinned windows counted against the auto-tiling limit: tiled plus maximized-suspended.
  // Always 0 in the Floating layout.
  size_t VisibleWindowCount() const;
  // A workspace with no windows that keeps this one's layout, master ratio and
  // per-slot weights. Used for a desktop created by overflow.
  Workspace EmptyWithInheritedLayoutSettings() const;
  size_t RecordCount() const { return records_.size(); }
  // True when no window is tiled (floating/suspended records may still exist).
  bool NoTiledWindows() const { return ActiveCount() == 0; }

  bool HasRecord(HWND hwnd) const;
  // The record for `hwnd`, or nullptr. See the pointer-lifetime note above.
  const WindowRecord* Find(HWND hwnd) const;
  bool IsTiled(HWND hwnd) const;
  // Position in TiledWindows(), or kNotFound.
  size_t TiledIndex(HWND hwnd) const;
  // Position in Slots(), or kNotFound (floating windows have no slot).
  size_t LogicalIndex(HWND hwnd) const;
  HWND LastFocusedWindow() const { return lastFocusedWindow_; }
  // Most recently focused window still tiled. An arriving BSP window is
  // excluded when choosing the leaf it will split.
  HWND LastFocusedTiledWindow(HWND excluded = nullptr) const;
  bool HasSuspended() const;
  // True when a window is tiled, or suspended (maximized, say) and keeping its
  // tile: the workspace is tiling.
  bool HasLayoutMembers() const { return !state_.slots.empty(); }
  // True when every tiled window appears in `snapshot`.
  bool AllTiledVisible(const std::vector<HWND>& snapshot) const;

  // --- Recording observations (never change membership or order) -------------

  // Remembers `hwnd` as the focused window. Requires a record for it.
  bool RememberFocusedWindow(HWND hwnd);
  bool SetPinned(HWND hwnd, bool pinned);
  // Stores a fresh minimum-size report. Returns true when it differs from the
  // previous one. Also assigns a tiling generation to a non-floating record that
  // had none, even when it returns false.
  bool UpdateConstraints(HWND hwnd, const WindowConstraints& constraints);
  bool UpdateGhostSize(HWND hwnd, SIZE size);
  // Stores the floating frame (physical pixels, captured at `dpi`) to restore
  // when floated again. Returns false for an empty frame or an unchanged value.
  bool RememberFloatingGeometry(HWND hwnd, const RECT& frame, UINT dpi);
  // Records an accepted resize and its observed frame. A move leaves the origin alone.
  bool AcceptSizeChange(HWND hwnd, const RECT& before, const RECT& after, SizeOrigin origin);
  void ObserveAppFrame(HWND hwnd, const AppFrame::Sample& sample);
  void ImportAppFrame(HWND hwnd);
  // The size `hwnd` has is its floating size from now on, also if it was a tile's.
  void KeepSizeWhenFloating(HWND hwnd);
  // Records the outcome of a placement attempt and says what to do next:
  // Float on access denied, Forget for a dead or unknown window, else None.
  PlacementAction ApplyPlacementObservation(HWND hwnd, const PlacementObservation& observation,
                                            std::optional<SizeOrigin> origin = std::nullopt);

  // --- Layout and order ------------------------------------------------------

  // Switches layout. Remembered geometry for the new layout family is reused,
  // fitted to windows that left or arrived since (RestoreRememberedSizes). No-op
  // if already active, except that it always ends PausedLayout: choosing the
  // Floating layout for a paused workspace makes it plain Floating. Leaving the
  // Floating layout drops the floating placements its members wait for.
  void SetLayout(TileLayout layout);
  // Pauses the workspace: switches to the Floating layout and keeps the current
  // layout as PausedLayout. Moves no window; the caller decides where they go.
  // False in the Floating layout.
  bool Pause();
  // The layout a paused workspace (see the Vocabulary in CONTRIBUTING.md) tiles
  // in again. Only ever set in the Floating layout.
  std::optional<TileLayout> PausedLayout() const { return state_.pausedLayout; }
  // Moves to the layout after the current one in `cycle` (wrapping; the first
  // entry if the current layout is not listed). False if `cycle` is empty or
  // would not change the layout.
  bool CycleLayout(const std::vector<TileLayout>& cycle);
  // Clamped to 10%..90%.
  void SetMasterRatio(double ratio);
  // Swaps `hwnd` with the current master. False if it is already master, not
  // tiled, the layout is Floating, or fewer than two windows are tiled.
  // `oldMaster` (optional) receives the previous master on success.
  bool MakeMaster(HWND hwnd, HWND* oldMaster = nullptr);
  // Swaps two tiled windows' positions. False unless both are tiled and distinct.
  bool SwapTiled(HWND first, HWND second);
  // Exchanges two BSP sibling tiles, including their saved shares of the split.
  size_t BspSiblingDivider(HWND first, HWND second) const;
  bool SwapBspSiblingTiles(HWND first, HWND second);
  // Swaps the two sides of BSP split `split`, so each keeps its share.
  bool SwapBspSplitSides(size_t split);
  // Gives the source's space to its sibling and splits another BSP tile with it.
  bool MoveBspLeaf(HWND source, HWND target, bool allowAlternateDirection = false);
  // Lays the BSP tree out afresh: every saved split is gone and the windows fill
  // the largest leaves in turn, each taking the second half of the one it
  // splits, so the order can change. False in other layouts.
  bool RebuildBspTree();
  // Moves a settling window's slot to another tiled index. Dwindle's ratios stay
  // with their positions.
  bool MoveSettlingWindowToIndex(HWND hwnd, size_t targetIndex);
  // Marks a settling window as settled in its slot.
  bool MarkSettled(HWND hwnd);
  // Records that `hwnd` waits for `hint` (see WindowRecord::pendingFloatingPlacement):
  // a per-window float in any layout, a tiled or suspended member of the
  // Floating layout, or a pin suspended out of its tile. False for any other
  // tiled or suspended window.
  bool AwaitFloatingPlacement(HWND hwnd, const Placement::FloatingPlacementHint& hint);
  // Drops the floating placement `hwnd` waits for: it was placed, or the user
  // put the window somewhere. False when there was none.
  bool ClearPendingFloatingPlacement(HWND hwnd);
  // Per-window floats, tiled members of the Floating layout and suspended pins
  // that wait for a floating placement.
  std::vector<HWND> WindowsAwaitingFloatingPlacement() const;
  // Applies Always Float: marks the record and floats it if needed. A pin keeps
  // its rule until it is unpinned: false, changing nothing.
  bool EnforceAlwaysFloating(HWND hwnd);
  // Allows tiling later while leaving the window floating where it is.
  bool ClearAlwaysFloating(HWND hwnd);

  // --- Comparing and rolling back --------------------------------------------

  // Same windows in the same participation states. Compares identity (PID and
  // tiling generation), not just the HWND values, which Windows can reuse.
  bool HasSameWindowMembershipAs(const Workspace& other) const;
  // Same membership and the same layout state.
  bool HasSameLayoutStateAs(const Workspace& other) const;
  // Copies the layout state back from `source`, keeping this object's
  // live observations (constraints, floating frames, placement results).
  // Returns false, changing nothing, unless membership matches exactly.
  // True means "restored", not necessarily "something changed".
  bool RestoreLayoutStateFrom(const Workspace& source);
  // Like RestoreLayoutStateFrom, but only the tiled windows must match; extra or
  // missing floating/suspended records are allowed. Used to undo a pending
  // admission after that window has already left the layout.
  bool RestoreCompatibleActiveLayoutStateFrom(const Workspace& source);

  // --- Membership ------------------------------------------------------------
  //
  // Admit*  add a window that this workspace does not know yet.
  // Suspend / Restore  take a tiled window out of the layout and back, keeping
  //         its slot. Float  leaves the layout but keeps the record.
  // Forget  removes the record completely.

  // Puts a known window (floating or suspended) back into the layout, at the end.
  // False for unknown or Always Float windows.
  bool ActivateTiled(HWND hwnd);
  // Adds an unknown window as Floating. False if `record.hwnd` is null or known.
  bool AdmitFloating(WindowRecord record);
  // Adds `record` as Tiled at the end; in BSP, by splitting the shallowest
  // tiled leaf. If the window is already known, refreshes its observations and
  // re-tiles it (a suspended one returns to its BSP leaf). True when added or re-tiled.
  // Exception to the convention: for a known window that is already tiled this
  // returns false but still refreshes its observed fields from `record`.
  bool AdmitTiled(WindowRecord record);
  // Like AdmitTiled, but inserts right after `anchor` when `anchor` is tiled and
  // the window is new (in BSP, by splitting `anchor`'s leaf). Otherwise behaves
  // exactly like AdmitTiled.
  bool AdmitTiledAfter(WindowRecord record, HWND anchor);
  // Adds a window found while the workspace is first created. With
  // reason == None it is tiled at the end; Minimized/Maximized admits it as
  // Suspended with a slot at the end. False for Hidden or a known window.
  bool AdmitInitial(WindowRecord record, SuspensionReason reason);
  // AdmitInitial that puts the window's slot right after `anchor`
  // when `anchor` is tiled; otherwise identical to AdmitInitial.
  bool AdmitInitialAfter(
      WindowRecord record, SuspensionReason reason, HWND anchor);
  // Takes a tiled window out of the layout; it keeps its slot. On an already
  // suspended window, updates the reason (true if it differed).
  bool Suspend(HWND hwnd, SuspensionReason reason);
  // Returns a suspended window to its slot, and marks
  // it as settling again (except in the Floating layout) so arrangement may move
  // it if that slot no longer fits. In the Floating layout it waits for its
  // remembered floating frame instead (AwaitFloatingPlacement).
  bool Restore(HWND hwnd);
  // Makes a window Floating and closes the gap it leaves. False if already
  // floating or unknown.
  bool Float(HWND hwnd);
  // Removes every trace of `hwnd`. False if it was unknown.
  bool Forget(HWND hwnd);

  // --- Moving windows between workspaces -------------------------------------
  //
  // Migration carries the record, not its old weights: the destination decides
  // order and weights according to its own layout.

  // Copies the record into `outRecord` (optional), then Forget()s it here.
  bool ExtractForMigration(HWND hwnd, WindowRecord* outRecord);
  // Tiled arrivals use the same insertion as admission: after a tiled `anchor`
  // or at the end. Suspended arrivals reserve that slot; floating stays floating.
  // A tiled or suspended arrival drops any floating placement it was waiting for.
  // Never a pin: pins stay with their workspace (Reconcile::MigrateManagedWindow
  // refuses them), and one would arrive tiled, breaking the invariants.
  void AdmitMigrated(WindowRecord record, HWND anchor = nullptr);

  // --- Learning from user resizes (defined in layout/resize_learning.h) ------
  //
  // Each compares the gesture's before/after frame of the window at
  // `resizedIndex` with the planned layout and updates the matching weights or
  // ratios. Returns true when a preference changed. `workArea` and `gap` are
  // physical pixels. Call the variant that matches Layout(). A Dwindle drag
  // that changes a divider also accepts the shown layout, as the size commands
  // below do: every other divider is saved where adaptive fitting shows it,
  // and the dragged one stops where that layout runs out of room.

  bool LearnMasterStackResize(
      const RECT& workArea, LONG gap, size_t resizedIndex,
      const ::MoveSizeGesture& gesture);
  bool LearnGridResize(
      const RECT& workArea, LONG gap, size_t resizedIndex,
      const ::MoveSizeGesture& gesture);
  bool LearnDwindleResize(
      const RECT& workArea, LONG gap, size_t resizedIndex,
      const ::MoveSizeGesture& gesture);
  // Each dragged edge moves the nearest split whose divider it is.
  bool LearnBspResize(
      const RECT& workArea, LONG gap, size_t resizedIndex,
      const ::MoveSizeGesture& gesture);

  // Learns the order, weights and master ratio of Master + Stack or a grid
  // layout from `frames`, one per tiled window in the current order (Tile
  // Workspace, to keep a layout the user arranged by hand). The master stays
  // master; everything else known about the windows stays as it is. Does
  // nothing in other layouts.
  void LearnTiledFrames(const RECT& workArea, LONG gap, const std::vector<RECT>& frames);

  // --- Window-size commands (defined in layout/resize_steps.h) ---------------
  //
  // Both change only the preference that sizes the window at `index`: its grid
  // or stack weight, the master ratio, its own Dwindle split, or in BSP the
  // nearest split that divides it from a neighbour. Other windows'
  // preferences stay as they are, so their temporary minimum-size fitting never
  // becomes a preference. Monocle and Floating have none; both return false.

  // Grows (`grow`) or shrinks the window by `stepPercent` of the work area's span
  // along the axis it shares with its neighbours, starting from its visible
  // size and stopping at cached native minimums. False when nothing changes.
  //
  // Dwindle: acting on the layout accepts it as shown. Every divider is saved
  // where adaptive fitting currently shows it, and the step is checked against
  // that layout, so no other divider moves, except that a growing window may
  // push later dividers on its axis as far as their windows' minimums require.
  // Each pushed divider remembers its earlier ratio and springs back toward it
  // when a shrink or reset frees room before it. Dragging or stepping that
  // divider itself keeps its current position instead.
  bool StepTiledSize(
      const RECT& workArea, LONG gap, size_t index, bool grow, LONG stepPercent);
  // Returns the window's preference to the layout default: the mean of its
  // peers' weights, `defaultMasterRatio`, or an even Dwindle split (which also
  // lets dividers it pushed spring back). A Dwindle reset accepts the shown
  // layout first and stops short of even where that layout has no room.
  // `workArea` and `gap` are physical.
  bool ResetTiledSize(const RECT& workArea, LONG gap, size_t index, double defaultMasterRatio);

  // --- Construction and checks -----------------------------------------------

  // Checks the model invariants (core/shared_types.h). Returns true when all
  // hold. Appends messages to `errors` and logs them when requested. Read-only.
  bool Validate(
      const DesktopMonitorKey& key, const wchar_t* context = L"workspace",
      std::vector<std::wstring>* errors = nullptr, bool logFailures = true) const;
 private:
  // tests/model_tests.cpp reads the whole state, to tell visited states apart.
  friend struct WorkspaceInspector;
  // Merge observations without replacing participation/admission bookkeeping.
  WindowRecord& UpsertRecord(WindowRecord record);
  WindowRecord* FindMutable(HWND hwnd);
  // Adds a slot for `hwnd` at `index`, with a new slot's size.
  void InsertSlot(size_t index, HWND hwnd);
  // Removes `hwnd`'s slot, if it has one.
  void EraseSlot(HWND hwnd);
  // Adds a tiled window's slot at the end. `followFocus`: BSP only, see
  // InsertBspLeaf. Windows found while a workspace is first created don't
  // follow focus, so they lay out evenly.
  void AppendTiledSlot(HWND hwnd, bool followFocus = true);
  // Puts `windows`, the tiled windows in another order, in the tiled slots. The
  // slots keep their sizes and suspended windows theirs.
  void SetTiledOrder(const std::vector<HWND>& windows);
  // The size a new slot at `index` starts with: the one an overflow-created
  // workspace inherited for that position, else the layout's default.
  double NewSlotSize(size_t index) const;
  double DefaultSlotSize() const { return state_.layout == TileLayout::Dwindle ? 0.5 : 1.0; }
  // The first slot of Master + Stack has no size of its own (LayoutSlot::size):
  // a window that becomes it gives up its share of the stack.
  void ClearMasterSlotSize();
  // The sizes the current layout uses, in tiled order: none for the window in
  // the master area, and none at all in layouts without sizes. Dwindle's
  // include the last window's dormant ratio.
  std::vector<double> TiledSizes() const;
  void SetTiledSizes(const std::vector<double>& sizes);
  // The size of the slot of the tiled window at `tiledIndex`.
  double& TiledSize(size_t tiledIndex);
  void RememberLayoutSizes();
  // Gives every slot the size its window had when the current layout family was
  // last left, or a new slot's if it wasn't tiled then. New slots' sizes for all
  // when the windows tiled then and now have none in common, or were reordered.
  void RestoreRememberedSizes();
  void DebugValidateMutation(const wchar_t* operation) const;
  bool AcceptShownDwindleLayout(const RECT& workArea, LONG gap);
  bool AcceptShownBspLayout(const RECT& workArea, LONG gap);
  bool ApplyTiledStep(const RECT& workArea, LONG gap, size_t index, bool grow, LONG stepPercent);
  // What a size step moves for the window at `index` (layout/resize_steps.h).
  struct TiledStepTarget;
  std::optional<TiledStepTarget> ChooseTiledStepTarget(
      const RECT& workArea, LONG gap, size_t index, bool grow, const std::vector<RECT>& rects,
      const std::vector<Layout::DwindleSplit>& splits, const std::vector<WindowConstraints>& constraints) const;
  bool ResetDwindleSplit(const RECT& workArea, LONG gap, size_t index);
  std::optional<TiledStepTarget> ChooseBspStepTarget(
      const RECT& workArea, LONG gap, size_t index, const std::vector<WindowConstraints>& constraints) const;
  bool ResetBspSplit(const RECT& workArea, LONG gap, size_t index);
  // Keeps BSP's tree in step with the records, then orders the tiled windows as
  // their leaves are: the tree owns their order. Tiled and maximized windows
  // have leaves; any other window loses its own. One without a leaf gets one
  // by InsertBspLeaf. Nothing in other layouts, or when nothing is out of step.
  void SyncBspTree();
  // BSP: puts the tiled windows in their leaves' order, changing nothing else.
  void OrderTiledByBspLeaves();
  // A switch to BSP with no tree to return to: lays one out as arrivals would
  // fill it, evenly, then gives the leaves to the tiled windows in their order,
  // so switching back keeps the other layout's remembered sizes. Nothing when
  // BSP's remembered tree came back: that keeps each window's own leaf.
  void LayOutFreshBspTreeInOrder();
  // BSP's arrival rule: when following focus, splits the most recently focused
  // tiled leaf. Otherwise splits the largest tiled leaf or becomes the root.
  // Nothing when the window already has a leaf.
  void InsertBspLeaf(HWND hwnd, bool followFocus, bool allowAlternateDirection = false);
  // BSP: true when `record` keeps a leaf: tiled or maximized.
  static bool KeepsBspLeaf(const WindowRecord& record);
  // BSP tree invariant violations, for Validate: in other layouts, a tree that
  // should be empty.
  std::vector<const wchar_t*> BspTreeProblems() const;
  void RecordDwindlePushes(const std::vector<double>& before, size_t ownSplit);
  void KeepDwindleDivider(size_t split);
  void RelaxDwindlePushes(const RECT& workArea, LONG gap, size_t afterSplit, size_t keepIndex);

  // Dwindle dividers a window-size step pushed, with the ratio each had before
  // (layout/resize_steps.h). Ratios belong to slots, so a push is identified by
  // its split index and the window that was the split's first side; it lapses
  // (the push is kept) once that window leaves the slot.
  struct DwindlePush {
    size_t split = 0;
    HWND owner = nullptr;
    uint64_t ownerGeneration = 0;
    double ratio = 0.5;
    bool operator==(const DwindlePush&) const = default;
  };
  bool IsDwindlePushCurrent(const DwindlePush& push) const;

  // How the workspace lays its windows out: everything a user's layout change
  // can alter, and so what rolling one back restores. Which windows are tiled
  // or suspended is the records' (WindowRecord::state); each has one slot.
  struct LayoutState {
    TileLayout layout = TileLayout::MasterStack;
    std::optional<TileLayout> pausedLayout;
    double masterRatio = 0.5;
    std::vector<LayoutSlot> slots;
    std::vector<DwindlePush> dwindlePushes;
    BspTree bsp;  // Empty in other layouts.
    // Sizes by position that an overflow-created workspace inherited.
    std::vector<double> inheritedSizes;

    // The tiled slots of each layout family when it was last left. This makes
    // Monocle, the Floating layout and ordinary layout cycling presentation-like:
    // switching away and back restores the sizes (RestoreRememberedSizes).
    std::vector<LayoutSlot> rememberedMasterStack;
    std::vector<LayoutSlot> rememberedGrid;
    std::vector<LayoutSlot> rememberedDwindle;
    // BSP's tree and the tiled order it had, kept on the same terms: SyncBspTree
    // removes the leaves of windows that left and splits the largest leaf for
    // each that arrived.
    std::vector<HWND> rememberedBspOrder;
    BspTree rememberedBsp;

    bool operator==(const LayoutState&) const = default;
  };
  // Where the current layout family's sizes are remembered, or nullptr for the
  // layouts without sizes.
  std::vector<LayoutSlot>* RememberedSizesForCurrentLayout();

  LayoutState state_;
  std::unordered_map<HWND, WindowRecord> records_;
  HWND lastFocusedWindow_ = nullptr;
};

constexpr LONG kPlacementTolerancePx = 4;

using WorkspaceMap = std::unordered_map<
    DesktopMonitorKey, Workspace, DesktopMonitorKeyHash, DesktopMonitorKeyEqual>;

// Access boundary for the workspace graph. WM thread only: every caller,
// including the out-of-context WinEvent callbacks, the tray windows and the
// companion publisher, runs there, so the repository needs no lock. It keeps its
// workspace snapshots and window-to-owner index consistent.
//
// The repository hands out copies. Nothing you do to a loaded Workspace is
// visible to anyone else until you Save() it.
class WorkspaceRepository {
 public:
  // Copies the workspace for `key` into `*workspace`. Returns false, leaving
  // `*workspace` unchanged, when no workspace has been saved for `key` yet.
  bool Load(const DesktopMonitorKey& key, Workspace* workspace) const;
  // True when a workspace has been saved for `key`.
  bool Contains(const DesktopMonitorKey& key) const;
  // The layout of `key`'s saved workspace, without copying it.
  std::optional<TileLayout> LayoutOf(const DesktopMonitorKey& key) const;
  // Workspace::HasLayoutMembers of `key`'s saved workspace, without copying it.
  bool HasLayoutMembers(const DesktopMonitorKey& key) const;
  // The PausedLayout of `key`'s saved workspace, without copying it.
  std::optional<TileLayout> PausedLayoutOf(const DesktopMonitorKey& key) const;
  // Stores a copy of `workspace` under `key`, replacing any previous one, and
  // updates the HWND -> owner index. Logs (but still saves) invariant violations.
  // A window another workspace owns is left out: `workspace` is then a copy
  // loaded before the window moved there. So a window has one owner at most, and
  // moving one saves the workspace it leaves first.
  // A window that left its tile or floating place here loses the lease and
  // settling recovery tied to it (Placement::DiscardProofsOfDepartures), so
  // the code that moves it needn't end them.
  void Save(const DesktopMonitorKey& key, const Workspace& workspace);
  // The workspace that owns `hwnd`, if any does.
  std::optional<DesktopMonitorKey> OwnerOf(HWND hwnd) const;
  // `hwnd`'s record, read in place without copying its workspace; nullptr when
  // no workspace has one. Don't keep it across a Save.
  const WindowRecord* RecordOf(HWND hwnd) const;
  // Passes a copy of the workspace that owns `hwnd` to `change(workspace)` and
  // saves it when that returns true. The owner's key when it was saved.
  template <typename Change>
  std::optional<DesktopMonitorKey> UpdateOwner(HWND hwnd, Change&& change) {
    std::optional<DesktopMonitorKey> owner = OwnerOf(hwnd);
    Workspace workspace;
    if (!owner || !Load(*owner, &workspace) || !change(workspace)) return std::nullopt;
    Save(*owner, workspace);
    return owner;
  }
  // True when any workspace has a record for `hwnd`, in any state.
  bool IsTracked(HWND hwnd) const;
  // True when `hwnd` is in its workspace's tiled layout.
  bool IsTiled(HWND hwnd) const;
  // True when `hwnd` is suspended because it is maximized.
  bool IsSuspendedMaximized(HWND hwnd) const;
  // Every HWND known to any workspace.
  std::vector<HWND> KnownWindows() const;
  // Connected monitors that have a saved workspace on `desktopId`.
  std::vector<HMONITOR> MonitorsOnDesktop(const GUID& desktopId) const;
  // Copies of every saved workspace, for diagnostics and global passes.
  std::vector<std::pair<DesktopMonitorKey, Workspace>> Snapshot() const;
  // Increases with every Save(), whether or not the workspace changed. Lets
  // observers such as the companion snapshot skip work when nothing was saved.
  uint64_t Revision() const;

 private:
  WorkspaceMap states_;
  uint64_t revision_ = 0;

  // Which workspace has each window's record, for WinEvent and reconciliation
  // hot paths. Only Save writes it, from the records it stores.
  std::unordered_map<HWND, DesktopMonitorKey> ownerByWindow_;
};

}  // namespace Model

// These model types are the vocabulary of the whole window manager, used in
// nearly every file. Writing Model::Workspace at ~1,500 call sites would add
// noise, not clarity, so they are deliberately available unqualified. Model
// *functions* are not aliased; call them through the type or namespace.
using Model::DesktopMonitorKey;
using Model::ManageState;
using Model::PlacementObservation;
using Model::PlacementResult;
using Model::LayoutSlot;
using Model::SuspensionReason;
using Model::WindowConstraints;
using Model::WindowRecord;
using Model::Workspace;
using Model::WorkspaceRepository;

