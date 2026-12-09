//
// Everything below this point is shell/COM adaptation. The model, layout engine,
// reconciliation policy, commands, and WinEvent adapter above depend only on the
// narrow declarations near the top of the source.

#include <winstring.h>

namespace Platform::VirtualDesktop {

template <typename T>
T GetVTableFunction(void* pInterface, int index) {
  return reinterpret_cast<T>((*reinterpret_cast<void***>(pInterface))[index]);
}

// Owns one reference to a COM interface obtained inside a function, releasing it
// on every return path. Only for short-lived local pointers on the WM thread.
// The long-lived g_vd proxies are released explicitly instead: after an Explorer
// restart they must be abandoned without Release (see CleanupVirtualDesktopAPI).
// Where a later native call must not overlap the reference, Reset() releases it
// early so the existing release order is kept.
template <typename T>
class ComRef {
 public:
  ComRef() = default;
  ComRef(const ComRef&) = delete;
  ComRef& operator=(const ComRef&) = delete;
  ComRef(ComRef&& other) noexcept : ptr_(std::exchange(other.ptr_, nullptr)) {}
  ComRef& operator=(ComRef&& other) noexcept {
    if (this != &other) {
      Reset();
      ptr_ = std::exchange(other.ptr_, nullptr);
    }
    return *this;
  }
  ~ComRef() { Reset(); }

  T* Get() const noexcept { return ptr_; }
  T* operator->() const noexcept { return ptr_; }
  explicit operator bool() const noexcept { return ptr_ != nullptr; }

  // Releases any held reference and returns the slot for an out-parameter.
  T** Put() noexcept {
    Reset();
    return &ptr_;
  }
  void** PutVoid() noexcept { return reinterpret_cast<void**>(Put()); }

  void Reset() noexcept {
    if (T* released = std::exchange(ptr_, nullptr)) released->Release();
  }

 private:
  T* ptr_ = nullptr;
};

static const CLSID CLSID_ImmersiveShell = {
    0xC2F03A33, 0x21F5, 0x47FA, {0xB4, 0xBB, 0x15, 0x63, 0x62, 0xA2, 0xF2, 0x39}};

static const CLSID CLSID_VirtualDesktopManagerInternal = {
    0xC5E0CDCA, 0x7B6E, 0x41B2, {0x9F, 0xC4, 0xD9, 0x39, 0x75, 0xCC, 0x46, 0x7B}};

// Private shell service used for virtual-desktop change notifications.
// These identifiers and ABI generations mirror Windhawk's Taskbar Desktop
// Indicator, while the WM consumes them through its own message queue.
static const GUID SID_VirtualDesktopNotificationService = {
    0xA501FDEC, 0x4A09, 0x464C, {0xAE, 0x4E, 0x1B, 0x9C, 0x21, 0xB8, 0x49, 0x18}};

static const IID IID_IVirtualDesktopNotificationService = {
    0x0CD45E71, 0xD927, 0x4F15, {0x8B, 0x0A, 0x8F, 0xEF, 0x52, 0x53, 0x37, 0xBF}};

static const IID IID_IVirtualDesktopNotification_Old = {
    0xCD403E52, 0xDEED, 0x4C13, {0xB4, 0x37, 0xB9, 0x83, 0x80, 0xF2, 0xB1, 0xE8}};

static const IID IID_IVirtualDesktopNotification_Intermediate = {
    0xB287FA1C, 0x7771, 0x471A, {0xA2, 0xDF, 0x9B, 0x6B, 0x21, 0xF0, 0xD6, 0x75}};

static const IID IID_IVirtualDesktopNotification_Current = {
    0xB9E5E94D, 0x233E, 0x49AB, {0xAF, 0x5C, 0x2B, 0x45, 0x41, 0xC3, 0xAA, 0xDE}};

// Manager interface generations. Selection is automatic from explorer.exe's
// build; there is no user-facing Windows-version override.
static const IID IID_IVirtualDesktopManagerInternal_Win10Old = {
    0xF31574D6, 0xB682, 0x4CDC, {0xBD, 0x56, 0x18, 0x27, 0x86, 0x0A, 0xBE, 0xC6}};
static const IID IID_IVirtualDesktopManagerInternal_Win10_20348 = {
    0x094AFE11, 0x44F2, 0x4BA0, {0x97, 0x6F, 0x29, 0xA9, 0x7E, 0x26, 0x3E, 0xE0}};
static const IID IID_IVirtualDesktopManagerInternal_Win11_22000 = {
    0xB2F925B9, 0x5A0F, 0x4D2E, {0x9F, 0x4D, 0x2B, 0x15, 0x07, 0x59, 0x3C, 0x10}};
static const IID IID_IVirtualDesktopManagerInternal_Win11_22621 = {
    0xA3175F2D, 0x239C, 0x4BD2, {0x8A, 0xA0, 0xEE, 0xBA, 0x8B, 0x0B, 0x13, 0x8E}};
static const IID IID_IVirtualDesktopManagerInternal_Win11_26100 = {
    0x53F5CA0B, 0x158F, 0x4124, {0x90, 0x0C, 0x05, 0x71, 0x58, 0x06, 0x0B, 0x27}};

// IVirtualDesktop generations, paired with the manager interfaces above.
static const IID IID_IVirtualDesktop_Win10Old = {
    0xFF72FFDD, 0xBE7E, 0x43FC, {0x9C, 0x03, 0xAD, 0x81, 0x68, 0x1E, 0x88, 0xE4}};
static const IID IID_IVirtualDesktop_Win10_20348 = {
    0x62FDF88B, 0x11CA, 0x4AFB, {0x8B, 0xD8, 0x22, 0x96, 0xDF, 0xAE, 0x49, 0xE2}};
static const IID IID_IVirtualDesktop_Win11_22000 = {
    0x536D3495, 0xB208, 0x4CC9, {0xAE, 0x26, 0xDE, 0x81, 0x11, 0x27, 0x5B, 0xF8}};
static const IID IID_IVirtualDesktop_Win11_22621 = {
    0x3F07F4BE, 0xB107, 0x441A, {0xAF, 0x0F, 0x39, 0xD8, 0x25, 0x29, 0x07, 0x2C}};

struct IVirtualDesktop : public IUnknown {
  virtual HRESULT STDMETHODCALLTYPE IsViewVisible(IUnknown*, BOOL*) = 0;
  virtual HRESULT STDMETHODCALLTYPE GetId(GUID*) = 0;
};

struct IVirtualDesktopManagerInternal : public IUnknown {};

MIDL_INTERFACE("0CD45E71-D927-4F15-8B0A-8FEF525337BF")
IVirtualDesktopNotificationService : public IUnknown {
 public:
  virtual HRESULT STDMETHODCALLTYPE Register(IUnknown* notification, DWORD* cookie) = 0;
  virtual HRESULT STDMETHODCALLTYPE Unregister(DWORD cookie) = 0;
};

struct VirtualDesktopNotificationObject {
  const void* vtable;
  IID iid;
  LONG refCount = 1;
};

struct IApplicationView;
enum class VirtualDesktopSwitchType : int;

template <typename... Args>
using NotificationCallback = HRESULT(STDMETHODCALLTYPE*)(VirtualDesktopNotificationObject*, Args...);

struct NotificationIUnknownVTable {
  NotificationCallback<REFIID, void**> queryInterface;
  ULONG(STDMETHODCALLTYPE* addRef)(VirtualDesktopNotificationObject*);
  ULONG(STDMETHODCALLTYPE* release)(VirtualDesktopNotificationObject*);
};

// Slot order and argument widths match the shell's private COM interfaces.
struct OldNotificationVTable {
  NotificationIUnknownVTable unknown;
  NotificationCallback<IObjectArray*, IVirtualDesktop*> created;
  NotificationCallback<IObjectArray*, IVirtualDesktop*, IVirtualDesktop*> destroyBegin;
  NotificationCallback<IObjectArray*, IVirtualDesktop*, IVirtualDesktop*> destroyFailed;
  NotificationCallback<IObjectArray*, IVirtualDesktop*, IVirtualDesktop*> destroyed;
  NotificationCallback<BOOL> isPerMonitorChanged;
  NotificationCallback<IObjectArray*, IVirtualDesktop*, UINT, UINT> moved;
  NotificationCallback<IVirtualDesktop*, HSTRING> nameChanged;
  NotificationCallback<IApplicationView*> viewChanged;
  NotificationCallback<IObjectArray*, IVirtualDesktop*, IVirtualDesktop*> currentChanged;
  NotificationCallback<IVirtualDesktop*, HSTRING> wallpaperChanged;
};

// The current interface adds a switch type to slot 12.
template <typename... SwitchArgs>
struct NotificationVTable {
  NotificationIUnknownVTable unknown;
  NotificationCallback<IVirtualDesktop*> created;
  NotificationCallback<IVirtualDesktop*, IVirtualDesktop*> destroyBegin;
  NotificationCallback<IVirtualDesktop*, IVirtualDesktop*> destroyFailed;
  NotificationCallback<IVirtualDesktop*, IVirtualDesktop*> destroyed;
  NotificationCallback<IVirtualDesktop*, UINT, UINT> moved;
  NotificationCallback<IVirtualDesktop*, HSTRING> nameChanged;
  NotificationCallback<IApplicationView*> viewChanged;
  NotificationCallback<IVirtualDesktop*, IVirtualDesktop*> currentChanged;
  NotificationCallback<IVirtualDesktop*, HSTRING> wallpaperChanged;
  NotificationCallback<IVirtualDesktop*, SwitchArgs...> switched;
  NotificationCallback<IVirtualDesktop*> remoteConnected;
};

static_assert(sizeof(OldNotificationVTable) == 13 * sizeof(void*));
static_assert(sizeof(NotificationVTable<>) == 14 * sizeof(void*));
static_assert(sizeof(NotificationVTable<VirtualDesktopSwitchType>) == 14 * sizeof(void*));

bool UsesHMonitorParameter() { return g_vd.abi.usesHMonitor; }

DesktopMetadata ReadDesktopMetadata(const GUID& desktopId) {
  // Read only at the initial-layout boundary. Missing shell metadata leaves the
  // corresponding condition unmatched; it never changes existing workspaces.
  DesktopMetadata desktop;
  DWORD sessionId = 0;
  const bool haveSession = ProcessIdToSessionId(GetCurrentProcessId(), &sessionId);
  const std::wstring registryPaths[] = {
      L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\VirtualDesktops",
      haveSession
          ? L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\SessionInfo\\" +
                std::to_wstring(sessionId) + L"\\VirtualDesktops"
          : std::wstring{}};

  for (const auto& path : registryPaths) {
    if (path.empty()) continue;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), L"VirtualDesktopIDs",
                     RRF_RT_REG_BINARY, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes == 0 || bytes > 65536 || bytes % sizeof(GUID) != 0) {
      continue;
    }
    std::vector<GUID> ids(bytes / sizeof(GUID));
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), L"VirtualDesktopIDs",
                     RRF_RT_REG_BINARY, nullptr, ids.data(), &bytes) != ERROR_SUCCESS ||
        bytes % sizeof(GUID) != 0) {
      continue;
    }
    ids.resize(bytes / sizeof(GUID));
    auto found = std::find_if(ids.begin(), ids.end(), [&](const GUID& id) {
      return IsEqualGUID(id, desktopId);
    });
    if (found != ids.end()) {
      desktop.number = static_cast<int>(found - ids.begin()) + 1;
      break;
    }
  }

  wchar_t desktopIdText[39]{};
  if (!StringFromGUID2(desktopId, desktopIdText, ARRAYSIZE(desktopIdText))) {
    return desktop;
  }
  for (const auto& path : registryPaths) {
    if (path.empty()) continue;
    const std::wstring namePath = path + L"\\Desktops\\" + desktopIdText;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, namePath.c_str(), L"Name",
                     RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS ||
        bytes == 0 || bytes > 65536 || bytes % sizeof(wchar_t) != 0) {
      continue;
    }
    std::vector<wchar_t> name(bytes / sizeof(wchar_t) + 1, L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, namePath.c_str(), L"Name",
                     RRF_RT_REG_SZ, nullptr, name.data(), &bytes) == ERROR_SUCCESS &&
        name.front() != L'\0') {
      desktop.name = name.data();
      break;
    }
  }
  return desktop;
}

