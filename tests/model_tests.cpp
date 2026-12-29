#include "../src/multiwm/multiwm.cpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

// Model checks of one workspace. Every short sequence of operations is tried,
// breadth first, so a broken rule is reported with the shortest sequence that
// breaks it. Long random sequences follow, shrunk to the steps that matter.
// The operations are what MultiWM does to a workspace, composed as the WM
// thread composes them. MULTIWM_DEEP_CHECKS=1 (run.ps1 -Deep) goes further.

namespace Model {
// Reads a workspace's whole state, private memory included, as bytes: two
// states are the same state when their bytes are. Counters that only order
// windows (tiling generations, focus sequences) are replaced by their rank.
struct WorkspaceInspector {
  static std::string Fingerprint(const Workspace& workspace) {
    std::string out;
    auto add = [&](const auto& value) {
      out.append(reinterpret_cast<const char*>(&value), sizeof(value));
    };
    auto addRect = [&](const RECT& rect) { add(rect.left), add(rect.top), add(rect.right), add(rect.bottom); };
    auto addWindows = [&](const std::vector<HWND>& windows) {
      add(windows.size());
      for (HWND hwnd : windows) add(hwnd);
    };
    auto addSlots = [&](const std::vector<LayoutSlot>& slots) {
      add(slots.size());
      for (const LayoutSlot& slot : slots) add(slot.window), add(slot.size);
    };
    auto addTree = [&](const BspTree& tree) {
      add(tree.Nodes().size());
      for (const BspNode& node : tree.Nodes()) {
        add(node.window), add(node.ratio), add(node.direction.has_value()), add(node.pendingDirectionWindow);
        if (node.direction) add(*node.direction);
      }
    };
    // Generations share one counter and are compared across fields, so they are
    // ranked together.
    std::vector<uint64_t> generations;
    std::vector<uint64_t> focus;
    for (const auto& [hwnd, record] : workspace.records_) {
      generations.push_back(record.tilingGeneration);
      generations.push_back(record.minimumGrowthGeneration);
      focus.push_back(record.lastFocusSequence);
    }
    for (const auto& push : workspace.state_.dwindlePushes) generations.push_back(push.ownerGeneration);
    auto rank = [](std::vector<uint64_t> values, uint64_t value) {
      std::sort(values.begin(), values.end());
      values.erase(std::unique(values.begin(), values.end()), values.end());
      return static_cast<size_t>(std::lower_bound(values.begin(), values.end(), value) - values.begin());
    };

    const auto& state = workspace.state_;
    add(state.layout);
    add(state.pausedLayout.has_value());
    if (state.pausedLayout) add(*state.pausedLayout);
    add(state.masterRatio);
    addSlots(state.slots);
    add(state.inheritedSizes.size());
    for (double size : state.inheritedSizes) add(size);
    add(state.dwindlePushes.size());
    for (const auto& push : state.dwindlePushes) {
      add(push.split), add(push.owner), add(rank(generations, push.ownerGeneration)), add(push.ratio);
    }
    addTree(state.bsp);
    addSlots(state.rememberedMasterStack), addSlots(state.rememberedGrid), addSlots(state.rememberedDwindle);
    addWindows(state.rememberedBspOrder);
    addTree(state.rememberedBsp);
    add(workspace.lastFocusedWindow_);

    std::vector<HWND> known;
    for (const auto& [hwnd, record] : workspace.records_) known.push_back(hwnd);
    std::sort(known.begin(), known.end());
    for (HWND hwnd : known) {
      const WindowRecord& r = workspace.records_.at(hwnd);
      add(r.hwnd), add(r.pid), add(r.state), add(r.pinned), add(r.canMove), add(r.canResize), add(r.topmost);
      add(rank(focus, r.lastFocusSequence));
      add(rank(generations, r.tilingGeneration)), add(rank(generations, r.minimumGrowthGeneration));
      add(r.settling), add(r.automaticOverflowMonitorFixed), add(r.alwaysFloating);
      add(r.pendingFloatingPlacement.has_value());
      if (const auto& hint = r.pendingFloatingPlacement) {
        add(hint->intent), add(hint->anchor.x), add(hint->anchor.y), addRect(hint->retryFrame);
        add(hint->followAppSize), add(hint->alreadyAttempted);
      }
      add(r.constraints.minWidth), add(r.constraints.minHeight), add(r.constraints.dpi), add(r.constraints.valid);
      add(r.constraints.maxWidth), add(r.constraints.maxHeight);
      add(r.ghostSize.cx), add(r.ghostSize.cy), add(r.lastPlacementResult);
      addRect(r.lastRequestedRect), addRect(r.lastObservedRect), add(r.sizeOrigin), add(r.appFrame.has_value());
      addRect(r.floatingFrame ? r.floatingFrame->rect : RECT{}), add(r.floatingFrame ? r.floatingFrame->dpi : 96), add(r.floatingFrame.has_value());
      add(r.suspensionReason);
    }
    return out;
  }
  // Whether a switch to BSP now brings BSP's remembered tree back.
  static bool ReturnsToRememberedBsp(const Workspace& workspace) {
    return KeepsSharedOrder(workspace.state_.rememberedBspOrder, workspace.TiledWindows());
  }
};
}  // namespace Model

