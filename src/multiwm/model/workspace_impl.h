// Workspace value-model operations and validation.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Model {

static void NormalizeMonitorIdentityToken(std::wstring* value) {
  if (!value) return;
  std::transform(
      value->begin(), value->end(), value->begin(),
      [](wchar_t ch) { return static_cast<wchar_t>(std::towupper(ch)); });
}

bool ContainsWindow(const std::vector<HWND>& windows, HWND hwnd) {
  for (HWND w : windows) {
    if (w == hwnd) return true;
  }
  return false;
}

bool Workspace::Validate(
    const DesktopMonitorKey& key, const wchar_t* context,
    std::vector<std::wstring>* errors, bool logFailures) const {
  bool valid = true;
  auto fail = [&](const wchar_t* message, HWND hwnd = nullptr) {
    if (errors) {
      if (hwnd) {
        wchar_t buffer[512]{};
        swprintf(
            buffer, ARRAYSIZE(buffer), L"%ls (hwnd=%p)", message,
            reinterpret_cast<void*>(hwnd));
        errors->push_back(buffer);
      } else {
        errors->push_back(message);
      }
    }
    if (logFailures) {
      Wh_Log(
          L"Workspace invariant violation (%s, desktop=%08X monitorId=%ls hwnd=%p): %s",
          context ? context : L"workspace", key.desktopId.Data1,
          key.monitor.deviceId.c_str(), hwnd, message);
    }
    valid = false;
  };

  std::unordered_set<HWND> slotWindows;
  for (const LayoutSlot& slot : state_.slots) {
    if (!slot.window) fail(L"null HWND in a layout slot");
    if (!slotWindows.insert(slot.window).second) fail(L"two layout slots for one HWND", slot.window);
    const WindowRecord* record = Find(slot.window);
    if (!record) fail(L"layout slot has no WindowRecord", slot.window);
    else if (record->state == ManageState::Floating) fail(L"Floating record has a layout slot", slot.window);
    if (!std::isfinite(slot.size)) fail(L"slot size is not finite", slot.window);
  }

  for (const auto& [hwnd, record] : records_) {
    if (record.hwnd && record.hwnd != hwnd) {
      fail(L"WindowRecord hwnd field disagrees with record-map key", hwnd);
    }
    if (record.hasFloatingRect &&
        (record.floatingRect.right <= record.floatingRect.left ||
         record.floatingRect.bottom <= record.floatingRect.top || !record.floatingDpi)) {
      fail(L"remembered floating geometry is invalid", hwnd);
    }
    if (record.alwaysFloating && record.state != ManageState::Floating) {
      fail(L"Always-floating record is not Floating", hwnd);
    }
    if (record.state != ManageState::Floating && !slotWindows.count(hwnd)) {
      fail(L"Tiled or Suspended record has no layout slot", hwnd);
    }
  }

  if (!std::isfinite(state_.masterRatio) || state_.masterRatio < 0.1 || state_.masterRatio > 0.9) {
    fail(L"master ratio is outside the supported range");
  }
  if (state_.pausedLayout &&
      (state_.layout != TileLayout::Floating || *state_.pausedLayout == TileLayout::Floating)) {
    fail(L"a paused layout outside the Floating layout");
  }

  const bool masterStack = IsMasterStackLayout(state_.layout);
  for (size_t i = 0; i < state_.slots.size(); ++i) {
    const double size = state_.slots[i].size;
    if (state_.layout == TileLayout::Dwindle) {
      if (size < 0.1 || size > 0.9) fail(L"Dwindle ratio is outside the supported range", state_.slots[i].window);
    } else if ((masterStack ? i == 0 : !IsGridLayout(state_.layout)) && size != DefaultSlotSize()) {
      fail(L"a slot the layout doesn't size keeps a size", state_.slots[i].window);
    }
  }
  for (const wchar_t* problem : BspTreeProblems()) fail(problem);

  return valid;
}

void Workspace::DebugValidateMutation(const wchar_t* operation) const {
#ifdef MULTIWM_DEBUG_VALIDATE
  DesktopMonitorKey unknownKey{};
  const bool valid = Validate(unknownKey, operation ? operation : L"mutation");
  assert(valid);
#else
  (void)operation;
#endif
}

static bool SameConstraintGeometry(
    const WindowConstraints& a, const WindowConstraints& b) {
  return a.minWidth == b.minWidth &&
         a.minHeight == b.minHeight &&
         a.maxWidth == b.maxWidth &&
         a.maxHeight == b.maxHeight &&
         a.dpi == b.dpi &&
         a.valid == b.valid;
}

static WindowConstraints MergeConstraintProbeWithCache(
    const WindowConstraints& cached, WindowConstraints observed) {
  if (!observed.valid && cached.valid) {
    const DWORD error = observed.lastProbeError;
    observed = cached;
    observed.lastProbeError = error;
  }
  return observed;
}

// `constraints` as reported at `dpi`: sizes scale with the DPI, minimums stay at
// least 1 and maximums at least the minimum. Unchanged when already at `dpi`.
static WindowConstraints RescaleConstraintsToDpi(WindowConstraints constraints, UINT dpi) {
  if (constraints.dpi == dpi) return constraints;
  const auto scale = [&](LONG value) { return MulDiv(value, dpi, constraints.dpi); };
  constraints.minWidth = std::max<LONG>(1, scale(constraints.minWidth));
  constraints.minHeight = std::max<LONG>(1, scale(constraints.minHeight));
  if (constraints.maxWidth) constraints.maxWidth = std::max<LONG>(constraints.minWidth, scale(constraints.maxWidth));
  if (constraints.maxHeight) constraints.maxHeight = std::max<LONG>(constraints.minHeight, scale(constraints.maxHeight));
  constraints.dpi = dpi;
  return constraints;
}

