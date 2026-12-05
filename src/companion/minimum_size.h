// Optional override of a window's native minimum tracking size.
// Part of the MultiWM Companion mod; follows placement.h for process matching.

namespace Companion {

static bool g_minimumSizeOptIn = true;
static std::vector<RuleMatchGroup> g_minimumSizeMatches;
static std::mutex g_minimumSizeWindowsMutex;  // Guards the two below.
static std::unordered_set<HWND> g_minimumSizeWindows;
// Whether a window class (by atom) gets the override. The match groups name
// only the app, this process's, and the class, so a class's answer never
// changes: the positioning hooks, which run on every move, decide each class
// once instead of matching every call.
static std::unordered_map<ATOM, bool> g_minimumSizeClassDecisions;

// Forgets each class's decision: the match list changed.
static void ForgetMinimumSizeDecisions() {
  const std::lock_guard lock(g_minimumSizeWindowsMutex);
  g_minimumSizeClassDecisions.clear();
}

static void LoadMinimumSizeSettings() {
  g_minimumSizeMatches.clear();
  ForgetMinimumSizeDecisions();
  const auto listMode = WindhawkUtils::StringSetting::make(L"minimumSizeMode");
  g_minimumSizeOptIn = wcscmp(listMode.get(), L"opt_out") != 0;
  auto trim = [](std::wstring text) {
    constexpr wchar_t whitespace[] = L" \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    return first == std::wstring::npos ? std::wstring{} : text.substr(first, text.find_last_not_of(whitespace) - first + 1);
  };
  constexpr int kBlankRowsEndingList = 4;
  for (int index = 0, blankRows = 0; blankRows < kBlankRowsEndingList; ++index) {
    const auto process = WindhawkUtils::StringSetting::make(L"minimumSizeWindows[%d].Match.Process", index);
    const auto windowClass = WindhawkUtils::StringSetting::make(L"minimumSizeWindows[%d].Match.Class", index);
    auto appName = trim(process.get());
    auto className = trim(windowClass.get());
    blankRows = appName.empty() && className.empty() ? blankRows + 1 : 0;
    if (appName.empty()) continue;
    RuleMatchGroup& match = g_minimumSizeMatches.emplace_back();
    match.process.values.push_back(std::move(appName));
    if (!className.empty()) match.windowClass.values.push_back(std::move(className));
  }
}

// Off only with Opt-In and an empty list: Opt-Out with no exceptions overrides
// every eligible window.
static bool IsMinimumSizeOverrideOn() {
  return !g_minimumSizeOptIn || !g_minimumSizeMatches.empty();
}

static LRESULT CALLBACK MinimumSizeSubclass(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, DWORD_PTR) {
  if (message == WM_NCDESTROY) {
    const std::lock_guard lock(g_minimumSizeWindowsMutex);
    g_minimumSizeWindows.erase(hwnd);
  }
  const LRESULT result = DefSubclassProc(hwnd, message, wparam, lparam);
  if (message == WM_GETMINMAXINFO && lparam && (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME)) {
    auto* limits = reinterpret_cast<MINMAXINFO*>(lparam);
    limits->ptMinTrackSize = SharedGeometry::kUnrestrictedMinimumTrackSize;
  }
  return result;
}

static void AttachMinimumSizeOverride(HWND hwnd, bool existing = false) {
  if (!IsMinimumSizeOverrideOn() || !hwnd) return;
  DWORD processId = 0;
  const DWORD threadId = GetWindowThreadProcessId(hwnd, &processId);
  if (processId != GetCurrentProcessId() || (threadId != GetCurrentThreadId() && !existing)) return;
  if (!(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) || SharedRules::RejectNonTopLevel(hwnd) ||
      SharedRules::RejectToolOrShellWindow(hwnd) || IsDesktopSwitcher(hwnd)) {
    return;
  }

  const ATOM classAtom = static_cast<ATOM>(GetClassLongPtrW(hwnd, GCW_ATOM));
  std::optional<bool> decided;
  {
    const std::lock_guard lock(g_minimumSizeWindowsMutex);
    if (g_minimumSizeWindows.count(hwnd)) return;
    if (const auto it = g_minimumSizeClassDecisions.find(classAtom); classAtom && it != g_minimumSizeClassDecisions.end()) {
      decided = it->second;
    }
  }
  if (!decided) {
    SharedRules::LazyWindowFacts facts(hwnd, CurrentProcessName);
    // Avalonia can enforce its own geometry. Keep the standalone mod's exception.
    const bool matches =
        std::any_of(g_minimumSizeMatches.begin(), g_minimumSizeMatches.end(), [&](const auto& match) {
          return SharedRules::MatchGroup(match, facts) == SharedRules::RuleMatch::Yes;
        });
    decided = !facts.ClassName().starts_with(L"Avalonia-") && matches == g_minimumSizeOptIn;
    if (classAtom) {
      const std::lock_guard lock(g_minimumSizeWindowsMutex);
      g_minimumSizeClassDecisions[classAtom] = *decided;
    }
  }
  if (!*decided) return;

  {
    const std::lock_guard lock(g_minimumSizeWindowsMutex);
    if (!g_minimumSizeWindows.insert(hwnd).second) return;
  }
  if (!WindhawkUtils::SetWindowSubclassFromAnyThread(hwnd, MinimumSizeSubclass, 0)) {
    const std::lock_guard lock(g_minimumSizeWindowsMutex);
    g_minimumSizeWindows.erase(hwnd);
  }
}

static BOOL CALLBACK AttachExistingMinimumSizeOverride(HWND hwnd, LPARAM) {
  DWORD processId = 0;
  GetWindowThreadProcessId(hwnd, &processId);
  if (processId == GetCurrentProcessId() && IsWindowVisible(hwnd) && !IsHungAppWindow(hwnd)) {
    AttachMinimumSizeOverride(hwnd, true);
  }
  return TRUE;
}

static void DetachMinimumSizeOverrides() {
  // The show hooks have been removed. Send to the remaining windows without
  // holding the lock, since a window may be handling destruction on its thread.
  std::unordered_set<HWND> windows;
  {
    const std::lock_guard lock(g_minimumSizeWindowsMutex);
    windows.swap(g_minimumSizeWindows);
    g_minimumSizeClassDecisions.clear();
  }
  for (HWND hwnd : windows) {
    DWORD processId = 0;
    GetWindowThreadProcessId(hwnd, &processId);
    if (processId == GetCurrentProcessId()) WindhawkUtils::RemoveWindowSubclassFromAnyThread(hwnd, MinimumSizeSubclass);
  }
}

}  // namespace Companion
