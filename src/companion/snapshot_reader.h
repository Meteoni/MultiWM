// Reads MultiWM's companion snapshot (shared/companion_snapshot.h).
// Part of the MultiWM Companion mod; see the include order in src/companion/multiwm-companion.cpp.
//
// Runs on application threads, any number at once, so every access goes through
// one lock. The lock is never held across a call that could run application code.

namespace Companion {

enum class PlacementIntent { Admission, Restore, Arrival, KeepFloating, Unavailable };

// What one placement decision needs from the snapshot, copied out so the lock
// is released before the window is touched.
struct HintInputs {
  uint32_t flags = 0;
  bool tracked = false;  // MultiWM already has a record for the window.
  bool bspLayout = false;
  // BSP: the tiles an arrival tries, in MultiWM's order; count 0 when unknown.
  // Null in other layouts. On the heap: a few kilobytes, and hints run on app stacks.
  std::unique_ptr<CompanionAbi::BspArrivalTiles> bspArrivals;
  PlacementIntent intent = PlacementIntent::Admission;
  std::optional<CompanionAbi::WorkspaceHint> workspace;  // The workspace on the window's monitor.
  // Where MultiWM will place the window when it shows or is restored here
  // (visible frame, RestoreWindowHint), and how. Absent when MultiWM can't
  // tell, or publishes nothing for the window on this workspace.
  std::optional<RECT> restoreFrame;
  CompanionAbi::RestoreFrameKind restoreKind = CompanionAbi::RestoreFrameKind::Tile;
  // Where it goes instead if an Always Float rule matches it now.
  std::optional<RECT> alwaysFloatFrame;
  CompanionAbi::RestoreFrameKind alwaysFloatKind = CompanionAbi::RestoreFrameKind::Floating;
  // The rule outcomes MultiWM planned those floating frames with
  // (RestoreWindowHint::sizeRule).
  uint16_t restoreSizeRule = 0;
  bool restoreStartsFloating = false;
  // A tiled window's own data for arriving on a Floating-layout workspace
  // (TrackedWindowHint::floatingFrame).
  bool floatingArrival = false;
  bool canResize = false;
  bool hasAppFrame = false;
  std::optional<RECT> rememberedFloatingFrame;
  uint32_t rememberedFloatingDpi = 0;
  // The window's resize borders as MultiWM measured them while it was restored,
  // with the DPI they belong to. Absent when MultiWM never measured them.
  std::optional<RECT> restoreFrameMargins;
  uint32_t restoreMarginsDpi = 0;
  std::shared_ptr<const std::vector<CompanionAbi::SnapshotRule>> rules;
};

struct SnapshotReader {
  SRWLOCK lock = SRWLOCK_INIT;
  bool unloading = false;
  // Kept open while the mod is loaded: it keeps the section's name alive, so a
  // restarted MultiWM reopens this same section instead of creating a new one.
  HANDLE section = nullptr;
  const CompanionAbi::SnapshotSection* view = nullptr;
  // Opening is retried no sooner than this (GetTickCount64), so a process
  // showing many windows while MultiWM is off doesn't retry each time.
  ULONGLONG nextOpenAttempt = 0;
  // A consistent copy of the body; reused to keep the snapshot off app stacks.
  std::unique_ptr<CompanionAbi::SnapshotBody> body;
  // Which publish `body` holds. While MultiWM's generation and process ID still
  // match, a check reuses the copy instead of copying the whole body again.
  bool bodyCurrent = false;
  uint64_t bodyGeneration = 0;
  uint32_t bodyWriterPid = 0;
  // Decoded rules and the bytes they came from; decoded again only on change.
  std::vector<uint8_t> rulesBytes;
  std::shared_ptr<const std::vector<CompanionAbi::SnapshotRule>> rules;
};

static SnapshotReader g_reader;

constexpr ULONGLONG kOpenRetryMs = 2000;

// MultiWM holds this event while it runs. The section alone can't tell, because
// this process's own handle keeps it alive after MultiWM exits.
static bool IsMultiWmRunning() {
  const HANDLE alive = OpenEventW(SYNCHRONIZE, FALSE, CompanionAbi::kAliveEventName);
  if (!alive) return false;
  CloseHandle(alive);
  return true;
}

// Maps the section if it isn't mapped yet. Caller holds the lock exclusively.
static bool EnsureMappedLocked() {
  if (g_reader.view) return true;
  const ULONGLONG now = GetTickCount64();
  if (now < g_reader.nextOpenAttempt) return false;
  g_reader.nextOpenAttempt = now + kOpenRetryMs;

  const HANDLE section = OpenFileMappingW(FILE_MAP_READ, FALSE, CompanionAbi::kSectionName);
  if (!section) return false;
  auto* view = static_cast<const CompanionAbi::SnapshotSection*>(MapViewOfFile(section, FILE_MAP_READ, 0, 0, 0));
  MEMORY_BASIC_INFORMATION region{};
  if (!view || !VirtualQuery(view, &region, sizeof(region)) ||
      region.RegionSize < sizeof(CompanionAbi::SnapshotSection)) {
    if (view) UnmapViewOfFile(view);
    CloseHandle(section);
    return false;
  }
  g_reader.section = section;
  g_reader.view = view;
  if (!g_reader.body) g_reader.body = std::make_unique<CompanionAbi::SnapshotBody>();
  return true;
}

// Decodes the body's rules unless they are the bytes decoded last time.
// Caller holds the lock exclusively. Leaves `rules` null for malformed data.
static void RefreshRulesLocked(const CompanionAbi::SnapshotBody& body) {
  const uint32_t size = std::min(body.rulesBytes, CompanionAbi::kRulesCapacity);
  if (g_reader.rules && g_reader.rulesBytes.size() == size &&
      std::memcmp(g_reader.rulesBytes.data(), body.rules, size) == 0) {
    return;
  }
  g_reader.rulesBytes.assign(body.rules, body.rules + size);
  auto decoded = std::make_shared<std::vector<CompanionAbi::SnapshotRule>>();
  g_reader.rules = CompanionAbi::DeserializeRules(body.rules, size, decoded.get()) ? decoded : nullptr;
}

// Brings the cached body up to date with the published one. Most checks find it
// current and skip both the body copy and the rules comparison; only a new
// publish costs a full copy. Returns false, with no usable body, for an unknown
// ABI or a writer that stayed busy. Caller holds the lock exclusively.
static bool RefreshBodyLocked() {
  const CompanionAbi::SnapshotSection* section = g_reader.view;
  if (section->magic != CompanionAbi::kMagic || section->abiMajor != CompanionAbi::kAbiMajor) {
    g_reader.bodyCurrent = false;
    return false;
  }
  uint64_t generation = 0;
  uint32_t writerPid = 0;
  if (g_reader.bodyCurrent && CompanionAbi::ReadConsistentGeneration(section, &generation, &writerPid) &&
      generation == g_reader.bodyGeneration && writerPid == g_reader.bodyWriterPid) {
    return true;
  }
  if (!CompanionAbi::ReadConsistentBody(section, g_reader.body.get(), &g_reader.bodyWriterPid)) {
    g_reader.bodyCurrent = false;
    return false;
  }
  RefreshRulesLocked(*g_reader.body);
  g_reader.bodyCurrent = true;
  g_reader.bodyGeneration = g_reader.body->generation;
  return true;
}

// Runs `read(body)` under the reader lock when a current snapshot is available.
// False, without calling `read`, when there is none: MultiWM not running, an
// unknown ABI, or a writer that stayed busy.
template <typename Read>
static bool ReadCurrentBody(Read&& read) {
  AcquireSRWLockExclusive(&g_reader.lock);
  const bool ok = !g_reader.unloading && EnsureMappedLocked() && IsMultiWmRunning() && RefreshBodyLocked();
  if (ok) read(*g_reader.body);
  ReleaseSRWLockExclusive(&g_reader.lock);
  return ok;
}

// The tracked entry for `hwnd`, or nullptr. Entries are sorted by HWND value.
static const CompanionAbi::TrackedWindowHint* FindTrackedWindow(const CompanionAbi::SnapshotBody& body, HWND hwnd) {
  const uint32_t windowValue = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd));
  const uint32_t trackedCount = std::min(body.trackedCount, CompanionAbi::kMaxTrackedWindows);
  const auto* trackedEnd = body.trackedWindows + trackedCount;
  const auto* window = std::lower_bound(body.trackedWindows, trackedEnd, windowValue,
      [](const auto& entry, uint32_t value) { return entry.hwnd < value; });
  return window != trackedEnd && window->hwnd == windowValue ? window : nullptr;
}