Workspace::PlacementAction Workspace::ApplyPlacementObservation(
    HWND hwnd, const PlacementObservation& observation, std::optional<SizeOrigin> origin) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::ApplyPlacementObservation");
  WindowRecord* record = FindMutable(hwnd);
  if (!record) return PlacementAction::Forget;

  record->lastRequestedRect = observation.requested;
  if ((observation.result == PlacementResult::Success || origin) && !IsRectEmpty(&observation.observed)) {
    record->lastObservedRect = observation.observed;
  }
  if (origin) record->sizeOrigin = *origin;
  record->lastPlacementResult = observation.result;
  DebugValidateMutation(L"Workspace::ApplyPlacementObservation");

  switch (observation.result) {
    case PlacementResult::Success:
    case PlacementResult::SuppressedByPhysicalState:
    case PlacementResult::AdjustedByWindow:
    case PlacementResult::Refused:
    case PlacementResult::Unresponsive:
      return PlacementAction::None;

    case PlacementResult::AccessDenied:
      return PlacementAction::Float;

    case PlacementResult::Dead:
      return PlacementAction::Forget;
  }
  return PlacementAction::None;
}

//
// Mutators run on the WM thread and update this value object only; callers save
// the resulting Workspace through the repository. Native window queries and
// placement policy live in observation, reconciliation and arrangement.

// Queries, observation refresh and admission.
bool Workspace::HasRecord(HWND hwnd) const {
  return hwnd && records_.find(hwnd) != records_.end();
}

const WindowRecord* Workspace::Find(HWND hwnd) const {
  auto it = records_.find(hwnd);
  return it == records_.end() ? nullptr : &it->second;
}

WindowRecord* Workspace::FindMutable(HWND hwnd) {
  auto it = records_.find(hwnd);
  return it == records_.end() ? nullptr : &it->second;
}

bool Workspace::SetPinned(HWND hwnd, bool pinned) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::SetPinned");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || record->pinned == pinned) return false;
  record->pinned = pinned;
  // Pinning drops placements meant for the tile; unpinning, the pin's own.
  record->pendingFloatingPlacement.reset();
  return true;
}

bool Workspace::IsTiled(HWND hwnd) const {
  const WindowRecord* record = Find(hwnd);
  return record && record->state == ManageState::Tiled;
}

std::vector<HWND> Workspace::TiledWindows() const {
  std::vector<HWND> tiled;
  tiled.reserve(state_.slots.size());
  for (const LayoutSlot& slot : state_.slots) {
    if (IsTiled(slot.window)) tiled.push_back(slot.window);
  }
  return tiled;
}

size_t Workspace::ActiveCount() const {
  return static_cast<size_t>(std::ranges::count_if(
      state_.slots, [this](const LayoutSlot& slot) { return IsTiled(slot.window); }));
}

size_t Workspace::TiledIndex(HWND hwnd) const {
  if (!IsTiled(hwnd)) return kNotFound;
  size_t index = 0;
  for (const LayoutSlot& slot : state_.slots) {
    if (slot.window == hwnd) return index;
    if (IsTiled(slot.window)) ++index;
  }
  return kNotFound;
}

size_t Workspace::LogicalIndex(HWND hwnd) const {
  for (size_t i = 0; i < state_.slots.size(); ++i) {
    if (state_.slots[i].window == hwnd) return i;
  }
  return kNotFound;
}

HWND Workspace::LastFocusedTiledWindow(HWND excluded) const {
  HWND focused = nullptr;
  uint64_t latestSequence = 0;
  for (HWND hwnd : TiledWindows()) {
    if (hwnd == excluded) continue;
    const WindowRecord* record = Find(hwnd);
    if (record && record->state == ManageState::Tiled && record->lastFocusSequence > latestSequence) {
      focused = hwnd;
      latestSequence = record->lastFocusSequence;
    }
  }
  return focused;
}

bool Workspace::RememberFocusedWindow(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::RememberFocusedWindow");
  if (!hwnd || lastFocusedWindow_ == hwnd) return false;
  WindowRecord* record = FindMutable(hwnd);
  if (!record) return false;

  // One sequence for every workspace and copy; only the order within a
  // workspace is compared, and migration resets it (AdmitMigrated), so its
  // absolute value never matters, in tests either.
  static uint64_t focusSequence = 0;
  record->lastFocusSequence = ++focusSequence;
  lastFocusedWindow_ = hwnd;
  return true;
}

bool Workspace::UpdateConstraints(
    HWND hwnd, const WindowConstraints& constraints) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::UpdateConstraints");
  WindowRecord* record = FindMutable(hwnd);
  if (!record) return false;

  if (!record->tilingGeneration && record->state != ManageState::Floating) {
    record->tilingGeneration = NextTilingGeneration();
  }
  const WindowConstraints& old = record->constraints;
  const bool changed =
      old.minWidth != constraints.minWidth ||
      old.minHeight != constraints.minHeight ||
      old.maxWidth != constraints.maxWidth ||
      old.maxHeight != constraints.maxHeight ||
      old.dpi != constraints.dpi ||
      old.valid != constraints.valid ||
      old.lastProbeError != constraints.lastProbeError;
  if (IsSameDpiMinimumGrowth(old, constraints)) {
    record->minimumGrowthGeneration = NextTilingGeneration();
  }
  record->constraints = constraints;
  return changed;
}

bool Workspace::UpdateGhostSize(HWND hwnd, SIZE size) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::UpdateGhostSize");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || (record->ghostSize.cx == size.cx && record->ghostSize.cy == size.cy)) return false;
  record->ghostSize = size;
  return true;
}

bool Workspace::HasSuspended() const {
  return std::any_of(
      records_.begin(), records_.end(), [](const auto& kv) {
        return kv.second.state == ManageState::Suspended;
      });
}

bool Workspace::AllTiledVisible(const std::vector<HWND>& snapshot) const {
  return std::ranges::all_of(TiledWindows(), [&](HWND hwnd) { return ContainsWindow(snapshot, hwnd); });
}