static const int VTABLE_GET_CURRENT_DESKTOP = 6;

// The process ID of the current Explorer shell window, or 0 when there is none.
static DWORD CurrentShellProcessId() {
  DWORD processId = 0;
  const HWND shell = GetShellWindow();
  if (shell && IsWindow(shell)) GetWindowThreadProcessId(shell, &processId);
  return processId;
}

static const NotificationInterfaceConfig& GetNotificationInterfaceConfig() {
  return g_vd.abi.notification;
}

// Resolves every private VD ABI choice from one observed Explorer version.
// Known gaps are rejected instead of guessing an undocumented manager IID.
static bool SelectVirtualDesktopAbiProfile(
    DWORD build, DWORD revision, VirtualDesktopAbiProfile* outProfile) {
  if (!outProfile) return false;

  VirtualDesktopAbiProfile profile{};

  if (build < 20348) {
    profile.managerInternal = IID_IVirtualDesktopManagerInternal_Win10Old;
    profile.virtualDesktop = IID_IVirtualDesktop_Win10Old;
    profile.usesHMonitor = false;
  } else if (build < 22000) {
    profile.managerInternal = IID_IVirtualDesktopManagerInternal_Win10_20348;
    profile.virtualDesktop = IID_IVirtualDesktop_Win10_20348;
    profile.usesHMonitor = true;
  } else if (build < 22483 || (build == 22621 && revision < 2215)) {
    profile.managerInternal = IID_IVirtualDesktopManagerInternal_Win11_22000;
    profile.virtualDesktop = IID_IVirtualDesktop_Win11_22000;
    profile.usesHMonitor = true;
    if (build >= 22449) {
      profile.getDesktopsIndex = 8;
      profile.switchDesktopIndex = 10;
    }
  } else if (build >= 22621 && build < 26100) {
    profile.managerInternal = IID_IVirtualDesktopManagerInternal_Win11_22621;
    profile.virtualDesktop = IID_IVirtualDesktop_Win11_22621;
    profile.usesHMonitor = false;
  } else if (build >= 26100) {
    profile.managerInternal = IID_IVirtualDesktopManagerInternal_Win11_26100;
    profile.virtualDesktop = IID_IVirtualDesktop_Win11_22621;
    profile.usesHMonitor = false;
    profile.animatedSwitchIndex = 22;
    profile.animationWaitIndex = 24;
  } else {
    // The old manual table did not claim a manager ABI for Insider builds
    // 22483..22620. Keep that gap explicit rather than silently guessing.
    return false;
  }

  if (build >= 22000) {
    profile.createDesktopIndex = profile.switchDesktopIndex + 1;
    if (build >= 26100) ++profile.createDesktopIndex;
    profile.moveDesktopIndex = profile.createDesktopIndex + 1;
    profile.removeDesktopIndex = profile.createDesktopIndex + 2;
  }

  // Build cutoffs follow Windhawk's Taskbar Desktop Indicator notification table.
  if (build >= 22000) {
    if (build < 22483 ||
        (build == 22621 && revision < 2215)) {
      profile.notification = {IID_IVirtualDesktopNotification_Old, 13, 11, true};
    } else if (build <= 22631 && revision < 3085) {
      // 22H2 and 23H2 share the system files updated in revision 3085.
      profile.notification = {
          IID_IVirtualDesktopNotification_Intermediate, 14, 10, false};
    } else {
      profile.notification = {IID_IVirtualDesktopNotification_Current, 14, 10, false};
    }
  }

  *outProfile = profile;
  return true;
}

