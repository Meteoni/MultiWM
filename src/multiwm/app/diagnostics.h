namespace Diagnostics {

//
// Diagnostics are intentionally snapshot-based. The WM accumulates only cheap
// counters and a bounded in-memory event tail while running; disk I/O happens
// only when the user explicitly invokes the diagnostic hotkey.

static const wchar_t* DiagnosticLayoutName(TileLayout layout) {
  if (layout == TileLayout::COUNT) return L"COUNT";
  const LayoutNames* names = FindLayoutNames(layout);
  return names ? names->diagnostic : L"Unknown";
}

static const wchar_t* DiagnosticManageStateName(ManageState state) {
  switch (state) {
    case ManageState::Tiled: return L"Tiled";
    case ManageState::Floating: return L"Floating";
    case ManageState::Suspended: return L"Suspended";
    default: return L"Unknown";
  }
}

static const wchar_t* DiagnosticSuspensionReasonName(SuspensionReason reason) {
  switch (reason) {
    case SuspensionReason::None: return L"None";
    case SuspensionReason::Hidden: return L"Hidden";
    case SuspensionReason::Minimized: return L"Minimized";
    case SuspensionReason::Maximized: return L"Maximized";
    case SuspensionReason::Pinned: return L"Pinned";
    default: return L"Unknown";
  }
}

static const wchar_t* DiagnosticPlacementResultName(PlacementResult result) {
  switch (result) {
    case PlacementResult::Success: return L"Success";
    case PlacementResult::SuppressedByPhysicalState: return L"SuppressedByPhysicalState";
    case PlacementResult::AdjustedByWindow: return L"AdjustedByWindow";
    case PlacementResult::AccessDenied: return L"AccessDenied";
    case PlacementResult::Refused: return L"Refused";
    case PlacementResult::Dead: return L"Dead";
    case PlacementResult::Unresponsive: return L"Unresponsive";
    default: return L"Unknown";
  }
}

static const wchar_t* DiagnosticMouseMoveBehaviorName(MouseMoveBehavior behavior) {
  return behavior == MouseMoveBehavior::Swap ? L"Swap" : L"Float";
}

class ReportBuilder {
 public:
  void Line() { text_ += L"\r\n"; }

  void Line(const wchar_t* format, ...) {
    va_list args;
    va_start(args, format);
    AppendFormat(format, args);
    va_end(args);
    text_ += L"\r\n";
  }

  void TextLine(const wchar_t* prefix, const std::wstring& value) {
    if (prefix) text_ += prefix;
    text_ += value;
    text_ += L"\r\n";
  }

  void Section(const wchar_t* title) {
    Line();
    Line(L"[%ls]", title);
    Line(L"------------------------------------------------------------");
  }

  const std::wstring& Text() const { return text_; }

 private:
  void AppendFormat(const wchar_t* format, va_list args) {
    size_t capacity = 512;
    while (capacity <= 65536) {
      std::vector<wchar_t> buffer(capacity);
      va_list copy;
      va_copy(copy, args);
      int written = vswprintf(buffer.data(), buffer.size(), format, copy);
      va_end(copy);
      if (written >= 0 && static_cast<size_t>(written) < buffer.size()) {
        text_.append(buffer.data(), static_cast<size_t>(written));
        return;
      }
      capacity *= 2;
    }
    text_ += L"<formatting failed>";
  }

  std::wstring text_;
};

static std::wstring DiagnosticGuidString(const GUID& guid) {
  wchar_t buffer[64]{};
  if (StringFromGUID2(guid, buffer, ARRAYSIZE(buffer)) > 0) return buffer;
  return L"{GUID_FORMAT_FAILED}";
}

static std::wstring DiagnosticRectString(const RECT& rect) {
  wchar_t buffer[128]{};
  swprintf(
      buffer, ARRAYSIZE(buffer), L"[%ld,%ld,%ld,%ld] (%ldx%ld)",
      rect.left, rect.top, rect.right, rect.bottom,
      rect.right - rect.left, rect.bottom - rect.top);
  return buffer;
}

static std::wstring DiagnosticWeightsString(const std::vector<double>& weights) {
  std::wstring result = L"[";
  for (size_t i = 0; i < weights.size(); ++i) {
    wchar_t buffer[64]{};
    swprintf(buffer, ARRAYSIZE(buffer), L"%.9g", weights[i]);
    if (i) result += L", ";
    result += buffer;
  }
  result += L"]";
  return result;
}

// The BSP tree in preorder. A split includes its ratio and any saved direction.
static std::wstring DiagnosticBspTreeString(const BspTree& tree) {
  std::wstring result;
  std::vector<size_t> pending;  // Children still to print at each open split.
  for (const BspNode& node : tree.Nodes()) {
    wchar_t buffer[64]{};
    if (BspTree::IsSplit(node)) {
      const wchar_t* direction = !node.direction ? L"" : *node.direction == Layout::Axis::X ? L"X" : L"Y";
      swprintf(buffer, ARRAYSIZE(buffer), L"%.3g%ls(", node.ratio, direction);
      result += buffer;
      pending.push_back(2);
      continue;
    }
    swprintf(buffer, ARRAYSIZE(buffer), L"%p", static_cast<void*>(node.window));
    result += buffer;
    while (!pending.empty() && --pending.back() == 0) {
      pending.pop_back();
      result += L")";
    }
    if (!pending.empty()) result += L" ";
  }
  return result;
}

static std::wstring DiagnosticLayoutCycleString(const std::vector<TileLayout>& layouts) {
  std::wstring result;
  for (size_t i = 0; i < layouts.size(); ++i) {
    if (i) result += L" -> ";
    result += DiagnosticLayoutName(layouts[i]);
  }
  return result.empty() ? L"<empty>" : result;
}

static std::wstring DiagnosticSanitizeText(const wchar_t* text) {
  if (!text || !*text) return L"";
  std::wstring result = text;
  for (wchar_t& ch : result) {
    if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
  }
  return result;
}

static const wchar_t* DiagnosticDisplayText(const std::wstring& text) {
  return text.empty() ? L"<unavailable>" : text.c_str();
}

static std::wstring DiagnosticDurationString(ULONGLONG milliseconds) {
  ULONGLONG remaining = milliseconds;
  const ULONGLONG days = remaining / 86400000ULL;
  remaining %= 86400000ULL;
  const ULONGLONG hours = remaining / 3600000ULL;
  remaining %= 3600000ULL;
  const ULONGLONG minutes = remaining / 60000ULL;
  remaining %= 60000ULL;
  const ULONGLONG seconds = remaining / 1000ULL;
  const ULONGLONG ms = remaining % 1000ULL;

  wchar_t buffer[96]{};
  if (days) {
    swprintf(
        buffer, ARRAYSIZE(buffer), L"%llud %02llu:%02llu:%02llu.%03llu",
        days, hours, minutes, seconds, ms);
  } else {
    swprintf(
        buffer, ARRAYSIZE(buffer), L"%02llu:%02llu:%02llu.%03llu",
        hours, minutes, seconds, ms);
  }
  return buffer;
}

static std::wstring DiagnosticSystemTimeString(const SYSTEMTIME& time) {
  wchar_t buffer[96]{};
  swprintf(
      buffer, ARRAYSIZE(buffer), L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
      time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute,
      time.wSecond, time.wMilliseconds);
  return buffer;
}

static std::wstring ExpandDiagnosticPath(const std::wstring& raw) {
  if (raw.empty()) return {};

  DWORD required = ExpandEnvironmentStringsW(raw.c_str(), nullptr, 0);
  std::wstring expanded;
  if (required > 0) {
    std::vector<wchar_t> buffer(required);
    DWORD written = ExpandEnvironmentStringsW(raw.c_str(), buffer.data(), required);
    if (written > 0 && written <= required) expanded.assign(buffer.data());
  }
  if (expanded.empty()) expanded = raw;

  DWORD fullRequired = GetFullPathNameW(expanded.c_str(), 0, nullptr, nullptr);
  if (!fullRequired) return expanded;
  std::vector<wchar_t> full(fullRequired + 1);
  if (!GetFullPathNameW(expanded.c_str(), static_cast<DWORD>(full.size()), full.data(), nullptr)) {
    return expanded;
  }
  return full.data();
}

static bool EnsureDiagnosticDirectory(std::wstring path) {
  if (path.empty()) {
    SetLastError(ERROR_PATH_NOT_FOUND);
    return false;
  }
  for (wchar_t& ch : path) {
    if (ch == L'/') ch = L'\\';
  }

  while (path.size() > 3 && path.back() == L'\\') path.pop_back();

  DWORD attributes = GetFileAttributesW(path.c_str());
  if (attributes != INVALID_FILE_ATTRIBUTES) {
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) return true;
    SetLastError(ERROR_DIRECTORY);
    return false;
  }

  size_t scanFrom = 0;
  if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') {
    scanFrom = 3;
  } else if (path.rfind(L"\\\\", 0) == 0) {
    // Skip the \\server\share portion of a UNC path before creating children.
    size_t serverEnd = path.find(L'\\', 2);
    if (serverEnd == std::wstring::npos) {
      SetLastError(ERROR_BAD_NETPATH);
      return false;
    }
    size_t shareEnd = path.find(L'\\', serverEnd + 1);
    scanFrom = shareEnd == std::wstring::npos ? path.size() : shareEnd + 1;
  }

  for (size_t i = scanFrom; i < path.size(); ++i) {
    if (path[i] != L'\\') continue;
    std::wstring prefix = path.substr(0, i);
    if (prefix.empty()) continue;
    DWORD prefixAttributes = GetFileAttributesW(prefix.c_str());
    if (prefixAttributes != INVALID_FILE_ATTRIBUTES) continue;
    if (!CreateDirectoryW(prefix.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS) {
      return false;
    }
  }

  if (!CreateDirectoryW(path.c_str(), nullptr) &&
      GetLastError() != ERROR_ALREADY_EXISTS) {
    return false;
  }
  attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// Writes all `size` bytes, in chunks WriteFile accepts. False, with the reason
// in `*outError`, on the first failed or empty write.
static bool WriteAllBytes(HANDLE file, const void* data, size_t size, DWORD* outError) {
  const BYTE* cursor = static_cast<const BYTE*>(data);
  while (size > 0) {
    const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, static_cast<size_t>(0x7ffff000)));
    DWORD chunkWritten = 0;
    if (!WriteFile(file, cursor, chunk, &chunkWritten, nullptr)) {
      *outError = GetLastError();
      if (*outError == ERROR_SUCCESS) *outError = ERROR_WRITE_FAULT;
      return false;
    }
    if (chunkWritten == 0) {
      *outError = ERROR_WRITE_FAULT;
      return false;
    }
    cursor += chunkWritten;
    size -= chunkWritten;
  }
  return true;
}

