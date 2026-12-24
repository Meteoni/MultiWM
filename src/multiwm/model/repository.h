// Workspace snapshots and which one owns each window.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Model {

bool WorkspaceRepository::Load(
    const DesktopMonitorKey& key, Workspace* workspace) const {
  if (!workspace) return false;
  auto it = states_.find(key);
  if (it == states_.end()) return false;
  *workspace = it->second;
  return true;
}

bool WorkspaceRepository::Contains(const DesktopMonitorKey& key) const {
  return states_.find(key) != states_.end();
}

std::optional<TileLayout> WorkspaceRepository::LayoutOf(const DesktopMonitorKey& key) const {
  const auto it = states_.find(key);
  if (it == states_.end()) return std::nullopt;
  return it->second.Layout();
}

bool WorkspaceRepository::HasLayoutMembers(const DesktopMonitorKey& key) const {
  const auto it = states_.find(key);
  return it != states_.end() && it->second.HasLayoutMembers();
}

std::optional<TileLayout> WorkspaceRepository::PausedLayoutOf(const DesktopMonitorKey& key) const {
  const auto it = states_.find(key);
  if (it == states_.end()) return std::nullopt;
  return it->second.PausedLayout();
}

void WorkspaceRepository::Save(
    const DesktopMonitorKey& key, const Workspace& workspace) {
  RuntimeLifecycle::AssertWmThread(L"WorkspaceRepository::Save");
  ++Diagnostics::g_runtime.counters.workspaceSaves;
  workspace.Validate(key, L"repository save");

  Workspace saved = workspace;
  for (const auto& [hwnd, record] : workspace.Records()) {
    const auto owner = ownerByWindow_.find(hwnd);
    if (owner == ownerByWindow_.end() || owner->second == key) continue;
    Diagnostics::RecordEvent(L"out-of-date workspace copy saved without a window that moved hwnd=%p", hwnd);
    saved.Forget(hwnd);
  }

  std::optional<Workspace> before;
  if (const auto old = states_.find(key); old != states_.end()) before = std::move(old->second);
  if (before) {
    for (const auto& [hwnd, record] : before->Records()) ownerByWindow_.erase(hwnd);
  }
  for (const auto& [hwnd, record] : saved.Records()) ownerByWindow_[hwnd] = key;
  const Workspace& after = states_[key] = std::move(saved);
  ++revision_;
  if (before) Placement::DiscardProofsOfDepartures(*before, after);
}

std::optional<DesktopMonitorKey> WorkspaceRepository::OwnerOf(HWND hwnd) const {
  const auto owner = ownerByWindow_.find(hwnd);
  if (owner == ownerByWindow_.end()) return std::nullopt;
  return owner->second;
}

const WindowRecord* WorkspaceRepository::RecordOf(HWND hwnd) const {
  const auto owner = ownerByWindow_.find(hwnd);
  return owner == ownerByWindow_.end() ? nullptr : states_.at(owner->second).Find(hwnd);
}

bool WorkspaceRepository::IsTracked(HWND hwnd) const {
  return ownerByWindow_.contains(hwnd);
}

bool WorkspaceRepository::IsTiled(HWND hwnd) const {
  const auto owner = ownerByWindow_.find(hwnd);
  return owner != ownerByWindow_.end() && states_.at(owner->second).IsTiled(hwnd);
}

bool WorkspaceRepository::IsSuspendedMaximized(HWND hwnd) const {
  const WindowRecord* record = RecordOf(hwnd);
  return record && record->state == ManageState::Suspended && record->suspensionReason == SuspensionReason::Maximized;
}

std::vector<HWND> WorkspaceRepository::KnownWindows() const {
  std::vector<HWND> known;
  known.reserve(ownerByWindow_.size());
  for (const auto& entry : ownerByWindow_) known.push_back(entry.first);
  return known;
}

std::vector<std::pair<DesktopMonitorKey, Workspace>>
WorkspaceRepository::Snapshot() const {
  return {states_.begin(), states_.end()};
}

uint64_t WorkspaceRepository::Revision() const {
  return revision_;
}

} // namespace Model
