// Window-rule vocabulary and matching, shared by MultiWM and MultiWM Companion.
//
// Both mods compile this file, so it may use only Windows and the C++ standard
// library, never a MultiWM chapter. The include guard (rather than #pragma once)
// keeps it safe when WHAM pastes it into a single generated file.

#ifndef MULTIWM_SHARED_WINDOW_RULES_H
#define MULTIWM_SHARED_WINDOW_RULES_H

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cwctype>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// What one command of a matching window rule does. The numeric values are part
// of the companion snapshot ABI (shared/companion_snapshot.h): append new
// values, never reorder. kWindowRuleCommands describes each.
enum class WindowRuleTreatment {
  Exclude,
  DefaultToFloating,
  AlwaysFloating,
  TraceToOwner,
  FloatingPlacementOverride,
  InitialPlacement,
  Minimize,
  KeepOnTop,
  Close,
  Tile,
  Maximize,
  MakeMaster,
  LeaveArrowKeysToApp,
  LeaveCloseKeyToApp,
};

// The events a rule's actions run on, as bits.
enum WindowRuleEvent : uint8_t {
  kRuleOnDiscovered = 1u << 0,   // MultiWM starts managing the window.
  kRuleOnTitleChange = 1u << 1,
  kRuleOnFocus = 1u << 2,
};

// How a rule field compares the window's text with its values. The numeric
// values are part of the companion snapshot ABI: append new values only.
enum class RuleTextMatch : uint8_t { Equals, Contains, Regex, NotEquals, NotContains, NotRegex };

// A compiled regular expression. MultiWM supplies one for every Regex and
// NotRegex field; the companion never does, so it can't decide those fields
// (SharedRules::RuleMatch::Unknown) and gives no hint instead.
class RuleRegex {
 public:
  virtual ~RuleRegex() = default;
  // True when the pattern matches anywhere in `text`; nothing when the search
  // couldn't finish (too complex for this text).
  virtual std::optional<bool> Search(const std::wstring& text) const = 0;
};

// One field of a match group: the window's app, class or title compared with
// `values`. No values means the field is blank and matches anything.
struct RuleTextCondition {
  RuleTextMatch match = RuleTextMatch::Equals;
  // Alternatives for Equals and Contains (and their negations, which then mean
  // none of them); a regular expression is a single pattern.
  std::vector<std::wstring> values;
  std::shared_ptr<const RuleRegex> regex;  // Compiled `values[0]`, MultiWM only.
  bool Blank() const { return values.empty(); }
  bool operator==(const RuleTextCondition& other) const {
    return match == other.match && values == other.values;
  }
};

// A window matches a group when every non-blank field matches it, and a rule
// when it matches any of the rule's groups.
struct RuleMatchGroup {
  RuleTextCondition process;
  RuleTextCondition windowClass;
  RuleTextCondition title;
  bool caseSensitive = false;
  bool Blank() const { return process.Blank() && windowClass.Blank() && title.Blank(); }
  bool operator==(const RuleMatchGroup&) const = default;
};

// What a command is, for everything that reads or writes one: settings, the
// companion snapshot, and the runtime.
struct WindowRuleCommandInfo {
  WindowRuleTreatment treatment;
  // A property's field under a rule's Properties, or an action's Action value.
  const wchar_t* settingName;
  // A property: MultiWM asks about it wherever it decides, for as long as the
  // window matches; Run On and Run Once don't apply. Otherwise an action: it
  // runs on the rule's events.
  bool property;
  bool discoveryOnly;  // An action that runs only when MultiWM starts managing a window.
  // Can change where or whether a new window first appears, so the companion
  // needs it to predict that.
  bool affectsFirstFrame;
};