// `text` as UTF-8 in `*out` (empty for empty text). False, with the reason in
// `*outError`, when Windows can't convert it.
static bool WideToUtf8(const std::wstring& text, std::vector<char>* out, DWORD* outError) {
  out->clear();
  if (text.empty()) return true;
  SetLastError(ERROR_SUCCESS);
  const int byteCount = WideCharToMultiByte(
      CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (byteCount > 0) {
    out->resize(static_cast<size_t>(byteCount));
    SetLastError(ERROR_SUCCESS);
    if (WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out->data(),
                            byteCount, nullptr, nullptr) == byteCount) {
      return true;
    }
  }
  *outError = GetLastError();
  if (*outError == ERROR_SUCCESS) *outError = ERROR_NO_UNICODE_TRANSLATION;
  return false;
}

// Creates `path` (never replacing a file) holding `text` as UTF-8 with a byte
// order mark. On failure the partial file is deleted and `*outError` (optional)
// says why; ERROR_FILE_EXISTS means the name is taken.
static bool WriteUtf8DiagnosticFile(
    const std::wstring& path, const std::wstring& text, DWORD* outError) {
  if (outError) *outError = ERROR_SUCCESS;
  HANDLE file = CreateFileW(
      path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW,
      FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    if (outError) *outError = GetLastError();
    return false;
  }

  DWORD error = ERROR_SUCCESS;
  const BYTE bom[] = {0xEF, 0xBB, 0xBF};
  std::vector<char> utf8;
  const bool success = WriteAllBytes(file, bom, sizeof(bom), &error) &&
                       WideToUtf8(text, &utf8, &error) &&
                       WriteAllBytes(file, utf8.data(), utf8.size(), &error);
  if (!success && outError) *outError = error != ERROR_SUCCESS ? error : ERROR_WRITE_FAULT;
  CloseHandle(file);
  if (!success) DeleteFileW(path.c_str());
  return success;
}

static bool WriteReportToConfiguredDirectory(
    const std::wstring& report, std::wstring* outPath, DWORD* outError) {
  if (outPath) outPath->clear();
  if (outError) *outError = ERROR_SUCCESS;

  const std::wstring directory = ExpandDiagnosticPath(g_settings.diagnosticsOutputPath);
  if (!EnsureDiagnosticDirectory(directory)) {
    if (outError) *outError = GetLastError();
    return false;
  }

  SYSTEMTIME local{};
  GetLocalTime(&local);
  wchar_t baseName[128]{};
  swprintf(
      baseName, ARRAYSIZE(baseName),
      L"MultiWM-Diagnostics-%04u%02u%02u-%02u%02u%02u",
      local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute,
      local.wSecond);

  for (int suffix = 0; suffix < 1000; ++suffix) {
    std::wstring fileName = baseName;
    if (suffix) {
      fileName += L"-";
      fileName += std::to_wstring(suffix + 1);
    }
    fileName += L".txt";

    std::wstring path = directory;
    if (!path.empty() && path.back() != L'\\' && path.back() != L'/') path += L'\\';
    path += fileName;

    DWORD error = ERROR_SUCCESS;
    if (WriteUtf8DiagnosticFile(path, report, &error)) {
      if (outPath) *outPath = path;
      return true;
    }
    if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) {
      if (outError) *outError = error;
      return false;
    }
  }

  if (outError) *outError = ERROR_FILE_EXISTS;
  return false;
}

struct DiagnosticWindowIdentity {
  bool hwndAlive = false;
  DWORD livePid = 0;
  bool pidMatchesRecord = false;
  std::wstring processName;
  std::wstring imagePath;
  std::wstring className;
  std::wstring title;

  bool visible = false;
  bool minimized = false;
  bool maximized = false;
  bool cloaked = false;
  bool hasFrame = false;
  RECT frame{};
  HMONITOR monitor = nullptr;
  UINT dpi = 96;
};

static DiagnosticWindowIdentity DiagnosticReadWindowIdentity(
    HWND hwnd, DWORD recordPid) {
  DiagnosticWindowIdentity identity;
  identity.hwndAlive = hwnd && IsWindow(hwnd);

  if (identity.hwndAlive) {
    GetWindowThreadProcessId(hwnd, &identity.livePid);
    identity.pidMatchesRecord = recordPid != 0 && identity.livePid == recordPid;
    identity.visible = IsWindowVisible(hwnd) != FALSE;
    identity.minimized = IsIconic(hwnd) != FALSE;
    identity.maximized = IsZoomed(hwnd) != FALSE;
    identity.cloaked = Platform::Windows::IsWindowCloaked(hwnd);
    identity.hasFrame = Platform::Windows::GetWindowFrameRect(hwnd, &identity.frame) &&
                        identity.frame.right > identity.frame.left &&
                        identity.frame.bottom > identity.frame.top;
    identity.monitor = Platform::Windows::GetWindowPhysicalMonitor(hwnd);
    if (identity.monitor) identity.dpi = Platform::Monitors::GetMonitorEffectiveDpi(identity.monitor);

    wchar_t className[256]{};
    if (GetClassNameW(hwnd, className, ARRAYSIZE(className)) > 0) {
      identity.className = DiagnosticSanitizeText(className);
    }

    wchar_t title[512]{};
    if (GetWindowTextW(hwnd, title, ARRAYSIZE(title)) > 0) {
      identity.title = DiagnosticSanitizeText(title);
    }
  }

  DWORD queryPid = identity.livePid ? identity.livePid : recordPid;
  if (queryPid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, queryPid);
    if (process) {
      std::vector<wchar_t> path(32768);
      DWORD chars = static_cast<DWORD>(path.size());
      if (QueryFullProcessImageNameW(process, 0, path.data(), &chars) && chars > 0) {
        identity.imagePath.assign(path.data(), chars);
        const wchar_t* base = wcsrchr(identity.imagePath.c_str(), L'\\');
        identity.processName = base ? base + 1 : identity.imagePath;
      }
      CloseHandle(process);
    }
  }

  return identity;
}

static bool DiagnosticIsMinimizedSentinelFrame(const RECT& frame) {
  return frame.left <= -30000 || frame.top <= -30000;
}

struct DiagnosticRecordAudit {
  bool deadHwnd = false;
  bool pidMismatch = false;
  bool hasPlacementFailure = false;
};

static DiagnosticRecordAudit DiagnosticDumpWindowRecord(
    ReportBuilder& report, const Workspace& state, HWND mapHwnd,
    const WindowRecord& record, const wchar_t* prefix, size_t ordinal) {
  DiagnosticRecordAudit audit;
  const size_t activeIndex = state.TiledIndex(mapHwnd);
  const size_t logicalIndex = state.LogicalIndex(mapHwnd);
  const bool hasActiveIndex = activeIndex != Workspace::kNotFound;
  const bool hasLogicalIndex = logicalIndex != Workspace::kNotFound;

  report.Line(
      L"  %ls[%zu] logicalIndex=%ls activeIndex=%ls hwnd=%p",
      prefix, ordinal,
      hasLogicalIndex ? std::to_wstring(logicalIndex).c_str() : L"-",
      hasActiveIndex ? std::to_wstring(activeIndex).c_str() : L"-",
      reinterpret_cast<void*>(mapHwnd));
  report.Line(
      L"      recordHwnd=%p pid=%lu state=%ls suspension=%ls alwaysFloating=%d",
      reinterpret_cast<void*>(record.hwnd), record.pid,
      DiagnosticManageStateName(record.state),
      DiagnosticSuspensionReasonName(record.suspensionReason),
      record.alwaysFloating ? 1 : 0);

  DiagnosticWindowIdentity identity = DiagnosticReadWindowIdentity(mapHwnd, record.pid);
  audit.deadHwnd = !identity.hwndAlive;
  audit.pidMismatch = identity.hwndAlive && record.pid != 0 && !identity.pidMatchesRecord;
  audit.hasPlacementFailure =
      record.lastPlacementResult != PlacementResult::Success &&
      record.lastPlacementResult != PlacementResult::SuppressedByPhysicalState;

  report.Line(
      L"      identity: hwndAlive=%d livePid=%lu pidMatchesRecord=%d process=%ls",
      identity.hwndAlive ? 1 : 0, identity.livePid,
      identity.pidMatchesRecord ? 1 : 0,
      DiagnosticDisplayText(identity.processName));
  report.TextLine(L"      image: ", identity.imagePath.empty() ? L"<unavailable>" : identity.imagePath);
  report.TextLine(L"      class: ", identity.className.empty() ? L"<unavailable>" : identity.className);
  report.TextLine(L"      title: ", identity.title.empty() ? L"<unavailable>" : identity.title);
  report.Line(
      L"      liveState: visible=%d minimized=%d maximized=%d cloaked=%d monitor=%p dpi=%u",
      identity.visible ? 1 : 0, identity.minimized ? 1 : 0,
      identity.maximized ? 1 : 0, identity.cloaked ? 1 : 0,
      reinterpret_cast<void*>(identity.monitor), identity.dpi);
  if (identity.minimized && identity.hasFrame &&
      DiagnosticIsMinimizedSentinelFrame(identity.frame)) {
    report.Line(L"      liveFrame=<Windows minimized sentinel omitted>");
  } else if (identity.hasFrame) {
    report.Line(L"      liveFrame=%ls", DiagnosticRectString(identity.frame).c_str());
  } else {
    report.Line(L"      liveFrame=<unavailable>");
  }

  report.Line(
      L"      capabilities: move=%d resize=%d topmost=%d",
      record.canMove ? 1 : 0, record.canResize ? 1 : 0, record.topmost ? 1 : 0);
  report.Line(
      L"      constraints: generation=%llu settling=%d valid=%d dpi=%u min=%ldx%ld max=%ldx%ld timeout=%d error=%lu",
      static_cast<unsigned long long>(record.tilingGeneration),
      record.settling ? 1 : 0,
      record.constraints.valid ? 1 : 0, record.constraints.dpi,
      record.constraints.minWidth, record.constraints.minHeight,
      record.constraints.maxWidth, record.constraints.maxHeight,
      record.constraints.lastProbeError == ERROR_TIMEOUT ? 1 : 0,
      record.constraints.lastProbeError);
  report.Line(
      L"      placement: result=%ls",
      DiagnosticPlacementResultName(record.lastPlacementResult));
  report.Line(L"      lastRequested=%ls", DiagnosticRectString(record.lastRequestedRect).c_str());
  report.Line(L"      lastObserved =%ls", DiagnosticRectString(record.lastObservedRect).c_str());

  if (record.hasFloatingRect) {
    report.Line(
        L"      floatingGeometry=%ls dpi=%u monitor=%p",
        DiagnosticRectString(record.floatingRect).c_str(), record.floatingDpi,
        reinterpret_cast<void*>(MonitorFromRect(&record.floatingRect, MONITOR_DEFAULTTONULL)));
  } else {
    report.Line(L"      floatingGeometry=none");
  }
  if (record.pendingFloatingPlacement) {
    report.Line(L"      awaitingFloatingPlacement: intent=%d anchor=(%ld,%ld)",
                static_cast<int>(record.pendingFloatingPlacement->intent),
                record.pendingFloatingPlacement->anchor.x, record.pendingFloatingPlacement->anchor.y);
  }

  if (record.hasSavedSlot) {
    report.Line(
        L"      savedSlot: index=%zu weight=%.9g hasWeight=%d wasMaster=%d",
        record.savedSlot.index, record.savedSlot.weight,
        record.savedSlot.hasWeight ? 1 : 0, record.savedSlot.wasMaster ? 1 : 0);
  } else {
    report.Line(L"      savedSlot: none");
  }
  return audit;
}

