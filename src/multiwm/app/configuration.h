// Settings parsing and loading.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace Configuration {

// Records a setting this load couldn't use, as one short toast line
// (SettingsState::problems). The detail is logged where it was found.
// Text that doesn't fit is cut off rather than dropped; a caller quoting a
// user's value shortens it first (ShortenedSettingValue), so the cut never
// takes the part saying what is wrong.
static void NoteSettingProblem(PCWSTR format, ...) {
  wchar_t text[160]{};
  va_list args;
  va_start(args, format);
  _vsnwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, format, args);
  va_end(args);
  if (*text) g_settings.problems.emplace_back(text);
}

// A user's setting value as a toast quotes it: at most 24 characters, else
// its first 23 and an ellipsis.
static std::wstring ShortenedSettingValue(PCWSTR value) {
  constexpr size_t kMaxQuoted = 24;
  std::wstring text = value ? value : L"";
  if (text.size() > kMaxQuoted) {
    text.resize(kMaxQuoted - 1);
    text += L'…';
  }
  return text;
}

UINT ParseModifiers(PCWSTR str) {
  UINT modifiers = 0;
  if (wcsstr(str, L"alt")) modifiers |= MOD_ALT;
  if (wcsstr(str, L"ctrl")) modifiers |= MOD_CONTROL;
  if (wcsstr(str, L"shift")) modifiers |= MOD_SHIFT;
  if (wcsstr(str, L"win")) modifiers |= MOD_WIN;
  return modifiers;
}

static bool TryParseLayoutSetting(PCWSTR str, TileLayout* outLayout) {
  if (!str || !outLayout) return false;
  for (size_t index = 0; index < std::size(kLayoutNames); ++index) {
    if (wcscmp(str, kLayoutNames[index].setting) == 0) {
      *outLayout = static_cast<TileLayout>(index);
      return true;
    }
  }
  return false;
}

TileLayout ParseLayoutSetting(PCWSTR str) {
  TileLayout layout = TileLayout::MasterStack;
  TryParseLayoutSetting(str, &layout);
  return layout;
}

// `label` names the hotkey in the toast for an invalid key.
template <typename T, typename Parser>
T ReadHotkeySetting(PCWSTR name, PCWSTR label, Parser parser) {
  auto value = WindhawkUtils::StringSetting::make(name);
  if (!*value.get()) return T{};  // Blank hotkey = unused.

  T result = parser(value.get());
  if (!result) {
    Wh_Log(
        L"Invalid %ls hotkey setting '%ls'; hotkey disabled", name,
        value.get());
    NoteSettingProblem(L"%ls hotkey off: \"%ls\" isn't a key", label, ShortenedSettingValue(value.get()).c_str());
  }
  return result;
}

UINT ReadModifierSetting(PCWSTR name, UINT defaultVal) {
  auto value = WindhawkUtils::StringSetting::make(name);
  UINT result = ParseModifiers(value.get());
  return result ? result : defaultVal;
}

// Invalid values use the documented default; they are deliberately not clamped.
// `label` names the setting in the toast for an out-of-range value.
static int ReadBoundedIntSetting(PCWSTR name, PCWSTR label, int minimum, int maximum, int fallback) {
  const int value = Wh_GetIntSetting(name);
  if (value >= minimum && value <= maximum) return value;
  Wh_Log(L"%ls setting %d is outside %d-%d; using %d", name, value, minimum, maximum, fallback);
  NoteSettingProblem(L"%ls must be %d-%d; using %d", label, minimum, maximum, fallback);
  return fallback;
}

// `text` without leading or trailing whitespace (as iswspace classifies it).
// Every text setting and rule-list value is trimmed this way.
static std::wstring TrimSettingText(std::wstring_view text) {
  size_t first = 0;
  while (first < text.size() && std::iswspace(text[first])) ++first;
  size_t last = text.size();
  while (last > first && std::iswspace(text[last - 1])) --last;
  return std::wstring(text.substr(first, last - first));
}