// Fills `*out` for a decision about `hwnd` on the monitor whose rectangle is
// `monitorRect`. `onOwnDesktop`: a window MultiWM has on another desktop is
// being restored there, rather than arriving on the current one. Returns false
// when there is no usable snapshot: MultiWM not running, an unknown ABI, or a
// writer that stayed busy.
static bool ReadHintInputs(HWND hwnd, const RECT& monitorRect, HintInputs* out, bool onOwnDesktop = false) {
  return ReadCurrentBody([&](const CompanionAbi::SnapshotBody& body) {
    out->flags = body.flags;
    out->tracked = false;
    out->intent = PlacementIntent::Admission;
    out->rules = g_reader.rules;
    out->workspace.reset();
    out->bspLayout = false;
    out->bspArrivals.reset();
    out->restoreFrame.reset();
    out->restoreKind = CompanionAbi::RestoreFrameKind::Tile;
    out->alwaysFloatFrame.reset();
    out->alwaysFloatKind = CompanionAbi::RestoreFrameKind::Floating;
    out->restoreSizeRule = 0;
    out->restoreStartsFloating = false;
    out->floatingArrival = out->canResize = out->hasAppFrame = false;
    out->rememberedFloatingFrame.reset();
    out->rememberedFloatingDpi = 0;
    out->restoreFrameMargins.reset();
    out->restoreMarginsDpi = 0;
    const auto* window = FindTrackedWindow(body, hwnd);
    const bool elsewhere = onOwnDesktop && window && !IsEqualGUID(window->desktopId, GUID{}) &&
                           !IsEqualGUID(window->desktopId, body.desktopId);
    const GUID& desktopId = elsewhere ? window->desktopId : body.desktopId;
    uint32_t workspaceIndex = UINT32_MAX;
    const uint32_t inactiveCount = std::min(body.inactiveWorkspaceCount, CompanionAbi::kMaxInactiveWorkspaces);
    for (uint32_t i = 0; elsewhere && i < inactiveCount; ++i) {
      const auto& inactive = body.inactiveWorkspaces[i];
      if (IsEqualGUID(inactive.desktopId, desktopId) && EqualRect(&inactive.monitorRect, &monitorRect)) {
        // Only what a restore needs: it has no arrival tile or default frame.
        out->workspace = CompanionAbi::WorkspaceHint{};
        out->workspace->monitorRect = inactive.monitorRect;
        out->workspace->workArea = inactive.workArea;
        out->workspace->dpi = inactive.dpi;
        out->workspace->floatingLayout = inactive.floatingLayout;
        out->bspLayout = inactive.bspLayout != 0;
        workspaceIndex = CompanionAbi::kMaxWorkspaces + i;
        break;
      }
    }
    const uint32_t count = elsewhere ? 0 : std::min(body.workspaceCount, CompanionAbi::kMaxWorkspaces);
    for (uint32_t i = 0; i < count; ++i) {
      if (EqualRect(&body.workspaces[i].monitorRect, &monitorRect)) {
        out->workspace = body.workspaces[i];
        out->bspLayout = (body.bspWorkspaces & (1u << i)) != 0;
        if (out->bspLayout) out->bspArrivals = std::make_unique<CompanionAbi::BspArrivalTiles>(body.bspArrivals[i]);
        workspaceIndex = i;
        break;
      }
    }
    const uint32_t windowValue = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd));
    if (window) {
      out->tracked = true;
      out->intent = PlacementIntent::Unavailable;
      // A stale or ambiguous record must never fall back to new admission.
      if (window->processId == GetCurrentProcessId() && !window->restorePendingRules) {
        if (window->marginsDpi) {
          out->restoreFrameMargins = window->frameMargins;
          out->restoreMarginsDpi = window->marginsDpi;
        }
        if (window->treatment == CompanionAbi::WindowTreatment::Floating) {
          out->intent = PlacementIntent::KeepFloating;
        } else if (window->treatment == CompanionAbi::WindowTreatment::Tiled && out->workspace &&
                   !IsEqualGUID(window->desktopId, GUID{}) && !IsEqualGUID(body.desktopId, GUID{}) &&
                   window->monitorRect.right > window->monitorRect.left &&
                   window->monitorRect.bottom > window->monitorRect.top) {
          const bool sameWorkspace = IsEqualGUID(window->desktopId, desktopId) &&
                                     EqualRect(&window->monitorRect, &out->workspace->monitorRect);
          out->intent = sameWorkspace ? PlacementIntent::Restore : PlacementIntent::Arrival;
          out->floatingArrival = window->floatingArrival != 0;
          out->canResize = window->canResize != 0;
          out->hasAppFrame = window->hasAppFrame != 0;
          if (window->floatingDpi) {
            out->rememberedFloatingFrame = window->floatingFrame;
            out->rememberedFloatingDpi = window->floatingDpi;
          }
        }
      }
    }
    // A restore, or a floating window's waiting placement.
    if (out->intent == PlacementIntent::Restore || out->intent == PlacementIntent::KeepFloating) {
      const uint32_t restoreCount = std::min(body.restoreWindowCount, CompanionAbi::kMaxRestoreWindows);
      for (uint32_t i = 0; i < restoreCount; ++i) {
        const auto& restore = body.restoreWindows[i];
        if (restore.hwnd == windowValue && restore.processId == GetCurrentProcessId() &&
            restore.workspaceIndex == workspaceIndex) {
          if (restore.hasFrame) {
            out->restoreFrame = restore.frame;
            out->restoreKind = restore.frameKind;
          }
          if (restore.hasAlwaysFloatFrame) {
            out->alwaysFloatFrame = restore.alwaysFloatFrame;
            out->alwaysFloatKind = restore.alwaysFloatKind;
          }
          out->restoreSizeRule = restore.sizeRule;
          out->restoreStartsFloating = restore.startsFloating != 0;
          break;
        }
      }
    }
  });
}