static uint64_t CounterDelta(uint64_t current, uint64_t previous) {
  return current >= previous ? current - previous : current;
}

static void DiagnosticCounterRow(
    ReportBuilder& report, const wchar_t* label, uint64_t current,
    uint64_t previous, ULONGLONG uptimeMs, ULONGLONG intervalMs) {
  const uint64_t delta = CounterDelta(current, previous);
  const double lifetimeRate = uptimeMs
      ? static_cast<double>(current) * 60000.0 / static_cast<double>(uptimeMs)
      : 0.0;
  const double intervalRate = intervalMs
      ? static_cast<double>(delta) * 60000.0 / static_cast<double>(intervalMs)
      : 0.0;
  report.Line(
      L"%-34ls %12llu %12llu %12.2f %12.2f",
      label, static_cast<unsigned long long>(current),
      static_cast<unsigned long long>(delta), lifetimeRate, intervalRate);
}

static void DiagnosticCounterHeader(ReportBuilder& report) {
  report.Line(L"%-34ls %12ls %12ls %12ls %12ls", L"counter", L"total", L"since dump", L"total/min", L"period/min");
  report.Line(L"%-34ls %12ls %12ls %12ls %12ls", L"----------------------------------", L"------------", L"------------", L"------------", L"------------");
}

static void DumpDerivedPerformanceIndicators(
    ReportBuilder& report, const Counters& c) {
  const double coalescingFactor = c.lifecycleReconciles
      ? static_cast<double>(c.lifecycleScheduleRequests) /
            static_cast<double>(c.lifecycleReconciles)
      : 0.0;
  const double hwndsPerReconcile = c.reconcileCalls
      ? static_cast<double>(c.reconcileWindowsExamined) /
            static_cast<double>(c.reconcileCalls)
      : 0.0;
  const double hwndsPerEnumeration = c.enumWindowsPasses
      ? static_cast<double>(c.enumWindowsVisited) /
            static_cast<double>(c.enumWindowsPasses)
      : 0.0;
  const double placementNoOpPercent = c.placementChecks
      ? static_cast<double>(c.placementNoOps) * 100.0 /
            static_cast<double>(c.placementChecks)
      : 0.0;
  const uint64_t problematicPlacements = c.placementAdjusted +
      c.placementAccessDenied + c.placementRefused + c.placementDead;
  const double placementProblemPercent = c.placementChecks
      ? static_cast<double>(problematicPlacements) * 100.0 /
            static_cast<double>(c.placementChecks)
      : 0.0;

  report.Line(L"Derived indicators:");
  report.Line(
      L"  lifecycle coalescing factor: %.2f schedule requests / settled reconcile",
      coalescingFactor);
  report.Line(
      L"  average known HWNDs examined per reconcile call: %.2f",
      hwndsPerReconcile);
  report.Line(
      L"  average top-level HWNDs visited per EnumWindows pass: %.2f",
      hwndsPerEnumeration);
  report.Line(
      L"  placement checks avoided by already-correct geometry: %.2f%%",
      placementNoOpPercent);
  report.Line(
      L"  placement checks ending adjusted/refused/dead: %.2f%%",
      placementProblemPercent);
}

// One row of the counter tables: display label and the Counters field it shows.
struct DiagnosticCounterRowSpec {
  const wchar_t* label;
  uint64_t Counters::*field;
};

static constexpr DiagnosticCounterRowSpec kChurnCounterRows[] = {
    {L"Lifecycle events processed", &Counters::lifecycleEventsProcessed},
    {L"  destroy", &Counters::lifecycleDestroy},
    {L"  minimize start", &Counters::lifecycleMinimizeStart},
    {L"  minimize end", &Counters::lifecycleMinimizeEnd},
    {L"  state change", &Counters::lifecycleStateChange},
    {L"  location change", &Counters::lifecycleLocationChange},
    {L"  hide", &Counters::lifecycleHide},
    {L"  show", &Counters::lifecycleShow},
    {L"  cloaked", &Counters::lifecycleCloaked},
    {L"  uncloaked", &Counters::lifecycleUncloaked},
    {L"  title change", &Counters::lifecycleTitleChange},
    {L"Lifecycle schedule requests", &Counters::lifecycleScheduleRequests},
    {L"Lifecycle timer resets", &Counters::lifecycleTimerResets},
    {L"Settled lifecycle reconciles", &Counters::lifecycleReconciles},
    {L"Dirty HWNDs processed", &Counters::lifecycleDirtyWindowsProcessed},
    {L"Move/size end messages", &Counters::moveSizeEndMessages},
    {L"Foreground/tray refreshes", &Counters::trayRefreshMessages},
    {L"User move gestures", &Counters::userMoveGestures},
    {L"User resize gestures", &Counters::userResizeGestures},
    {L"Unclassified/no-op gestures", &Counters::userNoopGestures},
    {L"Floating geometry user updates", &Counters::floatingGeometryUserUpdates},
    {L"Tiled drag -> Floating actions", &Counters::tiledFloatActions},
    {L"Tiled drag swap actions", &Counters::tiledSwapActions},
    {L"Divider weight updates", &Counters::dividerUpdates},
    {L"Rejected resize gestures", &Counters::rejectedResizeGestures},
    {L"Reconcile calls", &Counters::reconcileCalls},
    {L"Known HWNDs examined", &Counters::reconcileWindowsExamined},
    {L"Workspace saves", &Counters::workspaceSaves},
    {L"Workspace migrations", &Counters::workspaceMigrations},
};

static constexpr DiagnosticCounterRowSpec kPlacementCounterRows[] = {
    {L"EnumWindows passes", &Counters::enumWindowsPasses},
    {L"Top-level HWNDs visited", &Counters::enumWindowsVisited},
    {L"Tile candidates collected", &Counters::tileCandidatesCollected},
    {L"Arrange calls", &Counters::arrangeCalls},
    {L"Arrange passes", &Counters::arrangePasses},
    {L"Layout plans built", &Counters::layoutPlansBuilt},
    {L"Placement checks", &Counters::placementChecks},
    {L"Placement no-ops", &Counters::placementNoOps},
    {L"Placement preflight stops", &Counters::placementPreflightStops},
    {L"SetWindowPos calls", &Counters::setWindowPosCalls},
    {L"Placement success", &Counters::placementSuccess},
    {L"Suppressed by physical state", &Counters::placementSuppressedByPhysicalState},
    {L"Adjusted by window", &Counters::placementAdjusted},
    {L"Placement access denied", &Counters::placementAccessDenied},
    {L"Placement refused", &Counters::placementRefused},
    {L"Placement dead HWND", &Counters::placementDead},
    {L"Placement deferred (unresponsive)", &Counters::placementUnresponsive},
    {L"Floating geometry repairs", &Counters::floatingGeometryRepairs},
    {L"Constraint probes", &Counters::constraintProbeAttempts},
    {L"  constraint probe successes", &Counters::constraintProbeSuccesses},
    {L"  constraint probe timeouts", &Counters::constraintProbeTimeouts},
    {L"  constraint probe failures", &Counters::constraintProbeFailures},
    {L"Constraint-unsatisfiable plans", &Counters::constraintUnsatisfiablePlans},
    {L"Constraint-triggered floats", &Counters::constraintFloats},
    {L"Conformance leases started", &Counters::conformanceLeasesStarted},
    {L"Conformance lease reinforcement attempts", &Counters::conformanceLeaseRepairs},
    {L"Conformance lease deferred burst repairs", &Counters::conformanceLeaseDeferredRepairs},
    {L"Conformance deadlines completed compliant", &Counters::conformanceLeaseExpiredCompliant},
    {L"Conformance deadlines floated window", &Counters::conformanceLeaseExpiredFloats},
    {L"Conformance deadlines kept floating frame", &Counters::conformanceLeaseExpiredAdopted},
    {L"Conformance deadline stale/cancelled verdicts", &Counters::conformanceLeaseExpiredStale},
};

static constexpr DiagnosticCounterRowSpec kRuntimeCounterRows[] = {
    {L"Native VD changes processed", &Counters::virtualDesktopChangesProcessed},
    {L"Fallback VD changes detected", &Counters::virtualDesktopFallbackChanges},
    {L"VD API init attempts", &Counters::vdApiInitAttempts},
    {L"VD API init successes", &Counters::vdApiInitSuccesses},
    {L"VD API init failures", &Counters::vdApiInitFailures},
    {L"VD API reinitializations", &Counters::vdApiReinitializations},
    {L"VD notification register attempts", &Counters::vdNotificationRegisterAttempts},
    {L"VD notification register successes", &Counters::vdNotificationRegisterSuccesses},
    {L"VD notification register failures", &Counters::vdNotificationRegisterFailures},
    {L"Runtime maintenance runs", &Counters::runtimeMaintenanceRuns},
    {L"Runtime maintenance retries", &Counters::runtimeMaintenanceRetries},
    {L"Runtime maintenance exhausted", &Counters::runtimeMaintenanceExhausted},
    {L"Explorer restart signals", &Counters::shellRestartSignals},
    {L"Display/work-area signals", &Counters::displayTopologySignals},
    {L"WinEvent hook install failures", &Counters::winEventHookInstallFailures},
    {L"Tile commands", &Counters::tileCommands},
    {L"Pause commands", &Counters::pauseCommands},
    {L"Layout cycle commands", &Counters::layoutCycleCommands},
    {L"Float focused commands", &Counters::floatFocusedCommands},
    {L"Swap master commands", &Counters::swapMasterCommands},
    {L"Window rule commands run", &Counters::windowRuleCommands},
    {L"Promote window commands", &Counters::promoteWindowCommands},
    {L"Demote window commands", &Counters::demoteWindowCommands},
    {L"Grow window commands", &Counters::growWindowCommands},
    {L"Shrink window commands", &Counters::shrinkWindowCommands},
    {L"Reset window size commands", &Counters::resetWindowSizeCommands},
    {L"Arrow focus commands", &Counters::arrowFocusCommands},
    {L"Arrow move commands", &Counters::arrowMoveCommands},
    {L"Arrow resize commands", &Counters::arrowResizeCommands},
    {L"Dropped hotkey repeats", &Counters::droppedHotkeyRepeats},
    {L"Rejected order commands", &Counters::rejectedOrderCommands},
    {L"Rejected layout changes", &Counters::rejectedLayoutChanges},
};

