// Optional override of a window's native minimum tracking size.
// Part of the MultiWM Companion mod; follows placement.h for process matching.
// The window guard applies it (window_guard.h).

namespace Companion {

static bool g_minimumSizeOptIn = true;
static std::vector<RuleMatchGroup> g_minimumSizeMatches;

static void LoadMinimumSizeSettings() {
  g_minimumSizeMatches.clear();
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

// Whether `hwnd` gets the override while it is resizable. The match groups name
// only the app, this process's, and the class, so the answer never changes and
// is read once, as the guard goes on.
static bool OverridesMinimumSize(HWND hwnd) {
  if (!IsMinimumSizeOverrideOn()) return false;
  SharedRules::LazyWindowFacts facts(hwnd, CurrentProcessName);
  // Avalonia can enforce its own geometry. Keep the standalone mod's exception.
  const bool matches =
      std::any_of(g_minimumSizeMatches.begin(), g_minimumSizeMatches.end(), [&](const auto& match) {
        return SharedRules::MatchGroup(match, facts) == SharedRules::RuleMatch::Yes;
      });
  return !facts.ClassName().starts_with(L"Avalonia-") && matches == g_minimumSizeOptIn;
}

}  // namespace Companion