// Refresh observation-owned fields only. Participation, admission
// bookkeeping and previous placement outcomes belong to the model, not the probe.
// Keep a valid cached constraint report and remembered floating frame when an
// incoming observation cannot replace them.
WindowRecord& Workspace::UpsertRecord(WindowRecord record) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::UpsertRecord");
  auto [it, inserted] = records_.emplace(record.hwnd, record);
  if (inserted) return it->second;

  WindowRecord& existing = it->second;
  existing.hwnd = record.hwnd;
  if (record.pid) existing.pid = record.pid;
  existing.canMove = record.canMove;
  existing.canResize = record.canResize;
  existing.topmost = record.topmost;
  existing.automaticOverflowMonitorFixed = record.automaticOverflowMonitorFixed;
  if (record.constraints.valid || !existing.constraints.valid) {
    if (IsSameDpiMinimumGrowth(existing.constraints, record.constraints)) {
      existing.minimumGrowthGeneration = NextTilingGeneration();
    }
    existing.constraints = record.constraints;
  }
  if (!existing.hasFloatingRect) {
    existing.floatingRect = record.floatingRect;
    existing.floatingDpi = record.floatingDpi;
    existing.hasFloatingRect = record.hasFloatingRect;
  }
  return existing;
}

bool Workspace::ActivateTiled(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::ActivateTiled");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || record->pinned || record->alwaysFloating) return false;

  bool changed = false;
  if (record->pendingFloatingPlacement) {
    record->pendingFloatingPlacement.reset();
    changed = true;
  }
  if (record->state != ManageState::Tiled || LogicalIndex(hwnd) == kNotFound) {
    // Explicitly re-tiling a floating window is a new placement attempt, but
    // the app's last valid native minimum remains authoritative. If it changed
    // while floating, a corrected placement will trigger a bounded re-probe.
    if (record->state == ManageState::Floating || !record->tilingGeneration) {
      record->tilingGeneration = NextTilingGeneration();
    }
    record->state = ManageState::Tiled;
    record->suspensionReason = SuspensionReason::None;
    record->settling = true;
    EraseSlot(hwnd);  // A suspended window returns at the end, not to its slot.
    AppendTiledSlot(hwnd);
    changed = true;
  }
  if (changed) DebugValidateMutation(L"Workspace::ActivateTiled");
  return changed;
}

bool Workspace::AdmitFloating(WindowRecord record) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AdmitFloating");
  const HWND hwnd = record.hwnd;
  if (!hwnd || HasRecord(hwnd)) return false;

  record.state = ManageState::Floating;
  record.tilingGeneration = 0;
  record.settling = false;
  record.suspensionReason = SuspensionReason::None;
  records_.emplace(hwnd, std::move(record));
  DebugValidateMutation(L"Workspace::AdmitFloating");
  return true;
}

bool Workspace::AdmitTiled(WindowRecord record) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AdmitTiled");
  if (!record.hwnd) return false;
  const HWND hwnd = record.hwnd;
  const bool existed = HasRecord(hwnd);
  if (!existed && !record.tilingGeneration) {
    record.tilingGeneration = NextTilingGeneration();
  }
  UpsertRecord(std::move(record));
  const bool activated = ActivateTiled(hwnd);
  return !existed || activated;
}

// Fresh Automatic admission can insert relative to the retained managed focus.
bool Workspace::AdmitTiledAfter(WindowRecord record, HWND anchor) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AdmitTiledAfter");
  const HWND hwnd = record.hwnd;
  if (!hwnd || HasRecord(hwnd) || !IsTiled(anchor)) {
    return AdmitTiled(std::move(record));
  }

  record.state = ManageState::Tiled;
  record.settling = true;
  record.suspensionReason = SuspensionReason::None;
  if (!record.tilingGeneration) {
    record.tilingGeneration = NextTilingGeneration();
  }
  records_.emplace(hwnd, std::move(record));
  InsertSlot(LogicalIndex(anchor) + 1, hwnd);
  state_.bsp.SplitLeaf(anchor, hwnd, true);
  SyncBspTree();
  DebugValidateMutation(L"Workspace::AdmitTiledAfter");
  return true;
}

bool Workspace::AcceptSizeChange(HWND hwnd, const RECT& before, const RECT& after, SizeOrigin origin) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AcceptSizeChange");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || IsRectEmpty(&before) || IsRectEmpty(&after) || SharedGeometry::SameSize(before, after)) return false;
  record->sizeOrigin = origin;
  record->lastObservedRect = after;
  if (origin == SizeOrigin::App) ObserveAppFrame(hwnd, {after, GetDpiForWindow(hwnd)});
  return true;
}

void Workspace::ObserveAppFrame(HWND hwnd, const AppFrame::Sample& sample) {
  if (auto* record = FindMutable(hwnd); record && sample.dpi && !IsRectEmpty(&sample.frame)) {
    ImportAppFrame(hwnd);
    record->appFrame = sample;
  }
}

void Workspace::ImportAppFrame(HWND hwnd) {
  auto* record = FindMutable(hwnd);
  if (!record) return;
  const auto published = AppFrame::Read(hwnd);
  if (!published || published->revision == record->companionAppFrameRevision) return;
  record->appFrame = published->sample;
  record->companionAppFrameRevision = published->revision;
}

void Workspace::KeepSizeWhenFloating(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::KeepSizeWhenFloating");
  WindowRecord* record = FindMutable(hwnd);
  if (record && record->sizeOrigin == SizeOrigin::Tile) record->sizeOrigin = SizeOrigin::Chosen;
}

bool Workspace::RememberFloatingGeometry(HWND hwnd, const RECT& frame, UINT dpi) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::RememberFloatingGeometry");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || frame.right <= frame.left || frame.bottom <= frame.top) return false;

  const UINT normalizedDpi = dpi ? dpi : 96;
  if (record->hasFloatingRect && EqualRect(&record->floatingRect, &frame) &&
      record->floatingDpi == normalizedDpi) {
    return false;
  }

  record->floatingRect = frame;
  record->floatingDpi = normalizedDpi;
  record->hasFloatingRect = true;
  DebugValidateMutation(L"Workspace::RememberFloatingGeometry");
  return true;
}