// Builds from 22621 try the 24H2 manager interface before their own profile's:
// 23H2 builds that answer to it number its slots one lower from the desktop
// switch (MScholtes' separate 23H2/24H2 definitions; 24H2 inserts
// SwitchDesktopAndMoveForegroundView at slot 10). On 24H2 this equals the base
// profile. The notification ABI stays the base profile's.
static std::optional<VirtualDesktopAbiProfile> PreferredManagerProfile(
    const VirtualDesktopAbiProfile& base, DWORD build) {
  if (build < 22621) return std::nullopt;
  VirtualDesktopAbiProfile profile = base;
  profile.managerInternal = IID_IVirtualDesktopManagerInternal_Win11_26100;
  profile.virtualDesktop = IID_IVirtualDesktop_Win11_22621;
  profile.usesHMonitor = false;
  profile.getDesktopsIndex = 7;
  profile.switchDesktopIndex = 9;
  profile.animatedSwitchIndex = build >= 26100 ? 22 : 21;
  profile.animationWaitIndex = profile.animatedSwitchIndex + 2;
  profile.createDesktopIndex = build >= 26100 ? 11 : 10;
  profile.moveDesktopIndex = profile.createDesktopIndex + 1;
  profile.removeDesktopIndex = profile.createDesktopIndex + 2;
  return profile;
}

static bool ReadExplorerVersion(DWORD* outBuild, DWORD* outRevision) {
  if (!outBuild || !outRevision) return false;

  wchar_t explorerPath[MAX_PATH]{};
  UINT length = GetWindowsDirectoryW(explorerPath, ARRAYSIZE(explorerPath));
  static constexpr wchar_t suffix[] = L"\\explorer.exe";
  if (!length || length >= ARRAYSIZE(explorerPath) ||
      length + ARRAYSIZE(suffix) > ARRAYSIZE(explorerPath)) {
    Wh_Log(L"Failed to resolve explorer.exe path for VD ABI detection");
    return false;
  }
  memcpy(explorerPath + length, suffix, sizeof(suffix));

  DWORD ignored = 0;
  DWORD versionSize = GetFileVersionInfoSizeW(explorerPath, &ignored);
  if (!versionSize) {
    Wh_Log(L"GetFileVersionInfoSize(explorer.exe) failed: %lu", GetLastError());
    return false;
  }

  std::vector<BYTE> versionData(versionSize);
  if (!GetFileVersionInfoW(explorerPath, 0, versionSize, versionData.data())) {
    Wh_Log(L"GetFileVersionInfo(explorer.exe) failed: %lu", GetLastError());
    return false;
  }

  VS_FIXEDFILEINFO* fixedInfo = nullptr;
  UINT fixedInfoSize = 0;
  if (!VerQueryValueW(versionData.data(), L"\\", reinterpret_cast<void**>(&fixedInfo),
                      &fixedInfoSize) || !fixedInfo || fixedInfoSize < sizeof(*fixedInfo)) {
    Wh_Log(L"VerQueryValue(explorer.exe) failed");
    return false;
  }

  *outBuild = HIWORD(fixedInfo->dwFileVersionLS);
  *outRevision = LOWORD(fixedInfo->dwFileVersionLS);
  return true;
}

static bool ResolveVirtualDesktopAbiProfile() {
  DWORD build = 0;
  DWORD revision = 0;
  if (!ReadExplorerVersion(&build, &revision)) return false;

  VirtualDesktopAbiProfile profile{};
  if (!SelectVirtualDesktopAbiProfile(build, revision, &profile)) {
    Wh_Log(
        L"Unsupported Explorer virtual-desktop ABI: build=%lu revision=%lu",
        build, revision);
    return false;
  }

  g_vd.explorerBuild = build;
  g_vd.explorerRevision = revision;
  g_vd.abi = profile;
  g_vd.abiResolved = true;

  Wh_Log(
      L"Explorer virtual-desktop ABI resolved: build=%lu revision=%lu hmonitor=%d notifications=%d",
      build, revision, profile.usesHMonitor ? 1 : 0,
      profile.notification.methodCount);
  return true;
}

static void QueueVirtualDesktopChangedNotification() {
  const DWORD threadId = g_wm.threadId.load(std::memory_order_acquire);
  if (!threadId) return;

  // The callback is the transition boundary. Keep using the live shell query until
  // the queued handler has reconciled the new desktop into actor-owned state.
  RuntimeLifecycle::MarkDesktopTransitionPending();

  // COM can emit redundant desktop notifications. Collapse them before they
  // reach the WM core, just as FancyWM coalesces layout invalidations.
  if (InterlockedExchange(&g_vd.changeQueued, 1) != 0) return;

  if (!PostThreadMessage(threadId, WM_APP_VIRTUAL_DESKTOP_CHANGED, 0, 0)) {
    InterlockedExchange(&g_vd.changeQueued, 0);
    Wh_Log(L"Failed to queue virtual desktop changed notification: %lu", GetLastError());
  }
}

static HRESULT STDMETHODCALLTYPE VirtualDesktopNotification_QueryInterface(
    VirtualDesktopNotificationObject* self, REFIID riid, void** object) {
  if (!object) return E_POINTER;
  *object = nullptr;

  if (InlineIsEqualGUID(riid, IID_IUnknown) || InlineIsEqualGUID(riid, self->iid)) {
    *object = self;
    InterlockedIncrement(&self->refCount);
    return S_OK;
  }
  return E_NOINTERFACE;
}

static ULONG STDMETHODCALLTYPE VirtualDesktopNotification_AddRef(
    VirtualDesktopNotificationObject* self) {
  return static_cast<ULONG>(InterlockedIncrement(&self->refCount));
}

static ULONG STDMETHODCALLTYPE VirtualDesktopNotification_Release(
    VirtualDesktopNotificationObject* self) {
  LONG refCount = InterlockedDecrement(&self->refCount);
  if (refCount == 0) delete self;
  return static_cast<ULONG>(std::max<LONG>(refCount, 0));
}

template <typename... Args>
static HRESULT STDMETHODCALLTYPE VirtualDesktopNotification_NoOp(VirtualDesktopNotificationObject*, Args...) {
  return S_OK;
}

// The IApplicationView belongs to the callback. The WM thread re-queries HWNDs.
static HRESULT STDMETHODCALLTYPE VirtualDesktopNotification_ViewChanged(
    VirtualDesktopNotificationObject*, IApplicationView*) {
  const DWORD threadId = g_wm.threadId.load(std::memory_order_acquire);
  if (threadId && InterlockedExchange(&g_vd.viewChangeQueued, 1) == 0 &&
      !PostThreadMessage(threadId, WM_APP_VIEW_VIRTUAL_DESKTOP_CHANGED, 0, 0)) {
    InterlockedExchange(&g_vd.viewChangeQueued, 0);
    Wh_Log(L"Failed to queue view virtual desktop changed notification: %lu", GetLastError());
  }
  return S_OK;
}

// Newer notification ABIs pass old/new IVirtualDesktop pointers after `self`.
// We deliberately don't consume those private-interface parameters here: the
// callback is the authoritative *signal*, then the WM thread queries the current
// GUID through its already-versioned manager interface. This follows Windhawk's
// compatibility pattern and avoids COM lifetime/cross-thread pointer hazards.
static HRESULT STDMETHODCALLTYPE VirtualDesktopNotification_CurrentChanged(
    VirtualDesktopNotificationObject*, IVirtualDesktop*, IVirtualDesktop*) {
  QueueVirtualDesktopChangedNotification();
  return S_OK;
}

