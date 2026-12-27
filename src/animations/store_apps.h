#pragma once

#include "common.h"

// ---------------------------------------------------------------------------
// Store apps
//
// A Store app's window is a frame that belongs to ApplicationFrameHost, with the
// app's own window inside it. The copy of the mod in ApplicationFrameHost animates
// it like any other window, but Explorer decides when it is seen: it uncloaks the
// frame once the app has started, and cloaks it as soon as it is asked to close,
// a moment before ApplicationFrameHost destroys it. The copy in Explorer
//
//   - leaves out the cloak of a closing frame, which so stays on screen until it
//     is destroyed, as other windows do;
//   - says so before it uncloaks an opening frame (AnnounceOpen).
//
// Explorer cloaks frames on other virtual desktops too. What tells these apart is
// the transition it asks DWM for first, with a function that dwmapi exports by
// number only. That number is read from Explorer's own code. If it isn't found,
// Store apps open and close as they do without the mod.
// ---------------------------------------------------------------------------

static bool IsStoreFrame(HWND h) {
  wchar_t cls[32] = L"";
  return GetClassNameW(h, cls, 32) && wcscmp(cls, L"ApplicationFrameWindow") == 0;
}

// Hides an opening frame. Not with a cloak: that extends to the app's window inside
// the frame, and the app draws nothing until it is lifted. A transparent window is
// drawn, and thumbnails show it opaque. False if the frame has its own transparency.
static bool MakeTransparent(HWND frame) {
  const LONG ex = GetWindowLongW(frame, GWL_EXSTYLE);
  if (ex & WS_EX_LAYERED) return false;
  SetWindowLongW(frame, GWL_EXSTYLE, ex | WS_EX_LAYERED);
  return SetLayeredWindowAttributes(frame, 0, 0, LWA_ALPHA);
}

static void MakeOpaque(HWND frame) {
  SetLayeredWindowAttributes(frame, 0, 255, LWA_ALPHA);
}

// Takes away the style of a frame that is opaque again. Its thread is sent messages
// about that, so no lock may be held here.
static void EndTransparency(HWND frame) {
  BYTE alpha = 0;
  if (!GetLayeredWindowAttributes(frame, nullptr, &alpha, nullptr) || alpha != 255) return;
  SetWindowLongW(frame, GWL_EXSTYLE, GetWindowLongW(frame, GWL_EXSTYLE) & ~WS_EX_LAYERED);
}

static bool IsProcess(PCWSTR name) {
  wchar_t path[MAX_PATH] = L"";
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  const wchar_t* file = wcsrchr(path, L'\\');
  return file && _wcsicmp(file + 1, name) == 0;
}

using TransitionWindow_t = HRESULT(WINAPI*)(HWND, DWORD);
static const DWORD kOpeningTransition = 0x5d;
static const DWORD kClosingTransition = 0x20000055;

// A closed frame is cloaked and destroyed well within this time.
static const DWORD kClosingMs = 1000;

#if defined(_M_X64) || defined(__x86_64__)

// The number of the dwmapi function that a call through import slot `slot` of the
// module at `base` reaches, or 0.
static WORD DwmImportNumber(const BYTE* base, const void* slot) {
  const auto* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
  const auto* directories = nt->OptionalHeader.DataDirectory;
  const auto find = [&](DWORD dll, DWORD slotsAt, DWORD namesAt) -> WORD {
    if (!strstr((const char*)(base + dll), "dwmapi")) return 0;
    const auto* slots = (const IMAGE_THUNK_DATA*)(base + slotsAt);
    const auto* names = (const IMAGE_THUNK_DATA*)(base + namesAt);
    for (; names->u1.AddressOfData; slots++, names++) {
      if (slots == slot) return IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) ? IMAGE_ORDINAL(names->u1.Ordinal) : 0;
    }
    return 0;
  };
  if (const DWORD at = directories[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress) {
    for (const auto* d = (const IMAGE_IMPORT_DESCRIPTOR*)(base + at); d->Name; d++) {
      if (const WORD number = find(d->Name, d->FirstThunk, d->OriginalFirstThunk)) return number;
    }
  }
  if (const DWORD at = directories[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT].VirtualAddress) {
    for (const auto* d = (const IMAGE_DELAYLOAD_DESCRIPTOR*)(base + at); d->DllNameRVA; d++) {
      if (const WORD number = find(d->DllNameRVA, d->ImportAddressTableRVA, d->ImportNameTableRVA)) return number;
    }
  }
  return 0;
}

