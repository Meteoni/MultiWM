// Old rule format: remove in 1.19, with everything else marked so.
//
// Removing it is deletion only: `git grep "remove in 1.19"`, delete each
// marked piece (a line, a block, the settings section, this file, the old
// format's test function and its call), then run the tests and
// `windhawk-cli source meta --strict`. No other edit is needed.
//
// The tray menu's Convert Old Window Rules: writes the old-format rules
// (windowRules.Rules), as MultiWM reads them, in the new format, to a file in
// the diagnostics folder the user then pastes into Windhawk. A mod can't edit
// its own settings, so this is the migration path.
// Part of MultiWM's single source file; see the include order in src/multiwm/multiwm.cpp.

namespace LegacyWindowRules {

inline constexpr wchar_t kFileName[] = L"MultiWM-Window-Rules.yaml";

// `text` as a YAML scalar: single-quoted, or double-quoted with escapes when it
// holds a control character (a newline would otherwise break the line).
static std::wstring QuoteYaml(const std::wstring& text) {
  if (std::none_of(text.begin(), text.end(), [](wchar_t ch) { return ch < 0x20; })) {
    std::wstring quoted = L"'";
    for (wchar_t ch : text) {
      quoted += ch;
      if (ch == L'\'') quoted += L'\'';
    }
    return quoted + L"'";
  }
  std::wstring quoted = L"\"";
  for (wchar_t ch : text) {
    switch (ch) {
      case L'"': quoted += L"\\\""; break;
      case L'\\': quoted += L"\\\\"; break;
      case L'\n': quoted += L"\\n"; break;
      case L'\r': quoted += L"\\r"; break;
      case L'\t': quoted += L"\\t"; break;
      default:
        if (ch < 0x20) {
          wchar_t escape[8]{};
          swprintf(escape, ARRAYSIZE(escape), L"\\x%02X", static_cast<unsigned>(ch));
          quoted += escape;
        } else {
          quoted += ch;
        }
    }
  }
  return quoted + L"\"";
}

// A match field as the settings write it: comma-separated, a literal comma as
// "\,". A value ending in a backslash gets a space before the separator, which
// the loader trims, so the backslash doesn't escape the comma.
static std::wstring JoinRuleValues(const std::vector<std::wstring>& values) {
  std::wstring joined;
  for (size_t i = 0; i < values.size(); ++i) {
    for (wchar_t ch : values[i]) {
      if (ch == L',') joined += L'\\';
      joined += ch;
    }
    if (i + 1 < values.size()) joined += !values[i].empty() && values[i].back() == L'\\' ? L" , " : L", ";
  }
  return joined;
}

static const wchar_t* MonitorName(RuleMonitor monitor) {
  switch (monitor) {
    case RuleMonitor::Primary: return L"primary";
    case RuleMonitor::NonPrimary: return L"non_primary";
    case RuleMonitor::Specific: return L"specific";
    default: return L"any";
  }
}

// `rules`, converted old-format rows (one match group and one property or
// action each), as rules.WindowRules items. An action runs when MultiWM starts
// managing a window, as the old rules did.
static std::wstring FormatRules(std::span<const WindowRule> rules) {
  std::wstring yaml;
  auto line = [&](const std::wstring& text) { yaml += L"    " + text + L"\r\n"; };
  auto flag = [](bool on) { return on ? L"true" : L"false"; };
  for (const WindowRule& rule : rules) {
    const RuleMatchGroup group = rule.matchGroups.empty() ? RuleMatchGroup{} : rule.matchGroups.front();
    const WindowRuleTreatment treatment = rule.treatment;
    std::wstring size;
    if (treatment == WindowRuleTreatment::FloatingPlacementOverride) {
      size = rule.preserveFloatingSize ? L"App"
             : rule.useWorkspaceSize   ? L"Workspace"
                                       : std::to_wstring(rule.floatingSizeDip.width) + L", " +
                                             std::to_wstring(rule.floatingSizeDip.height);
    }
    line(L"- Name: ''");
    line(L"  Enabled: true");
    line(L"  Match:");
    line(L"    - Process: " + QuoteYaml(JoinRuleValues(group.process.values)));
    line(L"      ProcessMatch: equals");
    line(L"      Class: " + QuoteYaml(JoinRuleValues(group.windowClass.values)));
    line(L"      ClassMatch: equals");
    line(L"      Title: " + QuoteYaml(JoinRuleValues(group.title.values)));
    line(L"      TitleMatch: contains");
    line(L"      CaseSensitive: false");
    line(L"  Properties:");
    line(std::wstring(L"    Exclude: ") + flag(treatment == WindowRuleTreatment::Exclude));
    line(std::wstring(L"    AlwaysFloat: ") + flag(treatment == WindowRuleTreatment::AlwaysFloating));
    line(std::wstring(L"    DragMovesOwner: ") + flag(treatment == WindowRuleTreatment::TraceToOwner));
    line(L"    KeepOnTop: false");
    line(L"    FloatingSize: " + QuoteYaml(size));
    line(L"  Actions:");
    line(L"    'On':");
    line(L"      Discovered: true");
    line(L"      TitleChange: false");
    line(L"      Focus: false");
    line(L"    RunOnce: true");
    line(L"    Commands:");
    line(std::wstring(L"      - Action: ") + (IsRuleProperty(treatment) ? L"none" : RuleCommandInfo(treatment).settingName));
    line(std::wstring(L"        Monitor: ") + MonitorName(rule.monitor));
    line(L"        MonitorId: " + QuoteYaml(rule.monitorId));
    line(L"        DesktopNumber: " + std::to_wstring(rule.desktopNumber));
    line(L"        DesktopName: " + QuoteYaml(rule.desktopNameContains));
    line(std::wstring(L"        FollowWindow: ") + flag(rule.followWindow));
  }
  return yaml;
}

// The old-format rules MultiWM read. LoadWindowRules puts them last, one
// WindowRule per row.
static std::span<const WindowRule> ConvertedRules() {
  const std::vector<WindowRule>& rules = g_settings.windowRules;
  const size_t count = std::min(g_settings.legacyWindowRuleCount, rules.size());
  return {rules.data() + rules.size() - count, count};
}

// The file's text: how to use it, then the rules section.
static std::wstring ConversionText(const std::wstring& path) {
  return L"# MultiWM's old-format window rules, converted. Written by the tray menu's\r\n"
         L"# Convert Old Window Rules to " + path + L"\r\n"
         L"# In Windhawk, edit MultiWM's settings as YAML, then:\r\n"
         L"# 1. Replace the rules: section with the one below. If WindowRules already\r\n"
         L"#    has rules of yours, add only the lines from \"- Name:\" on under them.\r\n"
         L"# 2. Under windowRules:, change Rules to: Rules: []\r\n"
         L"# 3. Save.\r\n"
         L"rules:\r\n"
         L"  WindowRules:\r\n" +
         FormatRules(ConvertedRules());
}

// Writes the conversion to kFileName in the diagnostics folder, replacing an
// earlier one, opens it, and says where it is. WM thread only.
void WriteConversion() {
  if (!g_settings.legacyWindowRuleCount) return;
  const std::wstring directory = Diagnostics::ExpandDiagnosticPath(g_settings.diagnosticsOutputPath);
  std::wstring path = directory;
  if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += L'\\';
  path += kFileName;
  DWORD error = ERROR_SUCCESS;
  if (!Diagnostics::EnsureDiagnosticDirectory(directory)) {
    error = GetLastError();
  } else {
    // Written beside it first, so a failed write keeps the earlier file.
    const std::wstring partial = path + L".tmp";
    DeleteFileW(partial.c_str());
    if (Diagnostics::WriteUtf8DiagnosticFile(partial, ConversionText(path), &error) &&
        !MoveFileExW(partial.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
      error = GetLastError();
      DeleteFileW(partial.c_str());
    }
  }
  if (error != ERROR_SUCCESS) {
    Wh_Log(L"Failed to write converted window rules to %s: %lu", path.c_str(), error);
    TrayUi::ShowCommandFailureToast(L"Couldn't save the converted rules; see the log");
    return;
  }
  Wh_Log(L"Converted window rules written to %s", path.c_str());
  const std::wstring toast = L"Converted rules saved to " + path;
  TrayUi::ShowCommandFailureToast(toast.c_str());
  // No app opens .yaml files on many systems: fall back to Notepad, then to the
  // folder with the file selected.
  auto opened = [](HINSTANCE result) { return reinterpret_cast<INT_PTR>(result) > 32; };
  const std::wstring quoted = L"\"" + path + L"\"";
  if (!opened(ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) &&
      !opened(ShellExecuteW(nullptr, L"open", L"notepad.exe", quoted.c_str(), nullptr, SW_SHOWNORMAL))) {
    const std::wstring select = L"/select," + quoted;
    ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
  }
}

}  // namespace LegacyWindowRules