// The oldest supported Windows 11 notification ABI inserts a monitor collection
// before old/new desktop arguments. The values are callback-owned COM inputs and
// are intentionally ignored rather than AddRef/Release'd.
static HRESULT STDMETHODCALLTYPE VirtualDesktopNotification_CurrentChangedWithMonitors(
    VirtualDesktopNotificationObject*, IObjectArray*, IVirtualDesktop*, IVirtualDesktop*) {
  QueueVirtualDesktopChangedNotification();
  return S_OK;
}

static constexpr NotificationIUnknownVTable kNotificationIUnknownVTable{
    VirtualDesktopNotification_QueryInterface,
    VirtualDesktopNotification_AddRef,
    VirtualDesktopNotification_Release,
};

static constexpr OldNotificationVTable kOldNotificationVTable{
    .unknown = kNotificationIUnknownVTable,
    .created = VirtualDesktopNotification_NoOp,
    .destroyBegin = VirtualDesktopNotification_NoOp,
    .destroyFailed = VirtualDesktopNotification_NoOp,
    .destroyed = VirtualDesktopNotification_NoOp,
    .isPerMonitorChanged = VirtualDesktopNotification_NoOp,
    .moved = VirtualDesktopNotification_NoOp,
    .nameChanged = VirtualDesktopNotification_NoOp,
    .viewChanged = VirtualDesktopNotification_ViewChanged,
    .currentChanged = VirtualDesktopNotification_CurrentChangedWithMonitors,
    .wallpaperChanged = VirtualDesktopNotification_NoOp,
};

template <typename... SwitchArgs>
static constexpr NotificationVTable<SwitchArgs...> kNotificationVTable{
    .unknown = kNotificationIUnknownVTable,
    .created = VirtualDesktopNotification_NoOp,
    .destroyBegin = VirtualDesktopNotification_NoOp,
    .destroyFailed = VirtualDesktopNotification_NoOp,
    .destroyed = VirtualDesktopNotification_NoOp,
    .moved = VirtualDesktopNotification_NoOp,
    .nameChanged = VirtualDesktopNotification_NoOp,
    .viewChanged = VirtualDesktopNotification_ViewChanged,
    .currentChanged = VirtualDesktopNotification_CurrentChanged,
    .wallpaperChanged = VirtualDesktopNotification_NoOp,
    .switched = VirtualDesktopNotification_NoOp,
    .remoteConnected = VirtualDesktopNotification_NoOp,
};

static VirtualDesktopNotificationObject* CreateVirtualDesktopNotificationObject() {
  const auto& config = GetNotificationInterfaceConfig();
  if (!config.methodCount) return nullptr;

  const void* vtable = &kNotificationVTable<>;
  if (config.currentChangedHasMonitors) {
    vtable = &kOldNotificationVTable;
  } else if (InlineIsEqualGUID(config.iid, IID_IVirtualDesktopNotification_Current)) {
    vtable = &kNotificationVTable<VirtualDesktopSwitchType>;
  }
  return new (std::nothrow) VirtualDesktopNotificationObject{vtable, config.iid};
}

// Clears local notification ownership and, when Explorer is responsive, also
// unregisters and releases the shell service. Teardown still discards the stale
// cookie when COM calls are deliberately skipped to avoid an Explorer hang.
static void ClearVirtualDesktopNotificationState(bool unregisterFromShell) {
  g_vd.notificationsRegistered = false;
  InterlockedExchange(&g_vd.changeQueued, 0);
  InterlockedExchange(&g_vd.viewChangeQueued, 0);

  if (g_vd.notificationService) {
    if (unregisterFromShell && g_vd.notificationCookie) {
      HRESULT hr = g_vd.notificationService->Unregister(g_vd.notificationCookie);
      if (FAILED(hr)) {
        Wh_Log(L"Virtual desktop notification Unregister failed: 0x%08X", hr);
      }
    }

    if (unregisterFromShell) {
      g_vd.notificationService->Release();
    }
    // If Explorer is unavailable, avoid a potentially blocking COM call/release.
    // The old server is going away; importantly, discard its cookie *before* a
    // new registration so a reused cookie can never unregister the new sink.
    g_vd.notificationService = nullptr;
  }

  if (g_vd.notificationObject) {
    VirtualDesktopNotification_Release(g_vd.notificationObject);
    g_vd.notificationObject = nullptr;
  }

  g_vd.notificationCookie = 0;
}

bool RegisterVirtualDesktopNotifications() {
  if (g_vd.notificationsRegistered) return true;
  if (!g_vd.abiResolved) return false;

  NotificationInterfaceConfig config = GetNotificationInterfaceConfig();
  if (config.methodCount == 0) {
    // Win10 has no selected native notification ABI and deliberately uses settled
    // cloak/uncloak reconciliation instead.
    return true;
  }

  ++Diagnostics::g_runtime.counters.vdNotificationRegisterAttempts;
  g_vd.notificationLastAttemptTickMs = GetTickCount64();

  // Each attempt obtains a fresh ImmersiveShell provider, matching the robust
  // Taskbar Desktop Indicator pattern. Notification-service readiness can lag the
  // core VD manager during logon, so don't pin registration to the provider that
  // happened to initialize the manager first.
  ComRef<IServiceProvider> notificationProvider;
  HRESULT hr = CoCreateInstance(
      CLSID_ImmersiveShell, nullptr,
      CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, IID_IServiceProvider,
      notificationProvider.PutVoid());
  if (FAILED(hr) || !notificationProvider) {
    g_vd.notificationLastHr = FAILED(hr) ? hr : E_NOINTERFACE;
    ++Diagnostics::g_runtime.counters.vdNotificationRegisterFailures;
    Wh_Log(L"VD notification registration: ImmersiveShell unavailable: 0x%08X", hr);
    return false;
  }

  if (g_vd.notificationService || g_vd.notificationObject ||
      g_vd.notificationCookie) {
    ClearVirtualDesktopNotificationState(true);
  }

  hr = notificationProvider->QueryService(
      SID_VirtualDesktopNotificationService, IID_IVirtualDesktopNotificationService,
      reinterpret_cast<void**>(&g_vd.notificationService));
  notificationProvider.Reset();
  if (FAILED(hr) || !g_vd.notificationService) {
    SAFE_RELEASE(g_vd.notificationService);
    g_vd.notificationLastHr = FAILED(hr) ? hr : E_NOINTERFACE;
    ++Diagnostics::g_runtime.counters.vdNotificationRegisterFailures;
    Wh_Log(L"VD notification registration: service unavailable: 0x%08X", hr);
    return false;
  }

  g_vd.notificationObject = CreateVirtualDesktopNotificationObject();
  if (!g_vd.notificationObject) {
    g_vd.notificationLastHr = E_OUTOFMEMORY;
    ++Diagnostics::g_runtime.counters.vdNotificationRegisterFailures;
    SAFE_RELEASE(g_vd.notificationService);
    Wh_Log(L"VD notification registration: failed to create sink");
    return false;
  }

  DWORD cookie = 0;
  hr = g_vd.notificationService->Register(
      reinterpret_cast<IUnknown*>(g_vd.notificationObject), &cookie);
  if (FAILED(hr) || cookie == 0) {
    g_vd.notificationLastHr = FAILED(hr) ? hr : E_FAIL;
    ++Diagnostics::g_runtime.counters.vdNotificationRegisterFailures;
    Wh_Log(L"VD notification registration failed: 0x%08X cookie=%lu", hr, cookie);
    VirtualDesktopNotification_Release(g_vd.notificationObject);
    g_vd.notificationObject = nullptr;
    SAFE_RELEASE(g_vd.notificationService);
    return false;
  }

  g_vd.notificationCookie = cookie;
  g_vd.notificationsRegistered = true;
  if (!g_vd.shellPid) g_vd.shellPid = CurrentShellProcessId();
  g_vd.notificationLastHr = S_OK;
  g_vd.notificationLastSuccessTickMs = GetTickCount64();
  ++Diagnostics::g_runtime.counters.vdNotificationRegisterSuccesses;
  Diagnostics::RecordEvent(
      L"virtual desktop notifications registered cookie=%lu afterAttempt=%llu",
      cookie,
      static_cast<unsigned long long>(
          Diagnostics::g_runtime.counters.vdNotificationRegisterAttempts));
  Wh_Log(L"Native virtual desktop notifications registered (cookie=%lu)", cookie);
  return true;
}