// Slots, suspension, layout changes and rollback.
void Workspace::InsertSlot(size_t index, HWND hwnd) {
  state_.slots.insert(state_.slots.begin() + index, {hwnd, NewSlotSize(index)});
}

void Workspace::EraseSlot(HWND hwnd) {
  std::erase_if(state_.slots, [&](const LayoutSlot& slot) { return slot.window == hwnd; });
  ClearMasterSlotSize();
}

void Workspace::AppendTiledSlot(HWND hwnd, bool followFocus) {
  InsertSlot(state_.slots.size(), hwnd);
  if (state_.layout != TileLayout::Bsp) return;
  InsertBspLeaf(hwnd, followFocus, true);  // A maximized window keeps the leaf it has.
  OrderTiledByBspLeaves();
}

void Workspace::SetTiledOrder(const std::vector<HWND>& windows) {
  size_t next = 0;
  for (LayoutSlot& slot : state_.slots) {
    if (IsTiled(slot.window)) slot.window = windows[next++];
  }
}

void Workspace::ClearMasterSlotSize() {
  if (IsMasterStackLayout(state_.layout) && !state_.slots.empty()) state_.slots.front().size = DefaultSlotSize();
}

double Workspace::NewSlotSize(size_t index) const {
  const bool masterStack = IsMasterStackLayout(state_.layout);
  if (masterStack && index == 0) return DefaultSlotSize();
  const size_t position = masterStack ? index - 1 : index;
  return position < state_.inheritedSizes.size() ? state_.inheritedSizes[position] : DefaultSlotSize();
}

std::vector<double> Workspace::TiledSizes() const {
  std::vector<double> sizes;
  if (!IsGridLayout(state_.layout) && !IsMasterStackLayout(state_.layout) && state_.layout != TileLayout::Dwindle) {
    return sizes;
  }
  for (const LayoutSlot& slot : state_.slots) {
    if (IsTiled(slot.window)) sizes.push_back(slot.size);
  }
  if (IsMasterStackLayout(state_.layout) && !sizes.empty()) sizes.erase(sizes.begin());
  return sizes;
}

void Workspace::SetTiledSizes(const std::vector<double>& sizes) {
  const size_t first = IsMasterStackLayout(state_.layout) ? 1 : 0;
  for (size_t i = 0; i < sizes.size(); ++i) TiledSize(first + i) = sizes[i];
}

double& Workspace::TiledSize(size_t tiledIndex) {
  auto slot = state_.slots.begin();
  while (!IsTiled(slot->window) || tiledIndex-- > 0) ++slot;
  return slot->size;
}

std::vector<double> Workspace::StackWeights() const {
  return IsMasterStackLayout(state_.layout) ? TiledSizes() : std::vector<double>{};
}

std::vector<double> Workspace::GridWeights() const {
  return IsGridLayout(state_.layout) ? TiledSizes() : std::vector<double>{};
}

std::vector<double> Workspace::DwindleRatios() const {
  std::vector<double> ratios;
  if (state_.layout == TileLayout::Dwindle) ratios = TiledSizes();
  if (!ratios.empty()) ratios.pop_back();
  return ratios;
}

bool Workspace::KeepsBspLeaf(const WindowRecord& record) {
  return record.state == ManageState::Tiled ||
         (record.state == ManageState::Suspended && record.suspensionReason == SuspensionReason::Maximized);
}

void Workspace::InsertBspLeaf(HWND hwnd, bool followFocus, bool allowAlternateDirection) {
  if (state_.bsp.Contains(hwnd)) return;
  // The model's one settings read: After focused is BSP's arrival rule itself,
  // for every admission path (AdmitTiled, Restore), not a caller's choice.
  if (followFocus && g_settings.automaticNewWindowPosition == AutomaticNewWindowPosition::AfterFocused) {
    const HWND anchor = LastFocusedTiledWindow(hwnd);
    if (anchor && state_.bsp.SplitLeaf(anchor, hwnd, allowAlternateDirection)) return;
  }
  const HWND largest = state_.bsp.LargestLeaf([this](HWND window) { return IsTiled(window); });
  if (largest && state_.bsp.SplitLeaf(largest, hwnd, allowAlternateDirection)) return;
  // Nothing tiled to split: beside a maximized window, or alone.
  const std::vector<HWND> leaves = state_.bsp.Leaves();
  if (leaves.empty()) state_.bsp.AddRoot(hwnd);
  else state_.bsp.SplitLeaf(leaves.front(), hwnd, allowAlternateDirection);
}

void Workspace::SyncBspTree() {
  if (state_.layout != TileLayout::Bsp) return;
  for (HWND leaf : state_.bsp.Leaves()) {
    const WindowRecord* record = Find(leaf);
    if (!record || !KeepsBspLeaf(*record)) state_.bsp.Remove(leaf);  // Its sibling takes its space.
  }
  // Windows that got here without an arrival (a layout switch back to a
  // remembered tree, a rebuilt one) fill the largest leaves in turn, which lays
  // a fresh tree out evenly. A switch to a fresh tree has given them leaves
  // already (LayOutFreshBspTreeInOrder).
  for (HWND hwnd : TiledWindows()) InsertBspLeaf(hwnd, false);
  for (const LayoutSlot& slot : state_.slots) {
    if (KeepsBspLeaf(*Find(slot.window))) InsertBspLeaf(slot.window, false);  // The maximized windows.
  }
  OrderTiledByBspLeaves();
}

void Workspace::LayOutFreshBspTreeInOrder() {
  if (!state_.bsp.Empty()) return;
  const std::vector<HWND> tiled = TiledWindows();
  for (HWND hwnd : tiled) InsertBspLeaf(hwnd, false);
  state_.bsp.AssignLeaves(tiled);
}

