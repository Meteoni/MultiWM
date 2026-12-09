// Preserves MultiWM's border colors inside apps that would replace them.
// Part of the MultiWM Companion mod; see the include order in src/companion/multiwm-companion.cpp.

namespace Companion {

static decltype(&DwmSetWindowAttribute) g_unhookedDwmSetWindowAttribute;

static bool ShouldBlockBorderWrite(HWND hwnd, DWORD attribute) {
  // Only a border MultiWM colors is kept: any other window keeps the app's own
  // (often none, for a flyout or tooltip).
  if (attribute != DWMWA_BORDER_COLOR || !SharedBorders::HasColorableBorder(hwnd)) return false;

  // A WM-thread restart clears the flag until the next settled publish. App
  // writes pass through in that gap; MultiWM's next focus or delayed write
  // restores its color.
  constexpr uint32_t requiredFlags = CompanionAbi::kFlagRunning | CompanionAbi::kFlagBorderColors;
  const DWORD processId = GetCurrentProcessId();
  bool block = false;
  ReadCurrentBody([&](const CompanionAbi::SnapshotBody& body) {
    block = (body.flags & requiredFlags) == requiredFlags && g_reader.bodyWriterPid != processId;
  });
  return block;
}

static HRESULT WINAPI DwmSetWindowAttributeHook(HWND hwnd, DWORD attribute, LPCVOID value, DWORD size) {
  if (!ShouldBlockBorderWrite(hwnd, attribute)) return g_unhookedDwmSetWindowAttribute(hwnd, attribute, value, size);

  // Log the first block per process, since apps can write on every focus change.
  static std::atomic_flag logged;
  if (!logged.test_and_set(std::memory_order_relaxed)) {
    LogDecision(hwnd, "DwmSetWindowAttribute", "kept MultiWM's border color");
  }
  return S_OK;
}

}  // namespace Companion