static constexpr DiagnosticCounterRowSpec kCompanionCounterRows[] = {
    {L"Companion snapshot rebuilds", &Counters::companionRebuilds},
    {L"  within 16 ms of the previous", &Counters::companionBurstRebuilds},
    {L"  unchanged, not written", &Counters::companionUnchangedRebuilds},
    {L"Companion snapshot writes", &Counters::companionWrites},
    {L"Companion rebuild time (us)", &Counters::companionRebuildMicroseconds},
};

static void DumpCounterSection(
    ReportBuilder& report, const wchar_t* title, std::span<const DiagnosticCounterRowSpec> rows,
    const Counters& c, const Counters& previous, ULONGLONG uptimeMs, ULONGLONG intervalMs) {
  report.Line(title);
  DiagnosticCounterHeader(report);
  for (const DiagnosticCounterRowSpec& row : rows) {
    DiagnosticCounterRow(report, row.label, c.*row.field, previous.*row.field, uptimeMs, intervalMs);
  }
}

static void DumpCounters(
    ReportBuilder& report, const Counters& c, const Counters& previous,
    ULONGLONG uptimeMs, ULONGLONG intervalMs) {
  DumpCounterSection(report, L"Event / reconciliation churn", kChurnCounterRows, c, previous, uptimeMs, intervalMs);
  report.Line();
  DumpCounterSection(report, L"Enumeration / layout / placement", kPlacementCounterRows, c, previous, uptimeMs, intervalMs);
  report.Line();
  DumpCounterSection(report, L"Virtual desktop / runtime lifecycle / user commands", kRuntimeCounterRows, c, previous, uptimeMs, intervalMs);
  report.Line();
  DumpCounterSection(report, L"Companion snapshot", kCompanionCounterRows, c, previous, uptimeMs, intervalMs);
}

// What the companion snapshot last published (app/companion_snapshot.h).
static void DumpCompanionSnapshot(ReportBuilder& report, const Counters& c) {
  const CompanionPublishState& state = g_runtime.companion;
  report.Line(L"Snapshot ABI: %u.%u", CompanionAbi::kAbiMajor, CompanionAbi::kAbiMinor);
  report.Line(L"Section: open=%d aliveEvent=%d published=%d generation=%llu flags=0x%02X (running=%d automatic=%d rules=%d tracked=%d overflowCenters=%d)",
              state.sectionOpen ? 1 : 0, state.aliveEventOpen ? 1 : 0, state.published ? 1 : 0,
              static_cast<unsigned long long>(state.generation), state.flags,
              (state.flags & CompanionAbi::kFlagRunning) ? 1 : 0,
              (state.flags & CompanionAbi::kFlagAutomaticMode) ? 1 : 0,
              (state.flags & CompanionAbi::kFlagRulesComplete) ? 1 : 0,
              (state.flags & CompanionAbi::kFlagTrackedComplete) ? 1 : 0,
              (state.flags & CompanionAbi::kFlagOverflowCentersFloat) ? 1 : 0);
  report.Line(L"Contents: workspaces=%zu tracked=%u restoreHints=%u rulesBytes=%u measuredBorders=%zu",
              state.workspaces.size(), state.trackedCount, state.restoreWindowCount, state.rulesBytes,
              state.measuredMarginWindows);
  const double average = c.companionRebuilds
      ? static_cast<double>(c.companionRebuildMicroseconds) / static_cast<double>(c.companionRebuilds)
      : 0.0;
  report.Line(L"Rebuild cost: average=%.1f us slowest=%llu us",
              average, static_cast<unsigned long long>(state.slowestRebuildMicroseconds));
  for (size_t i = 0; i < state.workspaces.size(); ++i) {
    const CompanionAbi::WorkspaceHint& hint = state.workspaces[i];
    report.Line(L"  [%zu] monitor=%ls dpi=%u floatingLayout=%d newWindowFloats=%d", i,
                DiagnosticRectString(hint.monitorRect).c_str(), hint.dpi, hint.floatingLayout,
                hint.newWindowFloats);
    report.Line(L"      tiledFrame=%ls floatingFrame=%ls",
                hint.hasTiledFrame ? DiagnosticRectString(hint.tiledFrame).c_str() : L"none",
                hint.hasFloatingFrame ? DiagnosticRectString(hint.floatingFrame).c_str() : L"none");
  }
}

static uint64_t DiagnosticFileTime100ns(const FILETIME& value) {
  ULARGE_INTEGER ticks{};
  ticks.LowPart = value.dwLowDateTime;
  ticks.HighPart = value.dwHighDateTime;
  return ticks.QuadPart;
}

static ULONGLONG Diagnostic100nsToMilliseconds(uint64_t ticks100ns) {
  return static_cast<ULONGLONG>(ticks100ns / 10000ULL);
}

struct DiagnosticCpuSnapshot {
  bool processAvailable = false;
  bool wmAvailable = false;
  uint64_t processKernel100ns = 0;
  uint64_t processUser100ns = 0;
  uint64_t wmKernel100ns = 0;
  uint64_t wmUser100ns = 0;

  uint64_t ProcessTotal100ns() const {
    return processKernel100ns + processUser100ns;
  }

  uint64_t WmTotal100ns() const {
    return wmKernel100ns + wmUser100ns;
  }
};

static DiagnosticCpuSnapshot CaptureDiagnosticCpuSnapshot() {
  DiagnosticCpuSnapshot snapshot;
  FILETIME creation{}, exit{}, kernel{}, user{};
  if (GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) {
    snapshot.processAvailable = true;
    snapshot.processKernel100ns = DiagnosticFileTime100ns(kernel);
    snapshot.processUser100ns = DiagnosticFileTime100ns(user);
  }

  if (g_wm.thread &&
      GetThreadTimes(g_wm.thread, &creation, &exit, &kernel, &user)) {
    snapshot.wmAvailable = true;
    snapshot.wmKernel100ns = DiagnosticFileTime100ns(kernel);
    snapshot.wmUser100ns = DiagnosticFileTime100ns(user);
  }
  return snapshot;
}

static uint64_t DiagnosticCpuDelta100ns(
    uint64_t endValue, uint64_t startValue) {
  return endValue >= startValue ? endValue - startValue : 0;
}

static void AccumulateDiagnosticSelfCost(
    ULONGLONG startTickMs, const DiagnosticCpuSnapshot& startCpu) {
  const ULONGLONG endTickMs = GetTickCount64();
  const DiagnosticCpuSnapshot endCpu = CaptureDiagnosticCpuSnapshot();

  const ULONGLONG wallMs =
      endTickMs >= startTickMs ? endTickMs - startTickMs : 0;
  uint64_t processCpu100ns = 0;
  uint64_t wmCpu100ns = 0;
  if (startCpu.processAvailable && endCpu.processAvailable) {
    processCpu100ns = DiagnosticCpuDelta100ns(
        endCpu.ProcessTotal100ns(), startCpu.ProcessTotal100ns());
  }
  if (startCpu.wmAvailable && endCpu.wmAvailable) {
    wmCpu100ns = DiagnosticCpuDelta100ns(
        endCpu.WmTotal100ns(), startCpu.WmTotal100ns());
  }

  ++g_runtime.lifetimeDiagnosticCost.attempts;
  g_runtime.lifetimeDiagnosticCost.wallMs += wallMs;
  g_runtime.lifetimeDiagnosticCost.processCpu100ns += processCpu100ns;
  g_runtime.lifetimeDiagnosticCost.wmCpu100ns += wmCpu100ns;

  ++g_runtime.wmSessionDiagnosticCost.attempts;
  g_runtime.wmSessionDiagnosticCost.wallMs += wallMs;
  g_runtime.wmSessionDiagnosticCost.processCpu100ns += processCpu100ns;
  g_runtime.wmSessionDiagnosticCost.wmCpu100ns += wmCpu100ns;
}