void Workspace::OrderTiledByBspLeaves() {
  std::vector<HWND> ordered;
  for (HWND leaf : state_.bsp.Leaves()) {
    if (IsTiled(leaf)) ordered.push_back(leaf);
  }
  SetTiledOrder(ordered);
}

std::vector<const wchar_t*> Workspace::BspTreeProblems() const {
  std::vector<const wchar_t*> problems;
  if (state_.layout != TileLayout::Bsp) {
    if (!state_.bsp.Empty()) problems.push_back(L"non-BSP layout retains a BSP tree");
    return problems;
  }
  const std::vector<BspNode>& nodes = state_.bsp.Nodes();
  if (!nodes.empty() && state_.bsp.SubtreeEnd(0) != nodes.size()) problems.push_back(L"BSP tree is malformed");
  std::unordered_set<HWND> leaves;
  std::vector<HWND> tiledLeaves;
  for (const BspNode& node : nodes) {
    if (BspTree::IsSplit(node)) {
      if (!std::isfinite(node.ratio) || node.ratio < 0.1 || node.ratio > 0.9) {
        problems.push_back(L"BSP ratio is outside the supported range");
      }
      continue;
    }
    if (!leaves.insert(node.window).second) problems.push_back(L"BSP tree has two leaves for one window");
    const WindowRecord* record = Find(node.window);
    if (!record || !KeepsBspLeaf(*record)) problems.push_back(L"BSP leaf is neither tiled nor maximized");
    if (IsTiled(node.window)) tiledLeaves.push_back(node.window);
  }
  if (tiledLeaves != TiledWindows()) problems.push_back(L"BSP leaves disagree with the tiled order");
  for (const auto& [hwnd, record] : records_) {
    if (KeepsBspLeaf(record) && !leaves.count(hwnd)) {
      problems.push_back(L"tiled or maximized BSP window has no leaf");
      break;
    }
  }
  return problems;
}

bool Workspace::Suspend(HWND hwnd, SuspensionReason reason) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::Suspend");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || record->state == ManageState::Floating) return false;
  if (record->state == ManageState::Suspended) {
    if (record->suspensionReason == reason) return false;
    if (reason == SuspensionReason::Maximized &&
        (record->suspensionReason == SuspensionReason::Minimized ||
         record->suspensionReason == SuspensionReason::Hidden)) {
      record->tilingGeneration = NextTilingGeneration();
    }
  }
  record->state = ManageState::Suspended;
  record->suspensionReason = reason;
  state_.bsp.ClearPendingDirection(hwnd);
  SyncBspTree();  // Only a maximized window keeps its leaf.
  DebugValidateMutation(L"Workspace::Suspend");
  return true;
}

size_t Workspace::VisibleWindowCount() const {
  if (state_.layout == TileLayout::Floating) return 0;
  return static_cast<size_t>(std::ranges::count_if(records_, [](const auto& member) {
    const WindowRecord& record = member.second;
    return record.state == ManageState::Tiled ||
           (!record.pinned && record.state == ManageState::Suspended &&
            record.suspensionReason == SuspensionReason::Maximized);
  }));
}

Workspace Workspace::EmptyWithInheritedLayoutSettings() const {
  Workspace empty;
  empty.state_.layout = state_.layout;
  empty.state_.masterRatio = state_.masterRatio;
  std::vector<double>& sizes = empty.state_.inheritedSizes;
  sizes = TiledSizes();
  if (sizes.size() < state_.inheritedSizes.size()) {
    sizes.insert(sizes.end(), state_.inheritedSizes.begin() + sizes.size(), state_.inheritedSizes.end());
  }
  return empty;
}

bool Workspace::AdmitInitial(
    WindowRecord record, SuspensionReason reason) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AdmitInitial");
  const HWND hwnd = record.hwnd;
  if (!hwnd || HasRecord(hwnd) || reason == SuspensionReason::Hidden) return false;
  if (!record.tilingGeneration) {
    record.tilingGeneration = NextTilingGeneration();
  }

  record.state = reason == SuspensionReason::None
                     ? ManageState::Tiled
                     : ManageState::Suspended;
  record.suspensionReason = reason;
  record.settling = true;
  records_.emplace(hwnd, std::move(record));
  if (reason == SuspensionReason::None) AppendTiledSlot(hwnd, false);
  else InsertSlot(state_.slots.size(), hwnd);
  SyncBspTree();
  DebugValidateMutation(L"Workspace::AdmitInitial");
  return true;
}

bool Workspace::AdmitInitialAfter(
    WindowRecord record, SuspensionReason reason, HWND anchor) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AdmitInitialAfter");
  if (reason == SuspensionReason::None) {
    return AdmitTiledAfter(std::move(record), anchor);
  }

  const HWND hwnd = record.hwnd;
  if (!hwnd || HasRecord(hwnd) || reason == SuspensionReason::Hidden ||
      !IsTiled(anchor)) {
    return AdmitInitial(std::move(record), reason);
  }

  if (!record.tilingGeneration) {
    record.tilingGeneration = NextTilingGeneration();
  }
  record.state = ManageState::Suspended;
  record.settling = true;
  record.suspensionReason = reason;
  records_.emplace(hwnd, std::move(record));
  InsertSlot(LogicalIndex(anchor) + 1, hwnd);
  if (reason == SuspensionReason::Maximized) state_.bsp.SplitLeaf(anchor, hwnd);  // Only it keeps a leaf.
  DebugValidateMutation(L"Workspace::AdmitInitialAfter");
  return true;
}