// A failed InitializeVirtualDesktopAPIOnce step: logs it, releases whatever was
// acquired (pointers not acquired yet are null) and counts the failure. False.
static bool FailVirtualDesktopInitialization(const wchar_t* step, HRESULT hr) {
  Wh_Log(L"Failed to %s: 0x%08X", step, hr);
  SAFE_RELEASE(g_vd.desktopManager);
  SAFE_RELEASE(g_vd.managerInternal);
  SAFE_RELEASE(g_vd.serviceProvider);
  ++Diagnostics::g_runtime.counters.vdApiInitFailures;
  return false;
}

// Acquires the COM interfaces needed for virtual-desktop queries. Notification
// subscription is deliberately owned by the centralized runtime-maintenance path.
bool InitializeVirtualDesktopAPIOnce() {
  ++Diagnostics::g_runtime.counters.vdApiInitAttempts;
  if (!ResolveVirtualDesktopAbiProfile()) {
    ++Diagnostics::g_runtime.counters.vdApiInitFailures;
    return false;
  }

  HRESULT hr = CoCreateInstance(
      CLSID_ImmersiveShell, nullptr,
      CLSCTX_INPROC_SERVER | CLSCTX_LOCAL_SERVER, IID_IServiceProvider,
      reinterpret_cast<void**>(&g_vd.serviceProvider));
  if (FAILED(hr) || !g_vd.serviceProvider) return FailVirtualDesktopInitialization(L"create ImmersiveShell", hr);

  // The first manager interface that answers selects the profile. On 24H2 the
  // preferred interface is the build's own, so it is queried once.
  std::vector<VirtualDesktopAbiProfile> candidates;
  if (auto preferred = PreferredManagerProfile(g_vd.abi, g_vd.explorerBuild);
      preferred && !IsEqualGUID(preferred->managerInternal, g_vd.abi.managerInternal)) {
    candidates.push_back(*preferred);
  }
  candidates.push_back(g_vd.abi);
  for (const VirtualDesktopAbiProfile& candidate : candidates) {
    hr = g_vd.serviceProvider->QueryService(
        CLSID_VirtualDesktopManagerInternal, candidate.managerInternal,
        reinterpret_cast<void**>(&g_vd.managerInternal));
    if (!g_vd.managerInternal) continue;
    if (SUCCEEDED(hr)) g_vd.abi = candidate;
    break;
  }
  if (FAILED(hr) || !g_vd.managerInternal) {
    return FailVirtualDesktopInitialization(L"get VirtualDesktopManagerInternal", hr);
  }

  hr = CoCreateInstance(
      CLSID_VirtualDesktopManager, nullptr, CLSCTX_INPROC_SERVER,
      IID_IVirtualDesktopManager,
      reinterpret_cast<void**>(&g_vd.desktopManager));
  if (FAILED(hr) || !g_vd.desktopManager) return FailVirtualDesktopInitialization(L"create VirtualDesktopManager", hr);

  g_vd.shellPid = CurrentShellProcessId();

  ++Diagnostics::g_runtime.counters.vdApiInitSuccesses;
  return true;
}

static void ResetVirtualDesktopMetadata() {
  g_vd.abi = {};
  g_vd.abiResolved = false;
  g_vd.explorerBuild = 0;
  g_vd.explorerRevision = 0;
  g_vd.shellPid = 0;
  g_vd.lastKnownDesktop = {};
  g_vd.lastKnownDesktopValid = false;
  g_vd.notificationLastHr = S_OK;
  g_vd.notificationLastAttemptTickMs = 0;
  g_vd.notificationLastSuccessTickMs = 0;
  g_vd.initialized = false;
}

// Releases virtual-desktop COM state while Explorer is responsive. During shell
// teardown, pointers are intentionally dropped without Release to avoid hangs.
void CleanupVirtualDesktopAPI() {
  const DWORD currentShellPid = CurrentShellProcessId();
  const bool sameShell = currentShellPid != 0 && currentShellPid == g_vd.shellPid;

  // A replacement Explorer can already have a valid ShellWindow while our COM
  // proxies still point at the dead predecessor. Never call Unregister/Release on
  // those stale proxies merely because *some* shell is now visible.
  ClearVirtualDesktopNotificationState(sameShell);
  if (!sameShell) {
    if (g_vd.initialized || g_vd.serviceProvider || g_vd.managerInternal ||
        g_vd.desktopManager) {
      Wh_Log(L"Explorer identity changed/unavailable, abandoning stale VD COM proxies");
    }
    g_vd.desktopManager = nullptr;
    g_vd.managerInternal = nullptr;
    g_vd.serviceProvider = nullptr;
    ResetVirtualDesktopMetadata();
    return;
  }

  SAFE_RELEASE(g_vd.desktopManager);
  SAFE_RELEASE(g_vd.managerInternal);
  SAFE_RELEASE(g_vd.serviceProvider);
  ResetVirtualDesktopMetadata();
}

// TaskbarCreated means the Explorer instance backing these private proxies has
// changed. Never call stale shell proxies merely because the replacement shell is
// already visible; discard them and let the one maintenance owner reacquire all.
void AbandonVirtualDesktopAPIForShellRestart() {
  ClearVirtualDesktopNotificationState(false);
  g_vd.desktopManager = nullptr;
  g_vd.managerInternal = nullptr;
  g_vd.serviceProvider = nullptr;
  ResetVirtualDesktopMetadata();
}

bool InitializeVirtualDesktopAPI() {
  if (g_vd.initialized) return true;
  if (InitializeVirtualDesktopAPIOnce()) {
    g_vd.initialized = true;
    return true;
  }
  RuntimeLifecycle::RequestMaintenance(false);
  return false;
}

bool ReinitializeVirtualDesktopAPI() {
  ++Diagnostics::g_runtime.counters.vdApiReinitializations;
  Diagnostics::RecordEvent(L"virtual desktop core API reinitialization requested");
  Platform::VirtualDesktop::CleanupVirtualDesktopAPI();
  const bool ready = Platform::VirtualDesktop::InitializeVirtualDesktopAPI();
  // A previously-live COM path failed, so give the centralized recovery owner a
  // fresh retry burst. Notification registration remains owned there.
  RuntimeLifecycle::RequestMaintenance(true);
  return ready;
}

// Per-window IVirtualDesktopManager calls can legitimately reject or lose an
// individual HWND. Rebuild the shared COM stack only when the proxy/server itself
// is no longer usable.
static bool IsDeadVirtualDesktopProxy(HRESULT hr) {
  return hr == RPC_E_DISCONNECTED ||
         hr == RPC_E_CONNECTION_TERMINATED ||
         hr == RPC_E_SERVER_DIED ||
         hr == RPC_E_SERVER_DIED_DNE ||
         hr == RPC_E_INVALID_IPID ||
         hr == RPC_E_INVALID_OBJECT ||
         hr == CO_E_OBJNOTCONNECTED ||
         hr == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE);
}