// The number of the function called next after `code`, an instruction in the module
// at `base`, or 0.
static WORD NextDwmCall(const BYTE* base, const BYTE* code) {
  for (int i = 0; i < 8; i++) {
    WH_DISASM_RESULT instruction;
    if (!Wh_Disasm((void*)code, &instruction) || !instruction.length) return 0;
    if (strncmp(instruction.text, "call", 4) == 0) {
      unsigned long long slot = 0;
      return sscanf(instruction.text, "call [0x%llx]", &slot) == 1 ? DwmImportNumber(base, (const void*)slot) : 0;
    }
    code += instruction.length;
  }
  return 0;
}

// Finds the function in the code that closes Store apps: wherever that loads
// kClosingTransition as the second argument, the call that follows is to it.
static TransitionWindow_t FindTransitionWindow() {
  // Only to be read: the module isn't started, and its imports aren't loaded.
  const HMODULE module = LoadLibraryExW(L"twinui.pcshell.dll", nullptr,
                                        LOAD_LIBRARY_AS_IMAGE_RESOURCE | LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!module) return nullptr;
  const BYTE* base = (const BYTE*)((ULONG_PTR)module & ~(ULONG_PTR)3);
  const auto* nt = (const IMAGE_NT_HEADERS*)(base + ((const IMAGE_DOS_HEADER*)base)->e_lfanew);
  const auto* section = IMAGE_FIRST_SECTION(nt);
  const BYTE load[] = {0xba, 0x55, 0x00, 0x00, 0x20};  // mov edx, kClosingTransition
  WORD number = 0;
  bool agreed = true;
  for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, section++) {
    if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
    const BYTE* const end = base + section->VirtualAddress + section->Misc.VirtualSize;
    for (const BYTE* p = base + section->VirtualAddress;
         (p = std::search(p, end, std::begin(load), std::end(load))) != end; p++) {
      const WORD found = NextDwmCall(base, p);
      agreed = agreed && found && (!number || number == found);
      number = found;
    }
  }
  FreeLibrary(module);
  Wh_Log(L"Store apps: transition function %d%s", number, agreed ? L"" : L", not certain");
  if (!number || !agreed) return nullptr;
  return (TransitionWindow_t)GetProcAddress(GetModuleHandleW(L"dwmapi.dll"), MAKEINTRESOURCEA(number));
}

#else

static TransitionWindow_t FindTransitionWindow() {
  return nullptr;
}

#endif

// Frames whose cloak was left out. One that isn't destroyed after all is cloaked a
// moment later, so that no closed app stays on screen.
static SRWLOCK g_uncloakedLock = SRWLOCK_INIT;
static std::vector<HWND> g_uncloaked;
static HANDLE g_uncloakedTimers = nullptr;

static void CloakLeftover(HWND frame) {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  if (std::erase(g_uncloaked, frame) && IsStoreFrame(frame)) {
    Wh_Log(L"Store apps: closed frame %p still there, cloaked now", (void*)frame);
    SetCloak(frame, true);
  }
  ReleaseSRWLockExclusive(&g_uncloakedLock);
}

static void CALLBACK OnUncloakedTimer(void* frame, BOOLEAN) {
  CloakLeftover((HWND)frame);
}

static bool LeaveUncloaked(HWND frame) {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  g_uncloaked.push_back(frame);
  ReleaseSRWLockExclusive(&g_uncloakedLock);
  HANDLE timer = nullptr;
  if (CreateTimerQueueTimer(&timer, g_uncloakedTimers, OnUncloakedTimer, frame, kClosingMs, 0, WT_EXECUTEONLYONCE)) {
    return true;
  }
  AcquireSRWLockExclusive(&g_uncloakedLock);
  std::erase(g_uncloaked, frame);
  ReleaseSRWLockExclusive(&g_uncloakedLock);
  return false;
}

// Explorer shows the frame again itself.
static void ForgetUncloaked(HWND frame) {
  AcquireSRWLockExclusive(&g_uncloakedLock);
  std::erase(g_uncloaked, frame);
  ReleaseSRWLockExclusive(&g_uncloakedLock);
}

static void CloakLeftovers() {
  if (!g_uncloakedTimers) return;
  DeleteTimerQueueEx(g_uncloakedTimers, INVALID_HANDLE_VALUE);
  g_uncloakedTimers = nullptr;
  while (!g_uncloaked.empty()) CloakLeftover(g_uncloaked.back());
}