static void DumpCpuUsage(
    ReportBuilder& report, ULONGLONG processUptimeMs, ULONGLONG wmSessionMs,
    const DiagnosticCpuSnapshot& snapshot) {
  if (snapshot.processAvailable) {
    const uint64_t raw100ns = snapshot.ProcessTotal100ns();
    const uint64_t priorDiagnostic100ns = std::min<uint64_t>(
        raw100ns, g_runtime.lifetimeDiagnosticCost.processCpu100ns);
    const uint64_t operational100ns = raw100ns - priorDiagnostic100ns;
    const ULONGLONG rawMs = Diagnostic100nsToMilliseconds(raw100ns);
    const ULONGLONG operationalMs =
        Diagnostic100nsToMilliseconds(operational100ns);
    const double rawAverageCore = processUptimeMs
        ? static_cast<double>(rawMs) * 100.0 /
              static_cast<double>(processUptimeMs)
        : 0.0;
    const double operationalAverageCore = processUptimeMs
        ? static_cast<double>(operationalMs) * 100.0 /
              static_cast<double>(processUptimeMs)
        : 0.0;
    report.Line(
        L"Tool process CPU raw: kernel=%ls user=%ls total=%ls average-one-core=%.3f%%",
        DiagnosticDurationString(
            Diagnostic100nsToMilliseconds(snapshot.processKernel100ns)).c_str(),
        DiagnosticDurationString(
            Diagnostic100nsToMilliseconds(snapshot.processUser100ns)).c_str(),
        DiagnosticDurationString(rawMs).c_str(), rawAverageCore);
    report.Line(
        L"Tool process CPU excluding prior diagnostic reporting: total=%ls average-one-core=%.3f%%",
        DiagnosticDurationString(operationalMs).c_str(), operationalAverageCore);
  } else {
    report.Line(L"Tool process CPU: <unavailable>");
  }

  if (snapshot.wmAvailable) {
    const uint64_t raw100ns = snapshot.WmTotal100ns();
    const uint64_t priorDiagnostic100ns = std::min<uint64_t>(
        raw100ns, g_runtime.wmSessionDiagnosticCost.wmCpu100ns);
    const uint64_t operational100ns = raw100ns - priorDiagnostic100ns;
    const ULONGLONG rawMs = Diagnostic100nsToMilliseconds(raw100ns);
    const ULONGLONG operationalMs =
        Diagnostic100nsToMilliseconds(operational100ns);
    const double rawAverageCore = wmSessionMs
        ? static_cast<double>(rawMs) * 100.0 /
              static_cast<double>(wmSessionMs)
        : 0.0;
    const double operationalAverageCore = wmSessionMs
        ? static_cast<double>(operationalMs) * 100.0 /
              static_cast<double>(wmSessionMs)
        : 0.0;
    report.Line(
        L"WM thread CPU raw: kernel=%ls user=%ls total=%ls average-one-core=%.3f%%",
        DiagnosticDurationString(
            Diagnostic100nsToMilliseconds(snapshot.wmKernel100ns)).c_str(),
        DiagnosticDurationString(
            Diagnostic100nsToMilliseconds(snapshot.wmUser100ns)).c_str(),
        DiagnosticDurationString(rawMs).c_str(), rawAverageCore);
    report.Line(
        L"WM thread CPU excluding prior diagnostic reporting: total=%ls average-one-core=%.3f%%",
        DiagnosticDurationString(operationalMs).c_str(), operationalAverageCore);
  } else {
    report.Line(L"WM thread CPU: <unavailable>");
  }
}

static void DumpPlatformHealth(ReportBuilder& report) {
  report.Line(
      L"WM thread: id=%lu COM(STA)=%d",
      g_wm.threadId.load(std::memory_order_acquire),
      g_wm.comInitialized ? 1 : 0);
  if (g_vd.lastKnownDesktopValid) {
    report.Line(
        L"Current virtual desktop: %ls",
        DiagnosticGuidString(g_vd.lastKnownDesktop).c_str());
  } else {
    report.Line(L"Current virtual desktop: <unknown>");
  }
  std::vector<HMONITOR> connectedMonitors;
  Reconcile::EnumerateCurrentMonitors(connectedMonitors);
  report.Line(
      L"Connected physical monitors: %zu", connectedMonitors.size());
  for (HMONITOR monitor : connectedMonitors) {
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    Model::MonitorId id;
    if (GetMonitorInfoW(monitor, reinterpret_cast<MONITORINFO*>(&info)) &&
        Model::MonitorId::FromHMonitor(monitor, &id)) {
      report.Line(L"  %ls primary=%d monitorId: %ls", info.szDevice,
                  (info.dwFlags & MONITORINFOF_PRIMARY) ? 1 : 0,
                  id.deviceId.c_str());
    }
  }
  report.Line(
      L"Virtual desktop API: initialized=%d abiResolved=%d Explorer=%lu.%lu usesHMonitor=%d",
      g_vd.initialized ? 1 : 0, g_vd.abiResolved ? 1 : 0,
      g_vd.explorerBuild, g_vd.explorerRevision,
      g_vd.abi.usesHMonitor ? 1 : 0);
  const DWORD currentShellPid = Platform::VirtualDesktop::CurrentShellProcessId();
  report.Line(
      L"Explorer shell binding: boundPid=%lu currentPid=%lu match=%d",
      g_vd.shellPid, currentShellPid,
      g_vd.shellPid && currentShellPid && g_vd.shellPid == currentShellPid ? 1 : 0);
  report.Line(
      L"VD notifications: registered=%d cookie=%lu methods=%d currentChangedIndex=%d changeQueued=%ld lastHr=0x%08X",
      g_vd.notificationsRegistered ? 1 : 0, g_vd.notificationCookie,
      g_vd.abi.notification.methodCount,
      g_vd.abi.notification.currentChangedIndex, g_vd.changeQueued,
      static_cast<unsigned int>(g_vd.notificationLastHr));
  const ULONGLONG now = GetTickCount64();
  const std::wstring notificationAttemptAge =
      g_vd.notificationLastAttemptTickMs
          ? DiagnosticDurationString(
                now >= g_vd.notificationLastAttemptTickMs
                    ? now - g_vd.notificationLastAttemptTickMs
                    : 0)
          : L"never";
  const std::wstring notificationSuccessAge =
      g_vd.notificationLastSuccessTickMs
          ? DiagnosticDurationString(
                now >= g_vd.notificationLastSuccessTickMs
                    ? now - g_vd.notificationLastSuccessTickMs
                    : 0)
          : L"never";
  report.Line(
      L"VD notification timing: lastAttemptAge=%ls lastSuccessAge=%ls",
      notificationAttemptAge.c_str(), notificationSuccessAge.c_str());
  report.Line(
      L"Runtime maintenance: running=%d timerArmed=%d attempt=%u/%u deferredLifecycle=%d forceMonitorReconcile=%d",
      g_wm.maintenance.running ? 1 : 0, g_wm.timers.maintenance ? 1 : 0,
      g_wm.maintenance.attempts, RuntimeLifecycle::kMaintenanceMaxAttempts,
      g_wm.lifecycle.retryAfterPlatformRecovery ? 1 : 0,
      g_wm.lifecycle.forceMonitorReconcile ? 1 : 0);
  const Platform::WindowEvents::WinEventHooks& hooks = Platform::WindowEvents::g_hooks;
  report.Line(
      L"WinEvent hooks: foreground=%d location=%d moveSize=%d minimize=%d hideDestroy=%d cloak=%d state=%d",
      hooks.foreground ? 1 : 0, hooks.locationChange ? 1 : 0,
      hooks.moveSize ? 1 : 0, hooks.minimize ? 1 : 0,
      hooks.hideDestroy ? 1 : 0, hooks.cloak ? 1 : 0,
      hooks.state ? 1 : 0);

  size_t moveStarts = 0, moveEnds = 0, movePoints = 0;
  moveStarts = Gestures::g_moveSize.startRects.size();
  moveEnds = Gestures::g_moveSize.endRects.size();
  movePoints = Gestures::g_moveSize.endPoints.size();
  report.Line(
      L"Move/size cache: starts=%zu ends=%zu endPoints=%zu", moveStarts,
      moveEnds, movePoints);
}

static void DumpRecentEvents(ReportBuilder& report, ULONGLONG now) {
  if (g_runtime.significantEvents.empty()) {
    report.Line(L"(none)");
    return;
  }

  for (const RecentEvent& event : g_runtime.significantEvents) {
    ULONGLONG sinceStart = event.tickMs >= g_runtime.processStartedTickMs
        ? event.tickMs - g_runtime.processStartedTickMs
        : 0;
    ULONGLONG age = now >= event.tickMs ? now - event.tickMs : 0;
    report.Line(
        L"+%ls  age=%ls  %ls",
        DiagnosticDurationString(sinceStart).c_str(),
        DiagnosticDurationString(age).c_str(), event.text.c_str());
  }
}

static void DumpLifecycleBursts(ReportBuilder& report, ULONGLONG now) {
  if (g_runtime.lifecycleBursts.empty()) {
    report.Line(L"(none)");
    return;
  }

  for (const LifecycleBurst& burst : g_runtime.lifecycleBursts) {
    ULONGLONG sinceStart = burst.tickMs >= g_runtime.processStartedTickMs
        ? burst.tickMs - g_runtime.processStartedTickMs
        : 0;
    ULONGLONG age = now >= burst.tickMs ? now - burst.tickMs : 0;
    report.Line(
        L"+%ls  age=%ls  dirtyWindows=%zu pendingArranges=%zu",
        DiagnosticDurationString(sinceStart).c_str(),
        DiagnosticDurationString(age).c_str(),
        burst.dirtyWindows, burst.pendingArranges);
  }
}

// --- Diagnostic report: sections ---------------------------------------------

// Record counts and ownership-index consistency across every workspace.
struct ReportOwnershipSummary {
  size_t totalRecords = 0;
  size_t tiled = 0;
  size_t floating = 0;
  size_t suspended = 0;
  size_t duplicateOwners = 0;           // HWNDs recorded by more than one workspace.
  size_t ownershipIndexMismatches = 0;  // Reverse index disagrees with the records.
};

static ReportOwnershipSummary SummarizeOwnership(
    const std::vector<std::pair<DesktopMonitorKey, Workspace>>& workspaces,
    const std::vector<std::pair<HWND, std::vector<DesktopMonitorKey>>>& ownershipIndex) {
  ReportOwnershipSummary summary;
  std::unordered_map<HWND, size_t> ownerCounts;
  std::unordered_map<HWND, std::vector<DesktopMonitorKey>> expectedOwners;
  for (const auto& workspaceKv : workspaces) {
    for (const auto& recordKv : workspaceKv.second.Records()) {
      ++summary.totalRecords;
      ++ownerCounts[recordKv.first];
      expectedOwners[recordKv.first].push_back(workspaceKv.first);
      switch (recordKv.second.state) {
        case ManageState::Tiled: ++summary.tiled; break;
        case ManageState::Floating: ++summary.floating; break;
        case ManageState::Suspended: ++summary.suspended; break;
      }
    }
  }
  for (const auto& ownerKv : ownerCounts) {
    if (ownerKv.second > 1) ++summary.duplicateOwners;
  }

  auto sameKeySet = [](const std::vector<DesktopMonitorKey>& a, const std::vector<DesktopMonitorKey>& b) {
    if (a.size() != b.size()) return false;
    for (const DesktopMonitorKey& key : a) {
      if (std::none_of(b.begin(), b.end(), [&](const DesktopMonitorKey& candidate) {
            return key == candidate;
          })) {
        return false;
      }
    }
    return true;
  };
  std::unordered_set<HWND> indexedHwnds;
  for (const auto& indexKv : ownershipIndex) {
    indexedHwnds.insert(indexKv.first);
    auto expectedIt = expectedOwners.find(indexKv.first);
    if (expectedIt == expectedOwners.end() || !sameKeySet(indexKv.second, expectedIt->second)) {
      ++summary.ownershipIndexMismatches;
    }
  }
  for (const auto& expectedKv : expectedOwners) {
    if (indexedHwnds.find(expectedKv.first) == indexedHwnds.end()) ++summary.ownershipIndexMismatches;
  }
  return summary;
}