// Invokes a private manager slot using the Windows-version-specific signature.
// A failed call forces one core-API reinitialization and retry before returning.
template <typename TResult>
HRESULT CallManagerInternal(int vtableIndex, TResult* outResult, bool enumerateDesktops = false) {
  HRESULT hr = E_NOINTERFACE;
  for (int attempt = 0; attempt < 2; ++attempt) {
    if (!g_vd.managerInternal) return hr;
    const int slot = enumerateDesktops ? g_vd.abi.getDesktopsIndex : vtableIndex;
    if (UsesHMonitorParameter()) {
      const auto function = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, HMONITOR, TResult*)>(g_vd.managerInternal, slot);
      hr = function(g_vd.managerInternal, nullptr, outResult);
    } else {
      const auto function = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, TResult*)>(g_vd.managerInternal, slot);
      hr = function(g_vd.managerInternal, outResult);
    }
    if (SUCCEEDED(hr) || attempt != 0 || !ReinitializeVirtualDesktopAPI()) break;
  }
  return hr;
}

// Enumeration/movement follow the shell interfaces used by Virtual Desktop
// Helper and VD.ahk. Animation and its versioned slots follow MScholtes'
// separate VirtualDesktop11.cs and VirtualDesktop11-24H2.cs definitions.
bool GetDesktopIdsInOrder(std::vector<GUID>* desktopIds) {
  if (!desktopIds) return false;
  desktopIds->clear();
  if (!Platform::VirtualDesktop::InitializeVirtualDesktopAPI()) return false;
  ComRef<IObjectArray> desktops;
  HRESULT hr = CallManagerInternal(g_vd.abi.getDesktopsIndex, desktops.Put(), true);
  if (FAILED(hr) || !desktops) return false;
  UINT count = 0;
  hr = desktops->GetCount(&count);
  for (UINT index = 0; SUCCEEDED(hr) && index < count; ++index) {
    ComRef<IVirtualDesktop> desktop;
    hr = desktops->GetAt(index, g_vd.abi.virtualDesktop, desktop.PutVoid());
    GUID id{};
    if (SUCCEEDED(hr) && desktop) hr = desktop->GetId(&id);
    else if (SUCCEEDED(hr)) hr = E_NOINTERFACE;
    if (SUCCEEDED(hr)) desktopIds->push_back(id);
  }
  if (FAILED(hr)) desktopIds->clear();
  return SUCCEEDED(hr);
}

// Resolve a GUID against a fresh shell array at each mutation boundary. Holding
// an ordinal or a desktop pointer across a dynamic-desktop update is unsafe.
static ComRef<IVirtualDesktop> FindLiveDesktop(const GUID& desktopId) {
  ComRef<IVirtualDesktop> found;
  if (!Platform::VirtualDesktop::InitializeVirtualDesktopAPI()) return found;
  ComRef<IObjectArray> desktops;
  HRESULT hr = CallManagerInternal(g_vd.abi.getDesktopsIndex, desktops.Put(), true);
  IUnknown* const manager = g_vd.managerInternal;
  if (FAILED(hr) || !desktops) return found;
  UINT count = 0;
  if (FAILED(desktops->GetCount(&count))) count = 0;
  for (UINT index = 0; index < count; ++index) {
    ComRef<IVirtualDesktop> desktop;
    GUID id{};
    if (SUCCEEDED(desktops->GetAt(index, g_vd.abi.virtualDesktop, desktop.PutVoid())) &&
        desktop && SUCCEEDED(desktop->GetId(&id)) && IsEqualGUID(id, desktopId)) {
      found = std::move(desktop);
      break;
    }
  }
  desktops.Reset();
  // A reinitialization during enumeration means `found` belongs to the old shell.
  if (g_vd.managerInternal != manager) found.Reset();
  return found;
}

// Read shell views rather than guessing occupancy from cloaked top-level HWNDs.
// An unregistered ApplicationFrameWindow is absent here and cannot block routing.
bool IsDesktopEmptyExcept(const GUID& desktopId, HWND allowedWindow) {
  if (!Platform::VirtualDesktop::InitializeVirtualDesktopAPI()) return false;
  IUnknown* const manager = g_vd.managerInternal;
  const IID collectionIid =
      {0x1841C6D7, 0x4F9D, 0x42C0, {0xAF, 0x41, 0x87, 0x47, 0x53, 0x8F, 0x10, 0xE5}};
  const IID viewIid =
      {0x372E1D3B, 0x38D3, 0x42E4, {0xA1, 0x5B, 0x8A, 0xB2, 0xB1, 0x78, 0xF5, 0x13}};
  // Declared in reverse release order: allowedIdentity, views, then collection.
  ComRef<IUnknown> collection;
  ComRef<IObjectArray> views;
  ComRef<IUnknown> allowedIdentity;
  HRESULT hr = g_vd.serviceProvider->QueryService(
      collectionIid, collectionIid, collection.PutVoid());
  if (SUCCEEDED(hr) && collection && allowedWindow) {
    ComRef<IUnknown> view;
    hr = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, HWND, IUnknown**)>(collection.Get(), 6)(
        collection.Get(), allowedWindow, view.Put());
    if (SUCCEEDED(hr) && view) hr = view->QueryInterface(IID_IUnknown, allowedIdentity.PutVoid());
    else if (SUCCEEDED(hr)) hr = E_NOINTERFACE;
  }
  if (SUCCEEDED(hr) && collection) {
    hr = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IObjectArray**)>(collection.Get(), 3)(
        collection.Get(), views.Put());
  } else if (SUCCEEDED(hr)) hr = E_NOINTERFACE;
  UINT count = 0;
  if (SUCCEEDED(hr) && views) hr = views->GetCount(&count);
  else if (SUCCEEDED(hr)) hr = E_NOINTERFACE;
  bool empty = SUCCEEDED(hr);
  for (UINT index = 0; empty && index < count; ++index) {
    // Declared so identity is released before view, as before.
    ComRef<IUnknown> view;
    ComRef<IUnknown> identity;
    GUID owner{};
    hr = views->GetAt(index, viewIid, view.PutVoid());
    if (SUCCEEDED(hr) && view) {
      // IApplicationView derives from IInspectable; GetVirtualDesktopId is slot 25.
      hr = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, GUID*)>(view.Get(), 25)(view.Get(), &owner);
      if (SUCCEEDED(hr) && IsEqualGUID(owner, desktopId)) {
        hr = view->QueryInterface(IID_IUnknown, identity.PutVoid());
        empty = SUCCEEDED(hr) && allowedIdentity && identity.Get() == allowedIdentity.Get();
      }
    } else if (SUCCEEDED(hr)) hr = E_NOINTERFACE;
    if (FAILED(hr)) empty = false;
  }
  return empty && g_vd.managerInternal == manager;
}

static std::vector<GUID>::const_iterator FindDesktopInOrder(
    const std::vector<GUID>& order, const GUID& desktopId) {
  return std::find_if(order.begin(), order.end(),
      [&](const GUID& id) { return IsEqualGUID(id, desktopId); });
}

