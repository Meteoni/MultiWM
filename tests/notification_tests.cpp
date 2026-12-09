#include "../src/multiwm/multiwm.cpp"

#include <cstdio>
#include <cstdlib>

int main() {
  using namespace Platform::VirtualDesktop;
  const auto check = [](bool passed, const char* message) {
    if (!passed) {
      std::fprintf(stderr, "FAILED: %s\n", message);
      std::exit(1);
    }
  };
  const struct {
    DWORD build;
    DWORD revision;
    const IID& iid;
  } profiles[] = {
      {22000, 1281, IID_IVirtualDesktopNotification_Old},
      {22621, 2214, IID_IVirtualDesktopNotification_Old},
      {22621, 2215, IID_IVirtualDesktopNotification_Intermediate},
      {22631, 3084, IID_IVirtualDesktopNotification_Intermediate},
      {22621, 3085, IID_IVirtualDesktopNotification_Current},
      {22631, 3085, IID_IVirtualDesktopNotification_Current},
      {26100, 0, IID_IVirtualDesktopNotification_Current},
  };
  for (const auto& [build, revision, iid] : profiles) {
    VirtualDesktopAbiProfile profile{};
    check(SelectVirtualDesktopAbiProfile(build, revision, &profile) &&
              IsEqualGUID(profile.notification.iid, iid), "select the notification IID for this Explorer build");
    g_vd.abi.notification = profile.notification;
    auto* sink = CreateVirtualDesktopNotificationObject();
    check(sink != nullptr, "create a notification sink for this ABI");

    auto* unknown = reinterpret_cast<IUnknown*>(sink);
    void* identity = nullptr;
    check(unknown->QueryInterface(iid, &identity) == S_OK && identity == sink,
          "the sink exposes its selected interface");
    check(unknown->Release() == 1, "release the reference returned by QueryInterface");

    // Call through the shell's slot numbers and argument types on x86.
    if (IsEqualGUID(iid, IID_IVirtualDesktopNotification_Old)) {
      const auto moved = GetVTableFunction<NotificationCallback<IObjectArray*, IVirtualDesktop*, UINT, UINT>>(sink, 8);
      const auto currentChanged = GetVTableFunction<NotificationCallback<IObjectArray*, IVirtualDesktop*, IVirtualDesktop*>>(sink, 11);
      check(moved(sink, nullptr, nullptr, 1, 2) == S_OK && currentChanged(sink, nullptr, nullptr, nullptr) == S_OK,
            "old callbacks accept the monitor collection and 32-bit move indices");
    } else {
      const auto moved = GetVTableFunction<NotificationCallback<IVirtualDesktop*, UINT, UINT>>(sink, 7);
      const auto currentChanged = GetVTableFunction<NotificationCallback<IVirtualDesktop*, IVirtualDesktop*>>(sink, 10);
      check(moved(sink, nullptr, 1, 2) == S_OK && currentChanged(sink, nullptr, nullptr) == S_OK,
            "newer callbacks accept 32-bit move indices and desktop pointers");
      if (IsEqualGUID(iid, IID_IVirtualDesktopNotification_Intermediate)) {
        const auto switched = GetVTableFunction<NotificationCallback<IVirtualDesktop*>>(sink, 12);
        check(switched(sink, nullptr) == S_OK, "intermediate switch callback takes one argument");
      } else {
        const auto switched = GetVTableFunction<NotificationCallback<IVirtualDesktop*, VirtualDesktopSwitchType>>(sink, 12);
        check(switched(sink, nullptr, VirtualDesktopSwitchType{}) == S_OK, "current switch callback takes a switch type");
      }
    }
    check(unknown->Release() == 0, "release the sink");
  }
  std::puts("Passed x86 virtual desktop notification ABI checks.");
}