// Problems found while dumping individual workspaces, for the audit summary.
struct ReportWorkspaceAudit {
  size_t invariantFailures = 0;
  size_t deadRecords = 0;
  size_t pidMismatches = 0;
  size_t recordsWithPlacementFailures = 0;
  size_t staleMonitorWorkspaces = 0;  // Workspaces whose monitor is disconnected.
  size_t recordsOnStaleMonitorWorkspaces = 0;
  size_t currentDesktopRecordsOnStaleMonitorWorkspaces = 0;
};

// Timing values shared by several sections. All in milliseconds.
struct ReportTiming {
  ULONGLONG now = 0;
  ULONGLONG uptimeMs = 0;
  ULONGLONG wmSessionMs = 0;
  ULONGLONG intervalMs = 0;  // Since the previous successful report.
};

static void DumpReportHeader(ReportBuilder& report, uint64_t reportSequence, const ReportTiming& timing) {
  SYSTEMTIME local{}, utc{};
  GetLocalTime(&local);
  GetSystemTime(&utc);
  report.Line(L"============================================================");
  report.Line(L"MULTIWM DIAGNOSTIC REPORT");
  report.Line(L"============================================================");
  report.Line(L"Mod version: %ls", WH_MOD_VERSION);
  report.Line(L"Report sequence: %llu", static_cast<unsigned long long>(reportSequence));
  report.Line(L"Generated local: %ls", DiagnosticSystemTimeString(local).c_str());
  report.Line(L"Generated UTC:   %ls", DiagnosticSystemTimeString(utc).c_str());
  report.Line(L"Tool runtime:    %ls", DiagnosticDurationString(timing.uptimeMs).c_str());
  report.Line(L"WM session:      %ls", DiagnosticDurationString(timing.wmSessionMs).c_str());
  report.Line(
      L"Since last report: %ls%ls",
      DiagnosticDurationString(timing.intervalMs).c_str(),
      g_runtime.lastReportTickMs ? L"" : L" (first report)");
  report.Line(L"PID: %lu", GetCurrentProcessId());
  report.Line(L"Privacy note: this report contains window titles and executable paths.");
}

static void DumpRuntimeSummary(
    ReportBuilder& report, size_t workspaceCount, size_t indexEntries,
    const ReportOwnershipSummary& summary, const Counters& counters) {
  report.Section(L"Current runtime summary");
  report.Line(L"Management mode: %ls", RuntimeLifecycle::IsAutomaticMode() ? L"Automatic" : L"Manual");
  report.Line(
      L"Workspaces=%zu records=%zu tiled=%zu suspended=%zu perWindowFloating=%zu",
      workspaceCount, summary.totalRecords, summary.tiled, summary.suspended, summary.floating);
  report.Line(
      L"Pending lifecycle HWNDs=%zu pending workspace reinforcements=%zu duplicate-owned HWNDs=%zu",
      g_wm.lifecycle.dirtyWindows.size(), g_wm.lifecycle.pendingArranges.size(),
      summary.duplicateOwners);
  report.Line(
      L"Active conformance leases=%zu pending layout mutations=%zu runtime-maintenance timer=%d attempt=%u",
      Placement::CountActiveConformanceLeases(), Placement::g_pendingProofs.LayoutMutationCount(),
      g_wm.timers.maintenance ? 1 : 0, g_wm.maintenance.attempts);
  report.Line(
      L"Reverse ownership index: entries=%zu mismatches=%zu",
      indexEntries, summary.ownershipIndexMismatches);
  report.Line(
      L"WM sessions started=%llu settings reloads=%llu prior reports written=%llu prior report write failures=%llu",
      static_cast<unsigned long long>(counters.wmSessionStarts),
      static_cast<unsigned long long>(counters.settingsReloads),
      static_cast<unsigned long long>(counters.reportsWritten),
      static_cast<unsigned long long>(counters.reportWriteFailures));
}

static void DumpConfigurationSnapshot(ReportBuilder& report) {
  report.Section(L"Configuration snapshot");
  report.Line(L"Default layout: %ls", DiagnosticLayoutName(g_settings.defaultLayout));
  report.TextLine(L"Layout cycle: ", DiagnosticLayoutCycleString(g_settings.layoutCycle));
  report.Line(L"Workspace initialization rules: %zu", g_settings.workspaceInitializationRules.size());
  report.Line(L"Tray click: %ls; toasts: %ls",
              TrayUi::g_preferences.clickOpensMenu ? L"context menu" : L"switch layout",
              TrayUi::g_preferences.showToasts ? L"enabled" : L"disabled");
  report.Line(
      L"Workspace geometry (96-DPI logical px): gap=%ld insets=[%ld,%ld,%ld,%ld] floatingDefault=%ldx%ld",
      g_settings.gapDip, g_settings.insetsDip.left, g_settings.insetsDip.top,
      g_settings.insetsDip.right, g_settings.insetsDip.bottom,
      g_settings.floatingDefaultSizeDip.width, g_settings.floatingDefaultSizeDip.height);
  report.Line(L"Leave room for auto-hidden taskbar: %ls", g_settings.autoHideTaskbarSpace ? L"on" : L"off");
  report.Line(L"Master percent: %ld", g_settings.masterPercent);
  report.Line(L"Adaptive Split Depth: %zu", g_settings.adaptiveDwindleSlots);
  report.Line(L"Adaptive Split Percentage: %ld points from each saved divider", g_settings.adaptiveDwindlePercentage);
  report.Line(L"Mouse move behavior: %ls", DiagnosticMouseMoveBehaviorName(g_settings.mouseMoveBehavior));
  if (g_settings.mouseMoveBehavior == MouseMoveBehavior::Swap) {
    report.Line(L"BSP split edge size: %ld%%", g_settings.bspSplitEdgePercent);
    report.Line(L"Drag preview: fill=%ld%% outline=%ld%% width=%ld radius=%ld icon=%ld (96-DPI logical px), fade=%u ms",
                g_settings.dragPreviewFillOpacity, g_settings.dragPreviewOutlineOpacity, g_settings.dragPreviewOutlineWidthDip,
                g_settings.dragPreviewOutlineRadiusDip, g_settings.dragPreviewIconSizeDip, g_settings.dragPreviewFadeMs);
  }
  if (g_settings.borderColorsEnabled) {
    const COLORREF focused = g_wm.borders.focusedColor, pinned = g_wm.borders.pinnedColor,
                   unfocused = g_wm.borders.unfocusedColor;
    report.Line(
        L"Border colors: focused=#%02X%02X%02X%ls pinned=#%02X%02X%02X%ls unfocused=#%02X%02X%02X colored windows=%zu",
        GetRValue(focused), GetGValue(focused), GetBValue(focused), g_settings.focusedBorderColor ? L"" : L" (accent)",
        GetRValue(pinned), GetGValue(pinned), GetBValue(pinned), g_settings.pinnedBorderColor ? L"" : L" (derived)",
        GetRValue(unfocused), GetGValue(unfocused), GetBValue(unfocused), g_wm.borders.colored.size());
  } else {
    report.Line(L"Border colors: off");
  }
  report.Line(
      L"Automatic insertion position: %ls",
      g_settings.automaticNewWindowPosition == AutomaticNewWindowPosition::AfterFocused
          ? L"After focused window" : L"Last slot");
  report.Line(L"Conformance lease: %u ms", g_settings.conformanceLeaseMs);
  report.Line(L"Conformance repair interval: %u ms", g_settings.conformanceRepairIntervalMs);
  report.Line(L"Lifecycle settle delay: %u ms", g_settings.reconcileDelayMs);
  report.Line(L"Slow application discovery delay: %u ms", g_settings.slowApplicationDelayMs);
  report.Line(L"Window rule commands: %zu (watching titles=%d focus=%d)", g_settings.windowRules.size(),
              g_settings.windowRulesWatchTitles ? 1 : 0, g_settings.windowRulesWatchFocus ? 1 : 0);
  report.Line(L"Initial window placement: ready=%d pending=%zu",
              g_wm.routing.ready ? 1 : 0, g_wm.routing.pending.size());
  report.TextLine(L"Diagnostic output setting: ", g_settings.diagnosticsOutputPath);
  report.TextLine(L"Diagnostic output resolved: ", ExpandDiagnosticPath(g_settings.diagnosticsOutputPath));
}

static void DumpPerformanceSection(
    ReportBuilder& report, const ReportTiming& timing, const DiagnosticCpuSnapshot& reportStartCpu,
    const Counters& counters, const Counters& previous) {
  report.Section(L"Performance and churn counters");
  DumpCpuUsage(report, timing.uptimeMs, timing.wmSessionMs, reportStartCpu);
  report.Line();
  DumpDerivedPerformanceIndicators(report, counters);
  report.Line();
  report.Line(L"Rates are normalized by tool runtime and by the interval since the previous successful report.");
  DumpCounters(report, counters, previous, timing.uptimeMs, timing.intervalMs);
}

static void DumpRecentHistory(ReportBuilder& report, ULONGLONG now) {
  report.Section(L"Recent significant events (bounded in-memory tail)");
  report.Line(L"Newest events are at the bottom; at most %zu are retained.", kRecentEventLimit);
  DumpRecentEvents(report, now);

  report.Section(L"Recent lifecycle bursts (bounded in-memory tail)");
  report.Line(L"Newest bursts are at the bottom; at most %zu are retained.", kLifecycleBurstLimit);
  DumpLifecycleBursts(report, now);
}