// The borders MultiWM measured on `hwnd` while it was visible, if it tracks it.
static std::optional<RECT> ReadPublishedFrameMargins(HWND hwnd) {
  std::optional<RECT> margins;
  ReadCurrentBody([&](const CompanionAbi::SnapshotBody& body) {
    const auto* window = FindTrackedWindow(body, hwnd);
    if (window && window->processId == GetCurrentProcessId() && window->marginsDpi) margins = window->frameMargins;
  });
  return margins;
}

// MultiWM's rules, or nullptr when there is no usable snapshot.
static std::shared_ptr<const std::vector<CompanionAbi::SnapshotRule>> ReadRules(bool* complete = nullptr) {
  std::shared_ptr<const std::vector<CompanionAbi::SnapshotRule>> rules;
  ReadCurrentBody([&](const CompanionAbi::SnapshotBody& body) {
    rules = g_reader.rules;
    if (complete) *complete = (body.flags & CompanionAbi::kFlagRulesComplete) != 0;
  });
  return rules;
}

// What MultiWM's snapshot says about one window: its tracked entry (zero when
// untracked) and whether it has a restore entry. When MultiWM processes a
// window's show, this changes: an unknown window becomes tracked, a hidden
// member loses its restore entry, an arriving one gets its new desktop or
// monitor, an overflowed one becomes floating. Unrelated republishes don't.
// The floating-arrival data at the entry's end isn't compared: MultiWM updates
// it as it learns the app's frame, without having processed the show.
struct WindowFacts {
  CompanionAbi::TrackedWindowHint entry{};
  bool restoreEntry = false;
  // Settings, not about the window: not compared.
  uint16_t holdMs = 0;     // SnapshotBody::holdMs.
  bool automatic = false;  // kFlagAutomaticMode: MultiWM takes in new windows.

