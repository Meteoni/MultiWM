#include "../src/multiwm/multiwm.cpp"
#include <cstdio>
#include <future>
#include <random>
#include <thread>

// A window rule match group for the Static windows these tests create.
static RuleMatchGroup StaticClassGroup() {
  RuleMatchGroup group;
  group.windowClass.values = {L"Static"};
  return group;
}

// Conformance tests drive lease timing directly (friend of PendingProofs).
namespace Placement {
struct PendingProofsTestAccess {
  static auto& Leases() { return g_pendingProofs.leases_; }
  static auto& AdmissionRecoveries() { return g_pendingProofs.recoveries_; }
};
}  // namespace Placement
static auto& TestLeases() { return Placement::PendingProofsTestAccess::Leases(); }

using Placement::IsArrangeDue;

// The lease clock (Placement::g_leaseClock) in tests: Windows' clock plus the
// time tests have moved it forward by, so it never runs backwards.
static ULONGLONG g_leaseClockAddedMs = 0;

// Moves the lease clock forward to `tickMs`, as waiting until then would.
static void AdvanceLeaseClockTo(ULONGLONG tickMs) {
  Placement::g_leaseClock = [] { return GetTickCount64() + g_leaseClockAddedMs; };
  const ULONGLONG now = Placement::g_leaseClock();
  if (tickMs > now) g_leaseClockAddedMs += tickMs - now;
}

// The test windows are this thread's: a message check keeps Windows from
// calling them hung, which lease repairs skip.
static void CheckTestThreadMessages() {
  MSG pending;
  PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE);
}

// Waits, on the lease clock, until `hwnd`'s lease may repair it (its retry is
// due, or the repair interval has passed since the last one), then handles the
// window's location as the app's next move would prompt.
static void RunLeaseRepair(HWND hwnd) {
  const auto it = TestLeases().find(hwnd);
  if (it == TestLeases().end()) return;
  const Placement::ConformanceLease& lease = it->second;
  AdvanceLeaseClockTo(std::max(lease.repairDueTickMs, lease.lastRepairTickMs + g_settings.conformanceRepairIntervalMs));
  CheckTestThreadMessages();
  Placement::HandleTiledWindowLocationChange(hwnd);
}

// Waits, on the lease clock, until `hwnd`'s lease expires, then runs the lease
// timer as Windows would.
static void RunLeaseDeadline(HWND hwnd) {
  const auto it = TestLeases().find(hwnd);
  if (it == TestLeases().end()) return;
  AdvanceLeaseClockTo(it->second.expiresAtTickMs);
  CheckTestThreadMessages();
  Placement::ProcessConformanceTimer();
}
static auto& TestAdmissionRecoveries() {
  return Placement::PendingProofsTestAccess::AdmissionRecoveries();
}

struct TestDesktop final : Platform::VirtualDesktop::IVirtualDesktop {
  GUID id{};
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE IsViewVisible(IUnknown*, BOOL*) override { return E_NOTIMPL; }
  HRESULT STDMETHODCALLTYPE GetId(GUID* result) override { *result = id; return S_OK; }
};
struct TestManager final : Platform::VirtualDesktop::IVirtualDesktopManagerInternal {
  TestDesktop desktop;
  GUID nextDesktop{};
  unsigned currentQueries = 0;
  unsigned switchAfter = UINT_MAX;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  virtual HRESULT STDMETHODCALLTYPE Reserved3() { return E_NOTIMPL; }
  virtual HRESULT STDMETHODCALLTYPE Reserved4() { return E_NOTIMPL; }
  virtual HRESULT STDMETHODCALLTYPE Reserved5() { return E_NOTIMPL; }
  virtual HRESULT STDMETHODCALLTYPE Current(Platform::VirtualDesktop::IVirtualDesktop** result) {
    if (++currentQueries > switchAfter) desktop.id = nextDesktop;
    *result = &desktop;
    return S_OK;
  }
  // Slot kDesktopsSlot. Succeeds without a list: a failure would connect to the real shell.
  static constexpr int kDesktopsSlot = 7;
  virtual HRESULT STDMETHODCALLTYPE Desktops(IObjectArray** result) {
    *result = nullptr;
    return S_OK;
  }
};
struct TestWindowDesktops final : IVirtualDesktopManager {
  GUID desktop{};
  std::unordered_map<HWND, GUID> windowDesktops;
  bool fail = false;
  unsigned queries = 0;
  unsigned onCurrentQueries = 0;
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE IsWindowOnCurrentVirtualDesktop(HWND, BOOL* current) override {
    ++onCurrentQueries;
    *current = TRUE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE GetWindowDesktopId(HWND hwnd, GUID* result) override {
    ++queries;
    if (fail) return E_FAIL;
    const auto window = windowDesktops.find(hwnd);
    *result = window == windowDesktops.end() ? desktop : window->second;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE MoveWindowToDesktop(HWND, REFGUID) override { return E_NOTIMPL; }
};

static void RunDesktopReconciliationTests() {
  int checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  TestWindowDesktops windows;
  TestManager manager;
  g_vd.initialized = true;
  g_vd.desktopManager = &windows;
  g_vd.managerInternal = &manager;
  g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::AfterFocused;
  DesktopMonitorKey source;
  source.desktopId.Data1 = 0xFF00065C;
  source.monitor.deviceId = L"TEST_MONITOR";
  DesktopMonitorKey target = source;
  target.desktopId.Data1 = 0x3E3FD57C;
  const std::vector<HWND> snapshot{reinterpret_cast<HWND>(1), reinterpret_cast<HWND>(2), reinterpret_cast<HWND>(3)};
  const std::vector<HWND> reordered{snapshot[2], snapshot[0], snapshot[1]};
  const RECT area{0, 0, 1000, 1000};
  for (TileLayout layout : {TileLayout::Dwindle, TileLayout::Columns, TileLayout::Rows,
                            TileLayout::MasterStack, TileLayout::MasterStackH}) {
    for (ManagementMode mode : {ManagementMode::Automatic, ManagementMode::Manual}) {
      g_wm.managementMode = mode;
      Workspace original;
      original.SetLayout(layout);
      for (HWND hwnd : snapshot) {
        WindowRecord record;
        record.hwnd = hwnd;
        record.pid = 123;
        record.canMove = false; // No real window positioning in this test.
        check(original.AdmitTiled(record), "seed original window");
      }
      std::vector<RECT> rects;
      check(Layout::BuildWorkspaceLayoutPlan(original, area, 0, &rects) == Layout::LayoutPlanStatus::Success, "plan original layout");
      MoveSizeGesture drag;
      drag.hasRects = true;
      drag.start = drag.end = rects[0];
      if (layout == TileLayout::Rows || layout == TileLayout::MasterStackH) drag.end.bottom += 100;
      else drag.end.right += 100;
      check(layout == TileLayout::Dwindle ? original.LearnDwindleResize(area, 0, 0, drag)
            : layout == TileLayout::Columns || layout == TileLayout::Rows ? original.LearnGridResize(area, 0, 0, drag)
            : original.LearnMasterStackResize(area, 0, 0, drag), "save custom ratio or weights");
      original.RememberFocusedWindow(snapshot[1]);
      check(original.Suspend(snapshot[2], SuspensionReason::Minimized), "preserve suspended slot");
      Workspace floating;
      floating.SetLayout(TileLayout::Floating);
      g_workspaces.Save(source, original);
      g_workspaces.Save(target, floating);
      windows.desktop = source.desktopId;
      windows.fail = false;
      windows.queries = 0;
      const auto migrations = Diagnostics::g_runtime.counters.workspaceMigrations;
      const std::vector<DesktopMonitorKey>& changed = g_wm.lifecycle.arrangeDue;
      g_wm.lifecycle.arrangeDue.clear();
      check(!Reconcile::ReconcileTrackedSnapshotOwnership(target, snapshot), "reject stale destination");
      Workspace after;
      check(g_workspaces.Load(source, &after) && after.HasSameLayoutStateAs(original), "preserve weights, order, focus membership and saved slots");
      check(g_workspaces.Load(target, &after) && after.RecordCount() == 0, "floating destination remains empty");
      check(windows.queries == snapshot.size() && changed.empty(), "verify ownership before each possible migration");
      check(!Reconcile::ReconcileTrackedSnapshotOwnership(source, reordered), "correction is a no-op after rejected stale snapshot");
      check(g_workspaces.Load(source, &after) && after.HasSameLayoutStateAs(original), "correction preserves custom layout");
      check(Diagnostics::g_runtime.counters.workspaceMigrations == migrations, "no out-and-back migrations");
      windows.fail = true;
      check(!Reconcile::ReconcileTrackedSnapshotOwnership(target, snapshot), "query failure preserves ownership");
      check(g_workspaces.Load(source, &after) && after.HasSameLayoutStateAs(original), "query failure preserves saved layout");
      windows.fail = false;
      windows.desktop = target.desktopId;
      check(!Reconcile::ReconcileTrackedSnapshotOwnership(source, snapshot), "reject stale source after actual move");
      check(changed.empty(), "a refused move leaves nothing to arrange");
      check(Reconcile::ReconcileTrackedSnapshotOwnership(target, snapshot), "accept verified actual desktop departure");
      check(changed == (mode == ManagementMode::Automatic ? std::vector{source, target} : std::vector{source}),
            "a departure leaves every workspace it changed due to be arranged");
      check(g_workspaces.Load(source, &after) && after.RecordCount() == 0, "actual departure removes old owner");
      check(g_workspaces.Load(target, &after) && after.RecordCount() == (mode == ManagementMode::Automatic ? 3 : 0), "Automatic migrates and Manual forgets");
      for (HWND hwnd : snapshot) Reconcile::ForgetManagedWindow(hwnd);
    }
  }

  // Exercise the complete retry path with hidden windows owned by this test.
  // Manual discovery cannot adopt or move any other process's windows.
  g_wm.managementMode = ManagementMode::Manual;
  DesktopMonitorKey liveKey;
  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  check(DesktopMonitorKey::FromHMonitor(source.desktopId, monitor, &liveKey), "resolve test monitor");
  Workspace hidden;
  hidden.SetLayout(TileLayout::Dwindle);
  std::vector<HWND> hiddenWindows;
  for (int index = 0; index < 3; ++index) {
    const HWND hwnd = CreateWindowExW(0, L"STATIC", L"MultiWM reconciliation test", WS_OVERLAPPEDWINDOW,
                                     0, 0, 300, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(hwnd != nullptr, "create hidden test window");
    hiddenWindows.push_back(hwnd);
    WindowRecord record;
    record.hwnd = hwnd;
    record.pid = GetCurrentProcessId();
    record.canMove = false;
    check(hidden.AdmitTiled(record), "seed hidden test record");
  }
  MoveSizeGesture hiddenDrag;
  hiddenDrag.start = {0, 0, 500, 1000};
  hiddenDrag.end = {0, 0, 600, 1000};
  hiddenDrag.hasRects = true;
  check(hidden.LearnDwindleResize(area, 0, 0, hiddenDrag), "save hidden test ratio");
  g_workspaces.Save(liveKey, hidden);
  Workspace expectedHidden = hidden;
  for (HWND hwnd : hiddenWindows) expectedHidden.Suspend(hwnd, SuspensionReason::Hidden);
  windows.desktop = source.desktopId;
  manager.desktop.id = source.desktopId;
  manager.nextDesktop = target.desktopId;
  manager.currentQueries = 0;
  manager.switchAfter = 1;
  g_wm.desktop.reconciled = source.desktopId;
  g_wm.desktop.state = ReconciledDesktopState::Settled;
  g_wm.lifecycle.dirtyWindows = hiddenWindows;
  Reconcile::ReconcileDeferredLifecycle();
  check(g_wm.desktop.state == ReconciledDesktopState::TransitionPending,
        "whole pass detects desktop change during enumeration");
  for (HWND hwnd : hiddenWindows) {
    check(Model::ContainsWindow(g_wm.lifecycle.dirtyWindows, hwnd), "retry retains dirty window");
  }
  check(g_wm.timers.lifecycle != 0, "whole pass schedules retry");
  check(IsArrangeDue(liveKey),
        "retry retains arrangement for participation changes");
  Workspace retried;
  check(g_workspaces.Load(liveKey, &retried) && retried.HasSameLayoutStateAs(expectedHidden),
        "retry preserves logical slots and weights while updating physical suspension");

  // Desktop transitions can hide a window while old placement work is pending.
  // Neither lease expiry nor a late location event may float it or lose its slot.
  Placement::ConformanceLease hiddenLease;
  hiddenLease.generation = 42;
  hiddenLease.expiresAtTickMs = Placement::g_leaseClock() + 3000;
  hiddenLease.expectedRect = {0, 0, 500, 1000};
  Placement::FinalizeExpiredConformanceLease(hiddenWindows.front(), hiddenLease);
  check(g_workspaces.Load(liveKey, &retried) && retried.HasSameLayoutStateAs(expectedHidden),
        "lease expiry preserves hidden members and saved slots");
  TestLeases()[hiddenWindows.front()] = hiddenLease;
  CheckTestThreadMessages();
  check(!Placement::HandleTiledWindowLocationChange(hiddenWindows.front()), "hidden location event is ineligible for repair");
  check(!TestLeases().count(hiddenWindows.front()), "hidden location event cancels stale placement work");
  check(g_workspaces.Load(liveKey, &retried) && retried.HasSameLayoutStateAs(expectedHidden),
        "late location event preserves hidden members and saved slots");
  for (HWND hwnd : hiddenWindows) {
    Reconcile::ForgetManagedWindow(hwnd);
    DestroyWindow(hwnd);
  }
  KillTimer(nullptr, g_wm.timers.lifecycle);
  g_wm.timers.lifecycle = 0;
  g_wm.lifecycle.dirtyWindows.clear();
  g_wm.lifecycle.arrangeDue.clear();
  manager.switchAfter = UINT_MAX;

  manager.desktop.id = source.desktopId;
  g_wm.desktop.state = ReconciledDesktopState::Settled;
  check(Reconcile::ValidateSnapshotDesktop(source.desktopId), "stable snapshot accepted");
  check(g_wm.timers.lifecycle == 0, "stable snapshot does not poll");
  manager.desktop.id = target.desktopId;
  check(!Reconcile::ValidateSnapshotDesktop(source.desktopId), "desktop switch invalidates snapshot");
  check(g_wm.desktop.state == ReconciledDesktopState::TransitionPending && g_wm.timers.lifecycle != 0, "switch schedules settled retry");
  KillTimer(nullptr, g_wm.timers.lifecycle);
  g_wm.timers.lifecycle = 0;
  g_vd.managerInternal = nullptr;
  check(!Reconcile::ValidateSnapshotDesktop(source.desktopId), "missing current desktop invalidates snapshot");
  check(g_wm.timers.lifecycle != 0 && g_wm.lifecycle.retryAfterPlatformRecovery, "unavailable desktop retains recovery path");
  KillTimer(nullptr, g_wm.timers.lifecycle);
  KillTimer(nullptr, g_wm.timers.maintenance);
  g_wm.timers.lifecycle = g_wm.timers.maintenance = 0;
  g_vd.desktopManager = nullptr;
  g_vd.initialized = false;

  // Both switch paths decide "was this a switch" by one rule.
  {
    const HWND leased = reinterpret_cast<HWND>(static_cast<uintptr_t>(0x5e11));
    auto observe = [&](const GUID& desktop, bool notified) {
      g_wm.desktop.pendingSwitchToasts = false;
      TestLeases()[leased] = Placement::ConformanceLease{};
      return Reconcile::ObserveCurrentDesktop(desktop, notified);
    };
    auto sideEffects = [&](bool expected) {
      return g_wm.desktop.pendingSwitchToasts == expected && TestLeases().count(leased) == (expected ? 0u : 1u) &&
             g_wm.desktop.state == ReconciledDesktopState::Settled;
    };
    RuntimeLifecycle::ForgetReconciledDesktop();
    RuntimeLifecycle::MarkDesktopTransitionPending();
    check(g_wm.desktop.state == ReconciledDesktopState::Unknown, "nothing goes stale before a first observation");
    check(!observe(source.desktopId, false) && sideEffects(false), "a settled pass's first observation is no switch");
    RuntimeLifecycle::ForgetReconciledDesktop();
    check(observe(source.desktopId, true) && sideEffects(true), "a native notification's first observation is a switch");
    check(!observe(source.desktopId, true) && sideEffects(false), "a duplicate notification is no switch");
    RuntimeLifecycle::MarkDesktopTransitionPending();
    check(g_wm.desktop.state == ReconciledDesktopState::TransitionPending, "a possible switch makes the desktop stale");
    check(!observe(source.desktopId, false) && sideEffects(false), "a settled pass on the same desktop is no switch");
    check(observe(target.desktopId, false) && sideEffects(true) &&
              IsEqualGUID(g_wm.desktop.reconciled, target.desktopId),
          "a settled pass on another desktop is a switch");
    check(observe(source.desktopId, true) && sideEffects(true), "a notification of another desktop is a switch");
    TestLeases().clear();
    g_wm.desktop.pendingSwitchToasts = false;
    RuntimeLifecycle::ForgetReconciledDesktop();
  }
  std::printf("Passed %d desktop reconciliation checks.\n", checks);
}

// Test callbacks run on the WM thread; app and ghost windows need a
// different owner thread with a message pump.
class WinEventTestThread {
 public:
  explicit WinEventTestThread(std::function<void()> createWindows) {
    std::promise<DWORD> ready;
    auto threadId = ready.get_future();
    thread_ = std::thread([create = std::move(createWindows), ready = std::move(ready)]() mutable {
      MSG message{};
      PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
      create();
      ready.set_value(GetCurrentThreadId());
      while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    });
    threadId_ = threadId.get();
  }

  ~WinEventTestThread() {
    PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    thread_.join();
  }

 private:
  DWORD threadId_ = 0;
  std::thread thread_;
};

// WinEventProc must only observe and post. These checks pin which events reach
// the WM thread, as which message, and which per-window bookkeeping is cleared.
// Uses hidden windows owned by this test; no hooks are installed.
static void RunWinEventRoutingTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  struct Posted { UINT message; WPARAM wParam; LPARAM lParam; };
  auto drain = [] {
    std::vector<Posted> posted;
    MSG msg{};
    while (PeekMessageW(&msg, reinterpret_cast<HWND>(-1), WM_APP, WM_APP + 64, PM_REMOVE)) {
      posted.push_back({msg.message, msg.wParam, msg.lParam});
    }
    return posted;
  };
  auto postedOnly = [&](UINT message, WPARAM wParam, LPARAM lParam) {
    const auto posted = drain();
    return posted.size() == 1 && posted[0].message == message &&
        posted[0].wParam == wParam && posted[0].lParam == lParam;
  };
  auto windowEvent = [&](DWORD event, HWND hwnd) {
    return postedOnly(WM_APP_WINDOW_EVENT, static_cast<WPARAM>(event), reinterpret_cast<LPARAM>(hwnd));
  };
  auto send = [](DWORD event, HWND hwnd, LONG idObject = OBJID_WINDOW) {
    Platform::WindowEvents::WinEventProc(nullptr, event, hwnd, idObject, CHILDID_SELF, 0, 0);
  };
  auto makeWindow = [](DWORD style, HWND parent) {
    return CreateWindowExW(0, L"STATIC", L"MultiWM WinEvent test", style, 0, 0, 300, 300,
                           parent, nullptr, GetModuleHandleW(nullptr), nullptr);
  };

  const DWORD previousThread = g_wm.threadId.exchange(GetCurrentThreadId(), std::memory_order_acq_rel);
  drain();
  const HWND ownWindow = CreateWindowExW(
      WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, L"STATIC", L"",
      WS_POPUP, 0, 0, 300, 300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  check(ownWindow != nullptr, "create an own drag-preview window");
  send(EVENT_OBJECT_SHOW, ownWindow);
  send(EVENT_OBJECT_LOCATIONCHANGE, ownWindow);
  send(EVENT_SYSTEM_FOREGROUND, ownWindow);
  check(g_wm.lifecycle.dirtyWindows.empty() && !g_wm.timers.lifecycle && drain().empty(),
        "own preview events queue no lifecycle pass or foreground message");
  DestroyWindow(ownWindow);

  HWND tracked = nullptr, untracked = nullptr, child = nullptr;
  WinEventTestThread appThread([&] {
    tracked = makeWindow(WS_OVERLAPPEDWINDOW, nullptr);
    untracked = makeWindow(WS_OVERLAPPEDWINDOW, nullptr);
    child = makeWindow(WS_CHILD, untracked);
  });
  check(tracked && untracked && child, "create WinEvent test windows on another thread");

  DesktopMonitorKey key;
  GUID desktop{};
  desktop.Data1 = 0x5EE7E57;
  check(DesktopMonitorKey::FromHMonitor(desktop, MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &key),
        "resolve WinEvent test monitor");
  Workspace workspace;
  WindowRecord record;
  record.hwnd = tracked;
  record.pid = GetCurrentProcessId();
  record.canMove = false;
  check(workspace.AdmitTiled(record), "seed tracked WinEvent window");
  g_workspaces.Save(key, workspace);

  // Filtering before any window-specific work.
  send(EVENT_OBJECT_FOCUS, tracked);
  check(drain().empty(), "unsubscribed event is ignored");
  send(EVENT_SYSTEM_FOREGROUND, untracked);
  check(postedOnly(WM_APP_FOREGROUND_CHANGED, reinterpret_cast<WPARAM>(untracked), 0),
        "foreground change is forwarded for any window");
  send(EVENT_OBJECT_LOCATIONCHANGE, tracked, OBJID_CLIENT);
  check(drain().empty(), "non-window object event is ignored");

  // Untracked windows: only discovery prompts on top-level windows get through.
  g_wm.managementMode = ManagementMode::Manual;
  g_wm.routing.ready = false;
  send(EVENT_OBJECT_SHOW, untracked);
  check(windowEvent(EVENT_OBJECT_SHOW, untracked), "untracked show prompts discovery");
  send(EVENT_OBJECT_SHOW, child);
  check(drain().empty(), "child window show is ignored");
  send(EVENT_SYSTEM_MOVESIZEEND, untracked);
  check(drain().empty(), "Manual untracked drag end is not a discovery prompt");
  g_wm.managementMode = ManagementMode::Automatic;
  send(EVENT_SYSTEM_MOVESIZEEND, untracked);
  check(windowEvent(EVENT_OBJECT_SHOW, untracked), "Automatic untracked drag end prompts discovery as SHOW");
  check(!Gestures::g_moveSize.endRects.count(untracked), "untracked drag records no gesture samples");
  send(EVENT_OBJECT_LOCATIONCHANGE, untracked);
  check(drain().empty(), "untracked restored-window location change is ignored");

  // The window in front going away, managed or not.
  const HWND savedFront = std::exchange(g_wm.front, untracked);
  send(EVENT_OBJECT_HIDE, untracked);
  check(postedOnly(WM_APP_FOCUSED_WINDOW_GONE, 0, 0), "the window in front hiding asks what's in front");
  send(EVENT_OBJECT_CLOAKED, untracked);
  check(postedOnly(WM_APP_FOCUSED_WINDOW_GONE, 0, 0), "the window in front cloaking asks what's in front");
  send(EVENT_SYSTEM_MINIMIZESTART, untracked);
  check(std::ranges::count(drain(), WM_APP_FOCUSED_WINDOW_GONE, &Posted::message) == 1,
        "the window in front minimizing asks what's in front, as well as prompting discovery");
  send(EVENT_OBJECT_HIDE, child);
  check(drain().empty(), "another window hiding doesn't");
  g_wm.front = nullptr;
  send(EVENT_OBJECT_CLOAKED, untracked);
  check(drain().empty(), "nor does any window when none is in front");

  // The task switcher cloaking or uncloaking reads the kept keys again.
  WNDCLASSW switcherClass{};
  switcherClass.lpfnWndProc = DefWindowProcW;
  switcherClass.hInstance = GetModuleHandleW(nullptr);
  switcherClass.lpszClassName = L"XamlExplorerHostIslandWindow";
  check(RegisterClassW(&switcherClass) != 0, "register a stand-in task switcher class");
  {
    HWND switcher = nullptr;  // On its own thread, so it isn't MultiWM's own window.
    WinEventTestThread switcherThread([&] {
      switcher = CreateWindowExW(0, switcherClass.lpszClassName, L"Task Switching", WS_POPUP, 0, 0, 0, 0, nullptr,
                                 nullptr, switcherClass.hInstance, nullptr);
    });
    send(EVENT_OBJECT_CLOAKED, switcher);
    check(postedOnly(WM_APP_TASK_SWITCHER_CHANGED, 0, 0), "the task switcher cloaking reads the kept keys again");
    send(EVENT_OBJECT_UNCLOAKED, switcher);
    check(std::ranges::count(drain(), WM_APP_TASK_SWITCHER_CHANGED, &Posted::message) == 1,
          "and so does its uncloaking");
    send(EVENT_OBJECT_HIDE, switcher);
    check(drain().empty(), "its hiding doesn't: it cloaks after");
  }
  UnregisterClassW(switcherClass.lpszClassName, switcherClass.hInstance);

  // Initial-placement routing state for untracked windows.
  g_wm.routing.ready = true;
  g_wm.windows[untracked].route.emplace();
  send(EVENT_OBJECT_LOCATIONCHANGE, untracked);
  check(windowEvent(EVENT_OBJECT_LOCATIONCHANGE, untracked), "location change of a routed window is forwarded");
  send(EVENT_SYSTEM_MOVESIZESTART, untracked);
  check(drain().empty(), "untracked drag start posts nothing");
  check(!g_wm.Window(untracked).route && g_wm.Window(untracked).routeEvaluated,
        "user drag cancels initial routing");
  send(EVENT_OBJECT_DESTROY, untracked);
  check(windowEvent(EVENT_OBJECT_DESTROY, untracked), "destroy of a routing-known window is forwarded");
  check(!g_wm.windows.contains(untracked), "destroy retires routing bookkeeping");
  send(EVENT_OBJECT_DESTROY, untracked);
  check(drain().empty(), "destroy of an unknown window is ignored");
  g_wm.front = untracked;
  const HWND savedFocused = std::exchange(g_wm.borders.focused, untracked);
  send(EVENT_OBJECT_DESTROY, untracked);
  check(postedOnly(WM_APP_FOCUSED_WINDOW_GONE, 0, 0) && !g_wm.front && !g_wm.borders.focused,
        "the window in front's destroy forgets it and asks what's in front");
  g_wm.front = savedFront;
  g_wm.borders.focused = savedFocused;

  // Tracked windows.
  send(EVENT_OBJECT_LOCATIONCHANGE, tracked);
  check(windowEvent(EVENT_OBJECT_LOCATIONCHANGE, tracked), "tiled window location change is forwarded");
  TestLeases()[tracked] = Placement::ConformanceLease{};
  g_wm.overflow.queue.push_back({tracked});
  const auto savedDragAction = std::exchange(g_settings.mouseMoveBehavior, MouseMoveBehavior::Swap);
  send(EVENT_SYSTEM_MOVESIZESTART, tracked);
  check(postedOnly(WM_APP_MOVE_SIZE_START, reinterpret_cast<WPARAM>(tracked), reinterpret_cast<LPARAM>(tracked)),
        "tracked drag start asks for the preview when dragging swaps");
  g_settings.mouseMoveBehavior = MouseMoveBehavior::Float;
  send(EVENT_SYSTEM_MOVESIZESTART, tracked);
  check(drain().empty(), "tracked drag start posts nothing when dragging floats");
  g_settings.mouseMoveBehavior = savedDragAction;
  check(!TestLeases().count(tracked), "drag start cancels the conformance lease");
  check(!g_wm.HasPendingOverflow(tracked), "drag start cancels queued overflow");
  check(Gestures::g_moveSize.startRects.count(tracked) == 1, "drag start records the start frame");
  send(EVENT_SYSTEM_MOVESIZEEND, tracked);
  check(postedOnly(WM_APP_MOVE_SIZE_END, reinterpret_cast<WPARAM>(tracked), 0), "drag end posts MOVE_SIZE_END");
  check(Gestures::g_moveSize.endRects.count(tracked) == 1, "drag end records the end frame");
  g_wm.desktop.state = ReconciledDesktopState::Settled;
  send(EVENT_OBJECT_CLOAKED, tracked);
  check(windowEvent(EVENT_OBJECT_CLOAKED, tracked), "cloak is forwarded");
  check(g_wm.desktop.state == ReconciledDesktopState::TransitionPending, "cloak marks a possible desktop switch");
  send(EVENT_OBJECT_HIDE, tracked);
  check(windowEvent(EVENT_OBJECT_HIDE, tracked), "tracked hide is forwarded");
  g_wm.overflow.follow.hwnd = tracked;
  send(EVENT_OBJECT_DESTROY, tracked);
  check(windowEvent(EVENT_OBJECT_DESTROY, tracked), "tracked destroy is forwarded");
  check(!g_wm.overflow.follow.hwnd, "destroy cancels a pending desktop follow");

  Reconcile::ForgetManagedWindow(tracked);
  drain();
  g_wm.windows.clear();
  g_wm.routing.ready = false;
  g_wm.desktop.state = ReconciledDesktopState::Unknown;
  g_wm.threadId.store(previousThread, std::memory_order_release);
  std::printf("Passed %u WinEvent routing checks.\n", checks);
}

// Characterizes Placement::HandleTiledWindowLocationChange: when a tiled window
// reports a new position, does MultiWM ignore it, open a conformance lease,
// defer, reinforce the tile, or reject the observation?
//
// Uses one real window that is visible to the API but invisible to the user:
// fully transparent, click-through, never activated, and a tool window (which
// MultiWM itself never manages, so a live MultiWM instance ignores it too).
static void RunConformanceLocationTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  uint64_t digest = 1469598103934665603ull;
  auto mix = [&](uint64_t value) { digest ^= value; digest *= 1099511628211ull; };
  auto mixRect = [&](const RECT& r) {
    mix(static_cast<uint32_t>(r.left)); mix(static_cast<uint32_t>(r.top));
    mix(static_cast<uint32_t>(r.right)); mix(static_cast<uint32_t>(r.bottom));
  };

  // MultiWM runs per-monitor DPI aware; without this, a scaled display makes
  // window rectangles (logical) and DWM frames (physical) disagree.
  const DPI_AWARENESS_CONTEXT previousDpiContext =
      SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  TestWindowDesktops windows;
  TestManager manager;
  GUID desktop{};
  desktop.Data1 = 0xC0F0A11;
  windows.desktop = desktop;
  manager.desktop.id = desktop;
  g_vd.initialized = true;
  g_vd.desktopManager = &windows;
  g_vd.managerInternal = &manager;
  g_wm.desktop.reconciled = desktop;
  g_wm.desktop.state = ReconciledDesktopState::Settled;
  g_wm.managementMode = ManagementMode::Manual;

  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  DesktopMonitorKey key;
  check(DesktopMonitorKey::FromHMonitor(desktop, monitor, &key), "resolve conformance test monitor");
  const HWND hwnd = CreateWindowExW(
      WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
      L"STATIC", L"MultiWM conformance test", WS_POPUP, 0, 0, 300, 300,
      nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  check(hwnd != nullptr, "create transparent test window");
  SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  const HWND neighbour = reinterpret_cast<HWND>(0x7100004);

  auto seed = [&](TileLayout layout, DWORD pid) {
    Workspace workspace;
    workspace.SetLayout(layout);
    for (HWND member : {hwnd, neighbour}) {
      WindowRecord record;
      record.hwnd = member;
      record.pid = member == hwnd ? pid : 4242;
      record.canMove = true;
      workspace.AdmitTiled(record);
      workspace.MarkSettled(member);
    }
    g_workspaces.Save(key, workspace);
    return workspace;
  };
  auto authoritativeRect = [&] {
    Workspace workspace;
    RECT rect{};
    check(g_workspaces.Load(key, &workspace) &&
          Placement::GetCurrentAuthoritativeTiledRect(key, workspace, hwnd, &rect),
          "plan authoritative tile");
    return rect;
  };
  auto moveTo = [&](const RECT& r) {
    SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
  };
  auto offset = [](RECT r, LONG dx) { r.left += dx; r.right += dx; return r; };
  auto currentFrame = [&] {
    RECT frame{};
    Platform::Windows::GetWindowFrameRect(hwnd, &frame);
    return frame;
  };
  auto leaseOf = [&]() -> const Placement::ConformanceLease* {
    auto it = TestLeases().find(hwnd);
    return it == TestLeases().end() ? nullptr : &it->second;
  };
  // One step: optional setup, call the handler, record the observable outcome.
  auto step = [&](const char* name) {
    const bool handled = Placement::HandleTiledWindowLocationChange(hwnd);
    const Placement::ConformanceLease* lease = leaseOf();
    RECT frame{};
    Platform::Windows::GetWindowFrameRect(hwnd, &frame);
    Workspace workspace;
    const bool loaded = g_workspaces.Load(key, &workspace);
    const WindowRecord* record = loaded ? workspace.Find(hwnd) : nullptr;
    mix(std::hash<std::string>{}(name));
    mix(handled ? 1 : 0);
    mix(lease ? 1 : 0);
    if (lease) {
      mixRect(lease->expectedRect);
      mix(lease->attempts);
      mix(lease->repairDueTickMs ? 1 : 0);
      mix(lease->lastRepairTickMs ? 1 : 0);
    }
    mixRect(frame);
    mix(record ? static_cast<uint64_t>(record->state) + 1 : 0);
    mix(loaded ? static_cast<uint64_t>(workspace.Layout()) : 99);
    return handled;
  };
  auto resetLease = [&] {
    TestLeases().clear();
    if (g_wm.timers.conformance) KillTimer(nullptr, g_wm.timers.conformance);
    g_wm.timers.conformance = 0;
  };

  const DWORD pid = GetCurrentProcessId();
  seed(TileLayout::Columns, pid);
  const RECT tile = authoritativeRect();
  check(Layout::RectWidth(tile) > 0 && Layout::RectHeight(tile) > 0, "tile has an area");

  // 1. Already on its tile: just our own placement echo.
  moveTo(tile);
  check(step("on tile") && !leaseOf(), "window on its tile needs no lease");

  // 2. Drifted off the tile: open a lease aimed at the tile.
  moveTo(offset(tile, 37));
  check(step("drift opens lease"), "drift is handled");
  check(leaseOf() && Layout::RectsNear(leaseOf()->expectedRect, tile), "drift opens a lease for the tile");

  // 3. Repair already scheduled: wait for it.
  check(step("repair scheduled"), "scheduled repair defers");

  // 4. Repair due now. The window reports its size limits for the first time,
  // so the workspace is planned again, which places it on its tile under a
  // new lease rather than repairing the old one.
  const uint64_t firstLease = TestLeases()[hwnd].generation;
  AdvanceLeaseClockTo(TestLeases()[hwnd].repairDueTickMs);
  check(step("repair due"), "due repair is handled");
  const RECT replanned = authoritativeRect();
  check(leaseOf() && leaseOf()->generation != firstLease && leaseOf()->attempts == 0 &&
            Layout::RectsNear(currentFrame(), replanned),
        "new size limits plan again, and its new tile is placed under a new lease");

  // 4b. Off its tile again, with its limits known: a repair puts it back.
  moveTo(offset(replanned, 37));
  check(step("repair") && leaseOf() && leaseOf()->attempts == 1 &&
            Layout::RectsNear(currentFrame(), replanned),
        "a snap-back is repaired, and the attempt counted");

  // 5. Just repaired: rate-limited into one deferred re-check.
  moveTo(offset(replanned, 51));
  step("rate limited");
  check(leaseOf() && leaseOf()->attempts == 1 && leaseOf()->repairDueTickMs &&
            !Layout::RectsNear(currentFrame(), replanned),
        "a snap-back right after a repair waits for one deferred re-check");

  // 6. Lease aimed at an old tile: replaced by one for the current tile.
  if (TestLeases().count(hwnd)) {
    TestLeases()[hwnd].expectedRect = offset(tile, 400);
  }
  step("stale target replaced");

  // 7. Lease already past its deadline: leave it to the expiry timer.
  if (TestLeases().count(hwnd)) AdvanceLeaseClockTo(TestLeases()[hwnd].expiresAtTickMs);
  check(step("expired lease"), "expired lease is left to the timer");
  resetLease();

  // 8-10. Ineligible observations are rejected and cancel any lease.
  Placement::BeginConformanceLease(hwnd, tile);
  seed(TileLayout::Floating, pid);
  check(!step("floating layout"), "floating layout rejects the observation");
  resetLease();
  Placement::BeginConformanceLease(hwnd, tile);
  seed(TileLayout::Columns, pid + 1);
  check(!step("pid mismatch"), "reused HWND (pid mismatch) rejects the observation");
  check(!leaseOf(), "rejection cancels the lease");
  resetLease();
  seed(TileLayout::Columns, pid);
  ShowWindow(hwnd, SW_HIDE);
  Placement::BeginConformanceLease(hwnd, tile);
  check(!step("hidden"), "hidden window rejects the observation");
  check(!leaseOf(), "hidden window cancels the lease");
  resetLease();

  Reconcile::ForgetManagedWindow(hwnd);
  Reconcile::ForgetManagedWindow(neighbour);
  DestroyWindow(hwnd);
  g_wm.desktop.state = ReconciledDesktopState::Unknown;
  g_vd.desktopManager = nullptr;
  g_vd.managerInternal = nullptr;
  g_vd.initialized = false;
  SetThreadDpiAwarenessContext(previousDpiContext);
  // Recorded 2026-12-05, when the lease clock replaced writing lease times and
  // the rate-limited step got a real repair before it (4b).
  check(digest == 0xa26d14976d81edfeull, "conformance location trace matches recorded behavior");
  std::printf("Passed %u conformance location checks (trace digest %016llx).\n",
              checks, static_cast<unsigned long long>(digest));
}

// Counts passed checks; the first failure ends the test run.
struct CheckCounter {
  unsigned passed = 0;
  void operator()(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++passed;
  }
};

// Real windows that are invisible to the user (transparent, click-through,
// never activated, tool windows that a live MultiWM ignores) on the primary
// monitor, owned by one fake virtual desktop. Floating placement tests use it;
// everything it changes is put back when it goes out of scope.
// Size limits a test window reports from WM_GETMINMAXINFO, as an app does. A
// zero size leaves that limit at Windows' default. Physical pixels: the tests
// run per-monitor aware, and the test windows have no frame.
struct ReportedLimits {
  WNDPROC original = nullptr;
  SIZE minimum{};
  SIZE maximum{};
};
static std::unordered_map<HWND, ReportedLimits>& TestReportedLimits() {
  static std::unordered_map<HWND, ReportedLimits> limits;
  return limits;
}
static LRESULT CALLBACK ReportLimitsProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  const ReportedLimits limits = TestReportedLimits().at(hwnd);
  if (message == WM_NCDESTROY) TestReportedLimits().erase(hwnd);
  const LRESULT result = CallWindowProcW(limits.original, hwnd, message, wparam, lparam);
  if (message == WM_GETMINMAXINFO) {
    auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
    if (limits.minimum.cx) info->ptMinTrackSize = {limits.minimum.cx, limits.minimum.cy};
    if (limits.maximum.cx) info->ptMaxTrackSize = {limits.maximum.cx, limits.maximum.cy};
  }
  return result;
}
// Makes `window`, created on this thread, report `minimum` and `maximum` from now on.
static void ReportLimits(HWND window, SIZE minimum, SIZE maximum = {}) {
  ReportedLimits& limits = TestReportedLimits()[window];
  limits.minimum = minimum;
  limits.maximum = maximum;
  if (!limits.original) {
    limits.original = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ReportLimitsProc)));
  }
}

// Which of `body`'s workspaces is the primary monitor's. Every connected
// monitor has one.
static uint32_t PrimaryWorkspaceIndex(const CompanionAbi::SnapshotBody& body) {
  MONITORINFO info{sizeof(info)};
  GetMonitorInfoW(MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY), &info);
  for (uint32_t i = 0; i < body.workspaceCount; ++i) {
    if (EqualRect(&body.workspaces[i].monitorRect, &info.rcMonitor)) return i;
  }
  std::fprintf(stderr, "FAILED: the primary monitor's workspace isn't published\n");
  std::exit(1);
}

class FloatingWindowFixture {
 public:
  explicit FloatingWindowFixture(CheckCounter& check)
      : check_(check),
        previousDpi_(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)),
        savedSettings_(g_settings) {
    g_settings.conformanceLeaseMs = 3000;
    g_settings.conformanceRepairIntervalMs = 75;
    g_settings.resizeStepPercent = 5;
    GUID desktop{};
    desktop.Data1 = 0xF10A7;
    windows_.desktop = desktop;
    manager_.desktop.id = desktop;
    g_vd.initialized = true;
    g_vd.desktopManager = &windows_;
    g_vd.managerInternal = &manager_;
    g_wm.desktop.reconciled = desktop;
    g_wm.desktop.state = ReconciledDesktopState::Settled;
    g_wm.managementMode = ManagementMode::Manual;
    const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    check_(DesktopMonitorKey::FromHMonitor(desktop, monitor, &key) &&
               Platform::Monitors::GetWorkspaceMetrics(monitor, &metrics),
           "resolve the test monitor");
    workArea = metrics.workArea;
    center = SharedGeometry::RectCenter(workArea);
    hwnd = CreateTestWindow(nullptr);
  }

  ~FloatingWindowFixture() {
    // Newest first: destroying an owner also destroys the windows it owns.
    for (auto it = created_.rbegin(); it != created_.rend(); ++it) {
      Reconcile::ForgetManagedWindow(*it);
      DestroyWindow(*it);
    }
    ClearLeases();
    g_settings = savedSettings_;
    g_wm.managementMode = ManagementMode::Manual;
    g_wm.desktop.state = ReconciledDesktopState::Unknown;
    g_vd.desktopManager = nullptr;
    g_vd.managerInternal = nullptr;
    g_vd.initialized = false;
    SetThreadDpiAwarenessContext(previousDpi_);
  }

  // A 400x300 test window off-center in the work area, optionally owned.
  HWND CreateTestWindow(HWND owner) {
    const HWND window = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE, L"STATIC",
        L"MultiWM floating test", WS_POPUP, workArea.left + 20, workArea.top + 20, 400, 300, owner, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    check_(window != nullptr, "create an invisible test window");
    SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    created_.push_back(window);
    return window;
  }

  // A workspace in `layout` whose only member is `hwnd`, replacing any other.
  void Seed(TileLayout layout) {
    Workspace workspace;
    workspace.SetLayout(layout);
    workspace.AdmitTiled(Record(hwnd));
    workspace.MarkSettled(hwnd);
    g_workspaces.Save(key, workspace);
  }

  static WindowRecord Record(HWND window) {
    WindowRecord record;
    record.hwnd = window;
    record.pid = GetCurrentProcessId();
    record.canMove = record.canResize = true;
    return record;
  }

  Workspace Load() {
    Workspace workspace;
    check_(g_workspaces.Load(key, &workspace), "load the test workspace");
    return workspace;
  }

  static RECT Frame(HWND window) {
    RECT rect{};
    Platform::Windows::GetWindowFrameRect(window, &rect);
    return rect;
  }

  // The app moves or resizes `window` itself.
  static void AppMove(HWND window, LONG left, LONG top, LONG width, LONG height) {
    SetWindowPos(window, nullptr, left, top, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
  }

  // MultiWM places `window` with `intent` and saves the workspace, also when the
  // placement failed (it records the result, and may leave the window waiting).
  bool Place(HWND window, Placement::FloatingPlacementIntent intent) {
    Workspace workspace = Load();
    Placement::FloatingPlacementHint hint;
    hint.intent = intent;
    const bool placed = Placement::PlaceFloatingWindowByHint(key, workspace, window, hint);
    g_workspaces.Save(key, workspace);
    return placed;
  }

  // One window-size step on a floating window; saves the workspace.
  bool Step(HWND window, int direction) {
    Workspace workspace = Load();
    if (!Placement::StepFloatingWindowSize(key, workspace, window, direction)) return false;
    g_workspaces.Save(key, workspace);
    return true;
  }

  // Where centering a window of `widthDip` x `heightDip` puts it.
  RECT Centered(LONG widthDip, LONG heightDip) const {
    return SharedGeometry::ClampToArea(
        SharedGeometry::CenteredIn(workArea, SharedGeometry::ScaleDip(widthDip, metrics.dpi),
                                   SharedGeometry::ScaleDip(heightDip, metrics.dpi)),
        workArea);
  }

  static Placement::ConformanceLease* Lease(HWND window) {
    auto it = TestLeases().find(window);
    return it == TestLeases().end() ? nullptr : &it->second;
  }

  static void ClearLeases() {
    TestLeases().clear();
    if (g_wm.timers.conformance) KillTimer(nullptr, g_wm.timers.conformance);
    g_wm.timers.conformance = 0;
  }

  // The desktop Windows reports for one window or by default (GUID_NULL: none yet).
  void SetWindowDesktop(const GUID& desktop, HWND window = nullptr) {
    if (window) windows_.windowDesktops[window] = desktop;
    else windows_.desktop = desktop;
  }

  // Switches the fake current desktop and has MultiWM observe the switch, as
  // the native notification does. No switch toasts are left queued.
  void SwitchToDesktop(const GUID& desktop) {
    manager_.desktop.id = desktop;
    Reconcile::ObserveCurrentDesktop(desktop, true);
    g_wm.desktop.pendingSwitchToasts = false;
  }

  // DWM-cloaks or uncloaks `window`, as a desktop switch does to it.
  void Cloak(HWND window, bool cloaked) {
    const BOOL value = cloaked ? TRUE : FALSE;
    check_(SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &value, sizeof(value))),
           cloaked ? "cloak the test window" : "uncloak the test window");
  }

  DesktopMonitorKey key;
  Platform::Monitors::WorkspaceMetrics metrics;
  RECT workArea{};
  POINT center{};
  HWND hwnd = nullptr;  // The first test window.

 private:
  CheckCounter& check_;
  DPI_AWARENESS_CONTEXT previousDpi_;
  SettingsState savedSettings_;
  TestWindowDesktops windows_;
  TestManager manager_;
  std::vector<HWND> created_;
};

static void RunPinnedWindowTests() {
  CheckCounter check;
  FloatingWindowFixture fixture(check);
  const HWND hwnd = fixture.hwnd;
  const HWND neighbor = fixture.CreateTestWindow(nullptr);
  const GUID windowPin{0xC2DDEA68, 0x66F2, 0x4CF9, {0x82, 0x64, 0x1B, 0xFD, 0x00, 0xFB, 0xBB, 0xAC}};
  const GUID appPin{0xBB64D5B7, 0x4DE3, 0x4AB2, {0xA8, 0x7C, 0xDB, 0x76, 0x01, 0xAE, 0xA7, 0xDC}};
  DesktopMonitorKey other = fixture.key;
  other.desktopId.Data1 = 0xF10A7001;
  const HMONITOR monitor = fixture.key.ResolveMonitor();
  const auto settle = [](const std::vector<HWND>& dirty) {
    Reconcile::ReconcileSettledKnownWindows(dirty, false);
    Placement::ArrangeDueWorkspaces();
  };

  Workspace home;
  home.SetLayout(TileLayout::Columns);
  home.AdmitTiled(FloatingWindowFixture::Record(neighbor));
  home.AdmitTiled(FloatingWindowFixture::Record(hwnd));
  std::vector<RECT> rectangles;
  check(Layout::BuildWorkspaceLayoutPlan(home, fixture.workArea, fixture.metrics.gap, &rectangles) ==
            Layout::LayoutPlanStatus::Success, "plan the home columns");
  MoveSizeGesture resize;
  resize.hasRects = true;
  resize.start = resize.end = rectangles.front();
  resize.end.right += 40;
  check(home.LearnGridResize(fixture.workArea, fixture.metrics.gap, 0, resize),
        "give the columns unequal weights");
  g_workspaces.Save(fixture.key, home);
  Placement::ArrangeWorkspace(fixture.key);
  const RECT narrowFrame = FloatingWindowFixture::Frame(neighbor);
  check(Commands::LoadForegroundWorkspace(hwnd).has_value(), "the command can load the home workspace before pinning");

  fixture.SetWindowDesktop(windowPin, hwnd);
  DesktopMonitorKey markerKey = fixture.key;
  markerKey.desktopId = windowPin;
  check(!Commands::LoadForegroundWorkspace(hwnd) &&
            !Reconcile::MigrateManagedWindow(hwnd, markerKey) &&
            !g_workspaces.Contains(markerKey), "the window pin marker cannot be used as a workspace");

  // Exercise the Current sink through its vtable and dispatch the posted message.
  using namespace Platform::VirtualDesktop;
  const auto savedNotification = g_vd.abi.notification;
  VirtualDesktopAbiProfile profile;
  check(SelectVirtualDesktopAbiProfile(26100, 0, &profile), "select the Current notification ABI");
  g_vd.abi.notification = profile.notification;
  auto* sink = CreateVirtualDesktopNotificationObject();
  check(sink != nullptr, "create a notification sink");
  const auto& callbacks = *static_cast<const NotificationVTable<VirtualDesktopSwitchType>*>(sink->vtable);
  const auto savedThread = g_wm.threadId.exchange(GetCurrentThreadId());
  auto savedDirty = std::exchange(g_wm.lifecycle.dirtyWindows, {neighbor});
  MSG message{};
  const UINT viewMessage = WM_APP_VIEW_VIRTUAL_DESKTOP_CHANGED;
  PeekMessageW(&message, nullptr, viewMessage, viewMessage, PM_NOREMOVE);
  check(callbacks.viewChanged(sink, nullptr) == S_OK && callbacks.viewChanged(sink, nullptr) == S_OK &&
            g_wm.lifecycle.dirtyWindows == std::vector<HWND>{neighbor},
        "the COM callback only posts");
  check(PeekMessageW(&message, nullptr, viewMessage, viewMessage, PM_REMOVE) &&
            RuntimeLifecycle::DispatchWmThreadMessage(message) == WmMessageDisposition::Handled,
        "dispatch the coalesced view change on the WM thread");
  check(!PeekMessageW(&message, nullptr, viewMessage, viewMessage, PM_REMOVE) && !g_vd.viewChangeQueued,
        "the WM handler clears the queued flag and duplicate callbacks post only once");
  const auto known = g_workspaces.KnownWindows();
  check(g_wm.timers.lifecycle && g_wm.lifecycle.dirtyWindows.size() == known.size() &&
            std::ranges::all_of(known, [](HWND window) {
              return Model::ContainsWindow(g_wm.lifecycle.dirtyWindows, window);
            }), "the handler marks every known window dirty and schedules a settled pass");
  const auto dirty = std::exchange(g_wm.lifecycle.dirtyWindows, std::move(savedDirty));
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);
  g_wm.threadId.store(savedThread);
  VirtualDesktopNotification_Release(sink);
  g_vd.abi.notification = savedNotification;
  settle(dirty);

  Workspace suspended = fixture.Load();
  const WindowRecord* record = suspended.Find(hwnd);
  check(record && record->pinned && record->state == ManageState::Suspended &&
            record->suspensionReason == SuspensionReason::Pinned && suspended.LogicalIndex(hwnd) == 1 &&
            suspended.Slots() == home.Slots(), "pinning suspends the tile and saves its index and weight");
  check(suspended.TiledWindows() == std::vector<HWND>{neighbor} &&
            Layout::RectWidth(FloatingWindowFixture::Frame(neighbor)) > Layout::RectWidth(narrowFrame),
        "the remaining tile closes the gap");
  const RECT pinFrame = FloatingWindowFixture::Frame(hwnd);
  const POINT pinCenter{(pinFrame.left + pinFrame.right) / 2, (pinFrame.top + pinFrame.bottom) / 2};
  check(!record->pendingFloatingPlacement && record->floatingFrame && EqualRect(&record->floatingFrame->rect, &pinFrame) &&
            std::abs(pinCenter.x - fixture.center.x) <= 1 && std::abs(pinCenter.y - fixture.center.y) <= 1,
        "the pin leaves its tile centered at its floating size, as Float does");
  check(!suspended.ActivateTiled(hwnd) && !suspended.Float(hwnd) && !suspended.Restore(hwnd),
        "workspace commands refuse the suspended pin");
  const auto hint = CompanionSnapshot::MakeTrackedWindowHint(*record, fixture.key.desktopId, fixture.workArea);
  auto snapshot = std::make_unique<CompanionAbi::SnapshotBody>();
  CompanionSnapshot::AppendWorkspaceHints(fixture.key.desktopId, snapshot.get());
  check(hint.treatment == CompanionAbi::WindowTreatment::Floating &&
            IsEqualGUID(hint.desktopId, GUID_NULL) && IsRectEmpty(&hint.monitorRect) &&
            snapshot->restoreWindowCount == 0,
        "the companion sees a pin as floating with no desktop or restore slot");
  check(Reconcile::RefreshOverflowTrialMembers(fixture.key, monitor, suspended) && suspended.HasRecord(hwnd),
        "an overflow trial keeps the owner's suspended pin");
  Workspace maximized = suspended;
  maximized.Suspend(hwnd, SuspensionReason::Maximized);
  check(maximized.VisibleWindowCount() == 1 &&
            Placement::CollectAutomaticLimitOccupants(fixture.key, maximized, monitor).size() == 1,
        "a pin that is also maximized reserves no space in the automatic window limit");

  SetWindowLongPtrW(hwnd, GWL_STYLE, GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_SIZEBOX);
  FloatingWindowFixture::AppMove(hwnd, fixture.workArea.left + 40, fixture.workArea.top + 40, 380, 280);
  const RECT beforeGrow = FloatingWindowFixture::Frame(hwnd);
  Commands::ResizeFocusedWindowDirectly(hwnd, 1, L"Grow window", std::nullopt);
  const RECT afterGrow = FloatingWindowFixture::Frame(hwnd);
  check(afterGrow.right - afterGrow.left > beforeGrow.right - beforeGrow.left &&
            fixture.Load().Slots() == home.Slots(),
        "grow changes a pinned window's native frame and preserves its saved tile");
  const RECT movedFrame = FloatingWindowFixture::Frame(hwnd);
  const auto placements = Diagnostics::g_runtime.counters.placementChecks;
  Commands::ApplyUserMoveSize(hwnd);
  check(Diagnostics::g_runtime.counters.placementChecks == placements &&
            g_workspaces.OwnerOf(hwnd) == fixture.key,
        "a completed drag leaves the pin's ownership and placement alone");
  g_wm.managementMode = ManagementMode::Automatic;
  fixture.SwitchToDesktop(other.desktopId);
  Reconcile::HandleVirtualDesktopChanged();
  Reconcile::ReconcileDeferredLifecycle();
  const RECT switchedFrame = FloatingWindowFixture::Frame(hwnd);
  check(Diagnostics::g_runtime.counters.placementChecks == placements &&
            EqualRect(&movedFrame, &switchedFrame),
        "switching desktops issues no placement and preserves the pin's frame");
  check(!g_workspaces.Contains(other) && g_workspaces.OwnerOf(hwnd) == fixture.key,
        "the switch creates no destination workspace or second record for the pin");

  fixture.SwitchToDesktop(fixture.key.desktopId);
  fixture.SetWindowDesktop(fixture.key.desktopId, hwnd);
  check(!Commands::LoadForegroundWorkspace(hwnd), "commands refuse a cached pin until the desktop pass clears it");
  settle({hwnd});
  const Workspace restored = fixture.Load();
  check(restored.TiledWindows() == home.TiledWindows() && restored.GridWeights() == home.GridWeights() &&
            restored.Find(hwnd) && !restored.Find(hwnd)->pinned, "unpinning at home restores the same slot and weights");
  check(restored.Find(hwnd)->floatingFrame && EqualRect(&restored.Find(hwnd)->floatingFrame->rect, &movedFrame),
        "unpinning remembers where the user left the pin as its floating frame");

  for (const ManagementMode mode : {ManagementMode::Automatic, ManagementMode::Manual}) {
    g_wm.managementMode = mode;
    g_workspaces.Save(fixture.key, home);
    fixture.SwitchToDesktop(fixture.key.desktopId);
    fixture.SetWindowDesktop(appPin, hwnd);
    settle({hwnd});
    const Workspace pinned = fixture.Load();
    check(pinned.Find(hwnd) && pinned.Find(hwnd)->pinned &&
              pinned.Find(hwnd)->suspensionReason == SuspensionReason::Pinned,
          "the app pin marker also suspends a tiled window");
    fixture.SwitchToDesktop(other.desktopId);
    fixture.SetWindowDesktop(other.desktopId, hwnd);
    check(!Reconcile::ReconcileTrackedSnapshotOwnership(other, {hwnd}) &&
              g_workspaces.OwnerOf(hwnd) == fixture.key,
          "a snapshot waits for desktop reconciliation before moving a pin that was just unpinned");
    settle({hwnd});
    Workspace destination;
    if (mode == ManagementMode::Automatic) {
      check(g_workspaces.OwnerOf(hwnd) == other &&
                g_workspaces.Load(other, &destination) && destination.IsTiled(hwnd) && !destination.Find(hwnd)->pinned,
            "Automatic unpin on another desktop migrates and tiles the window there");
      Reconcile::ForgetManagedWindow(hwnd);
    } else {
      check(!g_workspaces.IsTracked(hwnd), "Manual unpin on another desktop forgets the window");
    }
  }

  fixture.SwitchToDesktop(fixture.key.desktopId);
  Workspace floating = fixture.Load();
  check(floating.AdmitFloating(FloatingWindowFixture::Record(hwnd)), "seed a floating window");
  floating.AwaitFloatingPlacement(hwnd, Placement::FloatingPlacementHint{});
  g_workspaces.Save(fixture.key, floating);
  const RECT floatingFrame = FloatingWindowFixture::Frame(hwnd);
  fixture.SetWindowDesktop(appPin, hwnd);
  settle({hwnd});
  floating = fixture.Load();
  check(floating.Find(hwnd) && floating.Find(hwnd)->pinned &&
            floating.Find(hwnd)->state == ManageState::Floating && floating.LogicalIndex(hwnd) == Workspace::kNotFound,
        "a floating pin stays floating without a saved slot");
  fixture.SetWindowDesktop(fixture.key.desktopId, hwnd);
  settle({hwnd});
  floating = fixture.Load();
  const RECT unpinnedFrame = FloatingWindowFixture::Frame(hwnd);
  check(floating.Find(hwnd) && !floating.Find(hwnd)->pinned && floating.Find(hwnd)->state == ManageState::Floating &&
            EqualRect(&floatingFrame, &unpinnedFrame), "a floating window keeps its frame through pin and unpin");

  // A settings reload while the window is pinned: its Discovered actions wait
  // and run once it is unpinned, rather than count as run.
  WindowRule discovered;
  discovered.treatment = WindowRuleTreatment::MakeMaster;  // Does nothing to a floating window.
  discovered.events = kRuleOnDiscovered;
  discovered.runOnce = true;  // So `ran` records it for this window.
  discovered.runKey = 0xD15C;
  discovered.matchGroups = {StaticClassGroup()};
  const auto savedRules = g_settings.windowRules;
  g_settings.windowRules = {discovered};
  auto ranFor = [&] {
    const std::vector<uint64_t>& ran = g_wm.Window(hwnd).ran;
    return std::ranges::find(ran, discovered.runKey) != ran.end();
  };
  fixture.SetWindowDesktop(appPin, hwnd);
  settle({hwnd});
  g_wm.StartWindowsAfterReload();
  Reconcile::RunDiscoveredWindowRules();
  check(!ranFor() && g_wm.ruleRuns.pendingEvents.contains(hwnd),
        "a pin's Discovered actions wait after a settings reload");
  fixture.SetWindowDesktop(fixture.key.desktopId, hwnd);
  settle({hwnd});
  Reconcile::RunDiscoveredWindowRules();
  check(ranFor() && !g_wm.ruleRuns.pendingEvents.contains(hwnd), "and run once it is unpinned");
  g_settings.windowRules = savedRules;
  fixture.SetWindowDesktop(appPin, neighbor);
  settle({neighbor});
  ShowWindow(neighbor, SW_SHOWMINNOACTIVE);
  settle({neighbor});
  check(!g_workspaces.IsTracked(neighbor), "Manual minimizing forgets a pin");
  fixture.SetWindowDesktop(windowPin, hwnd);
  settle({hwnd});
  DestroyWindow(hwnd);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_DESTROY, hwnd);
  check(!g_workspaces.IsTracked(hwnd), "closing a pin leaves no record");
  std::printf("Passed %u pinned window checks.\n", check.passed);
}

// The overflow planner judges a destination by each member's cached size
// limits and probes only the windows it has no usable report for: none cached,
// cached at another DPI, or still settling into its slot. Real invisible test
// windows on a fake desktop, planned through the new-desktop path so no other
// window in the session is enumerated or probed. Nothing is placed or saved.
static void RunOverflowDestinationProbeTests() {
  CheckCounter check;
  FloatingWindowFixture fixture(check);
  const HWND cachedMember = fixture.hwnd;
  const HWND unknownMember = fixture.CreateTestWindow(nullptr);
  const HWND incomingWindow = fixture.CreateTestWindow(nullptr);
  const UINT dpi = fixture.metrics.dpi;
  auto record = [](HWND window, LONG minWidth, UINT constraintDpi, bool valid) {
    WindowRecord result = FloatingWindowFixture::Record(window);
    result.constraints.valid = valid;
    result.constraints.minWidth = minWidth;
    result.constraints.minHeight = 1;
    result.constraints.dpi = constraintDpi;
    return result;
  };
  const WindowRecord incoming = record(incomingWindow, 1, dpi, true);
  // Plans `incoming` into a Columns workspace of two members: cachedMember,
  // whose cached report says `cachedMinimum` wide at `cachedDpi` (the window
  // itself accepts any reasonable width), and unknownMember with no report.
  auto plan = [&](LONG cachedMinimum, UINT cachedDpi, bool settled, uint64_t* probes) {
    Workspace initial;
    initial.SetLayout(TileLayout::Columns);
    initial.AdmitTiled(record(cachedMember, cachedMinimum, cachedDpi, true));
    if (settled) initial.MarkSettled(cachedMember);
    initial.AdmitTiled(record(unknownMember, 1, dpi, false));
    initial.MarkSettled(unknownMember);
    const uint64_t before = Diagnostics::g_runtime.counters.constraintProbeAttempts;
    const auto destination = Reconcile::PlanOverflowDestination(
        fixture.key, incoming, FloatingWindowFixture::Frame(incomingWindow), &initial);
    *probes = Diagnostics::g_runtime.counters.constraintProbeAttempts - before;
    return destination.has_value();
  };

  uint64_t probes = 0;
  check(plan(1, dpi, true, &probes) && probes == 1,
        "a settled member's cached limits are used; only the member without a report is probed");
  check(plan(1, dpi, false, &probes) && probes == 2, "a member still settling into its slot is probed");
  check(plan(1, dpi * 2, true, &probes) && probes == 2, "a report cached at another DPI is probed");
  // A cached minimum as wide as the work area leaves no room for two more columns.
  const LONG workAreaWide = Layout::RectWidth(fixture.workArea);
  check(!plan(workAreaWide, dpi, true, &probes) && probes == 1,
        "the destination is judged by the cached minimum, not a fresh probe");
  check(plan(workAreaWide, dpi * 2, true, &probes) && probes == 2,
        "a fresh probe replaces a minimum cached at another DPI");
  std::printf("Passed %u overflow destination probe checks.\n", check.passed);
}

// Overflow and arrangement agree on which Dwindle destinations fit, including
// when the incoming window needs another insertion point. Seeded minimum sizes
// exercise the new-desktop path with real invisible windows.
static void RunOverflowDestinationFitTests() {
  CheckCounter check;
  FloatingWindowFixture fixture(check);
  g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
  std::vector<HWND> windows{fixture.hwnd};
  for (int i = 0; i < 5; ++i) windows.push_back(fixture.CreateTestWindow(nullptr));
  const HWND incomingWindow = windows.back();
  const RECT& area = fixture.workArea;
  const LONG gap = fixture.metrics.gap;
  const LONG width = Layout::RectWidth(area);
  const LONG height = Layout::RectHeight(area);
  uint32_t seed = 0x5eed1234u;
  auto next = [&](uint32_t bound) {
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % bound;
  };
  // A minimum span: none, or a share of the work area from 15% to 70%.
  auto span = [&](LONG whole) { return next(3) == 0 ? 1L : whole * static_cast<LONG>(15 + next(56)) / 100; };
  auto record = [&](HWND window, SIZE minimum) {
    WindowRecord result = FloatingWindowFixture::Record(window);
    result.constraints.valid = true;
    result.constraints.dpi = fixture.metrics.dpi;
    result.constraints.minWidth = minimum.cx;
    result.constraints.minHeight = minimum.cy;
    return result;
  };

  size_t repositioned = 0;
  size_t compared = 0;
  for (int attempt = 0; attempt < 20000 && (compared < 300 || repositioned < 20); ++attempt) {
    Workspace initial;
    initial.SetLayout(TileLayout::Dwindle);
    const size_t memberCount = 2 + next(4);
    for (size_t i = 0; i < memberCount; ++i) {
      initial.AdmitTiled(record(windows[i], {span(width), span(height)}));
      initial.MarkSettled(windows[i]);
    }
    const WindowRecord incoming = record(incomingWindow, {span(width), span(height)});

    // What arrangement does with the saved destination: plan it, else recover.
    Workspace expected = initial;
    expected.AdmitTiled(incoming);
    std::vector<RECT> rects;
    const bool fits = Layout::BuildWorkspaceLayoutPlan(expected, area, gap, &rects) == Layout::LayoutPlanStatus::Success;
    Layout::SettlingRecoveryPlan recovery;
    const bool recovered = !fits && Layout::TryRecoverSettlingWindow(
        expected, area, gap, Placement::OrderRemovalCandidates(expected, nullptr), nullptr, &recovery);
    if (!recovered && compared >= 300) continue;
    ++compared;
    repositioned += recovered ? 1 : 0;
    const auto destination = Reconcile::PlanOverflowDestination(
        fixture.key, incoming, FloatingWindowFixture::Frame(incomingWindow), &initial);
    check(destination.has_value() == (fits || recovered),
          "overflow accepts a destination exactly when arrangement would tile the window there");
  }
  check(repositioned > 0, "some destinations fit only at an alternate insertion point");
  std::printf("Passed %u overflow destination fit checks (%zu destinations, %zu needing repositioning).\n",
              check.passed, compared, repositioned);
}

static bool IsCenteredIn(const RECT& rect, POINT center) {
  const POINT actual = SharedGeometry::RectCenter(rect);
  return std::abs(actual.x - center.x) <= 1 && std::abs(actual.y - center.y) <= 1;
}

// Floating leases: in the Floating layout, a window MultiWM placed is put back
// if the app snaps away, and keeps the app's frame at the deadline.
static void RunFloatingLeaseTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  auto lease = [&] { return FloatingWindowFixture::Lease(hwnd); };
  auto remembered = [&] {
    const WindowRecord* record = f.Load().Find(hwnd);
    return record && record->floatingFrame ? record->floatingFrame->rect : RECT{};
  };
  auto appShift = [&](LONG dx) {
    const RECT r = FloatingWindowFixture::Frame(hwnd);
    FloatingWindowFixture::AppMove(hwnd, r.left + dx, r.top, Layout::RectWidth(r), Layout::RectHeight(r));
  };

  f.Seed(TileLayout::Floating);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter), "place the window");
  const RECT placed = FloatingWindowFixture::Frame(hwnd);
  check(lease() && lease()->kind == Placement::ConformanceLeaseKind::Floating &&
            Layout::RectsNear(lease()->expectedRect, placed) && Layout::RectsNear(remembered(), placed),
        "a Floating-layout placement opens a floating lease at its frame");
  Placement::ArrangeWorkspace(f.key);
  check(lease() != nullptr, "arranging the Floating layout keeps its floating leases");

  appShift(41);
  check(Placement::HandleTiledWindowLocationChange(hwnd) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), placed) && lease() && lease()->attempts == 1,
        "a snap-back inside the lease is put back, and the attempt counted");
  appShift(41);
  check(Placement::HandleTiledWindowLocationChange(hwnd) && lease() && lease()->repairDueTickMs,
        "a second snap-back right away is deferred, not dropped");

  const uint64_t adoptedBefore = Diagnostics::g_runtime.counters.conformanceLeaseExpiredAdopted;
  const RECT appFrame = FloatingWindowFixture::Frame(hwnd);
  RunLeaseDeadline(hwnd);
  check(!lease() && Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), appFrame) &&
            Layout::RectsNear(remembered(), appFrame) &&
            Diagnostics::g_runtime.counters.conformanceLeaseExpiredAdopted == adoptedBefore + 1,
        "at the deadline the window keeps the app's frame, which is remembered");
  check(f.Load().Layout() == TileLayout::Floating && f.Load().IsTiled(hwnd),
        "a floating deadline never floats the window or changes the layout");

  check(f.Step(hwnd, 1) && lease() && Layout::RectsNear(lease()->expectedRect, FloatingWindowFixture::Frame(hwnd)),
        "a size step opens a floating lease too");
  f.Seed(TileLayout::Columns);
  check(!lease(), "leaving the Floating layout ends a floating lease when the workspace is saved");

  // An app that moves its window to another monitor inside the lease snapped
  // it back to where it was (only a drag is the user's, and a drag ends the
  // lease): the lease puts it back, instead of the window changing owner.
  std::vector<HMONITOR> monitors;
  EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
    reinterpret_cast<std::vector<HMONITOR>*>(data)->push_back(monitor);
    return TRUE;
  }, reinterpret_cast<LPARAM>(&monitors));
  const auto otherMonitor = std::find_if(monitors.begin(), monitors.end(),
                                         [&](HMONITOR monitor) { return monitor != f.key.ResolveMonitor(); });
  MONITORINFO otherInfo{sizeof(otherInfo)};
  const RECT* other = otherMonitor != monitors.end() && GetMonitorInfoW(*otherMonitor, &otherInfo)
      ? &otherInfo.rcWork : nullptr;
  if (other) {
    f.Seed(TileLayout::Floating);
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 20, f.workArea.top + 20, 400, 300);
    check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) && lease(), "hold a window again");
    const RECT home = FloatingWindowFixture::Frame(hwnd);
    FloatingWindowFixture::AppMove(hwnd, other->left + 30, other->top + 30, 400, 300);
    Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_LOCATIONCHANGE, hwnd);
    check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), home) && g_workspaces.OwnerOf(hwnd) == f.key,
          "an app's move to another monitor inside the lease is put back; the window keeps its owner");
  } else {
    std::printf("Skipped the other-monitor lease checks: one monitor.\n");
  }

  // A tiled window the app resizes on its own monitor has the app's size. On
  // another monitor, Windows may have rescaled it for that monitor's DPI.
  f.Seed(TileLayout::Columns);
  Placement::ArrangeWorkspace(f.key);
  FloatingWindowFixture::ClearLeases();
  const RECT tile = FloatingWindowFixture::Frame(hwnd);
  FloatingWindowFixture::AppMove(hwnd, tile.left + 10, tile.top + 10, 500, 400);
  check(Placement::HandleTiledWindowLocationChange(hwnd), "the app resizes its tiled window");
  auto appSize = [&] {
    const auto sample = f.Load().Find(hwnd)->appFrame;
    return sample ? SIZE{Layout::RectWidth(sample->frame), Layout::RectHeight(sample->frame)} : SIZE{};
  };
  check(appSize().cx == 500 && appSize().cy == 400, "a tiled window's new size on its own monitor is the app's");
  if (other) {
    FloatingWindowFixture::AppMove(hwnd, other->left + 30, other->top + 30, 750, 600);
    check(Placement::HandleTiledWindowLocationChange(hwnd) && appSize().cx == 500 && appSize().cy == 400,
          "a new size on another monitor isn't taken as the app's");
  }

  // A suspended window's floating restore frame can follow its frame, so a
  // change to it rebuilds the companion snapshot; a tiled window's doesn't.
  auto frameChangeWakes = [&] {
    CompanionSnapshot::g_publisher.suspendedFrameChanged = false;
    MSG stale{};
    while (PeekMessageW(&stale, nullptr, WM_APP_SUSPENDED_FRAME_CHANGED, WM_APP_SUSPENDED_FRAME_CHANGED, PM_REMOVE)) {}
    Platform::WindowEvents::OnWindowLocationChanged(hwnd, true);
    MSG wake{};
    const bool posted =
        PeekMessageW(&wake, nullptr, WM_APP_SUSPENDED_FRAME_CHANGED, WM_APP_SUSPENDED_FRAME_CHANGED, PM_REMOVE);
    const bool flagged = std::exchange(CompanionSnapshot::g_publisher.suspendedFrameChanged, false);
    return posted && flagged;
  };
  FloatingWindowFixture::ClearLeases();
  const DWORD savedThread = g_wm.threadId.exchange(GetCurrentThreadId());
  check(!frameChangeWakes(), "a tiled window's frame change leaves the snapshot alone");
  {
    Workspace suspended;
    suspended.SetLayout(TileLayout::Columns);
    check(suspended.AdmitTiled(FloatingWindowFixture::Record(hwnd), nullptr, SuspensionReason::Minimized),
          "hold the window suspended");
    g_workspaces.Save(f.key, suspended);
  }
  check(frameChangeWakes(), "a suspended window's frame change rebuilds the snapshot, and wakes the loop for it");
  g_wm.threadId.store(savedThread);
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u floating lease checks.\n", check.passed);
}

// Window-size commands on floating windows: Floating-layout members and
// per-window floating windows step around their center and reset as if newly
// admitted; a per-window floating window is its own target, never its owner.
static void RunFloatingSizeCommandTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  auto frame = [](HWND window) { return FloatingWindowFixture::Frame(window); };
  const LONG stepX = MulDiv(Layout::RectWidth(f.workArea), 5, 100);
  const LONG stepY = MulDiv(Layout::RectHeight(f.workArea), 5, 100);

  f.Seed(TileLayout::Floating);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) &&
            Layout::RectsNear(frame(hwnd), f.Centered(960, 640), 1),
        "reset centers the window at the default floating size");
  const RECT start = frame(hwnd);
  check(f.Step(hwnd, 1) && Layout::RectWidth(frame(hwnd)) == Layout::RectWidth(start) + stepX &&
            Layout::RectHeight(frame(hwnd)) == Layout::RectHeight(start) + stepY,
        "grow adds the step percentage of the work area to each dimension");
  check(f.Step(hwnd, -1) && Layout::RectsNear(frame(hwnd), start, 0), "shrink undoes grow");
  {
    // Limits cached on another monitor's DPI that would forbid any shrink here.
    Workspace workspace = f.Load();
    WindowConstraints otherDpi;
    otherDpi.valid = true;
    otherDpi.dpi = f.metrics.dpi * 2;
    otherDpi.minWidth = otherDpi.minHeight = 4000;
    workspace.UpdateConstraints(hwnd, otherDpi);
    g_workspaces.Save(f.key, workspace);
  }
  check(f.Step(hwnd, -1) && Layout::RectWidth(frame(hwnd)) == Layout::RectWidth(start) - stepX,
        "shrink uses the window's limits at this DPI, not ones cached at another");
  check(f.Load().Find(hwnd)->constraints.dpi == f.metrics.dpi, "the limits at this DPI are kept");
  check(f.Step(hwnd, 1) && Layout::RectsNear(frame(hwnd), start, 0), "grow undoes shrink");
  for (int i = 0; i < 100 && f.Step(hwnd, 1); ++i) {}
  check(!f.Step(hwnd, 1) && Layout::RectWidth(frame(hwnd)) <= Layout::RectWidth(f.workArea) &&
            Layout::RectHeight(frame(hwnd)) <= Layout::RectHeight(f.workArea),
        "growth stops at the work area");
  FloatingWindowFixture::ClearLeases();

  // A per-window floating window owned by a tiled one.
  f.Seed(TileLayout::Columns);
  const HWND owned = f.CreateTestWindow(hwnd);
  check(Commands::ResolveSizeCommandTarget(f.Load(), owned) == hwnd,
        "an unmanaged owned window resolves to its tiled owner");
  Workspace workspace = f.Load();
  check(workspace.AdmitFloating(FloatingWindowFixture::Record(owned)), "float the owned window");
  g_workspaces.Save(f.key, workspace);
  check(Commands::ResolveSizeCommandTarget(f.Load(), owned) == owned,
        "a per-window floating window is its own target");
  const RECT ownedStart = frame(owned);
  check(f.Step(owned, 1) && Layout::RectWidth(frame(owned)) == Layout::RectWidth(ownedStart) + stepX &&
            FloatingWindowFixture::Lease(owned) &&
            Layout::RectsNear(FloatingWindowFixture::Lease(owned)->expectedRect, frame(owned)),
        "it grows by one step, and is held there as in the Floating layout");
  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(owned, f.workArea.left + 20, f.workArea.top + 20, 400, 300);
  check(f.Place(owned, Placement::FloatingPlacementIntent::NewWindowCenter) &&
            Layout::RectsNear(frame(owned), f.Centered(960, 640), 1),
        "without a size rule, reset centers it at the default floating size");

  WindowRule sizeRule;
  sizeRule.treatment = WindowRuleTreatment::FloatingPlacementOverride;
  sizeRule.matchGroups = {StaticClassGroup()};
  sizeRule.preserveFloatingSize = false;
  sizeRule.floatingSizeDip = {489, 384};
  g_settings.windowRules = {sizeRule};
  g_wm.managementMode = ManagementMode::Automatic;
  check(f.Place(owned, Placement::FloatingPlacementIntent::NewWindowCenter) &&
            Layout::RectsNear(frame(owned), f.Centered(489, 384), 1),
        "with a Floating Size, reset centers it at that size");
  std::printf("Passed %u floating size command checks.\n", check.passed);
}

// Arrow-key move and resize on tiled, floating and unmanaged windows. Focus
// itself isn't run: it would move the real desktop's focus.
static void RunArrowKeyCommandTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const bool savedToasts = TrayUi::g_preferences.showToasts;
  TrayUi::g_preferences.showToasts = false;
  g_settings.adaptiveDwindleSlots = 0;
  g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
  g_settings.bspSplitEdgePercent = 25;
  auto frame = [](HWND window) { return FloatingWindowFixture::Frame(window); };
  auto width = [&](HWND window) { return Layout::RectWidth(frame(window)); };
  auto height = [&](HWND window) { return Layout::RectHeight(frame(window)); };
  const LONG stepX = MulDiv(Layout::RectWidth(f.workArea), 5, 100);
  const LONG stepY = MulDiv(Layout::RectHeight(f.workArea), 5, 100);
  const HWND first = f.hwnd;
  const HWND second = f.CreateTestWindow(nullptr);
  const HWND third = f.CreateTestWindow(nullptr);
  auto seedTiled = [&](TileLayout layout) {
    f.Seed(layout);
    Workspace workspace = f.Load();
    for (HWND window : {second, third}) {
      check(workspace.AdmitTiled(FloatingWindowFixture::Record(window)), "admit an arrow-key test window");
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    FloatingWindowFixture::ClearLeases();
  };
  auto order = [&] { return f.Load().TiledWindows(); };
  using Commands::MoveToward;
  using Commands::ResizeToward;

  seedTiled(TileLayout::Columns);
  check(order() == std::vector<HWND>({first, second, third}), "three columns in order");
  MoveToward(Direction::Right, first);
  check(order() == std::vector<HWND>({second, first, third}), "move right swaps with the next column");
  MoveToward(Direction::Left, first);
  check(order() == std::vector<HWND>({first, second, third}), "move left swaps back");
  const Workspace columns = f.Load();
  MoveToward(Direction::Left, first);
  MoveToward(Direction::Up, first);
  check(f.Load().HasSameLayoutStateAs(columns), "with no window that way, nothing moves");

  const RECT firstStart = frame(first);
  ResizeToward(Direction::Right, first);
  check(std::abs(width(first) - (Layout::RectWidth(firstStart) + stepX)) <= 1 && frame(first).left == firstStart.left,
        "resize right widens the first column by one step at its right edge");
  ResizeToward(Direction::Left, first);
  check(std::abs(width(first) - Layout::RectWidth(firstStart)) <= 1, "resize left narrows it back");
  const RECT thirdStart = frame(third);
  ResizeToward(Direction::Right, third);
  check(std::abs(width(third) - (Layout::RectWidth(thirdStart) + stepX)) <= 1 && frame(third).right == thirdStart.right,
        "the last column widens at its left edge");
  const Workspace resized = f.Load();
  ResizeToward(Direction::Down, second);
  check(f.Load().HasSameLayoutStateAs(resized), "a column can't be made taller");

  const HWND dialog = f.CreateTestWindow(second);
  SetWindowLongPtrW(dialog, GWL_STYLE, GetWindowLongPtrW(dialog, GWL_STYLE) | WS_CAPTION);
  SetWindowPos(dialog, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
  const RECT dialogStart = frame(dialog);
  MoveToward(Direction::Down, dialog);
  check(frame(dialog).top == dialogStart.top + stepY && f.Load().HasSameLayoutStateAs(resized),
        "a tiled window's dialog (it has a title bar) moves by itself, leaving the tiles");
  const HWND popup = f.CreateTestWindow(first);
  const RECT popupStart = frame(popup);
  MoveToward(Direction::Right, popup);
  check(order() == std::vector<HWND>({second, first, third}) && Layout::RectsNear(frame(popup), popupStart, 0),
        "a popup without a title bar moves its owner's tile instead");

  seedTiled(TileLayout::Monocle);
  check(Commands::TiledNeighborInOrder(f.Load(), second, Direction::Right) == third &&
            Commands::TiledNeighborInOrder(f.Load(), second, Direction::Up) == first &&
            !Commands::TiledNeighborInOrder(f.Load(), first, Direction::Left),
        "in Monocle, focus steps through the windows in order");
  MoveToward(Direction::Down, first);
  check(order() == std::vector<HWND>({second, first, third}), "in Monocle, move steps one place in the order");

  // BSP: one window alone across the first split, a pair splitting the other
  // side. Which window is alone, and which way each split runs, depends on the
  // monitor's shape, so read them from the tiles.
  seedTiled(TileLayout::Bsp);
  const bool landscape = Layout::FirstSplitAxis(f.workArea) == Layout::Axis::X;
  auto spansWorkArea = [&](HWND window) {
    return landscape ? height(window) * 2 > Layout::RectHeight(f.workArea)
                     : width(window) * 2 > Layout::RectWidth(f.workArea);
  };
  std::vector<HWND> pair{first, second, third};
  const auto aloneAt = std::find_if(pair.begin(), pair.end(), spansWorkArea);
  check(aloneAt != pair.end(), "one BSP window spans the work area");
  const HWND alone = *aloneAt;
  pair.erase(aloneAt);
  const RECT aloneTile = frame(alone);
  const RECT pairTile = frame(pair[0]);
  const RECT otherTile = frame(pair[1]);
  // From pair[0] toward the lone window, and from pair[1] toward pair[0].
  auto toward = [](const RECT& from, const RECT& to) {
    if (to.right <= from.left) return Direction::Left;
    if (to.left >= from.right) return Direction::Right;
    return to.bottom <= from.top ? Direction::Up : Direction::Down;
  };
  Workspace expected = f.Load();
  check(expected.SwapTiled(pair[0], alone), "prepare the expected BSP swap");
  MoveToward(toward(pairTile, aloneTile), pair[0]);
  check(f.Load().HasSameLayoutStateAs(expected) && Layout::RectsNear(frame(pair[0]), aloneTile, 0) &&
            Layout::RectsNear(frame(alone), pairTile, 0),
        "in BSP, move swaps across branches as a center drop does");
  MoveToward(toward(otherTile, pairTile), pair[1]);
  check(Layout::RectsNear(frame(pair[1]), pairTile, 0) && Layout::RectsNear(frame(alone), otherTile, 0),
        "and swaps siblings within a split");
  FloatingWindowFixture::ClearLeases();

  f.Seed(TileLayout::Floating);
  check(f.Place(first, Placement::FloatingPlacementIntent::NewWindowCenter), "center the floating window");
  const RECT start = frame(first);
  ResizeToward(Direction::Right, first);
  check(width(first) == Layout::RectWidth(start) + stepX && frame(first).left == start.left &&
            height(first) == Layout::RectHeight(start),
        "resize right widens a floating window at its right edge");
  ResizeToward(Direction::Left, first);
  check(Layout::RectsNear(frame(first), start, 0), "resize left undoes it");
  ResizeToward(Direction::Down, first);
  check(height(first) == Layout::RectHeight(start) + stepY && frame(first).top == start.top,
        "resize down makes it taller at its bottom edge");
  ResizeToward(Direction::Up, first);
  MoveToward(Direction::Right, first);
  check(frame(first).left == start.left + stepX && width(first) == Layout::RectWidth(start),
        "move shifts it by one step");
  for (int i = 0; i < 100; ++i) MoveToward(Direction::Right, first);
  const Workspace moved = f.Load();
  const WindowRecord* record = moved.Find(first);
  check(frame(first).right == f.workArea.right && record && record->floatingFrame &&
            Layout::RectsNear(record->floatingFrame->rect, frame(first), 0),
        "moves stop at the work area's edge, and the frame is remembered");
  Workspace atEdge = f.Load();
  check(Placement::StepFloatingWindowToward(f.key, atEdge, first, Direction::Right, false) ==
            Placement::StepResult::Unchanged,
        "a floating move at the edge changes nothing rather than failing");
  FloatingWindowFixture::AppMove(first, f.workArea.left + 50, f.workArea.top + 20,
                                 Layout::RectWidth(f.workArea) + 200, 300);
  const RECT wide = frame(first);
  check(Layout::RectWidth(wide) > Layout::RectWidth(f.workArea), "make the window wider than the work area");
  MoveToward(Direction::Down, first);
  check(width(first) == Layout::RectWidth(wide) && height(first) == Layout::RectHeight(wide) &&
            frame(first).left == f.workArea.left && frame(first).top == wide.top + stepY,
        "a move keeps the size of a window wider than the work area, at its left edge");

  // A floating member without a resize border is resized by the keys too.
  {
    Workspace fixedSize;
    fixedSize.SetLayout(TileLayout::Floating);
    WindowRecord record = FloatingWindowFixture::Record(first);
    record.canResize = false;
    fixedSize.AdmitTiled(std::move(record));
    fixedSize.MarkSettled(first);
    g_workspaces.Save(f.key, fixedSize);
  }
  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(first, f.workArea.left + 50, f.workArea.top + 20, 400, 300);
  const LONG fixedWidth = width(first);
  ResizeToward(Direction::Right, first);
  check(width(first) == fixedWidth + stepX, "a floating window without a resize border is resized too");
  FloatingWindowFixture::ClearLeases();

  // `second` is no member now: it moves directly.
  FloatingWindowFixture::AppMove(second, f.workArea.left + 20, f.workArea.top + 20, 400, 300);
  const RECT unmanaged = frame(second);
  MoveToward(Direction::Down, second);
  check(frame(second).top == unmanaged.top + stepY, "a window MultiWM doesn't manage moves too");
  for (int i = 0; i < 100; ++i) MoveToward(Direction::Down, second);
  const HMONITOR secondMonitor = Platform::Windows::GetWindowPhysicalMonitor(second);
  check(frame(second).bottom == f.workArea.bottom &&
            Placement::StepWindowDirectlyToward(second, secondMonitor, Direction::Down, false) ==
                Placement::StepResult::Unchanged,
        "at the edge, its move changes nothing rather than failing, so it stays silent");
  const LONG secondWidth = width(second);
  check(Placement::StepWindowDirectlyToward(second, secondMonitor, Direction::Right, true) ==
                Placement::StepResult::Done &&
            width(second) == secondWidth + stepX,
        "a window without a resize border is resized too");


  // Alt+Tab's list keeps its arrow keys. Arrow modifiers and the close key are
  // off whenever hotkeys resume, so no real hotkey is registered.
  using RuntimeLifecycle::FollowForegroundKeys;
  using RuntimeLifecycle::KeysKeptBy;
  WNDCLASSW switcherClass{};
  switcherClass.lpfnWndProc = DefWindowProcW;
  switcherClass.hInstance = GetModuleHandleW(nullptr);
  switcherClass.lpszClassName = L"XamlExplorerHostIslandWindow";
  check(RegisterClassW(&switcherClass) != 0, "register a stand-in task switcher class");
  const HWND switcher = CreateWindowExW(0, switcherClass.lpszClassName, L"Task Switching", WS_POPUP, 0, 0, 0, 0,
                                        nullptr, nullptr, switcherClass.hInstance, nullptr);
  check(switcher && Platform::Windows::IsTaskSwitcher(switcher) && !Platform::Windows::IsTaskSwitcher(first),
        "the task switcher is recognized by its class");
  const RuntimeLifecycle::ForegroundKeys switcherKeys = KeysKeptBy(switcher);
  check(switcherKeys.switcher && switcherKeys.arrows && !switcherKeys.close, "the switcher keeps its arrow keys");
  // It takes the front still cloaked, and Windows can report it in front after
  // it closed and cloaked (traced on 26320): cloaked, it keeps nothing.
  BOOL cloakSwitcher = TRUE;
  DwmSetWindowAttribute(switcher, DWMWA_CLOAK, &cloakSwitcher, sizeof(cloakSwitcher));
  const RuntimeLifecycle::ForegroundKeys cloakedKeys = KeysKeptBy(switcher);
  check(!cloakedKeys.switcher && !cloakedKeys.arrows, "a cloaked switcher keeps no keys");
  DestroyWindow(switcher);
  UnregisterClassW(switcherClass.lpszClassName, switcherClass.hInstance);
  FollowForegroundKeys(switcherKeys);
  check(!g_wm.arrowHotkeysPaused, "with arrow keys off, the switcher pauses nothing");
  g_settings.arrowFocusModifiers = MOD_ALT;  // Only read here: nothing is registered while paused.
  FollowForegroundKeys(switcherKeys);
  check(g_wm.arrowHotkeysPaused, "arrow keys pause while the switcher has focus");
  FollowForegroundKeys(switcherKeys);
  check(g_wm.arrowHotkeysPaused, "a re-check while it still has focus changes nothing");
  g_settings.arrowFocusModifiers = 0;  // Resuming registers nothing either.
  FollowForegroundKeys({});
  check(!g_wm.arrowHotkeysPaused, "they resume once it hasn't");

  // Leave ... to App properties leave keys to the windows they match.
  const auto savedRules = g_settings.windowRules;
  WindowRule keepArrows;
  keepArrows.treatment = WindowRuleTreatment::LeaveArrowKeysToApp;
  keepArrows.matchGroups = {StaticClassGroup()};
  WindowRule keepClose = keepArrows;
  keepClose.treatment = WindowRuleTreatment::LeaveCloseKeyToApp;
  g_settings.windowRules = {keepArrows};
  const RuntimeLifecycle::ForegroundKeys arrowKeys = KeysKeptBy(first);
  check(!arrowKeys.switcher && arrowKeys.arrows && !arrowKeys.close, "Leave Arrow Keys to App leaves only the arrows");
  g_settings.windowRules = {keepClose};
  const RuntimeLifecycle::ForegroundKeys closeKey = KeysKeptBy(first);
  check(!closeKey.arrows && closeKey.close, "Leave Close Key to App leaves only the close key");
  g_settings.windowRules = {};
  check(!KeysKeptBy(first).arrows && !KeysKeptBy(first).close, "with no rule, a window keeps nothing");
  g_settings.windowRules = savedRules;
  g_settings.arrowFocusModifiers = MOD_ALT;
  FollowForegroundKeys(arrowKeys);
  check(g_wm.arrowHotkeysPaused, "a rule pauses arrow keys");
  g_settings.arrowFocusModifiers = 0;
  FollowForegroundKeys({});
  check(!g_wm.arrowHotkeysPaused, "and they resume when another window has focus");
  FollowForegroundKeys(closeKey);
  check(!g_wm.closeHotkeyPaused, "with no close key set, there is none to pause");
  const UINT savedCloseKey = g_settings.closeWindowKey;
  g_settings.closeWindowKey = 'Q';  // Only read here: nothing is registered while paused.
  FollowForegroundKeys(closeKey);
  check(g_wm.closeHotkeyPaused && !g_wm.arrowHotkeysPaused, "the close key pauses alone");
  g_settings.closeWindowKey = 0;
  FollowForegroundKeys({});
  check(!g_wm.closeHotkeyPaused, "and resumes");
  g_settings.closeWindowKey = savedCloseKey;

  // Repeats of a held key that piled up are dropped, up to a different hotkey.
  using RuntimeLifecycle::IsRepeatingHotkey;
  check(IsRepeatingHotkey(HK_MOVE_RIGHT) && IsRepeatingHotkey(HK_GROW_WINDOW) && !IsRepeatingHotkey(HK_TILE) &&
            !IsRepeatingHotkey(HK_CLOSE_WINDOW),
        "arrow keys and Grow repeat; Tile and Close don't");
  MSG queued{};
  while (PeekMessageW(&queued, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) {}
  const DWORD thread = GetCurrentThreadId();
  for (WPARAM id : {HK_MOVE_RIGHT, HK_MOVE_RIGHT, HK_MOVE_RIGHT, HK_FOCUS_LEFT, HK_MOVE_RIGHT}) {
    PostThreadMessageW(thread, WM_HOTKEY, id, 0);
  }
  const uint64_t droppedBefore = Diagnostics::g_runtime.counters.droppedHotkeyRepeats;
  RuntimeLifecycle::DropQueuedRepeats(HK_MOVE_RIGHT);
  std::vector<WPARAM> left;
  while (PeekMessageW(&queued, nullptr, WM_HOTKEY, WM_HOTKEY, PM_REMOVE)) left.push_back(queued.wParam);
  check(left == std::vector<WPARAM>{HK_FOCUS_LEFT, HK_MOVE_RIGHT} &&
            Diagnostics::g_runtime.counters.droppedHotkeyRepeats == droppedBefore + 3,
        "the three queued moves go; the focus and the move after it stay, in order");

  FloatingWindowFixture::ClearLeases();
  TrayUi::g_preferences.showToasts = savedToasts;
  std::printf("Passed %u arrow key command checks.\n", check.passed);
}

// Close Focused Window closes an app's window as Alt+F4 does, but leaves the
// desktop and the Alt+Tab switcher alone (windows of their classes stand in
// for them). Never shown.
static void RunCloseWindowCommandTests() {
  CheckCounter check;
  auto create = [](PCWSTR className) {
    return CreateWindowExW(0, className, L"MultiWM close test", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
  };
  auto pumpMessages = [] {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
  };
  auto registerClass = [](PCWSTR name) {
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = name;
    return RegisterClassW(&windowClass) != 0;
  };
  check(registerClass(L"WorkerW") && registerClass(L"XamlExplorerHostIslandWindow"),
        "register stand-in desktop and switcher classes");
  const HWND app = create(L"STATIC");
  const HWND desktop = create(L"WorkerW");
  const HWND switcher = create(L"XamlExplorerHostIslandWindow");
  check(app && desktop && switcher, "create the test windows");

  for (const HWND window : {app, desktop, switcher}) Commands::CloseFocusedWindow(window);
  pumpMessages();
  check(!IsWindow(app), "an app's window closes");
  check(IsWindow(desktop), "the desktop doesn't");
  check(IsWindow(switcher), "nor does the Alt+Tab switcher");
  DestroyWindow(switcher);
  DestroyWindow(desktop);
  UnregisterClassW(L"XamlExplorerHostIslandWindow", GetModuleHandleW(nullptr));
  UnregisterClassW(L"WorkerW", GetModuleHandleW(nullptr));
  std::printf("Passed %u close window command checks.\n", check.passed);
}

// A window's first floating size never comes from the frame it had when it was
// first recorded (often a placeholder, or with the companion already its tile):
// it is a rule's Floating Size or the configured default. Floating frames
// then take the window's size limits around their centre, because MultiWM's
// SWP_NOSENDCHANGING placement skips Windows' own clamp.
static void RunFirstFloatingSizeTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  auto frame = [&] { return FloatingWindowFixture::Frame(hwnd); };
  const LONG defaultWidthDip = g_settings.floatingDefaultSizeDip.width;
  const LONG defaultHeightDip = g_settings.floatingDefaultSizeDip.height;
  const RECT defaultFrame = f.Centered(defaultWidthDip, defaultHeightDip);

  WindowRecord record = Platform::Windows::MakeWindowRecord(hwnd);
  check(!record.floatingFrame, "a newly recorded window has no floating frame");
  record.canResize = true;  // The invisible test window has no sizing border.
  Workspace workspace;
  workspace.SetLayout(TileLayout::Columns);
  workspace.AdmitTiled(record);
  check(workspace.Float(hwnd), "float the tiled window");
  g_workspaces.Save(f.key, workspace);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize) &&
            Layout::RectsNear(frame(), defaultFrame, 1),
        "Float Focused floats a never-floated window at the default size, centered");
  const WindowRecord* placed = f.Load().Find(hwnd);
  check(placed && placed->constraints.valid && placed->constraints.dpi == f.metrics.dpi,
        "the window's size limits are probed when none are cached at the target DPI");

  // Limits the window reports from now on.
  auto withLimits = [&](LONG minWidth, LONG minHeight, LONG maxWidth, LONG maxHeight) {
    ReportLimits(hwnd, {minWidth, minHeight}, {maxWidth, maxHeight});
  };
  auto centeredAt = [&](LONG width, LONG height) {
    return SharedGeometry::CenteredClampedIn(f.metrics.workArea, width, height);
  };
  withLimits(1, 1, 300, 200);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) &&
            Layout::RectsNear(frame(), centeredAt(300, 200), 1) && Layout::RectWidth(frame()) == 300 &&
            Layout::RectHeight(frame()) == 200,
        "a maximum shrinks the default frame around its centre");
  const LONG wider = Layout::RectWidth(defaultFrame) + 40;
  const LONG taller = Layout::RectHeight(defaultFrame) + 30;
  withLimits(wider, taller, 0, 0);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) &&
            Layout::RectsNear(frame(), centeredAt(wider, taller), 1) && Layout::RectWidth(frame()) == wider &&
            Layout::RectHeight(frame()) == taller,
        "a minimum grows the default frame around its centre");
  withLimits(1, 1, 0, 0);

  // A rule's Floating Size names the first floating size instead (Automatic mode).
  WindowRule sizeRule;
  sizeRule.treatment = WindowRuleTreatment::FloatingPlacementOverride;
  sizeRule.matchGroups = {StaticClassGroup()};
  sizeRule.preserveFloatingSize = false;
  sizeRule.floatingSizeDip = {489, 384};
  g_settings.windowRules = {sizeRule};
  g_wm.managementMode = ManagementMode::Automatic;
  // A fresh record: the placements above remembered a floating frame.
  Workspace fresh;
  fresh.SetLayout(TileLayout::Columns);
  fresh.AdmitTiled(FloatingWindowFixture::Record(hwnd));
  check(fresh.Float(hwnd), "float a fresh record of the window");
  g_workspaces.Save(f.key, fresh);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize) &&
            Layout::RectsNear(frame(), f.Centered(489, 384), 1),
        "with a Floating Size, a never-floated window floats at that size");

  // A failed tile (FailureCenter): a new window floats at the rule's or the
  // default size, centred; a window with a remembered frame goes back to it.
  auto floatFresh = [&] {
    Workspace again;
    again.SetLayout(TileLayout::Columns);
    again.AdmitTiled(FloatingWindowFixture::Record(hwnd));
    again.Float(hwnd);
    g_workspaces.Save(f.key, again);
  };
  floatFresh();
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 30, f.workArea.top + 40, 700, 500);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::FailureCenter) &&
            Layout::RectsNear(frame(), f.Centered(489, 384), 1),
        "a new window that can't be tiled floats at the rule's size, centred");
  g_settings.windowRules.clear();
  floatFresh();
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::FailureCenter) &&
            Layout::RectsNear(frame(), defaultFrame, 1),
        "without a rule, at the default size");
  // The user resizes the floating window (a drag end remembers the frame), then
  // a failed tile floats it again from wherever its tile put it.
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 30, f.workArea.top + 40, 700, 500);
  const RECT userFrame = frame();
  {
    Workspace current = f.Load();
    check(Placement::RememberCurrentFloatingGeometry(f.key, current, hwnd), "remember the user's frame");
    g_workspaces.Save(f.key, current);
  }
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left, f.workArea.top, 300, 200);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::FailureCenter) &&
            Layout::RectsNear(frame(), userFrame, 1),
        "a window with a remembered frame that can't be tiled goes back to it");

  // Tile Workspace remembers a floating window's current frame, however it got
  // it, before re-tiling it.
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 60, f.workArea.top + 50, 640, 420);
  const RECT appFrame = frame();
  {
    Workspace current = f.Load();
    check(Reconcile::ReadoptFloatingSnapshot(current, {hwnd}, f.metrics.dpi) && current.IsTiled(hwnd),
          "Tile Workspace re-tiles the floating window");
    const WindowRecord* readopted = current.Find(hwnd);
    check(readopted && readopted->floatingFrame && EqualRect(&readopted->floatingFrame->rect, &appFrame) &&
              readopted->floatingFrame->dpi == f.metrics.dpi,
          "Tile Workspace remembers the frame the app gave the window, not only a dragged one");
  }

  // Leaving the Floating layout remembers each member's frame the same way.
  f.Seed(TileLayout::Floating);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 80, f.workArea.top + 70, 520, 360);
  const RECT floatingLayoutFrame = frame();
  Commands::SetCurrentWorkspaceLayout(TileLayout::Columns, f.key.ResolveMonitor());
  {
    const Workspace left = f.Load();
    const WindowRecord* member = left.Find(hwnd);
    check(left.Layout() == TileLayout::Columns && member && member->floatingFrame &&
              EqualRect(&member->floatingFrame->rect, &floatingLayoutFrame),
          "leaving the Floating layout remembers where the app had put the window");
  }
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u first floating size checks.\n", check.passed);
}

// An app can raise its minimum at any time, and MultiWM's placements skip
// Windows' own clamp (SWP_NOSENDCHANGING). So every placement that resizes a
// window asks for its limits first, instead of trusting the ones it saved.
static void RunFreshSizeLimitTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  const HWND other = f.CreateTestWindow(nullptr);
  auto frame = [&] { return FloatingWindowFixture::Frame(hwnd); };
  auto record = [&] {
    const Workspace workspace = f.Load();
    const WindowRecord* found = workspace.Find(hwnd);
    return found ? *found : WindowRecord{};
  };
  auto offCenter = [&] { FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 300, 200); };
  ReportLimits(hwnd, {1, 1});

  // Tiled: the saved minimum is from before the app raised it.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    for (HWND window : {hwnd, other}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
  }
  Placement::ArrangeWorkspace(f.key);
  const LONG column = Layout::RectWidth(frame());
  check(record().constraints.valid && record().constraints.minWidth < column, "the tile fits the saved minimum");
  const LONG raised = column + 200;
  ReportLimits(hwnd, {raised, 1});
  offCenter();
  Placement::ArrangeWorkspace(f.key);
  check(Layout::RectWidth(frame()) >= raised && record().constraints.minWidth == raised,
        "a tile that resizes the window is planned with the minimum it reports now");
  FloatingWindowFixture::ClearLeases();

  // Floating centering, then a keyboard shrink step.
  ReportLimits(hwnd, {1, 1});
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    workspace.AdmitTiled(FloatingWindowFixture::Record(hwnd));
    workspace.Float(hwnd);
    g_workspaces.Save(f.key, workspace);
  }
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize), "center the floating window");
  const LONG centeredWidth = Layout::RectWidth(frame());
  const LONG larger = centeredWidth + 100;
  ReportLimits(hwnd, {larger, 1});
  offCenter();
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize) &&
            Layout::RectWidth(frame()) >= larger,
        "centering a floating window fits the minimum it reports now");
  ReportLimits(hwnd, {1, 1});
  check(f.Step(hwnd, -1), "a shrink step that saves the window's limits");
  const LONG stepped = Layout::RectWidth(frame());
  ReportLimits(hwnd, {stepped, 1});
  f.Step(hwnd, -1);
  check(Layout::RectWidth(frame()) >= stepped, "a shrink step stops at the minimum the window reports now");
  FloatingWindowFixture::ClearLeases();

  // The hold: the app grows its window to a minimum it raised after the
  // placement. The frame it is held to is too small now, so the app's stands.
  ReportLimits(hwnd, {1, 1});
  f.Seed(TileLayout::Floating);
  offCenter();
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) && FloatingWindowFixture::Lease(hwnd),
        "center and hold a Floating-layout window");
  const RECT held = frame();
  const LONG outgrown = Layout::RectWidth(held) + 120;
  ReportLimits(hwnd, {outgrown, 1});
  FloatingWindowFixture::AppMove(hwnd, held.left, held.top, outgrown, Layout::RectHeight(held));
  const RECT appFrame = frame();
  RunLeaseRepair(hwnd);
  const RECT afterRepair = frame();
  check(EqualRect(&appFrame, &afterRepair) && !FloatingWindowFixture::Lease(hwnd) &&
            Layout::RectsNear(record().floatingFrame->rect, appFrame),
        "a window grown to its raised minimum isn't squeezed back; its frame is remembered");

  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u fresh size limit checks.\n", check.passed);
}

// Tile Workspace learns Master + Stack and grid geometry from where the windows
// are, but never rebuilds a BSP tree (or Dwindle's ratios) from it, and adopting
// keeps what the other layouts remember. Real invisible windows, really tiled.
static void RunTileWorkspaceGeometryTests() {
  CheckCounter check;
  FloatingWindowFixture fixture(check);
  const HWND second = fixture.CreateTestWindow(nullptr);
  const HWND third = fixture.CreateTestWindow(nullptr);
  g_settings.adaptiveDwindleSlots = 0;
  g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
  const HMONITOR monitor = fixture.key.ResolveMonitor();
  auto adopt = [&](Workspace& workspace) {
    return Reconcile::AdoptSnapshotGeometryIfEligible(
        workspace, workspace.TiledWindows(), fixture.workArea, fixture.metrics.gap, monitor);
  };

  fixture.Seed(TileLayout::Bsp);
  Workspace workspace = fixture.Load();
  for (HWND window : {second, third}) {
    check(workspace.AdmitTiled(FloatingWindowFixture::Record(window)), "admit a Tile Workspace test window");
    workspace.MarkSettled(window);
  }
  // A split the user turned, which a rebuilt tree would put back.
  const size_t turned = workspace.Bsp().Parent(workspace.Bsp().FindLeaf(third));
  const Layout::Axis axis =
      Layout::DefaultBspSplitAxis(workspace.Bsp(), turned, fixture.workArea) == Layout::Axis::X ? Layout::Axis::Y
                                                                                              : Layout::Axis::X;
  workspace.SetBspSplitDirection(turned, axis);
  g_workspaces.Save(fixture.key, workspace);
  Placement::ArrangeWorkspace(fixture.key);
  workspace = fixture.Load();
  const BspTree arranged = workspace.Bsp();
  check(!adopt(workspace) && workspace.Bsp() == arranged, "Tile Workspace keeps a BSP tree as it is");
  Workspace dwindle = workspace;
  dwindle.SetLayout(TileLayout::Dwindle);
  const Workspace dwindleBefore = dwindle;
  check(!adopt(dwindle) && dwindle.HasSameLayoutStateAs(dwindleBefore), "Tile Workspace keeps Dwindle's ratios");

  // Learning Master + Stack geometry keeps what the other layouts remember, so
  // switching back finds the turned tree.
  Workspace master = workspace;
  master.SetLayout(TileLayout::MasterStack);
  g_workspaces.Save(fixture.key, master);
  Placement::ArrangeWorkspace(fixture.key);
  master = fixture.Load();
  Workspace adopted = master;
  check(adopt(adopted), "Tile Workspace learns Master + Stack geometry");
  check(adopted.TiledWindows() == master.TiledWindows(), "adopting keeps the Master + Stack order");
  adopted.SetLayout(TileLayout::Bsp);
  check(adopted.Bsp() == arranged, "adopting keeps the tree BSP remembers");

  // Only the layout is learned: what MultiWM knows about each window stays.
  const HWND first = fixture.hwnd;
  Workspace columns;
  columns.SetLayout(TileLayout::Columns);
  WindowRecord monitorFixed = FloatingWindowFixture::Record(first);
  monitorFixed.automaticOverflowMonitorFixed = true;
  columns.AdmitTiled(monitorFixed);
  columns.AdmitTiled(FloatingWindowFixture::Record(second));
  columns.AdmitTiled(FloatingWindowFixture::Record(third));
  g_workspaces.Save(fixture.key, columns);
  Placement::ArrangeWorkspace(fixture.key);
  const RECT firstFrame = FloatingWindowFixture::Frame(first);
  const RECT thirdFrame = FloatingWindowFixture::Frame(third);
  FloatingWindowFixture::AppMove(first, thirdFrame.left, thirdFrame.top, Layout::RectWidth(thirdFrame),
                                 Layout::RectHeight(thirdFrame));
  FloatingWindowFixture::AppMove(third, firstFrame.left, firstFrame.top, Layout::RectWidth(firstFrame),
                                 Layout::RectHeight(firstFrame));
  columns = fixture.Load();
  const Workspace before = columns;
  check(adopt(columns) && columns.TiledWindows() == std::vector<HWND>{third, second, first},
        "Tile Workspace learns the order the user arranged by hand");
  for (HWND window : before.TiledWindows()) {
    const WindowRecord& was = *before.Find(window);
    const WindowRecord& is = *columns.Find(window);
    check(is.tilingGeneration == was.tilingGeneration, "learning a new order keeps the order windows arrived in");
    check(is.automaticOverflowMonitorFixed == was.automaticOverflowMonitorFixed,
          "a monitor a rule fixed stays fixed");
    check(was.constraints.valid && is.constraints.valid && is.settling == was.settling &&
              EqualRect(&is.lastRequestedRect, &was.lastRequestedRect),
          "size limits, settling and the last placement are kept");
  }

  // A window that arrives later gets a slot like the ones already there.
  const HWND fourth = fixture.CreateTestWindow(nullptr);
  columns.AdmitTiled(FloatingWindowFixture::Record(fourth));
  std::vector<RECT> plan;
  check(Layout::BuildWorkspaceLayoutPlan(columns, fixture.workArea, fixture.metrics.gap, &plan) ==
                Layout::LayoutPlanStatus::Success &&
            Layout::RectWidth(plan.back()) > Layout::RectWidth(fixture.workArea) / 5,
        "a window that arrives after Tile Workspace gets an even share, not a sliver");

  // Slot sizes a new desktop inherited still wait for the windows to come.
  Workspace uneven = before;
  MoveSizeGesture resize;
  resize.hasRects = true;
  resize.start = resize.end = firstFrame;
  resize.end.right += Layout::RectWidth(firstFrame) / 2;
  check(uneven.LearnGridResize(fixture.workArea, fixture.metrics.gap, 0, resize), "size the columns unevenly");
  Workspace inherited = uneven.EmptyWithInheritedLayoutSettings();
  inherited.AdmitTiled(FloatingWindowFixture::Record(first));
  g_workspaces.Save(fixture.key, inherited);
  Placement::ArrangeWorkspace(fixture.key);
  inherited = fixture.Load();
  check(adopt(inherited), "Tile Workspace learns a lone window's column");
  inherited.AdmitTiled(FloatingWindowFixture::Record(second));
  check(std::abs(inherited.GridWeights()[0] / inherited.GridWeights()[1] -
                 uneven.GridWeights()[0] / uneven.GridWeights()[1]) < 0.01,
        "and keeps the sizes inherited for the next ones");

  // A lone window fills the work area, which says nothing about the master's share.
  Workspace alone;
  alone.SetLayout(TileLayout::MasterStack);
  alone.SetMasterRatio(0.6);
  alone.AdmitTiled(FloatingWindowFixture::Record(first));
  g_workspaces.Save(fixture.key, alone);
  Placement::ArrangeWorkspace(fixture.key);
  alone = fixture.Load();
  adopt(alone);
  check(alone.MasterRatio() == 0.6, "Tile Workspace with one window keeps the master ratio");
  std::printf("Passed %u Tile Workspace geometry checks.\n", check.passed);
}

// The straight-alpha ARGB pixels of a `size`-pixel icon, row by row from the top.
static std::vector<uint32_t> IconPixels(HICON icon, int size) {
  std::vector<uint32_t> pixels(static_cast<size_t>(size) * size);
  ICONINFO info{};
  if (!icon || !GetIconInfo(icon, &info)) return {};
  BITMAPINFO bmi{};
  bmi.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
  const HDC dc = GetDC(nullptr);
  const bool read = info.hbmColor && GetDIBits(dc, info.hbmColor, 0, size, pixels.data(), &bmi, DIB_RGB_COLORS) == size;
  ReleaseDC(nullptr, dc);
  if (info.hbmColor) DeleteObject(info.hbmColor);
  if (info.hbmMask) DeleteObject(info.hbmMask);
  return read ? pixels : std::vector<uint32_t>{};
}

// Tile Workspace Toggles (Manual mode): a second Tile Workspace puts the windows
// back where they were, and the next tiles them again. Tile Workspace itself
// collects every window on the monitor, so its steps are run one by one. Real
// invisible windows, really placed.
static void RunTileWorkspaceToggleTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND second = f.CreateTestWindow(nullptr);
  const HMONITOR monitor = f.key.ResolveMonitor();
  g_settings.layoutCycle = {TileLayout::Columns, TileLayout::Rows};

  check(!Reconcile::TileWorkspaceToggles(), "Tile Workspace toggles only with the setting on");
  g_settings.tileWorkspaceToggles = true;
  check(Reconcile::TileWorkspaceToggles(), "with it on, it toggles in Manual mode");
  g_wm.managementMode = ManagementMode::Automatic;
  check(!Reconcile::TileWorkspaceToggles(), "but never in Automatic mode");
  g_wm.managementMode = ManagementMode::Manual;

  // The model: the toggled-off layout lives only in the Floating layout.
  {
    Workspace model;
    model.SetLayout(TileLayout::Dwindle);
    check(model.Pause() && model.Layout() == TileLayout::Floating &&
              model.PausedLayout() == TileLayout::Dwindle && model.Validate(f.key, L"toggle", nullptr, false),
          "toggling off switches to Floating and keeps the layout");
    check(!model.Pause() && model.PausedLayout() == TileLayout::Dwindle,
          "toggling off again changes nothing");
    Workspace rolledBack;
    rolledBack.SetLayout(TileLayout::Dwindle);
    check(rolledBack.RestoreLayoutStateFrom(model) && rolledBack.PausedLayout() == TileLayout::Dwindle &&
              rolledBack.HasSameLayoutStateAs(model),
          "a rollback restores the toggled-off layout");
    model.SetLayout(TileLayout::Columns);
    check(!model.PausedLayout() && model.Validate(f.key, L"toggle", nullptr, false),
          "any layout change ends it");
  }

  // Where the windows are before the first Tile Workspace.
  FloatingWindowFixture::AppMove(f.hwnd, f.workArea.left - 40, f.workArea.top + 30, 500, 350);
  FloatingWindowFixture::AppMove(second, f.workArea.left + 300, f.workArea.top + 200, 450, 320);
  const RECT firstBefore = FloatingWindowFixture::Frame(f.hwnd);
  const RECT secondBefore = FloatingWindowFixture::Frame(second);

  // The first Tile Workspace remembers those frames for the windows it admits.
  Workspace workspace;
  workspace.SetLayout(TileLayout::Columns);
  for (HWND window : {f.hwnd, second}) workspace.AdmitTiled(FloatingWindowFixture::Record(window));
  {
    Workspace partly = workspace;
    Reconcile::RememberFramesBeforeTiling(partly, {f.hwnd}, f.metrics.dpi);
    check(!partly.Find(f.hwnd)->floatingFrame && partly.Find(second)->floatingFrame,
          "only windows Tile Workspace didn't know have their frames remembered");
  }
  Reconcile::RememberFramesBeforeTiling(workspace, {}, f.metrics.dpi);
  check(EqualRect(&workspace.Find(f.hwnd)->floatingFrame->rect, &firstBefore) &&
            EqualRect(&workspace.Find(second)->floatingFrame->rect, &secondBefore),
        "Tile Workspace remembers where each new window was");
  for (HWND window : {f.hwnd, second}) workspace.MarkSettled(window);
  g_workspaces.Save(f.key, workspace);
  Placement::ArrangeWorkspace(f.key);
  check(!Layout::RectsNear(FloatingWindowFixture::Frame(f.hwnd), firstBefore, 1), "the windows are tiled");

  // The second press puts them back.
  Commands::EnterPause(f.key, monitor, f.Load(), L"Tile Workspace toggle");
  {
    const Workspace off = f.Load();
    check(off.Layout() == TileLayout::Floating && off.PausedLayout() == TileLayout::Columns,
          "the second press toggles tiling off and keeps the layout");
  }
  check(Layout::RectsNear(FloatingWindowFixture::Frame(f.hwnd), firstBefore, 1) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(second), secondBefore, 1),
        "and puts the windows back even if one overhangs the work area");

  // Cycle Layout while toggled off tiles again, in the next layout.
  Commands::CycleCurrentWorkspaceLayout(monitor);
  {
    const Workspace cycled = f.Load();
    check(cycled.Layout() == TileLayout::Rows && !cycled.PausedLayout(),
          "Cycle Layout tiles again, in the layout after the toggled-off one");
  }

  // The next press tiles again in the toggled-off layout. A window the user
  // moved meanwhile goes back to its new place on the press after.
  Commands::EnterPause(f.key, monitor, f.Load(), L"Tile Workspace toggle");
  FloatingWindowFixture::AppMove(second, f.workArea.left + 100, f.workArea.top + 120, 420, 300);
  const RECT moved = FloatingWindowFixture::Frame(second);
  Commands::PrepareToTileAgain(f.key, monitor, f.Load());
  {
    const Workspace again = f.Load();
    check(again.Layout() == TileLayout::Rows && !again.PausedLayout() &&
              EqualRect(&again.Find(second)->floatingFrame->rect, &moved),
          "the next press tiles again in that layout, remembering where each window is now");
  }

  // The tray dims its icon to grey at reduced opacity, colored ones too.
  constexpr int kSize = 16;
  constexpr uint32_t kGrey = (255 * 77) >> 8;  // Pure red's luminance.
  constexpr uint32_t kDimmedRed =
      ((255u * TrayUi::kDimmedIconOpacityPercent / 100) << 24) | (kGrey << 16) | (kGrey << 8) | kGrey;
  std::vector<uint32_t> red(kSize * kSize, 0xFFFF0000);
  red[0] = 0;
  const HICON source = TrayUi::CreateIconFromPixels(red, kSize);
  const HICON dimmed = TrayUi::CreateDimmedIcon(source, kSize);
  const std::vector<uint32_t> dimmedPixels = IconPixels(dimmed, kSize);
  check(dimmedPixels.size() == red.size() && dimmedPixels[1] == kDimmedRed && (dimmedPixels[0] >> 24) == 0,
        "a dimmed icon is grey at reduced opacity, and stays transparent where it was");
  DestroyIcon(dimmed);
  DestroyIcon(source);

  // An icon without alpha takes its transparency from its mask.
  {
    std::vector<uint32_t> opaque(kSize * kSize, 0x00FF0000);
    BITMAPINFO bmi{};
    bmi.bmiHeader = {sizeof(BITMAPINFOHEADER), kSize, -kSize, 1, 32, BI_RGB};
    void* bits = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    std::copy(opaque.begin(), opaque.end(), static_cast<uint32_t*>(bits));
    std::vector<BYTE> maskBits(static_cast<size_t>((kSize + 15) / 16) * 2 * kSize);
    maskBits[0] = 0x80;  // The first pixel is transparent.
    const HBITMAP mask = CreateBitmap(kSize, kSize, 1, 1, maskBits.data());
    ICONINFO info{TRUE, 0, 0, mask, color};
    const HICON masked = CreateIconIndirect(&info);
    DeleteObject(mask);
    DeleteObject(color);
    const HICON maskedDimmed = TrayUi::CreateDimmedIcon(masked, kSize);
    const std::vector<uint32_t> pixels = IconPixels(maskedDimmed, kSize);
    check(pixels.size() == opaque.size() && pixels[1] == kDimmedRed && (pixels[0] >> 24) == 0,
          "an icon without alpha dims where its mask shows it");
    DestroyIcon(maskedDimmed);
    DestroyIcon(masked);
  }

  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u Tile Workspace toggle checks.\n", check.passed);
}

// Pause Tiling: the first pause leaves each window where it is. New windows
// center in Automatic mode. Resuming restores the tiled layout, and the next
// pause puts each window back where it was left.
// Resumes run in Manual mode: an Automatic one discovers every window on the
// monitor. Real invisible windows, really placed.
static void RunPauseWorkspaceTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND second = f.CreateTestWindow(nullptr);
  const HWND arrival = f.CreateTestWindow(nullptr);
  const HMONITOR monitor = f.key.ResolveMonitor();

  Workspace workspace;
  workspace.SetLayout(TileLayout::Columns);
  for (HWND window : {f.hwnd, second}) {
    workspace.AdmitTiled(FloatingWindowFixture::Record(window));
    workspace.MarkSettled(window);
  }
  check(workspace.StepTiledSize(f.workArea, f.metrics.gap, 0, true, 10), "widen the first column");
  g_workspaces.Save(f.key, workspace);
  Placement::ArrangeWorkspace(f.key);
  const RECT firstTile = FloatingWindowFixture::Frame(f.hwnd);
  const RECT secondTile = FloatingWindowFixture::Frame(second);
  const std::vector<double> weights = f.Load().GridWeights();

  Commands::TogglePauseWorkspace(monitor);
  {
    const Workspace paused = f.Load();
    check(paused.Layout() == TileLayout::Floating && paused.PausedLayout() == TileLayout::Columns,
          "Pause Tiling pauses the workspace, keeping its layout");
    check(EqualRect(&paused.Find(f.hwnd)->floatingFrame->rect, &firstTile) &&
              EqualRect(&paused.Find(second)->floatingFrame->rect, &secondTile),
          "and remembers where each window is, for a restore while paused");
    check(paused.WindowsAwaitingFloatingPlacement().empty(), "it moves no window");
  }
  bool dimmed = false;
  check(TrayUi::IconLayoutFor(f.key, &dimmed) == TileLayout::Columns && dimmed,
        "the tray shows the paused layout, dimmed");
  check(Layout::RectsNear(FloatingWindowFixture::Frame(f.hwnd), firstTile, 1) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(second), secondTile, 1),
        "every window stays where it is");

  // The user moves a window while paused; resuming tiles it again as it was.
  FloatingWindowFixture::AppMove(second, f.workArea.left - 50, f.workArea.top + 60, 400, 300);
  const RECT moved = FloatingWindowFixture::Frame(second);
  Commands::TogglePauseWorkspace(monitor);
  {
    const Workspace resumed = f.Load();
    check(resumed.Layout() == TileLayout::Columns && !resumed.PausedLayout() && resumed.GridWeights() == weights,
          "pressing it again resumes the layout with its sizes");
  }
  check(Layout::RectsNear(FloatingWindowFixture::Frame(f.hwnd), firstTile, 1) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(second), secondTile, 1),
        "and puts each window back in its tile");
  check(TrayUi::IconLayoutFor(f.key, &dimmed) == TileLayout::Columns && !dimmed,
        "a tiled workspace in Manual mode isn't dimmed");

  // The next pause brings back the user's arrangement; resuming tiles again.
  Commands::TogglePauseWorkspace(monitor);
  check(f.Load().PausedLayout() == TileLayout::Columns &&
            Layout::RectsNear(FloatingWindowFixture::Frame(second), moved, 1) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(f.hwnd), firstTile, 1),
        "the next pause restores the old frames even when one overhangs the work area");
  Commands::TogglePauseWorkspace(monitor);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(second), secondTile, 1), "and resuming tiles it again");

  Commands::TogglePauseWorkspace(monitor);
  Reconcile::DiscoverWorkspaceWindows(monitor, f.key.desktopId, {arrival});
  check(!f.Load().HasRecord(arrival), "Manual mode leaves a new window unmanaged while paused");

  g_wm.managementMode = ManagementMode::Automatic;
  Reconcile::DiscoverAndArrangeMonitors(f.key.desktopId, {monitor}, {{arrival}}, {{}});
  const Workspace pausedWithArrival = f.Load();
  check(pausedWithArrival.PausedLayout() == TileLayout::Columns && pausedWithArrival.HasRecord(arrival) &&
            IsCenteredIn(FloatingWindowFixture::Frame(arrival), f.center),
        "Automatic mode centers a new window while tiling is paused");
  auto snapshot = std::make_unique<CompanionAbi::SnapshotBody>();
  CompanionSnapshot::BuildBody(f.key.desktopId, snapshot.get());
  const CompanionAbi::WorkspaceHint& pausedHint = snapshot->workspaces[PrimaryWorkspaceIndex(*snapshot)];
  check(pausedHint.floatingLayout && pausedHint.hasFloatingFrame && !pausedHint.hasTiledFrame,
        "the companion gets a floating placement hint while tiling is paused");
  g_wm.managementMode = ManagementMode::Manual;

  FloatingWindowFixture::AppMove(arrival, f.workArea.left + 60, f.workArea.top + 70, 400, 300);
  const RECT arrivalWhilePaused = FloatingWindowFixture::Frame(arrival);
  Commands::TogglePauseWorkspace(monitor);
  const Workspace resumedWithArrival = f.Load();
  check(resumedWithArrival.IsTiled(arrival) && resumedWithArrival.Find(arrival)->floatingFrame &&
            EqualRect(&resumedWithArrival.Find(arrival)->floatingFrame->rect, &arrivalWhilePaused),
        "resuming tiles the new window and remembers where it was while paused");

  // Choosing the Floating layout for a paused workspace ends the pause.
  Commands::TogglePauseWorkspace(monitor);
  Commands::SetCurrentWorkspaceLayout(TileLayout::Floating, monitor);
  check(f.Load().Layout() == TileLayout::Floating && !f.Load().PausedLayout(),
        "choosing Floating for a paused workspace makes it plain Floating");

  // The Floating layout has nothing to pause.
  Workspace floating = f.Load();
  floating.SetLayout(TileLayout::Floating);
  g_workspaces.Save(f.key, floating);
  Commands::TogglePauseWorkspace(monitor);
  check(f.Load().Layout() == TileLayout::Floating && !f.Load().PausedLayout(), "the Floating layout isn't paused");

  // A window discovered only at resume still keeps its pre-tiling frame.
  const HWND lateArrival = f.CreateTestWindow(nullptr);
  const RECT lateArrivalFrame = FloatingWindowFixture::Frame(lateArrival);
  Commands::SetCurrentWorkspaceLayout(TileLayout::Columns, monitor);
  g_wm.managementMode = ManagementMode::Automatic;
  Reconcile::DiscoverWorkspaceWindows(monitor, f.key.desktopId, {lateArrival}, {}, true);
  const Workspace joined = f.Load();
  check(joined.IsTiled(lateArrival) && joined.Find(lateArrival)->floatingFrame &&
            EqualRect(&joined.Find(lateArrival)->floatingFrame->rect, &lateArrivalFrame),
        "discovery at resume remembers the frame of a window that had yet to be admitted");
  g_wm.managementMode = ManagementMode::Manual;

  // A maximized window keeps its tile, so its workspace is still tiling.
  Workspace maximized;
  maximized.SetLayout(TileLayout::Dwindle);
  maximized.AdmitTiled(FloatingWindowFixture::Record(f.hwnd));
  maximized.Suspend(f.hwnd, SuspensionReason::Maximized);
  g_workspaces.Save(f.key, maximized);
  check(TrayUi::IconLayoutFor(f.key, &dimmed) == TileLayout::Dwindle && !dimmed,
        "a workspace whose only window is maximized isn't dimmed in Manual mode");

  // With nothing tiled, Manual mode dims the icon until Tile Workspace tiles
  // it, and has nothing to pause. Automatic mode would tile the next window.
  Workspace empty;
  empty.SetLayout(TileLayout::Dwindle);
  g_workspaces.Save(f.key, empty);
  check(TrayUi::IconLayoutFor(f.key, &dimmed) == TileLayout::Dwindle && dimmed,
        "an untiled workspace in Manual mode shows its layout dimmed");
  Commands::TogglePauseWorkspace(monitor);
  check(!f.Load().PausedLayout(), "and Pause Tiling has nothing to pause there");
  g_wm.managementMode = ManagementMode::Automatic;
  check(TrayUi::IconLayoutFor(f.key, &dimmed) == TileLayout::Dwindle && !dimmed,
        "an empty workspace in Automatic mode isn't dimmed");
  g_wm.managementMode = ManagementMode::Manual;
  empty.SetLayout(TileLayout::Floating);
  g_workspaces.Save(f.key, empty);
  check(TrayUi::IconLayoutFor(f.key, &dimmed) == TileLayout::Floating && !dimmed,
        "nor is the Floating layout, whatever the mode");

  // Choosing the Floating layout enters it as a pause does: a window with a
  // remembered frame goes there, one without stays where it is.
  Workspace tiled;
  tiled.SetLayout(TileLayout::Columns);
  for (HWND window : {f.hwnd, second}) {
    tiled.AdmitTiled(FloatingWindowFixture::Record(window));
    tiled.MarkSettled(window);
  }
  const RECT spot{f.workArea.left - 30, f.workArea.top + 80, f.workArea.right + 130, f.workArea.top + 430};
  tiled.RememberFloatingGeometry(second, spot, f.metrics.dpi);
  g_workspaces.Save(f.key, tiled);
  Placement::ArrangeWorkspace(f.key);
  const RECT stayingTile = FloatingWindowFixture::Frame(f.hwnd);
  Commands::SetCurrentWorkspaceLayout(TileLayout::Floating, monitor);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(second), spot, 1),
        "switching to Floating restores a reachable frame wider than the work area");
  check(Layout::RectsNear(FloatingWindowFixture::Frame(f.hwnd), stayingTile, 1) &&
            EqualRect(&f.Load().Find(f.hwnd)->floatingFrame->rect, &stayingTile),
        "and leaves one without where it is, remembering that, rather than centring it");

  // The body is still on this monitor, but the top of the window is above
  // every display and cannot be grabbed after a display change.
  const LONG offscreenTop = GetSystemMetrics(SM_YVIRTUALSCREEN) - SharedGeometry::ScaleDip(80, f.metrics.dpi);
  const RECT unreachable{f.workArea.left + 70, offscreenTop, f.workArea.left + 570, f.workArea.top + 350};
  tiled.RememberFloatingGeometry(second, unreachable, f.metrics.dpi);
  g_workspaces.Save(f.key, tiled);
  Placement::ArrangeWorkspace(f.key);
  Commands::SetCurrentWorkspaceLayout(TileLayout::Floating, monitor);
  const RECT recovered = FloatingWindowFixture::Frame(second);
  const RECT clamped = SharedGeometry::ClampToArea(recovered, f.workArea);
  check(Layout::RectsNear(recovered, clamped, 1) &&
            SharedGeometry::Width(recovered) == SharedGeometry::Width(unreachable),
        "switching to Floating recovers a frame with an unreachable top edge");

  tiled.RememberFloatingGeometry(second, spot, f.metrics.dpi);
  ShowWindow(second, SW_SHOWMINNOACTIVE);
  check(tiled.Suspend(second, SuspensionReason::Minimized), "suspend a window before switching to Floating");
  g_workspaces.Save(f.key, tiled);
  Commands::SetCurrentWorkspaceLayout(TileLayout::Floating, monitor);
  ShowWindow(second, SW_SHOWNOACTIVATE);
  Workspace floatingWithSuspendedWindow = f.Load();
  check(floatingWithSuspendedWindow.Restore(second), "return the suspended window to the Floating layout");
  g_workspaces.Save(f.key, floatingWithSuspendedWindow);
  Placement::ArrangeWorkspace(f.key);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(second), spot, 1),
        "a window restored after switching to Floating also gets its reachable saved frame");

  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u pause workspace checks.\n", check.passed);
}

// Floating a layout member (Float Focused, a rule's Float, a drag) and tiling a
// floating window (a rule's Tile). Real invisible windows, really placed.
static void RunFloatAndTileWindowTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND second = f.CreateTestWindow(nullptr);

  auto seed = [&](TileLayout layout) {
    Workspace workspace;
    workspace.SetLayout(layout);
    for (HWND window : {f.hwnd, second}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
  };

  // In a tiled layout the arrangement places the floated window (ADR 0005).
  seed(TileLayout::Columns);
  const RECT tile = FloatingWindowFixture::Frame(second);
  {
    Workspace workspace = f.Load();
    check(Reconcile::FloatTiledWindow(
              f.key, workspace, second,
              Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::CenterWithFloatingSize}),
          "float a tiled window");
  }
  {
    const Workspace floated = f.Load();
    const WindowRecord* record = floated.Find(second);
    check(record && record->state == ManageState::Floating && !record->pendingFloatingPlacement &&
              !Layout::RectsNear(FloatingWindowFixture::Frame(second), tile, 1),
          "in a tiled layout it floats and the arrangement places it");
  }

  // Float Focused in Manual mode puts a tiled window back where the user left
  // it before tiling, and keeps that frame for a second Tile Workspace; in
  // Automatic mode it centers the window.
  {
    const RECT before{f.workArea.left + 70, f.workArea.top + 80, f.workArea.left + 570, f.workArea.top + 430};
    seed(TileLayout::Columns);
    Workspace workspace = f.Load();
    workspace.RememberFloatingGeometry(second, before, f.metrics.dpi);  // As Tile Workspace records it.
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    check(!Layout::RectsNear(FloatingWindowFixture::Frame(second), before, 1), "the window is on its tile");
    workspace = f.Load();
    check(Reconcile::FloatTiledWindow(f.key, workspace, second, Commands::FloatFocusedPlacement()),
          "Float Focused in Manual mode");
    const Workspace floated = f.Load();
    const WindowRecord* record = floated.Find(second);
    check(Layout::RectsNear(FloatingWindowFixture::Frame(second), before, 1) && record &&
              EqualRect(&record->floatingFrame->rect, &before),
          "in Manual mode Float Focused returns the window to its frame from before tiling, and keeps it");
    g_wm.managementMode = ManagementMode::Automatic;
    check(Commands::FloatFocusedPlacement().intent == Placement::FloatingPlacementIntent::CenterWithFloatingSize,
          "in Automatic mode Float Focused centers the window");
    g_wm.managementMode = ManagementMode::Manual;
  }

  // In the Floating layout it already floats: it isn't moved, only marked.
  seed(TileLayout::Floating);
  const RECT member = FloatingWindowFixture::Frame(second);
  {
    Workspace workspace = f.Load();
    check(Reconcile::FloatTiledWindow(
              f.key, workspace, second,
              Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::CenterWithFloatingSize}),
          "float a member of the Floating layout");
  }
  {
    const Workspace marked = f.Load();
    const WindowRecord* record = marked.Find(second);
    check(record && record->state == ManageState::Floating && record->floatingFrame &&
              EqualRect(&record->floatingFrame->rect, &member) &&
              Layout::RectsNear(FloatingWindowFixture::Frame(second), member, 1),
          "in the Floating layout it stays where it is, marked as floating");
  }

  // A Floating-layout member MultiWM has just placed doesn't move when floated,
  // so the hold on that placement stays: the app's snap-back is still undone.
  // (A fresh lease: one left from the placement above keeps its deadline.)
  seed(TileLayout::Floating);
  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(second, f.workArea.left + 20, f.workArea.top + 20, 400, 300);
  {
    Workspace workspace = f.Load();
    check(Placement::PlaceFloatingWindowByHint(
              f.key, workspace, second,
              Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::NewWindowCenter}) &&
              FloatingWindowFixture::Lease(second),
          "a Floating-layout member is placed and held");
    g_workspaces.Save(f.key, workspace);
    check(Reconcile::FloatTiledWindow(
              f.key, workspace, second,
              Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::CenterWithFloatingSize}),
          "float the member just placed");
  }
  {
    const RECT held = FloatingWindowFixture::Frame(second);
    check(FloatingWindowFixture::Lease(second) != nullptr, "floating it keeps the hold on that placement");
    FloatingWindowFixture::AppMove(second, held.left + 40, held.top + 30, Layout::RectWidth(held),
                                   Layout::RectHeight(held));
    RunLeaseRepair(second);
    check(Layout::RectsNear(FloatingWindowFixture::Frame(second), held), "and the app's snap-back is put back");
  }
  FloatingWindowFixture::ClearLeases();

  // A rule's Tile action on a minimized floating window keeps its floating
  // frame: the minimized frame is offscreen.
  const RECT spot{f.workArea.left + 60, f.workArea.top + 50, f.workArea.left + 560, f.workArea.top + 400};
  {
    Workspace workspace = f.Load();
    workspace.RememberFloatingGeometry(second, spot, f.metrics.dpi);
    g_workspaces.Save(f.key, workspace);
  }
  ShowWindow(second, SW_SHOWMINNOACTIVE);
  Reconcile::TileFloatingWindow(second);
  {
    const Workspace tiled = f.Load();
    const WindowRecord* record = tiled.Find(second);
    check(record && EqualRect(&record->floatingFrame->rect, &spot),
          "tiling a minimized floating window keeps its floating frame");
    check(record && record->state == ManageState::Suspended &&
              record->suspensionReason == SuspensionReason::Minimized &&
              tiled.LogicalIndex(second) != Workspace::kNotFound && !tiled.IsTiled(second),
          "and it joins minimized, with its slot kept and no tile planned until it is restored");
  }
  ShowWindow(second, SW_SHOWNOACTIVATE);

  // Switching to Manual mode returns a window waiting for overflow routing to
  // tiling: Manual mode routes no overflow, so it would stay floating.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    workspace.AdmitTiled(FloatingWindowFixture::Record(f.hwnd));
    workspace.MarkSettled(f.hwnd);
    workspace.AdmitTiled(FloatingWindowFixture::Record(second));
    workspace.Float(second);
    g_workspaces.Save(f.key, workspace);
    g_wm.managementMode = ManagementMode::Automatic;
    g_wm.overflow.queue.push_back({.hwnd = second, .processId = GetCurrentProcessId(),
                                   .tilingGeneration = workspace.Find(second)->tilingGeneration});
    RuntimeLifecycle::SetWindowManagementMode(ManagementMode::Manual);
    check(f.Load().IsTiled(second) && g_wm.overflow.queue.empty(),
          "switching to Manual mode tiles a window that was waiting for overflow routing");
  }

  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u float and tile window checks.\n", check.passed);
}

// A window taken off its tile gets a floating spot, also when the overflow move
// that took it off fails and the window is returned to its desktop: it isn't
// left at its old tile, over the windows that close the gap.
// One pass over a snapshot admits each window as it is: tiled, or suspended
// with its slot reserved. After focused keeps the suspended ones' order.
static void RunSnapshotAdmissionTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND last = f.CreateTestWindow(nullptr);
  const HWND minimized = f.CreateTestWindow(nullptr);
  const HWND alsoMinimized = f.CreateTestWindow(nullptr);
  const HWND arrival = f.CreateTestWindow(nullptr);
  const HWND hidden = f.CreateTestWindow(nullptr);
  ShowWindow(minimized, SW_SHOWMINNOACTIVE);
  f.Cloak(hidden, true);
  // Fixture windows are tool windows, which no snapshot lists. For a moment, the
  // styles of an app window; put back before an installed MultiWM can look.
  auto listed = [](HWND hwnd, Platform::Windows::SnapshotWindows which) {
    const LONG_PTR style = SetWindowLongPtrW(hwnd, GWL_STYLE, GetWindowLongPtrW(hwnd, GWL_STYLE) | WS_SIZEBOX);
    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle & ~static_cast<LONG_PTR>(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE));
    const bool result = Platform::Windows::IsSnapshotWindow(hwnd, which);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle);
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);
    return result;
  };
  using Platform::Windows::SnapshotWindows;
  check(listed(minimized, SnapshotWindows::Visible) && !listed(minimized, SnapshotWindows::ActiveOrCloaked) &&
            listed(arrival, SnapshotWindows::Active) && !listed(hidden, SnapshotWindows::Active),
        "only a snapshot of every visible window lists a minimized one");
  const auto position = g_settings.automaticNewWindowPosition;
  for (const TileLayout layout : {TileLayout::Columns, TileLayout::Bsp}) {
    for (const bool afterFocused : {true, false}) {
      g_settings.automaticNewWindowPosition =
          afterFocused ? AutomaticNewWindowPosition::AfterFocused : AutomaticNewWindowPosition::LastSlot;
      Workspace workspace;
      workspace.SetLayout(layout);
      for (HWND window : {f.hwnd, last}) workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.RememberFocusedWindow(f.hwnd);
      const auto admitted =
          Reconcile::AdmitSnapshot(workspace, {minimized, f.hwnd, hidden, arrival}, true);
      check(admitted.size() == 2 && !workspace.HasRecord(hidden) && workspace.IsTiled(arrival) &&
                workspace.Find(minimized)->suspensionReason == SuspensionReason::Minimized,
            "a snapshot admits unknown windows as they are, and no cloaked one");
      check(!afterFocused || (workspace.LogicalIndex(minimized) == 1 && workspace.TiledIndex(arrival) == 1),
            "After focused puts both kinds of arrival right after the focused tile");
      check(workspace.Validate(f.key), "the admitted workspace is valid");
    }
  }
  g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::AfterFocused;
  Workspace burst;
  burst.SetLayout(TileLayout::Columns);
  for (HWND window : {f.hwnd, last}) burst.AdmitTiled(FloatingWindowFixture::Record(window));
  burst.RememberFocusedWindow(f.hwnd);
  ShowWindow(alsoMinimized, SW_SHOWMINNOACTIVE);
  Reconcile::AdmitSnapshot(burst, {minimized, alsoMinimized}, true);
  check(burst.LogicalIndex(minimized) == 1 && burst.LogicalIndex(alsoMinimized) == 2 && burst.LogicalIndex(last) == 3,
        "suspended arrivals keep the snapshot's order after the focused tile");
  g_settings.automaticNewWindowPosition = position;
  std::printf("Passed snapshot admission checks.\n");
}

static void RunOverflowRollbackSpotTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND second = f.CreateTestWindow(nullptr);
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    for (HWND window : {f.hwnd, second}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
  }
  Placement::ArrangeWorkspace(f.key);
  const RECT tile = FloatingWindowFixture::Frame(second);
  // Overflow floats it in place before routing it (FloatAutomaticOverflowWindow).
  {
    Workspace workspace = f.Load();
    check(workspace.Float(second), "overflow floats the window in place");
    g_workspaces.Save(f.key, workspace);
  }
  Placement::ArrangeWorkspace(f.key);
  const std::optional<DWORD> inputTick = Platform::Input::LastInputTick();
  check(inputTick.has_value(), "read the last input time");
  // The move failed; the window is still on its source desktop. No target
  // desktop was created, so there is none to clean up.
  g_wm.overflow.follow = {second, GetCurrentProcessId(), f.key.desktopId, GUID{}, tile, 0, inputTick.value_or(0)};
  const PendingDesktopFollow failed = g_wm.overflow.follow;
  // The user drags it first: the move is cancelled, and nothing is rolled back.
  g_wm.CancelPendingWindowMoves(second);
  const RECT dropped = FloatingWindowFixture::Frame(second);
  Reconcile::RollbackOverflowMove(failed);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(second), dropped, 0), "a cancelled overflow move isn't rolled back");
  g_wm.overflow.follow = failed;
  Reconcile::RollbackOverflowMove(failed);
  const Workspace after = f.Load();
  const WindowRecord* record = after.Find(second);
  check(record && record->state == ManageState::Floating && !record->pendingFloatingPlacement &&
            IsCenteredIn(FloatingWindowFixture::Frame(second), f.center) && FloatingWindowFixture::Lease(second),
        "a failed overflow move centers the window it returns, and holds it there");

  g_wm.overflow.follow = {};

  // Requests that must wait (a cloaked window can't be routed) stay queued in
  // their order; one whose window has left overflow's float is dropped.
  const HWND third = f.CreateTestWindow(nullptr);
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    for (HWND window : {f.hwnd, second, third}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      if (window != f.hwnd) workspace.Float(window);
    }
    g_workspaces.Save(f.key, workspace);
    f.Cloak(second, true);
    f.Cloak(third, true);
    for (HWND window : {second, f.hwnd, third}) {
      g_wm.overflow.queue.push_back({.hwnd = window, .processId = GetCurrentProcessId(),
                                     .sourceDesktop = f.key.desktopId, .sourceMonitorId = f.key.monitor.deviceId,
                                     .tilingGeneration = workspace.Find(window)->tilingGeneration});
    }
  }
  g_wm.managementMode = ManagementMode::Automatic;
  Reconcile::ProcessWindowOverflow();
  check(g_wm.overflow.queue.size() == 2 && g_wm.overflow.queue[0].hwnd == second &&
            g_wm.overflow.queue[1].hwnd == third,
        "requests that wait stay queued in order, and a tiled window's is dropped");
  g_wm.managementMode = ManagementMode::Manual;
  g_wm.overflow.queue.clear();
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u overflow rollback spot checks.\n", check.passed);
}

// A window that leaves its place in a workspace, whatever moved it, loses the
// lease and settling recovery tied to that place when the workspace is saved
// (Placement::DiscardProofsOfDepartures). Any other save keeps them.
static void RunDepartureProofTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  const RECT frame = FloatingWindowFixture::Frame(hwnd);
  auto save = [&](auto&& change) {
    Workspace workspace = f.Load();
    change(workspace);
    g_workspaces.Save(f.key, workspace);
  };
  auto hold = [&](TileLayout layout) {
    f.Seed(layout);
    FloatingWindowFixture::ClearLeases();
    Placement::g_pendingProofs.DiscardSettlingRecovery(hwnd);
    const auto kind = layout == TileLayout::Floating ? Placement::ConformanceLeaseKind::Floating
                                                     : Placement::ConformanceLeaseKind::Tiled;
    Placement::BeginConformanceLease(hwnd, frame, false, nullptr, kind);
    Placement::g_pendingProofs.RememberSettlingRecovery(hwnd, Placement::SettlingRecovery{f.key, f.Load(), 0});
  };
  auto lease = [&] { return FloatingWindowFixture::Lease(hwnd) != nullptr; };
  auto recovery = [&] { return Placement::g_pendingProofs.FindSettlingRecovery(hwnd) != nullptr; };

  hold(TileLayout::Columns);
  save([&](Workspace& workspace) { workspace.RememberFocusedWindow(hwnd); });
  check(lease() && recovery(), "a save that leaves the window on its tile keeps its proofs");

  hold(TileLayout::Columns);
  save([&](Workspace& workspace) { workspace.Float(hwnd); });
  check(!lease() && !recovery(), "floating a tiled window ends its lease and its settling recovery");

  hold(TileLayout::Columns);
  save([&](Workspace& workspace) { workspace.EnforceAlwaysFloating(hwnd); });
  check(!lease() && !recovery(), "Always Float taking a window off its tile ends them too");

  hold(TileLayout::Columns);
  save([&](Workspace& workspace) { workspace.Suspend(hwnd, SuspensionReason::Minimized); });
  check(!lease() && !recovery(), "a suspended window loses its tile's lease");

  hold(TileLayout::Columns);
  save([&](Workspace& workspace) { workspace.SetLayout(TileLayout::Floating); });
  check(!lease(), "switching to the Floating layout ends the tile's lease");

  hold(TileLayout::Floating);
  save([&](Workspace& workspace) { workspace.Float(hwnd); });
  check(lease(), "in the Floating layout, Float keeps the floating lease: the window keeps its place");

  hold(TileLayout::Columns);
  save([&](Workspace& workspace) { workspace.Forget(hwnd); });
  check(!lease() && !recovery(), "a forgotten window loses its proofs");

  // Another workspace saving an out-of-date copy with this window in it doesn't
  // take the window, or its proofs.
  hold(TileLayout::Columns);
  DesktopMonitorKey other = f.key;
  other.desktopId.Data1 ^= 0x5A5A5A5Au;
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    workspace.AdmitTiled(FloatingWindowFixture::Record(hwnd));
    g_workspaces.Save(other, workspace);
  }
  check(lease() && recovery() && g_workspaces.OwnerOf(hwnd) == f.key, "an out-of-date copy doesn't end them");
  check(Reconcile::MigrateManagedWindow(hwnd, other) && g_workspaces.OwnerOf(hwnd) == other && !lease() && !recovery(),
        "moving to another workspace does");
  Reconcile::ForgetWindow(hwnd);
  Placement::g_pendingProofs.DiscardSettlingRecovery(hwnd);
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u departure proof checks.\n", check.passed);
}

// An arrangement while the user drags a tiled window (another window opened, a
// size-limit retry, a lease deadline) leaves the dragged window where it is.
static void RunDraggedWindowPlacementTests() {
  CheckCounter check;
  FloatingWindowFixture fixture(check);
  const HWND other = fixture.CreateTestWindow(nullptr);
  fixture.Seed(TileLayout::MasterStack);
  Workspace workspace = fixture.Load();
  check(workspace.AdmitTiled(FloatingWindowFixture::Record(other)), "admit a second tiled window");
  workspace.MarkSettled(other);
  g_workspaces.Save(fixture.key, workspace);
  Placement::ArrangeWorkspace(fixture.key);

  auto windowRect = [](HWND window) {
    RECT rect{};
    GetWindowRect(window, &rect);
    return rect;
  };
  // Mid-drag: the gesture has started and the window is under the cursor.
  Gestures::g_moveSize.startRects[fixture.hwnd] = windowRect(fixture.hwnd);
  FloatingWindowFixture::AppMove(fixture.hwnd, fixture.workArea.left + 300, fixture.workArea.top + 200, 500, 400);
  const RECT dragged = windowRect(fixture.hwnd);
  Placement::ArrangeWorkspace(fixture.key);
  const RECT duringDrag = windowRect(fixture.hwnd);
  check(EqualRect(&dragged, &duringDrag), "arranging leaves a window being dragged in place");
  check(fixture.Load().IsTiled(fixture.hwnd), "the dragged window keeps its slot");

  Gestures::ClearMoveSizeSamples(fixture.hwnd);
  Placement::ArrangeWorkspace(fixture.key);
  const RECT afterDrag = windowRect(fixture.hwnd);
  check(!EqualRect(&dragged, &afterDrag), "after the gesture the window returns to its tile");

  // A layout change while the window is dragged moves its tile, so it ends the
  // drag: the window goes to its new tile instead of waiting for a stale drop.
  Gestures::g_moveSize.startRects[fixture.hwnd] = afterDrag;
  FloatingWindowFixture::AppMove(fixture.hwnd, fixture.workArea.left + 300, fixture.workArea.top + 200, 500, 400);
  const RECT draggedBeforeLayoutChange = windowRect(fixture.hwnd);
  Commands::SetCurrentWorkspaceLayout(TileLayout::Rows, fixture.key.ResolveMonitor());
  const RECT afterLayoutChange = windowRect(fixture.hwnd);
  check(fixture.Load().Layout() == TileLayout::Rows && !Gestures::IsMoveSizeGestureInProgress(fixture.hwnd) &&
            !EqualRect(&draggedBeforeLayoutChange, &afterLayoutChange),
        "a layout change mid-drag ends the drag of a window whose tile it moves");

  // A window that stops being tracked mid-drag takes its drop preview with it:
  // its end event may never reach the preview (Drag Moves Its Owner).
  Gestures::g_moveSize.startRects[fixture.hwnd] = afterDrag;
  DragPreview::g_drag.emplace(DragPreview::DragSession{
      fixture.hwnd, fixture.hwnd, fixture.key.ResolveMonitor(), fixture.key, afterDrag, {}, {}, {}, {}});
  Reconcile::ForgetManagedWindow(other);
  check(DragPreview::g_drag.has_value(), "another window leaving keeps the drop preview");
  Reconcile::ForgetManagedWindow(fixture.hwnd);
  check(!DragPreview::g_drag, "the dragged window leaving ends its drop preview");
  Overlay::Shutdown();
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u dragged window placement checks.\n", check.passed);
}

// Every window an arrangement moves is announced to the animation mod, before
// the first one moves; one in place, dragged or cloaked isn't.
static std::vector<HWND> g_announcedMoves;
static HWND g_firstPlaced = nullptr;
static size_t g_announcedBeforePlacing = 0;

static void DrainAnnouncedMoves(HWND animator) {
  MSG message;
  while (PeekMessageW(&message, animator, AnimationProtocol::kPrepareMoveMsg, AnimationProtocol::kPrepareMoveMsg,
                      PM_REMOVE)) {
    g_announcedMoves.push_back(reinterpret_cast<HWND>(message.wParam));
  }
}

static void RunAnnouncedMoveTests() {
  CheckCounter check;
  WNDCLASSW animatorClass{};
  animatorClass.lpfnWndProc = DefWindowProcW;
  animatorClass.hInstance = GetModuleHandleW(nullptr);
  animatorClass.lpszClassName = AnimationProtocol::kAnimatorClass;
  check(RegisterClassW(&animatorClass) != 0, "register a stand-in for the animation mod's window class");
  static HWND animator = nullptr;
  animator = CreateWindowExW(0, animatorClass.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr,
                             animatorClass.hInstance, nullptr);
  check(animator != nullptr, "create the stand-in window");
  {
    FloatingWindowFixture fixture(check);
    const HWND second = fixture.CreateTestWindow(nullptr);
    const HWND third = fixture.CreateTestWindow(nullptr);
    fixture.Seed(TileLayout::Columns);
    Workspace workspace = fixture.Load();
    for (HWND window : {second, third}) {
      check(workspace.AdmitTiled(FloatingWindowFixture::Record(window)), "admit another tiled window");
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(fixture.key, workspace);

    // Counts what was announced when the first window is placed.
    const Placement::WindowPort savedPort = Placement::g_windowPort;
    Placement::g_windowPort.place = [](HWND hwnd, bool canMove, const RECT& target, bool positionOnly,
                                       const WindowConstraints* limitsQuery) {
      if (!g_firstPlaced) {
        g_firstPlaced = hwnd;
        DrainAnnouncedMoves(animator);
        g_announcedBeforePlacing = g_announcedMoves.size();
      }
      return Platform::Windows::PlaceWindowChecked(hwnd, canMove, target, positionOnly, limitsQuery);
    };
    auto arrange = [&] {
      g_announcedMoves.clear();
      g_firstPlaced = nullptr;
      g_announcedBeforePlacing = 0;
      Placement::ArrangeWorkspace(fixture.key);
      DrainAnnouncedMoves(animator);
    };
    auto announced = [](HWND window) { return std::ranges::count(g_announcedMoves, window) == 1; };

    arrange();
    check(announced(fixture.hwnd) && announced(second) && announced(third) && g_announcedMoves.size() == 3,
          "each window that moves is announced once");
    check(g_announcedBeforePlacing == 3, "all are announced before the first is placed");
    arrange();
    check(g_announcedMoves.empty(), "windows already in place aren't announced");

    FloatingWindowFixture::AppMove(fixture.hwnd, fixture.workArea.left + 300, fixture.workArea.top + 200, 500, 400);
    FloatingWindowFixture::AppMove(second, fixture.workArea.left + 350, fixture.workArea.top + 200, 500, 400);
    FloatingWindowFixture::AppMove(third, fixture.workArea.left + 400, fixture.workArea.top + 200, 500, 400);
    Gestures::g_moveSize.startRects[second] = FloatingWindowFixture::Frame(second);
    fixture.Cloak(third, true);
    arrange();
    check(announced(fixture.hwnd) && g_announcedMoves.size() == 1, "a dragged or cloaked window isn't announced");
    fixture.Cloak(third, false);
    Gestures::ClearMoveSizeSamples(second);
    Placement::g_windowPort = savedPort;
  }
  DestroyWindow(animator);
  UnregisterClassW(animatorClass.lpszClassName, animatorClass.hInstance);
  std::printf("Passed %u announced move checks.\n", check.passed);
}

// Exercise completed BSP drags against actual displayed tiles, including
// the constraint preflight that restores the old layout after a rejected drop.
static void RunBspDragTests() {
  CheckCounter check;
  const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  check(SUCCEEDED(com), "initialize COM for the retained preview tests");
  FloatingWindowFixture fixture(check);
  const HWND source = fixture.hwnd;
  const HWND target = fixture.CreateTestWindow(nullptr);
  const HWND sibling = fixture.CreateTestWindow(nullptr);
  const bool savedToasts = TrayUi::g_preferences.showToasts;
  TrayUi::g_preferences.showToasts = false;
  g_settings.mouseMoveBehavior = MouseMoveBehavior::Swap;
  g_settings.bspSplitEdgePercent = SettingsState{}.bspSplitEdgePercent;
  g_settings.adaptiveDwindleSlots = 0;
  g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;

  fixture.Seed(TileLayout::Bsp);
  Workspace initial = fixture.Load();
  for (HWND window : {target, sibling}) {
    check(initial.AdmitTiled(FloatingWindowFixture::Record(window)), "admit a BSP drag test window");
    initial.MarkSettled(window);
  }
  g_workspaces.Save(fixture.key, initial);
  Placement::ArrangeWorkspace(fixture.key);
  initial = fixture.Load();
  const RECT originalSourceFrame = FloatingWindowFixture::Frame(source);
  const bool landscape = Layout::FirstSplitAxis(fixture.workArea) == Layout::Axis::X;
  using Zone = Commands::TileDropZone;
  const Zone splitEdge = landscape ? Zone::Bottom : Zone::Right;
  const Zone fittingEdge = landscape ? Zone::Right : Zone::Bottom;
  auto dropOnto = [&](HWND dragged, HWND destination, Zone zone = Zone::Center) {
    Workspace workspace = fixture.Load();
    const RECT frame = FloatingWindowFixture::Frame(destination);
    MoveSizeGesture gesture;
    gesture.hasDropPoint = true;
    gesture.dropPoint = SharedGeometry::RectCenter(frame);
    if (zone == Zone::Left) gesture.dropPoint.x = frame.left;
    if (zone == Zone::Right) gesture.dropPoint.x = frame.right - 1;
    if (zone == Zone::Top) gesture.dropPoint.y = frame.top;
    if (zone == Zone::Bottom) gesture.dropPoint.y = frame.bottom - 1;
    Commands::HandleUserMove(fixture.key, workspace, dragged, gesture, fixture.workArea);
    return fixture.Load();
  };

  const RECT tile{0, 0, 200, 100};
  check(Commands::PickTileDropZone(tile, {100, 50}, 25) == Zone::Center &&
            Commands::PickTileDropZone(tile, {10, 50}, 25) == Zone::Left &&
            Commands::PickTileDropZone(tile, {190, 50}, 25) == Zone::Right &&
            Commands::PickTileDropZone(tile, {100, 5}, 25) == Zone::Top &&
            Commands::PickTileDropZone(tile, {100, 95}, 25) == Zone::Bottom,
        "the BSP drag zone selects the nearest edge or the center");
  check(Commands::PickTileDropZone(tile, {10, 50}, 0) == Zone::Center &&
            Commands::PickTileDropZone(tile, {100, 50}, 50) != Zone::Center,
        "the edge-size slider can disable or fill the split zones");
  const Platform::Monitors::WorkspaceMetrics portrait{{0, 0, 600, 1000}, 96, 0};
  for (const Zone accepted : {Zone::Top, Zone::Bottom}) {
    Workspace vertical;
    vertical.SetLayout(TileLayout::Bsp);
    if (accepted == Zone::Top) {
      vertical.AdmitTiled(FloatingWindowFixture::Record(target));
      vertical.AdmitTiled(FloatingWindowFixture::Record(source), target);
      vertical.AdmitTiled(FloatingWindowFixture::Record(sibling), target);
    } else {
      vertical.AdmitTiled(FloatingWindowFixture::Record(source));
      vertical.AdmitTiled(FloatingWindowFixture::Record(sibling), source);
      vertical.AdmitTiled(FloatingWindowFixture::Record(target), sibling);
    }
    vertical.SetBspSplitDirection(vertical.Bsp().Parent(vertical.Bsp().FindLeaf(target)), Layout::Axis::Y);
    const Zone rejected = accepted == Zone::Top ? Zone::Bottom : Zone::Top;
    check(Commands::PlanTiledDropPreview(vertical, source, {target, accepted}, portrait) &&
              !Commands::PlanTiledDropPreview(vertical, source, {target, rejected}, portrait),
          "only the vertical side that overlaps the requested edge can split");
  }

  // Replay the LocalSend and Bitwarden diagnostic in physical pixels.
  Workspace adaptiveDrop;
  adaptiveDrop.SetLayout(TileLayout::Bsp);
  adaptiveDrop.AdmitTiled(FloatingWindowFixture::Record(sibling));
  adaptiveDrop.AdmitTiled(FloatingWindowFixture::Record(target), sibling);
  adaptiveDrop.AdmitTiled(FloatingWindowFixture::Record(source), sibling);
  adaptiveDrop.UpdateConstraints(sibling, {802, 542, 192, true});
  adaptiveDrop.UpdateConstraints(source, {778, 989, 192, true});
  adaptiveDrop.UpdateConstraints(target, {1178, 1190, 192, true});
  const Platform::Monitors::WorkspaceMetrics reportedMetrics{{14, 14, 3058, 1804}, 192, 14};
  g_settings.adaptiveDwindleSlots = 2;
  g_settings.adaptiveDwindlePercentage = 20;
  const auto leftDrop = Commands::PlanTiledDropPreview(adaptiveDrop, source, {target, Zone::Left}, reportedMetrics);
  const auto rightDrop = Commands::PlanTiledDropPreview(adaptiveDrop, source, {target, Zone::Right}, reportedMetrics);
  const RECT expectedLeft{1088, 14, 1866, 1804};
  const RECT expectedRight{2280, 14, 3058, 1804};
  check(leftDrop && rightDrop && EqualRect(&leftDrop->dragged, &expectedLeft) &&
            EqualRect(&rightDrop->dragged, &expectedRight) &&
            Layout::RectWidth(leftDrop->affected) == 1178 && Layout::RectWidth(rightDrop->affected) == 1178,
        "both edges can borrow space within the adaptive limit and preview the chosen side");
  g_settings.adaptiveDwindleSlots = 0;
  check(!Commands::PlanTiledDropPreview(adaptiveDrop, source, {target, Zone::Left}, reportedMetrics) &&
            !Commands::PlanTiledDropPreview(adaptiveDrop, source, {target, Zone::Right}, reportedMetrics),
        "an edge drop cannot borrow space beyond the configured adaptive range");

  Workspace offEdge;
  offEdge.SetLayout(TileLayout::Bsp);
  offEdge.AdmitTiled(FloatingWindowFixture::Record(source));
  offEdge.AdmitTiled(FloatingWindowFixture::Record(target), source);
  offEdge.AdmitTiled(FloatingWindowFixture::Record(sibling), target);
  offEdge.SetBspSplitDirection(offEdge.Bsp().Parent(offEdge.Bsp().FindLeaf(target)), Layout::Axis::X);
  const Platform::Monitors::WorkspaceMetrics offEdgeMetrics{{0, 0, 1000, 600}, 96, 0};
  check(offEdge.StepTiledSize(offEdgeMetrics.workArea, 0, offEdge.TiledIndex(source), false, 20),
        "put the original target at x=300 to x=650");
  Workspace offEdgeCandidate = offEdge;
  std::vector<RECT> offEdgeRects;
  check(Commands::PrepareTiledDrop(offEdgeCandidate, source, {target, Zone::Right}, offEdgeMetrics.workArea) ==
            Placement::UserLayoutMutationKind::BspMerge &&
            Layout::BuildWorkspaceLayoutPlan(offEdgeCandidate, offEdgeMetrics.workArea, 0, &offEdgeRects) ==
                Layout::LayoutPlanStatus::Success &&
            offEdgeRects[offEdgeCandidate.TiledIndex(source)].right == 500 &&
            !Commands::PlanTiledDropPreview(offEdge, source, {target, Zone::Right}, offEdgeMetrics),
        "a split that overlaps the original tile away from the requested edge is rejected");

  for (const Zone zone : {Zone::Left, Zone::Top}) {
    Workspace leadingSplit = initial;
    check(Commands::PrepareTiledDrop(leadingSplit, source, {target, zone}, fixture.workArea) ==
              Placement::UserLayoutMutationKind::BspMerge &&
              leadingSplit.TiledIndex(source) + 1 == leadingSplit.TiledIndex(target),
          "dropping on a leading edge puts the dragged window first in the split");
  }
  Workspace expectedCenterSwap = initial;
  check(expectedCenterSwap.SwapTiled(source, target), "prepare a center swap across BSP branches");
  const auto centerPreview = Commands::PlanTiledDropPreview(initial, source, {target, Zone::Center}, fixture.metrics);
  const Workspace centerSwapped = dropOnto(source, target);
  const RECT afterCenterSwap = FloatingWindowFixture::Frame(source);
  const RECT affectedAfterSwap = FloatingWindowFixture::Frame(target);
  check(centerSwapped.HasSameLayoutStateAs(expectedCenterSwap) && centerPreview &&
            EqualRect(&centerPreview->dragged, &afterCenterSwap) &&
            EqualRect(&centerPreview->affected, &affectedAfterSwap),
        "a center drop previews both sides of the swap across BSP branches");
  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, initial);
  Placement::ArrangeWorkspace(fixture.key);

  const auto offTargetRejections = Diagnostics::g_runtime.counters.rejectedOrderCommands;
  check(dropOnto(target, source, splitEdge).HasSameLayoutStateAs(initial) &&
            Diagnostics::g_runtime.counters.rejectedOrderCommands == offTargetRejections + 1,
        "removing the dragged leaf cannot move it to a different tile while merging");

  // The target fits its current half. Trying to divide it along the next axis
  // would leave it less than the minimum it now reports.
  static POINT reportedMinimum;
  static WNDPROC originalProcedure;
  const LONG sourceWidth = Layout::RectWidth(fixture.workArea);
  const LONG sourceHeight = Layout::RectHeight(fixture.workArea);
  reportedMinimum = landscape ? POINT{3 * sourceWidth / 8, 3 * sourceHeight / 4}
                            : POINT{3 * sourceWidth / 4, 3 * sourceHeight / 8};
  const WNDPROC reportMinimum = [](HWND window, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
    if (message == WM_GETMINMAXINFO) {
      reinterpret_cast<MINMAXINFO*>(lparam)->ptMinTrackSize = reportedMinimum;
      return 0;
    }
    return CallWindowProcW(originalProcedure, window, message, wparam, lparam);
  };
  originalProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(target, GWLP_WNDPROC,
                                                                  reinterpret_cast<LONG_PTR>(reportMinimum)));
  check(originalProcedure != nullptr, "install the target's minimum-size procedure");
  const auto rejectedOrders = Diagnostics::g_runtime.counters.rejectedOrderCommands;
  FloatingWindowFixture::AppMove(source, originalSourceFrame.left + 15, originalSourceFrame.top,
                                Layout::RectWidth(originalSourceFrame), Layout::RectHeight(originalSourceFrame));
  check(dropOnto(source, target, splitEdge).HasSameLayoutStateAs(initial) &&
            Diagnostics::g_runtime.counters.rejectedOrderCommands == rejectedOrders + 1 &&
            Layout::RectsNear(FloatingWindowFixture::Frame(source), originalSourceFrame),
        "an infeasible merge is rejected and the dragged window snaps back");
  if (landscape) reportedMinimum.x = 1;
  else reportedMinimum.y = 1;
  Workspace previewWorkspace = fixture.Load();
  previewWorkspace.UpdateConstraints(target, {reportedMinimum.x, reportedMinimum.y, fixture.metrics.dpi, true});
  for (const Zone blockedEdge : {splitEdge, landscape ? Zone::Top : Zone::Left}) {
    const auto rejectedBefore = Diagnostics::g_runtime.counters.rejectedOrderCommands;
    check(!Commands::PlanTiledDropPreview(previewWorkspace, source, {target, blockedEdge}, fixture.metrics) &&
              dropOnto(source, target, blockedEdge).HasSameLayoutStateAs(initial) &&
              Diagnostics::g_runtime.counters.rejectedOrderCommands == rejectedBefore + 1,
          "a blocked edge neither uses nor commits a perpendicular split");
  }

  const UINT savedFadeMs = g_settings.dragPreviewFadeMs;
  g_settings.dragPreviewFadeMs = 0;
  g_workspaces.Save(fixture.key, previewWorkspace);
  DragPreview::DragSession previewDrag{source, source, fixture.key.ResolveMonitor(), fixture.key,
                                      originalSourceFrame, {}, {}, {}, {}};
  DragPreview::UpdateDropPreview(previewDrag, SharedGeometry::RectCenter(originalSourceFrame));
  check(!previewDrag.target && Overlay::g_presenter.fadeTo == 255 && Overlay::g_presenter.shown &&
            IsEqualGUID(Overlay::g_presenter.shown->desktopId, fixture.key.desktopId) &&
            EqualRect(&Overlay::g_presenter.shown->preview.dragged, &originalSourceFrame) &&
            EqualRect(&Overlay::g_presenter.shown->preview.affected, &originalSourceFrame),
        "a drop away from other tiles previews both shapes at the source tile");
  Overlay::FadeTo(0);
  const RECT targetFrame = FloatingWindowFixture::Frame(target);
  POINT blockedPoint = SharedGeometry::RectCenter(targetFrame);
  if (landscape) blockedPoint.y = targetFrame.bottom - 1;
  else blockedPoint.x = targetFrame.right - 1;
  DragPreview::UpdateDropPreview(previewDrag, blockedPoint);
  const auto& snapBack = Overlay::g_presenter.shown;
  check(previewDrag.target == Commands::TiledDropTarget{target, splitEdge} &&
            snapBack && Overlay::g_presenter.previewHost->visible &&
            EqualRect(&snapBack->preview.dragged, &originalSourceFrame) &&
            EqualRect(&snapBack->preview.affected, &originalSourceFrame),
        "a rejected split displays both shapes at the source tile");
  DragPreview::Shutdown(); Overlay::Shutdown();
  g_settings.dragPreviewFadeMs = savedFadeMs;

  const auto splitPreview = Commands::PlanTiledDropPreview(previewWorkspace, source, {target, fittingEdge}, fixture.metrics);
  const Workspace merged = dropOnto(source, target, fittingEdge);
  SetWindowLongPtrW(target, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalProcedure));
  const RECT afterSplit = FloatingWindowFixture::Frame(source);
  const RECT affectedAfterSplit = FloatingWindowFixture::Frame(target);
  check(splitPreview && EqualRect(&splitPreview->dragged, &afterSplit) &&
            EqualRect(&splitPreview->affected, &affectedAfterSplit),
        "the fitting edge previews both panes in the split");
  check(merged.TiledWindows() == std::vector<HWND>({sibling, target, source}) &&
            merged.Bsp().Parent(merged.Bsp().FindLeaf(source)) == merged.Bsp().Parent(merged.Bsp().FindLeaf(target)),
        "the BSP drag keeps the target first and puts the source beside it");
  const BspNode& mergedSplit = merged.Bsp().Nodes()[merged.Bsp().Parent(merged.Bsp().FindLeaf(source))];
  check(mergedSplit.direction == Layout::FirstSplitAxis(fixture.workArea) && mergedSplit.ratio == 0.5,
        "the merge saves the chosen edge direction and keeps the new divider at 50/50");
  const RECT sourceBeforeSwap = FloatingWindowFixture::Frame(source);
  const RECT targetBeforeSwap = FloatingWindowFixture::Frame(target);
  Workspace expectedSwap = merged;
  check(expectedSwap.SwapTiled(source, target), "prepare the expected sibling swap");
  const Workspace siblingSwap = dropOnto(source, target);
  const RECT sourceAfterSwap = FloatingWindowFixture::Frame(source);
  const RECT targetAfterSwap = FloatingWindowFixture::Frame(target);
  check(siblingSwap.HasSameLayoutStateAs(expectedSwap) &&
            EqualRect(&sourceAfterSwap, &targetBeforeSwap) && EqualRect(&targetAfterSwap, &sourceBeforeSwap),
        "siblings exchange their exact tiles with BSP split zones enabled");

  g_settings.bspSplitEdgePercent = 0;
  check(dropOnto(source, target, splitEdge).HasSameLayoutStateAs(merged), "at zero edge size every zone swaps");
  g_settings.bspSplitEdgePercent = 25;
  Commands::PromoteFocusedWindow(source);
  const Workspace promoted = fixture.Load();
  check(promoted.Bsp().Nodes()[promoted.Bsp().Parent(promoted.Bsp().FindLeaf(source))].direction !=
            mergedSplit.direction,
        "in BSP, Promote rotates the shared split instead of swapping leaves");

  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, initial);
  Placement::ArrangeWorkspace(fixture.key);
  g_settings.adaptiveDwindleSlots = 2;
  g_settings.adaptiveDwindlePercentage = 20;
  Workspace late = dropOnto(source, target, splitEdge);
  const auto* pending = Placement::g_pendingProofs.FindLayoutMutation(fixture.key);
  check(pending && pending->bspDropEdge, "a successful merge retains its requested edge while native placement settles");
  late.UpdateConstraints(target, {reportedMinimum.x, reportedMinimum.y, fixture.metrics.dpi, true});
  Workspace perpendicular = late;
  perpendicular.SetBspSplitDirection(perpendicular.Bsp().Parent(perpendicular.Bsp().FindLeaf(source)),
                                     Layout::FirstSplitAxis(fixture.workArea));
  std::vector<RECT> lateRects;
  check(Layout::BuildWorkspaceLayoutPlan(perpendicular, fixture.workArea, fixture.metrics.gap, &lateRects) ==
            Layout::LayoutPlanStatus::Success,
        "a native minimum could be satisfied by turning the new split");
  g_workspaces.Save(fixture.key, late);
  Placement::ArrangeWorkspace(fixture.key);
  check(fixture.Load().HasSameLayoutStateAs(initial),
        "a native minimum reported during placement rolls back a merge that would turn");
  late = dropOnto(source, target, splitEdge);
  late.UpdateConstraints(source, {landscape ? sourceWidth * 3 / 5 : 1,
                                  landscape ? 1 : sourceHeight * 3 / 5, fixture.metrics.dpi, true});
  pending = Placement::g_pendingProofs.FindLayoutMutation(fixture.key);
  const auto originalCells = Model::PlanBspCells(initial, fixture.workArea, fixture.metrics.gap).rects;
  RECT overlap{};
  check(Layout::BuildWorkspaceLayoutPlan(late, fixture.workArea, fixture.metrics.gap, &lateRects) ==
            Layout::LayoutPlanStatus::Success &&
            IntersectRect(&overlap, &lateRects[late.TiledIndex(source)], &originalCells[initial.TiledIndex(target)]) &&
            !EqualRect(&overlap, &lateRects[late.TiledIndex(source)]) && pending && pending->bspDropEdge &&
            IntersectRect(&overlap, &lateRects[late.TiledIndex(source)], &*pending->bspDropEdge),
        "the raised minimum extends beyond the original tile and still overlaps the requested edge");
  g_workspaces.Save(fixture.key, late);
  Placement::ArrangeWorkspace(fixture.key);
  check(fixture.Load().HasSameLayoutStateAs(late),
        "a native minimum reported during placement can borrow space and keep the merge on its requested edge");
  FloatingWindowFixture::ClearLeases();
  fixture.Seed(TileLayout::Bsp);
  Workspace uneven = fixture.Load();
  check(uneven.AdmitTiled(FloatingWindowFixture::Record(target)), "admit a second tile under the root divider");
  uneven.MarkSettled(target);
  check(uneven.StepTiledSize(fixture.workArea, fixture.metrics.gap, uneven.TiledIndex(target), true, 10),
        "make the target tile larger than the source tile");
  g_workspaces.Save(fixture.key, uneven);
  Placement::ArrangeWorkspace(fixture.key);
  uneven = fixture.Load();
  const RECT narrowTile = FloatingWindowFixture::Frame(source);
  const RECT wideTile = FloatingWindowFixture::Frame(target);
  const auto splitSpan = [landscape](const RECT& tile) {
    return landscape ? Layout::RectWidth(tile) : Layout::RectHeight(tile);
  };
  const LONG middleSpan = (splitSpan(narrowTile) + splitSpan(wideTile)) / 2;
  const WindowConstraints increasedMinimum{landscape ? middleSpan : 1, landscape ? 1 : middleSpan,
                                           fixture.metrics.dpi, true};
  const double originalRatio = uneven.Bsp().Nodes().front().ratio;
  g_settings.adaptiveDwindleSlots = 0;
  const auto rotatedAxis = landscape ? Layout::Axis::Y : Layout::Axis::X;
  const Zone leadingPerpendicular = landscape ? Zone::Top : Zone::Left;
  for (const Zone edge : {leadingPerpendicular, splitEdge}) {
    const auto preview = Commands::PlanTiledDropPreview(uneven, source, {target, edge}, fixture.metrics);
    const Workspace rotated = dropOnto(source, target, edge);
    const RECT sourceFrame = FloatingWindowFixture::Frame(source);
    const RECT targetFrame = FloatingWindowFixture::Frame(target);
    const bool leading = edge == leadingPerpendicular;
    check(preview && EqualRect(&preview->dragged, &sourceFrame) && EqualRect(&preview->affected, &targetFrame) &&
              rotated.Bsp().Nodes().front().direction == rotatedAxis &&
              rotated.TiledWindows().front() == (leading ? source : target) &&
              std::abs(rotated.Bsp().Nodes().front().ratio - (leading ? originalRatio : 1.0 - originalRatio)) < 1e-9,
          "both perpendicular edges rotate the sibling split, carry shares, and match the drop preview");
    FloatingWindowFixture::ClearLeases();
    g_workspaces.Save(fixture.key, uneven);
    Placement::ArrangeWorkspace(fixture.key);
  }
  Workspace alongAxis = dropOnto(source, target, fittingEdge);
  check(!alongAxis.Bsp().Nodes().front().direction && alongAxis.TiledWindows().front() == target &&
            std::abs(alongAxis.Bsp().Nodes().front().ratio - (1.0 - originalRatio)) < 1e-9,
        "an edge along the existing split performs the weighted swap");
  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, uneven);
  Placement::ArrangeWorkspace(fixture.key);

  // Side by side (landscape), clockwise keeps the order; stacked (portrait), counter-clockwise does.
  const auto rotate = [&](bool clockwise) {
    if (clockwise) Commands::DemoteFocusedWindow(source);
    else Commands::PromoteFocusedWindow(source);
    return fixture.Load();
  };
  const bool keepsOrder = landscape;
  const Workspace quarterTurn = rotate(keepsOrder);
  check(quarterTurn.TiledWindows() == uneven.TiledWindows() &&
            quarterTurn.Bsp().Nodes().front().direction == rotatedAxis &&
            quarterTurn.Bsp().Nodes().front().ratio == originalRatio,
        "a quarter turn one way keeps the order and ratio");
  check(rotate(!keepsOrder).HasSameLayoutStateAs(uneven), "the other key turns the split back");
  const Workspace otherWay = rotate(!keepsOrder);
  check(otherWay.TiledWindows() == std::vector<HWND>({target, source}) &&
            otherWay.Bsp().Nodes().front().direction == rotatedAxis &&
            std::abs(otherWay.Bsp().Nodes().front().ratio - (1.0 - originalRatio)) < 1e-9,
        "a quarter turn the other way swaps the sides, and each keeps its share");
  for (int i = 0; i < 3; ++i) rotate(!keepsOrder);
  const Workspace fullTurn = fixture.Load();
  check(fullTurn.TiledWindows() == uneven.TiledWindows() && !fullTurn.Bsp().Nodes().front().direction &&
            std::abs(fullTurn.Bsp().Nodes().front().ratio - originalRatio) < 1e-9,
        "four quarter turns return the split to where it started");
  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, uneven);
  Placement::ArrangeWorkspace(fixture.key);

  reportedMinimum = {landscape ? 1 : sourceWidth * 3 / 4, landscape ? sourceHeight * 3 / 4 : 1};
  Workspace tooTallToRotate = uneven;
  tooTallToRotate.UpdateConstraints(source, {reportedMinimum.x, reportedMinimum.y, fixture.metrics.dpi, true});
  g_workspaces.Save(fixture.key, tooTallToRotate);
  originalProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(source, GWLP_WNDPROC,
                                                                  reinterpret_cast<LONG_PTR>(reportMinimum)));
  check(originalProcedure != nullptr, "install a minimum that fits only the current split direction");
  const auto rejectedRotations = Diagnostics::g_runtime.counters.rejectedOrderCommands;
  check(!Commands::PlanTiledDropPreview(tooTallToRotate, source, {target, splitEdge}, fixture.metrics) &&
            dropOnto(source, target, splitEdge).HasSameLayoutStateAs(uneven),
        "a perpendicular drop that cannot fit rejects the rotation");
  const Workspace halfTurn = rotate(true);
  check(halfTurn.TiledWindows() == std::vector<HWND>({target, source}) && !halfTurn.Bsp().Nodes().front().direction &&
            std::abs(halfTurn.Bsp().Nodes().front().ratio - (1.0 - originalRatio)) < 1e-9 &&
            Diagnostics::g_runtime.counters.rejectedOrderCommands == rejectedRotations + 1,
        "a quarter turn that cannot fit becomes a half turn, and each window keeps its share");
  // The saved minimum is out of date: the window has since raised it. The
  // rotation reads the current one first, so it still falls back.
  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, uneven);
  const auto rejectedBefore = Diagnostics::g_runtime.counters.rejectedOrderCommands;
  const Workspace staleHalfTurn = rotate(true);
  check(staleHalfTurn.TiledWindows() == std::vector<HWND>({target, source}) &&
            !staleHalfTurn.Bsp().Nodes().front().direction &&
            Diagnostics::g_runtime.counters.rejectedOrderCommands == rejectedBefore,
        "a raised minimum the saved layout doesn't know yet still leads to the half turn");
  SetWindowLongPtrW(source, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalProcedure));
  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, uneven);
  Placement::ArrangeWorkspace(fixture.key);

  // A Make master action does what Set Master does: in BSP, take the largest tile.
  Reconcile::MakeWindowMaster(target);
  check(fixture.Load().HasSameLayoutStateAs(uneven), "the largest window already holds the master place");
  Reconcile::MakeWindowMaster(source);
  check(fixture.Load().TiledWindows() == std::vector<HWND>({target, source}),
        "Make master trades the window's tile for the largest one");
  FloatingWindowFixture::ClearLeases();
  g_workspaces.Save(fixture.key, uneven);
  Placement::ArrangeWorkspace(fixture.key);

  reportedMinimum = {increasedMinimum.minWidth, increasedMinimum.minHeight};
  originalProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(target, GWLP_WNDPROC,
                                                                  reinterpret_cast<LONG_PTR>(reportMinimum)));
  check(originalProcedure != nullptr, "install a minimum that fits only the wider tile");
  Workspace weightedSwap = dropOnto(source, target);
  check(weightedSwap.TiledWindows() == std::vector<HWND>({target, source}) &&
            std::abs(weightedSwap.Bsp().Nodes().front().ratio - (1.0 - originalRatio)) < 1e-9 &&
            std::abs(splitSpan(FloatingWindowFixture::Frame(source)) - splitSpan(narrowTile)) <= 1 &&
            std::abs(splitSpan(FloatingWindowFixture::Frame(target)) - splitSpan(wideTile)) <= 1,
        "siblings carry their saved shares to the opposite side, even when the larger window needs its share");
  SetWindowLongPtrW(target, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalProcedure));

  g_settings.adaptiveDwindleSlots = 2;
  // The dragged window reports the raised minimum: placements ask for it.
  originalProcedure = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(source, GWLP_WNDPROC,
                                                                  reinterpret_cast<LONG_PTR>(reportMinimum)));
  check(originalProcedure != nullptr, "report the dragged window's raised minimum");
  Placement::RefreshWorkspaceNativeConstraints(weightedSwap, true, L"BSP drag test");
  weightedSwap.UpdateConstraints(source, increasedMinimum);
  g_workspaces.Save(fixture.key, weightedSwap);
  Placement::ArrangeWorkspace(fixture.key);
  const LONG adaptedSourceSpan = splitSpan(FloatingWindowFixture::Frame(source));
  const LONG adaptedTargetSpan = splitSpan(FloatingWindowFixture::Frame(target));
  check(adaptedSourceSpan > splitSpan(narrowTile), "show an adaptively shifted divider");
  const Workspace adaptedSwap = dropOnto(source, target);
  check(adaptedSwap.TiledWindows() == uneven.TiledWindows() &&
            std::abs(adaptedSwap.Bsp().Nodes().front().ratio - originalRatio) < 1e-9 &&
            std::abs(splitSpan(FloatingWindowFixture::Frame(source)) - adaptedSourceSpan) <= 1 &&
            std::abs(splitSpan(FloatingWindowFixture::Frame(target)) - adaptedTargetSpan) <= 1,
        "swapping preserves the saved shares while adaptive fitting continues on the opposite sides");
  SetWindowLongPtrW(source, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalProcedure));

  g_settings.dragPreviewFillOpacity = 25;
  g_settings.dragPreviewOutlineOpacity = 100;
  g_settings.dragPreviewFadeMs = 96;
  const HWND previouslyFocused = GetForegroundWindow();
  DragPreview::Show({narrowTile, wideTile});
  auto& overlay = Overlay::g_presenter;
  const ULONGLONG fadeInStart = overlay.fadeStarted;
  Overlay::StepFade(fadeInStart + g_settings.dragPreviewFadeMs / 2);
  check(overlay.fadeAlpha == 128, "the preview fades toward the configured opacity");
  DragPreview::Show({wideTile, narrowTile});
  check(overlay.fadeStarted == fadeInStart, "changing targets does not restart a fade");
  Overlay::StepFade(fadeInStart + g_settings.dragPreviewFadeMs);
  const auto previewVisible = [&] {
    return overlay.previewHost && IsWindowVisible(overlay.previewHost->window);
  };
  check(previewVisible() && overlay.shown &&
            EqualRect(&overlay.shown->preview.dragged, &wideTile) &&
            EqualRect(&overlay.shown->preview.affected, &narrowTile) &&
            overlay.style.fillOpacity == 25 && overlay.style.outlineOpacity == 100 &&
            GetForegroundWindow() == previouslyFocused,
        "the retained preview uses the planned rectangles and opacity settings without taking focus");
  DragPreview::Show({wideTile, narrowTile});
  check(overlay.fadeAlpha == 255 && !overlay.fading, "the same preview rectangles do not start another fade");
  DragPreview::Show({narrowTile, wideTile});
  check(overlay.fadeAlpha == 128 && EqualRect(&overlay.shown->preview.dragged, &narrowTile),
        "a changed destination appears immediately at half opacity");
  const ULONGLONG targetFadeStart = overlay.fadeStarted;
  Overlay::StepFade(targetFadeStart + g_settings.dragPreviewFadeMs / 2);
  check(overlay.fadeAlpha == 192, "a changed destination fades toward full strength");
  Overlay::StepFade(targetFadeStart + g_settings.dragPreviewFadeMs);
  DragPreview::End();
  const ULONGLONG fadeOutStart = overlay.fadeStarted;
  Overlay::StepFade(fadeOutStart + g_settings.dragPreviewFadeMs / 2);
  check(previewVisible() && overlay.fadeAlpha == 127,
        "the retained preview stays visible while the fade is in progress");
  Overlay::StepFade(fadeOutStart + g_settings.dragPreviewFadeMs);
  check(!previewVisible() && !overlay.fading, "the completed fade hides the preview");
  g_settings.dragPreviewFillOpacity = 0;
  g_settings.dragPreviewFadeMs = 0;
  DragPreview::Show({wideTile, narrowTile});
  check(g_settings.DragPreviewEnabled() && previewVisible() && overlay.style.fillOpacity == 0 &&
            overlay.style.outlineOpacity == 100 && overlay.fadeAlpha == 255 && !overlay.fading,
        "an outline-only preview with zero fade duration shows immediately");
  DragPreview::End();
  check(!previewVisible() && !overlay.fading, "zero fade duration also hides the preview immediately");

  const HICON sourceIcon = LoadIconW(nullptr, IDI_INFORMATION);
  const HICON targetIcon = LoadIconW(nullptr, IDI_WARNING);
  SendMessageW(source, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(sourceIcon));
  SendMessageW(target, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(targetIcon));
  auto waitForIcon = [&](auto&& condition, bool dispatchCompletions = true) {
    // Pump the icon replies, leaving fade steps under the test's control.
    const auto deadline = GetTickCount64() + 3000;
    do {
      MSG message{};
      PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
      while (dispatchCompletions && PeekMessageW(&message, nullptr, Overlay::kBadgeIconReadyMessage,
                                                 Overlay::kBadgeIconReadyMessage, PM_REMOVE)) {
        DispatchMessageW(&message);
      }
      if (condition()) return true;
      const DWORD wake = dispatchCompletions ? QS_SENDMESSAGE | QS_POSTMESSAGE : QS_SENDMESSAGE;
      MsgWaitForMultipleObjectsEx(0, nullptr, 10, wake, MWMO_INPUTAVAILABLE);
    } while (GetTickCount64() < deadline);
    return false;
  };
  g_settings.dragPreviewFillOpacity = 25;
  g_settings.dragPreviewIconSizeDip = 24;
  g_settings.dragPreviewFadeMs = 96;
  const GUID& desktopId = fixture.key.desktopId;
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  const auto& draggedBadge = overlay.draggedBadge;
  const auto& affectedBadge = overlay.affectedBadge;
  check(previewVisible() && !draggedBadge.icon && !affectedBadge.icon,
        "the cold preview shows the shapes before either icon lookup finishes");
  auto& lookup = *overlay.iconLookup;
  for (const auto& [window, icon] : {std::pair{source, sourceIcon}, std::pair{target, targetIcon}}) {
    check(waitForIcon([&] { return lookup.state.load() == Overlay::BadgeIconLookup::State::Ready; }, false) &&
              lookup.key.window == window,
          "the icon worker completes each queued badge");
    // The test owns both apps and the renderer on this thread, so presenting
    // the first frame can delay its own WM_GETICON reply past the timeout.
    if (lookup.queryFailed) {
      lookup.icon = Overlay::PreviewIcon(CopyIcon(icon), DestroyIcon);
      lookup.queryFailed = false;
    }
    Overlay::UpdateBadgesAfterIconLookup();
  }
  auto& desktopIcons = overlay.iconsByDesktop.at(desktopId);
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs / 2);
  const POINT tileCenter = SharedGeometry::RectCenter(narrowTile);
  const POINT badgeCenter = SharedGeometry::RectCenter(draggedBadge.frame);
  check(previewVisible() && draggedBadge.icon && affectedBadge.icon && draggedBadge.icon != affectedBadge.icon &&
            desktopIcons.size() == 2 && draggedBadge.iconSize == 36 && Layout::RectWidth(draggedBadge.frame) == 48 &&
            badgeCenter.x == tileCenter.x && badgeCenter.y == tileCenter.y && overlay.fadeAlpha == 128,
        "badges use DPI-scaled sizes and remain centered during a fade");
  const auto cachedIcon = draggedBadge.icon;
  const bool savedLightTheme = TrayUi::g_session.systemLightTheme;
  const bool actualLightTheme = TrayUi::ReadSystemLightTheme();
  TrayUi::g_session.systemLightTheme = !actualLightTheme;
  const COLORREF oldBadgeColor = TrayUi::ToastBackgroundColor();
  const ULONGLONG badgeFadeStart = overlay.fadeStarted;
  TrayUi::TrayWindowProc(nullptr, WM_THEMECHANGED, 0, 0);
  check(TrayUi::g_session.systemLightTheme == actualLightTheme &&
            overlay.style.badgeAppearance.background != oldBadgeColor &&
            overlay.style.badgeAppearance.light == actualLightTheme &&
            draggedBadge.icon == cachedIcon && overlay.fadeStarted == badgeFadeStart && overlay.fadeAlpha == 128,
        "a theme change updates the badge appearance without restarting the fade or clearing the icons");
  TrayUi::g_session.systemLightTheme = savedLightTheme;
  SendMessageW(source, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(targetIcon));
  DragPreview::Show({wideTile, narrowTile, source, target}, true, 144, desktopId);
  check(draggedBadge.icon == cachedIcon && desktopIcons.size() == 2,
        "moving the preview keeps the cached window icons");
  DragPreview::Show({wideTile, wideTile, source}, true, 144, desktopId);
  check(draggedBadge.icon && !affectedBadge.icon,
        "a snap-back shows only the dragged app badge");
  DragPreview::End();
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs);
  check(!previewVisible() && !draggedBadge.icon, "the badge hides and releases its icon after the fade");
  Overlay::HandleOverlayMessage(MSG{.message = Overlay::kNewDragMessage});
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(draggedBadge.icon == cachedIcon && affectedBadge.icon && desktopIcons.size() == 2,
        "the next drag reuses both cached icons");
  const auto cachedSource = std::ranges::find_if(desktopIcons, [source](const auto& entry) {
    return entry.key.window == source;
  });
  // Deliver a timed-out refresh without depending on scheduler timing.
  lookup.key = cachedSource->key;
  lookup.desktopId = desktopId;
  lookup.queryFailed = true;
  lookup.state.store(Overlay::BadgeIconLookup::State::Ready);
  Overlay::UpdateBadgesAfterIconLookup();
  check(cachedSource->icon == cachedIcon && cachedSource->retry && draggedBadge.icon == cachedIcon,
        "a failed refresh keeps the last good icon visible and retries on a later drag");

  for (auto& entry : desktopIcons) entry.loadedAt -= 60'000;
  SendMessageW(target, WM_SETICON, ICON_SMALL, 0);
  DragPreview::End();
  Overlay::HandleOverlayMessage(MSG{.message = Overlay::kNewDragMessage});
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(draggedBadge.icon == cachedIcon && affectedBadge.icon,
        "aging icons remain visible while a refresh runs");
  // The cache must apply successful results independently of the native
  // window-message timeout, which has its own coverage above.
  for (HWND window : {source, target}) {
    check(waitForIcon([&] { return lookup.state.load() == Overlay::BadgeIconLookup::State::Ready; }, false) &&
              lookup.key.window == window,
          "the aged badge is queued for a new lookup");
    lookup.icon = window == source ? Overlay::PreviewIcon(CopyIcon(targetIcon), DestroyIcon)
                                   : Overlay::PreviewIcon{};
    lookup.queryFailed = false;
    Overlay::UpdateBadgesAfterIconLookup();
  }
  check(draggedBadge.icon && draggedBadge.icon != cachedIcon && !affectedBadge.icon,
        "a later drag refreshes the changed icon and clears the one the app removed");
  DragPreview::OnWindowEvent(EVENT_OBJECT_DESTROY, target);
  check(desktopIcons.size() == 1, "destroy notification evicts the target icon");
  g_settings.dragPreviewIconSizeDip = 0;
  DragPreview::Show({wideTile, narrowTile, source, target}, true, 144, desktopId);
  check(!draggedBadge.icon && !affectedBadge.icon && desktopIcons.size() == 1,
        "a zero icon size disables badges and icon queries");

  g_settings.dragPreviewIconSizeDip = 24;
  DragPreview::Show({wideTile, narrowTile, source, target}, true, 144, desktopId);
  check(waitForIcon([&] {
          return desktopIcons.size() == 2 && overlay.iconLookup &&
              overlay.iconLookup->state.load() == Overlay::BadgeIconLookup::State::Idle;
        }) && !affectedBadge.icon,
        "a missing icon leaves the affected badge empty");
  SendMessageW(target, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(targetIcon));
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(overlay.iconLookup->state.load() == Overlay::BadgeIconLookup::State::Idle && !affectedBadge.icon,
        "another hover during the same drag does not repeat the miss");
  Overlay::HandleOverlayMessage(MSG{.message = Overlay::kNewDragMessage});
  DragPreview::Show({wideTile, narrowTile, source, target}, true, 144, desktopId);
  check(waitForIcon([&] { return lookup.state.load() == Overlay::BadgeIconLookup::State::Ready; }, false) &&
            lookup.key.window == target,
        "the next drag queues the missing icon again");
  lookup.icon = Overlay::PreviewIcon(CopyIcon(targetIcon), DestroyIcon);
  lookup.queryFailed = false;
  Overlay::UpdateBadgesAfterIconLookup();
  check(affectedBadge.icon != nullptr,
        "the next drag retries the missing icon and shows it when available");
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs);
  DragPreview::End();
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs);
  check(!previewVisible() && !draggedBadge.icon && !affectedBadge.icon,
        "the completed fade clears the preview and both badges");
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  HWND previewHost = overlay.previewHost->window;
  Overlay::ResetHostSurface(*overlay.previewHost);
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(previewVisible() && overlay.previewHost->window == previewHost,
        "a preview update rebuilds a reset surface in the same host window");

  // A window that goes topmost while the host is still on screen (a preview
  // fading out, a toast) stays beneath the next preview.
  const HWND laterTopmost = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"",
                                            WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  auto isAbove = [](HWND upper, HWND lower) {
    for (HWND window = GetWindow(lower, GW_HWNDPREV); window; window = GetWindow(window, GW_HWNDPREV)) {
      if (window == upper) return true;
    }
    return false;
  };
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs);
  DragPreview::End();
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs / 2);
  check(laterTopmost && previewVisible() &&
            SetWindowPos(laterTopmost, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) &&
            isAbove(laterTopmost, previewHost),
        "another topmost window can rise above the fading host");
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(previewVisible() && isAbove(previewHost, laterTopmost),
        "a new preview raises its visible host above later topmost windows");
  DragPreview::End();
  Overlay::StepFade(overlay.fadeStarted + g_settings.dragPreviewFadeMs);
  check(!previewVisible() &&
            SetWindowPos(laterTopmost, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) &&
            isAbove(laterTopmost, previewHost),
        "another topmost window can rise above the hidden host");
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(previewVisible() && isAbove(previewHost, laterTopmost),
        "showing a hidden host raises it above later topmost windows");
  if (laterTopmost) DestroyWindow(laterTopmost);

  // A host created hidden, as WarmMonitorHost makes one, is painted once, not
  // over and over until it is first shown.
  {
    Overlay::MonitorHost warm;
    const HWND warmWindow = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED |
                                                WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP,
                                            Overlay::kOverlayClassName, L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr,
                                            GetModuleHandleW(nullptr), &warm);
    int paints = 0;
    MSG paint{};
    if (warmWindow && SetLayeredWindowAttributes(warmWindow, 0, 255, LWA_ALPHA)) {
      while (paints < 100 && PeekMessageW(&paint, warmWindow, WM_PAINT, WM_PAINT, PM_REMOVE)) {
        ++paints;
        Overlay::HandleOverlayMessage(paint);
      }
    }
    check(warmWindow && paints <= 1, "a host created hidden doesn't keep asking to be painted");
    if (warmWindow) DestroyWindow(warmWindow);
  }

  // A monitor that disappeared gives up its host window and surface.
  {
    const auto goneMonitor = reinterpret_cast<HMONITOR>(static_cast<uintptr_t>(0x7ffe));
    auto& gone = overlay.hosts[goneMonitor];
    gone = std::make_unique<Overlay::MonitorHost>();
    gone->window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, Overlay::kOverlayClassName, L"", WS_POPUP,
                                   0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), gone.get());
    const HWND goneWindow = gone->window;
    const size_t hosts = overlay.hosts.size();
    Overlay::NotifyDisplayChanged();
    check(goneWindow && !IsWindow(goneWindow) && !overlay.hosts.contains(goneMonitor) &&
              overlay.hosts.size() == hosts - 1 && previewVisible(),
          "a display change frees a vanished monitor's host and keeps the live preview");
  }

  GUID otherDesktopId = desktopId;
  otherDesktopId.Data1 ^= 1;
  const auto firstDesktopIcon = draggedBadge.icon;
  Overlay::HandleOverlayMessage(MSG{.message = Overlay::kNewDragMessage});
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, otherDesktopId);
  check(!draggedBadge.icon, "a cold desktop does not display the previous desktop's cached badge");
  check(waitForIcon([&] {
          const auto desktop = overlay.iconsByDesktop.find(otherDesktopId);
          return desktop != overlay.iconsByDesktop.end() && desktop->second.size() == 2 &&
              overlay.iconLookup->state.load() == Overlay::BadgeIconLookup::State::Idle;
        }), "the same preview on a different desktop completes its own lookups");

  auto& otherDesktopIcons = overlay.iconsByDesktop.at(otherDesktopId);
  auto oldestKey = otherDesktopIcons.front().key;
  oldestKey.size = 1000;
  for (LONG size = oldestKey.size; otherDesktopIcons.size() < 128; ++size) {
    auto key = oldestKey;
    key.size = size;
    otherDesktopIcons.push_back({.key = key});
  }
  SendMessageW(sibling, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(sourceIcon));
  DragPreview::Show({wideTile, wideTile, sibling}, true, 144, otherDesktopId);
  check(waitForIcon([&] { return overlay.iconLookup->state.load() == Overlay::BadgeIconLookup::State::Idle; }) &&
            otherDesktopIcons.size() == 128 &&
            std::ranges::any_of(otherDesktopIcons, [sibling](const auto& entry) { return entry.key.window == sibling; }) &&
            std::ranges::find(otherDesktopIcons, oldestKey, &Overlay::CachedBadgeIcon::key) == otherDesktopIcons.end(),
        "a full desktop evicts its oldest entry to load a new badge");
  DragPreview::Show({narrowTile, wideTile, source, target}, true, 144, desktopId);
  check(draggedBadge.icon == firstDesktopIcon && desktopIcons.size() == 2,
        "filling another desktop does not evict this desktop's icons");
  DragPreview::OnWindowEvent(EVENT_OBJECT_DESTROY, target);
  check(desktopIcons.size() == 1 && otherDesktopIcons.size() == 127,
        "destroying a window removes its icons across desktops");
  Overlay::HandleOverlayMessage(MSG{.message = Overlay::kDesktopListMessage,
      .lParam = reinterpret_cast<LPARAM>(new std::vector<GUID>{desktopId})});
  check(overlay.iconsByDesktop.size() == 1 && overlay.iconsByDesktop.contains(desktopId),
        "a refreshed desktop list evicts the removed desktop's whole cache");
  DragPreview::Shutdown(); Overlay::Shutdown();

  // Use this thread's queue to make the publisher faster than the consumer.
  {
    MSG message{};
    PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    Overlay::g_overlayThread.id.store(GetCurrentThreadId());
    auto style = DragPreview::CurrentStyle();
    style.fadeMs = 0;
    Overlay::PublishPreview(Overlay::PresentRequest{{narrowTile, wideTile}, style});
    Overlay::PublishPreview(Overlay::PresentRequest{{wideTile, narrowTile}, style});
    check(Overlay::PostToOverlayThread(Overlay::kNewDragMessage), "queue a drag boundary");
    Overlay::PublishPreview(Overlay::PresentRequest{{narrowTile, wideTile}, style});
    Overlay::PublishPreview(std::nullopt);
    Overlay::g_overlayThread.id.store(0);

    const HWND threadMessages = reinterpret_cast<HWND>(-1);
    check(PeekMessageW(&message, threadMessages, Overlay::kPreviewUpdateMessage,
                       Overlay::kDesktopListMessage, PM_REMOVE) &&
              message.message == Overlay::kPreviewUpdateMessage,
          "the first batch queues one preview update");
    Overlay::HandleOverlayMessage(message);
    check(overlay.shown && EqualRect(&overlay.shown->preview.dragged, &wideTile),
          "the renderer takes the newest target in the batch");
    check(PeekMessageW(&message, threadMessages, Overlay::kPreviewUpdateMessage,
                       Overlay::kDesktopListMessage, PM_REMOVE) &&
              message.message == Overlay::kNewDragMessage,
          "a new drag separates pending preview updates");
    Overlay::HandleOverlayMessage(message);
    check(PeekMessageW(&message, threadMessages, Overlay::kPreviewUpdateMessage,
                       Overlay::kDesktopListMessage, PM_REMOVE) &&
              message.message == Overlay::kPreviewUpdateMessage,
          "the second batch queues one preview update");
    Overlay::HandleOverlayMessage(message);
    check(overlay.fadeTo == 0 && !previewVisible() &&
              !Overlay::g_overlayThread.pendingUpdate &&
              !PeekMessageW(&message, threadMessages, Overlay::kPreviewUpdateMessage,
                            Overlay::kDesktopListMessage, PM_REMOVE),
          "a pending hide supersedes a stale target and leaves the queue empty");
    DragPreview::Shutdown(); Overlay::Shutdown();
  }

  // A preview and solid toast share the same retained host on the renderer.
  {
    auto threadWindows = [](DWORD thread) {
      std::vector<HWND> windows;
      EnumThreadWindows(thread, [](HWND hwnd, LPARAM list) WINAPI -> BOOL {
        wchar_t className[64]{};
        GetClassNameW(hwnd, className, ARRAYSIZE(className));
        if (std::wstring_view(className) == Overlay::kOverlayClassName) {
          reinterpret_cast<std::vector<HWND>*>(list)->push_back(hwnd);
        }
        return TRUE;
      }, reinterpret_cast<LPARAM>(&windows));
      return windows;
    };
    auto waitFor = [](auto&& condition) {
      const ULONGLONG deadline = GetTickCount64() + 3000;
      while (!condition() && GetTickCount64() < deadline) {
        MSG message{};
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        MsgWaitForMultipleObjectsEx(0, nullptr, 5, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
      }
      return condition();
    };
    auto noneVisible = [&](DWORD thread) {
      for (HWND window : threadWindows(thread)) {
        if (IsWindowVisible(window)) return false;
      }
      return true;
    };

    g_settings.dragPreviewFillOpacity = 25;
    g_settings.dragPreviewOutlineOpacity = 100;
    g_settings.dragPreviewIconSizeDip = 0;
    g_settings.dragPreviewFadeMs = 96;
    check(Overlay::EnsureOverlayThread(), "start the overlay thread");
    const DWORD overlayThread = Overlay::g_overlayThread.id.load();
    MONITORINFO monitorInfo{sizeof(monitorInfo)};
    check(GetMonitorInfoW(fixture.key.ResolveMonitor(), &monitorInfo), "resolve the test monitor's bounds");
    const RECT overlayWorkArea = SharedGeometry::KeepTilesOffWholeMonitor(monitorInfo.rcWork, monitorInfo.rcMonitor);
    HWND host = nullptr;
    auto findHost = [&] {
      for (HWND window : threadWindows(overlayThread)) {
        RECT frame{};
        if (IsWindowVisible(window) && (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) &&
            GetWindowRect(window, &frame) && EqualRect(&frame, &overlayWorkArea)) {
          host = window;
          return true;
        }
      }
      return false;
    };
    DragPreview::Show({wideTile, narrowTile});
    check(waitFor(findHost), "the overlay thread shows a retained work-area host");
    check(GetPropW(host, L"NonRudeHWND") == reinterpret_cast<HANDLE>(TRUE),
          "the retained host opts out of the Shell's fullscreen detection");
    check(Overlay::IsOverlayThread(GetWindowThreadProcessId(host, nullptr)) &&
              Platform::WindowEvents::IsOwnWindow(host) && !Overlay::IsOverlayThread(GetCurrentThreadId()),
          "MultiWM treats the overlay thread's windows as its own");
    const POINT hitPoint{overlayWorkArea.left + 32, overlayWorkArea.top + 32};
    const HWND behindPreview = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"STATIC", L"", WS_POPUP | SS_BLACKRECT | SS_NOTIFY, hitPoint.x - 10, hitPoint.y - 10, 20, 20,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(behindPreview && SetWindowPos(behindPreview, host, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE) &&
              WindowFromPoint(hitPoint) == behindPreview,
          "the overlay leaves hit testing to the window beneath it");
    DestroyWindow(behindPreview);
    g_settings.dragPreviewIconSizeDip = 24;
    DragPreview::Show({wideTile, narrowTile, source, target}, true, 144, desktopId);
    DragPreview::Hide();
    check(waitFor([&] { return noneVisible(overlayThread); }), "the retained preview fades out on its thread");
    TrayUi::g_preferences.showToasts = true;
    const HWND savedTrayWindow = std::exchange(TrayUi::g_session.trayWindow, source);
    const int savedOffset = std::exchange(TrayUi::g_preferences.toastOffsetXDip, 100000);
    TrayUi::ShowStatusToast(L"Retained status", fixture.key.ResolveMonitor());
    TrayUi::g_session.trayWindow = savedTrayWindow;
    TrayUi::g_preferences.toastOffsetXDip = savedOffset;
    check(waitFor([&] { return IsWindowVisible(host); }) && threadWindows(overlayThread).size() == 1,
          "a toast with an out-of-bounds offset still uses the same preview host");
    DragPreview::Show({wideTile, narrowTile, source, target}, true, 144, desktopId);
    DragPreview::Hide();
    check(waitFor([&] { return noneVisible(overlayThread); }) && threadWindows(overlayThread).size() == 1,
          "the shared host hides after the preview and toast finish");
    DragPreview::Shutdown(); Overlay::Shutdown();
    check(!Overlay::g_overlayThread.handle && !Overlay::g_overlayThread.stopEvent &&
              !Overlay::IsOverlayThread(overlayThread) && threadWindows(overlayThread).empty(),
          "shutdown joins the thread, which destroys its windows");

  }
  TrayUi::g_preferences.showToasts = savedToasts;
  CoUninitialize();
  std::printf("Passed %u BSP drag checks.\n", check.passed);
}

// Stand-ins for user32's ghost pairing: `g_testGhost` is the ghost of `g_testHung`.
static HWND g_testHung = nullptr;
static HWND g_testGhost = nullptr;
static HWND WINAPI TestGhostFromHung(HWND hwnd) { return hwnd && hwnd == g_testHung ? g_testGhost : nullptr; }
static HWND WINAPI TestHungFromGhost(HWND hwnd) { return hwnd && hwnd == g_testGhost ? g_testHung : nullptr; }

// MultiWM can't move a real ghost (dwm.exe refuses), so it lays the other windows
// out around the ghost's fixed size and refuses user layout changes that would
// move the ghost's planned frame, unless the new frame is where the ghost is
// shown. The test "ghost" is an ordinary window, which the user's drags move.
static void CheckGhostLayoutAndCommands(CheckCounter& check, FloatingWindowFixture& f, HWND other) {
  const HWND hung = g_testHung;
  const HWND ghost = g_testGhost;
  const RECT originalFrame = FloatingWindowFixture::Frame(hung);
  const LONG width = std::min<LONG>(320, (Layout::RectWidth(f.workArea) - f.metrics.gap) / 4);
  const LONG height = std::min<LONG>(240, (Layout::RectHeight(f.workArea) - f.metrics.gap) / 4);
  auto planned = [&](const Workspace& workspace, HWND hwnd) {
    std::vector<RECT> plan;
    const size_t index = workspace.TiledIndex(hwnd);
    return Layout::BuildWorkspaceLayoutPlan(workspace, f.workArea, f.metrics.gap, &plan) ==
                   Layout::LayoutPlanStatus::Success && index < plan.size()
               ? plan[index] : RECT{};
  };

  FloatingWindowFixture::AppMove(ghost, f.workArea.left + 25, f.workArea.top + 30, width, height);
  const RECT ghostShown = FloatingWindowFixture::Frame(ghost);
  const HWND third = f.CreateTestWindow(nullptr);
  f.Seed(TileLayout::Columns);
  Workspace workspace = f.Load();
  workspace.AdmitTiled(FloatingWindowFixture::Record(other));
  workspace.AdmitTiled(FloatingWindowFixture::Record(third));
  workspace.UpdateConstraints(hung, WindowConstraints{1, 1, f.metrics.dpi, true});
  g_workspaces.Save(f.key, workspace);

  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_STATECHANGE, hung);
  workspace = f.Load();
  check(workspace.Find(hung)->ghostSize.cx == width && workspace.Find(hung)->ghostSize.cy == height &&
            Layout::RectsNear(FloatingWindowFixture::Frame(ghost), ghostShown) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(other), planned(workspace, other)),
        "a ghost's siblings tile around its fixed size; the ghost stays where it is");
  const RECT appFrame = FloatingWindowFixture::Frame(hung);
  check(EqualRect(&originalFrame, &appFrame) && workspace.Find(hung)->constraints.minWidth == 1,
        "ghost layout keeps the real window frame and native limits intact");

  // Splitters: one that would move the ghost's planned frame is refused, one
  // between two other windows is not.
  const Workspace beforeResize = workspace;
  MoveSizeGesture gesture;
  gesture.hasRects = true;
  gesture.start = gesture.end = FloatingWindowFixture::Frame(other);
  gesture.end.left -= Layout::RectWidth(f.workArea) / 20;
  Commands::HandleUserResize(f.key, workspace, other, f.workArea, f.metrics.gap, gesture);
  check(f.Load().HasSameLayoutStateAs(beforeResize), "a splitter drag that would move the ghost is refused");
  workspace = f.Load();
  gesture.start = gesture.end = FloatingWindowFixture::Frame(third);
  gesture.end.left -= Layout::RectWidth(f.workArea) / 20;
  Commands::HandleUserResize(f.key, workspace, third, f.workArea, f.metrics.gap, gesture);
  const RECT ghostFrameAfter = planned(f.Load(), hung);
  const RECT ghostFrameBefore = planned(beforeResize, hung);
  check(!f.Load().HasSameLayoutStateAs(beforeResize) && EqualRect(&ghostFrameAfter, &ghostFrameBefore),
        "a splitter drag that leaves the ghost's frame alone is accepted");

  // Order: refused while it would move the ghost, accepted once the user has
  // dragged the ghost to where the new order puts it.
  Commands::DemoteFocusedWindow(ghost);
  check(f.Load().TiledIndex(hung) == 0, "demoting the focused ghost is refused while it can't move");
  Workspace demoted = f.Load();
  demoted.SwapTiled(hung, other);
  const RECT demotedFrame = planned(demoted, hung);
  FloatingWindowFixture::AppMove(ghost, demotedFrame.left, demotedFrame.top, width, height);
  Commands::DemoteFocusedWindow(ghost);
  check(f.Load().TiledIndex(hung) == 1, "the same demotion is accepted once the ghost is where it lands");

  MoveSizeGesture drop;
  drop.hasDropPoint = true;
  drop.dropPoint = SharedGeometry::RectCenter(FloatingWindowFixture::Frame(ghost));
  workspace = f.Load();
  g_settings.mouseMoveBehavior = MouseMoveBehavior::Swap;
  Commands::HandleUserMove(f.key, workspace, other, drop, f.workArea);
  check(f.Load().TiledIndex(hung) == 1 && f.Load().TiledIndex(other) == 0,
        "dropping a sibling onto the ghost is refused: the ghost would have to move");

  g_testGhost = nullptr;
  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_STATECHANGE, hung);
  workspace = f.Load();
  check(workspace.Find(hung)->ghostSize.cx == 0 && workspace.Find(hung)->ghostSize.cy == 0 &&
            Layout::RectWidth(FloatingWindowFixture::Frame(hung)) > width,
        "after recovery the actual app uses its tile without the ghost's fixed size");
  g_testGhost = ghost;
}

// While an app is hung, MultiWM reads its window's state from the ghost DWM shows
// for it, and the ghost's events reach the WM thread as the window's. Real
// visible test windows; the ghost pairing is faked.
static void RunGhostWindowTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hung = f.hwnd;
  const HWND ghost = f.CreateTestWindow(nullptr);
  const HWND other = f.CreateTestWindow(nullptr);
  Platform::Windows::GhostApi& api = Platform::Windows::Ghosts();
  const Platform::Windows::GhostApi saved = api;
  api = {TestGhostFromHung, TestHungFromGhost};
  g_testHung = hung;
  g_testGhost = ghost;
  using Platform::Windows::GetPhysicalSuspensionReason;
  using Platform::Windows::IsSuspendedOrCloaked;

  check(GetPhysicalSuspensionReason(hung) == SuspensionReason::None && !IsSuspendedOrCloaked(hung),
        "a hung window whose ghost is restored reads as restored");
  ShowWindow(ghost, SW_MINIMIZE);
  check(!IsIconic(hung) && GetPhysicalSuspensionReason(hung) == SuspensionReason::Minimized &&
            IsSuspendedOrCloaked(hung),
        "minimizing the ghost minimizes the hung window, which Windows itself still shows as restored");

  // The model follows: suspended with its slot kept, then tiled again (Automatic
  // mode; in Manual mode a minimize leaves the group, ghost or not).
  g_wm.managementMode = ManagementMode::Automatic;
  f.Seed(TileLayout::Columns);
  Reconcile::ReconcileKnownWindows(Reconcile::ReconcileScope::Participation, hung);
  const Workspace afterMinimize = f.Load();
  const WindowRecord* record = afterMinimize.Find(hung);
  check(record && record->state == ManageState::Suspended && record->suspensionReason == SuspensionReason::Minimized &&
            afterMinimize.LogicalIndex(hung) != Workspace::kNotFound,
        "a hung window minimized through its ghost is suspended and keeps its slot");
  ShowWindow(ghost, SW_RESTORE);
  Reconcile::ReconcileKnownWindows(Reconcile::ReconcileScope::Participation, hung);
  check(f.Load().IsTiled(hung), "restoring the ghost tiles the hung window again");

  CheckGhostLayoutAndCommands(check, f, other);

  // A hung window that loses its tile can't be placed while its ghost shows. It
  // gets its floating place once the app answers.
  {
    g_settings.automaticWindowLimit = 1;
    f.Seed(TileLayout::Columns);
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    workspace.AdmitTiled(FloatingWindowFixture::Record(other));
    workspace.AdmitTiled(FloatingWindowFixture::Record(hung));
    workspace.MarkSettled(other);
    workspace.MarkSettled(hung);
    g_workspaces.Save(f.key, workspace);
    FloatingWindowFixture::AppMove(hung, f.workArea.left, f.workArea.top, 420, 310);
    const RECT tile = FloatingWindowFixture::Frame(hung);
    Placement::ArrangeWorkspace(f.key);
    const RECT whileHung = FloatingWindowFixture::Frame(hung);
    check(f.Load().Find(hung)->state == ManageState::Floating && EqualRect(&tile, &whileHung),
          "a hung window past the limit floats, still where it was");
    g_testGhost = nullptr;
    Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_STATECHANGE, hung);
    Reconcile::ReconcileSettledKnownWindows({hung}, false);
    Placement::ArrangeDueWorkspaces();
    const POINT center = SharedGeometry::RectCenter(FloatingWindowFixture::Frame(hung));
    check(std::abs(center.x - f.center.x) <= 2 && std::abs(center.y - f.center.y) <= 2 &&
              !f.Load().Find(hung)->pendingFloatingPlacement,
          "once the app answers, it gets its floating place");
    g_testGhost = ghost;
    g_settings.automaticWindowLimit = 0;
  }

  // Events: a ghost's events are its hung window's; its destroy is not.
  struct Posted { UINT message; WPARAM wParam; LPARAM lParam; };
  auto drain = [] {
    std::vector<Posted> posted;
    MSG msg{};
    while (PeekMessageW(&msg, reinterpret_cast<HWND>(-1), WM_APP, WM_APP + 64, PM_REMOVE)) {
      posted.push_back({msg.message, msg.wParam, msg.lParam});
    }
    return posted;
  };
  auto postedOnly = [&](UINT message, WPARAM wParam, LPARAM lParam) {
    const auto posted = drain();
    return posted.size() == 1 && posted[0].message == message && posted[0].wParam == wParam &&
           posted[0].lParam == lParam;
  };
  auto stateChangeOf = [&](HWND hwnd) {
    return postedOnly(WM_APP_WINDOW_EVENT, EVENT_OBJECT_STATECHANGE, reinterpret_cast<LPARAM>(hwnd));
  };
  auto send = [](DWORD event, HWND hwnd) {
    Platform::WindowEvents::WinEventProc(nullptr, event, hwnd, OBJID_WINDOW, CHILDID_SELF, 0, 0);
  };
  HWND eventGhost = nullptr, eventWindow = nullptr;
  WinEventTestThread ghostThread([&] {
    eventGhost = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
                                 f.workArea.left, f.workArea.top, 400, 300,
                                 nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    eventWindow = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 400, 300,
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
  });
  check(eventGhost && eventWindow, "create foreign-thread windows for ghost routing");
  g_testGhost = eventGhost;
  g_wm.threadId.store(GetCurrentThreadId(), std::memory_order_release);
  drain();
  send(EVENT_OBJECT_LOCATIONCHANGE, eventGhost);
  check(drain().empty() && g_wm.ghosts.empty(), "a ghost isn't recognized from a location change alone");
  send(EVENT_SYSTEM_MINIMIZESTART, eventGhost);
  check(stateChangeOf(hung) && g_wm.ghosts.count(eventGhost) == 1,
        "minimizing a ghost has the WM thread look at its hung window again");
  send(EVENT_OBJECT_LOCATIONCHANGE, eventGhost);
  check(stateChangeOf(hung), "a known ghost's other events count for its hung window too");
  send(EVENT_SYSTEM_FOREGROUND, eventGhost);
  check(postedOnly(WM_APP_FOREGROUND_CHANGED, reinterpret_cast<WPARAM>(hung), 0),
        "a ghost in front means its hung window is");
  send(EVENT_SYSTEM_MOVESIZESTART, eventGhost);
  check(Gestures::IsMoveSizeGestureInProgress(hung) &&
            postedOnly(WM_APP_MOVE_SIZE_START, reinterpret_cast<WPARAM>(hung), reinterpret_cast<LPARAM>(eventGhost)),
        "a ghost drag starts a preview for the hung window using the displayed ghost");
  const RECT ghostStart = FloatingWindowFixture::Frame(eventGhost);
  FloatingWindowFixture::AppMove(eventGhost, ghostStart.left + 30, ghostStart.top + 20,
                                 Layout::RectWidth(ghostStart), Layout::RectHeight(ghostStart));
  send(EVENT_SYSTEM_MOVESIZEEND, eventGhost);
  check(postedOnly(WM_APP_MOVE_SIZE_END, reinterpret_cast<WPARAM>(hung), 0) &&
            Gestures::ConsumeMoveSizeGesture(hung).intent == MoveSizeIntent::Move,
        "a ghost drag uses its displayed frame and queues the hung window's move");
  send(EVENT_OBJECT_DESTROY, eventGhost);
  check(stateChangeOf(hung) && g_wm.ghosts.empty(),
        "a ghost's destroy, when the app recovers, is a state change, never the window's destroy");
  send(EVENT_SYSTEM_MINIMIZESTART, eventWindow);
  check(drain().size() == 1 && g_wm.ghosts.empty(), "an untracked window that is no ghost is handled as before");

  // Without the user32 exports there is no ghost to follow.
  api = {};
  ShowWindow(ghost, SW_MINIMIZE);
  check(GetPhysicalSuspensionReason(hung) == SuspensionReason::None, "without the exports, the window's own state counts");

  api = saved;
  g_testHung = g_testGhost = nullptr;
  g_wm.ghosts.clear();
  drain();
  g_wm.threadId.store(0, std::memory_order_release);
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u ghost window checks.\n", check.passed);
}

// A real window on its own thread that is too busy to answer WM_GETMINMAXINFO
// while `slow` is set, as an app just after it appears can be.
struct SlowLimitsWindow {
  std::atomic<bool> slow{true};
  HWND hwnd = nullptr;
  HANDLE thread = nullptr;
  HANDLE ready = nullptr;
  RECT frame{};

  static LRESULT CALLBACK Proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_APP) {
      SetEvent(reinterpret_cast<HANDLE>(wparam));
      WaitForSingleObject(reinterpret_cast<HANDLE>(lparam), 3000);
      return 0;
    }
    auto* self = reinterpret_cast<SlowLimitsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_GETMINMAXINFO && self && self->slow) {
      Sleep(3 * Platform::Windows::kAppResponseTimeoutMs);  // Longer than the query waits.
      return 0;
    }
    if (message == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(hwnd, message, wparam, lparam);
  }

  static DWORD WINAPI Thread(LPVOID parameter) {
    auto* self = static_cast<SlowLimitsWindow*>(parameter);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = Proc;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = L"MultiWMSlowLimitsTest";
    RegisterClassW(&windowClass);
    self->hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE,
                                 windowClass.lpszClassName, L"MultiWM slow limits test", WS_POPUP,
                                 self->frame.left, self->frame.top, 400, 300, nullptr, nullptr,
                                 windowClass.hInstance, nullptr);
    if (self->hwnd) {
      SetWindowLongPtrW(self->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
      SetLayeredWindowAttributes(self->hwnd, 0, 0, LWA_ALPHA);
      ShowWindow(self->hwnd, SW_SHOWNOACTIVATE);
    }
    SetEvent(self->ready);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
    return 0;
  }

  explicit SlowLimitsWindow(const RECT& workArea) {
    frame = {workArea.left + 40, workArea.top + 40, 0, 0};
    ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread = CreateThread(nullptr, 0, Thread, this, 0, nullptr);
    WaitForSingleObject(ready, 5000);
  }
  ~SlowLimitsWindow() {
    slow = false;
    if (hwnd) PostMessageW(hwnd, WM_CLOSE, 0, 0);
    if (thread) WaitForSingleObject(thread, 5000);
    if (thread) CloseHandle(thread);
    if (ready) CloseHandle(ready);
  }
};

// Lets the test windows apply what was asked of them, then hands MultiWM their
// answers to "not on top" (Reconcile::NotOnTopLanded). A test window answers
// WM_NULL at once (same thread), before it applies a queued "not on top"; an
// app answers after. So answers are taken only once the thread checked its
// messages, as the WM thread gets them from an app.
static void TakeNotOnTopAnswers() {
  CheckTestThreadMessages();
  MSG msg;
  while (PeekMessageW(&msg, nullptr, WM_APP_NOT_ON_TOP_ANSWERED, WM_APP_NOT_ON_TOP_ANSWERED, PM_REMOVE)) {
    Reconcile::NotOnTopLanded(reinterpret_cast<HWND>(msg.lParam), msg.wParam);
  }
}

// Keep Pinned Windows on Top: any visible window pinned to all desktops,
// managed or not, is put on top once a pin may have changed or when a pass
// looks at it, and made ordinary again once unpinned or with the setting off.
// "On top" is asked without waiting (SWP_ASYNCWINDOWPOS): a test window on this
// thread applies it when the thread checks its messages.
static void RunKeepPinnedOnTopTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.CreateTestWindow(nullptr);
  const GUID windowPin{0xC2DDEA68, 0x66F2, 0x4CF9, {0x82, 0x64, 0x1B, 0xFD, 0x00, 0xFB, 0xBB, 0xAC}};
  auto topmost = [](HWND window) {
    CheckTestThreadMessages();
    return (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
  };
  auto afterPass = [](const std::vector<HWND>& dirty) {
    TakeNotOnTopAnswers();
    Reconcile::KeepPinnedWindowsOnTopAfterSettledPass(dirty);
  };
  auto pinChanged = [&] {
    g_wm.ruleRuns.pinsChanged = true;
    afterPass({});
  };

  check(!g_workspaces.IsTracked(hwnd), "MultiWM doesn't manage the window");
  f.SetWindowDesktop(windowPin, hwnd);
  pinChanged();
  check(topmost(hwnd), "a pinned window MultiWM doesn't manage is put on top");
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  pinChanged();
  check(!topmost(hwnd), "and taken off the top once unpinned");

  f.SetWindowDesktop(windowPin, hwnd);
  afterPass({hwnd});
  check(topmost(hwnd), "a pinned window a pass looks at is put on top");
  g_settings.keepPinnedOnTop = false;
  pinChanged();  // As after a settings reload.
  check(!topmost(hwnd) && !g_wm.Window(hwnd).onTop, "turning the setting off takes it off the top");

  g_settings.keepPinnedOnTop = true;
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);  // The app's own.
  pinChanged();
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  pinChanged();
  check(topmost(hwnd), "an app's own on top stays after unpinning");
  SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  CheckTestThreadMessages();

  // Unpinned and pinned again before the app handles "not on top": the window
  // still shows "on top", but "on top" is asked again and lands after it.
  f.SetWindowDesktop(windowPin, hwnd);
  pinChanged();
  check(topmost(hwnd), "pinned again, it is on top");
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  g_wm.ruleRuns.pinsChanged = true;
  Reconcile::KeepPinnedWindowsOnTopAfterSettledPass({});  // "Not on top" waits.
  f.SetWindowDesktop(windowPin, hwnd);
  g_wm.ruleRuns.pinsChanged = true;
  Reconcile::KeepPinnedWindowsOnTopAfterSettledPass({});
  check(topmost(hwnd), "pinned again before the app catches up, it stays on top");
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  pinChanged();
  check(!topmost(hwnd), "and leaves the top once unpinned");
  pinChanged();
  check(!g_wm.Window(hwnd).leavingTop, "a landed \"not on top\" is forgotten");
  g_wm.windows[hwnd].leavingTop = 2;
  Reconcile::NotOnTopLanded(hwnd, 1);
  check(g_wm.Window(hwnd).leavingTop, "an answer to an older \"not on top\" leaves a later one waiting");
  Reconcile::NotOnTopLanded(hwnd, 2);
  check(!g_wm.Window(hwnd).leavingTop, "and the answer to the latest one forgets it");
  // A reload's old WM thread took its answers along: the entry is asked again.
  g_wm.windows[hwnd].leavingTop = 3;
  pinChanged();
  TakeNotOnTopAnswers();
  check(!g_wm.Window(hwnd).leavingTop, "a \"not on top\" whose answer was lost is asked again");
  std::printf("Passed %u keep pinned on top checks.\n", check.passed);
}

// The window side of leased placements (Placement::g_windowPort) with a scripted
// app behind it: a scripted window answers placements and size-limit queries as
// told, at once, where a real app would need a paused thread and a timeout.
// Windows not scripted, and ones told to answer normally, go to Windows. Puts
// the real seam back when it goes out of scope.
class ScriptedWindows {
 public:
  enum class Answer {
    Normally,      // As the real window does.
    NotAtAll,      // Busy: placements and size-limit queries time out.
    IgnoresPlacements,  // Placements time out; queries are answered.
    Refuses,       // Placements are refused; queries are answered.
    AdjustsTo,     // Placements land at `adjustedFrame` instead; queries are answered.
    DeniesAccess,  // MultiWM may not move it.
  };
  struct Script {
    Answer answer = Answer::Normally;
    RECT adjustedFrame{};
    std::vector<RECT>* requestedFrames = nullptr;
    void (*onPlacement)(HWND) = nullptr;
  };

  ScriptedWindows() : saved_(Placement::g_windowPort) { Placement::g_windowPort = {Place, AskLimits}; }
  ~ScriptedWindows() {
    Placement::g_windowPort = saved_;
    Scripts().clear();
  }
  ScriptedWindows(const ScriptedWindows&) = delete;
  ScriptedWindows& operator=(const ScriptedWindows&) = delete;
  Script& operator[](HWND hwnd) { return Scripts()[hwnd]; }

 private:
  static std::unordered_map<HWND, Script>& Scripts() {
    static std::unordered_map<HWND, Script> scripts;
    return scripts;
  }
  static Script* Find(HWND hwnd) {
    const auto it = Scripts().find(hwnd);
    return it == Scripts().end() ? nullptr : &it->second;
  }

  static PlacementObservation Place(HWND hwnd, bool canMove, const RECT& target, bool positionOnly,
                                    const WindowConstraints* limitsQuery) {
    Script* script = Find(hwnd);
    if (script) {
      if (script->requestedFrames) script->requestedFrames->push_back(target);
      if (auto call = std::exchange(script->onPlacement, nullptr)) call(hwnd);
      script = Find(hwnd);
    }
    if (!script || script->answer == Answer::Normally) {
      return Platform::Windows::PlaceWindowChecked(hwnd, canMove, target, positionOnly, limitsQuery);
    }
    PlacementObservation observation;
    observation.requested = target;
    Platform::Windows::GetWindowFrameRect(hwnd, &observation.observed);
    observation.before = observation.observed;
    switch (script->answer) {
      case Answer::NotAtAll:
      case Answer::IgnoresPlacements: observation.result = PlacementResult::Unresponsive; break;
      case Answer::Refuses: observation.result = PlacementResult::Refused; break;
      case Answer::DeniesAccess: observation.result = PlacementResult::AccessDenied; break;
      case Answer::AdjustsTo: {
        const RECT& frame = script->adjustedFrame;
        FloatingWindowFixture::AppMove(hwnd, frame.left, frame.top, Layout::RectWidth(frame), Layout::RectHeight(frame));
        Platform::Windows::GetWindowFrameRect(hwnd, &observation.observed);
        observation.placementIssued = true;
        observation.result = PlacementResult::AdjustedByWindow;
        break;
      }
      case Answer::Normally: break;
    }
    return observation;
  }

  static WindowConstraints AskLimits(HWND hwnd) {
    const Script* script = Find(hwnd);
    if (script && script->answer == Answer::NotAtAll) {
      WindowConstraints none;
      none.lastProbeError = ERROR_TIMEOUT;
      return none;
    }
    return Platform::Windows::ProbeWindowConstraints(hwnd);
  }

  Placement::WindowPort saved_;
};

// PlaceUnderLease through its interface: what each answer of the window leaves
// on its record and lease, tiled and floating, for a new placement and a repair.
static void RunLeasedPlacementTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  ScriptedWindows windows;
  using Answer = ScriptedWindows::Answer;
  using Kind = Placement::ConformanceLeaseKind;
  const HWND hwnd = f.hwnd;
  const RECT start = FloatingWindowFixture::Frame(hwnd);
  const RECT target{start.left + 60, start.top + 40, start.left + 560, start.top + 390};
  windows[hwnd].adjustedFrame = {target.left, target.top, target.left + 450, target.top + 320};
  auto lease = [&] { return FloatingWindowFixture::Lease(hwnd); };
  auto frameAt = [&](const RECT& rect) { return Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), rect); };
  // Places the window at `target` under a `kind` lease, the window answering
  // `answer`, as a repair of `repairing` or, without one, from scratch.
  auto place = [&](Kind kind, Answer answer, const Placement::ConformanceLease* repairing = nullptr) {
    f.Seed(kind == Kind::Floating ? TileLayout::Floating : TileLayout::Columns);
    if (!repairing) FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, start.left, start.top, Layout::RectWidth(start), Layout::RectHeight(start));
    windows[hwnd].answer = answer;
    Workspace workspace = f.Load();
    const Placement::ConstraintProbeRefresh limits = Placement::AskSizeLimits(workspace, hwnd);
    const Placement::LeasedPlacementOutcome outcome = Placement::PlaceUnderLease(
        workspace, hwnd, {.target = target, .lease = kind, .limits = &limits, .repairing = repairing});
    g_workspaces.Save(f.key, workspace);
    return outcome;
  };
  auto result = [&] { return f.Load().Find(hwnd)->lastPlacementResult; };

  for (const Kind kind : {Kind::Tiled, Kind::Floating}) {
    place(kind, Answer::Normally);
    check(frameAt(target) && result() == PlacementResult::Success && lease() && lease()->kind == kind &&
              EqualRect(&lease()->expectedRect, &target) && !lease()->repairDueTickMs,
          "a placement that lands starts a lease holding the window there, with no retry due");
    for (const Answer answer : {Answer::NotAtAll, Answer::Refuses}) {
      place(kind, answer);
      check(frameAt(start) && lease() && lease()->kind == kind && EqualRect(&lease()->expectedRect, &target) &&
                lease()->repairDueTickMs,
            "a placement the app doesn't answer, or refuses, starts a lease that retries it");
    }
    const auto denied = place(kind, Answer::DeniesAccess);
    check(denied.action == Workspace::PlacementAction::Float && !lease(),
          "a window MultiWM may not move is floated, and no lease holds it");
  }
  place(Kind::Tiled, Answer::AdjustsTo);
  check(frameAt(windows[hwnd].adjustedFrame) && lease() && lease()->repairDueTickMs,
        "a tile the app adjusts is retried");
  // Its echo then matches what was observed, so it isn't taken for the app's
  // own size (HandleTiledWindowLocationChange).
  check(f.Load().Find(hwnd)->sizeOrigin == Model::SizeOrigin::Tile &&
            SharedGeometry::SameSize(f.Load().Find(hwnd)->lastObservedRect, windows[hwnd].adjustedFrame),
        "a tile the app resizes to near it keeps the tile's size as its origin");
  place(Kind::Floating, Answer::AdjustsTo);
  check(frameAt(windows[hwnd].adjustedFrame) && !lease(), "a floating window the app adjusts keeps the app's frame");

  // Places the floating window as `hint` asks with no lease running, the window
  // answering `answer`.
  const Placement::FloatingPlacementHint retryFrame{.intent = Placement::FloatingPlacementIntent::RetryFrame,
                                                    .retryFrame = target};
  auto placeWithoutLease = [&](Answer answer, const Placement::FloatingPlacementHint& hint) {
    f.Seed(TileLayout::Floating);
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, start.left, start.top, Layout::RectWidth(start), Layout::RectHeight(start));
    windows[hwnd].answer = answer;
    Workspace workspace = f.Load();
    workspace.AwaitFloatingPlacement(hwnd, hint);
    g_workspaces.Save(f.key, workspace);
    Placement::PlaceWindowsAwaitingFloatingPlacement(f.key);
  };
  // No deadline is left to give it up, and every arrangement would send it again.
  placeWithoutLease(Answer::Refuses, retryFrame);
  check(result() == PlacementResult::Refused && !f.Load().Find(hwnd)->pendingFloatingPlacement && !lease(),
        "a retry refused with no lease left is given up");
  const UINT savedLeaseMs = std::exchange(g_settings.conformanceLeaseMs, 0);
  placeWithoutLease(Answer::Refuses, {Placement::FloatingPlacementIntent::CenterWithFloatingSize});
  g_settings.conformanceLeaseMs = savedLeaseMs;
  check(result() == PlacementResult::Refused && !f.Load().Find(hwnd)->pendingFloatingPlacement && !lease(),
        "with leases off, a refused floating placement is given up too");
  placeWithoutLease(Answer::Normally, retryFrame);
  check(frameAt(target) && !f.Load().Find(hwnd)->pendingFloatingPlacement && lease() &&
            lease()->kind == Kind::Floating && EqualRect(&lease()->expectedRect, &target),
        "a retry that lands after its lease ended is held there, as a tile is");

  // A new window the companion already put where MultiWM places it: nothing
  // moves, yet the first placement holds it, as the app may still move it.
  for (const Kind kind : {Kind::Tiled, Kind::Floating}) {
    f.Seed(kind == Kind::Floating ? TileLayout::Floating : TileLayout::Columns);
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, target.left, target.top, Layout::RectWidth(target), Layout::RectHeight(target));
    windows[hwnd].answer = Answer::Normally;
    auto placeInPlace = [&] {
      Workspace workspace = f.Load();
      const Placement::ConstraintProbeRefresh limits = Placement::AskSizeLimits(workspace, hwnd);
      const auto outcome = Placement::PlaceUnderLease(workspace, hwnd, {.target = target, .lease = kind, .limits = &limits});
      g_workspaces.Save(f.key, workspace);
      return outcome;
    };
    const auto first = placeInPlace();
    check(!first.observation.placementIssued && lease() && lease()->kind == kind &&
              EqualRect(&lease()->expectedRect, &target),
          "a new window already where it goes is held there by its first placement");
    FloatingWindowFixture::ClearLeases();
    placeInPlace();
    check(!lease(), "a later placement that moves nothing starts no lease");
  }

  // Repairs count their attempts, back off while the app doesn't answer, and
  // never move the deadline.
  place(Kind::Tiled, Answer::NotAtAll);
  const Placement::ConformanceLease first = *lease();
  const ULONGLONG before = Placement::g_leaseClock();
  place(Kind::Tiled, Answer::NotAtAll, &first);
  const ULONGLONG after = Placement::g_leaseClock();
  const ULONGLONG backoff = Placement::ConformanceRetryDelayMs(PlacementResult::Unresponsive, 1);
  check(lease() && lease()->attempts == 1 && lease()->repairDueTickMs >= before + backoff &&
            lease()->repairDueTickMs <= after + backoff && lease()->expiresAtTickMs == first.expiresAtTickMs,
        "a repair the app doesn't answer is counted and retried twice as far off");
  const Placement::ConformanceLease second = *lease();
  place(Kind::Tiled, Answer::Normally, &second);
  check(frameAt(target) && lease() && lease()->attempts == 2 && !lease()->repairDueTickMs &&
            lease()->expiresAtTickMs == first.expiresAtTickMs,
        "a repair that lands keeps the lease to its deadline, with nothing more due");
  check(Placement::ConformanceRetryDelayMs(PlacementResult::Success, 3) == 75 &&
            Placement::ConformanceRetryDelayMs(PlacementResult::Unresponsive, 1) == 150 &&
            Placement::ConformanceRetryDelayMs(PlacementResult::Unresponsive, 9) == 75 * 16,
        "repairs of a window that doesn't answer back off, up to 16 times the interval");

  // A change to what the companion snapshot publishes of a lease (its frame,
  // whether it holds the app's size, that it runs) moves the lease revision,
  // so the snapshot is published again; a repair's bookkeeping doesn't.
  {
    Placement::PendingProofs proofs;
    const Placement::ConformanceLeaseTiming timing{3000, 75};
    uint64_t last = proofs.LeaseRevision();
    auto moved = [&] { return std::exchange(last, proofs.LeaseRevision()) != proofs.LeaseRevision(); };
    Placement::ConformanceLease held;
    proofs.BeginLease(hwnd, Kind::Floating, target, nullptr, false, 1000, timing, false);
    check(moved() && proofs.ReadLease(hwnd, 1000, &held) == Placement::ConformanceLeaseReadResult::Active,
          "a lease that starts moves the lease revision");
    proofs.BeginLease(hwnd, Kind::Floating, target, nullptr, true, 1100, timing, false);
    proofs.RecordLeaseAttempt(hwnd, held.generation, 1200, nullptr);
    proofs.SettleLeaseFrame(hwnd, held.generation, target);
    check(!moved(), "the same hold observed again, a repair attempt or the same frame settled doesn't");
    proofs.BeginLease(hwnd, Kind::Floating, target, nullptr, false, 1300, timing, true);
    check(moved(), "holding the app's size instead moves it");
    const RECT shifted{target.left + 10, target.top, target.right + 10, target.bottom};
    proofs.SettleLeaseFrame(hwnd, held.generation, shifted);
    check(moved(), "a new frame settled moves it");
    proofs.CancelLease(hwnd, 0);
    check(moved(), "a lease that ends moves it");
  }

  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u leased placement checks.\n", check.passed);
}

// Random sequences of what apps do to tiles MultiWM holds: answer, refuse,
// ignore or adjust placements, drift, answer late, while the lease clock runs.
// Through the production handlers. After every step: a lease never moves its
// deadline, never holds longer than Keep Windows in Place, counts its attempts
// up, and is gone once the timer runs after its deadline; a window leaves its
// tile only when its lease ends with it elsewhere, and then floats. When every
// app answers again and time passes, every tiled window is on its tile and
// nothing holds it. MULTIWM_DEEP_CHECKS=1 runs more sequences.
static void RunRandomLeaseTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  ScriptedWindows windows;
  using Answer = ScriptedWindows::Answer;
  const HWND hwnds[] = {f.hwnd, f.CreateTestWindow(nullptr)};
  const char* deepSetting = std::getenv("MULTIWM_DEEP_CHECKS");
  const bool deep = deepSetting && std::strcmp(deepSetting, "1") == 0;
  const int runs = deep ? 400 : 40;
  constexpr int kSteps = 40;
  std::mt19937 rng(20261212);
  auto pick = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); };
  constexpr Answer kAnswers[] = {Answer::Normally, Answer::NotAtAll, Answer::IgnoresPlacements, Answer::Refuses,
                                 Answer::AdjustsTo};
  constexpr const char* kAnswerNames[] = {"answers", "doesn't answer", "ignores placements", "refuses",
                                          "adjusts placements"};
  std::string trace;
  auto verify = [&](bool ok, const char* what) {
    if (!ok) std::fprintf(stderr, "Random lease sequence:\n%s", trace.c_str());
    check(ok, what);
  };
  auto tileOf = [&](HWND hwnd, RECT* tile) {
    const Workspace workspace = f.Load();
    return Placement::GetCurrentAuthoritativeTiledRect(f.key, workspace, hwnd, tile);
  };
  struct Seen {
    uint64_t generation = 0;
    ULONGLONG expires = 0;
    unsigned attempts = 0;
  };
  size_t steps = 0;
  for (int run = 0; run < runs; ++run) {
    trace.clear();
    FloatingWindowFixture::ClearLeases();
    for (HWND hwnd : hwnds) {
      windows[hwnd].answer = Answer::Normally;
      windows[hwnd].adjustedFrame = {f.workArea.left + 30, f.workArea.top + 30, f.workArea.left + 330,
                                     f.workArea.top + 230};
      g_wm.windows[hwnd].answers = {};
    }
    Workspace seeded;
    seeded.SetLayout(TileLayout::Columns);
    for (HWND hwnd : hwnds) {
      seeded.AdmitTiled(FloatingWindowFixture::Record(hwnd));
      seeded.MarkSettled(hwnd);
    }
    g_workspaces.Save(f.key, seeded);
    Placement::ArrangeWorkspace(f.key);
    std::unordered_map<HWND, Seen> seen;
    for (int step = 0; step < kSteps; ++step, ++steps) {
      const int which = pick(2);
      const HWND hwnd = hwnds[which];
      const std::string name = "window " + std::to_string(which + 1);
      CheckTestThreadMessages();
      const int action = pick(6);
      const Workspace before = f.Load();
      switch (action) {
        case 0: {
          const int answer = pick(static_cast<int>(std::size(kAnswers)));
          windows[hwnd].answer = kAnswers[answer];
          trace += "  " + name + " now " + kAnswerNames[answer] + "\n";
          break;
        }
        case 1: {
          RECT tile{};
          if (!tileOf(hwnd, &tile)) break;
          const LONG dx = pick(41) - 20;
          const LONG dw = pick(41) - 20;
          FloatingWindowFixture::AppMove(hwnd, tile.left + dx, tile.top, Layout::RectWidth(tile) + dw,
                                         Layout::RectHeight(tile));
          Placement::HandleTiledWindowLocationChange(hwnd);
          trace += "  the app moves " + name + " by " + std::to_string(dx) + " and resizes it by " +
                   std::to_string(dw) + "\n";
          break;
        }
        case 2:
          RunLeaseRepair(hwnd);
          trace += "  " + name + "'s lease repairs it when due\n";
          break;
        case 3: {
          const ULONGLONG wait = static_cast<ULONGLONG>(pick(1500));
          AdvanceLeaseClockTo(Placement::g_leaseClock() + wait);
          CheckTestThreadMessages();
          // Read before the timer runs: the clock goes on, and a lease that
          // ends after it is for the next timer.
          const ULONGLONG timerRan = Placement::g_leaseClock();
          Placement::ProcessConformanceTimer();
          trace += "  " + std::to_string(wait) + " ms pass and the lease timer runs\n";
          verify(std::ranges::none_of(TestLeases(),
                                      [&](const auto& entry) { return entry.second.expiresAtTickMs <= timerRan; }),
                 "the lease timer ends every lease past its deadline");
          break;
        }
        case 4:
          Placement::ArrangeWorkspace(f.key);
          trace += "  the workspace is arranged\n";
          break;
        case 5:
          windows[hwnd].answer = Answer::Normally;
          Placement::RetryAfterAnswer(hwnd);
          trace += "  " + name + " answers again\n";
          break;
      }
      const ULONGLONG now = Placement::g_leaseClock();
      for (const auto& [leased, lease] : TestLeases()) {
        Seen& last = seen[leased];
        if (last.generation == lease.generation) {
          verify(lease.expiresAtTickMs == last.expires, "a lease never moves its deadline");
          verify(lease.attempts >= last.attempts, "a lease's attempts only count up");
        }
        verify(lease.expiresAtTickMs <= now + g_settings.conformanceLeaseMs,
               "a lease holds no longer than Keep Windows in Place");
        last = {lease.generation, lease.expiresAtTickMs, lease.attempts};
      }
      std::vector<std::wstring> errors;
      verify(f.Load().Validate(f.key, L"random leases", &errors, false), "the workspace stays valid");
      // A lease that ends with its window off the tile floats it
      // (FinalizeExpiredConformanceLease); nothing else takes a tile away.
      for (HWND each : hwnds) {
        if (!before.IsTiled(each) || f.Load().IsTiled(each)) continue;
        verify(action == 3 && f.Load().Find(each) && f.Load().Find(each)->state == ManageState::Floating,
               "a window leaves its tile only by floating, when its lease ends");
        trace += "  (window " + std::to_string(each == hwnds[0] ? 1 : 2) + " floated)\n";
      }
    }

    // Every app answers, and time passes.
    for (HWND hwnd : hwnds) windows[hwnd].answer = Answer::Normally;
    for (int round = 0; round < 4; ++round) {
      for (HWND hwnd : hwnds) Placement::RetryAfterAnswer(hwnd);
      Placement::ArrangeWorkspace(f.key);
      ULONGLONG last = Placement::g_leaseClock();
      for (const auto& [leased, lease] : TestLeases()) last = std::max(last, lease.expiresAtTickMs);
      AdvanceLeaseClockTo(last);
      CheckTestThreadMessages();
      Placement::ProcessConformanceTimer();
    }
    trace += "  every app answers, and time passes\n";
    verify(TestLeases().empty(), "nothing holds a window once every app answers and time passes");
    for (HWND hwnd : hwnds) {
      RECT tile{};
      if (!f.Load().IsTiled(hwnd)) continue;
      verify(tileOf(hwnd, &tile) && Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), tile),
             "every tiled window ends on its tile once every app answers");
    }
  }
  for (HWND hwnd : hwnds) g_wm.windows[hwnd].answers = {};
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u random lease checks (%d sequences, %zu steps).\n", check.passed, runs, steps);
}

static void RunUnresponsivePlacementTest() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  // The wait is kAppResponseTimeoutMs whatever Window Change Delay says.
  g_settings.reconcileDelayMs = 2000;
  SlowLimitsWindow paused(f.workArea);
  check(paused.hwnd != nullptr, "create the window to pause");
  paused.slow = false;
  f.Seed(TileLayout::Columns);
  Workspace before = f.Load();
  before.AdmitTiled(FloatingWindowFixture::Record(paused.hwnd));
  g_workspaces.Save(f.key, before);
  Placement::ArrangeWorkspace(f.key);
  before = f.Load();
  Workspace candidate = before;
  candidate.SetLayout(TileLayout::Rows);
  Placement::RememberPendingLayoutMutation(f.key, before, candidate, f.hwnd,
                                           Placement::UserLayoutMutationKind::Resize, L"Resize");
  g_workspaces.Save(f.key, candidate);

  const HANDLE pausedEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const HANDLE resumeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  check(pausedEvent && resumeEvent &&
            PostMessageW(paused.hwnd, WM_APP, reinterpret_cast<WPARAM>(pausedEvent),
                         reinterpret_cast<LPARAM>(resumeEvent)) &&
            WaitForSingleObject(pausedEvent, 3000) == WAIT_OBJECT_0 &&
            !IsHungAppWindow(paused.hwnd),
        "the window has stopped pumping before Windows marks it hung");
  const ULONGLONG start = GetTickCount64();
  Placement::ArrangeWorkspace(f.key);
  const ULONGLONG elapsed = GetTickCount64() - start;
  // GetTickCount64 advances in steps of about 16 ms.
  check(elapsed + 16 >= Platform::Windows::kAppResponseTimeoutMs && elapsed < 1000,
        "retile waits the app response timeout, not Window Change Delay, and returns while the app is paused");
  const Workspace deferred = f.Load();
  check(deferred.Find(paused.hwnd)->lastPlacementResult == PlacementResult::Unresponsive &&
            deferred.Find(f.hwnd)->lastPlacementResult == PlacementResult::Success,
        "retile defers the unresponsive window and places its responsive sibling");
  ULONGLONG lastDeadline = 0;
  for (const auto& [window, lease] : TestLeases()) lastDeadline = std::max(lastDeadline, lease.expiresAtTickMs);
  AdvanceLeaseClockTo(lastDeadline);
  Placement::ProcessConformanceTimer();
  const Workspace settled = f.Load();
  check(settled.Layout() == TileLayout::Rows && settled.IsTiled(paused.hwnd) &&
            !Placement::g_pendingProofs.FindLayoutMutation(f.key),
        "the deadline keeps the resize and the unresponsive window's slot");

  SetEvent(resumeEvent);
  DWORD_PTR ignored = 0;
  check(SendMessageTimeoutW(paused.hwnd, WM_NULL, 0, 0, SMTO_BLOCK, 3000, &ignored) != 0,
        "the paused app resumes message processing");
  CloseHandle(resumeEvent);
  CloseHandle(pausedEvent);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_STATECHANGE, paused.hwnd);
  const Workspace recovered = f.Load();
  check(recovered.Find(paused.hwnd)->lastPlacementResult == PlacementResult::Success &&
            Layout::RectsNear(FloatingWindowFixture::Frame(paused.hwnd),
                              recovered.Find(paused.hwnd)->lastRequestedRect),
        "a recovery state event places the resumed window on its tile");

  Reconcile::ForgetManagedWindow(paused.hwnd);
  std::printf("Passed %u unresponsive placement checks.\n", check.passed);
}

// A floating placement is handled as a tiled one: its result is recorded, a
// window that doesn't answer is retried on the lease's timer (backing off) and
// placed at the deadline once it answers, also as a per-window float and for a
// keyboard step, and a window being dragged isn't placed.
static void RunUnresponsiveFloatingPlacementTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  ScriptedWindows windows;
  const HWND hwnd = f.CreateTestWindow(nullptr);
  const RECT start = FloatingWindowFixture::Frame(hwnd);
  // The app stops answering, then answers again (ScriptedWindows).
  auto pause = [&] {
    windows[hwnd].answer = ScriptedWindows::Answer::NotAtAll;
    return true;
  };
  auto resume = [&] {
    windows[hwnd].answer = ScriptedWindows::Answer::Normally;
    return true;
  };
  auto record = [&] {
    const Workspace workspace = f.Load();
    const WindowRecord* found = workspace.Find(hwnd);
    check(found != nullptr, "the window has a record");
    return *found;
  };
  auto lease = [&] { return FloatingWindowFixture::Lease(hwnd); };
  auto centered = [&] { return IsCenteredIn(FloatingWindowFixture::Frame(hwnd), f.center); };
  auto runRepair = [&] { RunLeaseRepair(hwnd); };
  auto runDeadline = [&] { RunLeaseDeadline(hwnd); };
  // `hwnd` back where it started, waiting to be centered as a new window.
  auto awaitCenter = [&](TileLayout layout, bool perWindowFloat) {
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, start.left, start.top, Layout::RectWidth(start), Layout::RectHeight(start));
    Workspace workspace;
    workspace.SetLayout(layout);
    workspace.AdmitTiled(FloatingWindowFixture::Record(f.hwnd));
    workspace.MarkSettled(f.hwnd);
    if (perWindowFloat) {
      workspace.AdmitFloating(FloatingWindowFixture::Record(hwnd));
    } else {
      workspace.AdmitTiled(FloatingWindowFixture::Record(hwnd));
      workspace.MarkSettled(hwnd);
    }
    workspace.AwaitFloatingPlacement(
        hwnd, Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::NewWindowCenter});
    g_workspaces.Save(f.key, workspace);
  };

  // A new window in the Floating layout that is still busy when it is placed.
  awaitCenter(TileLayout::Floating, false);
  check(pause(), "pause the window");
  Placement::ArrangeWorkspace(f.key);
  check(record().pendingFloatingPlacement && record().lastPlacementResult == PlacementResult::Unresponsive &&
            !centered(),
        "a busy window isn't centered: it keeps waiting, and the result is recorded");
  check(lease() && lease()->kind == Placement::ConformanceLeaseKind::Floating && lease()->repairDueTickMs,
        "a retry is scheduled, as for a tile, rather than left to the window's own events");
  const ULONGLONG beforeRetry = Placement::g_leaseClock();
  runRepair();
  check(lease() && lease()->attempts == 1 &&
            lease()->repairDueTickMs >=
                beforeRetry + Placement::ConformanceRetryDelayMs(PlacementResult::Unresponsive, 1) &&
            record().pendingFloatingPlacement && !centered(),
        "a retry that still gets no answer backs off");
  check(resume(), "the app answers again");
  runRepair();
  check(!record().pendingFloatingPlacement && record().lastPlacementResult == PlacementResult::Success && centered(),
        "the next retry centers it");
  check(lease() && Layout::RectsNear(lease()->expectedRect, FloatingWindowFixture::Frame(hwnd)),
        "and then holds it there like any placement");

  // A retry that stops before placing anything still counts.
  awaitCenter(TileLayout::Floating, false);
  check(pause(), "pause the window before a retry that can't place");
  Placement::ArrangeWorkspace(f.key);
  check(lease() && lease()->attempts == 0 && record().pendingFloatingPlacement, "the busy window waits for a retry");
  // It can't be moved now: the retry stops before placing.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Floating);
    workspace.AdmitTiled(FloatingWindowFixture::Record(f.hwnd));
    workspace.MarkSettled(f.hwnd);
    WindowRecord fixed = FloatingWindowFixture::Record(hwnd);
    fixed.canMove = false;
    workspace.AdmitTiled(fixed);
    workspace.MarkSettled(hwnd);
    workspace.AwaitFloatingPlacement(
        hwnd, Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::NewWindowCenter});
    g_workspaces.Save(f.key, workspace);
  }
  runRepair();
  check(lease() && lease()->attempts == 1 && record().pendingFloatingPlacement && !centered(),
        "a retry that places nothing is counted");
  check(resume(), "the app answers once more");

  // The deadline, as for a tile: a window that still doesn't answer keeps
  // waiting; one that answers again is placed.
  awaitCenter(TileLayout::Floating, false);
  check(pause(), "pause the window again");
  Placement::ArrangeWorkspace(f.key);
  check(lease() != nullptr, "the busy window gets a retry lease");
  runDeadline();
  check(!lease() && record().pendingFloatingPlacement && !record().floatingFrame && !centered(),
        "a deadline while the app doesn't answer keeps it waiting, without adopting where it is");
  check(resume(), "the app answers");
  check(pause(), "pause it once more");
  Placement::ArrangeWorkspace(f.key);
  check(!lease() && record().pendingFloatingPlacement, "a later arrangement retries without replacing the expired hold");
  check(resume(), "the app answers after the deadline");
  Placement::RetryAfterAnswer(hwnd);
  check(!record().pendingFloatingPlacement && centered() && lease(),
        "an answer finishes the original placement after the hold ends, and holds it there as a tile's would be");

  // A held window the app moved while busy, that answers its size limits at the
  // deadline but not the placement there, waits for its frame until it answers.
  awaitCenter(TileLayout::Floating, false);
  Placement::ArrangeWorkspace(f.key);
  check(lease() && !record().pendingFloatingPlacement && centered(), "the window is centered and held");
  const RECT held = lease()->expectedRect;
  FloatingWindowFixture::AppMove(hwnd, held.left + 41, held.top, Layout::RectWidth(held), Layout::RectHeight(held));
  {
    Workspace workspace = f.Load();
    PlacementObservation unanswered;
    unanswered.requested = held;
    unanswered.result = PlacementResult::Unresponsive;
    workspace.ApplyPlacementObservation(hwnd, unanswered, std::nullopt);
    g_workspaces.Save(f.key, workspace);
  }
  windows[hwnd].answer = ScriptedWindows::Answer::IgnoresPlacements;
  runDeadline();
  check(!lease() && record().pendingFloatingPlacement &&
            record().pendingFloatingPlacement->intent == Placement::FloatingPlacementIntent::RetryFrame &&
            EqualRect(&record().pendingFloatingPlacement->retryFrame, &held),
        "a deadline placement that gets no answer waits for its frame");
  check(resume(), "the app answers after that deadline");
  Placement::RetryAfterAnswer(hwnd);
  check(!record().pendingFloatingPlacement && Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), held) && lease(),
        "its answer puts it back on its frame and holds it there");

  // A per-window float in a tiled layout gets the same handling.
  awaitCenter(TileLayout::Columns, true);
  check(record().state == ManageState::Floating, "the window floats on its own");
  check(pause(), "pause the floating window");
  check(!f.Place(hwnd, Placement::FloatingPlacementIntent::FailureCenter) &&
            record().pendingFloatingPlacement &&
            record().pendingFloatingPlacement->intent == Placement::FloatingPlacementIntent::FailureCenter &&
            lease() && lease()->repairDueTickMs,
        "a placement that gets no answer waits for its retry, even when nothing was waiting before");
  check(resume(), "the floating window answers");
  runRepair();
  check(!record().pendingFloatingPlacement && centered() && lease() &&
            Layout::RectsNear(lease()->expectedRect, FloatingWindowFixture::Frame(hwnd)),
        "the retry places it, and holds it there like any placement");
  const RECT placed = FloatingWindowFixture::Frame(hwnd);
  FloatingWindowFixture::AppMove(hwnd, placed.left + 41, placed.top, Layout::RectWidth(placed),
                                 Layout::RectHeight(placed));
  check(!Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), placed), "the app moves it right away");
  runRepair();
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), placed),
        "a per-window float the app moves right away is put back");

  // A keyboard step the app doesn't answer is retried like any placement.
  FloatingWindowFixture::ClearLeases();
  const RECT beforeStep = FloatingWindowFixture::Frame(hwnd);
  check(pause(), "pause the window before a step");
  check(f.Step(hwnd, 1) && record().lastPlacementResult == PlacementResult::Unresponsive &&
            Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), beforeStep, 0),
        "a step the app doesn't answer is accepted, but not applied yet");
  const RECT stepped = record().pendingFloatingPlacement->retryFrame;
  check(Layout::RectWidth(stepped) > Layout::RectWidth(beforeStep) && lease() &&
            EqualRect(&lease()->expectedRect, &stepped) && lease()->repairDueTickMs,
        "the window remembers the step's frame, and a lease retries it");
  check(resume(), "the app answers the step");
  runRepair();
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), stepped) && lease(),
        "the retry applies the step, and the lease holds it");

  // Another placement that goes through replaces a step still waiting, as Reset
  // Window Size does: the step's frame doesn't come back later.
  FloatingWindowFixture::ClearLeases();
  check(pause(), "pause the window before another step");
  check(f.Step(hwnd, 1) && record().pendingFloatingPlacement, "the step waits for the app");
  check(resume(), "the app answers before the step is retried");
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) && !record().pendingFloatingPlacement,
        "a placement that goes through ends the wait for the step");
  const RECT reset = FloatingWindowFixture::Frame(hwnd);
  Placement::ArrangeWorkspace(f.key);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), reset), "and the next arrangement leaves it there");

  // A window being dragged isn't placed under the user.
  awaitCenter(TileLayout::Floating, false);
  Gestures::g_moveSize.startRects[hwnd] = FloatingWindowFixture::Frame(hwnd);
  Placement::ArrangeWorkspace(f.key);
  check(record().pendingFloatingPlacement && !centered() && !lease(),
        "a window being dragged keeps waiting instead of being placed");
  Gestures::g_moveSize.Forget(hwnd);

  Reconcile::ForgetManagedWindow(hwnd);
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u floating placement parity checks.\n", check.passed);
}

// A window still busy when its lease ends is retried once it answers again,
// with no other event: MultiWM learns of the answer through
// SendMessageCallback (Placement::WatchForAnswer), tiled or floating, and asks
// again for size limits it didn't report.
static void RunAnswerRecoveryTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  SlowLimitsWindow busy(f.workArea);
  check(busy.hwnd != nullptr, "create the window to pause");
  busy.slow = false;
  const HWND hwnd = busy.hwnd;
  const HANDLE pausedEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  const HANDLE resumeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  check(pausedEvent && resumeEvent, "create the pause events");
  auto pause = [&] {
    return PostMessageW(hwnd, WM_APP, reinterpret_cast<WPARAM>(pausedEvent),
                        reinterpret_cast<LPARAM>(resumeEvent)) &&
           WaitForSingleObject(pausedEvent, 3000) == WAIT_OBJECT_0;
  };
  auto record = [&] {
    const Workspace workspace = f.Load();
    const WindowRecord* found = workspace.Find(hwnd);
    return found ? *found : WindowRecord{};
  };
  auto frame = [&] { return FloatingWindowFixture::Frame(hwnd); };
  auto runDeadline = [&] {
    RunLeaseDeadline(hwnd);
  };
  // Retrieves this thread's messages as the WM thread does: the answer's
  // callback runs, and its WM_APP_WINDOW_ANSWERED is handled (with any other
  // window's, from earlier tests).
  auto deliverAnswer = [&] {
    const ULONGLONG until = GetTickCount64() + 3000;
    MSG msg;
    while (GetTickCount64() < until) {
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message != WM_APP_WINDOW_ANSWERED) {
          DispatchMessageW(&msg);
          continue;
        }
        const HWND answered = reinterpret_cast<HWND>(msg.lParam);
        Placement::RetryAfterAnswer(answered);
        if (answered == hwnd) return true;
      }
      Sleep(10);
    }
    return false;
  };
  auto resumeAndDeliverAnswer = [&] {
    SetEvent(resumeEvent);
    return deliverAnswer();
  };
  auto offTile =[&] { FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 40, f.workArea.top + 40, 400, 300); };

  // Tiled: the arrangement and the lease's deadline both find it busy.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    for (HWND window : {f.hwnd, hwnd}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
  }
  Placement::ArrangeWorkspace(f.key);
  const RECT tile = frame();
  offTile();
  check(pause(), "pause the tiled window");
  Placement::ArrangeWorkspace(f.key);
  runDeadline();
  check(record().lastPlacementResult == PlacementResult::Unresponsive && !Layout::RectsNear(frame(), tile) &&
            !FloatingWindowFixture::Lease(hwnd) && f.Load().IsTiled(hwnd),
        "a tiled window busy past its lease's deadline keeps its slot, unplaced");
  check(resumeAndDeliverAnswer(), "its answer arrives with no other event");
  check(Layout::RectsNear(frame(), tile) && record().lastPlacementResult == PlacementResult::Success,
        "once it answers, it is placed on its tile");
  FloatingWindowFixture::ClearLeases();

  // Floating: a new window in the Floating layout, waiting to be centered.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Floating);
    workspace.AdmitTiled(FloatingWindowFixture::Record(hwnd));
    workspace.MarkSettled(hwnd);
    workspace.AwaitFloatingPlacement(
        hwnd, Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::NewWindowCenter});
    g_workspaces.Save(f.key, workspace);
  }
  offTile();
  check(pause(), "pause the floating window");
  Placement::ArrangeWorkspace(f.key);
  runDeadline();
  check(record().pendingFloatingPlacement && !IsCenteredIn(frame(), f.center),
        "a floating window busy past its lease's deadline keeps waiting");
  check(resumeAndDeliverAnswer(), "its answer arrives");
  check(!record().pendingFloatingPlacement && IsCenteredIn(frame(), f.center),
        "once it answers, it is centered");
  FloatingWindowFixture::ClearLeases();

  // A saved frame past the work area's edge, restored and held: a hold the app
  // doesn't answer puts back that same frame once it answers, not one moved
  // inside the work area.
  const RECT overhang{f.workArea.right - 300, f.workArea.top + 60, f.workArea.right + 100, f.workArea.top + 360};
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Floating);
    workspace.AdmitTiled(FloatingWindowFixture::Record(hwnd));
    workspace.MarkSettled(hwnd);
    workspace.RememberFloatingGeometry(hwnd, overhang, f.metrics.dpi);
    workspace.AwaitFloatingPlacement(
        hwnd, Placement::FloatingPlacementHint{Placement::FloatingPlacementIntent::RestoreWorkspaceFrame});
    g_workspaces.Save(f.key, workspace);
  }
  Placement::ArrangeWorkspace(f.key);
  check(Layout::RectsNear(frame(), overhang) && FloatingWindowFixture::Lease(hwnd),
        "returning to the Floating layout restores the frame past the edge, and holds it");
  offTile();
  check(pause(), "pause the held window");
  RunLeaseRepair(hwnd);
  check(record().lastPlacementResult == PlacementResult::Unresponsive, "putting it back gets no answer");
  runDeadline();
  check(!FloatingWindowFixture::Lease(hwnd) && !Layout::RectsNear(frame(), overhang),
        "the hold ends with the window still where the app put it");
  check(resumeAndDeliverAnswer(), "its answer arrives");
  check(Layout::RectsNear(frame(), overhang), "once it answers, it gets the held frame past the edge back");
  FloatingWindowFixture::ClearLeases();

  // A keyboard step on a per-window float: the window remembers the step's
  // frame, which it gets once it answers.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    workspace.AdmitTiled(FloatingWindowFixture::Record(hwnd));
    workspace.Float(hwnd);
    g_workspaces.Save(f.key, workspace);
  }
  offTile();
  check(pause(), "pause the window before a step");
  check(f.Step(hwnd, 1), "a step the app doesn't answer is accepted");
  const RECT stepped = record().pendingFloatingPlacement->retryFrame;
  runDeadline();
  check(!Layout::RectsNear(frame(), stepped), "the step isn't applied while the app is busy");
  check(resumeAndDeliverAnswer(), "its answer arrives");
  check(Layout::RectsNear(frame(), stepped), "once it answers, the step is applied");
  AnswerWatch& answers = g_wm.windows[hwnd].answers;
  check(answers.retries == 0, "a placement that goes through clears the retry count");

  // An app that answers each message, but always too slowly for a placement,
  // isn't retried forever: each retry would cost a timeout.
  for (unsigned answer = 0; answer < AnswerWatch::kMaxRetries; ++answer) answers.Answered(true);
  Placement::WatchForAnswer(hwnd);
  check(!answers.awaiting, "after kMaxRetries answers, it isn't watched until a placement goes through");
  answers.retries = 0;

  // Size limits it didn't report: it is tiled without them, and asked again
  // once it answers, with no other event. It is on its tile already, so only
  // the size-limit query goes unanswered, not a placement.
  {
    Workspace workspace;
    workspace.SetLayout(TileLayout::Columns);
    for (HWND window : {f.hwnd, hwnd}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
  }
  Placement::ArrangeWorkspace(f.key);
  FloatingWindowFixture::ClearLeases();
  {
    Workspace workspace = f.Load();
    workspace.UpdateConstraints(hwnd, WindowConstraints{});
    g_workspaces.Save(f.key, workspace);
  }
  busy.slow = true;
  Placement::ArrangeWorkspace(f.key);
  check(f.Load().IsTiled(hwnd) && !record().constraints.valid && answers.awaiting,
        "a window whose size limits don't come in time is tiled without them, and watched");
  busy.slow = false;
  check(deliverAnswer(), "its answer arrives");
  check(record().constraints.valid && !answers.awaiting, "once it answers, its size limits are asked again");
  FloatingWindowFixture::ClearLeases();

  // Size limits that never come in time, from a window on its tile: each answer
  // arranges it, finds it in place and asks again. Placing it there sends the
  // app nothing, so the answers still run out.
  {
    Workspace workspace = f.Load();
    workspace.UpdateConstraints(hwnd, WindowConstraints{});
    g_workspaces.Save(f.key, workspace);
  }
  answers.retries = 0;  // Count from zero.
  busy.slow = true;
  Placement::ArrangeWorkspace(f.key);
  check(Layout::RectsNear(frame(), tile) && !record().constraints.valid && answers.awaiting,
        "a window on its tile whose size limits don't come in time is watched");
  unsigned answered = 0;
  while (answers.awaiting && answered <= AnswerWatch::kMaxRetries && deliverAnswer()) ++answered;
  check(answered == AnswerWatch::kMaxRetries && !answers.awaiting,
        "after kMaxRetries answers it isn't asked again, though each placement found it in place");
  busy.slow = false;
  answers.retries = 0;
  FloatingWindowFixture::ClearLeases();

  // A window MultiWM let go of keeps no count past its destruction: a new
  // window given the same HWND value is watched afresh.
  {
    const HWND gone = f.CreateTestWindow(nullptr);
    g_wm.windows[gone].answers.Answered(true);
    g_wm.windows[gone].answers.Await();
    Platform::WindowEvents::OnWindowDestroyed(gone, false);
    check(!g_wm.Window(gone).answers.awaiting && g_wm.Window(gone).answers.retries == 0,
          "destroying an unmanaged window clears its answer watch");
  }

  CloseHandle(resumeEvent);
  CloseHandle(pausedEvent);
  Reconcile::ForgetManagedWindow(hwnd);
  FloatingWindowFixture::ClearLeases();
  std::printf("Passed %u answer recovery checks.\n", check.passed);
}

// Start with an unanswered tile placement, then deliver each event ordering
// through the production handlers. The second answer is a duplicate delivery.
static void RunExhaustivePlacementRetryTests() {
  CheckCounter check;
  FloatingWindowFixture fixture(check);
  const HWND window = fixture.hwnd;
  const HWND neighbor = fixture.CreateTestWindow(nullptr);
  DesktopMonitorKey destination = fixture.key;
  ++destination.desktopId.Data1;
  fixture.SetWindowDesktop(destination.desktopId, neighbor);

  constexpr wchar_t excludedTitle[] = L"Exclude this placement retry test window";
  WindowRule exclude;
  exclude.treatment = WindowRuleTreatment::Exclude;
  exclude.matchGroups = {StaticClassGroup()};
  exclude.matchGroups.front().title.values = {excludedTitle};
  g_settings.windowRules = {exclude};
  g_settings.automaticWindowLimit = 0;

  enum Event { Move, SwitchDesktop, Exclude, Answer, Deadline };
  constexpr const char* eventNames[] = {"move", "switch desktop", "exclude", "answer", "deadline"};
  size_t schedules = 0;
  size_t recoveredAtSource = 0;
  size_t recoveredAtDestination = 0;
  ScriptedWindows windows;
  std::vector<RECT> requests;
  windows[window].requestedFrames = &requests;
  for (const ManagementMode mode : {ManagementMode::Automatic, ManagementMode::Manual}) {
    g_wm.managementMode = mode;
    std::array events{Move, SwitchDesktop, Exclude, Answer, Answer, Deadline};
    do {
      size_t step = 0;
      auto verify = [&](bool matches, const char* reason) {
        if (!matches) {
          std::fprintf(stderr, "%s schedule, after %zu events:", mode == ManagementMode::Automatic ? "Automatic" : "Manual", step);
          for (const Event event : events) std::fprintf(stderr, " [%s]", eventNames[event]);
          std::fprintf(stderr, "\n");
        }
        check(matches, reason);
      };

      Reconcile::ForgetManagedWindow(window);
      Placement::DiscardAllPendingProofs();
      g_wm.windows[window].answers = {};
      SetWindowTextW(window, L"Ready");
      fixture.SetWindowDesktop(fixture.key.desktopId, window);
      fixture.SwitchToDesktop(fixture.key.desktopId);
      FloatingWindowFixture::AppMove(window, fixture.workArea.left + 20, fixture.workArea.top + 20, 400, 300);
      fixture.Seed(TileLayout::Columns);
      Workspace target;
      target.SetLayout(TileLayout::Rows);
      target.AdmitTiled(FloatingWindowFixture::Record(neighbor));
      target.MarkSettled(neighbor);
      g_workspaces.Save(destination, target);

      windows[window].answer = ScriptedWindows::Answer::NotAtAll;
      requests.clear();
      Placement::ArrangeWorkspace(fixture.key);
      const Workspace source = fixture.Load();
      verify(!requests.empty() && source.Find(window) &&
                 source.Find(window)->lastPlacementResult == PlacementResult::Unresponsive,
             "schedule starts with a real placement timeout on the source desktop");
      const RECT sourceTile = requests.back();
      // WatchForAnswer skips same-thread windows. Drive the same delivery as
      // the cross-thread callback for this scripted timeout.
      g_wm.windows[window].answers.Await();

      bool moved = false;
      bool switched = false;
      bool excluded = false;
      bool answered = false;
      for (const Event event : events) {
        ++step;
        requests.clear();
        switch (event) {
          case Move:
            fixture.SetWindowDesktop(destination.desktopId, window);
            Reconcile::ReconcileManagedWindowStateNow(window, Reconcile::ReconcileScope::Desktop);
            moved = true;
            break;
          case SwitchDesktop:
            fixture.SwitchToDesktop(destination.desktopId);
            Placement::ArrangeWorkspace(destination);
            switched = true;
            break;
          case Exclude:
            SetWindowTextW(window, excludedTitle);
            Reconcile::HandleWindowTitleChange(window);
            excluded = true;
            break;
          case Answer: {
            windows[window].answer = ScriptedWindows::Answer::Normally;
            const MSG answer{.message = WM_APP_WINDOW_ANSWERED, .lParam = reinterpret_cast<LPARAM>(window)};
            RuntimeLifecycle::DispatchWmThreadMessage(answer);
            if (!answered && !moved && !switched && !excluded) {
              verify(Layout::RectsNear(FloatingWindowFixture::Frame(window), sourceTile),
                     "an answer on the active source desktop completes the placement");
              ++recoveredAtSource;
            }
            answered = true;
            break;
          }
          case Deadline:
            RunLeaseDeadline(window);
            break;
        }

        const auto owner = g_workspaces.OwnerOf(window);
        if (excluded || (moved && mode == ManagementMode::Manual)) {
          verify(!owner && requests.empty(), "a released window receives no further placement");
        } else {
          verify(owner == (moved ? destination : fixture.key),
                 "a tracked window has exactly one owner on its observed desktop");
          if (moved || switched) {
            verify(std::ranges::none_of(requests, [&](const RECT& frame) { return Layout::RectsNear(frame, sourceTile); }),
                   "no event reapplies the old tile after moving the window or switching desktops");
          }
          if (moved != switched) {
            verify(requests.empty(), "a window on an inactive desktop receives no placement");
          }
          if (moved && switched && answered) {
            Workspace active;
            std::vector<RECT> tiles;
            verify(g_workspaces.Load(destination, &active) && active.IsTiled(window) &&
                       Layout::BuildWorkspaceLayoutPlan(active, fixture.workArea, fixture.metrics.gap, &tiles) ==
                           Layout::LayoutPlanStatus::Success &&
                       Layout::RectsNear(FloatingWindowFixture::Frame(window), tiles.at(active.TiledIndex(window))),
                   "an answering window reaches its destination tile when that desktop is active");
            ++recoveredAtDestination;
          }
        }
      }
      ++schedules;
    } while (std::next_permutation(events.begin(), events.end()));
  }
  check(schedules == 720 && recoveredAtSource > 0 && recoveredAtDestination > 0,
        "visit every ordering in both modes and exercise successful placements on both desktops");
  std::printf("Passed %zu exhaustive placement retry schedules (%u checks).\n", schedules, check.passed);
}

// Local floats are reported with their reason. Routing only reports after the
// live window ends up floating.
static void RunCommandReleaseTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  g_wm.managementMode = ManagementMode::Automatic;
  const bool savedToasts = TrayUi::g_preferences.showToasts;
  TrayUi::g_preferences.showToasts = false;
  std::vector<SpaceFloat> localFloats;
  auto release = [&](SpaceFloatReason reason, TileLayout layout = TileLayout::Columns) {
    f.Seed(layout);
    Workspace workspace = f.Load();
    localFloats.clear();
    const bool floated = Placement::FloatAutomaticOverflowWindow(f.key, workspace, hwnd, reason, localFloats);
    g_workspaces.Save(f.key, workspace);
    Placement::ReportSpaceFloats(localFloats, f.key.ResolveMonitor());
    return floated;
  };
  check(g_wm.commandReleases == nullptr, "nothing collects releases outside a command");
  check(release(SpaceFloatReason::CannotFit) && localFloats.size() == 1,
        "an automatic release outside a command reports a local float");
  // Automatic overflow floats quietly outside a command, except a BSP window
  // that can't fit; the auto-tiling limit stays quiet in BSP too.
  check(!localFloats[0].announce, "outside BSP, an automatic float isn't toasted");
  check(release(SpaceFloatReason::CannotFit, TileLayout::Bsp) && localFloats.size() == 1 && localFloats[0].announce,
        "a BSP window that can't fit is toasted");
  check(release(SpaceFloatReason::CountLimit, TileLayout::Bsp) && localFloats.size() == 1 && !localFloats[0].announce,
        "a BSP window at the auto-tiling limit isn't");
  {
    Commands::CommandReleaseScope scope;
    check(release(SpaceFloatReason::CannotFit) && release(SpaceFloatReason::CountLimit),
          "release the window twice inside a command");
    const auto& released = scope.Released();
    check(released.size() == 2 && released[0].window == hwnd &&
              released[0].reason == SpaceFloatReason::CannotFit &&
              released[1].reason == SpaceFloatReason::CountLimit,
          "a command hears each release and its reason");
  }
  check(g_wm.commandReleases == nullptr, "the command's scope stops collecting when it ends");
  check(Placement::SpaceFloatMessage({{nullptr, SpaceFloatReason::CannotFit}}) ==
            L"A window floated because it needs more space",
        "an unnamed constraint float still gets a message");
  check(Placement::SpaceFloatMessage({{nullptr, SpaceFloatReason::CannotFit, true, ShortSide::Width}}) ==
                L"A window floated: no tile is wide enough" &&
            Placement::SpaceFloatMessage({{nullptr, SpaceFloatReason::CannotFit, true, ShortSide::Height}}) ==
                L"A window floated: no tile is tall enough",
        "a constraint float names the side no tile could give it");
  check(Placement::SpaceFloatMessage({{nullptr, SpaceFloatReason::CannotFit, true, ShortSide::Width},
                                      {nullptr, SpaceFloatReason::CannotFit, true, ShortSide::Height}}) ==
            L"2 windows floated because they need more space",
        "several floats keep the summary");
  check(Placement::SpaceFloatMessage({{nullptr, SpaceFloatReason::CountLimit}, {nullptr, SpaceFloatReason::CannotFit}}) ==
            L"2 windows floated due to space or the auto-tiling limit",
        "one summary covers both release reasons");
  {
    const HWND sameApp = f.CreateTestWindow(nullptr);
    const std::wstring name = Placement::ProcessDisplayName(hwnd);
    const Placement::AppToast toast = Placement::NeedMoreSpaceToast({hwnd, sameApp});
    check(!name.empty() && toast.text == name + L" needs more space" && toast.apps == std::vector<HWND>{hwnd},
          "two windows of one app are named once, with one icon");
  }

  f.Seed(TileLayout::Columns);
  Workspace crowded = f.Load();
  for (int i = 0; i < 2; ++i) {
    const HWND window = f.CreateTestWindow(nullptr);
    check(crowded.AdmitTiled(FloatingWindowFixture::Record(window)), "admit another window before enforcing the limit");
  }
  g_workspaces.Save(f.key, crowded);
  g_settings.automaticWindowLimit = 1;
  {
    Commands::CommandReleaseScope scope;
    Placement::ArrangeWorkspace(f.key);
    check(scope.Released().size() == 2 &&
              Placement::SpaceFloatMessage(scope.Released()) == L"2 windows floated at the auto-tiling limit",
          "one arrangement reports both local count-limit floats together");
    Placement::ArrangeWorkspace(f.key);
    check(scope.Released().size() == 2, "ordinary reflows do not report already-floating windows again");
  }
  g_settings.overflowCreateDesktop = true;
  g_settings.overflowTryOtherMonitors = false;
  g_settings.automaticWindowLimit = 1;
  auto& hideDestroyHook = Platform::WindowEvents::g_hooks.hideDestroy;
  const HWINEVENTHOOK savedHideDestroyHook = hideDestroyHook;
  hideDestroyHook = reinterpret_cast<HWINEVENTHOOK>(1);
  f.Seed(TileLayout::Bsp);
  auto snapshot = std::make_unique<CompanionAbi::SnapshotBody>();
  CompanionSnapshot::BuildBody(f.key.desktopId, snapshot.get());
  check(snapshot->workspaces[PrimaryWorkspaceIndex(*snapshot)].newWindowFloats &&
            !(snapshot->flags & CompanionAbi::kFlagOverflowCentersFloat),
        "the companion predicts no local float for a BSP count limit when overflow can create a desktop");
  for (const auto reason : {SpaceFloatReason::CountLimit, SpaceFloatReason::CannotFit}) {
    check(release(reason, TileLayout::Bsp) && g_wm.HasPendingOverflow(hwnd) && localFloats.empty(),
          "BSP overflow can create a new desktop, as the other layouts do");
    g_wm.CancelPendingOverflow(hwnd);
  }
  {
    Commands::CommandReleaseScope scope;
    check(release(SpaceFloatReason::CountLimit) && g_wm.HasPendingOverflow(hwnd) &&
              localFloats.empty() && scope.Released().empty(),
          "a routed overflow defers the notification even inside a command");
  }
  const auto queued = std::find_if(g_wm.overflow.queue.begin(), g_wm.overflow.queue.end(),
                                  [&](const PendingWindowOverflow& request) { return request.hwnd == hwnd; });
  check(queued != g_wm.overflow.queue.end() && queued->reason == SpaceFloatReason::CountLimit,
        "deferred overflow carries its release reason");
  const PendingWindowOverflow request = *queued;
  using Reconcile::OverflowOutcome;
  check(!Reconcile::FinishedOverflowFloatMonitor(request, {OverflowOutcome::Retry}) &&
            !Reconcile::FinishedOverflowFloatMonitor(request, {OverflowOutcome::Placed}),
        "incomplete routing and a successfully placed tile produce no float toast");
  check(Reconcile::FinishedOverflowFloatMonitor(request, {OverflowOutcome::NoDestination}) == f.key.ResolveMonitor(),
        "a routed window still floating when no destination fits can be reported");
  f.Seed(TileLayout::Columns);
  check(!Reconcile::FinishedOverflowFloatMonitor(request, {OverflowOutcome::Failed}),
        "a late routing failure cannot announce a window that has since been tiled");
  g_wm.CancelPendingOverflow(hwnd);

  if (GetSystemMetrics(SM_CMONITORS) != 1) {
    g_settings.overflowTryOtherMonitors = true;
    check(release(SpaceFloatReason::CountLimit, TileLayout::Bsp) && g_wm.HasPendingOverflow(hwnd),
          "BSP can overflow to another monitor");
    g_wm.CancelPendingOverflow(hwnd);
  }
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);
  hideDestroyHook = savedHideDestroyHook;
  TrayUi::g_preferences.showToasts = savedToasts;
  std::printf("Passed %u command release checks.\n", check.passed);
}

// A window a floating rule admits is centered at its own size, unless its
// rule's Floating Size names another size (Automatic mode only).
static void RunRuleFloatedSizeTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  f.Seed(TileLayout::Columns);
  g_wm.managementMode = ManagementMode::Automatic;
  auto placeRuleFloated = [&] {
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300);
    check(f.Place(hwnd, Placement::FloatingPlacementIntent::RuleFloatedCenter), "place the rule-floated window");
    const RECT frame = FloatingWindowFixture::Frame(hwnd);
    check(IsCenteredIn(frame, f.center), "a rule-floated window is centered in the work area");
    return frame;
  };

  RECT placed = placeRuleFloated();
  check(Layout::RectWidth(placed) == 400 && Layout::RectHeight(placed) == 300,
        "without a size rule it keeps its own size");
  WindowRule sizeRule;
  sizeRule.treatment = WindowRuleTreatment::FloatingPlacementOverride;
  sizeRule.matchGroups = {StaticClassGroup()};
  sizeRule.preserveFloatingSize = false;
  sizeRule.floatingSizeDip = {489, 384};
  g_settings.windowRules = {sizeRule};
  placed = placeRuleFloated();
  check(Layout::RectsNear(placed, f.Centered(489, 384), 1), "a Floating Size sizes it");
  g_settings.windowRules[0].preserveFloatingSize = true;
  placed = placeRuleFloated();
  check(Layout::RectWidth(placed) == 400 && Layout::RectHeight(placed) == 300,
        "a Floating Size of \"App\" keeps its own size");

  // "App": the app owns the size, also while the lease holds the window. One it
  // resizes keeps the new size and is centred again; one it only moves goes back.
  auto lease = [&] { return FloatingWindowFixture::Lease(hwnd); };
  auto sizeIs = [](const RECT& r, LONG width, LONG height) {
    return Layout::RectWidth(r) == width && Layout::RectHeight(r) == height;
  };
  auto holdsAppSize = [&](Placement::FloatingPlacementIntent intent, const char* what) {
    FloatingWindowFixture::ClearLeases();
    check(lease() == nullptr, "start without a lease");
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300);
    check(f.Place(hwnd, intent) && lease() && sizeIs(FloatingWindowFixture::Frame(hwnd), 400, 300),
          "place it at the app's size, under a lease");
    const ULONGLONG deadline = lease()->expiresAtTickMs;
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 30, f.workArea.top + 30, 520, 360);
    check(Placement::HandleTiledWindowLocationChange(hwnd), "the app resizes it inside the lease");
    RECT now = FloatingWindowFixture::Frame(hwnd);
    check(sizeIs(now, 520, 360) && IsCenteredIn(now, f.center), what);
    check(lease() && Layout::RectsNear(lease()->expectedRect, now) && lease()->expiresAtTickMs == deadline &&
              Layout::RectsNear(f.Load().Find(hwnd)->floatingFrame->rect, now),
          "the lease and the remembered frame follow the app's size; the deadline doesn't move");
    // The companion centres the new size itself: nothing is left to repair.
    const unsigned attempts = lease()->attempts;
    const RECT resized = SharedGeometry::CenteredRect(f.center, 600, 420);
    FloatingWindowFixture::AppMove(hwnd, resized.left, resized.top, 600, 420);
    check(Placement::HandleTiledWindowLocationChange(hwnd) && lease() && lease()->attempts == attempts &&
              Layout::RectsNear(lease()->expectedRect, resized),
          "a new size already centred is taken without a repair");
    RunLeaseDeadline(hwnd);
    check(sizeIs(FloatingWindowFixture::Frame(hwnd), 600, 420), "and is kept at the deadline");
  };
  Workspace floated;
  floated.SetLayout(TileLayout::Columns);
  check(floated.AdmitFloating(FloatingWindowFixture::Record(hwnd)), "seed a rule-floated window");
  g_workspaces.Save(f.key, floated);
  holdsAppSize(Placement::FloatingPlacementIntent::RuleFloatedCenter,
               "rule-floated: the app's new size is kept and centred again");
  f.Seed(TileLayout::Floating);
  holdsAppSize(Placement::FloatingPlacementIntent::NewWindowCenter,
               "Floating layout: the app's new size is kept and centred again");

  // A size MultiWM chose is still held.
  g_settings.windowRules = {sizeRule};
  FloatingWindowFixture::ClearLeases();
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) && lease(), "place it at a named size");
  placed = FloatingWindowFixture::Frame(hwnd);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 30, f.workArea.top + 30, 520, 360);
  check(Placement::HandleTiledWindowLocationChange(hwnd) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), placed),
        "a Floating Size that names a size is put back");

  // A tile's size isn't the app's: a window leaving its tile gets its remembered
  // size, else the default, also when its rules keep the app's size.
  WindowRule appRule = sizeRule;
  appRule.preserveFloatingSize = true;
  WindowRule alwaysRule;
  alwaysRule.treatment = WindowRuleTreatment::AlwaysFloating;
  alwaysRule.matchGroups = {StaticClassGroup()};
  const LONG defaultWidth = SharedGeometry::ScaleDip(g_settings.floatingDefaultSizeDip.width, f.metrics.dpi);
  const LONG defaultHeight = SharedGeometry::ScaleDip(g_settings.floatingDefaultSizeDip.height, f.metrics.dpi);
  auto tile = [&](bool remembered) {
    g_settings.windowRules.clear();
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300);
    f.Seed(TileLayout::Columns);
    if (remembered) {
      Workspace workspace = f.Load();
      workspace.RememberFloatingGeometry(hwnd, FloatingWindowFixture::Frame(hwnd), f.metrics.dpi);
      g_workspaces.Save(f.key, workspace);
    }
    Placement::ArrangeWorkspace(f.key);
    check(Layout::RectWidth(FloatingWindowFixture::Frame(hwnd)) > defaultWidth, "tile it, larger than it floats");
  };
  tile(true);
  g_settings.windowRules = {alwaysRule, appRule};
  Reconcile::ReconcileManagedWindowStateNow(hwnd);
  check(sizeIs(FloatingWindowFixture::Frame(hwnd), 400, 300), "Always Float starts matching: back to its floating size");
  tile(false);
  g_settings.windowRules = {alwaysRule};
  Reconcile::ReconcileManagedWindowStateNow(hwnd);
  check(sizeIs(FloatingWindowFixture::Frame(hwnd), 400, 300), "never floated: the app's observed size is available");
  tile(true);
  g_settings.windowRules = {alwaysRule, sizeRule};
  Reconcile::ReconcileManagedWindowStateNow(hwnd);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), f.Centered(489, 384), 1), "a named size still wins");
  tile(false);
  g_settings.windowRules = {appRule};
  Workspace leaving = f.Load();
  check(Reconcile::FloatTiledWindow(f.key, leaving, hwnd, {Placement::FloatingPlacementIntent::CenterWithFloatingSize}) &&
            sizeIs(FloatingWindowFixture::Frame(hwnd), 400, 300),
        "Float Focused can use its App rule when there's no saved floating size");

  // Also when MultiWM didn't have to resize it: the companion put it on its tile,
  // up to the placement tolerance off, or it had that size elsewhere.
  tile(false);
  const RECT onTile = FloatingWindowFixture::Frame(hwnd);
  for (const POINT off : {POINT{0, 0}, POINT{0, 1}, POINT{0, Model::kPlacementTolerancePx}, POINT{40, 0}}) {
    g_settings.windowRules.clear();
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, onTile.left + off.x, onTile.top, Layout::RectWidth(onTile) - off.y,
                                   Layout::RectHeight(onTile));
    AppFrame::MarkCompanionPlacement(hwnd);
    f.Seed(TileLayout::Columns);
    Placement::ArrangeWorkspace(f.key);
    g_settings.windowRules = {appRule};
    leaving = f.Load();
    check(Reconcile::FloatTiledWindow(f.key, leaving, hwnd, {Placement::FloatingPlacementIntent::CenterWithFloatingSize}) &&
              sizeIs(FloatingWindowFixture::Frame(hwnd), defaultWidth, defaultHeight),
          "a window that was on its tile from the start doesn't float at the tile's size");
    AppFrame::Forget(hwnd);
  }

  // Paused, a window that never floated stays on its tile, and floating it then
  // leaves it where the user moved it since, also after a second pause.
  auto pauseAndMove = [&] {
    Workspace workspace = f.Load();
    workspace.SetLayout(TileLayout::Floating);
    Placement::AwaitRememberedFloatingFrames(workspace, f.metrics.dpi);
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    FloatingWindowFixture::ClearLeases();
    RECT moved = FloatingWindowFixture::Frame(hwnd);
    OffsetRect(&moved, 100, 80);
    FloatingWindowFixture::AppMove(hwnd, moved.left, moved.top, Layout::RectWidth(moved), Layout::RectHeight(moved));
    return moved;
  };
  for (const bool byRule : {false, true}) {
    for (const bool pausedBefore : {false, true}) {
      tile(false);
      if (pausedBefore) {
        pauseAndMove();
        Workspace resumed = f.Load();
        resumed.SetLayout(TileLayout::Columns);
        g_workspaces.Save(f.key, resumed);
        Placement::ArrangeWorkspace(f.key);
      }
      const RECT moved = pauseAndMove();
      if (byRule) {
        g_settings.windowRules = {alwaysRule};
        Reconcile::ReconcileManagedWindowStateNow(hwnd);
      } else {
        leaving = f.Load();
        Reconcile::FloatTiledWindow(f.key, leaving, hwnd, {Placement::FloatingPlacementIntent::CenterWithFloatingSize});
      }
      check(f.Load().Find(hwnd)->state == ManageState::Floating &&
                Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), moved, 0),
            "floated while paused, a window stays where the user put it");
    }
  }
  g_settings.windowRules = {appRule};

  // Minimized and restored in the Floating layout, it keeps the size the app has
  // given it since; one minimized from a tile returns to its floating size.
  auto minimizeAndRestore = [&](TileLayout restoredIn) {
    Workspace workspace = f.Load();
    check(workspace.Suspend(hwnd, SuspensionReason::Minimized), "minimize it");
    workspace.SetLayout(restoredIn);
    check(workspace.Restore(hwnd), "restore it");
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    return FloatingWindowFixture::Frame(hwnd);
  };
  auto floatAtAppSize = [&] {
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300);
    f.Seed(TileLayout::Floating);
    check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter), "float it at the app's size");
  };
  floatAtAppSize();
  RunLeaseDeadline(hwnd);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 60, f.workArea.top + 60, 520, 360);
  placed = minimizeAndRestore(TileLayout::Floating);
  check(sizeIs(placed, 520, 360) && IsCenteredIn(placed, f.center), "a restore keeps the app's size");
  g_settings.windowRules.clear();
  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 60, f.workArea.top + 60, 640, 420);
  check(sizeIs(minimizeAndRestore(TileLayout::Floating), 520, 360), "without the rule, the remembered size returns");
  tile(true);
  g_settings.windowRules = {appRule};
  check(sizeIs(minimizeAndRestore(TileLayout::Floating), 400, 300), "minimized from a tile: its floating size returns");

  // Moved with the keyboard, the app still owns the size.
  floatAtAppSize();
  Workspace stepped = f.Load();
  check(Placement::StepFloatingWindowToward(f.key, stepped, hwnd, Direction::Right, false) ==
            Placement::StepResult::Done,
        "move it with an arrow key");
  g_workspaces.Save(f.key, stepped);
  const POINT steppedCenter = SharedGeometry::RectCenter(FloatingWindowFixture::Frame(hwnd));
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 60, f.workArea.top + 60, 520, 360);
  check(Placement::HandleTiledWindowLocationChange(hwnd), "the app resizes it inside the lease");
  placed = FloatingWindowFixture::Frame(hwnd);
  check(sizeIs(placed, 520, 360) && IsCenteredIn(placed, steppedCenter), "its new size is kept where the user moved it");
  auto sizeHint = [&] {
    return CompanionSnapshot::MakeTrackedWindowHint(*f.Load().Find(hwnd), f.key.desktopId, f.workArea);
  };
  check(sizeHint().holdAppSize, "a moved App-size window still publishes an app-size hold");
  {
    ScriptedWindows windows;
    windows[hwnd].answer = ScriptedWindows::Answer::NotAtAll;
    check(f.Step(hwnd, 1) && f.Load().Find(hwnd)->sizeOrigin == Model::SizeOrigin::App &&
              lease() && !lease()->followAppSize && !sizeHint().holdAppSize,
          "an unanswered Grow keeps the size origin, but the companion no longer lets the app resize it");
  }
  RunLeaseRepair(hwnd);
  check(f.Load().Find(hwnd)->sizeOrigin == Model::SizeOrigin::Chosen && lease() &&
            !lease()->followAppSize && !sizeHint().holdAppSize,
        "once Grow lands, MultiWM publishes a fixed hold");
  const RECT grown = FloatingWindowFixture::Frame(hwnd);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 60, f.workArea.top + 60, 520, 360);
  AdvanceLeaseClockTo(lease()->lastRepairTickMs + g_settings.conformanceRepairIntervalMs);
  check(Placement::HandleTiledWindowLocationChange(hwnd) &&
            Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), grown),
        "a size the user chose is held");
  RunLeaseDeadline(hwnd);
  const RECT previous = FloatingWindowFixture::Frame(hwnd);
  FloatingWindowFixture::AppMove(hwnd, previous.left + 5, previous.top + 5,
                                 Layout::RectWidth(previous), Layout::RectHeight(previous));
  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_LOCATIONCHANGE, hwnd);
  check(f.Load().Find(hwnd)->sizeOrigin == Model::SizeOrigin::Chosen, "a free move keeps the size origin");
  FloatingWindowFixture::AppMove(hwnd, previous.left, previous.top, 490, 340);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_LOCATIONCHANGE, hwnd);
  check(f.Load().Find(hwnd)->sizeOrigin == Model::SizeOrigin::App, "a free app resize takes ownership of the new size");
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);
  g_wm.lifecycle.dirtyWindows.clear();
  std::printf("Passed %u rule-floated size checks.\n", check.passed);
}

// A hidden member of a Floating-layout workspace (a tray app) shown again on
// another desktop moves to that desktop's workspace before it is restored. It
// must never be restored at its old floating frame first: that was a visible
// jump before its new tile. Until Windows assigns it a desktop (GUID_NULL) it
// waits. Shown again on its own desktop, it returns to its floating frame.
static void RunHiddenArrivalTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  g_wm.managementMode = ManagementMode::Automatic;
  f.Seed(TileLayout::Floating);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize), "float it in the Floating layout");
  const RECT floatingFrame = FloatingWindowFixture::Frame(hwnd);
  Workspace source = f.Load();
  check(source.Suspend(hwnd, SuspensionReason::Hidden), "hide it to the tray");
  g_workspaces.Save(f.key, source);
  // The companion has already moved it onto its new tile while it was hidden.
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 20, f.workArea.top + 20, 400, 300);
  const RECT shownFrame = FloatingWindowFixture::Frame(hwnd);

  auto stateIn = [&](const DesktopMonitorKey& key) {
    Workspace workspace;
    const WindowRecord* record = g_workspaces.Load(key, &workspace) ? workspace.Find(hwnd) : nullptr;
    return record ? std::optional<ManageState>(record->state) : std::nullopt;
  };
  auto staysPut = [&] {
    return Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), shownFrame, 0);
  };
  const auto repairs = [] { return Diagnostics::g_runtime.counters.floatingGeometryRepairs; };
  const auto repairsBefore = repairs();

  // Shown before Windows assigned its desktop: nothing to restore it into yet.
  f.SetWindowDesktop(GUID_NULL);
  g_wm.lifecycle.dirtyWindows.clear();
  Reconcile::ReconcileManagedWindowStateNow(hwnd, Reconcile::ReconcileScope::Participation |
                                                      Reconcile::ReconcileScope::Monitor);
  Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
  check(stateIn(f.key) == ManageState::Suspended && g_workspaces.OwnerOf(hwnd) == f.key,
        "without a desktop it is neither restored nor moved to a desktop-less workspace");
  check(Model::ContainsWindow(g_wm.lifecycle.dirtyWindows, hwnd), "the next settled pass looks again");
  check(g_wm.timers.lifecycle != 0, "and that pass is scheduled, not left for an unrelated event");
  for (unsigned i = 0; i < Reconcile::kMaxDesktopOwnershipWaits; ++i) {
    RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);
    Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
  }
  check(g_wm.timers.lifecycle == 0 && Model::ContainsWindow(g_wm.lifecycle.dirtyWindows, hwnd) &&
            stateIn(f.key) == ManageState::Suspended,
        "a window that never reports a desktop stops scheduling passes, and still waits");
  check(staysPut() && repairs() == repairsBefore, "it isn't placed at its old floating frame");

  // Assigned to the current desktop, not its owner's. The immediate pass waits;
  // the settled pass moves it there first and restores it as a tile.
  DesktopMonitorKey arrival = f.key;
  arrival.desktopId.Data1 = 0xA7717;
  Workspace destination;
  destination.SetLayout(TileLayout::Dwindle);
  g_workspaces.Save(arrival, destination);
  f.SetWindowDesktop(arrival.desktopId);
  Reconcile::ReconcileManagedWindowStateNow(hwnd, Reconcile::ReconcileScope::Participation |
                                                      Reconcile::ReconcileScope::Monitor);
  check(stateIn(f.key) == ManageState::Suspended && staysPut() && repairs() == repairsBefore,
        "the immediate pass leaves it hidden in its old workspace");
  const std::vector<HWND> dirty{hwnd};
  g_wm.lifecycle.dirtyWindows.clear();
  Reconcile::ReconcileSettledKnownWindows(dirty, false);
  check(!stateIn(f.key) && stateIn(arrival) == ManageState::Tiled,
        "the settled pass moves it to the current desktop's workspace, restored as a tile");
  check(staysPut() && repairs() == repairsBefore, "it is never placed at its old floating frame");

  // Hidden again and shown on its own desktop: back to its floating frame.
  Reconcile::ForgetManagedWindow(hwnd);
  f.SetWindowDesktop(f.key.desktopId);
  g_workspaces.Save(f.key, source);
  Reconcile::ReconcileSettledKnownWindows(dirty, false);
  Placement::ArrangeDueWorkspaces();  // As the settled pass does.
  check(stateIn(f.key) == ManageState::Tiled && repairs() == repairsBefore + 1 &&
            Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), floatingFrame, 0),
        "shown on its own desktop it returns to its floating frame");
  g_workspaces.Save(arrival, Workspace{});
  g_wm.lifecycle.dirtyWindows.clear();
  std::printf("Passed %u hidden arrival checks.\n", check.passed);
}

// A tiled window that moves to a Floating-layout desktop goes back to its
// floating frame. A switch that follows the move can be noticed only after the
// move: the window is still cloaked then and its desktop isn't active yet, so
// the frame must still be applied once the window can be placed. One invisible
// test window on fake desktops; arrangement runs as the settled pass runs it.
static void RunFloatingArrivalTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  g_wm.managementMode = ManagementMode::Automatic;
  f.Seed(TileLayout::Floating);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize), "give it a floating frame");
  FloatingWindowFixture::ClearLeases();
  const RECT floatingFrame = FloatingWindowFixture::Frame(hwnd);
  const DesktopMonitorKey floatingKey = f.key;
  DesktopMonitorKey bspKey = f.key;
  bspKey.desktopId.Data1 = 0xB5B;

  Workspace floating = f.Load();
  const WindowRecord record = *floating.Find(hwnd);
  check(floating.Forget(hwnd), "take it out of the Floating workspace");
  g_workspaces.Save(floatingKey, floating);

  auto ownerState = [&](const DesktopMonitorKey& key) {
    Workspace workspace;
    const WindowRecord* found = g_workspaces.Load(key, &workspace) ? workspace.Find(hwnd) : nullptr;
    return found ? std::optional<ManageState>(found->state) : std::nullopt;
  };
  auto awaiting = [&](const DesktopMonitorKey& key) {
    Workspace workspace;
    const WindowRecord* found = g_workspaces.Load(key, &workspace) ? workspace.Find(hwnd) : nullptr;
    return found && found->pendingFloatingPlacement.has_value();
  };
  auto at = [&](const RECT& frame) { return Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), frame, 0); };
  // It was moved to a BSP desktop, followed there, and tiled at `tileFrame`.
  const RECT tileFrame{f.workArea.left + 40, f.workArea.top + 40, f.workArea.left + 540, f.workArea.top + 390};
  auto tileOnBsp = [&] {
    Reconcile::ForgetManagedWindow(hwnd);
    f.Cloak(hwnd, false);
    Workspace bsp;
    bsp.SetLayout(TileLayout::Bsp);
    bsp.AdmitMigrated(record);
    bsp.MarkSettled(hwnd);
    g_workspaces.Save(bspKey, bsp);
    f.SetWindowDesktop(bspKey.desktopId);
    f.SwitchToDesktop(bspKey.desktopId);
    FloatingWindowFixture::AppMove(hwnd, tileFrame.left, tileFrame.top, tileFrame.right - tileFrame.left,
                                   tileFrame.bottom - tileFrame.top);
    check(at(tileFrame), "the window sits on its BSP tile");
  };
  // Moved back while the BSP desktop is current. The settled pass sees the move
  // before the switch that follows it, as when that switch is animated.
  auto moveBackCloaked = [&] {
    f.Cloak(hwnd, true);
    f.SetWindowDesktop(floatingKey.desktopId);
    Reconcile::ReconcileKnownWindows(Reconcile::ReconcileScope::Desktop, hwnd);
    Placement::ArrangeDueWorkspaces();
  };

  tileOnBsp();
  moveBackCloaked();
  check(ownerState(floatingKey) == ManageState::Tiled && !ownerState(bspKey),
        "the move is reconciled: it belongs to the Floating workspace again");
  check(at(tileFrame) && awaiting(floatingKey),
        "while cloaked on the old desktop it stays where it is, waiting for its floating frame");
  f.Cloak(hwnd, false);
  f.SwitchToDesktop(floatingKey.desktopId);
  Placement::ArrangeWorkspace(floatingKey);  // The incoming desktop's workspace is arranged.
  check(at(floatingFrame) && !awaiting(floatingKey),
        "on its desktop it returns to its floating frame, not the BSP tile");

  // Still cloaked when the incoming workspace is arranged: its uncloak retries.
  tileOnBsp();
  moveBackCloaked();
  f.SwitchToDesktop(floatingKey.desktopId);
  Placement::ArrangeWorkspace(floatingKey);
  check(at(tileFrame) && awaiting(floatingKey), "a window still cloaked keeps waiting");
  f.Cloak(hwnd, false);
  check(!IsArrangeDue(floatingKey), "arranging a workspace ends its mark, though a window still waits");
  Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
  check(IsArrangeDue(floatingKey),
        "its uncloak has the settled pass arrange its workspace");
  Placement::ArrangeDueWorkspaces();
  check(at(floatingFrame) && !awaiting(floatingKey), "and then it returns to its floating frame");

  // Moved back and forth before either switch landed: the BSP desktop tiles it
  // afresh, with nothing left over from the Floating layout.
  tileOnBsp();
  moveBackCloaked();
  f.SetWindowDesktop(bspKey.desktopId);
  Reconcile::ReconcileKnownWindows(Reconcile::ReconcileScope::Desktop, hwnd);
  check(ownerState(bspKey) == ManageState::Tiled && !awaiting(bspKey),
        "a tiled arrival waits for no floating placement");

  // Restored in the Floating workspace while another desktop is current: placed
  // when its desktop becomes current, not before.
  tileOnBsp();
  Reconcile::ForgetManagedWindow(hwnd);
  Workspace suspended;
  suspended.SetLayout(TileLayout::Floating);
  suspended.AdmitMigrated(record);
  check(suspended.Suspend(hwnd, SuspensionReason::Hidden), "hide it in the Floating workspace");
  g_workspaces.Save(floatingKey, suspended);
  f.SetWindowDesktop(floatingKey.desktopId);
  Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
  Placement::ArrangeDueWorkspaces();
  check(ownerState(floatingKey) == ManageState::Tiled && awaiting(floatingKey) && at(tileFrame),
        "restored on an inactive desktop, it waits for its floating frame");
  f.SwitchToDesktop(floatingKey.desktopId);
  Placement::ArrangeWorkspace(floatingKey);
  check(at(floatingFrame) && !awaiting(floatingKey), "its desktop's arrangement restores its floating frame");

  // Arriving on the current desktop, visible: placed in the same pass.
  tileOnBsp();
  f.SwitchToDesktop(floatingKey.desktopId);
  f.SetWindowDesktop(floatingKey.desktopId);
  Reconcile::ReconcileManagedWindowStateNow(hwnd, Reconcile::ReconcileScope::Desktop);
  check(ownerState(floatingKey) == ManageState::Tiled && at(floatingFrame) && !awaiting(floatingKey),
        "a visible arrival on the current desktop gets its floating frame at once");

  g_workspaces.Save(bspKey, Workspace{});
  std::printf("Passed %u floating arrival checks.\n", check.passed);
}

// Which arrangements a marked workspace still waits for: one on an inactive
// desktop keeps its mark, and one arranged while a desktop switch is settling,
// with its windows still cloaked, is arranged again by the settled pass. One
// invisible test window on fake desktops. Manual mode, and other windows reported
// on another desktop: the settled pass enumerates real windows, and Automatic
// mode would admit and move them.
static void RunDueArrangementTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  g_wm.managementMode = ManagementMode::Manual;
  f.SetWindowDesktop(GUID{0xE15E});
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  f.Seed(TileLayout::Columns);
  Placement::ArrangeWorkspace(f.key);
  const RECT tile = FloatingWindowFixture::Frame(hwnd);
  const auto onTile = [&] { return Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), tile, 0); };
  DesktopMonitorKey other = f.key;
  other.desktopId.Data1 = 0xD0E;

  f.SwitchToDesktop(other.desktopId);
  f.Cloak(hwnd, true);
  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(hwnd, tile.left + 30, tile.top + 30, 420, 310);
  g_wm.lifecycle.arrangeDue.clear();
  Placement::MarkArrangeDue(f.key);
  Placement::ArrangeDueWorkspaces();
  check(IsArrangeDue(f.key), "a workspace on an inactive desktop stays due to be arranged");

  f.SwitchToDesktop(f.key.desktopId);
  Reconcile::HandleVirtualDesktopChanged();
  check(f.Load().RecordCount() == 1, "no other window is admitted");
  Placement::MarkArrangeDue(f.key);
  Placement::ArrangeDueWorkspaces();  // As an event that lands before the switch settles.
  check(!IsArrangeDue(f.key) && !onTile(), "arranging it while its window is still cloaked can't place the window");
  f.Cloak(hwnd, false);
  Reconcile::ReconcileDeferredLifecycle();
  check(onTile(), "so the settled pass after a switch arranges it again");
  check(!g_wm.lifecycle.rearrangeDesktop && g_wm.lifecycle.arrangeDue.empty(), "once: nothing is left due");
  FloatingWindowFixture::ClearLeases();
  g_wm.lifecycle.dirtyWindows.clear();
  std::printf("Passed %u due arrangement checks.\n", check.passed);
}

// The first window event after the monitors changed, whichever it is, moves the
// workspaces and reassigns no window; until MultiWM places a window or the user
// drags it, the monitor it is on doesn't count (reconcile/display_change.h). The
// lost monitor is a made-up one: the workspace on it moves to this one. One
// invisible test window, in Manual mode, with other windows reported on another
// desktop, so the settled passes touch nothing else.
static void RunDisplayChangeTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  const auto savedDisplays = g_wm.displays;
  f.SetWindowDesktop(GUID{0xE15E});
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  DesktopMonitorKey lost = f.key;
  lost.monitor.deviceId = L"IFACE:LOST";
  // `hwnd` is alone on the lost monitor, which MultiWM still believes connected.
  auto loseMonitor = [&](TileLayout layout) {
    Reconcile::ForgetWindow(hwnd);
    f.Seed(layout);
    const Workspace workspace = f.Load();
    g_workspaces.Save(f.key, Workspace{});
    g_workspaces.Save(lost, workspace);
    g_wm.displays = {.connected = {lost.monitor}};
    g_wm.lifecycle.arrangeDue.clear();
    FloatingWindowFixture::ClearLeases();
  };
  auto held = [&] { return g_wm.Window(hwnd).heldByDisplayChange; };
  auto stateHere = [&] {
    const WindowRecord* record = g_workspaces.OwnerOf(hwnd) == f.key ? g_workspaces.RecordOf(hwnd) : nullptr;
    return record ? std::optional(record->state) : std::nullopt;
  };

  Reconcile::FollowDisplays();
  check(!Reconcile::FollowDisplays(), "the same monitors are no change");

  loseMonitor(TileLayout::Columns);
  const RECT before = FloatingWindowFixture::Frame(hwnd);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_OBJECT_LOCATIONCHANGE, hwnd);
  check(stateHere() == ManageState::Tiled && f.Load().Layout() == TileLayout::Columns && held(),
        "a window's move brings its whole workspace to the monitor that is left");
  check(EqualRect(&before, std::array{FloatingWindowFixture::Frame(hwnd)}.data()) && IsArrangeDue(f.key) &&
            g_wm.timers.lifecycle,
        "and leaves placing it to the settled pass");
  Reconcile::ReconcileDeferredLifecycle();
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), f.workArea, 4) && !held(),
        "which gives it its tile and ends its hold");

  // Windows minimizes a lost monitor's windows. In Manual mode a minimize is the
  // user leaving the group, but not this one.
  loseMonitor(TileLayout::Columns);
  ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_SYSTEM_MINIMIZESTART, hwnd);
  Reconcile::ReconcileDeferredLifecycle();
  check(stateHere() == ManageState::Suspended && held(), "a window minimized with its monitor stays managed");
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_SYSTEM_MINIMIZEEND, hwnd);
  Reconcile::ReconcileDeferredLifecycle();
  check(stateHere() == ManageState::Tiled && !held(), "and is tiled once it is restored");
  ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
  Reconcile::ProcessWindowLifecycleEvent(EVENT_SYSTEM_MINIMIZESTART, hwnd);
  check(!g_workspaces.IsTracked(hwnd), "a later minimize is the user's again");
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);

  // Held, its workspace on another monitor than it is on.
  loseMonitor(TileLayout::Columns);
  g_wm.displays = savedDisplays;
  Reconcile::FollowDisplays();
  auto hold = [&] { g_wm.windows[hwnd].heldByDisplayChange = true; };
  hold();
  Reconcile::ReconcileKnownWindows(Reconcile::ReconcileScope::Monitor, hwnd);
  Reconcile::ReconcileTrackedSnapshotOwnership(f.key, {hwnd});
  check(g_workspaces.OwnerOf(hwnd) == lost, "where Windows put a held window doesn't change its workspace");
  RuntimeLifecycle::HandleMoveSizeEndMessage(hwnd);
  check(g_workspaces.OwnerOf(hwnd) == f.key && !held(), "the user's drag does");

  // Floating windows: off every monitor, one returns to its remembered frame.
  // Placed meanwhile, it still remembers the frame it had.
  Reconcile::ForgetWindow(hwnd);
  f.Seed(TileLayout::Floating);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::CenterWithFloatingSize), "give it a floating frame");
  const RECT remembered = g_workspaces.RecordOf(hwnd)->floatingFrame->rect;
  hold();
  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 30, f.workArea.top + 30, 400, 300);
  const RECT putByWindows = FloatingWindowFixture::Frame(hwnd);
  Reconcile::ReconcileDeferredLifecycle();
  check(EqualRect(&putByWindows, std::array{FloatingWindowFixture::Frame(hwnd)}.data()) && !held(),
        "a floating window on its workspace's monitor stays where Windows put it");
  hold();
  FloatingWindowFixture::AppMove(hwnd, -30000, -30000, 400, 300);
  Reconcile::ReconcileDeferredLifecycle();
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), remembered, 4) && !held(),
        "one off its workspace's monitor returns to its remembered frame");
  hold();
  Workspace moved = f.Load();
  check(Placement::PlaceFloatingWindowByHint(
            f.key, moved, hwnd,
            {.intent = Placement::FloatingPlacementIntent::PreserveAnchor, .anchor = {f.center.x + 90, f.center.y + 60}}) &&
            !Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), remembered, 4) &&
            EqualRect(&moved.Find(hwnd)->floatingFrame->rect, &remembered),
        "a held window's placement doesn't replace the frame it remembers");

  // One that finds no room floats here rather than on another desktop.
  const auto savedHook = Platform::WindowEvents::g_hooks.hideDestroy;
  Platform::WindowEvents::g_hooks.hideDestroy = reinterpret_cast<HWINEVENTHOOK>(1);
  g_wm.managementMode = ManagementMode::Automatic;
  g_settings.overflowCreateDesktop = true;
  std::vector<SpaceFloat> localFloats;
  Workspace full;
  full.SetLayout(TileLayout::Columns);
  full.AdmitTiled(FloatingWindowFixture::Record(hwnd));
  check(Placement::FloatAutomaticOverflowWindow(f.key, full, hwnd, SpaceFloatReason::CountLimit, localFloats) &&
            localFloats.size() == 1 && !g_wm.HasPendingOverflow(hwnd),
        "a held window past the limit isn't sent to another desktop");
  Platform::WindowEvents::g_hooks.hideDestroy = savedHook;
  g_wm.managementMode = ManagementMode::Manual;

  Reconcile::ForgetWindow(hwnd);
  RuntimeLifecycle::CancelActorTimer(g_wm.timers.lifecycle);
  g_wm.lifecycle.dirtyWindows.clear();
  g_wm.lifecycle.arrangeDue.clear();
  g_wm.lifecycle.rearrangeDesktop = false;
  g_wm.displays = savedDisplays;
  std::printf("Passed %u display change event checks.\n", check.passed);
}

// Where a window goes when it becomes floating by admission or by its// workspace's layout: a new window in the Floating layout is centered; a window
// a floating rule admits is centered once it can be placed, even when it was
// admitted minimized; switching to the Floating layout, or rolling a switch
// away from it back, returns each member to its remembered floating frame. One
// invisible test window; the settled pass runs on a snapshot the test supplies.
static void RunFloatingPlacementTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  const HMONITOR monitor = f.key.ResolveMonitor();
  g_wm.managementMode = ManagementMode::Automatic;
  const bool savedToasts = TrayUi::g_preferences.showToasts;
  TrayUi::g_preferences.showToasts = false;

  // Steps 2 and 4 of ReconcileDeferredLifecycle with `hwnd` dirty.
  auto settledPass = [&](const std::vector<HWND>& snapshot, const std::vector<HWND>& suspended) {
    Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
    Reconcile::DiscoverAndArrangeMonitors(f.key.desktopId, {monitor}, {snapshot}, {suspended});
  };
  auto record = [&]() -> std::optional<WindowRecord> {
    Workspace workspace;
    const WindowRecord* found = g_workspaces.Load(f.key, &workspace) ? workspace.Find(hwnd) : nullptr;
    return found ? std::optional<WindowRecord>(*found) : std::nullopt;
  };
  auto settled = [&] { return record() && !record()->pendingFloatingPlacement; };
  auto frame = [&] { return FloatingWindowFixture::Frame(hwnd); };
  auto offCenter = [&] { FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300); };
  auto fresh = [&](TileLayout layout) {
    Reconcile::ForgetManagedWindow(hwnd);
    Workspace workspace;
    workspace.SetLayout(layout);
    g_workspaces.Save(f.key, workspace);
    offCenter();
  };

  fresh(TileLayout::Floating);
  settledPass({hwnd}, {});
  check(record() && record()->state == ManageState::Tiled && IsCenteredIn(frame(), f.center) && settled(),
        "a new window in the Floating layout is centered");

  WindowRule floatRule;
  floatRule.treatment = WindowRuleTreatment::DefaultToFloating;
  floatRule.matchGroups = {StaticClassGroup()};
  g_settings.windowRules = {floatRule};
  fresh(TileLayout::Columns);
  ShowWindow(hwnd, SW_MINIMIZE);
  settledPass({}, {hwnd});
  check(record() && record()->state == ManageState::Floating, "a floating rule admits it floating while minimized");
  ShowWindow(hwnd, SW_SHOWNOACTIVATE);
  check(!IsIconic(hwnd) && !IsCenteredIn(frame(), f.center), "restored where it was");
  settledPass({hwnd}, {});
  check(IsCenteredIn(frame(), f.center) && settled(), "once restored, a rule-floated window is centered");

  // Actions on their events, each once per window: Tile when MultiWM starts
  // managing the window (it is tiled already, so it only counts), Float when
  // its title changes.
  WindowRule titleFloat;
  titleFloat.treatment = WindowRuleTreatment::DefaultToFloating;
  titleFloat.events = kRuleOnTitleChange;
  titleFloat.ruleNumber = 1;
  titleFloat.runKey = 1;
  titleFloat.matchGroups = {StaticClassGroup()};
  WindowRule discoveredTile = titleFloat;
  discoveredTile.treatment = WindowRuleTreatment::Tile;
  discoveredTile.events = kRuleOnDiscovered;
  discoveredTile.ruleNumber = 2;
  discoveredTile.runKey = 2;
  g_settings.windowRules = {titleFloat, discoveredTile};
  auto actionsRun = [] { return Diagnostics::g_runtime.counters.windowRuleCommands; };
  fresh(TileLayout::Columns);
  settledPass({hwnd}, {});
  check(record() && record()->state == ManageState::Tiled, "a Float that runs on title changes doesn't float it at discovery");
  g_wm.RetireWindow(hwnd);
  uint64_t before = actionsRun();
  Reconcile::RunDiscoveredWindowRules();
  check(actionsRun() == before + 1, "Discovered actions run when MultiWM starts managing the window");
  Reconcile::RunDiscoveredWindowRules();
  Reconcile::RunWindowRules(hwnd, kRuleOnDiscovered);
  check(actionsRun() == before + 1, "a window is discovered once, and a Run once rule doesn't run again");
  Reconcile::HandleWindowTitleChange(hwnd);
  check(record() && record()->state == ManageState::Floating && settled(), "a title change floats the tiled window");
  before = actionsRun();
  Reconcile::HandleWindowTitleChange(hwnd);
  check(actionsRun() == before, "nor does a title-change rule");
  WindowRule titleTile = titleFloat;
  titleTile.treatment = WindowRuleTreatment::Tile;
  titleTile.ruleNumber = 3;
  titleTile.runKey = 3;
  g_settings.windowRules = {titleFloat, discoveredTile, titleTile};
  Reconcile::HandleWindowTitleChange(hwnd);
  check(record() && record()->state == ManageState::Tiled, "Tile on a title change tiles the floating window");
  g_settings.windowRules = {titleFloat, discoveredTile};
  g_wm.RetireWindow(hwnd);
  before = actionsRun();
  Reconcile::HandleWindowTitleChange(hwnd);
  check(actionsRun() == before + 2 && record() && record()->state == ManageState::Floating,
        "a title change before the settled pass runs the Discovered actions first");
  fresh(TileLayout::Columns);
  Reconcile::RunDiscoveredWindowRules();
  before = actionsRun();
  settledPass({hwnd}, {});
  check(record() && actionsRun() == before + 1,
        "a window MultiWM manages again is discovered again, before the pass arranges it");
  Reconcile::RunDiscoveredWindowRules();
  check(actionsRun() == before + 1, "and the end of the pass doesn't run its actions twice");
  g_wm.windows[hwnd].discovered = false;  // What a settings reload does.
  before = actionsRun();
  Reconcile::RunDiscoveredWindowRules();
  check(actionsRun() == before, "after a settings reload an unchanged Run once rule doesn't run again");
  discoveredTile.runKey = 5;  // The rule was edited.
  g_settings.windowRules = {titleFloat, discoveredTile};
  g_wm.windows[hwnd].discovered = false;
  Reconcile::RunDiscoveredWindowRules();
  check(actionsRun() == before + 1, "an edited rule runs on open windows after a settings reload, as in GlazeWM");

  // Keep on Top is a property: on while the window matches, undone when it
  // stops, but an app's own "on top" is never undone.
  WindowRule onTop;
  onTop.treatment = WindowRuleTreatment::KeepOnTop;
  onTop.matchGroups = {StaticClassGroup()};
  auto topmost = [&] { return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0; };
  g_settings.windowRules = {onTop};
  g_settings.windowRulesKeepOnTop = true;
  Reconcile::ApplyKeepOnTop(hwnd);
  check(topmost(), "Keep on Top puts a matching window on top");
  SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);  // The app clears it.
  Reconcile::ApplyKeepOnTop(hwnd);
  check(topmost(), "and puts it back if the app cleared it");
  g_settings.windowRules.clear();
  Reconcile::ApplyKeepOnTop(hwnd);
  check(!topmost(), "and undoes it once no rule matches");
  TakeNotOnTopAnswers();
  SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  g_settings.windowRules = {onTop};
  Reconcile::ApplyKeepOnTop(hwnd);
  g_settings.windowRules.clear();
  Reconcile::ApplyKeepOnTop(hwnd);
  check(topmost(), "an app's own on top is left alone");
  SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
  g_settings.windowRulesKeepOnTop = false;

  // Of Float and Tile on a later event, only the first matching one runs, as
  // when a window is admitted.
  auto eventRule = [](WindowRuleTreatment treatment, uint8_t events, int number) {
    WindowRule rule;
    rule.treatment = treatment;
    rule.events = events;
    rule.runOnce = false;
    rule.ruleNumber = number;
    rule.runKey = 100 + number;
    rule.matchGroups = {StaticClassGroup()};
    return rule;
  };
  const WindowRule floatOnTitle = eventRule(WindowRuleTreatment::DefaultToFloating, kRuleOnTitleChange, 1);
  const WindowRule tileOnTitleChange = eventRule(WindowRuleTreatment::Tile, kRuleOnTitleChange, 2);
  g_settings.windowRules = {floatOnTitle, tileOnTitleChange};
  uint64_t ranBefore = actionsRun();
  Reconcile::HandleWindowTitleChange(hwnd);
  check(record() && record()->state == ManageState::Floating && actionsRun() == ranBefore + 1,
        "an earlier Float wins over a later Tile on a title change");
  g_settings.windowRules = {tileOnTitleChange, floatOnTitle};
  Reconcile::HandleWindowTitleChange(hwnd);
  check(record() && record()->state == ManageState::Tiled && actionsRun() == ranBefore + 2,
        "and an earlier Tile over a later Float");

  // After a settings reload, a Float rule that runs when MultiWM starts
  // managing a window floats one it already managed: admission didn't.
  g_settings.windowRules = {eventRule(WindowRuleTreatment::DefaultToFloating, kRuleOnDiscovered, 3)};
  g_wm.StartWindowsAfterReload();
  Reconcile::RunDiscoveredWindowRules();
  check(record() && record()->state == ManageState::Floating,
        "a new Float rule floats an open window after a settings reload");

  // While the window's desktop isn't active, a Run once action waits instead
  // of being spent on nothing, and runs once the desktop is active.
  WindowRule tileOnce = eventRule(WindowRuleTreatment::Tile, kRuleOnTitleChange, 5);
  tileOnce.runOnce = true;
  g_settings.windowRules = {tileOnce};
  const GUID activeDesktop = g_wm.desktop.reconciled;
  g_wm.desktop.reconciled.Data1 ^= 0x1;  // Another desktop is active.
  Reconcile::RunWindowRules(hwnd, kRuleOnTitleChange);
  auto ranTileOnce = [&] {
    const std::vector<uint64_t>& ran = g_wm.Window(hwnd).ran;
    return std::ranges::find(ran, tileOnce.runKey) != ran.end();
  };
  check(record() && record()->state == ManageState::Floating && g_wm.ruleRuns.pendingEvents.contains(hwnd) &&
            !ranTileOnce(),
        "on an inactive desktop, an action waits and isn't marked as run");
  g_wm.desktop.reconciled = activeDesktop;
  Reconcile::RunDiscoveredWindowRules();
  check(record() && record()->state == ManageState::Tiled && !g_wm.ruleRuns.pendingEvents.contains(hwnd) &&
            ranTileOnce(),
        "and runs once the desktop is active");

  // A settings reload drops events still waiting: a rule added since doesn't
  // act on a title change from before it.
  g_settings.windowRules = {};
  g_wm.desktop.reconciled.Data1 ^= 0x1;
  Reconcile::RunWindowRules(hwnd, kRuleOnTitleChange);
  g_settings.windowRules = {eventRule(WindowRuleTreatment::DefaultToFloating, kRuleOnTitleChange, 6)};
  Reconcile::RunWindowRules(hwnd, kRuleOnTitleChange);  // Waits too.
  g_wm.StartWindowsAfterReload();
  g_wm.desktop.reconciled = activeDesktop;
  Reconcile::RunDiscoveredWindowRules();
  check(record() && record()->state == ManageState::Tiled && !g_wm.ruleRuns.pendingEvents.contains(hwnd),
        "a settings reload drops waiting events");
  WindowRule sizeOnly = eventRule(WindowRuleTreatment::FloatingPlacementOverride, kRuleOnDiscovered, 8);
  g_settings.windowRules = {sizeOnly};
  g_wm.desktop.reconciled.Data1 ^= 0x1;
  Reconcile::RunWindowRules(hwnd, kRuleOnDiscovered);
  g_wm.desktop.reconciled = activeDesktop;
  check(!g_wm.ruleRuns.pendingEvents.contains(hwnd), "with no action to run, nothing waits for the desktop");

  // During a sweep the active desktop is asked for once (during a switch,
  // each ask goes to Explorer), and forgotten after.
  g_wm.ruleRuns.sweeping = true;
  const bool activeAtFirst = Reconcile::IsRuleWorkspaceActive(f.key);
  g_wm.desktop.reconciled.Data1 ^= 0x1;
  const bool activeLater = Reconcile::IsRuleWorkspaceActive(f.key);
  g_wm.desktop.reconciled = activeDesktop;
  g_wm.ruleRuns.sweeping = false;
  g_wm.ruleRuns.sweepDesktop.reset();
  check(activeAtFirst && activeLater, "a sweep asks for the active desktop once");
  Reconcile::RunDiscoveredWindowRules();
  check(!g_wm.ruleRuns.sweeping && !g_wm.ruleRuns.sweepDesktop, "and forgets it when done");

  // A title change while unmanaged (one that made the window manageable, say)
  // runs its actions once MultiWM manages the window.
  g_settings.windowRules = {eventRule(WindowRuleTreatment::DefaultToFloating, kRuleOnTitleChange, 7)};
  fresh(TileLayout::Columns);
  g_wm.windows[hwnd].titleManageable = true;  // What HandleWindowTitleChange records.
  settledPass({hwnd}, {});
  check(record() && record()->state == ManageState::Floating && !g_wm.Window(hwnd).titleManageable,
        "a title change before admission runs its actions once the window is managed");
  fresh(TileLayout::Columns);
  g_wm.windows[hwnd].titleManageable = false;  // Its last title change left it unmanageable.
  settledPass({hwnd}, {});
  check(record() && record()->state == ManageState::Tiled, "but not one that left it unmanageable");

  // A window that came to the front before MultiWM took it in runs its focus
  // actions once it is managed.
  g_settings.windowRules = {eventRule(WindowRuleTreatment::Tile, kRuleOnFocus, 4)};
  g_settings.windowRulesWatchFocus = true;
  fresh(TileLayout::Columns);
  g_wm.ruleRuns.pendingFocus = hwnd;  // What the foreground event records for an unmanaged window.
  ranBefore = actionsRun();
  settledPass({hwnd}, {});
  check(record() && actionsRun() == ranBefore + 1 && !g_wm.ruleRuns.pendingFocus,
        "a window focused before it was managed runs its focus actions when it is");
  g_settings.windowRulesWatchFocus = false;
  g_settings.windowRules.clear();

  // A title change is handled at once; those that follow within the delay wait
  // together, once per window. A Tile action on every title change counts them.
  WindowRule everyTitle;
  everyTitle.treatment = WindowRuleTreatment::Tile;
  everyTitle.events = kRuleOnTitleChange;
  everyTitle.runOnce = false;
  everyTitle.ruleNumber = 1;
  everyTitle.runKey = 1;
  everyTitle.matchGroups = {StaticClassGroup()};
  g_settings.windowRules = {everyTitle};
  const uint64_t handledBefore = Diagnostics::g_runtime.counters.windowRuleCommands;
  auto handled = [&] { return Diagnostics::g_runtime.counters.windowRuleCommands - handledBefore; };
  Reconcile::QueueWindowTitleChange(hwnd);
  check(handled() == 1 && g_wm.lifecycle.titleChanges.empty() && g_wm.timers.titleChanges,
        "a title change is handled at once");
  Reconcile::QueueWindowTitleChange(hwnd);
  Reconcile::QueueWindowTitleChange(hwnd);
  check(g_wm.lifecycle.titleChanges.size() == 1 && handled() == 1, "changes during the delay wait together");
  Reconcile::ProcessTitleChangeTimer();
  check(g_wm.lifecycle.titleChanges.empty() && g_wm.timers.titleChanges && handled() == 2,
        "and are handled once, keeping the pace while changes continue");
  Reconcile::ProcessTitleChangeTimer();
  check(!g_wm.timers.titleChanges, "a quiet delay ends the batching");

  // A title change reconciles a managed window only when Exclude or Always
  // Float now decide differently; otherwise it copies no workspace.
  const uint64_t reconcilesBefore = Diagnostics::g_runtime.counters.reconcileCalls;
  Reconcile::HandleWindowTitleChange(hwnd);
  check(Diagnostics::g_runtime.counters.reconcileCalls == reconcilesBefore,
        "a title change that changes no property doesn't reconcile the window");
  WindowRule floatAlways;
  floatAlways.treatment = WindowRuleTreatment::AlwaysFloating;
  floatAlways.matchGroups = {StaticClassGroup()};
  g_settings.windowRules = {floatAlways};
  Reconcile::HandleWindowTitleChange(hwnd);
  check(Diagnostics::g_runtime.counters.reconcileCalls == reconcilesBefore + 1 && record() && record()->alwaysFloating,
        "one that makes Always Float match does");
  Reconcile::HandleWindowTitleChange(hwnd);
  check(Diagnostics::g_runtime.counters.reconcileCalls == reconcilesBefore + 1, "and once applied, no longer does");
  g_settings.windowRules.clear();
  Reconcile::HandleWindowTitleChange(hwnd);
  check(Diagnostics::g_runtime.counters.reconcileCalls == reconcilesBefore + 2 && record() &&
            !record()->alwaysFloating,
        "nor does one that ends the match, after clearing it");

  // An unmanaged window is looked at again on its first title change, then only
  // when it could be managed but couldn't before. (Fake handles: a real
  // manageable window here could be tiled by a running MultiWM.)
  const HWND unmanaged = reinterpret_cast<HWND>(0x7E51);
  const HWND excluded = reinterpret_cast<HWND>(0x7E52);
  check(Reconcile::BecameManageableAfterTitleChange(unmanaged, true) &&
            !Reconcile::BecameManageableAfterTitleChange(unmanaged, true),
        "an unmanaged window is looked at on its first title change, not on every one");
  check(!Reconcile::BecameManageableAfterTitleChange(excluded, false) &&
            !Reconcile::BecameManageableAfterTitleChange(excluded, false) &&
            Reconcile::BecameManageableAfterTitleChange(excluded, true),
        "and again once it can be managed after it couldn't (its title stopped matching Exclude)");
  g_wm.RetireWindow(unmanaged);
  g_wm.RetireWindow(excluded);
  g_wm.RetireWindow(hwnd);
  g_settings.windowRules.clear();

  fresh(TileLayout::Columns);
  settledPass({hwnd}, {});
  // Off center, as a tile next to others would be: leaving the tile, it is centered.
  offCenter();
  WindowRule alwaysFloat;
  alwaysFloat.treatment = WindowRuleTreatment::AlwaysFloating;
  alwaysFloat.matchGroups = {StaticClassGroup()};
  g_settings.windowRules = {alwaysFloat};
  Reconcile::ReconcileManagedWindowStateNow(hwnd);
  check(record() && record()->alwaysFloating && record()->state == ManageState::Floating,
        "Always Float floats a matching window");
  check(IsCenteredIn(frame(), f.center) && settled() && FloatingWindowFixture::Lease(hwnd),
        "a tiled window Always Float starts matching leaves its tile for a floating spot, and is held there");
  FloatingWindowFixture::ClearLeases();
  const RECT alwaysFloatingFrame = frame();
  g_settings.windowRules.clear();
  Reconcile::ReconcileManagedWindowStateNow(hwnd);
  check(record() && !record()->alwaysFloating && record()->state == ManageState::Floating &&
            Layout::RectsNear(frame(), alwaysFloatingFrame, 0),
        "when Always Float stops matching, the window stays floating where it is");
  check(f.Load().ActivateTiled(hwnd), "the window can be tiled again");
  g_settings.windowRules = {alwaysFloat};
  Reconcile::ReconcileManagedWindowStateNow(hwnd);
  WindowRule tileOnTitle;
  tileOnTitle.treatment = WindowRuleTreatment::Tile;
  tileOnTitle.events = kRuleOnTitleChange;
  tileOnTitle.ruleNumber = 1;
  tileOnTitle.runKey = 4;
  tileOnTitle.matchGroups = {StaticClassGroup()};
  g_settings.windowRules = {tileOnTitle};
  g_wm.RetireWindow(hwnd);
  Reconcile::HandleWindowTitleChange(hwnd);
  check(record() && !record()->alwaysFloating && record()->state == ManageState::Tiled,
        "a Tile action on the title change that ends Always Float tiles the window");
  g_wm.RetireWindow(hwnd);
  g_settings.windowRules.clear();

  // In the Floating layout at a frame of its own, then tiled, then back.
  f.Seed(TileLayout::Floating);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 80, f.workArea.top + 70, 520, 360);
  const RECT floatingFrame = frame();
  Commands::SetCurrentWorkspaceLayout(TileLayout::Columns, monitor);
  check(f.Load().Layout() == TileLayout::Columns && !Layout::RectsNear(frame(), floatingFrame, 0),
        "switched to Columns, it is tiled");
  Commands::SetCurrentWorkspaceLayout(TileLayout::Floating, monitor);
  check(Layout::RectsNear(frame(), floatingFrame, 0) && settled(),
        "switched back to Floating, it returns to its floating frame");

  // A switch away from Floating that the windows refuse is rolled back, as a
  // conformance deadline does.
  Commands::SetCurrentWorkspaceLayout(TileLayout::Columns, monitor);
  check(!Layout::RectsNear(frame(), floatingFrame, 0), "switched to Columns again, it is tiled");
  Workspace rolledBack = f.Load();
  check(Placement::TryRollbackPendingLayoutMutation(f.key, monitor, &rolledBack, {}, hwnd) &&
            rolledBack.Layout() == TileLayout::Floating,
        "the switch is rolled back to the Floating layout");
  Placement::ArrangeWorkspace(f.key);
  check(Layout::RectsNear(frame(), floatingFrame, 0) && settled(),
        "rolled back to Floating, it returns to its floating frame");

  FloatingWindowFixture::ClearLeases();
  Placement::g_pendingProofs.DiscardLayoutMutation(f.key);
  TrayUi::g_preferences.showToasts = savedToasts;
  std::printf("Passed %u floating placement checks.\n", check.passed);
}

// Float and Make master run on a minimized window take effect once it is
// restored, though a Run once rule counts as run at once.
static void RunSuspendedRuleActionTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  const HWND first = f.CreateTestWindow(nullptr);
  const bool savedToasts = std::exchange(TrayUi::g_preferences.showToasts, false);
  g_wm.managementMode = ManagementMode::Automatic;
  auto state = [&] { return f.Load().Find(hwnd)->state; };
  auto restore = [&] {
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    Workspace workspace = f.Load();
    workspace.Restore(hwnd);
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    Reconcile::RunDiscoveredWindowRules();
  };
  // Tiles `first` as master and `hwnd` beside it, minimizes `hwnd` and runs
  // `treatment` on it.
  auto runMinimized = [&](WindowRuleTreatment treatment, bool inactive = false) {
    FloatingWindowFixture::ClearLeases();
    g_settings.windowRules.clear();
    g_wm.RetireWindow(hwnd);
    Workspace workspace;
    workspace.SetLayout(TileLayout::MasterStack);
    for (HWND window : {first, hwnd}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    Reconcile::RunDiscoveredWindowRules();
    ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    workspace = f.Load();
    check(workspace.TiledIndex(hwnd) == 1 && workspace.Suspend(hwnd, SuspensionReason::Minimized), "minimize it");
    g_workspaces.Save(f.key, workspace);
    Placement::ArrangeWorkspace(f.key);
    WindowRule rule;
    rule.treatment = treatment;
    rule.events = kRuleOnTitleChange;
    rule.runOnce = true;
    rule.ruleNumber = 1;
    rule.runKey = 1;
    rule.matchGroups = {StaticClassGroup()};
    g_settings.windowRules = {rule};
    if (inactive) g_wm.desktop.reconciled.Data1 ^= 0x1;
    Reconcile::RunWindowRules(hwnd, kRuleOnTitleChange);
  };

  runMinimized(WindowRuleTreatment::DefaultToFloating);
  check(state() == ManageState::Floating && f.Load().Find(hwnd)->pendingFloatingPlacement,
        "Float floats a minimized window, which waits for its placement");
  restore();
  const RECT floated = FloatingWindowFixture::Frame(hwnd);
  check(state() == ManageState::Floating && !f.Load().Find(hwnd)->pendingFloatingPlacement &&
            IsCenteredIn(floated, f.center) &&
            Layout::RectWidth(floated) == 400,
        "restored, it is centered at a floating size, not its tile's");

  runMinimized(WindowRuleTreatment::MakeMaster);
  Reconcile::RunDiscoveredWindowRules();
  check(state() == ManageState::Suspended && f.Load().TiledIndex(first) == 0, "a minimized window waits for the master slot");
  g_wm.StartWindowsAfterReload();
  const GUID activeDesktop = g_wm.desktop.reconciled;
  g_wm.desktop.reconciled.Data1 ^= 0x1;  // Another desktop is active.
  restore();
  check(f.Load().TiledIndex(first) == 0 && !g_wm.ruleRuns.masterOnRestore.empty(),
        "restored on an inactive desktop, it waits on");
  g_wm.desktop.reconciled = activeDesktop;
  Placement::ArrangeWorkspace(f.key);
  check(f.Load().TiledIndex(hwnd) == 0 && g_wm.ruleRuns.masterOnRestore.empty(), "then Make master gives it the slot");
  Workspace swapped = f.Load();
  check(swapped.MakeMaster(first), "the user gives the slot back");
  g_workspaces.Save(f.key, swapped);
  Reconcile::RunDiscoveredWindowRules();
  check(f.Load().TiledIndex(first) == 0, "and the rule doesn't take it again");

  runMinimized(WindowRuleTreatment::MakeMaster);
  std::vector<RECT> requests;
  {
    ScriptedWindows windows;
    windows[hwnd].requestedFrames = &requests;
    restore();
  }
  check(f.Load().TiledIndex(hwnd) == 0 && g_wm.ruleRuns.masterOnRestore.empty(),
        "the first restored arrangement consumes the queued promotion");
  check(!requests.empty() && Layout::RectsNear(requests.front(), FloatingWindowFixture::Frame(hwnd)),
        "the first native placement on restore is the master frame");
  runMinimized(WindowRuleTreatment::MakeMaster, true);
  check(g_wm.ruleRuns.pendingEvents.contains(hwnd) && g_wm.ruleRuns.masterOnRestore.empty(),
        "a title action on an inactive desktop first waits as an event");
  check(CompanionSnapshot::MakeTrackedWindowHint(*f.Load().Find(hwnd), f.key.desktopId, f.workArea).restorePendingRules,
        "the companion withholds an old-slot hint even while that action is waiting as an event");
  g_wm.desktop.reconciled = activeDesktop;
  requests.clear();
  {
    ScriptedWindows windows;
    windows[hwnd].requestedFrames = &requests;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    Reconcile::ReconcileManagedWindowStateNow(hwnd);
  }
  check(f.Load().TiledIndex(hwnd) == 0 && !requests.empty() &&
            Layout::RectsNear(requests.front(), FloatingWindowFixture::Frame(hwnd)),
        "an inactive title action participates in its first active restored placement");

  runMinimized(WindowRuleTreatment::MakeMaster);
  Reconcile::ForgetManagedWindow(hwnd);
  Reconcile::RunDiscoveredWindowRules();
  check(g_wm.ruleRuns.masterOnRestore.empty(), "a window MultiWM stops managing no longer waits");

  // A queued promotion that doesn't fit is told, as an immediate one is, and
  // no longer waits.
  {
    const HWND third = f.CreateTestWindow(nullptr);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    Workspace workspace;
    workspace.SetLayout(TileLayout::MasterStack);
    for (HWND window : {first, hwnd, third}) {
      workspace.AdmitTiled(FloatingWindowFixture::Record(window));
      workspace.MarkSettled(window);
    }
    // Stacked together, `first` and `third` need more than the stack's height.
    const LONG height = Layout::RectHeight(f.workArea);
    workspace.UpdateConstraints(first, {1, height * 7 / 10, f.metrics.dpi, true});
    workspace.UpdateConstraints(third, {1, height * 4 / 10, f.metrics.dpi, true});
    g_wm.ruleRuns.masterOnRestore = {hwnd};
    const auto rejected = Diagnostics::g_runtime.counters.rejectedOrderCommands;
    const HWND promoted = Reconcile::ApplyDeferredMasterActions(f.key, workspace, f.metrics, f.key.ResolveMonitor());
    check(!promoted && workspace.TiledIndex(first) == 0 && g_wm.ruleRuns.masterOnRestore.empty() &&
              Diagnostics::g_runtime.counters.rejectedOrderCommands == rejected + 1,
          "a queued Make master that doesn't fit is reported and no longer waits");
  }

  g_wm.RetireWindow(hwnd);
  g_wm.RetireWindow(first);
  Placement::g_pendingProofs.DiscardLayoutMutation(f.key);
  TrayUi::g_preferences.showToasts = savedToasts;
  std::printf("Passed %u suspended rule action checks.\n", check.passed);
}

static void RunRuleDispatchSequenceTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  g_wm.managementMode = ManagementMode::Automatic;
  const HWND hwnd = f.hwnd;
  f.Seed(TileLayout::Columns);
  Placement::ArrangeWorkspace(f.key);
  WindowRule floatRule;
  floatRule.treatment = WindowRuleTreatment::DefaultToFloating;
  floatRule.events = kRuleOnTitleChange | kRuleOnFocus;
  floatRule.runOnce = true;
  floatRule.runKey = 1;
  floatRule.ruleNumber = 1;
  floatRule.matchGroups = {StaticClassGroup()};
  WindowRule exclude = floatRule;
  exclude.treatment = WindowRuleTreatment::Exclude;
  exclude.matchGroups.back().title.values = {L"Excluded while title event waits"};
  exclude.ruleNumber = 2;
  g_settings.windowRules = {floatRule, exclude};

  SetWindowTextW(hwnd, L"Excluded while title event waits");
  const auto before = Diagnostics::g_runtime.counters.windowRuleCommands;
  Reconcile::RunWindowRules(hwnd, kRuleOnFocus);
  check(Diagnostics::g_runtime.counters.windowRuleCommands == before &&
            g_wm.Window(hwnd).ran.empty() && f.Load().IsTiled(hwnd),
        "focus respects a fresh Exclude before the deferred title event reconciles it");

  SetWindowTextW(hwnd, L"Ready");
  ScriptedWindows windows;
  windows[hwnd].onPlacement = [](HWND window) { Reconcile::RunWindowRules(window, kRuleOnFocus); };
  Reconcile::RunWindowRules(hwnd, kRuleOnTitleChange);
  check(Diagnostics::g_runtime.counters.windowRuleCommands == before + 1 &&
            g_wm.Window(hwnd).ran.size() == 1 && f.Load().Find(hwnd)->state == ManageState::Floating,
        "a nested focus event cannot run the same reserved Run Once rule");
  g_wm.RetireWindow(hwnd);
  std::printf("Passed %u rule dispatch sequence checks.\n", check.passed);
}

// An app that resizes itself to 450x350 whenever it is moved, as one does for
// another monitor's scaling.
static LRESULT CALLBACK ResizeWhenMovedProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
  if (message == WM_WINDOWPOSCHANGED) {
    const auto& position = *reinterpret_cast<const WINDOWPOS*>(lparam);
    if (!(position.flags & SWP_NOMOVE)) {
      SetWindowPos(hwnd, nullptr, 0, 0, 450, 350, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
  }
  return DefWindowProcW(hwnd, message, wparam, lparam);
}

static void RunFloatingSizeOriginTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  g_wm.managementMode = ManagementMode::Automatic;
  WindowRule app;
  app.treatment = WindowRuleTreatment::FloatingPlacementOverride;
  app.matchGroups = {StaticClassGroup()};
  app.preserveFloatingSize = true;
  WindowRule named = app;
  named.preserveFloatingSize = false;
  named.floatingSizeDip = {489, 384};
  WindowRule always;
  always.treatment = WindowRuleTreatment::AlwaysFloating;
  always.matchGroups = {StaticClassGroup()};

  auto frame = [&] { return FloatingWindowFixture::Frame(hwnd); };
  auto hasSize = [&](LONG width, LONG height) {
    const RECT current = frame();
    return Layout::RectWidth(current) == width && Layout::RectHeight(current) == height;
  };
  auto tile = [&](bool remember = true) {
    g_settings.windowRules.clear();
    FloatingWindowFixture::ClearLeases();
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300);
    f.Seed(TileLayout::Columns);
    if (!remember) AppFrame::MarkCompanionPlacement(hwnd);
    if (remember) {
      Workspace workspace = f.Load();
      workspace.RememberFloatingGeometry(hwnd, frame(), f.metrics.dpi);
      g_workspaces.Save(f.key, workspace);
    }
    Placement::ArrangeWorkspace(f.key);
    if (!remember) AppFrame::Forget(hwnd);
    check(!hasSize(400, 300), "lay out a tile larger than the app's frame");
  };
  auto minimize = [&] {
    ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
    Reconcile::ReconcileManagedWindowStateNow(hwnd);
    check(f.Load().Find(hwnd)->state == ManageState::Suspended, "suspend the minimized tile");
  };
  auto restore = [&] {
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    Reconcile::ReconcileManagedWindowStateNow(hwnd);
    Placement::ArrangeWorkspace(f.key);
  };

  tile();
  // The companion can have put a new window exactly on its first tile.
  const RECT rememberedBeforeAdmission = f.Load().Find(hwnd)->floatingFrame.value_or(Model::FloatingFrame{}).rect;
  f.Seed(TileLayout::Columns);
  Workspace workspace = f.Load();
  workspace.RememberFloatingGeometry(hwnd, rememberedBeforeAdmission, f.metrics.dpi);
  g_workspaces.Save(f.key, workspace);
  const auto placements = Diagnostics::g_runtime.counters.setWindowPosCalls;
  Placement::ArrangeWorkspace(f.key);
  check(f.Load().Find(hwnd)->sizeOrigin == Model::SizeOrigin::Tile &&
            Diagnostics::g_runtime.counters.setWindowPosCalls == placements,
        "an exact companion tile initializes the size origin without another native placement");
  minimize();
  workspace = f.Load();
  workspace.SetLayout(TileLayout::Floating);
  g_workspaces.Save(f.key, workspace);
  g_settings.windowRules = {app};
  DesktopMonitorKey other = f.key;
  other.desktopId.Data1 ^= 0x77;
  Workspace destination;
  destination.SetLayout(TileLayout::Floating);
  g_workspaces.Save(other, destination);
  const DesktopMonitorKey home = f.key;
  check(Reconcile::MigrateManagedWindow(hwnd, other), "move the minimized window to another Floating workspace");
  f.SetWindowDesktop(other.desktopId, hwnd);
  f.SwitchToDesktop(other.desktopId);
  f.key = other;
  restore();
  check(hasSize(400, 300), "restoring after migration recovers the remembered size");
  Reconcile::ForgetManagedWindow(hwnd);
  f.key = home;
  f.SetWindowDesktop(home.desktopId, hwnd);
  f.SwitchToDesktop(home.desktopId);

  enum class ExpectedSize { Named, Remembered, Default };
  for (ExpectedSize sizeSource : {ExpectedSize::Named, ExpectedSize::Remembered, ExpectedSize::Default}) {
    tile(sizeSource != ExpectedSize::Default);
    minimize();
    workspace = f.Load();
    if (sizeSource == ExpectedSize::Remembered) {
      check(workspace.Pause(), "pause the workspace while the tile is minimized");
    } else {
      workspace.SetLayout(TileLayout::Floating);
    }
    g_workspaces.Save(f.key, workspace);
    g_settings.windowRules = sizeSource == ExpectedSize::Named ? std::vector{always, named} : std::vector{always};
    Reconcile::ReconcileManagedWindowStateNow(hwnd);
    restore();
    check(f.Load().Find(hwnd)->state == ManageState::Floating, "Always Float takes effect while minimized");
    const RECT expected = sizeSource == ExpectedSize::Named ? f.Centered(489, 384)
        : sizeSource == ExpectedSize::Remembered ? SharedGeometry::CenteredRect(f.center, 400, 300)
                          : f.Centered(g_settings.floatingDefaultSizeDip.width, g_settings.floatingDefaultSizeDip.height);
    check(Layout::RectsNear(frame(), expected, 1), "a restored tile floated by a rule gets a named, remembered or default size");
  }

  tile();
  const RECT remembered = f.Load().Find(hwnd)->floatingFrame->rect;
  const RECT tiled = frame();
  {
    ScriptedWindows windows;
    windows[hwnd].answer = ScriptedWindows::Answer::NotAtAll;
    f.SetWindowDesktop(GUID{0xC2DDEA68, 0x66F2, 0x4CF9, {0x82, 0x64, 0x1B, 0xFD, 0x00, 0xFB, 0xBB, 0xAC}}, hwnd);
    Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
    Placement::ArrangeWorkspace(f.key);
    workspace = f.Load();
    check(workspace.Find(hwnd)->pinned && workspace.Find(hwnd)->lastPlacementResult == PlacementResult::Unresponsive &&
              Layout::RectsNear(frame(), tiled), "the unanswered pin placement leaves the tile frame in place");
  }
  f.SetWindowDesktop(f.key.desktopId, hwnd);
  Reconcile::ReconcileSettledKnownWindows({hwnd}, false);
  check(!f.Load().Find(hwnd)->pinned && EqualRect(&f.Load().Find(hwnd)->floatingFrame->rect, &remembered),
        "unpinning after an unanswered placement preserves the remembered floating frame");

  FloatingWindowFixture::ClearLeases();
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 10, f.workArea.top + 10, 400, 300);
  Workspace floated;
  floated.SetLayout(TileLayout::Columns);
  floated.AdmitFloating(FloatingWindowFixture::Record(hwnd));
  g_workspaces.Save(f.key, floated);
  g_settings.windowRules = {always, app};
  const auto previousProc = SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ResizeWhenMovedProc));
  f.Place(hwnd, Placement::FloatingPlacementIntent::RuleFloatedCenter);
  const auto* lease = FloatingWindowFixture::Lease(hwnd);
  check(lease && hasSize(450, 350), "a synchronous app resize keeps its new size and its lease");
  const auto deadline = lease->expiresAtTickMs;
  const auto generation = lease->generation;
  RunLeaseRepair(hwnd);
  lease = FloatingWindowFixture::Lease(hwnd);
  check(hasSize(450, 350) && IsCenteredIn(frame(), f.center) && lease &&
            lease->generation == generation && lease->expiresAtTickMs == deadline,
        "recenter the synchronous resize under the original lease deadline");
  const auto attempts = lease->attempts;
  Placement::HandleTiledWindowLocationChange(hwnd);
  check(FloatingWindowFixture::Lease(hwnd) && FloatingWindowFixture::Lease(hwnd)->attempts == attempts,
        "a recentered app resize needs no further repair");
  RunLeaseDeadline(hwnd);
  check(!FloatingWindowFixture::Lease(hwnd) && hasSize(450, 350) && IsCenteredIn(frame(), f.center),
        "the app's centered size survives the original deadline");
  SetWindowLongPtrW(hwnd, GWLP_WNDPROC, previousProc);
  std::printf("Passed %u floating size origin checks.\n", check.passed);
}

static void RunAppFrameHandoffTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);
  const HWND hwnd = f.hwnd;
  g_wm.managementMode = ManagementMode::Automatic;
  WindowRule app;
  app.treatment = WindowRuleTreatment::FloatingPlacementOverride;
  app.matchGroups = {StaticClassGroup()};
  app.preserveFloatingSize = true;
  WindowRule named = app;
  named.preserveFloatingSize = false;
  named.floatingSizeDip = {560, 420};

  enum class Handoff { Missing, BeforeAdmission, AfterAdmission };
  enum class RuleSize { App, Named, Manual };
  const RECT requested = SharedGeometry::CenteredRect(f.center, 500, 360);
  const RECT remembered = SharedGeometry::CenteredRect(f.center, 340, 280);
  for (Handoff handoff : {Handoff::Missing, Handoff::BeforeAdmission, Handoff::AfterAdmission}) {
    for (RuleSize rule : {RuleSize::App, RuleSize::Named, RuleSize::Manual}) {
      for (bool saved : {false, true}) {
        FloatingWindowFixture::ClearLeases();
        AppFrame::Forget(hwnd);
        AppFrame::MarkCompanionPlacement(hwnd);
        FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 20, f.workArea.top + 40, 650, 500);
        if (handoff == Handoff::BeforeAdmission) AppFrame::Publish(hwnd, {requested, f.metrics.dpi});
        f.Seed(TileLayout::Columns);
        Workspace workspace = f.Load();
        if (saved) workspace.RememberFloatingGeometry(hwnd, remembered, f.metrics.dpi);
        g_workspaces.Save(f.key, workspace);
        Placement::ArrangeWorkspace(f.key);
        if (handoff == Handoff::AfterAdmission) AppFrame::Publish(hwnd, {requested, f.metrics.dpi});
        g_settings.windowRules = rule == RuleSize::Manual ? std::vector<WindowRule>{}
                                 : std::vector{rule == RuleSize::App ? app : named};
        workspace = f.Load();
        const auto intent = rule == RuleSize::Manual ? Placement::FloatingPlacementIntent::CenterWithFloatingSize
                                                     : Placement::FloatingPlacementIntent::RuleFloatedCenter;
        check(Reconcile::FloatTiledWindow(f.key, workspace, hwnd, {intent}), "apply the floating decision");
        const RECT expected = rule == RuleSize::Named ? f.Centered(560, 420)
            : rule == RuleSize::App && handoff != Handoff::Missing ? requested
            : saved ? remembered : f.Centered(g_settings.floatingDefaultSizeDip.width,
                                               g_settings.floatingDefaultSizeDip.height);
        check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), expected, 1),
              "app handoff, named size and manual float follow their respective precedence");
      }
    }
  }
  AppFrame::Forget(hwnd);
  FloatingWindowFixture::ClearLeases();
  g_settings.windowRules = {app};
  f.Seed(TileLayout::Floating);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 20, f.workArea.top + 40, 400, 300);
  check(f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter), "place at App size");
  {
    ScriptedWindows windows;
    windows[hwnd].answer = ScriptedWindows::Answer::NotAtAll;
    FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 30, f.workArea.top + 30, 510, 380);
    RunLeaseRepair(hwnd);
    const auto retry = f.Load().Find(hwnd)->pendingFloatingPlacement;
    check(retry && retry->followAppSize, "an unanswered center repair records its center-only policy");
    RunLeaseDeadline(hwnd);
    check(FloatingWindowFixture::Lease(hwnd) == nullptr, "the unanswered repair keeps its original deadline");
  }
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 40, f.workArea.top + 40, 540, 410);
  Placement::RetryAfterAnswer(hwnd);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), SharedGeometry::CenteredRect(f.center, 540, 410), 1) &&
            !f.Load().Find(hwnd)->pendingFloatingPlacement && FloatingWindowFixture::Lease(hwnd) &&
            FloatingWindowFixture::Lease(hwnd)->followAppSize,
        "late recovery centers the latest app size and holds it centered, as a tile's would be held");

  f.Seed(TileLayout::Floating);
  FloatingWindowFixture::AppMove(hwnd, f.workArea.left + 20, f.workArea.top + 40, 410, 310);
  {
    ScriptedWindows windows;
    windows[hwnd].answer = ScriptedWindows::Answer::NotAtAll;
    check(!f.Place(hwnd, Placement::FloatingPlacementIntent::NewWindowCenter) &&
              f.Load().Find(hwnd)->pendingFloatingPlacement->alreadyAttempted,
          "an unanswered initial center keeps the placement pending");
    RunLeaseDeadline(hwnd);
    Workspace workspace = f.Load();
    check(workspace.Suspend(hwnd, SuspensionReason::Minimized) && workspace.Restore(hwnd) &&
              workspace.Find(hwnd)->pendingFloatingPlacement->intent == Placement::FloatingPlacementIntent::NewWindowCenter,
          "a suspend and restore preserve the pending center request");
    g_workspaces.Save(f.key, workspace);
  }
  Placement::RetryAfterAnswer(hwnd);
  check(Layout::RectsNear(FloatingWindowFixture::Frame(hwnd), SharedGeometry::CenteredRect(f.center, 410, 310), 1) &&
            FloatingWindowFixture::Lease(hwnd), "a late initial placement is held too");
  std::printf("Passed %u app-frame handoff and retry checks.\n", check.passed);
}

// Move actions: which open windows count as new, and what counts as arrived.
static void RunMoveActionTests() {
  CheckCounter check;
  FloatingWindowFixture f(check);

  // A Store app opens in a frame Windows keeps ready: it is a new window, though
  // the frame was there when MultiWM started.
  WNDCLASSW frameClass{};
  frameClass.lpfnWndProc = DefWindowProcW;
  frameClass.hInstance = GetModuleHandleW(nullptr);
  frameClass.lpszClassName = L"ApplicationFrameWindow";
  check(RegisterClassW(&frameClass) != 0, "register a stand-in UWP frame class");
  const HWND frame = CreateWindowExW(WS_EX_NOACTIVATE, frameClass.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0,
                                     100, 100, nullptr, nullptr, frameClass.hInstance, nullptr);
  check(frame != nullptr, "create a spare frame");
  f.Cloak(frame, true);
  ShowWindow(frame, SW_SHOWNOACTIVATE);
  auto marked = [&](HWND window) {
    g_wm.windows.clear();
    check(Reconcile::MarkOpenWindowsRouted(), "list the open windows");
    return g_wm.Window(window).routeEvaluated;
  };
  check(!marked(frame) && marked(f.hwnd), "the spare frame isn't marked as open; an ordinary window is");
  std::vector<HMONITOR> monitors;
  check(!Reconcile::BeginInitialRoute(frame, monitors) && !g_wm.Window(frame).routeEvaluated,
        "the first routing pass leaves the spare frame available for a real app");
  SetWindowTextW(frame, L"Settings");
  check(marked(frame), "a frame an app uses is marked, also while cloaked on another desktop");
  g_wm.windows.clear();
  DestroyWindow(frame);
  UnregisterClassW(frameClass.lpszClassName, frameClass.hInstance);

  SetWindowLongPtrW(f.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ResizeWhenMovedProc));
  Reconcile::InitialRouteAttempt route;
  route.hwnd = f.hwnd;
  route.sourceMonitor = route.targetMonitor = f.key.ResolveMonitor();
  RECT source{};
  check(Reconcile::MoveToRouteMonitor(route, &source, monitors) == Reconcile::RouteStep::Continue &&
            Layout::RectWidth(source) == 400 && Layout::RectWidth(FloatingWindowFixture::Frame(f.hwnd)) == 450,
        "an app that resizes itself on the target monitor has arrived");
  std::printf("Passed %u Move action checks.\n", check.passed);
}

// Constraint recovery for settled windows and new or returning members.
// Fake HWNDs only; toasts disabled; no native window is moved.
static void RunSettledWindowRecoveryTests() {
  int checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  const SettingsState savedSettings = g_settings;
  const bool savedToasts = TrayUi::g_preferences.showToasts;
  const ManagementMode savedMode = g_wm.managementMode;
  g_settings.adaptiveDwindleSlots = 0;  // Fixed Dwindle geometry: only order can help.
  g_settings.reverseDwindle = false;
  TrayUi::g_preferences.showToasts = false;
  g_wm.managementMode = ManagementMode::Manual;

  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  Platform::Monitors::WorkspaceMetrics metrics;
  metrics.workArea = {0, 0, 1000, 1000};
  metrics.gap = 0;
  metrics.dpi = 96;
  DesktopMonitorKey key;
  GUID desktop{};
  desktop.Data1 = 0x5E77ED;
  check(DesktopMonitorKey::FromHMonitor(desktop, monitor, &key), "resolve test monitor");
  const HWND a = reinterpret_cast<HWND>(0x7400000);
  const HWND b = reinterpret_cast<HWND>(0x7400004);
  const HWND c = reinterpret_cast<HWND>(0x7400008);
  const HWND d = reinterpret_cast<HWND>(0x740000C);

  auto makeWorkspace = [&](TileLayout layout, std::initializer_list<std::pair<HWND, LONG>> members) {
    Workspace workspace;
    workspace.SetLayout(layout);
    for (const auto& [hwnd, minWidth] : members) {
      WindowRecord record;
      record.hwnd = hwnd;
      record.pid = 901;
      record.canMove = false;
      workspace.AdmitTiled(record);
      if (minWidth > 1) workspace.UpdateConstraints(hwnd, {minWidth, 150, 96, true});
      workspace.MarkSettled(hwnd);
    }
    return workspace;
  };
  auto plan = [&](const Workspace& workspace) {
    std::vector<RECT> rects;
    return Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, metrics.gap, &rects);
  };
  std::vector<SpaceFloat> localFloats;
  auto recover = [&](Workspace& workspace, bool tileWorkspace = false) {
    std::vector<RECT> rects;
    Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, metrics.gap, &rects);
    g_workspaces.Save(key, workspace);
    Placement::ArrangementContext context{key, monitor, metrics, nullptr};
    context.mayRebuildBspTree = tileWorkspace;
    const auto result = Placement::RecoverUnsatisfiableLayout(workspace, context, rects);
    localFloats = std::move(context.localFloats);
    return result;
  };
  auto tiled = [](const Workspace& workspace, HWND hwnd) { return workspace.IsTiled(hwnd); };

  {
    // Dwindle: a user-made 0.2 divider on slot 1 suits b (300 wide, 150 tall)
    // there. Closing a moves b to slot 0, whose split runs the other way: 200 wide.
    Workspace workspace = makeWorkspace(TileLayout::Dwindle, {{a, 1}, {b, 300}, {c, 1}});
    std::vector<RECT> rects;
    check(Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, 0, &rects) ==
              Layout::LayoutPlanStatus::Success, "Dwindle siblings fit");
    MoveSizeGesture gesture;
    gesture.hasRects = true;
    gesture.intent = MoveSizeIntent::Resize;
    gesture.start = gesture.end = rects[1];
    gesture.end.bottom -= 300;
    check(workspace.LearnDwindleResize(metrics.workArea, 0, 1, gesture) &&
              std::abs(workspace.DwindleRatios()[1] - 0.2) < 1e-9, "learn slot 1 divider");
    check(plan(workspace) == Layout::LayoutPlanStatus::Success, "b fits its short slot");
    check(workspace.Forget(a), "close first window");
    check(plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable, "shifted slots no longer fit b");
    check(recover(workspace) == Placement::ArrangementStep::Replan, "recovery replans");
    check(tiled(workspace, b) && tiled(workspace, c), "closing a sibling floats nobody");
    check(workspace.TiledWindows() == std::vector<HWND>({c, b}), "settled windows trade slots instead");
    check(plan(workspace) == Layout::LayoutPlanStatus::Success, "reordered Dwindle fits");
  }
  {
    // Master + Stack: b and d each need 600 of 1000 pixels and both fit in the
    // stack. Closing master a would promote b beside d; promoting c fits instead.
    Workspace workspace = makeWorkspace(TileLayout::MasterStack, {{a, 1}, {b, 600}, {c, 1}, {d, 600}});
    check(plan(workspace) == Layout::LayoutPlanStatus::Success, "wide stack members fit");
    check(workspace.Forget(a), "close master");
    check(plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable, "promoted master no longer fits");
    check(recover(workspace) == Placement::ArrangementStep::Replan, "recovery replans");
    check(tiled(workspace, b) && tiled(workspace, c) && tiled(workspace, d), "closing master floats nobody");
    check(workspace.TiledWindows() == std::vector<HWND>({c, b, d}), "a narrow window becomes master");
  }
  {
    // A settled window raising its own minimum floats itself, not the newest sibling.
    Workspace workspace = makeWorkspace(TileLayout::Columns, {{a, 300}, {b, 300}, {c, 300}});
    check(plan(workspace) == Layout::LayoutPlanStatus::Success, "three columns fit");
    workspace.UpdateConstraints(a, {500, 150, 96, true});
    check(plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable, "raised minimum overflows");
    check(recover(workspace) == Placement::ArrangementStep::Replan, "recovery floats one window");
    check(!tiled(workspace, a) && tiled(workspace, b) && tiled(workspace, c), "the window that grew is floated");
    check(localFloats.size() == 1 && localFloats[0].window == a && localFloats[0].reason == SpaceFloatReason::CannotFit,
          "Manual constraint recovery reports the window it actually floated");
  }
  {
    // An unsettled admission that fitted is not blamed for a later raised minimum.
    Workspace workspace = makeWorkspace(TileLayout::Columns, {{a, 300}, {b, 300}});
    WindowRecord record;
    record.hwnd = c;
    record.pid = 901;
    record.canMove = false;
    workspace.AdmitTiled(record);
    workspace.UpdateConstraints(c, {300, 150, 96, true});
    check(plan(workspace) == Layout::LayoutPlanStatus::Success, "settling window fits");
    workspace.UpdateConstraints(b, {500, 150, 96, true});
    check(recover(workspace) == Placement::ArrangementStep::Replan, "recovery floats one window");
    check(!tiled(workspace, b) && tiled(workspace, a) && tiled(workspace, c), "growth, not the settling window, is floated");
    check(workspace.Find(c)->settling, "admission keeps settling");
  }
  {
    // A newcomer that does not fit is still rejected rather than reordering or
    // floating settled windows.
    Workspace workspace = makeWorkspace(TileLayout::Columns, {{a, 400}, {b, 400}});
    WindowRecord record;
    record.hwnd = c;
    record.pid = 901;
    record.canMove = false;
    workspace.AdmitTiled(record);
    workspace.UpdateConstraints(c, {400, 150, 96, true});
    check(plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable, "newcomer conflicts");
    check(recover(workspace) == Placement::ArrangementStep::Replan, "recovery floats one window");
    check(!tiled(workspace, c) && tiled(workspace, a) && tiled(workspace, b), "newcomer is rejected");
  }

  {
    // Three windows fit. Restoring d cuts the last slot in half, so c no longer
    // fits at any insertion point that keeps a, b, c in order.
    Workspace workspace = makeWorkspace(TileLayout::Dwindle, {{a, 1}, {b, 400}, {c, 400}, {d, 1}});
    check(workspace.Suspend(d, SuspensionReason::Minimized) &&
              plan(workspace) == Layout::LayoutPlanStatus::Success, "Dwindle fits with d minimized");
    check(workspace.Restore(d) && plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable,
          "restoring d at its saved slot makes the layout too narrow for c");
    Workspace shuffled = workspace;
    check(shuffled.SwapTiled(a, c) && plan(shuffled) == Layout::LayoutPlanStatus::Success,
          "swapping established windows would make room for d");
    check(recover(workspace) == Placement::ArrangementStep::Replan &&
              workspace.Find(d) && workspace.Find(d)->state == ManageState::Floating,
          "Dwindle floats d when it cannot be restored in order");
    check(workspace.TiledWindows() == std::vector<HWND>({a, b, c}) &&
              plan(workspace) == Layout::LayoutPlanStatus::Success,
          "existing Dwindle order still fits");
  }
  {
    // d needs one of the first two tiles. Inserting it before b keeps a, b, c
    // in order and makes enough room for all four.
    Workspace workspace = makeWorkspace(TileLayout::Dwindle, {{a, 400}, {b, 1}, {c, 1}, {d, 400}});
    check(workspace.Suspend(d, SuspensionReason::Minimized) && workspace.Restore(d) &&
              plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable,
          "d cannot fit at its saved slot");
    check(recover(workspace) == Placement::ArrangementStep::Replan &&
              workspace.TiledWindows() == std::vector<HWND>({a, d, b, c}) &&
              plan(workspace) == Layout::LayoutPlanStatus::Success,
          "Dwindle restores d at an alternate insertion point");
  }
  {
    // BSP tries the configured tile (focused or largest) in both directions,
    // then each other tile (BspFallbackTiles), then sends the arrival to overflow.
    g_wm.managementMode = ManagementMode::Automatic;
    g_settings.overflowCreateDesktop = true;
    auto& hideDestroyHook = Platform::WindowEvents::g_hooks.hideDestroy;
    const HWINEVENTHOOK savedHideDestroyHook = hideDestroyHook;
    hideDestroyHook = reinterpret_cast<HWINEVENTHOOK>(1);
    check(Placement::AutomaticOverflowRoutes(), "overflow routing is enabled");
    for (const bool splitFocused : {true, false}) {
      g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
      Workspace established = makeWorkspace(TileLayout::Bsp, {{a, 1}, {b, 1}, {c, 1}});
      check(established.RememberFocusedWindow(a), "focus a smaller BSP tile");
      if (!splitFocused) established.UpdateConstraints(b, {350, 750, 96, true});
      check(plan(established) == Layout::LayoutPlanStatus::Success, "established BSP windows fit");

      WindowRecord newcomer;
      newcomer.hwnd = d;
      newcomer.pid = 901;
      newcomer.canMove = false;
      newcomer.constraints = {300, splitFocused ? 300 : 250, 96, true};
      if (splitFocused) g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::AfterFocused;

      Workspace suspended = established;
      check(suspended.AdmitTiled(newcomer, nullptr, SuspensionReason::Minimized), "reserve a BSP restore");
      const auto restoreHint = Placement::PredictRestoredFrame(suspended, d, metrics);

      Workspace workspace = established;
      if (splitFocused) {
        check(workspace.AdmitTiled(newcomer), "admit to the focused BSP tile");
      } else {
        Workspace away = makeWorkspace(TileLayout::Bsp, {{d, 1}});
        away.UpdateConstraints(d, newcomer.constraints);
        workspace.AdmitMigrated(*away.Find(d));
      }
      std::vector<RECT> rects;
      check(Layout::PlanOrTurnNewBspSplit(workspace, metrics.workArea, metrics.gap, &rects) ==
                Layout::LayoutPlanStatus::Unsatisfiable, "neither direction of the selected BSP split fits");
      if (!splitFocused) {
        // The first try was the largest tile; a smaller one, turned, still fits.
        check(recover(workspace) == Placement::ArrangementStep::Replan && tiled(workspace, d) && localFloats.empty(),
              "BSP tries a smaller tile once the largest can't hold the arrival");
        const auto& tree = workspace.Bsp();
        const size_t divider = tree.Parent(tree.FindLeaf(d));
        check(divider == tree.Parent(tree.FindLeaf(a)) && tree.Nodes()[divider].direction,
              "the arrival takes the next-largest tile, split the other way");
        check(Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, metrics.gap, &rects) ==
                  Layout::LayoutPlanStatus::Success &&
                  restoreHint && EqualRect(&*restoreHint, &rects[workspace.TiledIndex(d)]),
              "the companion predicts the same smaller tile on restore");
      } else {
        check(recover(workspace) == Placement::ArrangementStep::Replan && tiled(workspace, d) && localFloats.empty(),
              "BSP falls back to the largest tile and keeps the arrival tiled");
        check(Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, metrics.gap, &rects) ==
                  Layout::LayoutPlanStatus::Success &&
                  restoreHint && EqualRect(&*restoreHint, &rects[workspace.TiledIndex(d)]),
              "the companion predicts the same fallback tile on restore");
        const auto& tree = workspace.Bsp();
        const size_t divider = tree.Parent(tree.FindLeaf(d));
        check(divider == tree.Parent(tree.FindLeaf(b)) && tree.Nodes()[divider].ratio == 0.5,
              "the fallback splits the largest tile, the right half");
        check(workspace.Suspend(d, SuspensionReason::Minimized) &&
                  Placement::RestorePendingSettlingRecoveryAfterSuspension(key, d, &workspace) &&
                  workspace.Bsp() == established.Bsp(),
              "suspending an unsettled BSP arrival restores the established tree");
      }

      newcomer.constraints = {900, 900, 96, true};
      workspace = established;
      check(workspace.AdmitTiled(newcomer), "admit a BSP window that can't fit any split");
      check(recover(workspace) == Placement::ArrangementStep::Replan && localFloats.empty(),
            "a BSP arrival no tile fits goes to overflow, not a local float");
      const WindowRecord* rejected = workspace.Find(d);
      check(rejected && rejected->state == ManageState::Floating && g_wm.HasPendingOverflow(d) &&
                workspace.Bsp() == established.Bsp(),
            "overflow routes it, as Overflow Action says, and its tile goes back");
      g_wm.CancelPendingOverflow(d);
    }

    // The order BSP tries the other tiles in. d split a (focused); c is a's
    // neighbour, b the larger tile across the root.
    {
      g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::AfterFocused;
      Workspace workspace = makeWorkspace(TileLayout::Bsp, {{a, 1}, {b, 1}, {c, 1}});
      check(workspace.RememberFocusedWindow(a), "focus a quarter tile");
      WindowRecord newcomer;
      newcomer.hwnd = d;
      newcomer.pid = 901;
      check(workspace.AdmitTiled(newcomer) &&
                workspace.Bsp().Parent(workspace.Bsp().FindLeaf(d)) ==
                    workspace.Bsp().Parent(workspace.Bsp().FindLeaf(a)),
            "the arrival splits the focused tile");
      check(Layout::BspFallbackTiles(workspace, d) == std::vector<HWND>({c, b}),
            "Focused tile: the nearest tile first, even though another is larger");
      g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
      check(Layout::BspFallbackTiles(workspace, d) == std::vector<HWND>({b, c}),
            "Biggest tile: the largest first");
      g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::AfterFocused;
      Workspace unfocused = makeWorkspace(TileLayout::Bsp, {{a, 1}, {b, 1}, {c, 1}});
      check(unfocused.AdmitTiled(newcomer) && Layout::BspFallbackTiles(unfocused, d) == std::vector<HWND>({a, c}),
            "Focused tile with nothing focused: d split the largest, then the largest first");
    }

    // Manual mode floats in place, and the toast names the side no tile could give.
    {
      g_wm.managementMode = ManagementMode::Manual;
      g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
      const Workspace established = makeWorkspace(TileLayout::Bsp, {{a, 1}, {b, 1}, {c, 1}});
      Workspace workspace = established;
      WindowRecord newcomer;
      newcomer.hwnd = d;
      newcomer.pid = 901;
      newcomer.constraints = {900, 100, 96, true};
      check(workspace.AdmitTiled(newcomer), "admit a window wider than any BSP tile");
      check(recover(workspace) == Placement::ArrangementStep::Replan && !tiled(workspace, d) &&
                localFloats.size() == 1 && localFloats[0].shortSide == ShortSide::Width &&
                Placement::SpaceFloatMessage(localFloats) == L"A window floated: no tile is wide enough" &&
                !g_wm.HasPendingOverflow(d),
            "Manual mode floats it in place: no tile is wide enough");
      // The right half turned gives a full-height tile, so only a window taller
      // than the work area is too tall for every tile.
      workspace = established;
      newcomer.constraints = {100, 1100, 96, true};
      check(workspace.AdmitTiled(newcomer) && recover(workspace) == Placement::ArrangementStep::Replan &&
                localFloats.size() == 1 && localFloats[0].shortSide == ShortSide::Height,
            "a window taller than any tile: no tile is tall enough");
      workspace = established;
      newcomer.constraints = {1100, 1100, 96, true};
      check(workspace.AdmitTiled(newcomer) && recover(workspace) == Placement::ArrangementStep::Replan &&
                localFloats.size() == 1 && localFloats[0].shortSide == ShortSide::Unknown,
            "too wide and too tall: the toast names neither side");
      g_wm.managementMode = ManagementMode::Automatic;
    }

    // Tile Workspace lays the tree out afresh before a window goes to overflow.
    // Four quarter tiles: d fits none of their halves, but an even five-way
    // tree gives it a quarter of its own.
    {
      g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::LastSlot;
      const HWND e = reinterpret_cast<HWND>(0x7400010);
      const Workspace established = makeWorkspace(TileLayout::Bsp, {{a, 1}, {b, 1}, {c, 1}, {e, 1}});
      WindowRecord newcomer;
      newcomer.hwnd = d;
      newcomer.pid = 901;
      newcomer.constraints = {450, 450, 96, true};
      Workspace workspace = established;
      check(workspace.AdmitTiled(newcomer) && plan(workspace) == Layout::LayoutPlanStatus::Unsatisfiable,
            "a 450-pixel square doesn't fit half a quarter tile");
      check(recover(workspace, true) == Placement::ArrangementStep::Replan && tiled(workspace, d) &&
                plan(workspace) == Layout::LayoutPlanStatus::Success,
            "Tile Workspace rebuilds the tree, and everyone fits");
      workspace = established;
      check(workspace.AdmitTiled(newcomer) && recover(workspace) == Placement::ArrangementStep::Replan &&
                !tiled(workspace, d) && g_wm.HasPendingOverflow(d),
            "other arrangements keep the user's splits and send the window to overflow");
      g_wm.CancelPendingOverflow(d);
    }
    g_settings.automaticNewWindowPosition = AutomaticNewWindowPosition::AfterFocused;
    Workspace focused = makeWorkspace(TileLayout::Bsp, {{a, 1}, {b, 1}, {c, 1}});
    focused.RememberFocusedWindow(a);
    focused.UpdateConstraints(a, {500, 500, 96, true});
    const auto admissionHint = Placement::PredictAutomaticAdmission(focused, metrics, false, true);
    check(admissionHint.tiledFrame && !admissionHint.newWindowFloats,
          "the companion predicts a different BSP tile when the focused tile is too small to split");
    hideDestroyHook = savedHideDestroyHook;
  }

  g_workspaces.Save(key, Workspace{});
  g_settings = savedSettings;
  TrayUi::g_preferences.showToasts = savedToasts;
  g_wm.managementMode = savedMode;
  std::printf("Passed %d settled window recovery checks.\n", checks);
}

// Characterizes Placement::RecoverUnsatisfiableLayout: given a workspace whose
// windows cannot all fit, which window is floated, or how is it reordered?
// Fake HWNDs only; toasts disabled; no native window is moved.
static void RunConstraintRecoveryDigest() {
  uint64_t digest = 1469598103934665603ull;
  auto mix = [&](uint64_t value) { digest ^= value; digest *= 1099511628211ull; };
  uint32_t seed = 4111;
  auto random = [&](uint32_t bound) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % bound; };

  const bool savedToasts = TrayUi::g_preferences.showToasts;
  const ManagementMode savedMode = g_wm.managementMode;
  TrayUi::g_preferences.showToasts = false;
  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  // Fixed landscape and portrait geometries keep the digest display-independent.
  Platform::Monitors::WorkspaceMetrics metrics;
  metrics.gap = 12;
  metrics.dpi = 96;
  DesktopMonitorKey key;
  GUID desktop{};
  desktop.Data1 = 0xC0457;
  if (!DesktopMonitorKey::FromHMonitor(desktop, monitor, &key)) std::exit(1);
  const TileLayout layouts[] = {TileLayout::MasterStack, TileLayout::MasterStackH, TileLayout::Columns,
                                TileLayout::Rows, TileLayout::Dwindle, TileLayout::Monocle};

  size_t exercised = 0, replans = 0;
  for (int iteration = 0; iteration < 3000; ++iteration) {
    metrics.workArea = iteration % 2 == 0 ? RECT{0, 0, 1920, 1040} : RECT{0, 0, 1040, 1920};
    const LONG width = Layout::RectWidth(metrics.workArea);
    const LONG height = Layout::RectHeight(metrics.workArea);
    g_wm.managementMode = random(2) ? ManagementMode::Automatic : ManagementMode::Manual;
    Workspace workspace;
    workspace.SetLayout(layouts[random(std::size(layouts))]);
    const size_t count = 2 + random(5);
    const size_t pending = random(count + 2);  // >= count: no settling window.
    std::vector<HWND> hwnds;
    for (size_t i = 0; i < count; ++i) {
      const HWND hwnd = reinterpret_cast<HWND>(0x7300000 + i * 4);
      hwnds.push_back(hwnd);
      WindowRecord record;
      record.hwnd = hwnd;
      record.pid = 900;
      record.canMove = false;
      workspace.AdmitTiled(record);
      if (random(4) != 0) {
        WindowConstraints constraints;
        constraints.valid = true;
        constraints.dpi = metrics.dpi;
        // Mostly plausible minimums, occasionally larger than the whole monitor.
        constraints.minWidth = 1 + static_cast<LONG>(random(static_cast<uint32_t>(width + width / 4)));
        constraints.minHeight = 1 + static_cast<LONG>(random(static_cast<uint32_t>(height + height / 4)));
        workspace.UpdateConstraints(hwnd, constraints);
      }
      if (i != pending) workspace.MarkSettled(hwnd);
    }
    std::vector<RECT> rects;
    if (Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, metrics.gap, &rects) !=
        Layout::LayoutPlanStatus::Unsatisfiable) {
      continue;
    }
    ++exercised;
    g_workspaces.Save(key, workspace);
    const HWND preferred = random(3) == 0 ? hwnds[random(static_cast<uint32_t>(count))] : nullptr;
    Placement::ArrangementContext context{key, monitor, metrics, preferred};
    const auto step = Placement::RecoverUnsatisfiableLayout(workspace, context, rects);
    replans += step == Placement::ArrangementStep::Replan;

    auto mixWorkspace = [&](const Workspace& state) {
      mix(static_cast<uint64_t>(state.Layout()));
      for (HWND hwnd : state.TiledWindows()) mix(reinterpret_cast<uintptr_t>(hwnd));
      for (HWND hwnd : hwnds) {
        const WindowRecord* record = state.Find(hwnd);
        mix(record ? 1 + static_cast<uint64_t>(record->state) : 0);
        mix(record && record->settling);
      }
    };
    mix(iteration);
    mix(static_cast<uint64_t>(step));
    mix(!context.localFloats.empty() || !context.unresolvedConstraint.text.empty());
    mixWorkspace(workspace);
    Workspace saved;
    mix(g_workspaces.Load(key, &saved));
    mixWorkspace(saved);
    mix(g_wm.overflow.queue.size());
    mix(Placement::g_pendingProofs.SettlingRecoveryCount());

    g_workspaces.Save(key, Workspace{});
    TestAdmissionRecoveries().clear();
    TestLeases().clear();
    g_wm.overflow.queue.clear();
  }
  if (g_wm.timers.overflow) KillTimer(nullptr, g_wm.timers.overflow);
  if (g_wm.timers.conformance) KillTimer(nullptr, g_wm.timers.conformance);
  g_wm.timers.overflow = g_wm.timers.conformance = 0;
  TrayUi::g_preferences.showToasts = savedToasts;
  g_wm.managementMode = savedMode;
  if (exercised < 500 || replans == 0 || replans == exercised) {
    std::fprintf(stderr, "FAILED: recovery digest inputs do not exercise all outcomes (%zu/%zu)\n", replans, exercised);
    std::exit(1);
  }
  // Dwindle starts stacked on portrait work areas.
  // Includes local space-float notices in both management modes.
  if (digest != 0xa125dd71df6ddffbull) {
    std::fprintf(stderr, "FAILED: constraint recovery digest %016llx changed\n", static_cast<unsigned long long>(digest));
    std::exit(1);
  }
  std::printf("Constraint recovery digest %016llx over %zu unsatisfiable layouts (%zu replans).\n",
              static_cast<unsigned long long>(digest), exercised, replans);
}

// Writes a real diagnostic report and fingerprints its shape: every line with
// digits and hex runs masked and spacing collapsed, so timings, PIDs and HWND
// values do not matter but
// section order, labels and PASS/FAIL verdicts do.
static void RunDiagnosticReportShapeTest() {
  wchar_t tempPath[MAX_PATH]{};
  GetTempPathW(MAX_PATH, tempPath);
  const std::wstring directory = std::wstring(tempPath) + L"multiwm_report_test";
  CreateDirectoryW(directory.c_str(), nullptr);
  WIN32_FIND_DATAW found{};
  HANDLE search = FindFirstFileW((directory + L"\\*.txt").c_str(), &found);
  if (search != INVALID_HANDLE_VALUE) {
    do { DeleteFileW((directory + L"\\" + found.cFileName).c_str()); } while (FindNextFileW(search, &found));
    FindClose(search);
  }

  DesktopMonitorKey key;
  key.desktopId.Data1 = 0xD1A6;
  key.monitor.deviceId = L"IFACE:TEST_REPORT_MONITOR";
  Workspace workspace;
  workspace.SetLayout(TileLayout::Columns);
  for (int i = 0; i < 3; ++i) {
    WindowRecord record;
    record.hwnd = reinterpret_cast<HWND>(0x7200000 + i * 4);
    record.pid = 777;
    record.canMove = false;
    if (i == 2) workspace.AdmitFloating(record); else workspace.AdmitTiled(record);
  }
  g_workspaces.Save(key, workspace);
  g_wm.lifecycle.dirtyWindows = {reinterpret_cast<HWND>(0x7200000)};
  g_wm.lifecycle.arrangeDue = {key};

  const std::wstring savedPath = g_settings.diagnosticsOutputPath;
  g_settings.diagnosticsOutputPath = directory;
  Diagnostics::WriteDiagnosticReport();
  g_settings.diagnosticsOutputPath = savedPath;
  g_wm.lifecycle.dirtyWindows.clear();
  for (const auto& entry : workspace.Records()) Reconcile::ForgetManagedWindow(entry.first);

  search = FindFirstFileW((directory + L"\\*.txt").c_str(), &found);
  if (search == INVALID_HANDLE_VALUE) { std::fprintf(stderr, "FAILED: diagnostic report not written\n"); std::exit(1); }
  FindClose(search);
  const std::wstring file = directory + L"\\" + found.cFileName;
  HANDLE handle = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
  std::string bytes(GetFileSize(handle, nullptr), '\0');
  DWORD read = 0;
  ReadFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr);
  CloseHandle(handle);
  DeleteFileW(file.c_str());

  // The report names the connected monitors. Any model counts as the one the
  // digest was recorded with.
  constexpr std::string_view kBeforeModel = "\\\\?\\DISPLAY#";
  constexpr std::string_view kRecordedModel = "LEN8AD7";
  for (size_t at = bytes.find(kBeforeModel); at != std::string::npos; at = bytes.find(kBeforeModel, at)) {
    at += kBeforeModel.size();
    const size_t end = bytes.find('#', at);
    if (end != std::string::npos) bytes.replace(at, end - at, kRecordedModel);
  }

  uint64_t digest = 1469598103934665603ull;
  size_t lines = 0;
  bool inRun = false;
  char previous = 0;
  for (char ch : bytes) {
    // Column padding depends on number widths; treat any run of spaces as one.
    if (ch == ' ' && previous == ' ') continue;
    previous = ch;
    const bool maskable = std::isxdigit(static_cast<unsigned char>(ch)) != 0;
    if (ch == '\n') ++lines;
    // Mask runs containing a digit: words like "Dead" survive, numbers/hex do not.
    if (maskable && (std::isdigit(static_cast<unsigned char>(ch)) || inRun)) {
      if (!inRun) { digest ^= '#'; digest *= 1099511628211ull; }
      inRun = true;
      continue;
    }
    inRun = false;
    digest ^= static_cast<unsigned char>(ch);
    digest *= 1099511628211ull;
  }
  // Includes the adaptive split settings measured from saved dividers, and the
  // recent events of the test before it (RunConformanceLocationTests), and
  // the border colors line ("off" here), and the auto-hidden taskbar line ("off"),
  // and the two drag lines only swap has.
  // Intentional report format changes must update this value.
  if (digest != 0xd904f8acae474f1dull) {
    std::fprintf(stderr, "FAILED: diagnostic report shape changed (%016llx)\n", static_cast<unsigned long long>(digest));
    std::exit(1);
  }
  std::printf("Diagnostic report shape digest %016llx over %zu lines.\n",
              static_cast<unsigned long long>(digest), lines);
}

static void RunDiscoveryResultTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  using Reconcile::WorkspaceDiscoveryStatus;
  TestWindowDesktops windows;
  TestManager manager;
  GUID current{17}, previous{23};
  windows.desktop = current; manager.desktop.id = current;
  g_vd.initialized = true;
  g_vd.desktopManager = &windows; g_vd.managerInternal = &manager;
  g_wm.managementMode = ManagementMode::Manual;
  g_wm.desktop.reconciled = current;
  g_wm.desktop.state = ReconciledDesktopState::Settled;
  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  DesktopMonitorKey key;
  check(DesktopMonitorKey::FromHMonitor(current, monitor, &key), "resolve live monitor");
  Workspace empty; empty.SetLayout(TileLayout::Dwindle);
  g_workspaces.Save(key, empty);
  std::vector<DesktopMonitorKey>& due = g_wm.lifecycle.arrangeDue;  // Ownership repairs mark what they change.
  due.clear();
  auto result = Reconcile::DiscoverWorkspaceWindows(nullptr, current, {});
  check(result.status == WorkspaceDiscoveryStatus::Unavailable, "invalid monitor is Unavailable");
  check(!result.key.monitor && due.empty(), "Unavailable has no resolved key or ownership changes");
  result = Reconcile::DiscoverWorkspaceWindows(monitor, current, {});
  check(result.status == WorkspaceDiscoveryStatus::Unchanged, "existing empty workspace is Unchanged");
  check(Model::DesktopMonitorKeyEqual{}(result.key, key), "Unchanged returns the resolved key");
  check(due.empty(), "Unchanged reports no incidental ownership changes");
  DesktopMonitorKey oldKey = key; oldKey.desktopId = previous;
  HWND phantom = reinterpret_cast<HWND>(0x70000001);
  Workspace old;
  WindowRecord record; record.hwnd = phantom; record.pid = 100;
  old.AdmitTiled(record); g_workspaces.Save(oldKey, old);
  const auto saves = Diagnostics::g_runtime.counters.workspaceSaves;
  result = Reconcile::DiscoverWorkspaceWindows(monitor, current, {phantom});
  check(result.status == WorkspaceDiscoveryStatus::Saved, "verified Manual departure saves requested workspace");
  check(due.size() == 1 && Model::DesktopMonitorKeyEqual{}(due.front(), oldKey),
        "the repaired source is due to be arranged");
  due.clear();
  check(!g_workspaces.IsTracked(phantom), "Manual policy still forgets cross-desktop membership");
  check(Diagnostics::g_runtime.counters.workspaceSaves == saves + 2, "exact source and requested workspace saves");
  manager.desktop.id = previous;
  result = Reconcile::DiscoverWorkspaceWindows(monitor, current, {});
  check(result.status == WorkspaceDiscoveryStatus::DesktopChanged, "stale snapshot is DesktopChanged");
  check(Model::DesktopMonitorKeyEqual{}(result.key, key), "DesktopChanged retains requested key");
  check(due.empty(), "stale snapshot makes no ownership repairs");
  check(g_wm.timers.lifecycle != 0 && g_wm.desktop.state == ReconciledDesktopState::TransitionPending,
        "DesktopChanged retains deferred retry effects");
  KillTimer(nullptr, g_wm.timers.lifecycle); g_wm.timers.lifecycle = 0;
  g_vd.desktopManager = nullptr; g_vd.managerInternal = nullptr; g_vd.initialized = false;
  std::printf("Passed %u discovery result contract checks.\n", checks);
}

// Local COM references must be released exactly once on every path, and an
// out-parameter slot must not leak a reference it already holds.
static void RunComRefOwnershipTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  struct CountingObject final : IUnknown {
    unsigned releases = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { ++releases; return 0; }
  };
  using Platform::VirtualDesktop::ComRef;
  CountingObject first, second;
  {
    ComRef<IUnknown> ref;
    *ref.Put() = &first;
    *ref.Put() = &second;
    check(first.releases == 1, "Put releases the previously held reference");
    ComRef<IUnknown> moved = std::move(ref);
    check(!ref && moved.Get() == &second, "move transfers ownership");
  }
  check(second.releases == 1, "scope exit releases the moved reference once");
  {
    ComRef<IUnknown> ref;
    *ref.Put() = &first;
    ref.Reset();
    ref.Reset();
  }
  check(first.releases == 2, "Reset releases once and leaves nothing for scope exit");
  std::printf("Passed %u COM reference ownership checks.\n", checks);
}

// A worker that doesn't stop in time must not leave MultiWM stopped: the
// restart waits for it to exit, and an uninit in between cancels the restart.
// The worker is a test-owned thread that ignores WM_QUIT until released, so no
// hotkeys, tray icon or hooks are involved.
namespace DeferredRestartFixture {
HANDLE g_release = nullptr;
HANDLE g_finished = nullptr;
LONG g_finishCalls = 0;

DWORD WINAPI StuckWorker(LPVOID ready) {
  MSG msg{};
  PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);  // A queue, so WM_QUIT posts.
  SetEvent(static_cast<HANDLE>(ready));
  WaitForSingleObject(g_release, INFINITE);
  return 0;
}

void Finish() {
  InterlockedIncrement(&g_finishCalls);
  SetEvent(g_finished);
}

// Installs a stuck worker as the WM thread, as StartHotkeyThread would.
void StartStuckWorker() {
  ResetEvent(g_release);
  HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  DWORD id = 0;
  g_wm.thread = CreateThread(nullptr, 0, StuckWorker, ready, 0, &id);
  WaitForSingleObject(ready, INFINITE);
  CloseHandle(ready);
  g_wm.threadId.store(id, std::memory_order_release);
}
}  // namespace DeferredRestartFixture

static void RunDeferredRestartTests() {
  using namespace DeferredRestartFixture;
  using namespace RuntimeLifecycle;
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  check(!g_wm.thread, "no WM worker is running in the tests");
  const DWORD savedTimeout = g_stopTimeoutMs;
  g_stopTimeoutMs = 20;
  g_release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  g_finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);

  // A reload that times out finishes once the worker exits.
  StartStuckWorker();
  {
    const std::scoped_lock lock(g_lifecycle.mutex);
    check(!StopHotkeyThread(), "a stuck worker times out");
    check(DeferUntilWorkerExits(Finish), "the restart waits for the worker");
    check(!DeferUntilWorkerExits(Finish), "only one restart waits at a time");
  }
  check(g_finishCalls == 0, "nothing restarts while the worker is alive");
  SetEvent(g_release);
  check(WaitForSingleObject(g_finished, 5000) == WAIT_OBJECT_0, "the restart runs once the worker exits");
  {
    const std::scoped_lock lock(g_lifecycle.mutex);  // The callback has returned.
    check(g_finishCalls == 1 && !g_wm.thread && !g_lifecycle.deferredWait,
          "the restart joined the old worker and ran once");
  }

  // Uninit cancels a waiting restart: nothing starts after the worker exits.
  StartStuckWorker();
  {
    const std::scoped_lock lock(g_lifecycle.mutex);
    check(!StopHotkeyThread() && DeferUntilWorkerExits(Finish), "a second restart waits");
  }
  CancelDeferredRestart();
  check(!g_lifecycle.deferredWait, "cancelling drops the waiting restart");
  SetEvent(g_release);
  check(WaitForSingleObject(g_wm.thread, 5000) == WAIT_OBJECT_0, "the second worker exits");
  check(WaitForSingleObject(g_finished, 0) == WAIT_OBJECT_0 && g_finishCalls == 1,
        "a cancelled restart never runs");
  check(StopHotkeyThread() && !g_wm.thread, "uninit then joins the exited worker");

  CloseHandle(g_release);
  CloseHandle(g_finished);
  g_stopTimeoutMs = savedTimeout;
  std::printf("Passed %u deferred restart checks.\n", checks);
}

// A setting problem whose text doesn't fit the toast line is cut off, never
// dropped, and a quoted user value is shortened so the reason stays visible.
// Border colors: how settings read, how colors are chosen, and the writes DWM
// receives when focus changes, apps answer, or MultiWM gives borders back.
// RefreshAll with colors on would recolor every window on the test desktop.
static void RunWindowBorderTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  using Configuration::ParseColorSetting;
  check(ParseColorSetting(L"#0078D4") == RGB(0x00, 0x78, 0xD4) && ParseColorSetting(L"0078d4") == RGB(0x00, 0x78, 0xD4),
        "a color reads as #RRGGBB, the # optional, in either case");
  check(!ParseColorSetting(L"") && !ParseColorSetting(L"#0078D") && !ParseColorSetting(L"#GG78D4") &&
            !ParseColorSetting(L"#0078D40"),
        "anything else isn't a color");

  // The derived color turns the hue 60 degrees and keeps the lightness.
  constexpr double kPi = 3.14159265358979323846;
  auto hueOf = [](const WindowBorders::Oklab& lab) { return std::atan2(lab.b, lab.a); };
  auto degrees = [&](const WindowBorders::Oklab& lab) { return std::fmod(hueOf(lab) * 180 / kPi + 360, 360); };
  for (const COLORREF accent : {RGB(0x00, 0x78, 0xD4), RGB(0x10, 0x7C, 0x10), RGB(0xFF, 0xB9, 0x00),
                                RGB(0x88, 0x17, 0x98), RGB(0x00, 0x99, 0xBC)}) {
    const WindowBorders::Oklab from = WindowBorders::ToOklab(accent);
    const WindowBorders::Oklab to = WindowBorders::ToOklab(WindowBorders::DerivePinnedColor(accent));
    check(std::fabs(std::remainder(hueOf(to) - hueOf(from) - kPi / 3, 2 * kPi)) < 0.1,
          "the pinned color turns the focused color's hue 60 degrees");
    check(std::fabs(to.l - from.l) < 0.02, "and keeps its lightness");
    check(std::hypot(to.a, to.b) > 0.03, "and is no grey");
  }
  // Red turns to a mustard, which is lightened, as Material lightens a dark
  // yellow-green.
  const WindowBorders::Oklab mustard = WindowBorders::ToOklab(WindowBorders::DerivePinnedColor(RGB(0xE8, 0x11, 0x23)));
  check(degrees(mustard) > 85 && degrees(mustard) < 115 && mustard.l > 0.73,
        "a red focused color gives a light yellow, not a mustard");
  // No focused color gives a disliked one: every hue, at three lightnesses.
  bool anyDisliked = false;
  for (int step = 0; step < 72; ++step) {
    const double hue = step * 5 * kPi / 180;
    for (const double lightness : {0.45, 0.6, 0.7}) {
      const WindowBorders::Oklab seed{lightness, 0.1 * std::cos(hue), 0.1 * std::sin(hue)};
      std::array<double, 3> linear = WindowBorders::ToLinearRgb(seed);
      auto channel = [](double v) {
        v = std::clamp(v, 0.0, 1.0);
        return static_cast<BYTE>(std::lround(255 * (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055)));
      };
      const WindowBorders::Oklab to = WindowBorders::ToOklab(
          WindowBorders::DerivePinnedColor(RGB(channel(linear[0]), channel(linear[1]), channel(linear[2]))));
      // Rounding to 8-bit channels moves a color a little, so half a degree
      // at the range's edges and a little lightness are allowed.
      const double turned = degrees(to);
      anyDisliked |= turned > 85.5 && turned < 114.5 &&
                     WindowBorders::IsDislikedColor(to.l + 0.005, std::hypot(to.a, to.b), turned);
    }
  }
  check(!anyDisliked, "no focused color gives a dark yellow-green");
  for (const COLORREF grey : {RGB(0x80, 0x80, 0x80), RGB(0xFF, 0xFF, 0xFF), RGB(0x00, 0x00, 0x00)}) {
    const WindowBorders::Oklab to = WindowBorders::ToOklab(WindowBorders::DerivePinnedColor(grey));
    check(std::hypot(to.a, to.b) > 0.05 && std::fabs(hueOf(to) - 70.0 * kPi / 180.0) < 0.1,
          "a grey focused color gives an amber pinned color");
  }

  const COLORREF focusedColor = RGB(1, 2, 3), pinnedColor = RGB(4, 5, 6), unfocusedColor = RGB(7, 8, 9);
  check(WindowBorders::ChooseColor(true, true, focusedColor, pinnedColor, unfocusedColor) == pinnedColor &&
            WindowBorders::ChooseColor(true, false, focusedColor, pinnedColor, unfocusedColor) == pinnedColor,
        "a pinned window shows the pinned color, focused or not");
  check(WindowBorders::ChooseColor(false, true, focusedColor, pinnedColor, unfocusedColor) == focusedColor,
        "the focused window shows the focused color");
  check(WindowBorders::ChooseColor(false, false, focusedColor, pinnedColor, unfocusedColor) == unfocusedColor,
        "any other window shows the unfocused color");

  // A cloaked window, so the desktop running the tests doesn't change.
  const HWND window = CreateWindowExW(0, L"STATIC", L"MultiWM border color test", WS_OVERLAPPEDWINDOW, 100, 100, 400,
                                      300, nullptr, nullptr, nullptr, nullptr);
  BOOL cloak = TRUE;
  DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak));
  ShowWindow(window, SW_SHOWNOACTIVATE);
  const HWND tool = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 100, 100, 400, 300, nullptr,
                                    nullptr, nullptr, nullptr);
  DwmSetWindowAttribute(tool, DWMWA_CLOAK, &cloak, sizeof(cloak));
  ShowWindow(tool, SW_SHOWNOACTIVATE);
  const HWND popup = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 100, 100, 400, 300, nullptr, nullptr, nullptr, nullptr);
  check(WindowBorders::HasColorableBorder(window) && WindowBorders::HasColorableBorder(tool) &&
            !WindowBorders::HasColorableBorder(popup),
        "app and tool windows have a border to color, as the accent-border mod picks them; a bare popup doesn't");

  const auto savedBorders = g_wm.borders;
  const bool savedEnabled = g_settings.borderColorsEnabled;
  g_settings.borderColorsEnabled = true;
  auto snapshot = std::make_unique<CompanionAbi::SnapshotBody>();
  CompanionSnapshot::BuildBody(GUID{}, snapshot.get());
  check(snapshot->flags & CompanionAbi::kFlagBorderColors, "the snapshot advertises enabled border colors");
  g_wm.borders.focusedColor = focusedColor;
  g_wm.borders.pinnedColor = pinnedColor;
  g_wm.borders.unfocusedColor = unfocusedColor;
  using BorderWrite = std::pair<HWND, COLORREF>;
  static std::vector<BorderWrite> borderWrites;
  const auto savedDwmSetter = WindowBorders::g_setWindowAttribute;
  WindowBorders::g_setWindowAttribute = [](HWND hwnd, DWORD attribute, LPCVOID value, DWORD size) -> HRESULT {
    if (attribute == DWMWA_BORDER_COLOR && size == sizeof(COLORREF)) {
      borderWrites.emplace_back(hwnd, *static_cast<const COLORREF*>(value));
    }
    return DwmSetWindowAttribute(hwnd, attribute, value, size);
  };
  auto takeWrites = [] { return std::exchange(borderWrites, {}); };
  using namespace std::chrono_literals;
  static std::chrono::steady_clock::time_point now{};
  const auto savedBorderClock = WindowBorders::g_borderClock;
  WindowBorders::g_borderClock = [] { return now; };

  // The test windows are this thread's, so each WM_NULL is answered at once and
  // its answer is posted here, where the WM thread's loop would take it.
  auto takeAnswers = [] {
    std::vector<MSG> answers;
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, WM_APP_BORDER_ANSWERED, WM_APP_BORDER_ANSWERED, PM_REMOVE)) {
      answers.push_back(msg);
    }
    return answers;
  };
  auto answeredBy = [](const std::vector<MSG>& answers, HWND hwnd, WPARAM asksLeft) {
    return std::ranges::count_if(answers, [&](const MSG& answer) {
             return reinterpret_cast<HWND>(answer.lParam) == hwnd && answer.wParam == asksLeft;
           }) == 1;
  };
  auto noRewriteDue = [] {
    return std::ranges::none_of(g_wm.windows, [](const auto& entry) { return entry.second.borderRewriteDue.has_value(); });
  };
  // The window in front, as the checks below choose it.
  static HWND inFront = nullptr;
  const auto savedForegroundReader = Platform::Windows::g_foregroundWindow;
  Platform::Windows::g_foregroundWindow = [] { return inFront; };
  // No WM thread, so the test windows aren't MultiWM's own unless a check says so.
  const DWORD savedWmThread = g_wm.threadId.exchange(0);
  takeAnswers();
  WindowBorders::FollowFocus(window);
  check(takeWrites() == std::vector<BorderWrite>{{window, focusedColor}}, "DWM gets the focused color");
  takeAnswers();
  WindowBorders::FollowFocus(tool);
  check(takeWrites() == std::vector<BorderWrite>{{window, unfocusedColor}, {tool, focusedColor}},
        "DWM gets the unfocused color for the old window and the focused color for the tool window");
  std::vector<MSG> answers = takeAnswers();
  check(answers.size() == 2 && answeredBy(answers, window, 1) && answeredBy(answers, tool, 1),
        "both windows are asked to answer, with a second ask left");
  for (const MSG& answer : answers) WindowBorders::RewriteAnswered(reinterpret_cast<HWND>(answer.lParam), answer.wParam);
  const auto firstRewrites = takeWrites();
  check(firstRewrites.size() == 2 &&
            std::ranges::count(firstRewrites, BorderWrite{window, unfocusedColor}) == 1 &&
            std::ranges::count(firstRewrites, BorderWrite{tool, focusedColor}) == 1,
        "the first answers write each window's current color");
  check(!g_wm.timers.borders && noRewriteDue(), "the first answers leave the border timer idle");
  answers = takeAnswers();
  check(answers.size() == 2 && answeredBy(answers, window, 0) && answeredBy(answers, tool, 0),
        "and asks each window once more");
  WindowBorders::RewriteAnswered(window, 0);
  const UINT_PTR borderTimer = g_wm.timers.borders;
  check(borderTimer && g_wm.Window(window).borderRewriteDue,
        "the last answer arms a timer for the final border rewrite");
  now += 45ms;
  WindowBorders::RewriteAnswered(tool, 0);
  check(takeWrites() == std::vector<BorderWrite>{{window, unfocusedColor}, {tool, focusedColor}},
        "the last answers also write each window's current color immediately");
  check(g_wm.timers.borders == borderTimer, "a later answer keeps the earlier window's timer");
  check(takeAnswers().empty(), "the second answer is the last");
  now += 5ms;
  check(RuntimeLifecycle::DispatchActorTimer(borderTimer) &&
            takeWrites() == std::vector<BorderWrite>{{window, unfocusedColor}} && g_wm.timers.borders,
        "the first deadline rewrites only the first window and rearms the timer");
  now += 5ms;
  const COLORREF appColor = RGB(255, 0, 255);
  check(SUCCEEDED(DwmSetWindowAttribute(tool, DWMWA_BORDER_COLOR, &appColor, sizeof(appColor))),
        "the tool window can overwrite its color after the first deadline");
  now += 39ms;
  check(RuntimeLifecycle::DispatchActorTimer(g_wm.timers.borders) && takeWrites().empty() && g_wm.timers.borders,
        "an early wakeup writes nothing and leaves the later window scheduled");
  now += 1ms;
  check(RuntimeLifecycle::DispatchActorTimer(g_wm.timers.borders) &&
            takeWrites() == std::vector<BorderWrite>{{tool, focusedColor}} &&
            noRewriteDue() && !g_wm.timers.borders,
        "the later deadline restores the tool window's color and clears the timer");

  if (GetEnvironmentVariableW(L"MULTIWM_TEST_VISIBLE_BORDER", nullptr, 0)) {
    // The opt-in check briefly shows this fixture so DWM's actual pixels can
    // be checked. DwmGetWindowAttribute cannot read back DWMWA_BORDER_COLOR.
    const auto previousDpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HDC screen = GetDC(nullptr);
    check(screen && GetPixel(screen, 0, 0) != CLR_INVALID,
          "the visible border check needs an active desktop with readable screen pixels");
    const COLORREF visibleColor = RGB(0, 255, 0);
    g_wm.borders.focusedColor = visibleColor;
    WindowBorders::FollowFocus(window);
    takeAnswers();
    WindowBorders::RewriteAnswered(window, 0);
    BOOL uncloaked = FALSE;
    check(SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE) &&
              SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &uncloaked, sizeof(uncloaked))),
          "show the border test window without activating it");
    UpdateWindow(window);

    RECT frame{};
    check(SUCCEEDED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))),
          "find the visible border");
    auto showsColor = [&](COLORREF expected) {
      const LONG middleX = frame.left + (frame.right - frame.left) / 2;
      const LONG middleY = frame.top + (frame.bottom - frame.top) / 2;
      for (int draw = 0; draw < 5 && SUCCEEDED(DwmFlush()); ++draw) {
        for (LONG offset = -2; offset <= 3; ++offset) {
          if (GetPixel(screen, middleX, frame.top + offset) == expected ||
              GetPixel(screen, frame.left + offset, middleY) == expected) return true;
        }
      }
      return false;
    };
    check(showsColor(visibleColor), "DWM draws MultiWM's focused border color");
    check(SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_BORDER_COLOR, &appColor, sizeof(appColor))) &&
              showsColor(appColor),
          "DWM draws the app's competing border color");
    now += 50ms;
    check(RuntimeLifecycle::DispatchActorTimer(g_wm.timers.borders) && showsColor(visibleColor),
          "DWM draws MultiWM's border color again after the final rewrite");
    check(SUCCEEDED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak))),
          "cloak the test window again");
    ReleaseDC(nullptr, screen);
    SetThreadDpiAwarenessContext(previousDpi);
    g_wm.borders.focusedColor = focusedColor;
    takeWrites();
  }

  {
    const bool savedWatchFocus = std::exchange(g_settings.windowRulesWatchFocus, true);
    const auto savedMode = std::exchange(g_wm.managementMode, ManagementMode::Manual);
    const HWND savedFront = std::exchange(g_wm.front, nullptr);
    const HWND savedPendingFocus = std::exchange(g_wm.ruleRuns.pendingFocus, nullptr);
    MSG winEvent{};
    winEvent.message = WM_APP_FOREGROUND_CHANGED;
    winEvent.wParam = reinterpret_cast<WPARAM>(tool);
    inFront = window;
    takeAnswers();
    check(RuntimeLifecycle::DispatchWmThreadMessage(winEvent) == WmMessageDisposition::Handled &&
              g_wm.front == window && g_wm.borders.focused == window && g_wm.ruleRuns.pendingFocus == window,
          "a late WinEvent uses the same live window for borders and focus rules");
    takeAnswers();
    const UINT_PTR focusTimer = g_wm.timers.foreground;

    const UINT shellHookMessage = RegisterWindowMessageW(L"SHELLHOOK");
    const UINT savedShellHookMessage = std::exchange(TrayUi::g_session.shellHookMessage, shellHookMessage);
    g_wm.threadId.store(GetCurrentThreadId());
    TrayUi::TrayWindowProc(nullptr, shellHookMessage, HSHELL_WINDOWCREATED, reinterpret_cast<LPARAM>(tool));
    MSG shell{};
    check(!PeekMessageW(&shell, nullptr, WM_APP_SHELL_FOREGROUND_CHANGED, WM_APP_SHELL_FOREGROUND_CHANGED, PM_REMOVE),
          "a shell window-created notification does not request a foreground check");
    TrayUi::TrayWindowProc(nullptr, shellHookMessage, HSHELL_RUDEAPPACTIVATED, reinterpret_cast<LPARAM>(tool));
    check(shellHookMessage &&
              PeekMessageW(&shell, nullptr, WM_APP_SHELL_FOREGROUND_CHANGED, WM_APP_SHELL_FOREGROUND_CHANGED, PM_REMOVE) &&
              shell.wParam == HSHELL_RUDEAPPACTIVATED && reinterpret_cast<HWND>(shell.lParam) == tool,
          "shell activation posts its source and window to the WM thread");
    TrayUi::g_session.shellHookMessage = savedShellHookMessage;
    g_wm.threadId.store(0);

    inFront = nullptr;  // Windows can report no window during a handoff.
    check(RuntimeLifecycle::DispatchWmThreadMessage(shell) == WmMessageDisposition::Handled &&
              g_wm.front == window && focusTimer && g_wm.timers.foreground == focusTimer,
          "overlapping shell and WinEvent signals share one timer and keep the last confirmed window");
    inFront = tool;
    check(RuntimeLifecycle::DispatchActorTimer(focusTimer) && !g_wm.timers.foreground &&
              g_wm.front == tool && g_wm.borders.focused == tool && g_wm.ruleRuns.pendingFocus == tool,
          "the delayed foreground check updates every consumer without another activation event");
    check(takeAnswers().size() == 2, "a settled focus change asks both windows to answer again");

    g_wm.ruleRuns.pendingFocus = nullptr;
    MSG gone{};
    gone.message = WM_APP_FOCUSED_WINDOW_GONE;
    check(RuntimeLifecycle::DispatchWmThreadMessage(gone) == WmMessageDisposition::Handled &&
              g_wm.front == tool && !g_wm.ruleRuns.pendingFocus,
          "a window still in front after minimize runs no On Focus rules again");
    inFront = nullptr;
    check(RuntimeLifecycle::DispatchActorTimer(g_wm.timers.foreground) &&
              !g_wm.front && !g_wm.borders.focused && !g_wm.ruleRuns.pendingFocus,
          "when Windows leaves no foreground window, the delayed check clears focus");
    g_settings.windowRulesWatchFocus = savedWatchFocus;
    g_wm.managementMode = savedMode;
    g_wm.front = savedFront;
    g_wm.ruleRuns.pendingFocus = savedPendingFocus;
    takeAnswers();
  }

  WindowBorders::FollowFocus(window);
  takeWrites();
  g_settings.borderColorsEnabled = false;
  CompanionSnapshot::BuildBody(GUID{}, snapshot.get());
  check(!(snapshot->flags & CompanionAbi::kFlagBorderColors), "the snapshot clears the flag when border colors are off");
  WindowBorders::FollowFocus(tool);
  check(takeWrites().empty(), "with colors off, focus changes color nothing");
  WindowBorders::RefreshAll();
  const auto resets = takeWrites();
  check(resets.size() == 2 && std::ranges::count(resets, BorderWrite{window, DWMWA_COLOR_DEFAULT}) == 1 &&
            std::ranges::count(resets, BorderWrite{tool, DWMWA_COLOR_DEFAULT}) == 1,
        "turning colors off resets each colored window's DWM border");
  // A hung app's ghost in front: its window, not the ghost, is the focused one.
  {
    Platform::Windows::GhostApi& api = Platform::Windows::Ghosts();
    const Platform::Windows::GhostApi savedApi = api;
    api = {TestGhostFromHung, TestHungFromGhost};
    const HWND savedHung = std::exchange(g_testHung, window);
    const HWND savedGhost = std::exchange(g_testGhost, tool);
    RuntimeLifecycle::FollowForeground(tool, false);
    WindowBorders::RefreshAll();
    check(g_wm.borders.focused == window, "with a ghost in front, a refresh takes its hung window as focused");
    g_wm.threadId.store(GetCurrentThreadId());  // The test windows count as MultiWM's own.
    RuntimeLifecycle::FollowForeground(tool, false);
    WindowBorders::RefreshAll();
    check(!g_wm.borders.focused, "with MultiWM's own window in front, a refresh takes no window as focused");
    g_wm.threadId.store(0);
    g_testHung = savedHung;
    g_testGhost = savedGhost;
    api = savedApi;
  }

  g_settings.borderColorsEnabled = true;
  WindowBorders::FollowFocus(window);
  takeWrites();
  WindowBorders::RestoreAll();
  check(takeWrites() == std::vector<BorderWrite>{{window, DWMWA_COLOR_DEFAULT}},
        "unloading resets the color of the window MultiWM colored");

  WindowBorders::RewriteAnswered(window, 0);
  const UINT_PTR timerBeforeReset = g_wm.timers.borders;
  g_wm.ResetSession();
  check(timerBeforeReset && !g_wm.timers.borders && noRewriteDue() &&
            !KillTimer(nullptr, timerBeforeReset),
        "reset drops the pending border rewrites and cancels their timer");
  WindowBorders::RestoreAll();
  takeWrites();
  WindowBorders::g_setWindowAttribute = savedDwmSetter;
  WindowBorders::g_borderClock = savedBorderClock;
  Platform::Windows::g_foregroundWindow = savedForegroundReader;
  g_wm.threadId.store(savedWmThread);
  g_settings.borderColorsEnabled = savedEnabled;
  g_wm.borders = savedBorders;
  takeAnswers();
  DestroyWindow(popup);
  DestroyWindow(tool);
  DestroyWindow(window);
  std::printf("Passed %u window border checks.\n", checks);
}

static void RunSettingProblemTextTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  const auto saved = g_settings.problems;
  g_settings.problems.clear();
  const std::wstring longValue(400, L'x');
  Configuration::NoteSettingProblem(L"%ls", longValue.c_str());
  check(g_settings.problems.size() == 1 && g_settings.problems.back().size() == 159,
        "a problem longer than the line is cut off, not dropped");
  const std::wstring quoted = Configuration::ShortenedSettingValue(longValue.c_str());
  check(quoted.size() == 24 && quoted.back() == L'…', "a long value is shortened with an ellipsis");
  check(Configuration::ShortenedSettingValue(L"ctrl+q") == L"ctrl+q", "a short value is quoted whole");
  Configuration::NoteSettingProblem(L"%ls hotkey off: \"%ls\" isn't a key", L"Float Focused Window", quoted.c_str());
  check(g_settings.problems.back().ends_with(L"isn't a key"), "the reason survives a long value");
  g_settings.problems = saved;
  std::printf("Passed %u setting problem text checks.\n", checks);
}

// The companion section is read in every process, elevated ones included, so a
// Low-integrity process of the same user must be able to read it but never
// write it or change its DACL, also when MultiWM reopens a section an older
// build created with a Low label. Uses a test-owned name, never the live one.
static void RunCompanionObjectSecurityTests() {
  unsigned checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  const std::wstring name = L"Local\\MultiWM.Tests.CompanionSecurity." + std::to_wstring(GetCurrentProcessId());
  auto createWith = [&](const wchar_t* sddl) {
    return CompanionSnapshot::CreateNamedObject(sddl, [&](SECURITY_ATTRIBUTES* attributes) {
      return CreateFileMappingW(INVALID_HANDLE_VALUE, attributes, PAGE_READWRITE, 0, 4096, name.c_str());
    });
  };
  // What a Low-integrity token of this user can open the section with.
  struct LowAccess { bool read = false; bool write = false; bool writeDac = false; };
  auto probeAsLow = [&] {
    LowAccess access;
    HANDLE self = nullptr;
    HANDLE low = nullptr;
    PSID lowSid = nullptr;
    check(OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY, &self) &&
              DuplicateTokenEx(self, TOKEN_ALL_ACCESS, nullptr, SecurityImpersonation, TokenImpersonation, &low) &&
              ConvertStringSidToSidW(L"S-1-16-4096", &lowSid),
          "make a Low-integrity token");
    TOKEN_MANDATORY_LABEL label{{lowSid, SE_GROUP_INTEGRITY}};
    check(SetTokenInformation(low, TokenIntegrityLevel, &label, sizeof(label) + GetLengthSid(lowSid)) &&
              ImpersonateLoggedOnUser(low),
          "impersonate the Low-integrity token");
    for (auto [rights, result] : {std::pair{DWORD{FILE_MAP_READ}, &access.read},
                                  std::pair{DWORD{FILE_MAP_WRITE}, &access.write},
                                  std::pair{DWORD{WRITE_DAC}, &access.writeDac}}) {
      if (HANDLE opened = OpenFileMappingW(rights, FALSE, name.c_str())) {
        *result = true;
        CloseHandle(opened);
      }
    }
    RevertToSelf();
    LocalFree(lowSid);
    CloseHandle(low);
    CloseHandle(self);
    return access;
  };

  HANDLE fresh = createWith(CompanionAbi::kSectionSddl);
  check(fresh != nullptr, "create the section");
  LowAccess access = probeAsLow();
  check(access.read, "Low-integrity readers can read a new section");
  check(!access.write && !access.writeDac, "Low-integrity processes can't write or re-permission a new section");
  CloseHandle(fresh);

  // An older build's descriptor, still held open by a reader.
  constexpr wchar_t kLowLabeledSddl[] =
      L"D:(A;;GA;;;OW)(A;;GA;;;SY)(A;;0x0005;;;WD)(A;;0x0005;;;AC)S:(ML;;NW;;;LW)";
  HANDLE older = createWith(kLowLabeledSddl);
  check(older != nullptr && probeAsLow().write, "the old Low label let Low-integrity processes write");
  HANDLE reopened = createWith(CompanionAbi::kSectionSddl);
  check(reopened != nullptr && GetLastError() == ERROR_ALREADY_EXISTS, "reopen the existing section");
  access = probeAsLow();
  check(access.read, "Low-integrity readers can still read a reopened section");
  check(!access.write && !access.writeDac, "reopening removes the old label's write access");
  CloseHandle(reopened);
  CloseHandle(older);

  // Only a whole, committed, writable section takes the header. A reserved
  // section maps writable but would fault on the first write.
  auto viewIsWritable = [&](DWORD protect, DWORD size) {
    const std::wstring sectionName = name + L".Usable";
    HANDLE section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, protect, 0, size, sectionName.c_str());
    check(section != nullptr, "create a section to map");
    void* view = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0);
    const bool writable = CompanionSnapshot::IsWritableSnapshotView(view);
    if (view) UnmapViewOfFile(view);
    CloseHandle(section);
    return writable;
  };
  constexpr DWORD kSnapshotSize = sizeof(CompanionAbi::SnapshotSection);
  check(viewIsWritable(PAGE_READWRITE, kSnapshotSize), "a committed section takes the header");
  check(!viewIsWritable(PAGE_READWRITE | SEC_RESERVE, kSnapshotSize), "a reserved section is refused");
  check(!viewIsWritable(PAGE_READWRITE, 4096), "a smaller section is refused");
  std::printf("Passed %u companion object security checks.\n", checks);
}

// Exercise the publisher's real border cache across native state transitions.
// A private desktop keeps the shown test window away from live window managers.
static void RunFrameMarginCacheTests() {
  wchar_t desktopName[80];
  swprintf(desktopName, ARRAYSIZE(desktopName), L"MultiWMFrameCacheTests_%lu", GetCurrentProcessId());
  HDESK desktop = CreateDesktopW(desktopName, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  if (!desktop) std::exit(1);
  HANDLE worker = CreateThread(nullptr, 0, [](void* parameter) -> DWORD {
    int checks = 0;
    auto check = [&](bool passed, const char* message) {
      if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
      ++checks;
    };
    check(SetThreadDesktop(static_cast<HDESK>(parameter)), "select border-cache test desktop");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"MultiWM border cache test", WS_OVERLAPPEDWINDOW,
                                  100, 100, 600, 400, nullptr, nullptr, nullptr, nullptr);
    check(hwnd != nullptr, "create border-cache test window");
    BOOL cloak = TRUE;
    check(SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak))), "cloak border-cache test window");
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    WindowRecord record;
    record.hwnd = hwnd;
    record.pid = GetCurrentProcessId();
    Workspace workspace;
    check(workspace.AdmitTiled(record), "admit border-cache test window");
    const UINT dpi = GetDpiForWindow(hwnd);
    CompanionSnapshot::RememberFrameMargins(workspace, dpi);
    check(CompanionSnapshot::g_publisher.frameMargins.contains(hwnd), "measure visible restored borders");
    const auto measured = CompanionSnapshot::g_publisher.frameMargins.at(hwnd);

    for (int command : {SW_HIDE, SW_SHOWMINNOACTIVE, SW_HIDE, SW_SHOWMAXIMIZED, SW_HIDE, SW_SHOWNOACTIVATE}) {
      ShowWindow(hwnd, command);
      CompanionSnapshot::RememberFrameMargins(workspace, dpi);
      const auto hint = CompanionSnapshot::MakeTrackedWindowHint(record, GUID{0xC001}, RECT{0, 0, 1920, 1080});
      const auto cached = CompanionSnapshot::g_publisher.frameMargins.find(hwnd);
      check(cached != CompanionSnapshot::g_publisher.frameMargins.end() &&
                cached->second.style == measured.style && EqualRect(&cached->second.margins, &measured.margins),
            "show-state transitions retain the restored measurement without remeasuring");
      check(hint.marginsDpi == dpi && EqualRect(&hint.frameMargins, &measured.margins),
            "hidden, minimized and maximized windows publish restored borders");
    }
    for (bool topmost : {true, false}) {
      check(SetWindowPos(hwnd, topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE), "change stacking order");
      EnableWindow(hwnd, !topmost);
      RECT windowRect{}, frame{};
      GetWindowRect(hwnd, &windowRect);
      check(SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))),
            "read borders after stacking and enabled-state changes");
      const RECT margins{frame.left - windowRect.left, frame.top - windowRect.top,
                         windowRect.right - frame.right, windowRect.bottom - frame.bottom};
      check(EqualRect(&margins, &measured.margins) && CompanionSnapshot::FrameInputsUnchanged(hwnd, measured),
            "stacking and enabled state preserve actual borders and cache validity");
    }

    ShowWindow(hwnd, SW_HIDE);
    // Actual frame-style changes still invalidate the cache while hidden, when
    // it cannot be safely replaced with a fresh measurement.
    for (int change = 0; change < 3; ++change) {
      SetWindowLongPtrW(hwnd, GWL_STYLE, measured.style & ~WS_VISIBLE);
      SetWindowLongPtrW(hwnd, GWL_EXSTYLE, measured.exStyle);
      if (change < 2) {
        SetWindowLongPtrW(hwnd, GWL_STYLE, (measured.style & ~WS_VISIBLE) ^
                                         (change == 0 ? WS_THICKFRAME : WS_CAPTION));
      } else {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, measured.exStyle ^ WS_EX_CLIENTEDGE);
      }
      CompanionSnapshot::g_publisher.frameMargins[hwnd] = measured;
      const auto hint = CompanionSnapshot::MakeTrackedWindowHint(record, GUID{0xC001}, RECT{0, 0, 1920, 1080});
      check(hint.marginsDpi == 0, "changed frame styles suppress stale published borders");
      CompanionSnapshot::RememberFrameMargins(workspace, dpi);
      check(!CompanionSnapshot::g_publisher.frameMargins.contains(hwnd), "unmeasurable stale borders are discarded");
    }
    SetWindowLongPtrW(hwnd, GWL_STYLE, measured.style & ~WS_VISIBLE);
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, measured.exStyle);
    auto stale = measured;
    ++stale.windowDpi;
    check(!CompanionSnapshot::FrameInputsUnchanged(hwnd, stale), "window-DPI changes invalidate cached borders");
    stale = measured;
    ++stale.processId;
    CompanionSnapshot::g_publisher.frameMargins[hwnd] = stale;
    check(CompanionSnapshot::MakeTrackedWindowHint(record, GUID{0xC001}, RECT{0, 0, 1920, 1080}).marginsDpi == 0,
          "another process cannot inherit cached borders");
    CompanionSnapshot::g_publisher.frameMargins.clear();
    DestroyWindow(hwnd);
    std::printf("Passed %d border-cache checks.\n", checks);
    return 0;
  }, desktop, 0, nullptr);
  if (!worker || WaitForSingleObject(worker, 30000) != WAIT_OBJECT_0) std::exit(1);
  DWORD result = 0;
  GetExitCodeThread(worker, &result);
  CloseHandle(worker);
  CloseDesktop(desktop);
  if (result) std::exit(1);
}

// A command on a workspace not saved yet finds its windows as when they arrive
// by themselves: a Move rule's window waits for its destination. A private
// desktop, so that it lists no window but the test's own.
static void RunCommandDiscoveryTests() {
  wchar_t desktopName[80];
  swprintf(desktopName, ARRAYSIZE(desktopName), L"MultiWMCommandDiscoveryTests_%lu", GetCurrentProcessId());
  HDESK desktop = CreateDesktopW(desktopName, nullptr, nullptr, 0, GENERIC_ALL, nullptr);
  if (!desktop) std::exit(1);
  HANDLE worker = CreateThread(nullptr, 0, [](void* parameter) -> DWORD {
    CheckCounter check;
    check(SetThreadDesktop(static_cast<HDESK>(parameter)), "select the command discovery test desktop");
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    TestWindowDesktops windows;
    TestManager manager;
    windows.desktop = manager.desktop.id = GUID{0xC0D};
    g_vd.initialized = true;
    g_vd.desktopManager = &windows;
    g_vd.managerInternal = &manager;
    g_wm.desktop.reconciled = windows.desktop;
    g_wm.desktop.state = ReconciledDesktopState::Settled;
    const auto savedMode = std::exchange(g_wm.managementMode, ManagementMode::Automatic);
    const auto savedLayout = std::exchange(g_settings.defaultLayout, TileLayout::Floating);
    const bool savedReady = std::exchange(g_wm.routing.ready, true);

    const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    DesktopMonitorKey key;
    RECT workArea{};
    check(DesktopMonitorKey::FromHMonitor(windows.desktop, monitor, &key) &&
              Platform::Monitors::GetWorkspaceWorkArea(monitor, &workArea),
          "resolve the monitor");
    auto createWindow = [&] {
      const HWND hwnd = CreateWindowExW(0, L"STATIC", L"MultiWM command discovery test", WS_OVERLAPPEDWINDOW,
                                        workArea.left + 10, workArea.top + 10, 600, 400, nullptr, nullptr, nullptr, nullptr);
      ShowWindow(hwnd, SW_SHOWNOACTIVATE);
      return hwnd;
    };
    const HWND plain = createWindow();
    const HWND moving = createWindow();
    const RECT opened = FloatingWindowFixture::Frame(plain);
    g_wm.windows[moving].routeEvaluated = true;
    // The desktops can't be listed, so the move can't be made yet.
    const auto savedDesktopsIndex = std::exchange(g_vd.abi.getDesktopsIndex, TestManager::kDesktopsSlot);
    g_wm.windows[moving].route = PendingWindowRoute{GetCurrentProcessId(), windows.desktop, GUID{0xC0E}};

    Commands::SetCurrentWorkspaceLayout(TileLayout::Floating, monitor);
    const WindowRecord* record = g_workspaces.RecordOf(plain);
    check(record && record->state == ManageState::Tiled, "a command admits the windows it discovers");
    const RECT now = FloatingWindowFixture::Frame(plain);
    check(EqualRect(&now, &opened), "in the Floating layout, those already open stay where they are");
    check(!g_workspaces.IsTracked(moving), "one a Move rule will move waits for its destination");

    DestroyWindow(plain);
    DestroyWindow(moving);
    g_workspaces = {};
    g_wm.ResetSession();
    g_wm.windows.clear();
    g_wm.managementMode = savedMode;
    g_settings.defaultLayout = savedLayout;
    g_wm.routing.ready = savedReady;
    g_vd.abi.getDesktopsIndex = savedDesktopsIndex;
    g_vd.desktopManager = nullptr;
    g_vd.managerInternal = nullptr;
    g_vd.initialized = false;
    std::printf("Passed %u command discovery checks.\n", check.passed);
    return 0;
  }, desktop, 0, nullptr);
  if (!worker || WaitForSingleObject(worker, 30000) != WAIT_OBJECT_0) std::exit(1);
  CloseHandle(worker);
  CloseDesktop(desktop);
}

// Overflow's new desktop stays last, where the shell adds it: moving it beside
// the source desktop can crash Explorer.
static void RunOverflowDesktopCreationTests() {
  using Platform::VirtualDesktop::IVirtualDesktop;
  struct ShellManager final : Platform::VirtualDesktop::IVirtualDesktopManagerInternal, IObjectArray {
    TestDesktop desktops[4];
    UINT count = 3;
    UINT current = 1;
    unsigned otherCalls = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT Other() { ++otherCalls; return E_NOTIMPL; }
    virtual HRESULT STDMETHODCALLTYPE Slot3() { return Other(); }
    virtual HRESULT STDMETHODCALLTYPE Slot4() { return Other(); }
    virtual HRESULT STDMETHODCALLTYPE Slot5() { return Other(); }
    virtual HRESULT STDMETHODCALLTYPE Current(IVirtualDesktop** result) { *result = &desktops[current]; return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Desktops(IObjectArray** result) { *result = this; return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot8() { return Other(); }
    virtual HRESULT STDMETHODCALLTYPE Slot9() { return Other(); }
    virtual HRESULT STDMETHODCALLTYPE Create(IVirtualDesktop** result) { *result = &desktops[count++]; return S_OK; }
    virtual HRESULT STDMETHODCALLTYPE Slot11() { return Other(); }
    virtual HRESULT STDMETHODCALLTYPE Slot12() { return Other(); }
    HRESULT STDMETHODCALLTYPE GetCount(UINT* result) override { *result = count; return S_OK; }
    HRESULT STDMETHODCALLTYPE GetAt(UINT index, REFIID, void** result) override {
      *result = static_cast<IVirtualDesktop*>(&desktops[index]);
      return S_OK;
    }
  };
  CheckCounter check;
  ShellManager manager;
  for (UINT i = 0; i < ARRAYSIZE(manager.desktops); ++i) manager.desktops[i].id = GUID{0xC100 + i};
  const auto savedAbi = std::exchange(g_vd.abi, {});
  g_vd.initialized = true;
  g_vd.managerInternal = static_cast<Platform::VirtualDesktop::IVirtualDesktopManagerInternal*>(&manager);

  GUID created{};
  int number = 0;
  check(Platform::VirtualDesktop::CreateOverflowDesktop(manager.desktops[1].id, &created, &number),
        "overflow from desktop 2 of 3 creates a desktop");
  check(IsEqualGUID(created, manager.desktops[3].id) && number == 4, "the new desktop is reported as the last one");
  check(manager.count == 4 && manager.otherCalls == 0, "one desktop is created, and none is moved");

  g_vd.managerInternal = nullptr;
  g_vd.initialized = false;
  g_vd.abi = savedAbi;
  std::printf("Passed %u overflow desktop creation checks.\n", check.passed);
}

// The probe reads both tracking limits from WM_GETMINMAXINFO in frame geometry.
// A maximum is recorded only when the app lowered it below the system default.
// Hidden, never-shown test windows: no window manager or mod reacts to them.
static void RunConstraintProbeTests() {
  int checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) { std::fprintf(stderr, "FAILED: %s\n", message); std::exit(1); }
    ++checks;
  };
  static POINT reportedMinimum{};
  static POINT reportedMaximum{};
  static bool overrideLimits = false;
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = [](HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) -> LRESULT {
    if (message == WM_GETMINMAXINFO && overrideLimits) {
      auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
      info->ptMinTrackSize = reportedMinimum;
      info->ptMaxTrackSize = reportedMaximum;
      return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
  };
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.lpszClassName = L"MultiWMConstraintProbeTest";
  check(RegisterClassW(&windowClass) != 0, "register probe test class");
  // Probe the way MultiWM's WM thread does: from a per-monitor-aware thread. A
  // window created under that context is per-monitor aware too.
  const DPI_AWARENESS_CONTEXT previousContext =
      SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const HWND hwnd = CreateWindowExW(0, windowClass.lpszClassName, L"MultiWM probe test", WS_OVERLAPPEDWINDOW,
                                    100, 100, 800, 600, nullptr, nullptr, windowClass.hInstance, nullptr);
  check(hwnd != nullptr, "create hidden probe test window");
  LONG decorationWidth = 0;
  LONG decorationHeight = 0;
  Platform::Windows::GetFrameDecorationSpan(hwnd, &decorationWidth, &decorationHeight);

  overrideLimits = false;
  const WindowConstraints defaults = Platform::Windows::ProbeWindowConstraints(hwnd);
  check(defaults.valid && defaults.maxWidth == 0 && defaults.maxHeight == 0,
        "the system default maximum is recorded as no maximum");

  overrideLimits = true;
  reportedMinimum = {300, 200};
  reportedMaximum = {500, 400};
  const WindowConstraints capped = Platform::Windows::ProbeWindowConstraints(hwnd);
  check(capped.valid && capped.maxWidth == 500 - decorationWidth && capped.maxHeight == 400 - decorationHeight,
        "a lowered maximum is recorded in frame geometry");
  check(capped.minWidth == std::max<LONG>(300, GetSystemMetricsForDpi(SM_CXMINTRACK, capped.dpi)) - decorationWidth,
        "the minimum is read as before");

  // A maximum below the minimum is not a real limit on the window's size.
  reportedMaximum = {100, 100};
  const WindowConstraints inverted = Platform::Windows::ProbeWindowConstraints(hwnd);
  check(inverted.maxWidth == inverted.minWidth && inverted.maxHeight == inverted.minHeight,
        "a maximum is never below the minimum");

  // A DPI-unaware window answers in its own 96-DPI units, unconverted. The probe
  // must scale them to the monitor's physical pixels, or MultiWM plans tiles the
  // window refuses on a scaled display.
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
  const HWND unaware = CreateWindowExW(0, windowClass.lpszClassName, L"MultiWM unaware probe test",
                                       WS_OVERLAPPEDWINDOW, 100, 100, 800, 600, nullptr, nullptr,
                                       windowClass.hInstance, nullptr);
  SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  check(unaware != nullptr && GetDpiForWindow(unaware) == 96, "create hidden DPI-unaware test window");
  LONG unawareDecorationWidth = 0;
  LONG unawareDecorationHeight = 0;
  Platform::Windows::GetFrameDecorationSpan(unaware, &unawareDecorationWidth, &unawareDecorationHeight);
  overrideLimits = false;
  const WindowConstraints unawareDefaults = Platform::Windows::ProbeWindowConstraints(unaware);
  check(unawareDefaults.valid && unawareDefaults.maxWidth == 0 && unawareDefaults.maxHeight == 0,
        "an unaware window's default maximum is still recorded as no maximum");
  overrideLimits = true;
  reportedMinimum = {300, 200};
  reportedMaximum = {500, 400};
  const WindowConstraints scaled = Platform::Windows::ProbeWindowConstraints(unaware);
  const int monitorDpi = static_cast<int>(scaled.dpi);
  check(scaled.minWidth == MulDiv(std::max<LONG>(300, GetSystemMetricsForDpi(SM_CXMINTRACK, 96)), monitorDpi, 96) -
                               unawareDecorationWidth &&
            scaled.minHeight == MulDiv(std::max<LONG>(200, GetSystemMetricsForDpi(SM_CYMINTRACK, 96)), monitorDpi, 96) -
                                    unawareDecorationHeight,
        "an unaware window's minimum is scaled to physical pixels");
  check(scaled.maxWidth == MulDiv(500, monitorDpi, 96) - unawareDecorationWidth &&
            scaled.maxHeight == MulDiv(400, monitorDpi, 96) - unawareDecorationHeight,
        "an unaware window's maximum is scaled to physical pixels");

  DestroyWindow(unaware);
  DestroyWindow(hwnd);
  SetThreadDpiAwarenessContext(previousContext);
  UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance);
  std::printf("Passed %d constraint probe checks.\n", checks);
}

// The companion moves a new window to the centred floating frame when MultiWM
// predicts that overflow floats it (newWindowFloats). Check the prediction
// against what discovery's admission plus arrangement's real recovery do, over
// random settled workspaces, with and without a preferred window, and with the
// newcomer reporting a larger minimum than the prediction assumed.
static void RunOverflowFloatPredictionTests() {
  uint32_t seed = 9157;
  auto random = [&](uint32_t bound) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % bound; };
  const bool savedToasts = TrayUi::g_preferences.showToasts;
  const ManagementMode savedMode = g_wm.managementMode;
  TrayUi::g_preferences.showToasts = false;
  g_wm.managementMode = ManagementMode::Automatic;
  const HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
  Platform::Monitors::WorkspaceMetrics metrics;
  metrics.workArea = {0, 0, 1920, 1040};
  metrics.gap = 12;
  metrics.dpi = 96;
  DesktopMonitorKey key;
  GUID desktop{};
  desktop.Data1 = 0x0F10A7;
  if (!DesktopMonitorKey::FromHMonitor(desktop, monitor, &key)) std::exit(1);
  const TileLayout layouts[] = {TileLayout::MasterStack, TileLayout::MasterStackH, TileLayout::Columns,
                                TileLayout::Rows, TileLayout::Dwindle, TileLayout::Monocle};
  const HWND incoming = reinterpret_cast<HWND>(0x7FFF0000);

  // missedFloats: the predicted minimal window floated without a prediction.
  size_t predictedFloats = 0, predictedTiles = 0, unpredictedFloats = 0, missedFloats = 0;
  for (int iteration = 0; iteration < 8000; ++iteration) {
    Workspace workspace;
    workspace.SetLayout(layouts[random(std::size(layouts))]);
    const size_t count = 1 + random(6);
    // Half the workspaces are crowded: each window needs 70-100% of an equal
    // share on both axes, so the windows fit but often leave no room.
    const bool crowded = random(2) == 0;
    const LONG shareWidth = (1920 - metrics.gap * static_cast<LONG>(count - 1)) / static_cast<LONG>(count);
    const LONG shareHeight = (1040 - metrics.gap * static_cast<LONG>(count - 1)) / static_cast<LONG>(count);
    std::vector<HWND> hwnds;
    for (size_t i = 0; i < count; ++i) {
      const HWND hwnd = reinterpret_cast<HWND>(0x7400000 + i * 4);
      hwnds.push_back(hwnd);
      WindowRecord record;
      record.hwnd = hwnd;
      record.pid = 901;
      record.canMove = false;
      workspace.AdmitTiled(record);
      WindowConstraints constraints;
      constraints.valid = true;
      constraints.dpi = metrics.dpi;
      // Often wide or tall windows, so a newcomer often doesn't fit.
      if (crowded) {
        constraints.minWidth = shareWidth * static_cast<LONG>(70 + random(31)) / 100;
        constraints.minHeight = shareHeight * static_cast<LONG>(70 + random(31)) / 100;
      } else {
        constraints.minWidth = 1 + static_cast<LONG>(random(random(2) ? 1900 : 600));
        constraints.minHeight = 1 + static_cast<LONG>(random(random(2) ? 1030 : 400));
      }
      workspace.UpdateConstraints(hwnd, constraints);
      workspace.MarkSettled(hwnd);
    }
    std::vector<RECT> rects;
    // Only settled workspaces that fit: arrangement keeps them that way.
    if (Layout::BuildWorkspaceLayoutPlan(workspace, metrics.workArea, metrics.gap, &rects) !=
        Layout::LayoutPlanStatus::Success) {
      continue;
    }
    const auto prediction = Placement::PredictAutomaticAdmission(workspace, metrics, false, false);

    Workspace admitted = workspace;
    if (Reconcile::AdmitSnapshot(admitted, {incoming}, true).empty()) std::exit(1);
    const bool largerMinimum = random(2) == 0;
    if (largerMinimum) {
      admitted.UpdateConstraints(incoming, {1 + static_cast<LONG>(random(1000)), 1 + static_cast<LONG>(random(600)),
                                            metrics.dpi, true});
    }
    const uint32_t preferredChoice = random(3);
    const HWND preferred = preferredChoice == 0 ? nullptr : preferredChoice == 1 ? incoming : hwnds[random(count)];
    g_workspaces.Save(key, admitted);
    Placement::ArrangementContext context{key, monitor, metrics, preferred};
    for (int pass = 0; pass < 8; ++pass) {
      if (Layout::BuildWorkspaceLayoutPlan(admitted, metrics.workArea, metrics.gap, &rects) !=
          Layout::LayoutPlanStatus::Unsatisfiable) {
        break;
      }
      if (Placement::RecoverUnsatisfiableLayout(admitted, context, rects) != Placement::ArrangementStep::Replan) break;
    }
    const WindowRecord* newcomer = admitted.Find(incoming);
    const bool floated = newcomer && newcomer->state == ManageState::Floating;
    bool othersKept = true;
    for (HWND hwnd : hwnds) othersKept &= admitted.IsTiled(hwnd);

    if (prediction.newWindowFloats) {
      ++predictedFloats;
      if (!floated || !othersKept) {
        std::fprintf(stderr, "FAILED: predicted overflow float, but floated=%d othersKept=%d (iteration %d)\n",
                     floated, othersKept, iteration);
        std::exit(1);
      }
    } else if (prediction.tiledFrame && !largerMinimum) {
      ++predictedTiles;
      if (floated) {
        std::fprintf(stderr, "FAILED: predicted a tiled slot, but the window floated (iteration %d)\n", iteration);
        std::exit(1);
      }
    } else if (floated) {
      ++unpredictedFloats;  // Allowed: a larger real minimum, or no prediction.
      missedFloats += !largerMinimum;
    }

    g_workspaces.Save(key, Workspace{});
    TestAdmissionRecoveries().clear();
    TestLeases().clear();
    g_wm.overflow.queue.clear();
  }
  if (g_wm.timers.overflow) KillTimer(nullptr, g_wm.timers.overflow);
  if (g_wm.timers.conformance) KillTimer(nullptr, g_wm.timers.conformance);
  g_wm.timers.overflow = g_wm.timers.conformance = 0;
  TrayUi::g_preferences.showToasts = savedToasts;
  g_wm.managementMode = savedMode;
  // Fixed seed: 98 predicted floats and 3016 predicted tiles as of 2026-11-17.
  if (predictedFloats < 80 || predictedTiles < 1000) {
    std::fprintf(stderr, "FAILED: overflow prediction inputs too narrow (%zu floats, %zu tiles)\n", predictedFloats,
                 predictedTiles);
    std::exit(1);
  }
  std::printf("Passed overflow float prediction parity: %zu predicted floats, %zu predicted tiles, "
              "%zu other floats (%zu without a larger minimum).\n",
              predictedFloats, predictedTiles, unpredictedFloats, missedFloats);
}

// A host's work-area-sized surface is released once the host has been hidden
// for a while, never while it shows something, and the next toast re-attaches
// it. Overlays run on this thread (no overlay thread is started).
static void RunOverlaySurfaceReleaseTests() {
  CheckCounter check;
  const auto previousDpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const HMONITOR monitor = MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY);
  RECT workArea{};
  check(Platform::Monitors::GetOverlayWorkArea(monitor, &workArea), "read the overlay work area");
  auto toast = [&] {
    Overlay::ShowToast(Overlay::ToastRequest{monitor, L"Surface release test", TrayUi::CurrentPopupAppearance(), 0, 0, false});
    return &Overlay::GetMonitorHost(monitor, workArea);
  };
  auto idleTimerFires = [](Overlay::MonitorHost& host) {
    SendMessageW(host.window, WM_TIMER, Overlay::kSurfaceReleaseTimer, 0);
  };

  Overlay::MonitorHost* host = toast();
  check(host->visible && host->surface.target, "a toast shows on an attached surface");
  idleTimerFires(*host);
  check(host->visible && host->surface.target, "a showing host keeps its surface");
  Overlay::ClearToast(*host);
  Overlay::DrawHost(*host);
  check(!host->visible && host->surface.target, "hiding keeps the surface for a while");
  idleTimerFires(*host);
  check(!host->surface.target && host->window, "an idle host releases its surface and keeps its window");
  host = toast();
  check(host->visible && host->surface.target, "the next toast re-attaches a surface");
  Overlay::Shutdown();
  SetThreadDpiAwarenessContext(previousDpi);
  std::printf("Passed %u overlay surface release checks.\n", check.passed);
}

// A toast naming an app shows once a worker has loaded the app's icon, which
// goes before the text at the small-icon size; a later toast on the monitor
// replaces one still waiting. Overlays run on this thread.
static void RunToastIconTests() {
  CheckCounter check;
  const auto previousDpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
  const HMONITOR monitor = MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY);
  RECT workArea{};
  check(Platform::Monitors::GetOverlayWorkArea(monitor, &workArea), "read the overlay work area");
  WNDCLASSW windowClass{};
  windowClass.lpfnWndProc = DefWindowProcW;
  windowClass.hInstance = GetModuleHandleW(nullptr);
  windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  windowClass.lpszClassName = L"MultiWMToastIconTest";
  check(RegisterClassW(&windowClass) != 0, "register an app window class with an icon");
  const HWND app = CreateWindowExW(WS_EX_TOOLWINDOW, windowClass.lpszClassName, L"", WS_POPUP, 0, 0, 10, 10,
                                   nullptr, nullptr, windowClass.hInstance, nullptr);
  DWORD processId = 0;
  const DWORD threadId = GetWindowThreadProcessId(app, &processId);
  auto request = [&](const wchar_t* text, bool namesApp) {
    Overlay::ToastRequest toast{monitor, text, TrayUi::CurrentPopupAppearance(), 0, 0, false, 5000};
    if (namesApp) toast.apps.push_back({.window = app, .processId = processId, .threadId = threadId});
    return toast;
  };
  // Answers this thread's messages, the worker's WM_GETICON among them.
  auto pumpUntil = [](auto done) {
    const ULONGLONG deadline = GetTickCount64() + 2000;
    MSG msg{};
    while (!done() && GetTickCount64() < deadline) {
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
      if (!done()) MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    return done();
  };

  Overlay::ShowToast(request(L"Toast icon test", true));
  Overlay::MonitorHost* host = &Overlay::GetMonitorHost(monitor, workArea);
  check(!host->toast, "a toast naming an app waits for its icon");
  check(pumpUntil([&] { return host->toast && host->toast->text == L"Toast icon test"; }),
        "it shows once the icon has loaded");
  const float iconSize = SharedGeometry::ScaleDip(Overlay::kToastIconDip, Platform::Monitors::GetMonitorEffectiveDpi(monitor));
  const bool oneIcon = host->toastIcons.size() == 1;
  check(oneIcon && host->toastIcons[0].rect.right - host->toastIcons[0].rect.left == iconSize &&
            host->toastIcons[0].rect.bottom - host->toastIcons[0].rect.top == iconSize,
        "the app's icon is drawn at the small-icon size");
  check(oneIcon && host->toastIcons[0].rect.left > host->toastFrame.left &&
            host->toastIcons[0].rect.right < host->toastTextOrigin.x &&
            host->toastIcons[0].rect.top > host->toastFrame.top &&
            host->toastIcons[0].rect.bottom < host->toastFrame.bottom,
        "the icon goes before the text, inside the toast");

  Overlay::ShowToast(request(L"Replaced toast", true));
  Overlay::ShowToast(request(L"Plain toast", false));
  check(host->toast && host->toast->text == L"Plain toast" && host->toastIcons.empty(),
        "a toast without apps shows at once");
  check(pumpUntil([] { return Overlay::g_presenter.toastIconJobs.empty(); }) && host->toast &&
            host->toast->text == L"Plain toast",
        "icons arriving for a replaced toast show nothing");
  Overlay::Shutdown();
  DestroyWindow(app);
  UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance);
  SetThreadDpiAwarenessContext(previousDpi);
  std::printf("Passed %u toast icon checks.\n", check.passed);
}

// A settled pass asks the shell which desktop a dirty window is on only when it
// could start a workspace: never for an unknown hidden, tool or shell window,
// such as the switcher windows Explorer shows at every desktop switch.
static void RunDirtyWindowShellQueryTests() {
  CheckCounter check;
  TestWindowDesktops windows;
  IVirtualDesktopManager* const savedManager = g_vd.desktopManager;
  const bool savedInitialized = g_vd.initialized;
  const bool savedForce = g_wm.lifecycle.forceMonitorReconcile;
  g_vd.initialized = true;
  g_vd.desktopManager = &windows;
  g_wm.lifecycle.forceMonitorReconcile = false;
  GUID desktop{};
  desktop.Data1 = 0xD1E7;
  // Transparent and never drawn, so a live MultiWM ignores them too.
  auto create = [](DWORD exStyle) {
    const HWND window = CreateWindowExW(exStyle | WS_EX_LAYERED | WS_EX_TRANSPARENT, L"STATIC",
                                        L"MultiWM shell query test", WS_POPUP | WS_THICKFRAME, 40, 40, 400, 300,
                                        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    SetLayeredWindowAttributes(window, 0, 0, LWA_ALPHA);
    return window;
  };
  const HWND hidden = create(0);
  const HWND tool = create(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
  const HWND candidate = create(0);
  const BOOL cloak = TRUE;
  check(hidden && tool && candidate &&
            SUCCEEDED(DwmSetWindowAttribute(candidate, DWMWA_CLOAK, &cloak, sizeof(cloak))),
        "create the test windows");
  ShowWindow(tool, SW_SHOWNOACTIVATE);
  ShowWindow(candidate, SW_SHOWNOACTIVATE);
  auto queriesFor = [&](HWND hwnd) {
    const unsigned before = windows.onCurrentQueries;
    Reconcile::CollectMonitorsForPass(desktop, false, {hwnd});
    return windows.onCurrentQueries - before;
  };
  check(queriesFor(hidden) == 0, "an unknown hidden window isn't asked about");
  check(queriesFor(tool) == 0, "an unknown tool window isn't asked about");
  check(queriesFor(candidate) == 1, "an unknown window that could be admitted is still asked about");
  DestroyWindow(candidate);
  DestroyWindow(tool);
  DestroyWindow(hidden);
  g_vd.desktopManager = savedManager;
  g_vd.initialized = savedInitialized;
  g_wm.lifecycle.forceMonitorReconcile = savedForce;
  std::printf("Passed %u dirty window shell query checks.\n", check.passed);
}

static void RunHiddenTrayIconTests() {
  CheckCounter check;
  TrayUi::Shutdown();  // The theme test builds icons without starting a tray session.
  const bool savedShowTrayIcon = std::exchange(TrayUi::g_preferences.showTrayIcon, false);
  check(TrayUi::Initialize() && TrayUi::g_session.trayWindow,
        "start the shell message window with the tray icon hidden");

  TrayUi::RefreshForMonitor(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY));
  const auto shellRestartSignals = Diagnostics::g_runtime.counters.shellRestartSignals;
  check(TrayUi::g_session.taskbarCreatedMessage != 0, "register for taskbar creation messages");
  SendMessageW(TrayUi::g_session.trayWindow, TrayUi::g_session.taskbarCreatedMessage, 0, 0);
  check(Diagnostics::g_runtime.counters.shellRestartSignals == shellRestartSignals + 1,
        "handle Explorer recovery with the tray icon hidden");
  check(!TrayUi::g_session.iconAdded && !TrayUi::g_session.notifyData.hWnd && TrayUi::g_session.iconSize == 0,
        "workspace changes and Explorer recovery leave the tray icon hidden");

  TrayUi::Shutdown();
  TrayUi::g_preferences.showTrayIcon = savedShowTrayIcon;
  std::printf("Passed %u hidden tray icon checks.\n", check.passed);
}

int main() {
  // This thread goes long stretches without pumping messages, so Windows would
  // ghost its test windows as hung, and MultiWM never places a ghosted window.
  // The ghost tests install their own ghost lookups instead.
  DisableProcessWindowsGhosting();
  RunFrameMarginCacheTests();
  RunConstraintProbeTests();
  RunComRefOwnershipTests();
  RunCompanionObjectSecurityTests();
  RunSettingProblemTextTests();
  RunWindowBorderTests();
  RunDeferredRestartTests();
  RunDesktopReconciliationTests();
  RunDiscoveryResultTests();
  RunWinEventRoutingTests();
  RunConformanceLocationTests();
  RunDiagnosticReportShapeTest();
  // After the report test: these record events the report lists.
  RunCommandDiscoveryTests();
  RunOverflowDesktopCreationTests();
  RunFloatingLeaseTests();
  RunFloatingSizeCommandTests();
  RunArrowKeyCommandTests();
  RunCloseWindowCommandTests();
  RunRuleFloatedSizeTests();
  RunFirstFloatingSizeTests();
  RunFreshSizeLimitTests();
  RunHiddenArrivalTests();
  RunFloatingArrivalTests();
  RunDueArrangementTests();
  RunDisplayChangeTests();
  RunPinnedWindowTests();
  RunKeepPinnedOnTopTests();
  RunFloatingPlacementTests();
  RunSuspendedRuleActionTests();
  RunRuleDispatchSequenceTests();
  RunFloatingSizeOriginTests();
  RunAppFrameHandoffTests();
  RunMoveActionTests();
  RunOverflowDestinationProbeTests();
  RunOverflowDestinationFitTests();
  RunCommandReleaseTests();
  RunUnresponsivePlacementTest();
  RunLeasedPlacementTests();
  RunUnresponsiveFloatingPlacementTests();
  RunAnswerRecoveryTests();
  RunExhaustivePlacementRetryTests();
  RunRandomLeaseTests();
  RunBspDragTests();
  RunTileWorkspaceGeometryTests();
  RunTileWorkspaceToggleTests();
  RunPauseWorkspaceTests();
  RunFloatAndTileWindowTests();
  RunSnapshotAdmissionTests();
  RunOverflowRollbackSpotTests();
  RunDepartureProofTests();
  RunDraggedWindowPlacementTests();
  RunAnnouncedMoveTests();
  RunOverlaySurfaceReleaseTests();
  RunToastIconTests();
  RunDirtyWindowShellQueryTests();
  RunGhostWindowTests();
  RunSettledWindowRecoveryTests();
  RunConstraintRecoveryDigest();
  RunOverflowFloatPredictionTests();
  RunHiddenTrayIconTests();
}