namespace {

using Model::WorkspaceInspector;

constexpr RECT kAreas[] = {RECT{-1200, -10, -1, 791}, RECT{0, 0, 801, 1199}};
constexpr LONG kGap = 6;
constexpr TileLayout kLayouts[] = {TileLayout::MasterStack, TileLayout::Columns, TileLayout::Rows,
                                   TileLayout::MasterStackH, TileLayout::Dwindle, TileLayout::Monocle,
                                   TileLayout::Floating, TileLayout::Bsp};
constexpr const char* kLayoutNames[] = {"Master+Stack", "Columns", "Rows", "Master+Stack H",
                                        "Dwindle", "Monocle", "Floating", "BSP"};

HWND WindowAt(int index) { return reinterpret_cast<HWND>(static_cast<uintptr_t>(index + 1) * 4); }

WindowRecord NewRecord(int index) {
  WindowRecord record;
  record.hwnd = WindowAt(index);
  record.pid = 1;
  record.floatingFrame = {{100 + 20 * index, 100, 500 + 20 * index, 400}, 96};
  return record;
}

enum class Kind {
  Admit, AdmitAfter, AdmitFloating, AdmitMinimized, AdmitMaximized, Close, Focus, Float, Tile, Minimize,
  Maximize, Restore, Pin, Unpin, AlwaysFloat, AllowTiling, Swap, MakeMaster, Grow, Shrink, ResetSize,
  LargeMinimum, SetLayout, Pause, Resume, RotateRoot, RebuildBsp,
};

struct Op {
  Kind kind;
  int window = -1;
  int other = -1;
  TileLayout layout = TileLayout::MasterStack;
};

std::string Describe(const Op& op) {
  const std::string w = std::to_string(op.window + 1);
  const std::string v = std::to_string(op.other + 1);
  switch (op.kind) {
    case Kind::Admit: return "admit " + w;
    case Kind::AdmitAfter: return "admit " + w + " after " + v;
    case Kind::AdmitFloating: return "admit " + w + " floating";
    case Kind::AdmitMinimized: return "admit " + w + " minimized";
    case Kind::AdmitMaximized: return "admit " + w + " maximized";
    case Kind::Close: return "close " + w;
    case Kind::Focus: return "focus " + w;
    case Kind::Float: return "float " + w;
    case Kind::Tile: return "tile " + w;
    case Kind::Minimize: return "minimize " + w;
    case Kind::Maximize: return "maximize " + w;
    case Kind::Restore: return "restore " + w;
    case Kind::Pin: return "pin " + w;
    case Kind::Unpin: return "unpin " + w;
    case Kind::AlwaysFloat: return "Always Float " + w;
    case Kind::AllowTiling: return "end Always Float " + w;
    case Kind::Swap: return "swap " + w + " and " + v;
    case Kind::MakeMaster: return "make " + w + " master";
    case Kind::Grow: return "grow " + w;
    case Kind::Shrink: return "shrink " + w;
    case Kind::ResetSize: return "reset " + w + "'s size";
    case Kind::LargeMinimum: return "give " + w + " a large minimum size";
    case Kind::SetLayout: return std::string("switch to ") + kLayoutNames[static_cast<int>(op.layout)];
    case Kind::Pause: return "pause";
    case Kind::Resume: return "resume";
    case Kind::RotateRoot: return "swap the BSP root's sides";
    case Kind::RebuildBsp: return "rebuild the BSP tree";
  }
  return "?";
}

// The first rule broken, if any.
struct Verdict {
  std::string failure;
  void Require(bool ok, const std::string& what) {
    if (!ok && failure.empty()) failure = what;
  }
};

bool Applicable(const Workspace& ws, const Op& op) {
  const HWND hwnd = op.window >= 0 ? WindowAt(op.window) : nullptr;
  const WindowRecord* r = hwnd ? ws.Find(hwnd) : nullptr;
  const bool tiled = r && r->state == ManageState::Tiled;
  const bool suspended = r && r->state == ManageState::Suspended;
  const TileLayout layout = ws.Layout();
  const bool sized = tiled && layout != TileLayout::Floating && layout != TileLayout::Monocle;
  switch (op.kind) {
    case Kind::Admit:
    case Kind::AdmitFloating:
    case Kind::AdmitMinimized:
    case Kind::AdmitMaximized: return !r;
    case Kind::AdmitAfter: return !r && ws.IsTiled(WindowAt(op.other));
    case Kind::Close:
    case Kind::Focus: return r;
    case Kind::Float: return r && r->state != ManageState::Floating;
    case Kind::Tile: return r && r->state == ManageState::Floating && !r->alwaysFloating && !r->pinned;
    case Kind::Minimize: return tiled || (suspended && r->suspensionReason != SuspensionReason::Minimized);
    case Kind::Maximize: return tiled || (suspended && r->suspensionReason != SuspensionReason::Maximized);
    case Kind::Restore: return suspended && r->suspensionReason != SuspensionReason::Pinned;
    case Kind::Pin: return r && !r->pinned;
    case Kind::Unpin: return r && r->pinned;
    // On a pin it changes nothing: a pin keeps its rule until unpinned.
    case Kind::AlwaysFloat: return r && (!r->alwaysFloating || r->state != ManageState::Floating);
    case Kind::AllowTiling: return r && r->alwaysFloating;
    case Kind::Swap: return tiled && op.other > op.window && ws.IsTiled(WindowAt(op.other)) &&
                            layout != TileLayout::Floating;
    case Kind::MakeMaster: return tiled && layout != TileLayout::Floating && layout != TileLayout::Bsp;
    case Kind::Grow:
    case Kind::Shrink:
    case Kind::ResetSize: return sized;
    case Kind::LargeMinimum: return r && !r->constraints.valid;
    case Kind::SetLayout: return op.layout != layout || ws.PausedLayout();
    case Kind::Pause: return layout != TileLayout::Floating;
    case Kind::Resume: return ws.PausedLayout().has_value();
    case Kind::RotateRoot: return layout == TileLayout::Bsp && !ws.Bsp().Empty() &&
                                  BspTree::IsSplit(ws.Bsp().Nodes().front());
    case Kind::RebuildBsp: return layout == TileLayout::Bsp && ws.ActiveCount() >= 2;
  }
  return false;
}

// Runs one model call, checking the convention every mutator documents: true
// when the workspace changed, false (changing nothing) when it didn't.
template <class Call>
bool Run(Workspace& ws, Verdict* verdict, const char* what, Call&& call, bool returnsChange = true) {
  if (!verdict) return call();
  const std::string before = WorkspaceInspector::Fingerprint(ws);
  const bool changed = call();
  if (returnsChange) {
    const bool differs = WorkspaceInspector::Fingerprint(ws) != before;
    verdict->Require(changed || !differs, std::string(what) + " returned false but changed the workspace");
    verdict->Require(!changed || differs, std::string(what) + " returned true but changed nothing");
  }
  return changed;
}

// Applies `op` as the WM thread would, checking each call when `verdict` is
// given. False when it doesn't apply here.
bool Apply(Workspace& ws, const Op& op, Verdict* verdict) {
  if (!Applicable(ws, op)) return false;
  const HWND hwnd = op.window >= 0 ? WindowAt(op.window) : nullptr;
  const WindowRecord* r = hwnd ? ws.Find(hwnd) : nullptr;
  const RECT& area = kAreas[0];
  switch (op.kind) {
    case Kind::Admit: Run(ws, verdict, "AdmitTiled", [&] { return ws.AdmitTiled(NewRecord(op.window)); }); break;
    case Kind::AdmitAfter:
      Run(ws, verdict, "AdmitTiled", [&] { return ws.AdmitTiled(NewRecord(op.window), WindowAt(op.other)); });
      break;
    case Kind::AdmitFloating:
      Run(ws, verdict, "AdmitFloating", [&] { return ws.AdmitFloating(NewRecord(op.window)); });
      break;
    case Kind::AdmitMinimized:
      Run(ws, verdict, "AdmitTiled", [&] { return ws.AdmitTiled(NewRecord(op.window), nullptr, SuspensionReason::Minimized); });
      break;
    case Kind::AdmitMaximized:
      Run(ws, verdict, "AdmitTiled", [&] { return ws.AdmitTiled(NewRecord(op.window), nullptr, SuspensionReason::Maximized); });
      break;
    case Kind::Close: Run(ws, verdict, "Forget", [&] { return ws.Forget(hwnd); }); break;
    case Kind::Focus: Run(ws, verdict, "RememberFocusedWindow", [&] { return ws.RememberFocusedWindow(hwnd); }); break;
    case Kind::Float: Run(ws, verdict, "Float", [&] { return ws.Float(hwnd); }); break;
    case Kind::Tile: Run(ws, verdict, "ActivateTiled", [&] { return ws.ActivateTiled(hwnd); }); break;
    case Kind::Minimize:
      Run(ws, verdict, "Suspend", [&] { return ws.Suspend(hwnd, SuspensionReason::Minimized); });
      break;
    case Kind::Maximize:
      Run(ws, verdict, "Suspend", [&] { return ws.Suspend(hwnd, SuspensionReason::Maximized); });
      break;
    case Kind::Restore:
      // A pin returning from minimized stays out of the layout, as a pin.
      if (r->pinned) {
        Run(ws, verdict, "Suspend", [&] { return ws.Suspend(hwnd, SuspensionReason::Pinned); });
      } else {
        Run(ws, verdict, "Restore", [&] { return ws.Restore(hwnd); });
      }
      break;
    case Kind::Pin: {
      const bool wasTiled = r->state == ManageState::Tiled;
      Run(ws, verdict, "SetPinned", [&] { return ws.SetPinned(hwnd, true); });
      if (wasTiled) Run(ws, verdict, "Suspend", [&] { return ws.Suspend(hwnd, SuspensionReason::Pinned); });
      break;
    }
    case Kind::Unpin: {
      const bool pinnedOut = r->state == ManageState::Suspended && r->suspensionReason == SuspensionReason::Pinned;
      Run(ws, verdict, "SetPinned", [&] { return ws.SetPinned(hwnd, false); });
      if (pinnedOut) Run(ws, verdict, "Restore", [&] { return ws.Restore(hwnd); });
      break;
    }
    case Kind::AlwaysFloat:
      Run(ws, verdict, "EnforceAlwaysFloating", [&] { return ws.EnforceAlwaysFloating(hwnd); });
      break;
    case Kind::AllowTiling:
      Run(ws, verdict, "ClearAlwaysFloating", [&] { return ws.ClearAlwaysFloating(hwnd); });
      break;
    case Kind::Swap: Run(ws, verdict, "SwapTiled", [&] { return ws.SwapTiled(hwnd, WindowAt(op.other)); }); break;
    case Kind::MakeMaster: Run(ws, verdict, "MakeMaster", [&] { return ws.MakeMaster(hwnd); }); break;
    case Kind::Grow:
    case Kind::Shrink:
      Run(ws, verdict, "StepTiledSize", [&] {
        return ws.StepTiledSize(area, kGap, ws.TiledIndex(hwnd), op.kind == Kind::Grow, 10);
      });
      break;
    case Kind::ResetSize:
      Run(ws, verdict, "ResetTiledSize", [&] { return ws.ResetTiledSize(area, kGap, ws.TiledIndex(hwnd), 0.5); });
      break;
    case Kind::LargeMinimum: {
      WindowConstraints constraints;
      constraints.minWidth = 500;
      constraints.minHeight = 300;
      constraints.valid = true;
      // Documented exception: it may number a record that had no generation.
      Run(ws, verdict, "UpdateConstraints", [&] { return ws.UpdateConstraints(hwnd, constraints); }, false);
      break;
    }
    case Kind::SetLayout: Run(ws, verdict, "SetLayout", [&] { ws.SetLayout(op.layout); return true; }, false); break;
    case Kind::Pause: Run(ws, verdict, "Pause", [&] { return ws.Pause(); }); break;
    case Kind::Resume: {
      const TileLayout paused = *ws.PausedLayout();
      Run(ws, verdict, "SetLayout", [&] { ws.SetLayout(paused); return true; }, false);
      break;
    }
    case Kind::RotateRoot: Run(ws, verdict, "SwapBspSplitSides", [&] { return ws.SwapBspSplitSides(0); }); break;
    // Documented: true whenever the layout is BSP, rebuilt or not.
    case Kind::RebuildBsp: Run(ws, verdict, "RebuildBspTree", [&] { return ws.RebuildBspTree(); }, false); break;
  }
  return true;
}

std::vector<Op> Enumerate(const Workspace& ws, int windows) {
  std::vector<Op> ops;
  auto offer = [&](Op op) {
    if (Applicable(ws, op)) ops.push_back(op);
  };
  for (int w = 0; w < windows; ++w) {
    for (Kind kind : {Kind::Admit, Kind::AdmitFloating, Kind::AdmitMinimized, Kind::AdmitMaximized, Kind::Close,
                      Kind::Focus, Kind::Float, Kind::Tile, Kind::Minimize, Kind::Maximize, Kind::Restore, Kind::Pin,
                      Kind::Unpin, Kind::AlwaysFloat, Kind::AllowTiling, Kind::MakeMaster, Kind::Grow, Kind::Shrink,
                      Kind::ResetSize, Kind::LargeMinimum}) {
      offer({kind, w});
    }
    for (int v = 0; v < windows; ++v) {
      if (v == w) continue;
      offer({Kind::AdmitAfter, w, v});
      offer({Kind::Swap, w, v});
    }
  }
  for (TileLayout layout : kLayouts) offer({Kind::SetLayout, -1, -1, layout});
  for (Kind kind : {Kind::Pause, Kind::Resume, Kind::RotateRoot, Kind::RebuildBsp}) offer({kind});
  return ops;
}

struct Plan {
  Layout::LayoutPlanStatus status = Layout::LayoutPlanStatus::NotApplicable;
  std::vector<RECT> tiles;
  bool operator==(const Plan& other) const {
    if (status != other.status) return false;
    if (status != Layout::LayoutPlanStatus::Success) return true;
    return tiles.size() == other.tiles.size() &&
           std::equal(tiles.begin(), tiles.end(), other.tiles.begin(),
                      [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != FALSE; });
  }
};

std::vector<Plan> PlanAll(const Workspace& ws) {
  std::vector<Plan> plans;
  for (const RECT& area : kAreas) {
    Plan plan;
    plan.status = Layout::BuildWorkspaceLayoutPlan(ws, area, kGap, &plan.tiles);
    plans.push_back(std::move(plan));
  }
  return plans;
}

// Rules about one state, and about the round trips that start from it.
void CheckState(const Workspace& ws, Verdict& verdict) {
  std::vector<std::wstring> errors;
  if (!ws.Validate(DesktopMonitorKey{}, L"model check", &errors, false)) {
    std::string message = "workspace invariant: ";
    for (wchar_t c : errors.front()) message.push_back(c < 128 ? static_cast<char>(c) : '?');
    verdict.Require(false, message);
    return;
  }
  const std::vector<HWND> tiled = ws.TiledWindows();
  const bool constrained = std::ranges::any_of(tiled, [&](HWND hwnd) { return ws.Find(hwnd)->constraints.valid; });
  const std::vector<Plan> plans = PlanAll(ws);
  if (ws.Layout() != TileLayout::Floating && !tiled.empty()) {
    for (size_t a = 0; a < plans.size(); ++a) {
      const Plan& plan = plans[a];
      const RECT& area = kAreas[a];
      if (!constrained) {
        verdict.Require(plan.status == Layout::LayoutPlanStatus::Success && plan.tiles.size() == tiled.size(),
                        "every tiled window without size limits gets a tile");
      }
      if (plan.status != Layout::LayoutPlanStatus::Success) continue;
      verdict.Require(plan.tiles.size() == tiled.size(), "a plan has one tile per tiled window");
      for (size_t i = 0; i < plan.tiles.size(); ++i) {
        const RECT& tile = plan.tiles[i];
        verdict.Require(!IsRectEmpty(&tile) && tile.left >= area.left && tile.top >= area.top &&
                            tile.right <= area.right && tile.bottom <= area.bottom,
                        "every tile lies inside the work area");
        const WindowConstraints& limits = ws.Find(tiled[i])->constraints;
        if (limits.valid) {
          verdict.Require(tile.right - tile.left >= limits.minWidth && tile.bottom - tile.top >= limits.minHeight,
                          "a plan that succeeds gives each window at least its minimum size");
        }
        if (ws.Layout() == TileLayout::Monocle) continue;
        for (size_t j = 0; j < i; ++j) {
          RECT overlap{};
          verdict.Require(!IntersectRect(&overlap, &tile, &plan.tiles[j]), "tiles don't overlap");
        }
      }
    }
  }
  if (!verdict.failure.empty()) return;

  // Round trips: none of these may move a tile. In BSP a minimized window
  // gives its space to its neighbour (docs/USAGE.md), as a closed one does.
  for (HWND hwnd : tiled) {
    for (SuspensionReason reason : {SuspensionReason::Minimized, SuspensionReason::Maximized}) {
      if (reason == SuspensionReason::Minimized && ws.Layout() == TileLayout::Bsp) continue;
      Workspace trip = ws;
      trip.Suspend(hwnd, reason);
      trip.Restore(hwnd);
      verdict.Require(PlanAll(trip) == plans, reason == SuspensionReason::Minimized
                                                  ? "minimizing and restoring a window moves no tile"
                                                  : "maximizing and restoring a window moves no tile");
    }
  }
  if (!ws.PausedLayout()) {
    for (TileLayout layout : kLayouts) {
      if (layout == ws.Layout()) continue;
      Workspace trip = ws;
      trip.SetLayout(layout);
      // BSP's remembered tree keeps each window's own leaf, and a window that
      // arrived meanwhile splits the largest one: the order can change then
      // (layout_tests, "a window opened meanwhile splits the largest tile").
      if (layout == TileLayout::Bsp && trip.TiledWindows() != ws.TiledWindows()) {
        verdict.Require(WorkspaceInspector::ReturnsToRememberedBsp(ws), "a fresh BSP tree keeps the window order");
        continue;
      }
      trip.SetLayout(ws.Layout());
      verdict.Require(PlanAll(trip) == plans, std::string("switching to ") +
                                                  kLayoutNames[static_cast<int>(layout)] +
                                                  " and back moves no tile");
    }
  }
  if (ws.Layout() != TileLayout::Floating) {
    Workspace trip = ws;
    trip.Pause();
    trip.SetLayout(ws.Layout());
    verdict.Require(PlanAll(trip) == plans, "pausing and resuming moves no tile");
  }
  for (size_t i = 0; i < tiled.size(); ++i) {
    for (size_t j = i + 1; j < tiled.size(); ++j) {
      Workspace trip = ws;
      trip.SwapTiled(tiled[i], tiled[j]);
      trip.SwapTiled(tiled[i], tiled[j]);
      verdict.Require(trip.HasSameLayoutStateAs(ws), "swapping two windows twice changes nothing");
    }
  }
}

// Rules about one step from `before` to `after` by `op`.
void CheckStep(const Workspace& before, const Workspace& after, const Op& op, Verdict& verdict) {
  for (const auto& [hwnd, old] : before.Records()) {
    const WindowRecord* now = after.Find(hwnd);
    if (!now) continue;
    // Invariant 9: the remembered floating frame survives everything else.
    verdict.Require(!old.floatingFrame || (now->floatingFrame && EqualRect(&now->floatingFrame->rect, &old.floatingFrame->rect) &&
                                             now->floatingFrame->dpi == old.floatingFrame->dpi),
                    "a remembered floating frame survives");
    if (op.window >= 0 && hwnd == WindowAt(op.window)) continue;
    verdict.Require(now->state == old.state && now->pinned == old.pinned && now->alwaysFloating == old.alwaysFloating &&
                        now->suspensionReason == old.suspensionReason,
                    "an operation on one window leaves the others' states alone");
  }
}

std::string Trace(const std::vector<Op>& trace, const std::string& start) {
  std::string out = "  start: " + start + "\n";
  for (const Op& op : trace) out += "  " + Describe(op) + "\n";
  return out;
}

const char* PositionName(AutomaticNewWindowPosition position) {
  return position == AutomaticNewWindowPosition::AfterFocused ? "new windows after the focused one"
                                                              : "new windows last";
}

[[noreturn]] void Fail(const std::string& failure, const std::string& trace) {
  std::fprintf(stderr, "FAILED: %s\n%s", failure.c_str(), trace.c_str());
  std::exit(1);
}

uint64_t Hash(const std::string& bytes) {
  uint64_t hash = 1469598103934665603ull;
  for (unsigned char c : bytes) hash = (hash ^ c) * 1099511628211ull;
  return hash;
}

// Breadth first from every layout's empty workspace: each state is checked
// once, each step every time it is taken.
void RunExhaustiveChecks(int windows, int depth) {
  const auto started = std::chrono::steady_clock::now();
  size_t states = 0;
  size_t steps = 0;
  for (AutomaticNewWindowPosition position :
       {AutomaticNewWindowPosition::LastSlot, AutomaticNewWindowPosition::AfterFocused}) {
    g_settings = SettingsState{};
    g_settings.automaticNewWindowPosition = position;
    // A state to expand, by how to reach it: workspaces are rebuilt when
    // expanded, so a level costs its traces' memory, not its workspaces'.
    struct Node {
      std::vector<Op> trace;
      TileLayout start;
    };
    std::vector<Node> frontier;
    std::unordered_set<uint64_t> seen;
    for (TileLayout layout : kLayouts) {
      Workspace empty;
      empty.SetLayout(layout);
      seen.insert(Hash(WorkspaceInspector::Fingerprint(empty)));
      frontier.push_back({{}, layout});
    }
    for (int level = 0; level < depth && !frontier.empty(); ++level) {
      std::vector<Node> next;
      for (const Node& node : frontier) {
        Workspace ws;
        ws.SetLayout(node.start);
        for (const Op& op : node.trace) Apply(ws, op, nullptr);
        for (const Op& op : Enumerate(ws, windows)) {
          Workspace child = ws;
          Verdict verdict;
          Apply(child, op, &verdict);
          ++steps;
          CheckStep(ws, child, op, verdict);
          const bool fresh = seen.insert(Hash(WorkspaceInspector::Fingerprint(child))).second;
          if (fresh) {
            ++states;
            CheckState(child, verdict);
          }
          if (!verdict.failure.empty()) {
            std::vector<Op> trace = node.trace;
            trace.push_back(op);
            Fail(verdict.failure + " (" + PositionName(position) + ")",
                 Trace(trace, std::string("empty ") + kLayoutNames[static_cast<int>(node.start)]));
          }
          if (fresh && level + 1 < depth) {
            std::vector<Op> trace = node.trace;
            trace.push_back(op);
            next.push_back({std::move(trace), node.start});
          }
        }
      }
      frontier = std::move(next);
    }
  }
  g_settings = SettingsState{};
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::printf("Passed exhaustive model checks: %zu states, %zu steps, up to %d operations on %d windows (%.1f s).\n",
              states, steps, depth, windows, seconds);
}

// Replays `trace` from an empty workspace in `start`, skipping steps that
// don't apply. The first rule broken, if any.
std::string Replay(const std::vector<Op>& trace, TileLayout start) {
  Workspace ws;
  ws.SetLayout(start);
  for (const Op& op : trace) {
    Workspace before = ws;
    Verdict verdict;
    if (!Apply(ws, op, &verdict)) continue;
    CheckStep(before, ws, op, verdict);
    CheckState(ws, verdict);
    if (!verdict.failure.empty()) return verdict.failure;
  }
  return {};
}

// Long random sequences. A failing one is shrunk: steps are dropped while the
// same rule still breaks.
void RunRandomChecks(int windows, int runs, int length) {
  const auto started = std::chrono::steady_clock::now();
  std::mt19937 rng(20261210);
  size_t steps = 0;
  for (int run = 0; run < runs; ++run) {
    g_settings = SettingsState{};
    g_settings.automaticNewWindowPosition =
        run % 2 ? AutomaticNewWindowPosition::AfterFocused : AutomaticNewWindowPosition::LastSlot;
    const TileLayout start = kLayouts[run % std::size(kLayouts)];
    Workspace ws;
    ws.SetLayout(start);
    std::vector<Op> trace;
    for (int step = 0; step < length; ++step) {
      const std::vector<Op> ops = Enumerate(ws, windows);
      if (ops.empty()) break;
      const Op op = ops[std::uniform_int_distribution<size_t>(0, ops.size() - 1)(rng)];
      Workspace before = ws;
      Verdict verdict;
      Apply(ws, op, &verdict);
      ++steps;
      trace.push_back(op);
      CheckStep(before, ws, op, verdict);
      CheckState(ws, verdict);
      if (verdict.failure.empty()) continue;
      const std::string failure = verdict.failure;
      for (bool shrunk = true; shrunk;) {
        shrunk = false;
        for (size_t i = 0; i < trace.size(); ++i) {
          std::vector<Op> shorter = trace;
          shorter.erase(shorter.begin() + static_cast<std::ptrdiff_t>(i));
          if (Replay(shorter, start) == failure) {
            trace = std::move(shorter);
            shrunk = true;
            break;
          }
        }
      }
      Fail(failure + " (" + PositionName(g_settings.automaticNewWindowPosition) + ", random run " +
               std::to_string(run) + ")",
           Trace(trace, std::string("empty ") + kLayoutNames[static_cast<int>(start)]));
    }
  }
  g_settings = SettingsState{};
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::printf("Passed random model checks: %d runs, %zu steps on %d windows (%.1f s).\n", runs, steps, windows,
              seconds);
}

// --- Several workspaces ------------------------------------------------------
// Two desktops on two monitors, driven through the repository and the code
// that moves a window between workspaces (Reconcile::MigrateManagedWindow,
// ForgetWindow).

constexpr int kKeys = 4;

DesktopMonitorKey KeyAt(int index) {
  DesktopMonitorKey key;
  key.desktopId = GUID{0x10000000ul + static_cast<unsigned long>(index / 2), 0, 0, {}};
  key.monitor.deviceId = L"\\\\.\\DISPLAY" + std::to_wstring(index % 2 + 1);
  return key;
}

std::string KeyName(int index) {
  return "desktop " + std::to_string(index / 2 + 1) + " monitor " + std::to_string(index % 2 + 1);
}

enum class Scope {
  Workspace,  // `op` on workspace `key`.
  Move,       // The window is seen on `key`'s desktop and monitor.
  Forget,     // The window is destroyed.
  StaleSave,  // The window moves to `key`; then a copy loaded before that is saved where it was.
  Displays,   // The connected monitors become those in the bits of `key`.
};

struct RepoOp {
  Scope scope;
  Op op;
  int key = 0;
};

std::string Describe(const RepoOp& step) {
  const std::string w = std::to_string(step.op.window + 1);
  switch (step.scope) {
    case Scope::Workspace: return KeyName(step.key) + ": " + Describe(step.op);
    case Scope::Move: return "move " + w + " to " + KeyName(step.key);
    case Scope::Forget: return "destroy " + w;
    case Scope::StaleSave: return "move " + w + " to " + KeyName(step.key) + ", then save an old copy of where it was";
    case Scope::Displays: return step.key == 3 ? "connect both monitors" : "leave only monitor " + std::to_string(step.key);
  }
  return "?";
}

std::vector<int> OwnerIndexes(HWND hwnd) {
  const auto owner = g_workspaces.OwnerOf(hwnd);
  for (int k = 0; owner && k < kKeys; ++k) {
    if (*owner == KeyAt(k)) return {k};
  }
  return {};
}

Workspace LoadAt(int key) {
  Workspace ws;
  g_workspaces.Load(KeyAt(key), &ws);
  return ws;
}

// The monitors in the bits of `mask`: 1 for the first, 2 for the second.
std::vector<Model::MonitorId> Monitors(int mask) {
  std::vector<Model::MonitorId> monitors;
  for (int m = 0; m < 2; ++m) {
    if (mask & (1 << m)) monitors.push_back(KeyAt(m).monitor);
  }
  return monitors;
}

int ConnectedMask() {
  int mask = 0;
  for (const Model::MonitorId& monitor : g_wm.displays.connected) mask |= monitor == KeyAt(0).monitor ? 1 : 2;
  return mask;
}

bool IsConnected(int key) { return ConnectedMask() & (1 << (key % 2)); }

bool IsAdmission(Kind kind) {
  return kind == Kind::Admit || kind == Kind::AdmitAfter || kind == Kind::AdmitFloating ||
         kind == Kind::AdmitMinimized || kind == Kind::AdmitMaximized;
}

bool RepoApplicable(const RepoOp& step) {
  if (step.scope == Scope::Displays) return step.key != ConnectedMask();
  // Nothing happens on a monitor that isn't there.
  if (step.scope != Scope::Forget && !IsConnected(step.key)) return false;
  const std::vector<int> owners = step.op.window >= 0 ? OwnerIndexes(WindowAt(step.op.window)) : std::vector<int>{};
  const bool foreign = std::ranges::find(owners, step.key) == owners.end();
  switch (step.scope) {
    case Scope::Workspace:
      if (step.op.window >= 0 && (IsAdmission(step.op.kind) ? !owners.empty() : owners != std::vector{step.key})) {
        return false;
      }
      return Applicable(LoadAt(step.key), step.op);
    case Scope::Move: return owners.size() == 1 && foreign;
    case Scope::Forget: return !owners.empty();
    case Scope::StaleSave:  // Pins never move.
      return owners.size() == 1 && foreign && !LoadAt(owners.front()).Find(WindowAt(step.op.window))->pinned;
    case Scope::Displays: break;
  }
  return false;
}

std::vector<RepoOp> EnumerateRepo(int windows) {
  std::vector<RepoOp> steps;
  auto offer = [&](const RepoOp& step) {
    if (RepoApplicable(step)) steps.push_back(step);
  };
  for (int k = 0; k < kKeys; ++k) {
    for (const Op& op : Enumerate(LoadAt(k), windows)) offer({Scope::Workspace, op, k});
  }
  for (int w = 0; w < windows; ++w) {
    offer({Scope::Forget, {Kind::Close, w}});
    for (int k = 0; k < kKeys; ++k) {
      offer({Scope::Move, {Kind::Close, w}, k});
      offer({Scope::StaleSave, {Kind::Close, w}, k});
    }
  }
  for (int mask = 1; mask <= 3; ++mask) offer({Scope::Displays, {Kind::Close}, mask});
  return steps;
}

std::vector<HWND> TiledWithout(const Workspace& ws, HWND hwnd) {
  std::vector<HWND> tiled = ws.TiledWindows();
  std::erase(tiled, hwnd);
  return tiled;
}

// What a window takes with it to another workspace.
bool KeepsItself(const WindowRecord& a, const WindowRecord& b) {
  return a.pid == b.pid && a.state == b.state && a.suspensionReason == b.suspensionReason && a.pinned == b.pinned &&
         a.alwaysFloating == b.alwaysFloating && a.floatingFrame.has_value() == b.floatingFrame.has_value() &&
         (!a.floatingFrame || (EqualRect(&a.floatingFrame->rect, &b.floatingFrame->rect) &&
                               a.floatingFrame->dpi == b.floatingFrame->dpi)) &&
         a.constraints.valid == b.constraints.valid && a.constraints.minWidth == b.constraints.minWidth &&
         a.constraints.minHeight == b.constraints.minHeight;
}

// The monitors change to `mask`, from the workspaces in `before`. Windows stay on
// their desktop and move to a connected monitor. With both connected before, the
// other monitor coming straight back undoes it all.
void CheckDisplayChange(int mask, const Workspace (&before)[kKeys], int windows, Verdict& verdict) {
  const bool wereBoth = ConnectedMask() == 3;
  std::vector<std::vector<int>> owners;
  for (int w = 0; w < windows; ++w) owners.push_back(OwnerIndexes(WindowAt(w)));
  Reconcile::ApplyDisplayChange(Monitors(mask));
  for (int w = 0; w < windows; ++w) {
    const std::vector<int> now = OwnerIndexes(WindowAt(w));
    verdict.Require(now.size() == owners[w].size(), "a display change neither loses nor invents windows");
    if (now.empty() || owners[w].empty()) continue;
    verdict.Require(now.front() / 2 == owners[w].front() / 2, "a display change leaves windows on their desktop");
    verdict.Require(IsConnected(now.front()) || LoadAt(now.front()).Find(WindowAt(w))->pinned,
                    "windows are on a connected monitor");
  }
  if (!wereBoth || !verdict.failure.empty()) return;

  const WorkspaceRepository away = g_workspaces;
  const auto displays = g_wm.displays;
  Reconcile::ApplyDisplayChange(Monitors(3));
  for (int k = 0; k < kKeys; ++k) {
    const Workspace back = LoadAt(k);
    verdict.Require(back.Layout() == before[k].Layout(), "a monitor's round trip keeps each layout");
    verdict.Require(back.TiledWindows() == before[k].TiledWindows(), "a monitor's round trip keeps the window order");
    verdict.Require(PlanAll(back) == PlanAll(before[k]), "a monitor's round trip moves no tile");
    for (const auto& [hwnd, was] : before[k].Records()) {
      const WindowRecord* is = back.Find(hwnd);
      verdict.Require(is && KeepsItself(was, *is), "a monitor's round trip keeps each window as it was");
    }
  }
  verdict.Require(g_wm.displays.moves.empty(), "nothing is away once every monitor is back");
  g_workspaces = away;
  g_wm.displays = displays;
}

// Applies `step` and checks it. False when it doesn't apply.
bool ApplyRepo(const RepoOp& step, int windows, Verdict& verdict) {
  if (!RepoApplicable(step)) return false;
  Workspace before[kKeys];
  std::string printsBefore[kKeys];
  for (int k = 0; k < kKeys; ++k) {
    before[k] = LoadAt(k);
    printsBefore[k] = WorkspaceInspector::Fingerprint(before[k]);
  }
  const HWND hwnd = step.op.window >= 0 ? WindowAt(step.op.window) : nullptr;
  const std::vector<int> ownersBefore = hwnd ? OwnerIndexes(hwnd) : std::vector<int>{};
  const WindowRecord* old = hwnd && !ownersBefore.empty() ? before[ownersBefore.front()].Find(hwnd) : nullptr;
  std::vector<int> touched;

  switch (step.scope) {
    case Scope::Workspace: {
      Workspace ws = before[step.key];
      Apply(ws, step.op, &verdict);
      CheckStep(before[step.key], ws, step.op, verdict);
      g_workspaces.Save(KeyAt(step.key), ws);
      touched = {step.key};
      break;
    }
    case Scope::Move: {
      const int source = ownersBefore.front();
      Reconcile::MigrateManagedWindow(hwnd, KeyAt(step.key));
      if (old->pinned) {
        verdict.Require(OwnerIndexes(hwnd) == ownersBefore, "a pinned window stays with its workspace");
        break;
      }
      touched = {source, step.key};
      const Workspace target = LoadAt(step.key);
      const WindowRecord* moved = target.Find(hwnd);
      verdict.Require(OwnerIndexes(hwnd) == std::vector{step.key}, "a moved window belongs to where it was seen");
      verdict.Require(moved && KeepsItself(*old, *moved), "a moved window keeps its state, rules and frame");
      verdict.Require(LoadAt(source).TiledWindows() == TiledWithout(before[source], hwnd),
                      "the windows a moved window left keep their order");
      verdict.Require(TiledWithout(target, hwnd) == before[step.key].TiledWindows(),
                      "the windows a moved window joins keep their order");
      break;
    }
    case Scope::Forget:
      Reconcile::ForgetWindow(hwnd);
      verdict.Require(OwnerIndexes(hwnd).empty(), "a destroyed window is forgotten everywhere");
      touched = ownersBefore;
      break;
    case Scope::StaleSave: {
      const int source = ownersBefore.front();
      Reconcile::MigrateManagedWindow(hwnd, KeyAt(step.key));
      const std::string moved = WorkspaceInspector::Fingerprint(LoadAt(step.key));
      g_workspaces.Save(KeyAt(source), before[source]);
      verdict.Require(OwnerIndexes(hwnd) == std::vector{step.key}, "an out-of-date copy can't bring a moved window back");
      verdict.Require(WorkspaceInspector::Fingerprint(LoadAt(step.key)) == moved,
                      "saving an out-of-date copy leaves the window's new workspace alone");
      verdict.Require(LoadAt(source).TiledWindows() == TiledWithout(before[source], hwnd),
                      "the out-of-date copy is saved without the window that moved");
      touched = {source, step.key};
      break;
    }
    case Scope::Displays:
      CheckDisplayChange(step.key, before, windows, verdict);
      for (int k = 0; k < kKeys; ++k) CheckState(LoadAt(k), verdict);
      return true;
  }

  // The rest of the graph.
  for (int k = 0; k < kKeys; ++k) {
    const Workspace now = LoadAt(k);
    if (std::ranges::find(touched, k) == touched.end()) {
      verdict.Require(WorkspaceInspector::Fingerprint(now) == printsBefore[k], "a step leaves other workspaces alone");
    } else if (step.scope != Scope::Workspace) {
      for (const auto& [other, was] : before[k].Records()) {
        const WindowRecord* is = now.Find(other);
        if (other != hwnd) verdict.Require(is && KeepsItself(was, *is), "moving one window leaves the others alone");
      }
    }
    CheckState(now, verdict);
  }
  for (int w = 0; w < windows; ++w) {
    const HWND window = WindowAt(w);
    std::vector<int> holders;
    for (int k = 0; k < kKeys; ++k) {
      if (LoadAt(k).HasRecord(window)) holders.push_back(k);
    }
    verdict.Require(OwnerIndexes(window) == holders, "the owner index matches the workspaces");
    verdict.Require(holders.size() <= 1, "a window belongs to one workspace at most");
    if (window != hwnd) continue;
    const bool admitted = step.scope == Scope::Workspace && IsAdmission(step.op.kind);
    const bool removed = step.scope == Scope::Forget || (step.scope == Scope::Workspace && step.op.kind == Kind::Close);
    verdict.Require(holders.empty() == (removed || (ownersBefore.empty() && !admitted)),
                    "windows are neither lost nor invented");
  }
  return true;
}

void ResetRepository(int run) {
  g_workspaces = WorkspaceRepository{};
  g_settings = SettingsState{};
  g_settings.automaticNewWindowPosition =
      run % 2 ? AutomaticNewWindowPosition::AfterFocused : AutomaticNewWindowPosition::LastSlot;
  g_wm.displays = {.connected = Monitors(3)};
  for (int k = 0; k < kKeys; ++k) {
    Workspace ws;
    ws.SetLayout(kLayouts[(run + k * 3) % std::size(kLayouts)]);
    g_workspaces.Save(KeyAt(k), ws);
  }
}

std::string ReplayRepo(const std::vector<RepoOp>& trace, int run, int windows) {
  ResetRepository(run);
  for (const RepoOp& step : trace) {
    Verdict verdict;
    if (ApplyRepo(step, windows, verdict) && !verdict.failure.empty()) return verdict.failure;
  }
  return {};
}

std::string RepoStart(int run) {
  std::string out;
  for (int k = 0; k < kKeys; ++k) {
    out += (k ? ", " : "") + KeyName(k) + " " + kLayoutNames[static_cast<int>(kLayouts[(run + k * 3) % std::size(kLayouts)])];
  }
  return out;
}

void RunRepositoryChecks(int windows, int runs, int length) {
  const auto started = std::chrono::steady_clock::now();
  std::mt19937 rng(20261211);
  size_t steps = 0;
  for (int run = 0; run < runs; ++run) {
    ResetRepository(run);
    std::vector<RepoOp> trace;
    for (int i = 0; i < length; ++i) {
      const std::vector<RepoOp> options = EnumerateRepo(windows);
      if (options.empty()) break;
      const RepoOp step = options[std::uniform_int_distribution<size_t>(0, options.size() - 1)(rng)];
      Verdict verdict;
      ApplyRepo(step, windows, verdict);
      ++steps;
      trace.push_back(step);
      if (verdict.failure.empty()) continue;
      const std::string failure = verdict.failure;
      for (bool shrunk = true; shrunk;) {
        shrunk = false;
        for (size_t s = 0; s < trace.size(); ++s) {
          std::vector<RepoOp> shorter = trace;
          shorter.erase(shorter.begin() + static_cast<std::ptrdiff_t>(s));
          if (ReplayRepo(shorter, run, windows) == failure) {
            trace = std::move(shorter);
            shrunk = true;
            break;
          }
        }
      }
      std::string text = "  start: " + RepoStart(run) + "\n";
      for (const RepoOp& s : trace) text += "  " + Describe(s) + "\n";
      Fail(failure + " (" + PositionName(g_settings.automaticNewWindowPosition) + ", repository run " +
               std::to_string(run) + ")",
           text);
    }
  }
  g_workspaces = WorkspaceRepository{};
  g_settings = SettingsState{};
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::printf("Passed repository checks: %d runs, %zu steps on %d windows in %d workspaces (%.1f s).\n", runs, steps,
              windows, kKeys, seconds);
}

// --- Display changes ---------------------------------------------------------
// What users see when a monitor is replaced, unplugged and plugged back in, on
// one desktop (Reconcile::ApplyDisplayChange). Monitor IDs only, no hardware.

DesktopMonitorKey On(const wchar_t* monitor) { return {GUID{0x7A7F68BB}, {monitor}}; }

void Connect(std::initializer_list<const wchar_t*> monitors) {
  std::vector<Model::MonitorId> connected;
  for (const wchar_t* monitor : monitors) connected.push_back({monitor});
  Reconcile::ApplyDisplayChange(connected);
}

void StartConnected(std::initializer_list<const wchar_t*> monitors) {
  g_workspaces = WorkspaceRepository{};
  g_wm.displays = {};
  g_wm.windows.clear();
  for (const wchar_t* monitor : monitors) g_wm.displays.connected.push_back({monitor});
}

Workspace Load(const wchar_t* monitor) {
  Workspace workspace;
  g_workspaces.Load(On(monitor), &workspace);
  return workspace;
}

// A BSP workspace of windows `first`, `first + 1` and `first + 2`: the first
// above the second, and the third on the right, narrower than half.
Workspace ThreeTiles(int first) {
  Workspace workspace;
  workspace.SetLayout(TileLayout::Bsp);
  workspace.AdmitTiled(NewRecord(first));
  workspace.AdmitTiled(NewRecord(first + 2));
  workspace.AdmitTiled(NewRecord(first + 1), WindowAt(first));
  workspace.StepTiledSize(kAreas[0], kGap, workspace.TiledIndex(WindowAt(first + 2)), false, 10);
  return workspace;
}

void RunDisplayChangeChecks() {
  int checks = 0;
  auto check = [&](bool passed, const char* message) {
    if (!passed) Fail(message, "  display change scenario\n");
    ++checks;
  };
  g_settings = SettingsState{};
  const Workspace tiles = ThreeTiles(0);
  const std::vector<HWND> order = tiles.TiledWindows();
  auto sameTiles = [](const Workspace& a, const Workspace& b) {
    return a.Layout() == b.Layout() && a.TiledWindows() == b.TiledWindows() && PlanAll(a) == PlanAll(b);
  };
  check(order == std::vector{WindowAt(0), WindowAt(1), WindowAt(2)}, "seed three BSP tiles");

  // One monitor replaced by another and back, as when a laptop's screen gives way
  // to an external one.
  StartConnected({L"A"});
  g_workspaces.Save(On(L"A"), tiles);
  Connect({L"B"});
  check(sameTiles(Load(L"B"), tiles), "a replacement monitor takes over the tiles, splits included");
  check(Load(L"A").RecordCount() == 0, "nothing stays behind on the monitor that is gone");
  Connect({L"A"});
  check(sameTiles(Load(L"A"), tiles), "the tiles are the same once the first monitor is back");

  StartConnected({L"A"});
  Workspace floating;
  floating.SetLayout(TileLayout::Floating);
  floating.AdmitTiled(NewRecord(0));
  g_workspaces.Save(On(L"A"), floating);
  Workspace ownOfB;
  ownOfB.SetLayout(TileLayout::Columns);
  g_workspaces.Save(On(L"B"), ownOfB);
  Connect({L"B"});
  check(Load(L"B").Layout() == TileLayout::Floating && !Load(L"B").Find(WindowAt(0))->pendingFloatingPlacement,
        "a Floating workspace stays Floating, its windows where they are");
  Connect({L"A", L"B"});
  check(Load(L"A").Layout() == TileLayout::Floating && Load(L"A").HasRecord(WindowAt(0)) &&
            Load(L"B").Layout() == TileLayout::Columns && Load(L"B").RecordCount() == 0,
        "back home, each monitor has its own layout again");

  // What the user changes meanwhile stays changed.
  StartConnected({L"A", L"B"});
  g_workspaces.Save(On(L"A"), tiles);
  Connect({L"B"});
  Workspace changed = Load(L"B");
  changed.SwapTiled(WindowAt(0), WindowAt(2));
  g_workspaces.Save(On(L"B"), changed);
  Connect({L"A", L"B"});
  check(sameTiles(Load(L"A"), changed), "a swap made on the other monitor is kept");

  // Windows minimizes the windows of a monitor it loses, and restores them later.
  StartConnected({L"A", L"B"});
  g_workspaces.Save(On(L"A"), tiles);
  Connect({L"B"});
  Workspace minimized = Load(L"B");
  for (HWND hwnd : order) minimized.Suspend(hwnd, SuspensionReason::Minimized);
  g_workspaces.Save(On(L"B"), minimized);
  Connect({L"A", L"B"});
  check(sameTiles(Load(L"A"), tiles), "tiles minimized with their monitor return to their places");

  // Both monitors have windows.
  const Workspace others = ThreeTiles(3);
  for (const bool afterFocused : {false, true}) {
    g_settings.automaticNewWindowPosition =
        afterFocused ? AutomaticNewWindowPosition::AfterFocused : AutomaticNewWindowPosition::LastSlot;
    StartConnected({L"B", L"A"});
    g_workspaces.Save(On(L"A"), tiles);
    Workspace columns;
    columns.SetLayout(TileLayout::Columns);
    columns.AdmitTiled(NewRecord(3));
    columns.AdmitTiled(NewRecord(4));
    columns.RememberFocusedWindow(WindowAt(3));
    g_workspaces.Save(On(L"B"), columns);
    Connect({L"B"});
    std::vector<HWND> expected{WindowAt(3), WindowAt(4)};
    expected.insert(afterFocused ? expected.begin() + 1 : expected.end(), order.begin(), order.end());
    check(Load(L"B").TiledWindows() == expected, "windows join another monitor's in their order, where new ones go");
  }
  g_settings = SettingsState{};
  StartConnected({L"B", L"A"});
  g_workspaces.Save(On(L"A"), tiles);
  g_workspaces.Save(On(L"B"), others);
  Connect({L"B"});
  check(Load(L"B").ActiveCount() == 6, "both workspaces' windows are tiled together");
  Workspace joinedB = Load(L"B");
  joinedB.Float(WindowAt(1));  // As when it no longer fits.
  g_workspaces.Save(On(L"B"), joinedB);
  Connect({L"B", L"A"});
  check(sameTiles(Load(L"A"), tiles) && sameTiles(Load(L"B"), others),
        "each monitor has its own tiles again, a window floated for lack of room included");

  // A window closed, and one the user moved away, don't come back.
  Connect({L"B"});
  Reconcile::ForgetWindow(WindowAt(0));
  DesktopMonitorKey elsewhere = On(L"B");
  elsewhere.desktopId.Data1 = 0xFCF9659D;
  Reconcile::MigrateManagedWindow(WindowAt(1), elsewhere);
  Connect({L"B", L"A"});
  check(Load(L"A").TiledWindows() == std::vector{WindowAt(2)} && g_workspaces.OwnerOf(WindowAt(1)) == elsewhere &&
            !g_workspaces.IsTracked(WindowAt(0)),
        "a returning monitor takes back neither closed windows nor ones the user moved");

  // Nor does it take one dragged to a third monitor.
  StartConnected({L"B", L"A", L"C"});
  g_workspaces.Save(On(L"A"), tiles);
  g_workspaces.Save(On(L"B"), others);
  Connect({L"B", L"C"});
  Reconcile::MigrateManagedWindow(WindowAt(1), On(L"C"));
  Connect({L"B", L"A", L"C"});
  check(g_workspaces.OwnerOf(WindowAt(1)) == On(L"C") && Load(L"A").ActiveCount() == 2,
        "a window the user moved to another monitor stays there");

  // Monitors failing one after the other, back in either order. The first one's
  // windows join the second's, and leave with them.
  for (const bool firstBackFirst : {true, false}) {
    StartConnected({L"B", L"A", L"C"});
    g_workspaces.Save(On(L"A"), tiles);
    g_workspaces.Save(On(L"B"), others);
    Workspace onC;
    onC.AdmitTiled(NewRecord(6));
    g_workspaces.Save(On(L"C"), onC);
    Connect({L"B", L"C"});
    check(Load(L"B").ActiveCount() == 6, "the first monitor's windows join the second's");
    Connect({L"C"});
    check(Load(L"C").ActiveCount() == 7, "every window is on the last monitor");
    if (firstBackFirst) Connect({L"C", L"A"});
    else Connect({L"C", L"B"});
    Connect({L"C", L"A", L"B"});
    check(sameTiles(Load(L"A"), tiles) && sameTiles(Load(L"B"), others) && Load(L"C").ActiveCount() == 1,
          "every monitor gets its own windows back");
  }
  StartConnected({L"A"});
  g_workspaces.Save(On(L"A"), tiles);
  Connect({L"B"});
  Connect({L"C"});
  check(sameTiles(Load(L"C"), tiles) && Load(L"B").RecordCount() == 0, "tiles follow from replacement to replacement");
  Connect({L"C", L"A"});
  check(sameTiles(Load(L"A"), tiles) && Load(L"C").RecordCount() == 0, "and return to the monitor they came from");

  // A monitor plugged into another port has another ID, but the same model in it.
  const wchar_t* const dell = L"IFACE:\\\\?\\DISPLAY#DEL40A3#4&1&0&UID1#{E6F0}";
  const wchar_t* const dellMoved = L"IFACE:\\\\?\\DISPLAY#DEL40A3#4&1&0&UID2#{E6F0}";
  const wchar_t* const dellThird = L"IFACE:\\\\?\\DISPLAY#DEL40A3#4&1&0&UID3#{E6F0}";
  const wchar_t* const lenovo = L"IFACE:\\\\?\\DISPLAY#LEN8AD7#4&1&0&UID3#{E6F0}";
  const wchar_t* const lenovoMoved = L"IFACE:\\\\?\\DISPLAY#LEN8AD7#4&1&0&UID1#{E6F0}";
  for (const bool hostHasWindows : {false, true}) {
    StartConnected({L"B", dell});
    g_workspaces.Save(On(dell), tiles);
    if (hostHasWindows) g_workspaces.Save(On(L"B"), others);
    DesktopMonitorKey unused = On(dell);  // A desktop with a layout and no windows.
    unused.desktopId.Data1 = 0xFCF9659D;
    g_workspaces.Save(unused, ownOfB);
    Connect({L"B"});
    Connect({L"B", lenovo});
    check(Load(L"B").ActiveCount() == (hostHasWindows ? 6u : 3u), "another model takes nothing back");
    Connect({L"B", lenovo, dellMoved});
    check(sameTiles(Load(dellMoved), tiles) && Load(L"B").RecordCount() == (hostHasWindows ? 3u : 0u) &&
              g_wm.displays.moves.empty(),
          "a monitor back on another port gets its tiles back");
    unused.monitor.deviceId = dellMoved;
    check(g_workspaces.LayoutOf(unused) == TileLayout::Columns, "and its layouts on the other desktops");
    Connect({L"B"});
    Connect({L"B", dell});
    check(sameTiles(Load(dell), tiles), "and again on its first port");
  }
  StartConnected({dell, lenovo});
  g_workspaces.Save(On(dell), tiles);
  g_workspaces.Save(On(lenovo), others);
  Connect({lenovoMoved, dellMoved});
  check(sameTiles(Load(dellMoved), tiles) && sameTiles(Load(lenovoMoved), others),
        "two monitors that swap ports keep their own tiles");

  StartConnected({dell, L"A"});
  g_workspaces.Save(On(dell), tiles);
  g_workspaces.Save(On(L"A"), others);
  Connect({L"C", dellMoved});
  check(sameTiles(Load(dellMoved), tiles) && sameTiles(Load(L"C"), others),
        "a monitor on another port doesn't stand in for one replaced at the same time");
  // The host of another monitor's windows changes port: they stay on it.
  StartConnected({L"A", dell});
  g_workspaces.Save(On(L"A"), tiles);
  Connect({dell});
  Connect({dellMoved});
  check(sameTiles(Load(dellMoved), tiles), "tiles stay with their stand-in as it changes port");
  Connect({dellMoved, L"A"});
  check(sameTiles(Load(L"A"), tiles) && Load(dellMoved).RecordCount() == 0, "and return from it");

  // Two of one model: the one still connected isn't the one that is back, but of
  // two that are away, either could be.
  StartConnected({dell, dellMoved});
  g_workspaces.Save(On(dell), others);
  g_workspaces.Save(On(dellMoved), tiles);
  Connect({dell});
  Connect({dell, dellThird});
  check(sameTiles(Load(dellThird), tiles) && sameTiles(Load(dell), others), "the only one of its model away is the one back");
  StartConnected({L"B", dell, dellMoved});
  g_workspaces.Save(On(dell), others);
  g_workspaces.Save(On(dellMoved), tiles);
  Connect({L"B"});
  Connect({L"B", dellThird});
  check(Load(dellThird).RecordCount() == 0 && Load(L"B").ActiveCount() == 6, "nothing is guessed between two of one model");
  Connect({L"B", dell, dellMoved});
  check(sameTiles(Load(dell), others) && sameTiles(Load(dellMoved), tiles), "and each still gets its own back on its port");
  StartConnected({});
  std::printf("Passed %d display change checks.\n", checks);
}

}  // namespace

int main() {
  const char* deepSetting = std::getenv("MULTIWM_DEEP_CHECKS");
  const bool deep = deepSetting && std::strcmp(deepSetting, "1") == 0;
  RunDisplayChangeChecks();
  RunExhaustiveChecks(3, deep ? 5 : 4);
  RunRandomChecks(4, deep ? 30000 : 2000, deep ? 150 : 80);
  RunRepositoryChecks(4, deep ? 5000 : 400, deep ? 150 : 80);
  return 0;
}