  bool operator==(const WindowFacts& other) const {
    return restoreEntry == other.restoreEntry &&
           std::memcmp(&entry, &other.entry, offsetof(CompanionAbi::TrackedWindowHint, floatingFrame)) == 0;
  }
};

// Fills `*out` for `hwnd`. Returns false when there is no usable snapshot.
static bool ReadWindowFacts(HWND hwnd, WindowFacts* out) {
  return ReadCurrentBody([&](const CompanionAbi::SnapshotBody& body) {
    *out = {};
    out->holdMs = body.holdMs;
    out->automatic = (body.flags & CompanionAbi::kFlagAutomaticMode) != 0;
    if (const auto* window = FindTrackedWindow(body, hwnd)) out->entry = *window;
    const uint32_t windowValue = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(hwnd));
    const uint32_t restoreCount = std::min(body.restoreWindowCount, CompanionAbi::kMaxRestoreWindows);
    for (uint32_t i = 0; i < restoreCount && !out->restoreEntry; ++i) {
      out->restoreEntry = body.restoreWindows[i].hwnd == windowValue;
    }
  });
}

// Unmaps the section. After this, ReadHintInputs always fails. Mod unload.
static void CloseSnapshotReader() {
  AcquireSRWLockExclusive(&g_reader.lock);
  g_reader.unloading = true;
  if (g_reader.view) UnmapViewOfFile(g_reader.view);
  g_reader.view = nullptr;
  if (g_reader.section) CloseHandle(g_reader.section);
  g_reader.section = nullptr;
  g_reader.body.reset();
  g_reader.bodyCurrent = false;
  g_reader.rules.reset();
  ReleaseSRWLockExclusive(&g_reader.lock);
}

}  // namespace Companion