// One workspace: monitor, layout, weights, then every record in logical order
// (tiled/suspended) followed by the rest. Adds any problems to `audit`.
static void DumpWorkspace(
    ReportBuilder& report, size_t workspaceIndex, size_t workspaceCount,
    const DesktopMonitorKey& key, const Workspace& state, ReportWorkspaceAudit* audit) {
  const std::wstring desktopId = DiagnosticGuidString(key.desktopId);
  size_t workspaceTiled = 0, workspaceFloating = 0, workspaceSuspended = 0;
  for (const auto& recordKv : state.Records()) {
    switch (recordKv.second.state) {
      case ManageState::Tiled: ++workspaceTiled; break;
      case ManageState::Floating: ++workspaceFloating; break;
      case ManageState::Suspended: ++workspaceSuspended; break;
    }
  }

  const HMONITOR resolvedMonitor = key.ResolveMonitor();
  const bool pendingReinforcement = std::any_of(
      g_wm.lifecycle.pendingArranges.begin(), g_wm.lifecycle.pendingArranges.end(),
      [&](const PendingWorkspaceArrange& pending) {
        return resolvedMonitor && pending.monitor == resolvedMonitor &&
               IsEqualGUID(pending.desktopId, key.desktopId);
      });
  if (!resolvedMonitor) {
    ++audit->staleMonitorWorkspaces;
    audit->recordsOnStaleMonitorWorkspaces += state.RecordCount();
    if (g_vd.lastKnownDesktopValid && IsEqualGUID(key.desktopId, g_vd.lastKnownDesktop)) {
      audit->currentDesktopRecordsOnStaleMonitorWorkspaces += state.RecordCount();
    }
  }

  std::vector<std::wstring> invariantErrors;
  const bool invariantsValid = state.Validate(key, L"diagnostic report", &invariantErrors, false);
  if (!invariantsValid) ++audit->invariantFailures;

  report.Line();
  report.Line(L"---------------- Workspace %zu / %zu ----------------", workspaceIndex + 1, workspaceCount);
  report.Line(L"desktopId: %ls", desktopId.c_str());
  report.Line(
      L"currentDesktop: %ls",
      !g_vd.lastKnownDesktopValid
          ? L"unknown"
          : (IsEqualGUID(key.desktopId, g_vd.lastKnownDesktop) ? L"YES" : L"no"));
  report.Line(L"monitorId: %ls", key.monitor.deviceId.c_str());
  report.Line(L"monitor:   %p", reinterpret_cast<void*>(resolvedMonitor));

  MONITORINFOEXW monitorInfo{};
  monitorInfo.cbSize = sizeof(monitorInfo);
  if (resolvedMonitor && GetMonitorInfoW(resolvedMonitor, reinterpret_cast<MONITORINFO*>(&monitorInfo))) {
    report.Line(L"device:    %ls", monitorInfo.szDevice);
    report.Line(L"monitorRect: %ls", DiagnosticRectString(monitorInfo.rcMonitor).c_str());
    report.Line(L"systemWork:  %ls", DiagnosticRectString(monitorInfo.rcWork).c_str());
    report.Line(L"monitorDpi:  %u", Platform::Monitors::GetMonitorEffectiveDpi(resolvedMonitor));
    RECT configuredWork{};
    if (Platform::Monitors::GetWorkspaceWorkArea(resolvedMonitor, &configuredWork)) {
      report.Line(L"configuredWork: %ls", DiagnosticRectString(configuredWork).c_str());
    }
  } else {
    report.Line(L"monitorInfo: <detached / currently unresolved>");
  }

  report.Line(
      L"layout=%ls (%d) masterRatio=%.9g",
      DiagnosticLayoutName(state.Layout()), static_cast<int>(state.Layout()), state.MasterRatio());
  report.Line(
      L"counts: active=%zu records=%zu tiled=%zu suspended=%zu floating=%zu",
      state.ActiveCount(), state.Records().size(), workspaceTiled,
      workspaceSuspended, workspaceFloating);
  report.Line(L"overflow: visibleTiled=%zu limit=%zu",
              state.VisibleWindowCount(), Placement::AutomaticWindowLimitForMonitor(key.monitor));
  report.Line(L"pendingReinforcement=%d invariants=%ls",
              pendingReinforcement ? 1 : 0, invariantsValid ? L"PASS" : L"FAIL");
  if (!invariantErrors.empty()) {
    report.Line(L"invariantErrors:");
    for (const std::wstring& error : invariantErrors) report.Line(L"  - %ls", error.c_str());
  }
  report.Line(L"retainedFocus=%p tiledAdmissionAnchor=%p",
              state.LastFocusedWindow(), state.LastFocusedTiledWindow());
  report.Line(L"stackWeights: %ls", DiagnosticWeightsString(state.StackWeights()).c_str());
  report.Line(L"gridWeights:  %ls", DiagnosticWeightsString(state.GridWeights()).c_str());
  report.Line(L"dwindlePreferredRatios: %ls", DiagnosticWeightsString(state.DwindleRatios()).c_str());
  if (!state.Bsp().Empty()) report.Line(L"bspTree: %ls", DiagnosticBspTreeString(state.Bsp()).c_str());

  struct LogicalRecordRef {
    size_t logicalIndex;
    HWND hwnd;
    const WindowRecord* record;
  };
  std::vector<LogicalRecordRef> logicalRecords;
  std::vector<std::pair<HWND, const WindowRecord*>> otherRecords;
  logicalRecords.reserve(state.Records().size());
  otherRecords.reserve(state.Records().size());
  for (const auto& recordKv : state.Records()) {
    const WindowRecord& record = recordKv.second;
    const size_t logicalIndex = state.LogicalIndex(recordKv.first);
    if ((record.state == ManageState::Tiled || record.state == ManageState::Suspended) &&
        logicalIndex != Workspace::kNotFound) {
      logicalRecords.push_back({logicalIndex, recordKv.first, &record});
    } else {
      otherRecords.push_back({recordKv.first, &record});
    }
  }
  std::sort(logicalRecords.begin(), logicalRecords.end(),
            [](const LogicalRecordRef& a, const LogicalRecordRef& b) {
              if (a.logicalIndex != b.logicalIndex) return a.logicalIndex < b.logicalIndex;
              return reinterpret_cast<uintptr_t>(a.hwnd) < reinterpret_cast<uintptr_t>(b.hwnd);
            });
  std::sort(otherRecords.begin(), otherRecords.end(), [](const auto& a, const auto& b) {
    if (a.second->state != b.second->state) {
      return static_cast<int>(a.second->state) < static_cast<int>(b.second->state);
    }
    return reinterpret_cast<uintptr_t>(a.first) < reinterpret_cast<uintptr_t>(b.first);
  });

  auto dumpRecord = [&](HWND hwnd, const WindowRecord& record, const wchar_t* label, size_t index) {
    const DiagnosticRecordAudit recordAudit = DiagnosticDumpWindowRecord(report, state, hwnd, record, label, index);
    audit->deadRecords += recordAudit.deadHwnd ? 1 : 0;
    audit->pidMismatches += recordAudit.pidMismatch ? 1 : 0;
    audit->recordsWithPlacementFailures += recordAudit.hasPlacementFailure ? 1 : 0;
  };
  report.Line(L"  logicalTiledOrder: %zu", logicalRecords.size());
  if (logicalRecords.empty()) report.Line(L"    (none)");
  for (size_t i = 0; i < logicalRecords.size(); ++i) {
    dumpRecord(logicalRecords[i].hwnd, *logicalRecords[i].record, L"window", i);
  }
  report.Line(L"  nonLayoutRecords: %zu", otherRecords.size());
  if (otherRecords.empty()) report.Line(L"    (none)");
  for (size_t i = 0; i < otherRecords.size(); ++i) {
    dumpRecord(otherRecords[i].first, *otherRecords[i].second, L"record", i);
  }
}

static void DumpPendingWork(ReportBuilder& report) {
  report.Section(L"Pending work");
  report.Line(L"automaticOverflow: routingReady=%d limit=%zu createDesktop=%d otherMonitors=%d pending=%zu follow=%p",
              Platform::WindowEvents::g_hooks.hideDestroy ? 1 : 0, g_settings.automaticWindowLimit,
              g_settings.overflowCreateDesktop ? 1 : 0, g_settings.overflowTryOtherMonitors ? 1 : 0,
              g_wm.overflow.queue.size(), g_wm.overflow.follow.hwnd);
  const auto& dirty = g_wm.lifecycle.dirtyWindows;
  if (dirty.empty()) {
    report.Line(L"pendingLifecycleWindows: none");
  } else {
    report.Line(L"pendingLifecycleWindows: %zu", dirty.size());
    for (size_t i = 0; i < dirty.size(); ++i) {
      report.Line(L"  [%zu] hwnd=%p", i, reinterpret_cast<void*>(dirty[i]));
    }
  }
  const auto& arranges = g_wm.lifecycle.pendingArranges;
  if (arranges.empty()) {
    report.Line(L"pendingWorkspaceReinforcements: none");
  } else {
    report.Line(L"pendingWorkspaceReinforcements: %zu", arranges.size());
    for (size_t i = 0; i < arranges.size(); ++i) {
      const std::wstring desktopId = DiagnosticGuidString(arranges[i].desktopId);
      report.Line(L"  [%zu] desktopId=%ls monitor=%p", i, desktopId.c_str(),
                  reinterpret_cast<void*>(arranges[i].monitor));
    }
  }
}

// Cross-checks between counters that must add up. Prints one PASS/FAIL line per
// check and returns true when all pass.
static bool DumpTelemetryConsistency(ReportBuilder& report, const Counters& c) {
  struct Check {
    const wchar_t* label;
    uint64_t actual;
    uint64_t expected;
    bool atMost;  // true: actual <= expected; false: actual == expected.
  };
  const Check checks[] = {
      {L"lifecycle categories == lifecycle events",
       c.lifecycleDestroy + c.lifecycleMinimizeStart + c.lifecycleMinimizeEnd + c.lifecycleStateChange +
           c.lifecycleLocationChange + c.lifecycleHide + c.lifecycleShow + c.lifecycleCloaked +
           c.lifecycleUncloaked + c.lifecycleTitleChange,
       c.lifecycleEventsProcessed, false},
      {L"placement result sum == placement checks",
       c.placementSuccess + c.placementSuppressedByPhysicalState + c.placementAdjusted +
           c.placementAccessDenied + c.placementRefused + c.placementDead + c.placementUnresponsive,
       c.placementChecks, false},
      {L"placement path sum == placement checks",
       c.placementNoOps + c.placementPreflightStops + c.setWindowPosCalls, c.placementChecks, false},
      {L"constraint probe results == attempts",
       c.constraintProbeSuccesses + c.constraintProbeTimeouts + c.constraintProbeFailures,
       c.constraintProbeAttempts, false},
      {L"VD init successes + failures == attempts",
       c.vdApiInitSuccesses + c.vdApiInitFailures, c.vdApiInitAttempts, false},
      {L"VD notification successes + failures == attempts",
       c.vdNotificationRegisterSuccesses + c.vdNotificationRegisterFailures,
       c.vdNotificationRegisterAttempts, false},
      {L"prior report results == measured diagnostic attempts",
       c.reportsWritten + c.reportWriteFailures, g_runtime.lifetimeDiagnosticCost.attempts, false},
      {L"classified gestures <= move/size end messages",
       c.userMoveGestures + c.userResizeGestures + c.userNoopGestures, c.moveSizeEndMessages, true},
  };
  report.Line();
  report.Line(L"Telemetry consistency:");
  bool allPass = true;
  for (const Check& check : checks) {
    const bool pass = check.atMost ? check.actual <= check.expected : check.actual == check.expected;
    allPass = allPass && pass;
    report.Line(L"  %ls: %ls (%llu %ls %llu)", check.label, pass ? L"PASS" : L"FAIL",
                static_cast<unsigned long long>(check.actual), check.atMost ? L"<=" : L"==",
                static_cast<unsigned long long>(check.expected));
  }
  return allPass;
}