bool CreateDesktopAfter(const GUID& sourceDesktop, GUID* desktopId, int* desktopNumber) {
  if (!desktopId || !desktopNumber) return false;
  *desktopId = {};
  *desktopNumber = 0;
  std::vector<GUID> order;
  if (!GetDesktopIdsInOrder(&order) || !IsCurrentDesktop(sourceDesktop)) return false;
  auto source = FindDesktopInOrder(order, sourceDesktop);
  if (source == order.end() ||
      (g_vd.abi.moveDesktopIndex < 0 && source + 1 != order.end())) return false;
  IUnknown* const manager = g_vd.managerInternal;
  HRESULT hr = E_FAIL;
  {
    ComRef<IVirtualDesktop> created;
    // Creation is a mutation: never retry it after a lost COM response.
    hr = UsesHMonitorParameter()
        ? GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, HMONITOR, IVirtualDesktop**)>(manager, g_vd.abi.createDesktopIndex)(manager, nullptr, created.Put())
        : GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop**)>(manager, g_vd.abi.createDesktopIndex)(manager, created.Put());
    if (created) created->GetId(desktopId);
  }
  if (IsEqualGUID(*desktopId, GUID_NULL)) {
    Diagnostics::RecordEvent(L"overflow desktop creation returned no identity hr=%08X", hr);
    if (IsDeadVirtualDesktopProxy(hr)) RuntimeLifecycle::RequestMaintenance(true);
    return false;
  }
  if (!GetDesktopIdsInOrder(&order) || g_vd.managerInternal != manager ||
      !IsCurrentDesktop(sourceDesktop)) return false;
  source = FindDesktopInOrder(order, sourceDesktop);
  auto target = FindDesktopInOrder(order, *desktopId);
  if (source == order.end() || target == order.end()) return false;
  if (target != source + 1) {
    if (g_vd.abi.moveDesktopIndex < 0 || !IsDesktopEmptyExcept(*desktopId) ||
        g_vd.managerInternal != manager || !IsCurrentDesktop(sourceDesktop)) return false;
    const int index = static_cast<int>(source - order.begin()) + (target < source ? 0 : 1);
    const ComRef<IVirtualDesktop> created = FindLiveDesktop(*desktopId);
    if (!created || g_vd.managerInternal != manager) return false;
    hr = UsesHMonitorParameter()
        ? GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*, HMONITOR, int)>(manager, g_vd.abi.moveDesktopIndex)(manager, created.Get(), nullptr, index)
        : GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*, int)>(manager, g_vd.abi.moveDesktopIndex)(manager, created.Get(), index);
  }
  if (!GetDesktopIdsInOrder(&order) || g_vd.managerInternal != manager) return false;
  source = FindDesktopInOrder(order, sourceDesktop);
  target = FindDesktopInOrder(order, *desktopId);
  const bool inserted = source != order.end() && target != order.end() && target == source + 1;
  if (inserted) *desktopNumber = static_cast<int>(target - order.begin()) + 1;
  Diagnostics::RecordEvent(L"overflow desktop creation target=%08X hr=%08X inserted=%d", desktopId->Data1, hr, inserted ? 1 : 0);
  if (IsDeadVirtualDesktopProxy(hr)) RuntimeLifecycle::RequestMaintenance(true);
  return inserted;
}

// Only callers holding the GUID returned by their own creation may use this.
// Never delete a selected desktop or one containing any shell application view.
bool RemoveEmptyOverflowDesktop(const GUID& desktopId, const GUID& fallbackDesktop) {
  if (IsEqualGUID(desktopId, GUID_NULL) || IsEqualGUID(desktopId, fallbackDesktop)) return false;
  ComRef<IVirtualDesktop> desktop = FindLiveDesktop(desktopId);
  IUnknown* const manager = g_vd.managerInternal;
  ComRef<IVirtualDesktop> fallback = FindLiveDesktop(fallbackDesktop);
  GUID current{};
  bool removed = false;
  if (desktop && fallback && IsDesktopEmptyExcept(desktopId) &&
      Platform::VirtualDesktop::GetCurrentDesktopId(&current) && !IsEqualGUID(current, desktopId) &&
      g_vd.managerInternal == manager) {
    HRESULT hr = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*, IVirtualDesktop*)>(
        manager, g_vd.abi.removeDesktopIndex)(manager, desktop.Get(), fallback.Get());
    removed = SUCCEEDED(hr);
    Diagnostics::RecordEvent(L"overflow empty desktop cleanup target=%08X hr=%08X", desktopId.Data1, hr);
    if (IsDeadVirtualDesktopProxy(hr)) RuntimeLifecycle::RequestMaintenance(true);
  }
  desktop.Reset();  // Keep the original release order: target, then fallback.
  return removed;
}

bool MoveWindowToDesktop(HWND hwnd, DWORD processId, const GUID& sourceDesktop, const GUID& desktopId,
                         WindowMovePurpose purpose) {
  auto requestPending = [&] {
    if (purpose == WindowMovePurpose::Overflow) return g_wm.overflow.windows.count(hwnd) != 0;
    const auto pending = g_wm.routing.pending.find(hwnd);
    return pending != g_wm.routing.pending.end() && pending->second.processId == processId &&
        IsEqualGUID(pending->second.sourceDesktop, sourceDesktop) &&
        IsEqualGUID(pending->second.targetDesktop, desktopId) && !Gestures::IsMoveSizeGestureInProgress(hwnd);
  };
  if (!requestPending() || !g_vd.serviceProvider) return false;
  ComRef<IVirtualDesktop> desktop = FindLiveDesktop(desktopId);
  if (!desktop) return false;
  IUnknown* const manager = g_vd.managerInternal;
  if (!manager || !g_vd.serviceProvider || !requestPending()) return false;
  const IID viewCollectionIid =
      {0x1841C6D7, 0x4F9D, 0x42C0, {0xAF, 0x41, 0x87, 0x47, 0x53, 0x8F, 0x10, 0xE5}};
  ComRef<IUnknown> collection;
  ComRef<IUnknown> view;
  HRESULT hr = g_vd.serviceProvider->QueryService(
      viewCollectionIid, viewCollectionIid, collection.PutVoid());
  if (SUCCEEDED(hr) && collection) {
    const auto getView = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, HWND, IUnknown**)>(collection.Get(), 6);
    hr = getView(collection.Get(), hwnd, view.Put());
  } else if (SUCCEEDED(hr)) {
    hr = E_NOINTERFACE;
  }
  const CLSID pinnedAppsService =
      {0xB5A399E7, 0x1C87, 0x46B8, {0x88, 0xE9, 0xFC, 0x57, 0x47, 0xB1, 0x71, 0xBD}};
  const IID pinnedAppsIid =
      {0x4CE81583, 0x1E4C, 0x4632, {0xA6, 0x21, 0x07, 0xA5, 0x35, 0x43, 0x14, 0x8F}};
  BOOL pinned = TRUE;
  if (SUCCEEDED(hr) && view) {
    ComRef<IUnknown> pinnedApps;  // Released at the end of this check.
    hr = g_vd.managerInternal == manager && g_vd.serviceProvider
        ? g_vd.serviceProvider->QueryService(pinnedAppsService, pinnedAppsIid, pinnedApps.PutVoid())
        : E_ABORT;
    if (SUCCEEDED(hr) && pinnedApps) {
      const auto isPinned = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IUnknown*, BOOL*)>(pinnedApps.Get(), 6);
      hr = isPinned(pinnedApps.Get(), view.Get(), &pinned);
    }
    if (SUCCEEDED(hr) && pinned) hr = E_ACCESSDENIED;
  }
  BOOL canMove = FALSE;
  if (SUCCEEDED(hr) && view && g_vd.managerInternal == manager) {
    const auto canMoveView = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IUnknown*, BOOL*)>(g_vd.managerInternal, 5);
    hr = canMoveView(g_vd.managerInternal, view.Get(), &canMove);
  }
  const bool sourceObserved = SUCCEEDED(hr) && view && canMove &&
      IsWindowOnDesktop(hwnd, sourceDesktop);
  const bool sourceActive = purpose == WindowMovePurpose::Overflow ||
      (IsCurrentDesktop(sourceDesktop) &&
       !Platform::Windows::IsWindowTrackedInAnyState(hwnd) && !Platform::Windows::IsWindowCloaked(hwnd) &&
       Platform::Windows::GetPhysicalSuspensionReason(hwnd) == SuspensionReason::None);
  if (sourceObserved && sourceActive && Platform::Windows::IsSameLiveWindow(hwnd, processId) &&
      requestPending() && manager && g_vd.managerInternal == manager) {
    const auto moveView = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IUnknown*, IVirtualDesktop*)>(g_vd.managerInternal, 4);
    hr = moveView(g_vd.managerInternal, view.Get(), desktop.Get());
  } else if (SUCCEEDED(hr)) {
    hr = E_ACCESSDENIED;
  }
  // Release before the follow-up ownership query, as before.
  view.Reset();
  collection.Reset();
  desktop.Reset();
  // A mutation can complete despite a lost COM response. Never blindly repeat it.
  const bool ownerMatches = IsWindowOnDesktop(hwnd, desktopId);
  const bool moved = Platform::Windows::IsSameLiveWindow(hwnd, processId) && ownerMatches &&
                     requestPending();
  Diagnostics::RecordEvent(L"window desktop move hwnd=%p target=%08X hr=%08X observedSuccess=%d",
                           hwnd, desktopId.Data1, hr, moved ? 1 : 0);
  if (IsDeadVirtualDesktopProxy(hr)) RuntimeLifecycle::RequestMaintenance(true);
  return moved;
}