bool Workspace::Restore(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::Restore");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || record->pinned || record->state != ManageState::Suspended) return false;

  const bool returnedToVisibleSet = record->suspensionReason == SuspensionReason::Minimized ||
                                   record->suspensionReason == SuspensionReason::Hidden;
  if (returnedToVisibleSet || !record->tilingGeneration) {
    record->tilingGeneration = NextTilingGeneration();
  }
  record->state = ManageState::Tiled;
  // Keep the restored member settling so it can use settling recovery.
  record->settling = state_.layout != TileLayout::Floating;
  record->suspensionReason = SuspensionReason::None;
  // It may have been suspended before this workspace entered the Floating
  // layout, so it missed that layout's restore of remembered frames.
  if (state_.layout == TileLayout::Floating && !record->pendingFloatingPlacement) {
    record->pendingFloatingPlacement =
        Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::RestoreWorkspaceFrame};
  }
  // A maximized window returns to its leaf. Other restores arrive like a new window.
  if (state_.layout == TileLayout::Bsp) InsertBspLeaf(hwnd, true, true);
  SyncBspTree();
  DebugValidateMutation(L"Workspace::Restore");
  return true;
}

bool Workspace::Float(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::Float");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || record->pinned || record->state == ManageState::Floating) return false;

  record->state = ManageState::Floating;
  record->settling = false;
  record->pendingFloatingPlacement.reset();
  record->suspensionReason = SuspensionReason::None;
  EraseSlot(hwnd);
  SyncBspTree();
  DebugValidateMutation(L"Workspace::Float");
  return true;
}

bool Workspace::Forget(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::Forget");
  if (lastFocusedWindow_ == hwnd) lastFocusedWindow_ = nullptr;
  if (!records_.erase(hwnd)) return false;
  EraseSlot(hwnd);
  SyncBspTree();
  DebugValidateMutation(L"Workspace::Forget");
  return true;
}

std::vector<LayoutSlot>* Workspace::RememberedSizesForCurrentLayout() {
  if (IsMasterStackLayout(state_.layout)) return &state_.rememberedMasterStack;
  if (IsGridLayout(state_.layout)) return &state_.rememberedGrid;
  if (state_.layout == TileLayout::Dwindle) return &state_.rememberedDwindle;
  return nullptr;
}

bool Workspace::ExtractForMigration(HWND hwnd, WindowRecord* outRecord) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::ExtractForMigration");
  const WindowRecord* record = Find(hwnd);
  if (!record) return false;
  if (outRecord) *outRecord = *record;
  return Forget(hwnd);
}

void Workspace::AdmitMigrated(WindowRecord record, HWND anchor) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AdmitMigrated");
  const HWND hwnd = record.hwnd;
  if (!hwnd) return;
  // Focus recency belongs to the workspace where it was observed.
  record.lastFocusSequence = 0;
  if (record.pendingFloatingPlacement &&
      record.pendingFloatingPlacement->intent == Placement::FloatingPlacementIntent::RetryFrame) {
    // The resolved target was on the old workspace. A late app answer must
    // not move a window back after the user or shell has migrated it.
    record.pendingFloatingPlacement.reset();
  }
  if (record.state == ManageState::Tiled ||
      record.state == ManageState::Suspended) {
    // A destination workspace admission is newer than its existing members and
    // receives the first opportunity to find a viable destination slot.
    record.tilingGeneration = NextTilingGeneration();
    record.settling = true;
    // A floating placement it waited for belonged to the source's Floating
    // layout; the destination decides its frame afresh.
    record.pendingFloatingPlacement.reset();
  }
  Forget(hwnd);

  // Every tiled arrival uses the same insertion operation as fresh admission.
  // A suspended arrival reserves that position by suspending the inserted copy;
  // this includes hidden members, which used to silently append instead.
  if (record.state == ManageState::Tiled || record.state == ManageState::Suspended) {
    const SuspensionReason reason = record.state == ManageState::Suspended
                                        ? record.suspensionReason : SuspensionReason::None;
    record.state = ManageState::Tiled;
    record.suspensionReason = SuspensionReason::None;
    if (anchor && anchor != hwnd) AdmitTiledAfter(std::move(record), anchor);
    else AdmitTiled(std::move(record));
    if (reason != SuspensionReason::None) Suspend(hwnd, reason);
    return;
  }
  records_[hwnd] = std::move(record);
  DebugValidateMutation(L"Workspace::AdmitMigrated");
}

void Workspace::RememberLayoutSizes() {
  if (std::vector<LayoutSlot>* remembered = RememberedSizesForCurrentLayout()) {
    *remembered = state_.slots;
    std::erase_if(*remembered, [this](const LayoutSlot& slot) { return !IsTiled(slot.window); });
  }
  if (state_.layout == TileLayout::Bsp) {
    state_.rememberedBspOrder = TiledWindows();
    state_.rememberedBsp = state_.bsp;
    state_.rememberedBsp.ClearPendingDirection();
  }
}

// True when `remembered` and `current` have windows in common, in the same
// order in each: only windows that left or arrived tell them apart.
static bool KeepsSharedOrder(const std::vector<HWND>& remembered, const std::vector<HWND>& current) {
  std::vector<HWND> shared;
  for (HWND hwnd : remembered) {
    if (ContainsWindow(current, hwnd)) shared.push_back(hwnd);
  }
  if (shared.empty()) return false;
  size_t next = 0;
  for (HWND hwnd : current) {
    if (!ContainsWindow(remembered, hwnd)) continue;
    if (next >= shared.size() || shared[next] != hwnd) return false;
    ++next;
  }
  return next == shared.size();
}

void Workspace::RestoreRememberedSizes() {
  for (LayoutSlot& slot : state_.slots) slot.size = DefaultSlotSize();
  const std::vector<LayoutSlot>* remembered = RememberedSizesForCurrentLayout();
  if (!remembered) return;
  std::vector<HWND> order;
  for (const LayoutSlot& slot : *remembered) order.push_back(slot.window);
  if (!KeepsSharedOrder(order, TiledWindows())) return;
  for (LayoutSlot& slot : state_.slots) {
    const auto was = std::ranges::find(*remembered, slot.window, &LayoutSlot::window);
    if (was != remembered->end()) slot.size = was->size;
  }
  ClearMasterSlotSize();
}