// Every command, in WindowRuleTreatment order.
inline constexpr WindowRuleCommandInfo kWindowRuleCommands[] = {
    {WindowRuleTreatment::Exclude, L"Exclude", true, false, true},
    {WindowRuleTreatment::DefaultToFloating, L"float", false, false, true},
    {WindowRuleTreatment::AlwaysFloating, L"AlwaysFloat", true, false, true},
    {WindowRuleTreatment::TraceToOwner, L"DragMovesOwner", true, false, false},
    {WindowRuleTreatment::FloatingPlacementOverride, L"FloatingSize", true, false, true},
    {WindowRuleTreatment::InitialPlacement, L"move", false, true, true},
    {WindowRuleTreatment::Minimize, L"minimize", false, false, true},
    {WindowRuleTreatment::KeepOnTop, L"KeepOnTop", true, false, false},
    {WindowRuleTreatment::Close, L"close", false, false, true},
    {WindowRuleTreatment::Tile, L"tile", false, false, true},
    {WindowRuleTreatment::Maximize, L"maximize", false, false, true},
    {WindowRuleTreatment::MakeMaster, L"make_master", false, false, true},
    {WindowRuleTreatment::LeaveArrowKeysToApp, L"LeaveArrowKeysToApp", true, false, false},
    {WindowRuleTreatment::LeaveCloseKeyToApp, L"LeaveCloseKeyToApp", true, false, false},
};
static_assert([] {
  for (size_t i = 0; i < std::size(kWindowRuleCommands); ++i) {
    if (static_cast<size_t>(kWindowRuleCommands[i].treatment) != i) return false;
  }
  return true;
}(), "kWindowRuleCommands lists every WindowRuleTreatment, in order");

inline const WindowRuleCommandInfo& RuleCommandInfo(WindowRuleTreatment treatment) {
  return kWindowRuleCommands[static_cast<size_t>(treatment)];
}

// The action an Action value names, ignoring case, or nullptr ("none" and unknown).
inline const WindowRuleCommandInfo* FindRuleAction(const std::wstring& settingName) {
  for (const WindowRuleCommandInfo& info : kWindowRuleCommands) {
    if (!info.property && _wcsicmp(settingName.c_str(), info.settingName) == 0) return &info;
  }
  return nullptr;
}

inline bool IsRuleProperty(WindowRuleTreatment treatment) {
  return RuleCommandInfo(treatment).property;
}