bool SwitchToDesktop(HWND hwnd, DWORD processId, const GUID& desktopId, const GUID& sourceDesktop, DWORD inputTickMs,
                     WindowMovePurpose purpose) {
  ComRef<IVirtualDesktop> desktop = FindLiveDesktop(desktopId);
  if (!desktop) return false;
  IUnknown* const manager = g_vd.managerInternal;
  auto canFollow = [&] {
    if (!IsWindowOnDesktop(hwnd, desktopId) || !IsCurrentDesktop(sourceDesktop) ||
        !manager || g_vd.managerInternal != manager) return false;
    // Owner queries can pump destroy/user-gesture events. Check intent last.
    const auto& initial = g_wm.routing.follow;
    const bool requestPending = purpose == WindowMovePurpose::Overflow
        ? g_wm.overflow.windows.count(hwnd) != 0
        : initial.hwnd == hwnd && initial.processId == processId &&
          initial.inputTickMs == inputTickMs && IsEqualGUID(initial.sourceDesktop, sourceDesktop) &&
          IsEqualGUID(initial.targetDesktop, desktopId) && !Gestures::IsMoveSizeGestureInProgress(hwnd);
    return Platform::Windows::IsSameLiveWindow(hwnd, processId) && requestPending &&
           Platform::Input::NoInputSince(inputTickMs);
  };
  if (!canFollow()) return false;
  HRESULT hr = E_NOINTERFACE;
  bool animated = false;
  if (g_vd.abi.animatedSwitchIndex >= 0) {
    // The reference waits before a new animation to avoid crashing Explorer
    // when another switch is still animating. Wait for completion before
    // ordinary workspace reconciliation resumes.
    const auto waitForAnimation = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*)>(
        g_vd.managerInternal, g_vd.abi.animationWaitIndex);
    hr = waitForAnimation(g_vd.managerInternal);
    // An existing animation can outlast the user's decision to stay elsewhere.
    if (!canFollow()) return false;
    if (SUCCEEDED(hr)) {
      const auto switchAnimated = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*)>(
          g_vd.managerInternal, g_vd.abi.animatedSwitchIndex);
      hr = switchAnimated(g_vd.managerInternal, desktop.Get());
      animated = SUCCEEDED(hr);
      if (animated && g_vd.managerInternal == manager) {
        const HRESULT waitHr = waitForAnimation(g_vd.managerInternal);
        if (FAILED(waitHr)) Wh_Log(L"Desktop animation completion wait failed: 0x%08X", waitHr);
      }
    }
  }
  if (g_vd.managerInternal == manager &&
      (g_vd.abi.animatedSwitchIndex < 0 || hr == E_NOTIMPL || hr == E_NOINTERFACE) && canFollow()) {
    if (g_vd.abi.usesHMonitor) {
      const auto switchDesktop = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, HMONITOR, IVirtualDesktop*)>(
          g_vd.managerInternal, g_vd.abi.switchDesktopIndex);
      hr = switchDesktop(g_vd.managerInternal, nullptr, desktop.Get());
    } else {
      const auto switchDesktop = GetVTableFunction<HRESULT(STDMETHODCALLTYPE*)(void*, IVirtualDesktop*)>(
          g_vd.managerInternal, g_vd.abi.switchDesktopIndex);
      hr = switchDesktop(g_vd.managerInternal, desktop.Get());
    }
  }
  desktop.Reset();  // Release before the current-desktop check, as before.
  const bool accepted = SUCCEEDED(hr) || IsCurrentDesktop(desktopId);
  Diagnostics::RecordEvent(L"window desktop switch target=%08X hr=%08X accepted=%d animated=%d", desktopId.Data1, hr, accepted ? 1 : 0, animated ? 1 : 0);
  if (IsDeadVirtualDesktopProxy(hr)) RuntimeLifecycle::RequestMaintenance(true);
  return accepted;
}

bool GetCurrentDesktopId(GUID* outGuid) {
  if (!outGuid) return false;
  if (!g_vd.managerInternal) {
    g_vd.lastKnownDesktopValid = false;
    RuntimeLifecycle::RequestMaintenance(false);
    return false;
  }

  // GetCurrentDesktop itself is already retried once by CallManagerInternal. A
  // stale IVirtualDesktop can still fail at GetId after Explorer replacement, so
  // allow one full core reacquisition for that distinct failure boundary too.
  for (int attempt = 0; attempt < 2; ++attempt) {
    ComRef<IVirtualDesktop> desktop;
    HRESULT hr = CallManagerInternal(VTABLE_GET_CURRENT_DESKTOP, desktop.Put());
    if (FAILED(hr) || !desktop) {
      g_vd.lastKnownDesktopValid = false;
      RuntimeLifecycle::RequestMaintenance(false);
      Wh_Log(L"GetCurrentDesktop failed: 0x%08X", hr);
      return false;
    }

    hr = desktop->GetId(outGuid);
    desktop.Reset();  // Release before any reinitialization below.
    if (SUCCEEDED(hr)) {
      g_vd.lastKnownDesktop = *outGuid;
      g_vd.lastKnownDesktopValid = true;
      return true;
    }

    if (attempt == 0 && ReinitializeVirtualDesktopAPI()) continue;
    Wh_Log(L"Current virtual desktop GetId failed after recovery: 0x%08X", hr);
  }

  g_vd.lastKnownDesktopValid = false;
  RuntimeLifecycle::RequestMaintenance(false);
  return false;
}

// Runs one public IVirtualDesktopManager query. A dead proxy gets one core-API
// reinitialization and retry; one that is still dead asks maintenance to recover.
// Per-window failures (a rejected or vanished HWND) are returned as they are.
template <typename Query>
static bool QueryDesktopManager(Query query) {
  if (!g_vd.initialized || !g_vd.desktopManager) {
    RuntimeLifecycle::RequestMaintenance(false);
    return false;
  }

  HRESULT hr = query(g_vd.desktopManager);
  if (FAILED(hr) && IsDeadVirtualDesktopProxy(hr) &&
      ReinitializeVirtualDesktopAPI() && g_vd.desktopManager) {
    hr = query(g_vd.desktopManager);
  }
  if (FAILED(hr) && IsDeadVirtualDesktopProxy(hr)) {
    RuntimeLifecycle::RequestMaintenance(false);
  }
  return SUCCEEDED(hr);
}

bool GetWindowDesktopIdSafe(HWND hwnd, GUID* outGuid) {
  if (!hwnd || !outGuid) return false;
  return QueryDesktopManager([&](IVirtualDesktopManager* manager) {
    return manager->GetWindowDesktopId(hwnd, outGuid);
  });
}

bool IsWindowOnCurrentDesktopSafe(HWND hwnd, BOOL* onCurrent) {
  if (!hwnd || !onCurrent) return false;
  return QueryDesktopManager([&](IVirtualDesktopManager* manager) {
    return manager->IsWindowOnCurrentVirtualDesktop(hwnd, onCurrent);
  });
}

}  // namespace Platform::VirtualDesktop

