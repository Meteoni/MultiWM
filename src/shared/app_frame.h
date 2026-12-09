// Optional app geometry passed from the companion's owning thread to MultiWM.
#ifndef MULTIWM_SHARED_APP_FRAME_H
#define MULTIWM_SHARED_APP_FRAME_H

namespace AppFrame {

struct Sample {
  RECT frame{};  // Visible frame in physical screen pixels.
  UINT dpi = 0;
};

struct Published {
  Sample sample;
  DWORD revision;
};

inline constexpr wchar_t kRevision[] = L"MultiWM.AppFrame.Revision.v2";
inline constexpr const wchar_t* kFields[] = {
    L"MultiWM.AppFrame.Left.v2", L"MultiWM.AppFrame.Top.v2", L"MultiWM.AppFrame.Right.v2",
    L"MultiWM.AppFrame.Bottom.v2", L"MultiWM.AppFrame.Dpi.v2"};

inline DWORD ReadValue(HWND hwnd, const wchar_t* name) {
  return static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(GetPropW(hwnd, name)));
}

inline bool HasCompanionPlacement(HWND hwnd) {
  return ReadValue(hwnd, kRevision) != 0;
}

inline void MarkCompanionPlacement(HWND hwnd) {
  if (!HasCompanionPlacement(hwnd)) SetPropW(hwnd, kRevision, reinterpret_cast<HANDLE>(ULONG_PTR{1}));
}

inline std::optional<Published> Read(HWND hwnd) {
  const DWORD revision = ReadValue(hwnd, kRevision);
  if (!revision || (revision & 1)) return std::nullopt;
  const Sample sample{{static_cast<LONG>(ReadValue(hwnd, kFields[0])),
                       static_cast<LONG>(ReadValue(hwnd, kFields[1])),
                       static_cast<LONG>(ReadValue(hwnd, kFields[2])),
                       static_cast<LONG>(ReadValue(hwnd, kFields[3]))},
                      ReadValue(hwnd, kFields[4])};
  if (ReadValue(hwnd, kRevision) != revision || !sample.dpi || sample.dpi > INT_MAX || IsRectEmpty(&sample.frame) ||
      static_cast<int64_t>(sample.frame.right) - sample.frame.left > LONG_MAX ||
      static_cast<int64_t>(sample.frame.bottom) - sample.frame.top > LONG_MAX) return std::nullopt;
  return Published{sample, revision};
}

inline void Forget(HWND hwnd) {
  RemovePropW(hwnd, kRevision);
  for (const auto* field : kFields) RemovePropW(hwnd, field);
}

inline void Publish(HWND hwnd, const Sample& sample) {
  if (IsRectEmpty(&sample.frame) || !sample.dpi) return;
  const auto previous = Read(hwnd);
  if (previous && previous->sample.dpi == sample.dpi && EqualRect(&previous->sample.frame, &sample.frame)) return;
  auto put = [&](const wchar_t* name, DWORD value) {
    return SetPropW(hwnd, name, reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(value))) != FALSE;
  };
  // A reader in the middle of these writes gets no sample this time. Odd while
  // writing. Starts anywhere, so a reloaded companion doesn't repeat a revision
  // MultiWM already took.
  static thread_local DWORD writing = 0;
  if (!writing) writing = GetTickCount() | 1;
  writing += 2;
  if (writing == MAXDWORD) writing = 1;
  if (!put(kRevision, writing)) return;
  const DWORD values[] = {static_cast<DWORD>(sample.frame.left), static_cast<DWORD>(sample.frame.top),
                          static_cast<DWORD>(sample.frame.right), static_cast<DWORD>(sample.frame.bottom), sample.dpi};
  for (size_t i = 0; i < ARRAYSIZE(values); ++i) {
    if (!values[i]) {
      RemovePropW(hwnd, kFields[i]);
    } else if (!put(kFields[i], values[i])) {
      Forget(hwnd);
      return;
    }
  }
  if (!put(kRevision, writing + 1)) Forget(hwnd);
}

// Launches can show a system-minimum placeholder before requesting their size.
inline bool IsUsefulLaunchFrame(const Sample& sample) {
  return sample.dpi && !IsRectEmpty(&sample.frame) &&
         (SharedGeometry::Width(sample.frame) > GetSystemMetricsForDpi(SM_CXMINTRACK, sample.dpi) ||
          SharedGeometry::Height(sample.frame) > GetSystemMetricsForDpi(SM_CYMINTRACK, sample.dpi));
}

}  // namespace AppFrame

#endif  // MULTIWM_SHARED_APP_FRAME_H