namespace SharedRules {

// Shell surfaces MultiWM never manages, whatever the rules say.
inline constexpr const wchar_t* kIgnoredWindowClasses[] = {
    L"Progman",
    L"WorkerW",
    L"Shell_TrayWnd",
    L"Shell_SecondaryTrayWnd",
    L"Windows.UI.Core.CoreWindow",
    L"OperationStatusWindow",
    // DWM's stand-in for a hung app's window. MultiWM follows it through the
    // hung window instead (Platform::Windows::GhostWindowOf).
    L"Ghost",
};

inline bool IsIgnoredWindowClass(const wchar_t* className) {
  if (!className) return false;
  for (const wchar_t* ignored : kIgnoredWindowClasses) {
    if (_wcsicmp(className, ignored) == 0) return true;
  }
  return false;
}

// Why `hwnd` can't be a managed top-level window, or nullptr: it isn't its own
// root, is owned, or is a child. The first shape check in both mods.
inline const char* RejectNonTopLevel(HWND hwnd) {
  if (GetAncestor(hwnd, GA_ROOT) != hwnd || GetWindow(hwnd, GW_OWNER)) return "child or owned window";
  if (GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) return "child window";
  return nullptr;
}

// Why `hwnd` is a tool window or shell surface MultiWM never manages, or nullptr.
inline const char* RejectToolOrShellWindow(HWND hwnd) {
  if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return "tool window";
  wchar_t className[64];
  if (GetClassNameW(hwnd, className, ARRAYSIZE(className)) && IsIgnoredWindowClass(className)) {
    return "shell window";
  }
  return nullptr;
}

// The file name of `process`'s executable ("notepad.exe"), or empty when it
// can't be read. Both mods read it this way, so a process rule matches the same
// windows in each, even for paths longer than MAX_PATH.
inline std::wstring ProcessImageFileName(HANDLE process) {
  std::wstring path(32768, L'\0');
  DWORD length = static_cast<DWORD>(path.size());
  if (!QueryFullProcessImageNameW(process, 0, path.data(), &length)) return {};
  path.resize(length);
  const size_t slash = path.find_last_of(L"\\/");
  return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

inline bool EqualsInsensitive(const std::wstring& a, const std::wstring& b) {
  return _wcsicmp(a.c_str(), b.c_str()) == 0;
}

inline bool ContainsInsensitive(const std::wstring& text, const std::wstring& needle) {
  if (needle.empty()) return false;
  return std::search(
             text.begin(), text.end(), needle.begin(), needle.end(),
             [](wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }) != text.end();
}

// The window properties a rule can match, each read on first use and then
// cached. Reading the process name can be costly (MultiWM opens the process), so
// rules that don't name a process never pay for it.
//
// The title is read with InternalGetWindowText, which never sends WM_GETTEXT.
// For another process's window that is what GetWindowText returns anyway; inside
// the window's own process it keeps application code from running mid-hook.
class LazyWindowFacts {
 public:
  using ProcessNameReader = std::wstring (*)(HWND);

  LazyWindowFacts(HWND hwnd, ProcessNameReader readProcessName)
      : hwnd_(hwnd), readProcessName_(readProcessName) {}

  HWND Window() const { return hwnd_; }

  const std::wstring& ClassName() {
    if (!haveClass_) {
      wchar_t buffer[256]{};
      if (GetClassNameW(hwnd_, buffer, ARRAYSIZE(buffer))) className_ = buffer;
      haveClass_ = true;
    }
    return className_;
  }

  // Up to kMaxTitleLength characters, which bounds the time a regular
  // expression can take. A longer title is cut there (TitleCut).
  static constexpr int kMaxTitleLength = 2047;
  const std::wstring& Title() {
    if (!haveTitle_) {
      title_.resize(kMaxTitleLength + 1);
      const int length = std::max(0, InternalGetWindowText(hwnd_, title_.data(), kMaxTitleLength + 1));
      title_.resize(static_cast<size_t>(length));
      titleCut_ = length >= kMaxTitleLength;
      haveTitle_ = true;
    }
    return title_;
  }
  // True when the title may go on past what Title() holds: no comparison can
  // then be decided from it.
  bool TitleCut() {
    Title();
    return titleCut_;
  }

  const std::wstring& ProcessName() {
    if (!haveProcess_) {
      if (readProcessName_) processName_ = readProcessName_(hwnd_);
      haveProcess_ = true;
    }
    return processName_;
  }

 private:
  HWND hwnd_;
  ProcessNameReader readProcessName_;
  std::wstring className_;
  std::wstring title_;
  std::wstring processName_;
  bool haveClass_ = false;
  bool haveTitle_ = false;
  bool titleCut_ = false;
  bool haveProcess_ = false;
};

inline bool ContainsSensitive(const std::wstring& text, const std::wstring& needle) {
  return !needle.empty() && text.find(needle) != std::wstring::npos;
}

// Whether a rule matches a window. Unknown where a regular expression can't
// be evaluated (the companion's copy of the rules, or a search that couldn't
// finish) or a title was cut off; MultiWM treats Unknown as No.
enum class RuleMatch { No, Yes, Unknown };

// `appName`: `text` is an app's file name, which also matches without ".exe"
// ("msedge" matches msedge.exe).
inline RuleMatch MatchCondition(const RuleTextCondition& condition, const std::wstring& text, bool caseSensitive,
                                bool appName = false) {
  auto any = [&](auto&& test) {
    return std::any_of(condition.values.begin(), condition.values.end(), test);
  };
  auto same = [&](const std::wstring& a, const std::wstring& b) {
    return caseSensitive ? a == b : EqualsInsensitive(a, b);
  };
  constexpr size_t kExeLength = 4;
  const bool exe = appName && text.size() > kExeLength &&
                   _wcsicmp(text.c_str() + text.size() - kExeLength, L".exe") == 0;
  bool hit = false;
  switch (condition.match) {
    case RuleTextMatch::Equals:
    case RuleTextMatch::NotEquals:
      hit = any([&](const std::wstring& value) {
        return same(text, value) || (exe && same(text.substr(0, text.size() - kExeLength), value));
      });
      break;
    case RuleTextMatch::Contains:
    case RuleTextMatch::NotContains:
      hit = any([&](const std::wstring& value) {
        return caseSensitive ? ContainsSensitive(text, value) : ContainsInsensitive(text, value);
      });
      break;
    case RuleTextMatch::Regex:
    case RuleTextMatch::NotRegex:
      if (!condition.regex) return RuleMatch::Unknown;
      if (const std::optional<bool> found = condition.regex->Search(text)) {
        hit = *found;
        break;
      }
      return RuleMatch::Unknown;  // Neither "matches" nor "doesn't match" is known.
  }
  const bool negated = condition.match == RuleTextMatch::NotEquals ||
                       condition.match == RuleTextMatch::NotContains || condition.match == RuleTextMatch::NotRegex;
  return hit != negated ? RuleMatch::Yes : RuleMatch::No;
}

// A group matches when every non-blank field does. Cheapest observation first;
// the process name is last because reading it can be costly. A group with an
// app field never matches a window whose app name couldn't be read.
inline RuleMatch MatchGroup(const RuleMatchGroup& group, LazyWindowFacts& facts) {
  if (group.Blank()) return RuleMatch::No;
  bool unknown = false;
  auto field = [&](const RuleTextCondition& condition, auto&& read, bool appName = false) {
    if (condition.Blank()) return true;
    const std::wstring& text = read();
    // An app name Windows couldn't give matches no comparison: "is not
    // keep.exe" mustn't claim a window whose app is unknown.
    if (appName && text.empty()) return false;
    const RuleMatch result = MatchCondition(condition, text, group.caseSensitive, appName);
    unknown |= result == RuleMatch::Unknown;
    return result != RuleMatch::No;
  };
  // A cut-off title can't decide a comparison: "doesn't contain" could miss
  // text past the cut, "contains" could find it only there.
  auto title = [&] {
    if (group.title.Blank()) return true;
    if (facts.TitleCut()) {
      unknown = true;
      return true;
    }
    return field(group.title, [&]() -> const std::wstring& { return facts.Title(); });
  };
  if (!field(group.windowClass, [&]() -> const std::wstring& { return facts.ClassName(); }) || !title() ||
      !field(group.process, [&]() -> const std::wstring& { return facts.ProcessName(); }, true)) {
    return RuleMatch::No;
  }
  return unknown ? RuleMatch::Unknown : RuleMatch::Yes;
}

// A rule matches when any of its groups does. `Rule` is any type with a
// `matchGroups` vector.
template <class Rule>
RuleMatch MatchRule(const Rule& rule, LazyWindowFacts& facts) {
  bool unknown = false;
  for (const RuleMatchGroup& group : rule.matchGroups) {
    const RuleMatch result = MatchGroup(group, facts);
    if (result == RuleMatch::Yes) return RuleMatch::Yes;
    unknown |= result == RuleMatch::Unknown;
  }
  return unknown ? RuleMatch::Unknown : RuleMatch::No;
}

template <class Rule>
bool RuleMatchesWindow(const Rule& rule, LazyWindowFacts& facts) {
  return MatchRule(rule, facts) == RuleMatch::Yes;
}

// True when `rule` is asked about as the window is admitted: every property,
// and actions whose rule runs when a window is discovered.
template <class Rule>
bool AppliesAtDiscovery(const Rule& rule) {
  return IsRuleProperty(rule.treatment) || (rule.events & kRuleOnDiscovered) != 0;
}

// The first rule with `treatment` that applies at discovery and matches the
// window, or nullptr. `Rule` also needs `treatment` and `events` members.
template <class Rule>
const Rule* FindFirstMatchingRule(
    const std::vector<Rule>& rules, WindowRuleTreatment treatment, LazyWindowFacts& facts) {
  for (const Rule& rule : rules) {
    if (rule.treatment == treatment && AppliesAtDiscovery(rule) && RuleMatchesWindow(rule, facts)) return &rule;
  }
  return nullptr;
}

// True when the Float and Tile commands that run as a window is discovered
// float it: as for every kind of command, the first matching one wins, so a
// Tile rule above a Float rule makes an exception to it.
template <class Rule>
bool FloatsAtDiscovery(const std::vector<Rule>& rules, LazyWindowFacts& facts) {
  for (const Rule& rule : rules) {
    const bool isFloat = rule.treatment == WindowRuleTreatment::DefaultToFloating;
    if ((isFloat || rule.treatment == WindowRuleTreatment::Tile) && AppliesAtDiscovery(rule) &&
        RuleMatchesWindow(rule, facts)) {
      return isFloat;
    }
  }
  return false;
}

// True when some rule can't be decided for the window (RuleMatch::Unknown).
template <class Rule>
bool AnyRuleUndecided(const std::vector<Rule>& rules, LazyWindowFacts& facts) {
  return std::any_of(rules.begin(), rules.end(),
                     [&](const Rule& rule) { return MatchRule(rule, facts) == RuleMatch::Unknown; });
}

}  // namespace SharedRules

#endif  // MULTIWM_SHARED_WINDOW_RULES_H