static void DumpAuditSummary(
    ReportBuilder& report, const ReportOwnershipSummary& summary, const ReportWorkspaceAudit& audit,
    const Counters& counters) {
  report.Section(L"Audit summary");
  report.Line(L"Workspace invariant failures: %zu", audit.invariantFailures);
  report.Line(L"Duplicate-owned HWNDs:        %zu", summary.duplicateOwners);
  report.Line(L"Ownership-index mismatches:   %zu", summary.ownershipIndexMismatches);
  report.Line(L"Dead HWND records:            %zu", audit.deadRecords);
  report.Line(L"Live PID mismatches:           %zu", audit.pidMismatches);
  report.Line(L"Records with placement issue:  %zu", audit.recordsWithPlacementFailures);
  report.Line();
  report.Line(
      L"Detached/unresolved monitor workspaces: %zu (records attached: %zu; current-desktop records: %zu)",
      audit.staleMonitorWorkspaces, audit.recordsOnStaleMonitorWorkspaces,
      audit.currentDesktopRecordsOnStaleMonitorWorkspaces);
  const bool telemetryHealthy = DumpTelemetryConsistency(report, counters);

  const DWORD shellPid = Platform::VirtualDesktop::CurrentShellProcessId();
  const bool shellBindingHealthy = !g_vd.initialized || (shellPid != 0 && g_vd.shellPid == shellPid);
  const bool vdCoreHealthy = g_vd.initialized && g_vd.abiResolved;
  const bool vdNotificationsHealthy = g_vd.abi.notification.methodCount <= 0 || g_vd.notificationsRegistered;
  const bool currentDesktopHealthy = !g_vd.initialized || g_vd.lastKnownDesktopValid;

  const bool structuralHealthy =
      audit.invariantFailures == 0 && summary.duplicateOwners == 0 && summary.ownershipIndexMismatches == 0;
  const bool runtimeWindowHealthy =
      audit.deadRecords == 0 && audit.pidMismatches == 0 && audit.recordsWithPlacementFailures == 0 &&
      audit.currentDesktopRecordsOnStaleMonitorWorkspaces == 0 &&
      Platform::WindowEvents::AllWinEventHooksInstalled() && shellBindingHealthy && vdCoreHealthy &&
      vdNotificationsHealthy && currentDesktopHealthy;
  const bool overallHealthy = structuralHealthy && runtimeWindowHealthy && telemetryHealthy;
  auto verdict = [](bool healthy) { return healthy ? L"PASS" : L"REVIEW NEEDED"; };
  report.Line();
  report.Line(L"Model structural audit:       %ls", verdict(structuralHealthy));
  report.Line(L"Runtime / window health:      %ls", verdict(runtimeWindowHealthy));
  report.Line(L"Telemetry accounting audit:   %ls", verdict(telemetryHealthy));
  report.Line(L"Overall diagnostic status:    %ls", verdict(overallHealthy));
}

// How much the diagnostic reports themselves have cost, so they can be ruled
// out as a source of load.
static void DumpReportSelfCost(
    ReportBuilder& report, ULONGLONG reportStartTickMs, const DiagnosticCpuSnapshot& reportStartCpu) {
  const ULONGLONG buildEndTickMs = GetTickCount64();
  const DiagnosticCpuSnapshot buildEndCpu = CaptureDiagnosticCpuSnapshot();
  const ULONGLONG currentBuildWallMs =
      buildEndTickMs >= reportStartTickMs ? buildEndTickMs - reportStartTickMs : 0;
  const uint64_t currentBuildProcessCpu100ns =
      reportStartCpu.processAvailable && buildEndCpu.processAvailable
          ? DiagnosticCpuDelta100ns(buildEndCpu.ProcessTotal100ns(), reportStartCpu.ProcessTotal100ns())
          : 0;
  const uint64_t currentBuildWmCpu100ns =
      reportStartCpu.wmAvailable && buildEndCpu.wmAvailable
          ? DiagnosticCpuDelta100ns(buildEndCpu.WmTotal100ns(), reportStartCpu.WmTotal100ns())
          : 0;
  auto duration = [](ULONGLONG ms) { return DiagnosticDurationString(ms); };
  const DiagnosticCost& lifetime = g_runtime.lifetimeDiagnosticCost;

  report.Section(L"Diagnostic reporting self-cost");
  report.Line(L"Prior diagnostic attempts: %llu lifetime, %llu current WM session",
              static_cast<unsigned long long>(lifetime.attempts),
              static_cast<unsigned long long>(g_runtime.wmSessionDiagnosticCost.attempts));
  report.Line(
      L"Prior completed diagnostic cost (includes file writes): wall=%ls processCPU=%ls wmCPU=%ls",
      duration(lifetime.wallMs).c_str(),
      duration(Diagnostic100nsToMilliseconds(lifetime.processCpu100ns)).c_str(),
      duration(Diagnostic100nsToMilliseconds(lifetime.wmCpu100ns)).c_str());
  report.Line(
      L"Current report construction so far (file write excluded): wall=%ls processCPU=%ls wmCPU=%ls",
      duration(currentBuildWallMs).c_str(),
      duration(Diagnostic100nsToMilliseconds(currentBuildProcessCpu100ns)).c_str(),
      duration(Diagnostic100nsToMilliseconds(currentBuildWmCpu100ns)).c_str());
  report.Line(L"Note: the next report's prior-cost totals include this report's final file-write cost.");
}

// Writes a full diagnostic report to the configured folder (hotkey command).
// Reads model/runtime state only; on success updates the "since last report"
// baselines. WM thread only.
static void WriteDiagnosticReport() {
  InitializeProcessRuntime();
  const ULONGLONG reportStartTickMs = GetTickCount64();
  const DiagnosticCpuSnapshot reportStartCpu = CaptureDiagnosticCpuSnapshot();
  ReportTiming timing;
  timing.now = reportStartTickMs;
  timing.uptimeMs = timing.now - g_runtime.processStartedTickMs;
  timing.wmSessionMs = g_runtime.wmSessionStartedTickMs ? timing.now - g_runtime.wmSessionStartedTickMs : 0;
  timing.intervalMs = g_runtime.lastReportTickMs ? timing.now - g_runtime.lastReportTickMs : timing.uptimeMs;
  const Counters counters = g_runtime.counters;
  const Counters previous = g_runtime.lastReportCounters;
  const uint64_t reportSequence = g_runtime.reportSequence + 1;

  std::vector<std::pair<DesktopMonitorKey, Workspace>> workspaces = g_workspaces.Snapshot();
  const auto ownershipIndex = g_workspaces.OwnershipIndexSnapshot();
  std::sort(workspaces.begin(), workspaces.end(), [](const auto& a, const auto& b) {
    const std::wstring aDesktop = DiagnosticGuidString(a.first.desktopId);
    const std::wstring bDesktop = DiagnosticGuidString(b.first.desktopId);
    if (aDesktop != bDesktop) return aDesktop < bDesktop;
    return a.first.monitor.deviceId < b.first.monitor.deviceId;
  });
  const ReportOwnershipSummary summary = SummarizeOwnership(workspaces, ownershipIndex);

  ReportBuilder report;
  DumpReportHeader(report, reportSequence, timing);
  DumpRuntimeSummary(report, workspaces.size(), ownershipIndex.size(), summary, counters);
  DumpConfigurationSnapshot(report);
  report.Section(L"Platform / hook health");
  DumpPlatformHealth(report);
  report.Section(L"Companion snapshot");
  DumpCompanionSnapshot(report, counters);
  DumpPerformanceSection(report, timing, reportStartCpu, counters, previous);
  DumpRecentHistory(report, timing.now);

  report.Section(L"Workspace / window state");
  ReportWorkspaceAudit audit;
  for (size_t i = 0; i < workspaces.size(); ++i) {
    DumpWorkspace(report, i, workspaces.size(), workspaces[i].first, workspaces[i].second, &audit);
  }
  DumpPendingWork(report);
  DumpAuditSummary(report, summary, audit, counters);
  DumpReportSelfCost(report, reportStartTickMs, reportStartCpu);
  report.Line();
  report.Line(L"========================== END REPORT ==========================");

  std::wstring outputPath;
  DWORD writeError = ERROR_SUCCESS;
  if (!WriteReportToConfiguredDirectory(report.Text(), &outputPath, &writeError)) {
    ++g_runtime.counters.reportWriteFailures;
    Wh_Log(L"Failed to write diagnostic report to '%ls' (error=%lu)",
           g_settings.diagnosticsOutputPath.c_str(), writeError);
    RecordEvent(L"diagnostic report write failed error=%lu", writeError);
    AccumulateDiagnosticSelfCost(reportStartTickMs, reportStartCpu);
    TrayUi::ShowCommandFailureToast(L"Couldn't save the diagnostic report");
    return;
  }

  ++g_runtime.counters.reportsWritten;
  ++g_runtime.reportSequence;
  g_runtime.lastReportCounters = counters;
  // Account for the successful report in the baseline so the next delta doesn't
  // misleadingly attribute this report write to unrelated runtime activity.
  g_runtime.lastReportCounters.reportsWritten = g_runtime.counters.reportsWritten;
  RecordEvent(L"diagnostic report written: %ls", outputPath.c_str());
  Wh_Log(L"Diagnostic report written: %ls", outputPath.c_str());
  AccumulateDiagnosticSelfCost(reportStartTickMs, reportStartCpu);
  // The interval baseline is the end of a successful diagnostic operation, so
  // report-generation time is not charged to the next "since dump" period.
  g_runtime.lastReportTickMs = GetTickCount64();
  // Writing can take a moment on a busy system; this says it has finished, and
  // where, since the folder is a setting.
  TrayUi::ShowStatusToast((L"Diagnostic report saved to " + outputPath).c_str(), nullptr);
}
}  // namespace Diagnostics