void Workspace::SetLayout(TileLayout layout) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::SetLayout");
  state_.pausedLayout.reset();
  if (state_.layout == layout) return;

  if (state_.layout == TileLayout::Floating) {
    // Tiling places these windows afresh; per-window floats keep theirs.
    for (auto& [hwnd, record] : records_) {
      if (record.state != ManageState::Floating) record.pendingFloatingPlacement.reset();
    }
  }
  RememberLayoutSizes();
  state_.layout = layout;
  state_.inheritedSizes.clear();
  RestoreRememberedSizes();
  state_.bsp.Clear();
  if (layout == TileLayout::Bsp) {
    // SyncBspTree then drops leaves of windows that left meanwhile and adds ones
    // for windows that arrived.
    if (KeepsSharedOrder(state_.rememberedBspOrder, TiledWindows())) state_.bsp = state_.rememberedBsp;
    LayOutFreshBspTreeInOrder();
    SyncBspTree();
  }
  DebugValidateMutation(L"Workspace::SetLayout");
}

bool Workspace::CycleLayout(const std::vector<TileLayout>& cycle) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::CycleLayout");
  if (cycle.empty()) return false;

  auto it = std::find(cycle.begin(), cycle.end(), state_.layout);
  TileLayout nextLayout = cycle.front();
  if (it != cycle.end()) {
    ++it;
    if (it != cycle.end()) nextLayout = *it;
  }
  if (nextLayout == state_.layout) return false;

  SetLayout(nextLayout);
  return true;
}

bool Workspace::Pause() {
  RuntimeLifecycle::AssertWmThread(L"Workspace::Pause");
  if (state_.layout == TileLayout::Floating) return false;
  const TileLayout tiled = state_.layout;
  SetLayout(TileLayout::Floating);
  state_.pausedLayout = tiled;
  return true;
}

void Workspace::SetMasterRatio(double ratio) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::SetMasterRatio");
  state_.masterRatio = Layout::ClampSplitRatio(ratio);
  DebugValidateMutation(L"Workspace::SetMasterRatio");
}

bool Workspace::HasSameWindowMembershipAs(const Workspace& other) const {
  if (records_.size() != other.records_.size()) return false;
  for (const auto& [hwnd, record] : records_) {
    auto otherIt = other.records_.find(hwnd);
    if (otherIt == other.records_.end() ||
        record.pid != otherIt->second.pid ||
        record.tilingGeneration != otherIt->second.tilingGeneration ||
        record.state != otherIt->second.state ||
        record.alwaysFloating != otherIt->second.alwaysFloating ||
        record.suspensionReason != otherIt->second.suspensionReason) {
      return false;
    }
  }
  return true;
}

bool Workspace::HasSameLayoutStateAs(const Workspace& other) const {
  return HasSameWindowMembershipAs(other) && state_ == other.state_;
}

// Both rollback policies validate membership before copying the layout state.
// Window identity, constraints, placement outcomes and floating frames stay live.
bool Workspace::RestoreLayoutStateFrom(const Workspace& source) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::RestoreLayoutStateFrom");
  if (!HasSameWindowMembershipAs(source)) return false;
  state_ = source.state_;
  DebugValidateMutation(L"Workspace::RestoreLayoutStateFrom");
  return true;
}

// Unlike RestoreLayoutStateFrom, this intentionally tolerates extra/missing
// inactive records. It is used when a settling window has already left active
// participation: the established tiled membership must match, while the settling
// HWND itself may now be Suspended instead of Tiled.
bool Workspace::RestoreCompatibleActiveLayoutStateFrom(
    const Workspace& source) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::RestoreCompatibleActiveLayoutStateFrom");
  const std::vector<HWND> tiled = TiledWindows();
  if (state_.layout != source.state_.layout || tiled.size() != source.ActiveCount()) return false;
  for (HWND hwnd : tiled) {
    const WindowRecord* sourceRecord = source.Find(hwnd);
    if (!sourceRecord || sourceRecord->state != ManageState::Tiled || sourceRecord->pid != Find(hwnd)->pid ||
        sourceRecord->tilingGeneration != Find(hwnd)->tilingGeneration) {
      return false;
    }
  }

  // Suspended windows return to their places in `source`. One it had no slot
  // for keeps the place it has here.
  LayoutState restored = source.state_;
  std::erase_if(restored.slots, [this](const LayoutSlot& slot) { return LogicalIndex(slot.window) == kNotFound; });
  for (size_t i = 0; i < state_.slots.size(); ++i) {
    if (source.LogicalIndex(state_.slots[i].window) == kNotFound) {
      restored.slots.insert(restored.slots.begin() + std::min(i, restored.slots.size()), state_.slots[i]);
    }
  }
  state_ = std::move(restored);
  ClearMasterSlotSize();
  SyncBspTree();
  DebugValidateMutation(L"Workspace::RestoreCompatibleActiveLayoutStateFrom");
  return true;
}

bool Workspace::MakeMaster(HWND hwnd, HWND* oldMaster) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::MakeMaster");
  if (state_.layout == TileLayout::Floating || !IsTiled(hwnd)) return false;
  const HWND master = TiledWindows().front();
  if (!SwapTiled(master, hwnd)) return false;
  if (oldMaster) *oldMaster = master;
  return true;
}

bool Workspace::SwapTiled(HWND first, HWND second) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::SwapTiled");
  if (first == second || !IsTiled(first) || !IsTiled(second)) return false;
  std::swap(state_.slots[LogicalIndex(first)].window, state_.slots[LogicalIndex(second)].window);
  state_.bsp.SwapWindows(first, second);  // BSP: the leaves trade windows too.
  DebugValidateMutation(L"Workspace::SwapTiled");
  return true;
}

size_t Workspace::BspSiblingDivider(HWND first, HWND second) const {
  if (state_.layout != TileLayout::Bsp || first == second) return BspTree::kNotFound;
  const size_t firstLeaf = state_.bsp.FindLeaf(first);
  const size_t secondLeaf = state_.bsp.FindLeaf(second);
  if (firstLeaf == BspTree::kNotFound || secondLeaf == BspTree::kNotFound) return BspTree::kNotFound;
  const size_t divider = state_.bsp.Parent(firstLeaf);
  return divider == state_.bsp.Parent(secondLeaf) ? divider : BspTree::kNotFound;
}