// A color written as #RRGGBB (the # optional, any letter case), as a COLORREF.
static std::optional<COLORREF> ParseColorSetting(std::wstring_view text) {
  if (text.starts_with(L'#')) text.remove_prefix(1);
  if (text.size() != 6 || !std::ranges::all_of(text, [](wchar_t ch) { return std::iswxdigit(ch) != 0; })) {
    return std::nullopt;
  }
  const unsigned long rgb = std::wcstoul(std::wstring(text).c_str(), nullptr, 16);
  return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

// A Border Color setting: blank for no color of the user's (MultiWM chooses).
// An unreadable one is noted and treated as blank.
static std::optional<COLORREF> ReadBorderColorSetting(PCWSTR name, PCWSTR label) {
  const std::wstring text = TrimSettingText(WindhawkUtils::StringSetting::make(name).get());
  if (text.empty()) return std::nullopt;
  const std::optional<COLORREF> color = ParseColorSetting(text);
  if (!color) {
    Wh_Log(L"Invalid %ls setting '%ls'; using the default color", name, text.c_str());
    NoteSettingProblem(L"%ls needs a color like #0078D4; using the default", label);
  }
  return color;
}

UINT ParseHotkeyKey(PCWSTR str) {
  if (!str || !str[0]) return 0;

  static const std::pair<PCWSTR, UINT> kNamedKeys[] = {
      {L"Space", VK_SPACE},
      {L"Tab", VK_TAB},
      {L"Enter", VK_RETURN},
      {L"Return", VK_RETURN},
      {L"Esc", VK_ESCAPE},
      {L"Escape", VK_ESCAPE},
      {L"Backspace", VK_BACK},
      {L"Insert", VK_INSERT},
      {L"Ins", VK_INSERT},
      {L"Delete", VK_DELETE},
      {L"Del", VK_DELETE},
      {L"Home", VK_HOME},
      {L"End", VK_END},
      {L"PageUp", VK_PRIOR},
      {L"PgUp", VK_PRIOR},
      {L"PageDown", VK_NEXT},
      {L"PgDn", VK_NEXT},
      {L"Left", VK_LEFT},
      {L"Right", VK_RIGHT},
      {L"Up", VK_UP},
      {L"Down", VK_DOWN},
  };
  for (const auto& namedKey : kNamedKeys) {
    if (_wcsicmp(str, namedKey.first) == 0) return namedKey.second;
  }

  if ((str[0] == L'F' || str[0] == L'f') && str[1]) {
    wchar_t* end = nullptr;
    long functionKey = std::wcstol(str + 1, &end, 10);
    if (*end == L'\0' && functionKey >= 1 && functionKey <= 12) {
      return VK_F1 + static_cast<UINT>(functionKey - 1);
    }
  }

  if (str[1] != L'\0') return 0;
  const wchar_t c = str[0];

  if (c >= L'A' && c <= L'Z') return c;
  if (c >= L'a' && c <= L'z') return c - L'a' + L'A';
  if (c >= L'0' && c <= L'9') return c;

  // Symbols, typed or shifted, on a US keyboard layout.
  static const std::pair<wchar_t, UINT> kSymbolKeys[] = {
      {L'!', '1'}, {L'@', '2'}, {L'#', '3'}, {L'$', '4'}, {L'%', '5'},
      {L'^', '6'}, {L'&', '7'}, {L'*', '8'}, {L'(', '9'}, {L')', '0'},
      {L'`', VK_OEM_3}, {L'~', VK_OEM_3}, {L'-', VK_OEM_MINUS}, {L'_', VK_OEM_MINUS},
      {L'=', VK_OEM_PLUS}, {L'+', VK_OEM_PLUS}, {L'[', VK_OEM_4}, {L'{', VK_OEM_4},
      {L']', VK_OEM_6}, {L'}', VK_OEM_6}, {L'\\', VK_OEM_5}, {L'|', VK_OEM_5},
      {L';', VK_OEM_1}, {L':', VK_OEM_1}, {L'\'', VK_OEM_7}, {L'"', VK_OEM_7},
      {L',', VK_OEM_COMMA}, {L'<', VK_OEM_COMMA}, {L'.', VK_OEM_PERIOD}, {L'>', VK_OEM_PERIOD},
      {L'/', VK_OEM_2}, {L'?', VK_OEM_2}, {L' ', VK_SPACE},
  };
  for (const auto& [symbol, key] : kSymbolKeys) {
    if (c == symbol) return key;
  }
  return 0;
}

// Parses exactly `count` (at most 4) comma-separated integers, each within
// [minimum, maximum], e.g. "6, 6, 6, 6". Whitespace around numbers is allowed.
// On failure `out` is left unchanged.
static bool ParseBoundedIntegerList(PCWSTR text, size_t count, long minimum, long maximum, LONG* out) {
  if (!text || !out || count > 4) return false;
  LONG values[4]{};
  const wchar_t* cursor = text;
  for (size_t i = 0; i < count; ++i) {
    while (*cursor && std::iswspace(*cursor)) ++cursor;
    wchar_t* end = nullptr;
    const long value = std::wcstol(cursor, &end, 10);
    if (end == cursor || value < minimum || value > maximum) return false;
    values[i] = static_cast<LONG>(value);
    cursor = end;
    while (*cursor && std::iswspace(*cursor)) ++cursor;
    if (i + 1 < count) {
      if (*cursor != L',') return false;
      ++cursor;
    }
  }
  while (*cursor && std::iswspace(*cursor)) ++cursor;
  if (*cursor != L'\0') return false;
  std::copy(values, values + count, out);
  return true;
}

// "left, top, right, bottom", each 0..500 DIP.
static bool ParseWorkspaceInsetsSetting(PCWSTR text, WorkspaceInsets* outInsets) {
  LONG values[4]{};
  if (!outInsets || !ParseBoundedIntegerList(text, 4, 0, 500, values)) return false;
  *outInsets = {values[0], values[1], values[2], values[3]};
  return true;
}

// "width, height", each 100..4000 DIP.
static bool ParseFloatingDefaultSizeSetting(PCWSTR text, FloatingDefaultSize* outSize) {
  LONG values[2]{};
  if (!outSize || !ParseBoundedIntegerList(text, 2, 100, 4000, values)) return false;
  *outSize = {values[0], values[1]};
  return true;
}

// Monitor selector shared by limit, workspace and window rules. "primary",
// "non_primary" and "specific" always parse. With `allowAny`, blank and "any"
// mean Any. Anything else is invalid (no value).
static std::optional<RuleMonitor> ParseRuleMonitor(PCWSTR text, bool allowAny) {
  if (_wcsicmp(text, L"primary") == 0) return RuleMonitor::Primary;
  if (_wcsicmp(text, L"non_primary") == 0) return RuleMonitor::NonPrimary;
  if (_wcsicmp(text, L"specific") == 0) return RuleMonitor::Specific;
  if (allowAny && (!*text || _wcsicmp(text, L"any") == 0)) return RuleMonitor::Any;
  return std::nullopt;
}

enum class MonitorIdParse { Valid, Empty, Invalid };

// A monitor ID pasted from the diagnostic report: trimmed, upper-cased, and
// required to start with "IFACE:" or "GDI:". `out` receives the normalized text.
static MonitorIdParse ParseMonitorIdSetting(PCWSTR text, std::wstring* out) {
  *out = TrimSettingText(text);
  if (out->empty()) return MonitorIdParse::Empty;
  Model::NormalizeMonitorIdentityToken(out);
  return out->rfind(L"IFACE:", 0) == 0 || out->rfind(L"GDI:", 0) == 0 ? MonitorIdParse::Valid
                                                                       : MonitorIdParse::Invalid;
}

// Splits a rule match field ("a.exe, b.exe") into trimmed, non-empty values.
// "\," is a literal comma inside a value.
static std::vector<std::wstring> ParseWindowRuleList(const wchar_t* text) {
  std::vector<std::wstring> values;
  std::wstring value;
  for (const wchar_t* cursor = text; ; ++cursor) {
    if (*cursor == L'\\' && cursor[1] == L',') {
      value.push_back(L',');
      ++cursor;
      continue;
    }
    if (*cursor != L',' && *cursor != L'\0') {
      value.push_back(*cursor);
      continue;
    }

    if (std::wstring trimmed = TrimSettingText(value); !trimmed.empty()) values.push_back(std::move(trimmed));

    value.clear();
    if (*cursor == L'\0') break;
  }
  return values;
}

// Per-monitor overflow limits. A fully blank row ends the list; a "disabled"
// row is skipped without reading its hidden fields. WM thread only.
static void LoadMonitorWindowLimits() {
  using WindhawkUtils::StringSetting;
  g_settings.monitorWindowLimits.clear();
  for (int i = 0;; ++i) {
    auto monitor = StringSetting::make(L"workspace.Overflow.MonitorLimits[%d].Monitor", i);
    auto monitorId = StringSetting::make(L"workspace.Overflow.MonitorLimits[%d].MonitorId", i);
    const int limit = Wh_GetIntSetting(L"workspace.Overflow.MonitorLimits[%d].Limit", i);
    if (!*monitor.get() && !*monitorId.get() && limit == 0) break;
    if (!*monitor.get() || _wcsicmp(monitor.get(), L"disabled") == 0) continue;
    if (limit < 0) {
      Wh_Log(L"Ignoring negative per-monitor limit at rule %d", i + 1);
      NoteSettingProblem(L"Per-monitor limit %d ignored: negative limit", i + 1);
      continue;
    }
    SettingsState::MonitorWindowLimit rule;
    const auto selector = ParseRuleMonitor(monitor.get(), /*allowAny=*/false);
    if (!selector) {
      Wh_Log(L"Ignoring invalid monitor selector at limit rule %d", i + 1);
      NoteSettingProblem(L"Per-monitor limit %d ignored: invalid monitor", i + 1);
      continue;
    }
    rule.monitor = *selector;
    if (rule.monitor == RuleMonitor::Specific) {
      const MonitorIdParse id = ParseMonitorIdSetting(monitorId.get(), &rule.monitorId);
      if (id == MonitorIdParse::Empty) continue;  // Not filled in yet: skip quietly.
      if (id == MonitorIdParse::Invalid) {
        Wh_Log(L"Ignoring invalid monitor ID at limit rule %d", i + 1);
        NoteSettingProblem(L"Per-monitor limit %d ignored: invalid monitor ID", i + 1);
        continue;
      }
    }
    rule.limit = static_cast<size_t>(limit);
    g_settings.monitorWindowLimits.push_back(std::move(rule));
  }
}

// Initial-layout rules for new workspaces. Added rows can omit unchanged fields,
// so the whole row is read before detecting the end; a blank Layout only
// disables that row. WM thread only.
static void LoadWorkspaceInitializationRules() {
  using WindhawkUtils::StringSetting;
  g_settings.workspaceInitializationRules.clear();
  for (int i = 0;; ++i) {
    auto ruleLayout = StringSetting::make(L"workspace.InitializationRules[%d].Layout", i);
    auto desktopName = StringSetting::make(L"workspace.InitializationRules[%d].DesktopNameContains", i);
    auto monitor = StringSetting::make(L"workspace.InitializationRules[%d].Monitor", i);
    auto monitorId = StringSetting::make(L"workspace.InitializationRules[%d].MonitorId", i);
    const int desktopNumber = Wh_GetIntSetting(L"workspace.InitializationRules[%d].DesktopNumber", i);
    if (!*ruleLayout.get() && !*desktopName.get() && !*monitor.get() &&
        !*monitorId.get() && desktopNumber == 0) {
      break;
    }
    if (!*ruleLayout.get()) continue;

    WorkspaceInitializationRule rule;
    rule.settingsIndex = i + 1;
    rule.desktopNumber = desktopNumber;
    if (rule.desktopNumber < 0 || !TryParseLayoutSetting(ruleLayout.get(), &rule.layout)) {
      Wh_Log(L"Ignoring invalid workspace initialization rule %d", i + 1);
      NoteSettingProblem(L"Initialization rule %d ignored: invalid layout or desktop number", i + 1);
      continue;
    }
    const auto selector = ParseRuleMonitor(monitor.get(), /*allowAny=*/true);
    if (!selector) {
      Wh_Log(L"Ignoring invalid monitor selector at workspace rule %d", i + 1);
      NoteSettingProblem(L"Initialization rule %d ignored: invalid monitor", i + 1);
      continue;
    }
    rule.monitor = *selector;
    rule.desktopNameContains = TrimSettingText(desktopName.get());
    std::transform(
        rule.desktopNameContains.begin(), rule.desktopNameContains.end(),
        rule.desktopNameContains.begin(), [](wchar_t ch) { return std::towlower(ch); });
    if (rule.monitor == RuleMonitor::Specific &&
        ParseMonitorIdSetting(monitorId.get(), &rule.monitorId) != MonitorIdParse::Valid) {
      Wh_Log(L"Ignoring invalid monitor ID at workspace rule %d", i + 1);
      NoteSettingProblem(L"Initialization rule %d ignored: invalid monitor ID", i + 1);
      continue;
    }
    // A rule with no condition at all would match everything; ignore it.
    if (rule.desktopNameContains.empty() && rule.desktopNumber == 0 &&
        rule.monitor == RuleMonitor::Any && rule.monitorId.empty()) {
      continue;
    }
    g_settings.workspaceInitializationRules.push_back(std::move(rule));
  }
}

static void LoadWorkspaceRules() {
  LoadMonitorWindowLimits();
  LoadWorkspaceInitializationRules();
}

// --- Window rules --------------------------------------------------------------
//
// Rules come from rules.WindowRules. Each rule becomes one WindowRule per
// usable command (see WindowRule).

// Reads settings by their full name, so the rule loader can be tested with a
// map instead of Windhawk's storage. Missing settings read as "" and 0.
struct SettingsReader {
  std::function<std::wstring(const std::wstring&)> text;
  std::function<int(const std::wstring&)> number;
};

static SettingsReader WindhawkSettingsReader() {
  return {[](const std::wstring& name) {
            return std::wstring(WindhawkUtils::StringSetting::make(L"%s", name.c_str()).get());
          },
          [](const std::wstring& name) { return Wh_GetIntSetting(L"%s", name.c_str()); }};
}

static std::wstring FormatSettingName(PCWSTR format, ...) {
  wchar_t name[160]{};
  va_list args;
  va_start(args, format);
  _vsnwprintf_s(name, ARRAYSIZE(name), _TRUNCATE, format, args);
  va_end(args);
  return name;
}

// A regular expression compiled with the standard library.
class StdRuleRegex final : public RuleRegex {
 public:
  explicit StdRuleRegex(std::wregex pattern) : pattern_(std::move(pattern)) {}
  std::optional<bool> Search(const std::wstring& text) const override {
    try {
      return std::regex_search(text, pattern_);
    } catch (const std::regex_error&) {
      return std::nullopt;  // Too complex for this text.
    }
  }

 private:
  std::wregex pattern_;
};

// `pattern` compiled, ignoring case unless `caseSensitive`; null when invalid.
static std::shared_ptr<const RuleRegex> CompileRuleRegex(const std::wstring& pattern, bool caseSensitive) {
  auto flags = std::regex_constants::ECMAScript | std::regex_constants::optimize;
  if (!caseSensitive) flags |= std::regex_constants::icase;
  try {
    return std::make_shared<StdRuleRegex>(std::wregex(pattern, flags));
  } catch (const std::regex_error&) {
    return nullptr;
  }
}

// The comparison `text` names, `fallback` when it is blank, nothing when it is
// unknown (typed YAML can hold any text).
static std::optional<RuleTextMatch> ParseRuleTextMatch(const std::wstring& text, RuleTextMatch fallback) {
  static constexpr std::pair<const wchar_t*, RuleTextMatch> kNames[] = {
      {L"equals", RuleTextMatch::Equals},         {L"contains", RuleTextMatch::Contains},
      {L"regex", RuleTextMatch::Regex},           {L"not_equals", RuleTextMatch::NotEquals},
      {L"not_contains", RuleTextMatch::NotContains}, {L"not_regex", RuleTextMatch::NotRegex},
  };
  const std::wstring trimmed = TrimSettingText(text);
  if (trimmed.empty()) return fallback;
  for (const auto& [name, match] : kNames) {
    if (_wcsicmp(trimmed.c_str(), name) == 0) return match;
  }
  return std::nullopt;
}

// One match field: comma-separated alternatives, or a single regular
// expression. False when the expression doesn't compile.
static bool ParseRuleCondition(const std::wstring& text, RuleTextMatch match, bool caseSensitive,
                               RuleTextCondition* out) {
  *out = {};
  out->match = match;
  if (match != RuleTextMatch::Regex && match != RuleTextMatch::NotRegex) {
    out->values = ParseWindowRuleList(text.c_str());
    return true;
  }
  std::wstring pattern = TrimSettingText(text);
  if (pattern.empty()) return true;
  out->regex = CompileRuleRegex(pattern, caseSensitive);
  out->values.push_back(std::move(pattern));
  return out->regex != nullptr;
}

// The fields of a "Move to monitor / desktop" command.
struct RulePlacementFields {
  std::wstring monitor;
  std::wstring monitorId;
  std::wstring desktopName;
  int desktopNumber = 0;
  bool followWindow = false;
};

// Fills a Move to monitor / desktop command. False (after noting why, as
// `label`) when it is invalid; also false, silently, when it names no
// destination at all.
static bool ParseRulePlacement(const RulePlacementFields& fields, const wchar_t* label, WindowRule* rule) {
  const auto selector = ParseRuleMonitor(fields.monitor.c_str(), /*allowAny=*/true);
  if (!selector) {
    Wh_Log(L"Ignoring invalid monitor selector in %s", label);
    NoteSettingProblem(L"%s ignored: invalid monitor", label);
    return false;
  }
  rule->monitor = *selector;
  if (rule->monitor == RuleMonitor::Specific &&
      ParseMonitorIdSetting(fields.monitorId.c_str(), &rule->monitorId) != MonitorIdParse::Valid) {
    Wh_Log(L"Ignoring invalid monitor target in %s", label);
    NoteSettingProblem(L"%s ignored: invalid monitor ID", label);
    return false;
  }
  if (fields.desktopNumber < 0) {
    Wh_Log(L"Ignoring invalid desktop number in %s", label);
    NoteSettingProblem(L"%s ignored: invalid desktop number", label);
    return false;
  }
  rule->desktopNumber = fields.desktopNumber;
  rule->desktopNameContains = TrimSettingText(fields.desktopName);
  rule->followWindow = fields.followWindow;
  return !(rule->monitor == RuleMonitor::Any && !rule->desktopNumber && rule->desktopNameContains.empty());
}

// Fills a Floating Size property: blank or "App" keeps the app's size,
// "Workspace" fills the work area, else width, height. False (after noting
// why, naming `label`) when the size is invalid.
static bool ParseRuleFloatingSize(const std::wstring& size, const wchar_t* label, WindowRule* rule) {
  rule->treatment = WindowRuleTreatment::FloatingPlacementOverride;
  const std::wstring text = TrimSettingText(size);
  rule->preserveFloatingSize = text.empty() || _wcsicmp(text.c_str(), L"App") == 0;
  if (rule->preserveFloatingSize) return true;
  if (_wcsicmp(text.c_str(), L"Workspace") == 0) {
    rule->useWorkspaceSize = true;
    return true;
  }
  if (ParseFloatingDefaultSizeSetting(text.c_str(), &rule->floatingSizeDip)) return true;
  Wh_Log(L"Ignoring invalid floating size in %s: %s", label, text.c_str());
  NoteSettingProblem(L"%s ignored: invalid size", label);
  return false;
}

// How messages name rules.WindowRules[i]: by its Name when it has one.
static std::wstring WindowRuleLabel(int i, const std::wstring& name) {
  const std::wstring trimmed = TrimSettingText(name);
  if (trimmed.empty()) return FormatSettingName(L"Window rule %d", i + 1);
  return L"Window rule \"" + ShortenedSettingValue(trimmed.c_str()) + L"\"";
}

// The properties rules.WindowRules[i] sets, one WindowRule each, in
// kWindowRuleCommands order. `label` names the rule in messages.
static std::vector<WindowRule> ReadRuleProperties(const SettingsReader& read, int i, const std::wstring& label) {
  std::vector<WindowRule> properties;
  for (const WindowRuleCommandInfo& info : kWindowRuleCommands) {
    if (!info.property) continue;
    const std::wstring key = FormatSettingName(L"rules.WindowRules[%d].Properties.", i) + info.settingName;
    WindowRule property;
    property.treatment = info.treatment;
    if (info.treatment == WindowRuleTreatment::FloatingPlacementOverride) {
      const std::wstring size = TrimSettingText(read.text(key));
      if (size.empty() || !ParseRuleFloatingSize(size, (label + L" Floating Size").c_str(), &property)) continue;
    } else if (!read.number(key)) {
      continue;
    }
    properties.push_back(std::move(property));
  }
  return properties;
}

// Fills `command` from action `k` of rules.WindowRules[i]. False when it does
// nothing: None, an unknown action, or one that is invalid (noted) or can never
// run (logged). `label` names the rule in messages.
static bool ReadRuleAction(const SettingsReader& read, int i, int k, const std::wstring& label, WindowRule* command) {
  const std::wstring prefix = FormatSettingName(L"rules.WindowRules[%d].Actions.Commands[%d].", i, k);
  const std::wstring action = TrimSettingText(read.text(prefix + L"Action"));
  const WindowRuleCommandInfo* info = FindRuleAction(action);
  if (!info) {
    if (!action.empty() && _wcsicmp(action.c_str(), L"none") != 0) {
      Wh_Log(L"%s: unknown action %s", label.c_str(), action.c_str());
      NoteSettingProblem(L"%s: unknown action \"%s\"", label.c_str(), ShortenedSettingValue(action.c_str()).c_str());
    }
    return false;
  }
  command->treatment = info->treatment;
  if (info->treatment == WindowRuleTreatment::InitialPlacement) {
    const RulePlacementFields fields{read.text(prefix + L"Monitor"), read.text(prefix + L"MonitorId"),
                                     read.text(prefix + L"DesktopName"), read.number(prefix + L"DesktopNumber"),
                                     read.number(prefix + L"FollowWindow") != 0};
    if (!ParseRulePlacement(fields, label.c_str(), command)) return false;
  }
  if (info->discoveryOnly && !(command->events & kRuleOnDiscovered)) {
    Wh_Log(L"%s: an action runs only when MultiWM starts managing a window; enable that event", label.c_str());
    NoteSettingProblem(L"%s: Move needs \"When MultiWM Starts Managing the Window\"", label.c_str());
    return false;
  }
  if (!command->events) {
    Wh_Log(L"%s: an action has no event to run on", label.c_str());
    NoteSettingProblem(L"%s: choose when it runs under Run On", label.c_str());
    return false;
  }
  return true;
}

// How many empty slots in a row end a list of rules or match groups. Windhawk's
// editor stores every field of an item, but YAML typed in may leave out the
// ones at their defaults, so an item can't be told apart from the list's end
// by one field, and an item of defaults only reads as empty.
inline constexpr int kEmptySlotsEndingList = 4;

// True when the match group at `prefix` ("rules.WindowRules[0].Match[1].") has
// any field set.
static bool RuleMatchGroupPresent(const SettingsReader& read, const std::wstring& prefix) {
  for (const wchar_t* key : {L"Process", L"ProcessMatch", L"Class", L"ClassMatch", L"Title", L"TitleMatch"}) {
    if (!read.text(prefix + key).empty()) return true;
  }
  return read.number(prefix + L"CaseSensitive") != 0;
}

// True when the command at `prefix` ("rules.WindowRules[0].Actions.Commands[1].")
// has any field set.
static bool RuleCommandPresent(const SettingsReader& read, const std::wstring& prefix) {
  for (const wchar_t* key : {L"Action", L"Monitor", L"MonitorId", L"DesktopName"}) {
    if (!read.text(prefix + key).empty()) return true;
  }
  return read.number(prefix + L"DesktopNumber") != 0 || read.number(prefix + L"FollowWindow") != 0;
}

// The match groups of rules.WindowRules[i]. `*invalid` is set, after noting
// why, when a regular expression doesn't compile or a comparison is unknown:
// the rule is then ignored, as
// dropping one field would make it match more windows than written. A missing
// comparison is its default: Is for the app and class, Contains for the title.
static std::vector<RuleMatchGroup> ReadRuleMatchGroups(const SettingsReader& read, int i, const std::wstring& label,
                                                       bool* invalid) {
  std::vector<RuleMatchGroup> groups;
  for (int j = 0, emptySlots = 0; emptySlots < kEmptySlotsEndingList; ++j) {
    const std::wstring prefix = FormatSettingName(L"rules.WindowRules[%d].Match[%d].", i, j);
    if (!RuleMatchGroupPresent(read, prefix)) {
      ++emptySlots;
      continue;
    }
    emptySlots = 0;
    const auto processMatch = ParseRuleTextMatch(read.text(prefix + L"ProcessMatch"), RuleTextMatch::Equals);
    const auto classMatch = ParseRuleTextMatch(read.text(prefix + L"ClassMatch"), RuleTextMatch::Equals);
    const auto titleMatch = ParseRuleTextMatch(read.text(prefix + L"TitleMatch"), RuleTextMatch::Contains);
    if (!processMatch || !classMatch || !titleMatch) {
      // Read as another comparison, the field could match the opposite windows.
      Wh_Log(L"%s, match group %d: unknown comparison", label.c_str(), j + 1);
      NoteSettingProblem(L"%s ignored: unknown comparison", label.c_str());
      *invalid = true;
      return {};
    }
    RuleMatchGroup group;
    group.caseSensitive = read.number(prefix + L"CaseSensitive") != 0;
    const bool compiled =
        ParseRuleCondition(read.text(prefix + L"Process"), *processMatch, group.caseSensitive, &group.process) &&
        ParseRuleCondition(read.text(prefix + L"Class"), *classMatch, group.caseSensitive, &group.windowClass) &&
        ParseRuleCondition(read.text(prefix + L"Title"), *titleMatch, group.caseSensitive, &group.title);
    if (!compiled) {
      Wh_Log(L"%s, match group %d: invalid regular expression", label.c_str(), j + 1);
      NoteSettingProblem(L"%s ignored: invalid regular expression", label.c_str());
      *invalid = true;
      return {};
    }
    if (!group.Blank()) groups.push_back(std::move(group));
  }
  return groups;
}

// True when rules.WindowRules[i] has any field set (see kEmptySlotsEndingList).
static bool WindowRulePresent(const SettingsReader& read, int i) {
  const std::wstring prefix = FormatSettingName(L"rules.WindowRules[%d].", i);
  for (const wchar_t* key : {L"Enabled", L"Actions.RunOnce", L"Actions.On.Discovered", L"Actions.On.TitleChange",
                             L"Actions.On.Focus"}) {
    if (read.number(prefix + key)) return true;
  }
  for (const WindowRuleCommandInfo& info : kWindowRuleCommands) {
    if (info.property && (read.number(prefix + L"Properties." + info.settingName) ||
                          !read.text(prefix + L"Properties." + info.settingName).empty())) {
      return true;
    }
  }
  if (!read.text(prefix + L"Name").empty()) return true;
  for (int j = 0; j < kEmptySlotsEndingList; ++j) {
    if (RuleMatchGroupPresent(read, FormatSettingName(L"rules.WindowRules[%d].Match[%d].", i, j)) ||
        RuleCommandPresent(read, FormatSettingName(L"rules.WindowRules[%d].Actions.Commands[%d].", i, j))) {
      return true;
    }
  }
  return false;
}

// Appends the properties, then the actions, of rules.WindowRules[i] to `out`.
// False when there is no rule `i` (WindowRulePresent).
static bool ReadWindowRule(const SettingsReader& read, int i, std::vector<WindowRule>* out) {
  if (!WindowRulePresent(read, i)) return false;
  const std::wstring prefix = FormatSettingName(L"rules.WindowRules[%d].", i);
  uint8_t events = 0;
  if (read.number(prefix + L"Actions.On.Discovered")) events |= kRuleOnDiscovered;
  if (read.number(prefix + L"Actions.On.TitleChange")) events |= kRuleOnTitleChange;
  if (read.number(prefix + L"Actions.On.Focus")) events |= kRuleOnFocus;
  const bool runOnce = read.number(prefix + L"Actions.RunOnce") != 0;
  const std::wstring name = read.text(prefix + L"Name");
  if (!read.number(prefix + L"Enabled")) return true;

  const std::wstring label = WindowRuleLabel(i, name);
  bool invalid = false;
  std::vector<RuleMatchGroup> groups = ReadRuleMatchGroups(read, i, label, &invalid);
  if (invalid) return true;
  std::vector<WindowRule> commands = ReadRuleProperties(read, i, label);
  bool namesAction = false;
  for (int k = 0, emptySlots = 0; emptySlots < kEmptySlotsEndingList; ++k) {
    if (!RuleCommandPresent(read, FormatSettingName(L"rules.WindowRules[%d].Actions.Commands[%d].", i, k))) {
      ++emptySlots;
      continue;
    }
    emptySlots = 0;
    const std::wstring action =
        TrimSettingText(read.text(FormatSettingName(L"rules.WindowRules[%d].Actions.Commands[%d].Action", i, k)));
    namesAction |= !action.empty() && _wcsicmp(action.c_str(), L"none") != 0;
    WindowRule command;
    command.events = events;
    command.runOnce = runOnce;
    if (ReadRuleAction(read, i, k, label, &command)) commands.push_back(std::move(command));
  }
  if (commands.empty()) {
    // A rule set to match windows but given nothing to do is a mistake worth
    // naming (settings from another layout read as just that). A rejected
    // action has already said why.
    if (!groups.empty() && !namesAction) NoteSettingProblem(L"%s does nothing: set a property or an action", label.c_str());
    return true;
  }
  if (groups.empty()) {
    Wh_Log(L"Ignoring %s with no usable match values", label.c_str());
    NoteSettingProblem(L"%s ignored: no app, class or title", label.c_str());
    return true;
  }
  // Everything else needs a window MultiWM manages; Drag Moves Its Owner and
  // Leave … to App work on windows it doesn't.
  auto has = [&](auto&& test) { return std::any_of(commands.begin(), commands.end(), test); };
  if (has([](const WindowRule& command) { return command.treatment == WindowRuleTreatment::Exclude; }) &&
      has([](const WindowRule& command) {
        return command.treatment != WindowRuleTreatment::Exclude &&
               command.treatment != WindowRuleTreatment::TraceToOwner &&
               command.treatment != WindowRuleTreatment::LeaveArrowKeysToApp &&
               command.treatment != WindowRuleTreatment::LeaveCloseKeyToApp;
      })) {
    NoteSettingProblem(L"%s: Exclude stops all but Drag Moves Its Owner and Leave ... to App", label.c_str());
  }
  for (WindowRule& command : commands) {
    command.ruleNumber = i + 1;
    command.matchGroups = groups;
    out->push_back(std::move(command));
  }
  return true;
}

// --- Old rule format: remove in 1.19, through LoadLegacyWindowRules ----------

// Converts a Treatment of the old format and the fields it uses into the same
// command a new rule would have. Unknown or blank values mean Exclude. False
// (after noting why, unless the row names no destination) when invalid.
static bool ConvertLegacyRuleTreatment(const SettingsReader& read, int i, PCWSTR kind, WindowRule* rule) {
  const std::wstring prefix = FormatSettingName(L"windowRules.Rules[%d].", i);
  const std::wstring label = FormatSettingName(L"Old window rule %d", i + 1);
  if (_wcsicmp(kind, L"default_to_floating") == 0) {
    rule->treatment = WindowRuleTreatment::DefaultToFloating;
  } else if (_wcsicmp(kind, L"always_floating") == 0) {
    rule->treatment = WindowRuleTreatment::AlwaysFloating;
  } else if (_wcsicmp(kind, L"trace_to_owner") == 0) {
    rule->treatment = WindowRuleTreatment::TraceToOwner;
  } else if (_wcsicmp(kind, L"open_on_monitor") == 0) {
    rule->treatment = WindowRuleTreatment::InitialPlacement;
    const RulePlacementFields fields{read.text(prefix + L"Monitor"), read.text(prefix + L"MonitorId"),
                                     read.text(prefix + L"DesktopNameContains"),
                                     read.number(prefix + L"DesktopNumber"),
                                     read.number(prefix + L"FollowWindow") != 0};
    return ParseRulePlacement(fields, label.c_str(), rule);
  } else if (_wcsicmp(kind, L"preserve_size_when_centering") == 0) {
    return ParseRuleFloatingSize(L"", label.c_str(), rule);
  } else if (_wcsicmp(kind, L"override_size_when_centering") == 0) {
    const std::wstring size = read.text(prefix + L"Size");
    if (TrimSettingText(size).empty()) {
      NoteSettingProblem(L"%s ignored: invalid size", label.c_str());
      return false;
    }
    return ParseRuleFloatingSize(size, label.c_str(), rule);
  } else {
    rule->treatment = WindowRuleTreatment::Exclude;
  }
  return true;
}

// Reads row `i` of the old windowRules.Rules format into `out`, converted: an
// exact app and class, a title fragment, and one command that runs when a
// window is discovered. False when the list has ended: only a completely empty
// row ends it, and a row whose match fields were cleared is skipped.
static bool ReadLegacyWindowRule(const SettingsReader& read, int i, int ruleNumber, std::vector<WindowRule>* out) {
  const std::wstring prefix = FormatSettingName(L"windowRules.Rules[%d].", i);
  const std::wstring process = read.text(prefix + L"Process");
  const std::wstring className = read.text(prefix + L"Class");
  const std::wstring titleContains = read.text(prefix + L"TitleContains");
  const std::wstring treatment = read.text(prefix + L"Treatment");
  if (process.empty() && className.empty() && titleContains.empty()) {
    if (treatment.empty() && read.text(prefix + L"Size").empty() && read.text(prefix + L"Monitor").empty() &&
        read.text(prefix + L"MonitorId").empty() && read.text(prefix + L"DesktopNameContains").empty() &&
        read.number(prefix + L"DesktopNumber") == 0) {
      return false;
    }
    Wh_Log(L"Old window rule %d has no match fields; skipping it", i + 1);
    return true;
  }

  WindowRule rule;
  rule.ruleNumber = ruleNumber;
  if (!ConvertLegacyRuleTreatment(read, i, treatment.c_str(), &rule)) return true;
  RuleMatchGroup group;
  group.process.values = ParseWindowRuleList(process.c_str());
  group.windowClass.values = ParseWindowRuleList(className.c_str());
  group.title.match = RuleTextMatch::Contains;
  group.title.values = ParseWindowRuleList(titleContains.c_str());
  if (group.Blank()) {
    Wh_Log(L"Ignoring old window rule %d with no usable match values", i + 1);
    NoteSettingProblem(L"Old window rule %d ignored: no app, class or title", i + 1);
    return true;
  }
  rule.matchGroups.push_back(std::move(group));
  out->push_back(std::move(rule));
  return true;
}

// Appends the old-format rules, numbered after every new one, and notes a
// reminder while any remain: after any problem with the rules, which matters
// more.
static void LoadLegacyWindowRules(const SettingsReader& read) {
  int ruleNumber = g_settings.windowRules.empty() ? 0 : g_settings.windowRules.back().ruleNumber;
  size_t legacyRules = 0;
  for (int i = 0;; ++i) {
    const size_t before = g_settings.windowRules.size();
    if (!ReadLegacyWindowRule(read, i, ruleNumber + 1, &g_settings.windowRules)) break;
    if (g_settings.windowRules.size() != before) {
      ++legacyRules;
      ++ruleNumber;
    }
  }
  g_settings.legacyWindowRuleCount = legacyRules;
  if (!legacyRules) return;
  Wh_Log(L"%zu window rules use the old format", legacyRules);
  g_settings.problems.push_back(FormatSettingName(
      L"%zu window rule%s use%s the old format. Migrate %s before 1.19. Use the tray menu to convert %s to the "
      L"output folder.",
      legacyRules, legacyRules == 1 ? L"" : L"s", legacyRules == 1 ? L"s" : L"", legacyRules == 1 ? L"it" : L"them",
      legacyRules == 1 ? L"it" : L"them"));
}

// --- End of the old rule format ----------------------------------------------

// Sets each WindowRule's runKey from the content of the rule it came from: its
// match groups, events, Run once and actions, but not its name. FNV-1a, so
// equal rules get equal keys in every session. Each text is mixed after its
// length and each list after its count, so moving text between fields changes
// the key.
static void AssignRuleRunKeys(std::vector<WindowRule>& rules) {
  std::unordered_map<int, uint64_t> keys;
  auto mix = [](uint64_t& hash, const std::wstring& text) {
    for (wchar_t ch : std::to_wstring(text.size()) + L':' + text) {
      hash ^= static_cast<uint16_t>(ch);
      hash *= 1099511628211ull;
    }
  };
  for (const WindowRule& rule : rules) {
    auto [entry, first] = keys.try_emplace(rule.ruleNumber, 14695981039346656037ull);
    uint64_t& hash = entry->second;
    if (first) {
      mix(hash, std::to_wstring(rule.matchGroups.size()));
      for (const RuleMatchGroup& group : rule.matchGroups) {
        for (const RuleTextCondition* condition : {&group.process, &group.windowClass, &group.title}) {
          mix(hash, std::to_wstring(static_cast<int>(condition->match)) + L"/" +
                        std::to_wstring(condition->values.size()));
          for (const std::wstring& value : condition->values) mix(hash, value);
        }
        mix(hash, group.caseSensitive ? L"cs" : L"ci");
      }
    }
    // Properties come first and carry no events: take them from each action.
    if (IsRuleProperty(rule.treatment)) continue;
    mix(hash, std::to_wstring(rule.events) + (rule.runOnce ? L"once" : L"every"));
    mix(hash, std::to_wstring(static_cast<int>(rule.treatment)));
    mix(hash, std::to_wstring(static_cast<int>(rule.monitor)) + L"|" + rule.monitorId + L"|" +
                  std::to_wstring(rule.desktopNumber) + L"|" + rule.desktopNameContains + L"|" +
                  (rule.followWindow ? L"follow" : L"stay"));
  }
  for (WindowRule& rule : rules) rule.runKey = keys[rule.ruleNumber];
}

// Window rules in settings order. WM thread only.
static void LoadWindowRules(const SettingsReader& read = WindhawkSettingsReader()) {
  g_settings.windowRules.clear();
  for (int i = 0, emptySlots = 0; emptySlots < kEmptySlotsEndingList; ++i) {
    emptySlots = ReadWindowRule(read, i, &g_settings.windowRules) ? 0 : emptySlots + 1;
  }
  LoadLegacyWindowRules(read);  // Old rule format: remove in 1.19.
  AssignRuleRunKeys(g_settings.windowRules);

  g_settings.windowRulesWatchTitles = false;
  g_settings.windowRulesWatchFocus = false;
  g_settings.windowRulesKeepOnTop = false;
  g_settings.windowRulesLeaveKeysByTitle = false;
  for (const WindowRule& rule : g_settings.windowRules) {
    if (rule.treatment == WindowRuleTreatment::KeepOnTop) g_settings.windowRulesKeepOnTop = true;
    const bool property = IsRuleProperty(rule.treatment);
    const bool matchesTitle = std::any_of(rule.matchGroups.begin(), rule.matchGroups.end(),
                                          [](const RuleMatchGroup& group) { return !group.title.Blank(); });
    if (matchesTitle && (rule.treatment == WindowRuleTreatment::LeaveArrowKeysToApp ||
                         rule.treatment == WindowRuleTreatment::LeaveCloseKeyToApp)) {
      g_settings.windowRulesLeaveKeysByTitle = true;
    }
    if ((property && matchesTitle) || (!property && (rule.events & kRuleOnTitleChange))) {
      g_settings.windowRulesWatchTitles = true;
    }
    if (!property && (rule.events & kRuleOnFocus)) g_settings.windowRulesWatchFocus = true;
  }
}

// True when the string setting `name` equals `value`, ignoring case.
static bool StringSettingIs(PCWSTR name, PCWSTR value) {
  auto setting = WindhawkUtils::StringSetting::make(name);
  return _wcsicmp(setting.get(), value) == 0;
}

// Layouts used by Cycle Layout, in order, without duplicates. Invalid entries
// are skipped; an empty result falls back to the built-in sequence.
static std::vector<TileLayout> ReadLayoutCycleSetting() {
  std::vector<TileLayout> cycle;
  for (int i = 0; i < 32; ++i) {
    auto entry = WindhawkUtils::StringSetting::make(L"workspace.LayoutCycle[%d]", i);
    if (!*entry.get()) break;
    TileLayout layout{};
    if (!TryParseLayoutSetting(entry.get(), &layout)) {
      Wh_Log(L"Ignoring invalid LayoutCycle[%d] entry: %s", i, entry.get());
      NoteSettingProblem(L"Layout Cycle entry %d ignored: unknown layout", i + 1);
      continue;
    }
    if (std::find(cycle.begin(), cycle.end(), layout) == cycle.end()) cycle.push_back(layout);
  }
  if (cycle.empty()) {
    Wh_Log(L"LayoutCycle is empty or invalid; using the built-in layout sequence");
    cycle = MakeBuiltInLayoutCycle();
  }
  return cycle;
}

// The arrow-key modifiers: all off unless the section is on. "off" turns one
// action off; an action using the same modifiers as an earlier one is turned
// off too, with a toast, since only one of them could have the keys.
static void LoadArrowKeySettings() {
  struct Setting {
    PCWSTR name;
    UINT SettingsState::*modifiers;
    UINT fallback;
    const wchar_t* label;
  };
  static constexpr Setting kSettings[] = {
      {L"hotkeys.ArrowKeys.FocusModifier", &SettingsState::arrowFocusModifiers, MOD_ALT, L"Switch Focus"},
      {L"hotkeys.ArrowKeys.MoveModifier", &SettingsState::arrowMoveModifiers, MOD_ALT | MOD_SHIFT, L"Move"},
      {L"hotkeys.ArrowKeys.ResizeModifier", &SettingsState::arrowResizeModifiers, MOD_ALT | MOD_SHIFT | MOD_WIN,
       L"Resize"},
  };
  const bool enabled = Wh_GetIntSetting(L"hotkeys.ArrowKeys.Enabled") != 0;
  for (size_t i = 0; i < std::size(kSettings); ++i) {
    const Setting& setting = kSettings[i];
    UINT& modifiers = g_settings.*setting.modifiers;
    modifiers = 0;
    if (!enabled || StringSettingIs(setting.name, L"off")) continue;
    modifiers = ReadModifierSetting(setting.name, setting.fallback);
    for (size_t earlier = 0; earlier < i; ++earlier) {
      if (g_settings.*kSettings[earlier].modifiers != modifiers) continue;
      NoteSettingProblem(L"Arrow Key %ls off: it uses the same keys as %ls", setting.label, kSettings[earlier].label);
      modifiers = 0;
      break;
    }
  }
}

// Replaces configured policy on the WM thread. Reads stay in settings order.
// Invalid numbers use the documented default; they are not clamped unless noted.
void LoadSettings() {
  using WindhawkUtils::StringSetting;
  g_settings.problems.clear();

  g_settings.tilingModifiers = ReadModifierSetting(L"hotkeys.TilingModifier", MOD_ALT);
  g_settings.tileWorkspaceToggles = Wh_GetIntSetting(L"hotkeys.TileToggles") != 0;

  // Geometry (DIP values; converted to physical pixels per monitor).
  auto insets = StringSetting::make(L"workspace.WorkspaceInsets");
  if (!ParseWorkspaceInsetsSetting(insets.get(), &g_settings.insetsDip)) {
    g_settings.insetsDip = {};
    Wh_Log(L"Invalid WorkspaceInsets setting; using 6, 6, 6, 6");
    NoteSettingProblem(L"Insets need four values from 0 to 500; using 6, 6, 6, 6");
  }
  g_settings.autoHideTaskbarSpace = Wh_GetIntSetting(L"workspace.AutoHideTaskbarSpace") != 0;
  g_settings.gapDip = ReadBoundedIntSetting(L"workspace.TileGap", L"Window Gap", 0, 100, 6);
  auto floatingSize = StringSetting::make(L"windowBehavior.FloatingDefaultSize");
  if (!ParseFloatingDefaultSizeSetting(floatingSize.get(), &g_settings.floatingDefaultSizeDip)) {
    g_settings.floatingDefaultSizeDip = {};
    Wh_Log(L"Invalid FloatingDefaultSize setting; using 960, 640");
    NoteSettingProblem(L"Floating Default Size needs width, height (100-4000); using 960, 640");
  }

  // Layouts.
  g_settings.masterPercent = ReadBoundedIntSetting(L"workspace.MasterPercent", L"Master Size", 1, 99, 50);
  g_settings.reverseDwindle = Wh_GetIntSetting(L"workspace.ReverseDwindle") != 0;
  // These two are clamped rather than reset to a default.
  g_settings.adaptiveDwindleSlots =
      static_cast<size_t>(std::clamp(Wh_GetIntSetting(L"workspace.AdaptiveDwindleSlots"), 0, 64));
  g_settings.adaptiveDwindlePercentage =
      std::clamp(Wh_GetIntSetting(L"workspace.AdaptiveDwindlePercentage"), 0, 40);
  auto layout = StringSetting::make(L"workspace.DefaultLayout");
  g_settings.defaultLayout = ParseLayoutSetting(layout.get());
  g_settings.layoutCycle = ReadLayoutCycleSetting();

  // Overflow and workspace rules.
  g_settings.automaticWindowLimit =
      static_cast<size_t>(std::max(0, Wh_GetIntSetting(L"workspace.Overflow.WindowLimit")));
  g_settings.overflowCreateDesktop = StringSettingIs(L"workspace.Overflow.Action", L"new_desktop");
  g_settings.overflowTryOtherMonitors = Wh_GetIntSetting(L"workspace.Overflow.TryOtherMonitors") != 0;
  LoadWorkspaceRules();

  // Behavior choices.
  g_settings.mouseMoveBehavior = StringSettingIs(L"windowBehavior.MouseMoveBehavior", L"swap")
      ? MouseMoveBehavior::Swap : MouseMoveBehavior::Float;
  g_settings.bspSplitEdgePercent =
      ReadBoundedIntSetting(L"windowBehavior.BspSplitEdgePercent", L"BSP Split Edge Size", 0, 50, 25);
  g_settings.keepPinnedOnTop = Wh_GetIntSetting(L"windowBehavior.KeepPinnedOnTop") != 0;
  g_settings.dragPreviewFillOpacity =
      ReadBoundedIntSetting(L"appearance.DragPreview.FillOpacity", L"Drag Preview Fill Opacity", 0, 100, 25);
  g_settings.dragPreviewOutlineOpacity =
      ReadBoundedIntSetting(L"appearance.DragPreview.OutlineOpacity", L"Drag Preview Outline Opacity", 0, 100, 100);
  g_settings.dragPreviewOutlineWidthDip =
      ReadBoundedIntSetting(L"appearance.DragPreview.OutlineWidth", L"Drag Preview Outline Width", 1, 20, 4);
  g_settings.dragPreviewOutlineRadiusDip =
      ReadBoundedIntSetting(L"appearance.DragPreview.OutlineCornerRadius", L"Drag Preview Outline Corner Radius", 0, 32, 8);
  g_settings.dragPreviewIconSizeDip =
      ReadBoundedIntSetting(L"appearance.DragPreview.AppIconSize", L"Drag Preview App Icon Size", 0, 64, 32);
  g_settings.dragPreviewFadeMs =
      ReadBoundedIntSetting(L"appearance.DragPreview.FadeDurationMs", L"Drag Preview Fade Duration", 0, 500, 96);
  g_settings.borderColorsEnabled = Wh_GetIntSetting(L"appearance.BorderColor.Enabled") != 0;
  g_settings.focusedBorderColor = g_settings.pinnedBorderColor = std::nullopt;
  if (g_settings.borderColorsEnabled) {
    g_settings.focusedBorderColor =
        ReadBorderColorSetting(L"appearance.BorderColor.Focused", L"Focused Window Border Color");
    g_settings.pinnedBorderColor =
        ReadBorderColorSetting(L"appearance.BorderColor.Pinned", L"Pinned Window Border Color");
  }
  g_settings.automaticNewWindowPosition =
      StringSettingIs(L"general.AutomaticNewWindowPosition", L"after_focused")
      ? AutomaticNewWindowPosition::AfterFocused : AutomaticNewWindowPosition::LastSlot;
  g_settings.defaultManagementMode = StringSettingIs(L"general.DefaultWindowManagementMode", L"manual")
      ? ManagementMode::Manual : ManagementMode::Automatic;

  // Timing.
  g_settings.conformanceLeaseMs = ReadBoundedIntSetting(L"advanced.ConformanceLeaseMs", L"Keep Windows in Place", 0, 10000, 3000);
  g_settings.conformanceRepairIntervalMs =
      ReadBoundedIntSetting(L"advanced.ConformanceRepairIntervalMs", L"Position Repair Interval", 20, 2000, 75);
  g_settings.reconcileDelayMs = ReadBoundedIntSetting(L"advanced.ReconcileDelayMs", L"Window Change Delay", 20, 2000, 50);
  g_settings.slowApplicationDelayMs = ReadBoundedIntSetting(L"advanced.SlowApplicationDelayMs", L"New Window Retry Delay", 0, 2000, 250);

  LoadWindowRules();

  // Hotkeys. Blank disables a hotkey; an unparseable key is logged and disabled.
  for (const HotkeyBinding& hotkey : kHotkeyBindings) {
    g_settings.*hotkey.key = ReadHotkeySetting<UINT>(hotkey.setting, hotkey.name, ParseHotkeyKey);
  }
  g_settings.resizeStepPercent = ReadBoundedIntSetting(L"hotkeys.WindowSize.StepPercent", L"Step Size", 1, 50, 5);
  LoadArrowKeySettings();

  auto diagnosticsPath = StringSetting::make(L"diagnostics.DiagnosticsOutputPath");
  g_settings.diagnosticsOutputPath =
      *diagnosticsPath.get() ? diagnosticsPath.get() : kDefaultDiagnosticsOutputPath;

  TrayUi::LoadSettings();
}
} // namespace Configuration