bool Workspace::SwapBspSiblingTiles(HWND first, HWND second) {
  const size_t divider = BspSiblingDivider(first, second);
  if (divider == BspTree::kNotFound || !SwapTiled(first, second)) return false;

  double& ratio = state_.bsp.SplitRatio(divider);
  ratio = Layout::ClampSplitRatio(1.0 - ratio);
  return true;
}

bool Workspace::SwapBspSplitSides(size_t split) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::SwapBspSplitSides");
  if (state_.layout != TileLayout::Bsp || !state_.bsp.SwapSides(split)) return false;
  double& ratio = state_.bsp.SplitRatio(split);
  ratio = Layout::ClampSplitRatio(1.0 - ratio);
  OrderTiledByBspLeaves();
  DebugValidateMutation(L"Workspace::SwapBspSplitSides");
  return true;
}

void Workspace::SetBspSplitDirection(size_t node, std::optional<Layout::Axis> direction) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::SetBspSplitDirection");
  state_.bsp.SetSplitDirection(node, direction);
}

bool Workspace::MoveBspLeaf(HWND source, HWND target, bool allowAlternateDirection) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::MoveBspLeaf");
  if (state_.layout != TileLayout::Bsp || source == target || !IsTiled(source) || !IsTiled(target)) return false;
  const size_t sourceLeaf = state_.bsp.FindLeaf(source);
  const size_t targetLeaf = state_.bsp.FindLeaf(target);
  if (sourceLeaf == BspTree::kNotFound || targetLeaf == BspTree::kNotFound ||
      state_.bsp.Parent(sourceLeaf) == state_.bsp.Parent(targetLeaf)) {
    return false;
  }

  BspTree moved = state_.bsp;
  if (!moved.Remove(source) || !moved.SplitLeaf(target, source, allowAlternateDirection)) return false;
  state_.bsp = std::move(moved);
  OrderTiledByBspLeaves();
  DebugValidateMutation(L"Workspace::MoveBspLeaf");
  return true;
}

bool Workspace::RebuildBspTree() {
  RuntimeLifecycle::AssertWmThread(L"Workspace::RebuildBspTree");
  if (state_.layout != TileLayout::Bsp) return false;
  state_.bsp.Clear();
  SyncBspTree();
  DebugValidateMutation(L"Workspace::RebuildBspTree");
  return true;
}

bool Workspace::MoveSettlingWindowToIndex(HWND hwnd, size_t targetIndex) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::MoveSettlingWindowToIndex");
  const WindowRecord* record = Find(hwnd);
  if (state_.layout == TileLayout::Bsp || !IsTiled(hwnd) || !record->settling ||
      targetIndex >= ActiveCount() || targetIndex == TiledIndex(hwnd)) {
    return false;
  }

  const std::vector<double> sizes = TiledSizes();
  EraseSlot(hwnd);
  const std::vector<HWND> others = TiledWindows();
  InsertSlot(targetIndex < others.size() ? LogicalIndex(others[targetIndex]) : state_.slots.size(), hwnd);
  if (state_.layout == TileLayout::Dwindle) SetTiledSizes(sizes);
  DebugValidateMutation(L"Workspace::MoveSettlingWindowToIndex");
  return true;
}

bool Workspace::MarkSettled(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::MarkSettled");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || !record->settling) return false;
  record->settling = false;
  state_.bsp.ClearPendingDirection(hwnd);
  DebugValidateMutation(L"Workspace::MarkSettled");
  return true;
}

bool Workspace::AwaitFloatingPlacement(HWND hwnd, const Placement::FloatingPlacementHint& hint) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::AwaitFloatingPlacement");
  WindowRecord* record = FindMutable(hwnd);
  const bool suspendedPin = record && record->pinned && record->state == ManageState::Suspended;
  if (!record || (record->state != ManageState::Floating && state_.layout != TileLayout::Floating && !suspendedPin)) return false;
  record->pendingFloatingPlacement = hint;
  DebugValidateMutation(L"Workspace::AwaitFloatingPlacement");
  return true;
}

bool Workspace::ClearPendingFloatingPlacement(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::ClearPendingFloatingPlacement");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || !record->pendingFloatingPlacement) return false;
  record->pendingFloatingPlacement.reset();
  DebugValidateMutation(L"Workspace::ClearPendingFloatingPlacement");
  return true;
}

std::vector<HWND> Workspace::WindowsAwaitingFloatingPlacement() const {
  std::vector<HWND> waiting;
  for (const auto& [hwnd, record] : records_) {
    if (!record.pendingFloatingPlacement) continue;
    if (record.pinned ? record.state == ManageState::Suspended
                      : record.state == ManageState::Floating ||
                            (record.state == ManageState::Tiled && state_.layout == TileLayout::Floating)) {
      waiting.push_back(hwnd);
    }
  }
  return waiting;
}

bool Workspace::EnforceAlwaysFloating(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::EnforceAlwaysFloating");
  WindowRecord* record = FindMutable(hwnd);
  // A pin keeps its rule until it is unpinned.
  if (!record || record->pinned) return false;

  bool changed = !record->alwaysFloating;
  record->alwaysFloating = true;
  if (record->state != ManageState::Floating) {
    changed |= Float(hwnd);
  }
  if (changed) DebugValidateMutation(L"Workspace::EnforceAlwaysFloating");
  return changed;
}

bool Workspace::ClearAlwaysFloating(HWND hwnd) {
  RuntimeLifecycle::AssertWmThread(L"Workspace::ClearAlwaysFloating");
  WindowRecord* record = FindMutable(hwnd);
  if (!record || !record->alwaysFloating) return false;
  record->alwaysFloating = false;
  DebugValidateMutation(L"Workspace::ClearAlwaysFloating");
  return true;
}

} // namespace Model
